- CUDA: the elements that an unrolled loop reads at `(j + q) >> 1` are at constant offsets from one address, where each had its own address
  computation. InstantGS's forward render blends a pixel's splats this way.
