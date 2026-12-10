CI: the `mrbc-rb` job spends less of its time on rebuilds, Ruby starts and waiting for the oracle:
- `scripts/setup-mrbbc-scripts.rb` builds its helpers at once, each in a process of its own forked after the lowerer and
  Onigmo are made (`--jobs=N`, `MRBBC_SCRIPTS_JOBS`; default: the number of processors). `--all`, `--script` and
  `--mrb-scripts` now add up, so the job builds its 21 executables in one call. The paths print in the order given and each
  stamp lists the same inputs as a build alone (plus `bc2cpp/tools/script_world/reference_ruby.rb`, now loaded).
- `ScriptWorldMrbbcBuild` (every native build of the mrbbc tests and of the helpers) starts its lowering and emitter steps
  with `ScriptWorldReferenceRuby.command`: Ruby with the bundle's load path and without RubyGems, so each step no longer
  resolves the Gemfile again (~130 ms of ~200 ms). `tests/bc2cpp/mrbbc_uv.rb` and `mrbbc_backend.rb`, which run those steps
  themselves, do the same. The IR, the assembly and the executables are unchanged.
- `bc2cpp/tools/mrbc_rb/golden_test.rb` and `cli_test.rb` run the fork's mrbc (about 8000 and 12000 processes) a window ahead
  of the checks, as many at once as processors (`MRBC_RB_ORACLE_JOBS`); the checks and their output stay in order.
- `scripts/setup-slot-bytecode.sh` compiles its five lowerers at once; Onigmo's `make` runs with `-j`.
- ci.yml: the job keeps the mrbbc lowerer (with its stamp) and the fork's mrbc oracle in caches of their own, and starts the
  longest native tests first.
Outputs are unchanged (helper executables and stamps, slot lowerers, Onigmo archive, test output compared before and
after). Locally (4 cores): the 21 helpers 69 s -> 20 s, the slot lowerers 16 s -> 5 s, the step's 86 parallel tests
246 s -> 184 s (CPU 881 s -> 682 s; `mrbbc_uv.rb` alone 146 s -> 86 s, `mrbbc_backend.rb` 65 s -> 38 s), `golden_test.rb`
48 s -> 43 s, `cli_test.rb` 108 s -> 93 s. With the caches hit, CI also skips the lowerer's ~70 s and the oracle's ~55 s.
