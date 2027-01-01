- `NFCXX_CUDA_TARGET=metal`: a warp shuffle by xor with a literal mask is Metal's `simd_shuffle_xor` (InstantGS's backward
  render kernel: 11 % less time). `NFCXX_METAL_SOURCE=DIR` compiles `DIR/<kernel>.metal` in place of a kernel's source (an
  edited `NFCXX_METAL_DUMP`), and `NFCXX_METAL_BENCH=KERNEL:N:DIR` measures one launch with each such source. The radix sort
  of the InstantGS port ranks a tile's keys per warp in place of eight splits, and skips the tiles past the last key.
