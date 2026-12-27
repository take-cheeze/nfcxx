# CUDA source on Vulkan

`NFCXX_CUDA_TARGET=vulkan` builds the kernels of a `.cu` file as Vulkan compute shaders, and `lib/vulkan` has the CUDA runtime API that
launches them. One program then runs on any device with Vulkan 1.3 and subgroups of 32: checked on an NVIDIA RTX 5050 and on an AMD
Radeon 8060S (RADV, gfx1151). It needs no CUDA toolkit.

    NFCXX_CUDA_TARGET=vulkan nfcxx -Ilib/vulkan prog.cu -Lbuild -lnfcxx_cudart_vk -Wl,-rpath,$PWD/build -o prog
    NFCXX_VK_DEVICE=RADV ./prog

## The path

1. `tools/cuda-rewrite` and `pathb-dump --cuda-device --ir`, then `pathb-ir-opt`: the same device IR as for PTX and amdgcn.
2. `tools/pathb-vulkan-emit`: the IR to GLSL, one shader per kernel, and `glslc` to SPIR-V. The image (`NFCXXVK1`, a text header with
   the kernels, their parameters and the variables, then the SPIR-V) is embedded as a cubin is.
3. `lib/vulkan/runtime.cpp` (`build/libnfcxx_cudart_vk.so`): devices, memory, copies, launches, events, graphs.

How the model of CUDA maps:

- A block is one line of `x*y*z` invocations and a warp is a subgroup of 32 with full subgroups, so lanes follow the thread index.
- Global pointers are 64-bit buffer addresses. A pointer that can be in any space has the space in its top four bits.
- Arguments are push constants, or a buffer when they are longer than the push constants allow. A by-value aggregate in the buffer that
  the kernel only reads is read there. A copy for each thread cost more than the kernel's work: InstantGS's `gatherGaussiansCUDA` went
  from 693 ms to 51 ms in a training. Push constants keep the copy, as Vulkan lets them be indexed only by a value all threads share.
- A tensor-core product (`mma.sync`) is dot products of pairs of halves with words from other lanes. The shader has the instruction of
  `VK_VALVE_shader_mixed_float_dot_product` for them (`v_dot2_f32_f16` on AMD, two products at once).
  Where the driver does not have it, the runtime writes it out in floats when it loads the shader (`Ctx::exact`). The rounding is the
  driver's own: on the Radeon a sum of products of whole numbers below 16 is up to 5e-5 off, where the floats are exact. InstantGS's
  render kernels take 17% less time with it, and a training 3.4 s instead of 3.6 s, with the same quality.
- Everything goes to one queue in order. The nodes of a graph that do not depend on each other have no barrier between them.
- A kernel is known by its `cudaKernel_t` and by the address of its host function, so files of another compiler can launch it.

- `NFCXX_CUDA_FMAD=0` (nvcc's `-fmad=false`) rounds each sum and product. The Radeon then gives the bits of nfcuop's interpreter.
  NVIDIA's compiler still reorders some sums, `NoContraction` or not: results differ by up to 2e-7 (`tests/uop/cuda/test_cuda.cpp`).
- The runtime has the names of `libcudart`. In a process that has loaded that for all (PyTorch does), a library that uses this
  runtime must be opened with `RTLD_DEEPBIND`, or its calls go to CUDA. nfcuop does so for its programs.

## Variables of the runtime

| Variable | Effect |
|---|---|
| `NFCXX_VK_DEVICE` | the device: its number, or a part of its name or its driver's |
| `NFCXX_VK_PROFILE=1` | the time of each kernel, at the exit |
| `NFCXX_VK_TRACE=1` | tells each launch before it runs and waits for it: the last one is the one that failed |
| `NFCXX_VK_TRACE=2` | tells of a launch that is not done for 5 s; it does not wait, so the timing stays close to the usual one |
| `NFCXX_VK_VALIDATE=1` | the Khronos validation layer |
| `NFCXX_VK_ANY_SUBGROUP=1` | takes a device without subgroups of 32 too, such as Mesa's CPU device (lavapipe). A kernel with warp operations is refused there; the others give the right results |
| `NFCXX_VK_DOT2=0` | the tensor cores' product without `VK_VALVE_shader_mixed_float_dot_product` |

With either trace the calls that fail, the launches that are refused and the pipelines that take over 100 ms to compile are told too. The
validation layer checks every device pointer with these settings (`VK_LAYER_SETTINGS_PATH` names the file):

    khronos_validation.gpuav_enable = true
    khronos_validation.gpuav_buffer_address_oob = true
    khronos_validation.gpuav_safe_mode = true

## What the drivers get wrong

- **An index cut from 64 bits (NVIDIA 620.70).** `int64_t(int(x))` of an `x` that came from a 64-bit value makes a wrong address, and the
  device is lost. The emitter widens an index by its two halves (`sext` in the shader).
- **A vote and the test after it (NVIDIA 620.70).** `while (any(c)) if (c) …` with one value for both `c` never ends. The source has two
  comparisons, and spirv-opt's `redundancy-elimination` makes them one. So glslc runs with `-O0`. The drivers optimize for themselves:
  the SSIM kernel of InstantGS takes the same time either way, on both devices.
- **A load after the end of a loop (lavapipe, Mesa 25.2.8).** The body goes on after the last lane has left the loop, and a load from an
  address that all lanes share is not masked: `for (i = 0; i < n; i++) s += p[i];` reads `p[n]`, a fault when no page follows the buffer.
  With `NFCXX_VK_ANY_SUBGROUP=1` the runtime puts a page after each buffer on a device without subgroups of 32.
- **Directed rounding (Mesa).** `double(float(d)) > d`, the test of whether the nearest float is above a double, is taken for false (the
  two conversions are dropped, also with `precise`), so `__fmaf_rd` and the others rounded to the nearest. A sum is now rounded by the sign of its
  error, `small - (f - big)`, in floats; an fma compares the double with the float in two parts, and takes the error of the double's
  sum too. Mesa's CPU driver (llvmpipe) has the same optimizer, and shows this without an AMD GPU.
- **The end of a program (NVIDIA 620.70).** The driver goes on compiling in threads of its own after `vkCreateComputePipelines` returns, with a
  library that it loads at the first pipeline. That library's destructors run before the exit functions registered until then, so a
  program that ended soon after a compile could crash (8 of 12 runs of a Qwen3 benchmark under AddressSanitizer, none of 6 since). The runtime
  registers `at_exit` again after each pipeline, and it destroys the device: the threads end with it. Destroying the device in an exit function
  from before the first pipeline is too late.
- **`fma` (Mesa).** It may be split into a product and a sum. The runtime turns it into `OpFmaKHR` where `VK_KHR_shader_fma` exists.

A fault is told late or not at all. On NVIDIA it often looks like a hang, with an Xid in the kernel's log some seconds later. On AMD a
fault resets the queues of other processes too, so try a new kernel on another device first.

## The machine code without the GPU

Mesa's RADV compiles for a device that is not there: `RADV_FORCE_FAMILY=gfx1151` with `RADV_DEBUG=shaders,nocache` prints the code of each
pipeline a program makes, and `VK_KHR_pipeline_executable_properties` tells registers, spills and scratch memory. What to look for: a local
array with an index that is not a constant becomes comparisons and selects, or scratch memory. `#pragma unroll` on the loop avoids both.
The driver's own estimate of the throughput guesses how often a loop runs, so it does not compare kernels with different loops.

## Limits

- Vulkan does not promise that blocks make progress together: an algorithm that waits for another block (a sort or scan with lookback)
  can hang. `cudaLaunchCooperativeKernel` returns `cudaErrorNotSupported`.
- Not supported: `printf` in a kernel, function pointers, `cudaGetDeviceProperties`, and some inline PTX (`ldmatrix`, accumulating
  `mma`, `cvta.to.shared`).

## InstantGS

InstantGS (3D Gaussian splatting) trains through this path. It needs a sort without lookback, and PyTorch on a `PrivateUse1` device. On the
playroom scene, 999 steps:

| | SSIM | PSNR | training |
|---|---|---|---|
| RTX 5050, CUDA (nfcxx) | 0.9129 | 30.80 | 2.0 s |
| RTX 5050, Vulkan | 0.9132 | 30.83 | 5.9 s |
| Radeon 8060S, Vulkan | 0.9133 | 30.85 | 3.5 s |

An empty shader cache adds about 3 s on the Radeon. All kernels of the program, with those before the training, take 3.5 s on the Radeon and 4.9 s on the RTX.

The trainer watches pinned memory for a count that a kernel writes, without a call of the runtime for some milliseconds. Launches are
submitted in groups, so a thread of the runtime submits what is recorded when the device has done the rest (`Ctx::submitter`). Without
it the device waited for the next call: 7.5 s on the Radeon and 8.2 s on the RTX, and a program that makes no other call hangs.

The port found an error in InstantGS that CUDA has as well: `prepareTileWalk` returns tile bounds without a value for a splat that has no
tiles, and `walkLargeSplatsCUDA` uses them. nvcc's build of that kernel writes outside its buffers after some hundred launches of one
captured input. `TileWalkGeometry g = {};` corrects it.

## Tests

`tests/cuda/vulkan/run.sh` builds a program and runs it on the device it finds.
