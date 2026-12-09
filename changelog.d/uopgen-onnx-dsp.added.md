- `scripts/uopgen/targets/onnx_dsp.rb` and `tools/hexagon-llm/common/compile_nfcxx.rb`: nfcxx compiles an ONNX model that
  onnxsim has simplified into a Hexagon cDSP graph program, without the tinygrad fork. So far this covers int4
  `com.microsoft::MatMulNBits`, run as the HMX int4 GEMM, with fp32/fp16 conversions at the graph's inputs and outputs. For
  the same models it produces the fork's calls, kernel sources and weight bytes. On the Q8B its programs give bit-identical
  outputs to the fork's (`docs/notes/uop-onnx-dsp.md`).
- `scripts/uopgen/targets/onnx_model.rb`: an ONNX ModelProto reader in Ruby, with no protobuf gem.
