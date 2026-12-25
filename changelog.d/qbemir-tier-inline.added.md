- qbemir, tiering: a tier-up inlines the hot function's direct calls of its unit's own small (or hot) functions, one
  level of its own recursion included: MIR gets the callees' IL in the tier's module instead of imports of their stubs
  (`tools/qbe-mir/qbeprof.c`). `QBEMIR_TIERINLINE=N` sets the size (24 IL instructions by default, 0 for none),
  `qbemir_prof_stats` and `qbemir-run --time` count the calls inlined. `kfib` executes 8.1 million instructions a call
  instead of 12.7 (sljit alone 10.8), a loop of two small calls 21.9 instead of 41.9. `tests/qbe-mir/tierprof.sh`;
  docs/notes/qbe-mir.md, "Profile-guided tier-up".
