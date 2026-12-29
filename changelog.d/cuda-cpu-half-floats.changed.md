- `NFCXX_CUDA_TARGET=cpu` and `hexagon`: a half keeps its float beside its bits between operations (`tools/pathb-c-emit`), the
  tensor-core products exchange floats, and a host converts halves with its own instructions (F16C, AArch64). The results are the
  same; InstantGS's kernels take half the time on a PC with four threads and 1.6 times less on a V68 DSP. `NFCXX_CPU_HALF_FLOATS=0` and `NFCXX_CPU_NATIVE_HALF=0` turn
  the two off. `docs/notes/cuda-cpu.md`.
