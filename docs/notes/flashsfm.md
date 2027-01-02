# FlashSfM with nfcxx

[FlashSfM](https://github.com/harryzhangzhx/FlashSfM) is a CUDA structure-from-motion pipeline: five `.cu` files behind a
C ABI, called from PyTorch, then camera poses trained into Gaussians by [InstantGS](https://github.com/jonggul2/InstantGS),
which it carries as a submodule (at e2a14b9, the commit the Metal port in [cuda-metal.md](cuda-metal.md) uses). It has no
learned parts. Measured in January 2027 on an RTX 2060 (sm_75).

## What building it needed

All five files build and link into `libflashsfm.so` with nfcxx. What had been missing:

- `atan2f`, `asinf`, `acosf`, `tanf` and `fmodf` on GPU targets (they were there for the CPU targets only).
- A qualifier-only macro (`#define DEV __device__ __forceinline__`) lost its functions from the device unit.
- `(c ? k<4> : k<2>)<<<...>>>`.
- Host declarations of `atomicAdd` of `double` and 64-bit integers, and of `__shfl_xor_sync` of the other integer types:
  the host compiles a helper behind such a macro.

Build each file with `scripts/nfcxx-cuda -O3 -std=c++17 --use_fast_math -arch=sm_75 -Xcompiler -fPIC -c`, `csrc/ra.cpp`
with g++, and link with `nfcxx -shared` and `-lcudart_static`. The runtime needs CUDA 12.8 or newer (`cudaLibrary_t`);
the 12.6 toolkit that FlashSfM's installer fetches does not have it.

## Poses against nvcc

Five runs each, averages (times are medians), scored by FlashSfM's own `evalpose` against the datasets' COLMAP poses.
nvcc: CUDA 12.6 with GCC 11. nfcxx: CUDA 13.1.

| scene, preset | placed (nvcc, nfcxx) | AUC@1° (nvcc, nfcxx) | pose time (nvcc, nfcxx) |
|---|---|---|---|
| playroom, fastest | 225, 225 of 225 | 80.6, 81.0 | 1.31 s, 1.89 s |
| playroom, fine | 224.8, 225 of 225 | 80.5, 81.3 | 2.04 s, 2.63 s |
| truck, fastest | 251, 251 of 251 | 94.6, 96.2 | 1.35 s, 1.95 s |
| truck, fine | 251, 251 of 251 | 94.6, 96.1 | 2.10 s, 2.71 s |

Median rotation between the two builds is under 0.02°, less than between two runs of nvcc's. Why nfcxx scores higher on
truck is not known.

Kernel time on playroom, fine (each launch synchronized): 0.85 s for nvcc, 1.38 s for nfcxx. The kernels still apart are
`fs_ba_build` (0.05, 0.22 s), `fs_twoview` (0.22, 0.44 s) and `fs_sift_run` (0.24, 0.37 s); not looked into.

## What went wrong on the way

- **`double` math costs.** The first `atan2f`, `asinf` and `acosf` computed in `double`, correctly rounded. The RTX 2060
  does `double` at 1/32 of the `float` rate: `fs_vote`, which calls `acosf`, took 1.6 s in place of 0.05 s, and poses
  took 3 to 5 times nvcc's time. Under `-use_fast_math` the three are now in `float` (within 5 ulp). A test of the values
  alone did not show this.
- **Flush to zero hangs loops.** A `fmodf` that doubled a `float` up to the dividend never ended for a subnormal divisor
  under `-use_fast_math`: the double of it is 0. It works on the bits now.
- **An old build misleads.** A front end built weeks before `main` compiled a macro-qualified helper that `main` did not:
  it came from an unmerged branch. A bisect started without testing its good end then named an unrelated commit.

## Limits

- The trainer was not built: InstantGS's backward pass uses `mma.sync.m16n8k16`, which needs sm_80. (Its warp max and min,
  `__reduce_max_sync` and `__reduce_min_sync`, do too, and its `setup.py` refuses sm_75 unless `TORCH_CUDA_ARCH_LIST` is
  set.) So there is no PSNR comparison.
- `tanf` computes in `double` on every GPU target, and `atan2f`, `asinf` and `acosf` do without `-use_fast_math`; Metal has
  no `double`, so there `tanf` does not work.
- A launch whose arguments span lines moves the line numbers after it down (`__LINE__`, diagnostics). This is older than
  this work and is not fixed.

## Other GPUs and forms

- **Intel Arc Pro B60.** The five files also build with `NFCXX_CUDA_TARGET=vulkan`, but nothing was run. The Vulkan
  runtime ([cuda-vulkan.md](cuda-vulkan.md)) refuses the card: Mesa reports `shaderSharedFloat32AtomicAdd` false, which it
  requires, and `twoview.cu` adds floats atomically in shared memory. Then FlashSfM's Python allocates through
  `torch.cuda`, and XPU memory is not the Vulkan runtime's.
- **ONNX** (read from the code, nothing exported). SIFT, matching and dense points (about 39% of the kernel lines) map onto
  convolution, pooling, matrix products, top-k and scatter-add, with a loop for the tracks. Bundle adjustment (30%) needs a
  Cholesky solve, which standard ONNX does not have. The two-view RANSAC (31%) would be a custom operator.
