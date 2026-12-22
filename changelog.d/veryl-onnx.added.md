- ONNX to Veryl (prototype): `scripts/onnx-veryl.rb` lowers an int8 `QLinearMatMul` with an optional `Relu`, checked against
  onnxruntime by `tests/veryl/onnx/run.sh`; `docs/notes/veryl-hls.md`.
