- Path B on x86-64: `__builtin_ctz`, `__builtin_ctzl` and `__builtin_ctzll`, which arrive as the sum of the bits of
  `~x & (x - 1)`, are `bsf` (`tools/pathb-cg/opt.cpp`, `bitscans`; `tests/pathb-cg/cases/bit-sum-scan.ssa`).
