# Rockchip RKNN / RV1106 NPU Target Checker (`UopGen::Rknn`)

Pure-Ruby port of Rockchip RKNN Toolkit2 2.3.2 / RV1106 (Luckfox Pico) static compatibility checks from `onnx-simplifier` (`scripts/rknn/rv1106_compat.py`), with platform profiles for `rv1106`, `rk3588`, and `rk1820` (RKNN3).

## Scope

- Published op tables: `UNSUPPORTED_OPS`, `UNSUPPORTED_CUSTOM_OPS` (`com.microsoft::MatMulNBits`), `PARTIAL_OPS`, `SUPPORTED_OPS`.
- `check_rv1106(graph, platform: "rv1106")`: validates Conv groups, pool stride limits (`<= 8` on RV1106), `Resize` modes (`nearest`/`linear`), block-wise INT4 `DequantizeLinear`, partial-op warnings (`GRU`, `LogSoftmax`, `RoiAlign`, `Slice`, `Softmax`, `Concat`), and RV1106 `batch == 1` warnings.
- `partition_graph(graph, platform:)`: splits graphs into `:npu` vs `:cpu` segments around hard errors/unknown ops.

## Running Tests

```bash
tests/uop/rknn/run_rknn.sh
```
