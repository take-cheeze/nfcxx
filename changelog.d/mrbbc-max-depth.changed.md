- mrbbc: `--max-depth=N` with `-DMRBBC_MAX_DEPTH=N` sets the deepest block nesting a program may have (16 by default). Every
  closure keeps that many frames and every block record on a caller's stack that many more, so a small target whose program
  nests blocks two deep saves 96 bytes of each on a 32-bit target at `N=4`.
