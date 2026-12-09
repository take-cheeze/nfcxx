- `scripts/uopgen/targets/hmx_q4.rb`: the group-wise int4 HMX GEMM that runs `tools/hexagon-llm`'s decoders, ported from the
  tinygrad fork. It holds the kernel header, its hexagon-sim check, the weight packer, the ONNX nibble decoding, the
  absmax / 7 quantizer and fp16 rounding. The packer matches the fork's numpy and the compiled C, and the header compiles for
  Hexagon. `hexagon.yml` now runs every `tests/uop/hmx` check (docs/notes/uop-hmx-q4.md).
