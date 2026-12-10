- `scripts/uopgen/targets/onnx_dsp.rb` compiles a whole PLaMo 3 decoder layer and its LM head for the Hexagon cDSP without the
  tinygrad fork. `export_q8b.py --std` writes standard ONNX ops (int4 `DequantizeLinear`, `RMSNormalization`,
  `RotaryEmbedding`, `Softmax`, `ArgMax`); after `onnxsim.fuse_dequantize_matmul_nbits`, `compile_nfcxx.rb` lowers them with
  new HVX kernels (`onnx_dsp_ops.rb`): fused elementwise expressions and matmul epilogues, batched matmuls with qf32
  accumulators, RMS norm, RoPE, softmax, argmax, the KV caches updated in place. On the Q8B a layer matches onnxruntime at
  the fork's error level; its non-GEMM kernels take 0.89 ms against the fork's 0.74.
