- mrbbc: integer code from miura1729/mruby's JIT ideas, made static. A register a `LOADI` set just before is an immediate (its
  type test is left out), a comparison that a `JMPIF` or `JMPNOT` tests next branches without reloading the value, and `+` and
  `-` work on the tagged words with an overflow test. An integer loop runs in 39% fewer instructions.
  `docs/notes/mrbbc-pathb.md` ("Register facts"), `tests/mrbbc/lower/reginfo_*.rb`.
