- `cl_gemm -t u64`: an int8 GEMM in integer arithmetic only, two multiply-adds per 32x32->64-bit multiply-add on host-packed pairs
  (exact, 7.2 G MAC/s on the A733). `tools/pvr-probe/gemm_fuse64.py` fuses the closed compiler's product + add64 pairs into one
  `madd64` each (147 -> 83 groups, still exact), which shows the loop is bound by its loads. `usc-splice` `.hex ... smap=` renames
  sources only, and both `map=` and `smap=` widen a source form a new register doesn't fit. See section D11 of `docs/notes/pvr-probe.md`.
