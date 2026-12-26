- `scripts/pathb-veryl-emit.rb` asks `scripts/pathb-ssa.rb` for no jump threading (`PATHB_SSA_NO_THREADING=1`): with it, the module of
  `tests/veryl/nvdla` was a state machine of 30 states and not a pipeline, 26 times slower, and its test failed.
