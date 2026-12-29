# SYCL on Vulkan (SPIR-V)

Status: **working** for the SYCL subset of `docs/notes/sycl-webgpu.md`, checked on lavapipe (Mesa's CPU Vulkan driver) with
`tests/sycl/run.sh`: the same 14 programs as the WebGPU path, plus `double` (which WebGPU refuses), with the trap and
the refusals behaving the same. Not yet run on a real GPU; the Intel Arc B60 is the next target (see "Next").

```
scripts/sycl-build.rb --backend=vulkan prog.cpp -o prog   # the device pass -> SPIR-V (checked by spirv-val), host side with nfcxx
./prog                                                    # loads prog.spv / prog.man next to it
```

Needs `spirv-tools` (spirv-val) at build time and the Vulkan loader at run time. `tests/sycl/run.sh` runs both backends and
skips the Vulkan part without a device.

## Why SPIR-V is simpler than the WGSL path

The WebGPU path (`docs/notes/sycl-webgpu.md`) fits pointers, closures and work-group memory into WGSL's restrictions: 32-bit
addresses in one storage buffer, a uniform buffer for the closure, a shadow memory per address space, and a uniformity analysis
that rejects some barriers. Vulkan's compute model has none of those limits:

| | WGSL (WebGPU) | SPIR-V (Vulkan) |
| --- | --- | --- |
| pointers | `u32` offsets in address-space shadows | 64-bit physical addresses (`PhysicalStorageBuffer64`) |
| closure | uniform buffer (4 KB) | a region of the heap, address in a push constant |
| 64-bit integers, `double` | refused | `Int64`, `Float64` |
| barriers | must be provably uniform | no such rule |
| per-invocation stack | a `private` array in the shader | a slice of a stack region in the heap |

The emitter keeps the same structure as `scripts/pathb-wgsl-emit.rb`: the same kernel discovery (`__nfcxx_sycl_entry_*`), the
same reachable-function walk, the same static-object handling (which is shared code, copied), the same checks and intrinsics.

## The module

`scripts/spirv-emit.rb` runs the emitter natively when that build is fresh, else on CRuby; the two write the same bytes.
The native build needs the bundle (the Gemfile's Prism) and the submodules, and takes about a minute:

```
bundle exec scripts/setup-mrbbc-scripts.rb --script=pathb-spirv-emit
```

Measured on 4 cores (2026-12-28): a kernel of 5 MB of IR takes 0.45 s natively and 2.0 s on CRuby; the 62 programs of
`tests/sycl` take 10 s natively and 48 s on CRuby. A C++ port did the same in 0.23 s and 6 s. It was removed: it had to be
changed with the Ruby each time, and had drifted from it.

One SPIR-V module per program (`scripts/pathb-spirv-emit.rb`), SPIR-V 1.5, Vulkan memory model with device-scope atomics:

- an entry point `k<N>` per kernel. The entry is a small wrapper: it points this invocation's stack at its slot in the
  stack region (by its index in the dispatched grid), clears the dead flag, and calls the kernel's IR function;
- the local size is a `WorkgroupSize` built-in on a composite of three specialization constants (Vulkan does not accept
  `LocalSizeId`), set per pipeline;
- the built-ins `GlobalInvocationId`, `LocalInvocationId` and `WorkgroupId` are `Input` variables;
- the push constant block (`PUSH_MEMBERS`, 80 bytes) carries: the closure address, the statics address, the stack and
  work-group region addresses, the flag address, the SYCL global range, the number of work-groups, the stack bytes per
  invocation, the local stride, and the bytes of `local_accessor` storage.

Memory. An IR pointer is a `u64`. Each load or store is an `OpLoad`/`OpStore` through an `OpConvertUToPtr` pointer of the
`PhysicalStorageBuffer` class with the alignment the IR gives. Bytes and halfwords are read and written as aligned 32-bit words
(a store is an atomic AND and an atomic OR on the word). A scalar slot whose address is never taken is a `Function` variable;
every other slot is in the invocation's frame, which lives in the stack region: `sp` is a `Private` variable, a function
saves it and sets it to its frame on entry, and restores it on each return.

Dead invocations. A failed check (division by zero, a shift count out of range, an index out of bounds, a null pointer, a
trap, a float-to-integer overflow) does an atomic max of its code into the flag word, sets the `dead` variable, and returns
from the current function with zero results. Every call site returns in turn while `dead` is set, so a failed invocation
never touches memory again. Loops are arranged so this is legal SPIR-V: the loop's step runs at the top of each iteration
(the first iteration skips it), so the continue construct is an empty block and no return sits inside it.

## The runtime

`lib/sycl/include/sycl/rt_vulkan.hpp`: one compute queue, one host-visible coherent heap of 512 MB with
`VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT` (the buffer device address is in Vulkan 1.2 core), mapped once.

- The heap holds the flag (offset 0), the closure (offset 256, up to 4 KB), the static objects, the SYCL buffers and the USM
  allocations, and each dispatch's stacks and work-group memory (freed after the dispatch).
- Each dispatch is submitted and waited for before the next. The queue is in order by construction, which is what SYCL
  promises; the cost is one fence per launch.
- After each dispatch the flag is read; a non-zero flag exits with status 71 and the reason, as on WebGPU.
- USM pointers are host addresses, as the host sees them. A kernel gets the device address: a pointer is translated when a
  kernel loads it from memory (host to device) and when it stores it (device to host). The translation is a range test
  against the heap's host range, with the heap's bounds and device address in the push block, so it is the identity where the
  two addresses are the same (lavapipe) and a constant offset elsewhere. This covers a pointer captured by a closure, a
  pointer stored in USM memory, and a reduction into a USM variable. The heap's host and device ranges must not overlap; the
  runtime checks it at start-up.
- Limits of the translation: a pointer copied inside a struct (a byte copy, not a pointer load) is not translated, so a
  kernel that copies a struct containing a pointer into USM memory leaves a device address there. The kernel still works (its
  own loads translate either form); a host read of such a pointer sees the device form. Integers that are converted to and
  from pointers are not translated.
- The device address and the host address of the same byte are the same number on lavapipe, which cannot exercise the other
  case: the translation code runs there as the identity. `usm_ptr` and `usm` are the tests that exercise it where they differ.
- Limits are checked against the device's properties before a launch, with the message naming the limit.

## Tests

`tests/sycl/run.sh` runs each program on both backends. On Vulkan: `vecadd`, `saxpy2d`, `reduce`, `bytes`, `chain`,
`matmul`, `usm`, `usm_ptr`, `tables`, `libm`, `groups`, `barvar`, `atomics`, `redcustom`, `double`, `copysign`, and `trap_div` (exit 71). The
WGSL-only refusal (`refuse_double`) is a WebGPU check; Vulkan accepts `double`.

Checked by mutation: changing the `OpFAdd` of `vecadd` to `OpFSub` in the emitted module fails the program (`vecadd FAIL
1000`), so the results come from the module.

Bugs the tests found and their fixes, for the next person: `crem` emitted the quotient (`OpUDiv`) instead of the remainder;
narrow unsigned loads were sign-extended (the canonical form of a narrow integer must follow the signedness of its type);
a loop's merge block was used as a selection merge, and a continue construct that returned, or branched out of a selection,
both failed `spirv-val`. The loop step restructuring above is the fix for the last one.

## The oneAPI samples on Vulkan

The same run as `docs/notes/sycl-webgpu.md`'s corpus (252 programs, device side only, 60 s each, lavapipe): 168 run to
completion with exit 0 (WebGPU: 137), 54 fail, 7 time out, 12 are refused (`std::cout` in a kernel, a library call),
11 do not link (not programs). Of the 54 failures, 36 are the same memory limit: every invocation has its own stack slice,
`invocations x stack bytes`, and the heap (1 GB here, `NFCXX_SYCL_HEAP_MB`) does not hold a 13-million-item grid at 96
bytes each. The rest are the samples' own usage errors and deliberate bugs. The slices are the 65535-group split above.

## Next

- **Intel Arc B60.** The same module should run on ANV (Intel's Vulkan driver): it needs `bufferDeviceAddress`, `shaderInt64`,
  `shaderFloat64` and the Vulkan memory model, which Arc supports. On a real GPU the device address will not equal the mapping
  address, so the USM translation is exercised there for the first time: `usm` and `usm_ptr` are the ones to watch. To check:
  `tests/sycl/run.sh` on the B60 box with the Vulkan loader and ANV installed. Expect `double` to be slow (FP64 is emulated on
  some Arc parts).
- **OpenCL for Intel XPU: done** (`--backend=opencl`). The Kernel-capability module (`pathb-spirv-emit.rb --kernel-cl`,
  OpenCL 2.2, OpenCL.std for the math: Intel's compiler rejects GLSL.std.450 in a kernel) runs all 19 `tests/sycl`
  programs on the Arc B60 through `rt_opencl.hpp` (the heap is shared USM with atomics: the B60's SVM is coarse-grained
  with no atomics). The local size is set by specialization constants. `double` runs too (under a second, three runs; an
  earlier run that looked hung did not reproduce).
- **Level Zero for Intel XPU: done** (`--backend=level-zero`, `rt_level_zero.hpp`). The same Kernel-capability module as
  OpenCL, through `ze_api.h` and `libze_loader.so.1`: the first Intel GPU, a module per local size (`ze_module_constants_t`
  for ids 0, 1, 2), the heap in one `zeMemAllocShared` allocation (atomic access checked), one immediate command list.
  `tests/gpu/level-zero/run.sh` runs the vecAdd kernel standalone on the B60 (50000 elements, a mutant is caught).
- **Several TUs with kernels, OpenCL and Level Zero: done** (`rt_image.hpp`). `scripts/sycl-build.rb -c [-fPIC]` writes an
  object and its image (`obj.o.cl.spv`, `obj.o.man`); the object registers the image from a TU-local static, and the runtime
  loads every registered image (again on a kernel miss, for a library opened later). Each image keeps its own statics and
  is built per local size on its own; a closure type found in two images runs from the first. `tests/sycl/multi_tu/run.sh`
  links three TUs into one program and two of them into a `-shared` library, on both runtimes. Vulkan and WebGPU still
  load one image per program.
- Work-group sizes above 256 are fine here (lavapipe allows 1024); the WebGPU path keeps its 256 limit.

## Performance against a GLSL reference (Radeon 8060S, RADV)

`NFCXX_SYCL_VK_TIMING=1` makes the runtime time each dispatch with two timestamp queries and print the mean GPU time at exit
(`nfcxx vulkan: N dispatches, GPU time X ms per dispatch`). Without it the runtime is unchanged.

The same kernel, `c[i] = a[i] + b[i]`, on the same GPU through RADV: a GLSL reference (glslc, SPIR-V 1.0 target vulkan1.2, local
size 128) with a plain Vulkan harness that uses the runtime's memory type and one synchronous submit per launch, against the
SYCL program lowered by `scripts/pathb-spirv-emit.rb`:

| N | reference, per launch | nfcxx, per launch (wall) | nfcxx GPU time per dispatch |
| --- | --- | --- | --- |
| 2^16 | 0.020 ms | 0.132 ms | - |
| 2^20 | 0.040 ms | 2.2 ms | 2.06 ms |
| 2^24 | 0.91 ms (batched 0.87) | 32 to 34 ms | 10.7 ms x 3 slabs |

The GPU time is the cost, not the host side. The emitted kernel has 17 functions and 23 calls per invocation, 263 stores and
339 loads, and each call manages a frame; the reference has one function with two loads, an add and a store. The frame is 96
bytes (`T` line of the manifest): mostly the 72-byte `nd_item` the SYCL lambda receives by reference, plus the index. At 2^24
that is 1.6 GB of stack, larger than the 1 GB default heap (`NFCXX_SYCL_HEAP_MB`), so the grid runs in three slabs.

What would shrink it: inlining the SYCL helper functions at the call (the PTX emitter's `--inline=device` does this for device
helpers, `tools/pathb-ptx-emit/emit_fn.cpp`) and scalarizing the aggregate temporaries, so that a helper's `nd_item` is not a
frame copy. Neither exists in `scripts/pathb-spirv-emit.rb` yet.

The IR inliner (`NFCXX_IR_OPT=inline`, docs/notes/pathb-ir-passes.md) removes 21 of the 23 calls of the vecadd kernel and
brings RADV's instruction count from 779 to 582; the GPU time is the same, since the 96-byte frame of the `nd_item` argument
remains. Scalar replacement of that struct is the next pass.

Submit slicing (`dispatch()` in `rt_vulkan.hpp`): a grid that is split because a dimension has more groups than the device takes
(`maxComputeWorkGroupCount`, 2^32 - 1 on RADV) walks its submits with 64-bit counters. With 32-bit counters `ox += lim` wrapped
below the slab's first group on RADV, the next submit ran groups of the previous slab, their stack index went negative, and the
GPU wrote below the heap (a page fault, a ring reset, then VK_ERROR_OUT_OF_DEVICE_MEMORY from the submit). `slab_wide` covers it.
