- mrbbc: an uncaught error of a program lowered with `--source-positions` (runtime `-DMRBBC_SOURCE_POSITIONS=1`, `RT_CFLAGS` for
  `bc2cpp` and nfcast-rb) prints a backtrace after its first line, `from Owner#method file:line` for each live program frame,
  innermost first (`Owner.method`, `block in Owner`, `<main>`, `<class:Name>`); `MRBBC_BACKTRACE=1` prints the frames of every
  raise as it is raised. `scripts/mrbbc-eval-units.rb discover --interp` splits a `# ---- PATH` concatenation into files so
  the frames name their own file and line. Operators, indexing and constant reads keep their line too.
