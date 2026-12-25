- CUDA: a loop with a shuffle, vote or barrier is no longer split in two on a condition that differs between the threads of
  a block. InstantGS's SSIM loss takes 111 ms instead of 207 ms, as with nvcc, and its playroom scene trains in 2.1 s.
