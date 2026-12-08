# XDNA2 QDQ Fusion Planner, Graph Regions & AIE2P Descriptor Emitter (`UopGen::XdnaFusion`)

Pure-Ruby port of the AMD XDNA2 (AIE2P / Strix Halo) ResNet QDQ fusion planner (`scripts/xdna/resnet_plan.py`), connected graph-region & tensor-lifetime planner (`scripts/xdna/graph_fusion.py`), and AIE2P layer-engine C++ descriptor ABI (`scripts/xdna/kernels/layer_engine.cc`) from `onnx-simplifier`.

## Scope

- **QDQ ResNet Fusion Planner (`plan_qdq_resnet`, `ResNetPlan`, `ResNetFusion`)**:
  - Treats internal `QuantizeLinear`/`DequantizeLinear` nodes as quantized edges while distinguishing graph-boundary Q/DQ nodes.
  - Fuses `Conv + Relu` (`conv_relu_int8`) and `Gemm + Relu` (`gemm_relu_int8`) across transparent Q/DQ chains and reports unsupported ops and dispatch reduction percentage.
- **Connected Graph-Region & Tensor-Lifetime Planner (`plan_graph_regions`, `infer_value_metadata`, `GraphRegion`)**:
  - Partitions supported `BODY_OPS` into maximal connected subgraphs over QDQ-transparent semantic edges.
  - Infers intermediate tensor shapes & byte widths across `Conv`, `Gemm`, `MaxPool`, `AveragePool`, `GlobalAveragePool`, `Flatten`, `Reshape`, `Transpose`, `Concat`, and QDQ ops, then computes sweep-line `peak_live_bytes` and `device_lowering_gaps`.
- **AIE2P Descriptor ABI & Kernel Stub Emitter (`emit_descriptor_header`, `emit_aie2p_kernel_stub`)**:
  - Generates a C++17 header defining the `192 B` descriptor enum (`D_NBP..D_KSZ`), `EngineMode`, `LayerDesc`, `load_layer_desc`, and `rse_shift` (verified with `-Wall -Wextra -Werror` on host C++17), plus the `<aie_api/aie.hpp>` `aie::mmul<8, 8, 8, int8, int8>` kernel stub.

## Running Tests

```bash
tests/uop/xdna/run_fusion.sh
```
