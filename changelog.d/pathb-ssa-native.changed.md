- `scripts/pathb-ssa.rb` has a native mrbbc build (`bundle exec ruby scripts/setup-mrbbc-scripts.rb --script=pathb-ssa`,
  with the entry `scripts/pathb-ssa-main.rb`), which `scripts/mrb.rb` runs in place of CRuby when it is fresh; the script
  still runs as a library and under CRuby as before. `scripts/mrb.rb --which SCRIPT` prints the native build it would run.
  `tests/pathb-ssa`, `tests/pathb-egraph`, `tests/pathb-ir-opt` and `tests/pathb-ssa-qbe` resolve the converter once and
  run the native build when it is fresh (`tests/pathb-ssa/run.sh`: 42 s to 16 s).
  - The interpreter of `pathb-ssa.rb` applies `and`, `or` and `xor` by name rather than by `send`, which the native build
    does not run for `&`, `|` and `^`; `tests/pathb-ssa/cases/bitops.ir` covers them.
