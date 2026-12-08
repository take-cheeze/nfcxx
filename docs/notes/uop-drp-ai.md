# Renesas RZ/V DRP-AI TVM Import Gate & Legalizer (`UopGen::DrpAi`)

Pure-Ruby port of Renesas RZ/V DRP-AI TVM (Apache TVM v0.8 Relay ONNX frontend) import gating and primitive-op legalization from `onnx-simplifier` (`scripts/renesas/drp_ai_tvm_ops.py`, `tvm_v08_onnx_frontend_op_support_data.py`, `legalize.py`).

## Scope

- Exact 159-op `TVM_V08_ONNX_CONVERT_MAP_OPS` (`DRP_AI_TVM_IMPORTABLE_OPS`) scraped from `apache/tvm` `v0.8`.
- `check_importable(graph)` / `unimportable_nodes(graph)`: whole-graph TVM v0.8 frontend import gate.
- `legalize!(graph, rules:)`: fail-closed decomposition of `HardSwish`, `Mish`, `LayerNormalization`, and `Gelu` into TVM-v0.8-importable ONNX primitives.

## Running Tests

```bash
tests/uop/drp_ai/run_drp_ai.sh
```
