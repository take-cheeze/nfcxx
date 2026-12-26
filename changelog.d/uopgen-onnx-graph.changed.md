- `scripts/uopgen/targets/onnx_graph.rb`: what the generators that read ONNX share (constants, quantization, windows with `auto_pad`, uses),
  instead of a copy in each of `onnx-nvdla.rb`, `onnx-veryl.rb`, `metis_onnx.rb`, `metis.rb` and `voyager.rb`. The first three now take
  `Constant` nodes and Float16 constants everywhere, and Metis `auto_pad` SAME where the padding is even (`docs/notes/uop-onnx-graph.md`).
