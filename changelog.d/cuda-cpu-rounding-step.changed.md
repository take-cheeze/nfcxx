- CUDA on a processor and on a Hexagon DSP (`NFCXX_CUDA_TARGET=cpu`, `hexagon`): `floorf`, `ceilf`, `truncf` and `rintf` no longer
  call the library, `__fmaf_rd` uses the DSP's own rounding mode, and an e4m3 pair becomes halves directly. InstantGS's optimizer
  step and projection are written by hand (`lib/cuda/cpu/native/instantgs_step.c`, `instantgs_project.c`): each about 2.5 times
  as fast on a V68 cDSP, the 30-step run 19.4 s to 13.4 s.
