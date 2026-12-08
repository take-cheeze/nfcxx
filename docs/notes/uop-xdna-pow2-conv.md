# XDNA2 Power-of-Two QDQ Quantization & Conv-to-GEMM Lowering (`UopGen::XdnaPow2Conv`)

Pure-Ruby port of the AMD XDNA2 (AIE2P / Strix Halo) power-of-two quantizer (`scripts/xdna/quantize_pow2_graph.py`), MatMul tile selector (`scripts/xdna/xdna_backend.py`), and static INT8 Conv-to-GEMM lowering (`scripts/xdna/conv_lowering.py`) from `onnx-simplifier`.

## Scope

- **Power-of-two QDQ quantization**:
  - `pow2_up`, `scale_exponent`, `quantize_weights_pow2`, `conv_shift`, `add_exponents`
  - `build_unary_lut`: 256-entry `uint8` (`zero_point = 128`) LUT generator for `SiLU`, `Sigmoid`, `Tanh`, `HardSwish`, `HardSigmoid`, `Relu`, `Clip`, `Gelu`, `Softplus`, `Mish`, `LeakyRelu`, `Erf`
  - `quantize_graph_plan`: graph-level QDQ placement handling Conv/Add+Relu/Clip fusion (`raw_conv`), `Sigmoid -> Mul` SiLU LUT fusion, ShuffleNet `Reshape -> Transpose[0,2,1,3,4] -> Reshape` scale preservation, standalone `BatchNormalization` lowering to 1×1 depthwise Conv, and quantized→float tail boundary
- **MatMul tiling & Conv-to-GEMM lowering**:
  - `select_matmul_tile`, `matmul_kernel_key` (with measured profile overrides and 4×col divisibility validation)
  - `propagate_shapes` (specializing dynamic batch-0 to batch-1, propagating through QDQ, inferring Conv output shapes)
  - `plan_conv_gemm` & `plan_all_convs` (`ConvGemmPlan` with QDQ-transparent ReLU fusion detection, `optimize_small_m` 16-row AIE2P MAC tile, and grouped/depthwise Conv support)

## Running Tests

```bash
tests/uop/xdna/run_pow2_conv.sh
```
