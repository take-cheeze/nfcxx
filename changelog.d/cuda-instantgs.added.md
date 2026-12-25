- CUDA: kernels in namespaces and kernels that share a name with another function, `__constant__`/`__device__` variables
  written with `cudaMemcpyToSymbol`, any inline PTX, bit-fields, functions that return `bool`, 64-bit atomics,
  `cuda::atomic_ref`, warp shuffles with a mask and a width, `cub::BlockReduce`, and many more intrinsics. 12 of
  InstantGS's 13 `.cu` files compile (through ptxas; not yet run on a GPU).
