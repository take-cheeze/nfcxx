- `NFCXX_CUDA_TARGET=cpu` and `hexagon`: an operation of a warp (a vote, a shuffle, a reduction) costs one fiber switch for a
  lane and no scan of the lanes, a reduction is worked out once for its group, and on Hexagon a load is aligned instead of a byte
  at a time. `lib/cuda/cpu/native/instantgs_sort.c` is InstantGS's key sort by hand. The 30-step InstantGS run on a V68 cDSP
  takes 20.7 s instead of 40.3 s, and its compiled kernels 13.0 s instead of 19.0 s on one thread of a PC, with the same
  results. `docs/notes/cuda-cpu.md`.
