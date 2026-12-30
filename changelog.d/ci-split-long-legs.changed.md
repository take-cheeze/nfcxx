- CI: the two longest Linux legs are split. Path B stage 3 (47 min) is three legs: translation validation with hosted Path B,
  the JIT suites, and the code generator's other targets with debug information and the vectorizer (about 19, 17 and 15 min).
  The closed world prelude's programs (`mrbc-rb (prelude)`, 30 min) are two shards (`MRBBC_PRELUDE_SHARD=I/N` of
  `tests/bc2cpp/mrbbc_prelude.rb`). The longest Linux leg of a run is then about 26 min.
