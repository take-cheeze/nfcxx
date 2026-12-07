# SYCL through Shokado (Bento)

Status: **prototype, working on lavapipe**: 34 of the SYCL test programs pass (the list is in `tests/sycl/run.sh`, Shokado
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
| `01` | work-group memory: `local_accessor` words, then 256 words of scratch | `w: &workgroup [array; WG_ALL]u32` |
| `10` | the invocation's stack: a 64-byte header (global, local and group ids, global range), then the frames | `s: &thread [array; STK_WORDS]u32` |
| `11` | the closure object, storage buffer 1 (4096 bytes, read-only) | `c: &storage [array; _]u32` |

Bento has references, not pointers, and a struct of bindings can only be an entry point's parameter, so every function
takes the four memories as its first four parameters. The global range and the group offset of a split dispatch are push
constants (`[[immediate(0)]]`, `[[immediate(16)]]`). Plain loads and stores are plain array accesses; 1- and 2-byte stores
are an atomic and/or pair on the word, as on the other paths.

## The template

Bento's `workgroup_size` is a literal and work-group arrays have a fixed length, while SYCL picks the local size at each
launch. The emitted Bento is therefore a template with `@WGX@`, `@WGY@`, `@WGZ@`, `@WG_WORDS@` and `@STATIC_BASE@`; the runtime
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

## Limits

- No `double`: Bento has no `f64` (refused, exit 3; `copysign.cpp`, `wgs_storage_class.cpp`, `refuse_double.cpp`).
- Pointers are 32-bit device addresses: a heap of at most 768 MB (lavapipe's limit is 128 MB).
- No sub-group operations (the shim's sub-group of 16, as on WebGPU): `__nfcxx_sycl_sg_shuffle*` is refused. Bento has
  `simdgroup_*` operations; they are not wired up. The memory fence intrinsic (`fence.cpp`) and math operation 21
  (`math_extra.cpp`) are refused as on WebGPU.
- `work_group_static` (`wgs_*.cpp`) is not supported: the SPIR-V emitter clones the functions a kernel reaches to place the
  object in work-group memory; this emitter treats it as an ordinary static, shared by the whole dispatch, so those programs
  give wrong values. Zero-initialized globals (`static_closure.cpp`) and `bool` to `float` conversions
  (`bool_to_float.cpp`) are refused, as by the WGSL emitter.
- Each dispatch is submitted and waited for before the next (one closure buffer).
- DXIL, AIR and GLSL are compiled at build time on request, not run: there is no Windows, macOS or GL runtime here.
- The runtime needs Shokado's tools at run time, not only at build time.
