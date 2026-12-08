# Axelera Voyager SDK (`UopGen::Voyager`) & MIT TinyEngine (`UopGen::TinyEngine`)

Pure-Ruby ports of:
1. **Axelera Voyager SDK** (`scripts/axelera/voyager_ops.py`, `voyager_op_support_data.py`, `legalize.py`):
   - 31-op opset-17 AIPU support table (`Supported`, prose-only `Constrained`, and rule-`Constrained`).
   - Static constraint evaluator (`evaluate_node`, `evaluate_graph`) covering `Conv`, `ConvTranspose`, `AveragePool`, `MaxPool`, `Gemm`, `HardSigmoid`, `Selu`, `Clip`, `Concat`, `Split`, `Transpose`, `Pad`, `Resize`.
   - Exact legalizer (`legalize!`): `explicit_auto_pad!`, `gemm_transa_to_transpose!`, `maxpool_rowmajor_when_indices_unused!`.
2. **MIT TinyEngine** (`scripts/tinyengine/tinyengine_ops.py`):
   - Zero-fallback ARMv7E-M codegen dispatch checker (`DIRECTLY_SUPPORTED_OPS`, `SKIP_OPS`, `UNSUPPORTED_WITH_REAL_TFLITE_OPCODE`), Conv sole-consumer `Relu`/`Clip` fusion check (`fusable_activation?`), `Add -> Mul -> Mul` squeeze-and-excite window detector (`se_window_mul_names`), `nearest`-only `Resize` gate, and static-shape check.

## Running Tests

```bash
tests/uop/voyager_tinyengine/run_voyager_tinyengine.sh
```
