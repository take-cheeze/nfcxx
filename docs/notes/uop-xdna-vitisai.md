# AMD Ryzen AI / Vitis AI EP Legalizer & Splitter (`scripts/uopgen/targets/xdna_vitisai.rb`)

`UopGen::XdnaVitisAI` ports `onnxsim/vitisai_target.py` to Ruby (zero
Python/ONNX dependency):

- `resolve_weight_dims` / `legalize_conv_defaults`: materializes explicit
  `strides`, `pads`, `dilations`, `kernel_shape`, and `group` on `Conv` nodes
  (following `DequantizeLinear` QDQ weight chains) to avoid Vitis AI XIR
  `conv2d` `SIGABRT`.
- `check_support`: flags default-attribute `Conv`, `LSTM` (session segfault),
  `If` (MLIR lowering abort), and `bfloat16` tensors (`INVALID_GRAPH`).
- `split_graph`: partitions a graph into `(prefix, suffix)` at boundary tensors,
  auto-promoting side inputs crossing the cut and duplicating shared initializers.

Test: `tests/uop/xdna/run_vitisai.sh`.
