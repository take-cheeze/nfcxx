- `NFCXX_CUDA_TARGET=metal`: `NFCXX_METAL_SOURCE=DIR` compiles `DIR/<kernel>.metal` in place of a kernel's source (an edited
  `NFCXX_METAL_DUMP`). The radix sort of the InstantGS port ranks a tile's keys per warp in place of eight splits, and skips
  the tiles past the last key.
