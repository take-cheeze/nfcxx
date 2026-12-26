- cuda: `-flto` for the device code of `.cu` files, on NVIDIA and AMD targets: a kernel can use `__device__` functions and variables of
  other files and of archives, and the inliner works across them. The object carries the unit's device IR, and the link compiles the
  kernels that need other units (`scripts/pathb-lto-cuda.rb`), with the images in the cache. `scripts/nfcxx-cuda` takes nvcc's
  `-rdc=true`, `-dlto` and `-dlink`, so CMake's `CUDA_SEPARABLE_COMPILATION` works; `docs/notes/cuda-lto.md`, `tests/cuda/lto/run.sh`.
- cuda: mutable `__device__` and `__constant__` variables, with `cudaMemcpyToSymbol`, `cudaMemcpyFromSymbol`, `cudaGetSymbolAddress` and
  `cudaGetSymbolSize`. Also: `extern __device__` prototypes and `extern "C"` kernels no longer make an invalid host copy.
