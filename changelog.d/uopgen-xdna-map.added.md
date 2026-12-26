- `scripts/uopgen/targets/xdna_map.rb` generates the element-wise kernels of the XDNA2 launches from an expression (SiLU,
  GELU, ReLU, tanh, products and sums), in place of the hand-written SwiGLU, with the same bits and speed. The planner pads
  widths that are not multiples of 512, and the ONNX import reads Gemma 3 (`docs/notes/uop-xdna-chain.md`). Builds made
  before this must be built again.
