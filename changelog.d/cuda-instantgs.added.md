- CUDA: kernels in namespaces and kernels that share a name with another function, `__constant__`/`__device__` variables
  written with `cudaMemcpyToSymbol`, any inline PTX, bit-fields, functions that return `bool`, 64-bit atomics,
  `cuda::atomic_ref`, warp shuffles with a mask and a width, `cub::BlockReduce`, and many more intrinsics. 13 of
  InstantGS's 14 `.cu` files compile, and its training runs with them (the same quality as with nvcc's, in about 1.5 times the time).
