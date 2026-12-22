- ONNX to Veryl (prototype): `scripts/onnx-veryl.rb` lowers a chain of int8 `QLinearMatMul` layers, each with an optional
  `Relu`, checked against onnxruntime by `tests/veryl/onnx/run.sh`; `docs/notes/veryl-hls.md`.
