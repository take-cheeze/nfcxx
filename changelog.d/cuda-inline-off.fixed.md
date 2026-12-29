- CUDA device code: with `NFCXX_INLINE_DEVICE=0`, a call that takes the address of a local struct was refused. The
  struct now stays in memory.
- CUDA device code: with `--ir-opt=sroa`, an `always_inline` function was refused (`statement always-inline`).
