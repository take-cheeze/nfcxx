C++ AMP on a GPU (tried on NVIDIA): NaN is no longer lost, `double` `pow` and `float` `lgamma` near its poles are accurate
again, kernels are fully inlined (a saxpy launch went from 1371 ms to 38 ms) and the data is kept in device memory (that saxpy: 5 to 225 GB/s).
