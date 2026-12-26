- nfcuop: custom operators in ONNX-style graphs (`hir::register_custom_op`), in ONNX files, the interpreter and on CUDA GPUs
  (`CudaGraph`), and matrix products on NVIDIA's tensor cores as one of them, whose result the interpreter gives bit by bit
  (`TensorCoreMatMul`, `use_tensor_cores`). See docs/notes/uop-custom-ops.md.
