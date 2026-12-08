# XDNA2 Graph-to-Engine Compiler & Stem Pool Planner (`UopGen::XdnaGraph`)

Pure-Ruby port of the AMD XDNA2 (AIE2P / Strix Halo) QDQ graph compiler (`scripts/xdna/layer_engine_graph.py`) and on-device stem Conv+MaxPool planner (`scripts/xdna/stem_pool.py`) from `onnx-simplifier`.

## Scope

- **Stem im2col + MaxPool (`stem_geometry`, `stem_descriptor`, `stem_im2col_chunks`, `emulate_stem`, `stem_nodes`)**:
  - Lowers a 7×7 stride-2 stem Conv + ReLU + 3×3 stride-2 MaxPool into 64-pixel im2col chunks (`K` padded to multiple of 8), `int32[48]` descriptors, and bit-exact integer emulation.
- **General QDQ Graph Compiler (`compile_graph`, `Compiled`, `JobPlan`, `Tensor`, `Entry`)**:
  - Compiles quantized CNN graphs into `host_jobs` (oversized high-res layers exceeding `REGION_BYTES = 512` per core or `SLOT_BYTES = 16384`), device `jobs`, host-to-engine `entries`, readback `boundaries`, and `host_nodes`.
  - Lowers `Conv` (1×1/3×3/depthwise with slot-overflow channel splitting `split_dw`, fused `Relu`/`Clip`/residual `Add`), `Add`, `MaxPool`, `GlobalAveragePool` (`gap`), `Concat` (`copy` with per-source scale exponents), ShuffleNet `Reshape→Transpose[0,2,1,3,4]→Reshape` (`cgather`), and pointwise/SiLU (`Sigmoid→Mul`) chains (`lut`), followed by liveness slot reuse (`assign_slots`).

## Running Tests

```bash
tests/uop/xdna/run_graph.sh
```
