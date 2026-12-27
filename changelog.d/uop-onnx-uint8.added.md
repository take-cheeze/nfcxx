uop's ONNX reader takes uint8 quantization with its zero points given (onnxruntime's default), reading such tensors as int8 less by 128, and `Flatten`,
`GlobalAveragePool`, one-element `Clip` bounds and a scalar zero point beside a one-element scale.
