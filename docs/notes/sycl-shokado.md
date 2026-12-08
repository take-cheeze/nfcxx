# SYCL through Shokado (Bento)

Status: **prototype, working on lavapipe**: 50 of the SYCL test programs pass (the list is in `tests/sycl/run.sh`, Shokado
part; the WebGPU path runs 14), with the trap and the `double` refusal behaving as on the other paths. Shokado (<https://github.com/shokado/shokado>, MIT, `3rd/shokado`) is a GPU compiler library: an IR, an optimizer
and code generators for SPIR-V (Vulkan), DXIL (Direct3D 12), AIR (Metal) and GLSL, with its own shading language, Bento.
This path lowers SYCL kernels to Bento and lets Shokado do the rest, so one emitter reaches all four targets. Only the
SPIR-V output is run here (a Vulkan device); DXIL, AIR and GLSL are compiled, not run.

```
scripts/setup-shokado.sh                                   # build/shokado: bto-c, skd-llc, std.sbc
scripts/sycl-build.rb --backend=shokado prog.cpp -o prog   # device pass -> prog.bento (checked with Shokado and spirv-val)
./prog                                                     # compiles prog.bento per work-group size, runs it on Vulkan
NFCXX_SHOKADO_TARGETS=spirv,dxil,air,glsl scripts/sycl-build.rb --backend=shokado ...   # also compile the other targets
```

## Why Bento and not the Shokado IR

Shokado has no text form of its IR: a program comes in as Bento source, or as a binary image that only the same build reads
(`skd_ir_image.h`). Its C API builds IR directly, but it is alpha and changes between releases. Bento is the stable surface,
and writing it is the same job as writing WGSL, so the emitter is `scripts/pathb-wgsl-emit.rb`'s design with a different
spelling. It runs on CRuby and loads the WGSL emitter as a library (the IR reader, the static image, the function-pointer
folding, the kernel discovery); only the lowering is its own (`scripts/pathb-bento-emit.rb`).

## Pipeline

```
prog.cpp --pathb-dump --ir -D__NFCXX_SYCL_DEVICE__ --> IR --pathb-bento-emit.rb--> prog.bento (template) + prog.man
prog.bento (sizes filled in) --bto-c--> .sbc --skd-llc --target=spirv --entry=kN--> SPIR-V   (at build time once, as a check;
                                                                                              at run time per work-group size)
prog.cpp --nfcxx -DNFCXX_SYCL_WEBGPU -DNFCXX_SYCL_SHOKADO -lvulkan --> prog
```

The host side is the WebGPU path's: `rt_pipe.hpp` with its transport replaced by `rt_shokado.hpp` (the same seven operations:
alloc, write, read, dispatch, wait, free, heap size), so USM, buffers and the trap report are shared code.

## Memory model

The WGSL one (`docs/notes/sycl-webgpu.md`): an IR pointer is a `u32` whose top two bits name the memory, and USM pointers are
host addresses whose low word is the device address. Two differences:
- 8-byte integers are real `u64`/`i64` (Shokado writes the Int64 capability; the runtime enables `shaderInt64`), where the
  WGSL path narrows them to 32 bits; `mulhi.cpp` and `big_tables.cpp` need them.
- A pointer stored to memory keeps, for a heap address, the high word of the USM arena's host address as its high half (the
  runtime passes it in the last push-constant word), so the host can follow a pointer a kernel stored (`usm_ptr.cpp`). On
  WebGPU the high half is zero.

| bits | memory | Bento |
| --- | --- | --- |
| `00` | the heap, storage buffer 0; byte *i* is `HEAP_BASE + i` (`0x10000000`) | `h: &storage [array; _]u32` |
| `01` | work-group memory: `local_accessor` words, 256 words of scratch, the shuffle area, then the work-group statics | `w: &workgroup [array; WG_ALL]u32` |
| `10` | the invocation's stack: a 64-byte header (global, local and group ids, global range), then the frames | `s: &thread [array; STK_WORDS]u32` |
| `11` | the closure object, storage buffer 1 (4096 bytes, read-only) | `c: &storage [array; _]u32` |

Bento has references, not pointers, and a struct of bindings can only be an entry point's parameter, so every function
takes the four memories as its first four parameters. The global range and the group offset of a split dispatch are push
constants (`[[immediate(0)]]`, `[[immediate(16)]]`). Plain loads and stores are plain array accesses; 1- and 2-byte stores
are an atomic and/or pair on the word, as on the other paths.

Sub-groups are emulated as on the shim: a sub-group is a block of consecutive linear local ids (16, or the kernel's
`reqd_sub_group_size`, a value per kernel in the stack header). A shuffle writes the value to the shuffle area (one word
per work-item, present only when the module shuffles), barriers, and reads its source's word; it is therefore a barrier for
the uniformity rules, and each work-item must reach it, as for a group barrier. `sycl::atomic_fence` is `std::fence` with
the scope and acquire-release semantics on work-group and storage memory.

A `syclex::work_group_static` object (a slot whose struct type names `work_group_static`) is placed in the work-group
statics area, so its address is a tag-`01` pointer shared by the group. The offsets come from the functions each kernel
reaches: statics no kernel uses together share offsets (the SPIR-V emitter's layout), and the size of the area,
`@WGS_WORDS@`, is per kernel (the fourth column of the manifest's kernel lines).

## The template

Bento's `workgroup_size` is a literal and work-group arrays have a fixed length, while SYCL picks the local size at each
launch. The emitted Bento is therefore a template with `@WGX@`, `@WGY@`, `@WGZ@`, `@WG_WORDS@`, `@WGS_WORDS@` and `@STATIC_BASE@`; the runtime
fills them in and compiles one module per (kernel, local size, local words), on the first dispatch, by running `bto-c` and
`skd-llc` from `NFCXX_SHOKADO` (default: `build/shokado`, baked in by `sycl-build.rb`). A compile is in the order of 0.1 s.
`sycl-build.rb` compiles the template once with placeholder sizes, every kernel, and runs `spirv-val`, so Bento's checks fail
at build time and not at the first launch. Patching the `LocalSize` of a prebuilt SPIR-V module was rejected: Shokado's
optimizer may use the work-group size (the ranges of the local ids) before the module is written.

## Uniformity

Bento checks that a barrier is reached in work-group-uniform control flow, by qualifiers the source writes: `thread if`
(may diverge), `workgroup if` (asserted uniform), plain `if` (sub-group uniform); the same for `for`. The emitter writes
`workgroup` on a construct that reaches a barrier (directly or through a call: a fixpoint over the call graph), and on one
that holds a jump out of a `workgroup` construct (a break out of a loop with a barrier); everything else is `thread`. SYCL
requires a barrier to be reached by the whole work-group, so the assertion holds for a correct program; for an incorrect
one the result is as undefined as it is in SYCL.

## Control flow

Bento has `for` loops with `break` and `continue`, no `continuing` block and no `switch`.
- A loop's step runs at the top of every iteration but the first (a flag), so `continue` runs it.
- A `switch` is a one-pass `for` with one `if` per arm (the arms do not fall through: the emitter refuses one that does) and
  the default arm last. A `continue` of a loop outside the switch is carried by the flags that already carry gotos out of
  nested constructs.

## Checks

As on WebGPU: a failed check sets the trap flag (atomic max into heap word 1) and goes on with a defined value; the host
reads the flag at the next wait and exits 71. A division by zero (or `INT_MIN / -1`) divides by 1 instead, as the
instruction is undefined in SPIR-V; a shift count is masked to 5 bits.

Every index into the four memories is clamped to its array (the heap to its last word, which the runtime passes in push
constant word 3 and the entry keeps in stack word 15). A load picks its memory by the pointer's tag in `if` arms, and the
optimizer may flatten those into selects that load from all four: on lavapipe, `tables.cpp` crashed about one run in five
reading the 4 KB closure buffer at a heap address's index.

## Limits

- No `double`: Bento has no `f64` (refused, exit 3; `copysign.cpp`, `wgs_storage_class.cpp`, `double.cpp`,
  `math_extra_f64.cpp`, `refuse_double.cpp`). This is the SYCL rule for a device without `aspect::fp64`, which the device
  reports (as every GPU path here does); Metal, one of Shokado's targets, has no doubles either. Emulating them in
  software on `u64` was not done.
- Pointers are 32-bit device addresses: a heap of at most 768 MB (lavapipe's limit is 128 MB).
- Sub-group shuffles go through work-group memory with two barriers each, not Bento's `simdgroup_*` operations (a hardware
  sub-group need not be a block of consecutive local ids), so the whole work-group must reach each shuffle.
- `erf`, `expm1` and `log1p` (math operations 21 to 23) are prelude functions (an approximation of `erf` with an absolute
  error below 1.5e-7), as `std::` has none.
- Local memory is the device's: lavapipe gives 32 KB, so `wgs_disjoint.cpp` (48 KB of work-group statics in one kernel)
  is stopped by the runtime's check (exit 70).
- A zero-initialized global is refused, as by the WGSL emitter (a dynamic initializer would look the same in the IR),
  unless its type is empty (a lambda with no captures, `static_closure.cpp`), as in the SPIR-V emitter. An array of a
  class with a constructor (`vec_array_init.cpp`) has its `__cxa_vec_ctor` call unrolled, as in the SPIR-V emitter.
- `max_compute_units` comes from a Vulkan vendor extension (NVIDIA's SM count, AMD's compute units); without one (lavapipe,
  Intel) it is 1, so `compute_units.cpp`, which wants at least 16 on a GPU, fails on lavapipe. The device name is the
  Vulkan device's.
- Up to 8 dispatches are in flight (a ring of command buffers and closure slots); the host waits for all of them before it
  reads or writes the heap.
- DXIL, AIR and GLSL are compiled at build time on request, not run: there is no Windows, macOS or GL runtime here.
- The runtime needs Shokado's tools at run time, not only at build time.
- Not in the list, as on WebGPU: `big_usm.cpp` (a block above 1 GB does not fit the 32-bit heap), `closure_name.cpp` (an
  OpenCL check whose kernel writes through pointers to host stack arrays) and `mkl_gemm.cpp` (oneMKL).
