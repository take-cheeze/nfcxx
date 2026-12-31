- Tests: `tests/mrbbc/lower/run.sh` has 29 s less fixed time per run (2:05 to 1:36 for the default run on 4 cores): its
  self-checks start mrbc_rb the fast way the programs do, the runtime is compiled beside the lowerer's build and the programs'
  RITE, and a program's name is taken without `basename`.
- Tests: `tests/bc2cpp/mrbbc_prelude.rb` runs the QBE emitter with `--stream` (2.2 s a build against 3.4 s of about 5 s, a
  quarter of the memory; nothing is pruned). `MRBBC_PRELUDE_EMIT_FLAGS=` gives the emitter's default back.
  `ScriptWorldMrbbcBuild.build` takes `emit_flags:`.
