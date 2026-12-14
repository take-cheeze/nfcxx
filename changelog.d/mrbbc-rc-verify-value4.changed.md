- mrbbc: the reference-count verifier and the lowerer's `--rc-counts` also work with 4-byte values (the Wio layout); the lowering
  suite passes with them at value 4, with and without GC stress. `MRBBC_RC_FREE` still needs the walking pool.
