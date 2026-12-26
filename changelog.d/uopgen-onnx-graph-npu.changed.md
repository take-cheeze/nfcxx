- `scripts/uopgen/targets/onnx_dsp.rb` (Hexagon) and `xdna_chain_onnx.rb` read ONNX constants, quantization, windows and a value's readers
  through `onnx_graph.rb`, as the other generators do. Hexagon now takes `Constant` nodes for quantized weights and int4 codes too, and
  refuses a `DequantizeLinear` of a constant whose scales do not fit its axis; XDNA takes them, and infinite Float16 bounds, in a `Clip`
  (`docs/notes/uop-onnx-graph.md`).
