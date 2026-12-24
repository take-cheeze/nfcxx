- `scripts/onnx-nvdla.rb` runs quantized ONNX networks on the NVDLA-style module: chains of convolutions, fully connected layers and pooling, as
  onnxruntime's quantizer writes them. The model zoo's `mnist-12-int8` takes 0.82 ms an image on the Tang Nano 20K
  (`docs/notes/veryl-nvdla.md`).
