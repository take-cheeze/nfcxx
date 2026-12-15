- Path B borrow checker: a counted argument may name two count arguments, `(counted T K M)`, whose product is the
  count. `fread` and `fwrite` have contracts with it, and `__cxa_atexit` has one too
  (`docs/notes/pathb-borrowck.md`, "Counted writes" and "System functions").
- Summary inference tries a swap of two objects' pointer members (`vector::swap`), with an into effect in each
  direction.
