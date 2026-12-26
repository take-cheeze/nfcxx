- `CoreMLOptions::weight_bits`: the weights of matmuls in 8 bits, or in 4 for `ANEModule`, for the Apple Neural Engine. A 1 x 4096 x 4096
  product takes 0.35 or 0.22 ms instead of 0.57 (`docs/notes/uop-coreml.md`).
- `ANEModule::build(program, state)` keeps a state, such as a KV cache, on the Neural Engine between runs; `run_raw`, `read` and `write`.
- `tests/uop/metal/stock.sh` times the Metal back end beside MPS, MPSGraph, Accelerate and MLX (`docs/notes/uop-metal.md`).
