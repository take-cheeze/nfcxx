- antt: `scripts/antt-contracts.rb` reads Rattle-style `requires { P }` / `ensures { Q }` clauses from magic comments (`//@`, `#@`,
  `--@`, and the block forms) of any input language, under a `fn NAME (x : T) : R` line, and has AnTT check that each is a
  proposition over the parameters, with errors at the source line (`--check`, or `--out=DIR` for the project). Stated and typed,
  not verified: the function's body is not read. `tests/antt/contracts`, `docs/notes/antt-contracts.md`.
