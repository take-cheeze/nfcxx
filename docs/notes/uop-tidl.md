# TI EdgeAI / TIDL NPU Checker & Legalizer (`UopGen::Tidl`)

Pure-Ruby port of TI EdgeAI / TIDL (C7x-MMA Jacinto/Sitara TDA4x, AM62A/68A) op-support heuristics and graph legalization rewrites from `onnx-simplifier` (`scripts/edgeai/tidl_ops.py`, `scripts/edgeai/legalize.py`).

## Scope

- **Compatibility checks**:
  - `blocking_ops` / `blocking_op_types`: flags control flow (`If`/`Loop`/`Scan`), `Sequence`/`Optional` ops, data-dependent shape ops (`NonZero`/`Unique`/`Compress`), host-only `NonMaxSuppression`, and QOperator fused-integer ops (`QLinearConv`, etc., since TIDL requires ONNX QDQ).
  - `has_dynamic_shape?`, `has_string_tensor?`, `has_decomposed_normalization?`.
- **Legalization rules (`legalize!`)**:
  - `fuse_decomposed_layernorm!`: collapses `ReduceMean(axes=[-1],keepdims=1)`/`Sub`/`Pow(2)`/`ReduceMean`/`Add(eps)`/`Sqrt`/`Div` (+ optional affine `Mul`/`Add`) into `LayerNormalization` (`TIDL_LayerNormLayer`).
  - `unfuse_gelu_to_erf!`: expands exact opset-20 `Gelu(approximate="none")` into the 5-node `Div`/`Erf`/`Add`/`Mul`/`Mul` sequence matched by TIDL's ViT importer.

## Running Tests

```bash
tests/uop/tidl/run_tidl.sh
```
