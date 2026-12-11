- `compile_nfcxx.rb` (`scripts/uopgen/targets/onnx_dsp.rb`, `dsp_graph.rb`, `onnx_model.rb`) reads large external
  initializers when it uses them and packs the int4 weights as it writes `blob.bin`: PLaMo 3's whole decoder (1.39 GB of
  weights) compiles in 0.36 GB of memory instead of 6.9 GB, to the same artifact. `export_q8b.py` writes the int4 weights to
  the external data file as it makes them, keeps one layer's float32 weights at a time, and with `--nbits` emits
  `com.microsoft::MatMulNBits` itself (no onnxsim fusion step): 1.9 GB and 33 s instead of more than 6.9 GB before its save step and over 16 minutes.
