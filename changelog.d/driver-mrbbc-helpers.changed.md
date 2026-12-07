- `nfcxx` now runs its compiled helpers when they are built and fresh (`scripts/setup-mrbbc-scripts.rb` builds them into `build/mrbbc-scripts`). They
  cover `-fsanitize=` validation, the `--emit-hip` option filter, and the state records for the modules and eccp planners. Otherwise the driver
  keeps doing that work in-process. `NFCXX_{SANITIZE,EMIT_HIP,STATE_RECORDS}_BACKEND=auto|ruby|mrbbc` selects the route, as it does for the launchers.
  The stale checks of all three launchers now include `scripts/pathb-qbe-emit.rb` and `mrbbc_builtin_names.inc`. `scripts/nfcxx-mrbbc.rb`,
  `tests/driver-mrbbc/run.sh`, `docs/notes/mrbbc-pathb.md` ("The driver runs the compiled helpers").
