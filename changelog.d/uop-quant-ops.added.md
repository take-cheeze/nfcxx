- nfcuop (`lib/uop`): the ONNX quantization operators in `hir`, in int8: `QuantizeLinear` and `DequantizeLinear` (opset 13 semantics:
  rounding to nearest even and saturation, per tensor or per axis), `MatMulInteger` (int32 output, zero points per tensor, per row of A
  or per column of B) and `QLinearMatMul` (onnxruntime's requantization), with shape inference, lowering, ONNX export and import (INT8
  tensors; `Cast` to INT8). `MatMulInteger` lowers to the int8 matmul that `scripts/uopgen` renders with HVX `vrmpy`. uint8 is refused
  with an error naming the type (nfcuop has no uint8 dtype). Checked by hand, against onnxruntime, and on the C and Hexagon renderers
  (`tests/uop/test_nn.cpp`, `test_onnx.cpp`, `test_hexagon.cpp`).
