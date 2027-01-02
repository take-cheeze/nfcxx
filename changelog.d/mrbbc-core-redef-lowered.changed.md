- mrbbc lowers a program that defines a core method again, and its method is the one that runs: operators mrbc compiles as
  instructions are sends when redefined, a redefined `each` of Array, Hash or Range is what Enumerable's names run on, and a
  redefined Enumerable method reaches Hashes and Ranges (CORE_REDEF_LOWER, `docs/notes/mrbbc-pathb.md`). The refusal is now
  opt-in with `--refuse-core-redef` (`BC2CPP_MRBBC_REFUSE_CORE_REDEF=1`); `--allow-core-redef` and
  `BC2CPP_MRBBC_ALLOW_CORE_REDEF` are gone. Newly refused: `initialize` in Array, Hash or String, `each` in Set, Enumerator,
  IO, File or Dir, and `attr_*` in a core value class.
