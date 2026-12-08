# Allwinner A733 / VeriSilicon Acuity NPU (`UopGen::Allwinner`)

Pure-Ruby port of Allwinner A733/T527/V853 NPU operator support, FP16-safe transformer rewriter, NBG manifest config, and Acuity quantization math from `onnx-simplifier` (`scripts/allwinner/{npu_rewrite.py,compile_nbg.py,transformer_accuracy/quantsim.py}`).

## Scope
- `DOCUMENTED_ONNX_OPS` (Allwinner NPU operator-support list v1.5), `undocumented`, `large_dims` (`SIZE_LIMIT = 8191`).
- `rewrite!(graph, norm_scaling: "max"|"none")`: rewrites `LayerNormalization`, `RMSNorm` (`Pow(2)->ReduceMean->Add->Sqrt->Reciprocal/Div->Mul`), `Gelu` (`none` & `tanh`), and float `Div` using fp16-safe max-scaled normalization (`NORM_FLOOR = 2^-14`).
- `PLATFORM_OPTIMIZE`, `QUANT_SCHEMES`, `parse_hybrid_layers`, `build_nbg_manifest`.
- Acuity quantization helpers: `dfp_fl`, `fq_affine`, `fq_dfp`, `to_bf16`.

## Running Tests
```bash
tests/uop/allwinner/run_allwinner.sh
```
