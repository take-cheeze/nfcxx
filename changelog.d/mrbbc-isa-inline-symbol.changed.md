- mrbbc: `x.is_a?(Symbol)`, `kind_of?`, `Symbol === x` and a `when Symbol` are decided in place for the common receivers,
  and a Symbol receiver is decided in place for the tests of `Integer`, `String`, `Array`, `Hash` and a program class
  (ISA_INLINE). The IR passes of `pathb-ir-flat` on `sqlite3.c` take 0.72 s where they took 0.80.
