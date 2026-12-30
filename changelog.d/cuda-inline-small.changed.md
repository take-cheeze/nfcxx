- CUDA device code with the inlining depth cut (`NFCXX_INLINE_DEPTH` below 4, for kernels too big for ptxas): small
  functions still inline (`NFCXX_INLINE_SMALL`, default 150 forms for a `__forceinline__` function, 50 for any other).
  gpucc's SQLite compile went from 143 to 121 ms of GPU time (nvcc's build: 81), in fewer PTX lines.
