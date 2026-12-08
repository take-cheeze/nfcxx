# WebNN & WebGPU Target Checkers (`UopGen::WebTargets`)

Pure-Ruby port of `onnxsim/webnn_target.py`, `onnxsim/webgpu_target.py`, and `onnxsim/_ep_fragmentation.py` from `onnx-simplifier`.

## Scope

- **EP Fragmentation Estimator (`estimate_fragmentation`, `IslandReport`)**:
  - Estimates connected accelerated islands and device-copy (`Memcpy`) boundary edges around flagged fallback nodes.
- **WebNN (`check_webnn_support`, `estimate_webnn_islands`)**:
  - Flags INT64 graph inputs/outputs (whole-session Core ML/WebNN failure risk) and non-constant `Reshape`/`Expand` shape inputs.
- **WebGPU (`check_webgpu_support`, `estimate_webgpu_islands`)**:
  - Flags `com.microsoft::Attention` with `mask_index`/`past` inputs, 3-D `Conv`/`ConvTranspose`, and `Resize(coordinate_transformation_mode="align_corners")` with constant downsampling `scales < 1.0`.

## Running Tests

```bash
tests/uop/web_targets/run_web_targets.sh
```
