- uopgen: a learned fusion policy after arXiv 2612.27620 (`scripts/uopgen/mlgo.rb`, `mlgo_train.rb`, `--fusion-policy`,
  `docs/notes/uop-mlgo.md`): whether a node with several uses is stored or recomputed in each consumer is decided by a policy
  (default: store, the old rule, byte for byte), trained offline by BC-MAX and PPO against a static cost model, host target only
  (`tests/uop/mlgo`).
