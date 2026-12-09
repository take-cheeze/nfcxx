# WebGPU Codegen Metadata (`UopGen::WebgpuCodegen`) & Export Backends (`UopGen::ExportBackends`)

Pure-Ruby ports of:
- **WebGPU / WebNN Kernel Metadata, Splicer, Tuning & UOp Codec** (`scripts/uopgen/targets/webgpu_codegen.rb`):
  - `onnxsim.webgpu_kernel` JSON schema (`Binding`, `Step`, `Spec`, non-finite float sentinel encoding, `attach_webgpu_kernel!`/`read_webgpu_kernel`/`list_webgpu_kernels`)
  - `split_model` & `split_around_node` single-node graph splicer with automatic side-input threading
  - `KernelCandidates` tuning variant selector
  - Safe whitelisted `tinygrad.uop` UOp DAG ↔ ONNX JSON codec (`uop_dag_to_graph`, `graph_to_uop_dag`)
- **CPU & Export Backends** (`scripts/uopgen/targets/export_backends.rb`):
  - **XNNPACK** v1 standalone C Subgraph codegen (`generate_xnnpack_c`, NHWC 4D emission, layout-safe `Reshape`/`Flatten` check, verified with C11 `-Wall -Wextra -Werror`)
  - **TensorRT 2:4 Sparsity**: `convert_matmul_to_gemm!` (2D direct swap + general-rank flatten/unflatten scaffold)
  - **RustNN W3C WebNN** (82 ops), **Core ML MIL** (75 ops + int64 saturation), and **TFLite** (65 ops) op-support checkers

## Running Tests
```bash
tests/uop/webgpu_exports/run_webgpu_exports.sh
```
