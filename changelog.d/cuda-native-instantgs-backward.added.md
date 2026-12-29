- `lib/cuda/cpu/native/instantgs_backward.c`: InstantGS's backward render kernel written by hand for `NFCXX_CUDA_NATIVE`, with
  the gradients of the compiled kernel bit for bit on one thread. On a V68 cDSP its 29 launches of a 30-step run take 0.75 s
  instead of 74 s. `lanes.h` gets a table of `1 / x`, floats in the lanes' order and quarters of the lanes as 32 floats.
  `docs/notes/cuda-cpu.md`.
