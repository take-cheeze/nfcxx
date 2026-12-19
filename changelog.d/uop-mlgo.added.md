- uopgen: a learned fusion policy after arXiv 2612.27620 (`scripts/uopgen/mlgo.rb`, `mlgo_train.rb`, `--fusion-policy`,
  `docs/notes/uop-mlgo.md`): whether a node with several uses is stored or recomputed in each consumer is decided by a policy
  (default: store, the old rule, byte for byte), trained offline by BC-MAX and PPO against a static cost model, host target only
  (`tests/uop/mlgo`).
- uopgen: canonical NaNs (`--[no-]canonical-nan`, on with a non-default fusion policy) so recomputed expressions keep NaN bits; an
  ONNX corpus for the fusion policy (`scripts/uopgen/onnx2graph.cpp`, `mlgo_models.py`, `mlgo_train.rb --onnx`) and a measured
  reward (`--reward=timed`).
- uopgen: a framework for learned decisions (`scripts/uopgen/decide.rb`, `decide_onnx.rb`, `docs/notes/uop-decide.md`): decision
  domains, policies, environments and BC-MAX/PPO trainers for any number of actions; the trained policy is an ONNX model that
  the UOp infrastructure runs (`onnx2graph --weights`, the host C renderer, `dlopen`). Domains: fusion (policies are now ONNX
  models) and a per-kernel Hexagon schedule (`--schedule-policy`, `hexagon_schedule*.rb`, measured under qemu-hexagon).
- uopgen: the trainers run their epochs on the UOp infrastructure (`scripts/uopgen/decide_train.cpp`: the policy network as an
  np graph, onnxsim gradients, compiled C, Adam), 3x faster than the Ruby loops with the same results (the Ruby loops remain as
  the fallback and the reference); `build_tool.sh` builds the uopgen C++ tools.
