#!/usr/bin/env ruby
# frozen_string_literal: true

require_relative "../../../scripts/uopgen/targets/xdna_pow2_conv"

P = UopGen::XdnaPow2Conv

$passed = 0
def check(cond, msg)
  raise "FAIL: #{msg}" unless cond

  $passed += 1
end

# 1. Power-of-two rounding & exponent math
check(P.pow2_up(1.0) == 1.0, "pow2_up(1.0) = 1.0")
check(P.pow2_up(0.3) == 0.5, "pow2_up(0.3) = 0.5")
check(P.pow2_up(0.0) > 0.0, "pow2_up(0.0) clamped above zero")
check(P.scale_exponent(0.125) == -3, "scale_exponent(1/8) = -3")
check(P.conv_shift(2.0**-7, 2.0**-6, 2.0**-5) == 8, "conv_shift = -5 - (-13) = 8")
check(P.add_exponents(2.0**-4, 2.0**-6, 2.0**-5) == [1, -1], "add_exponents")

# 2. Power-of-two int8 weight & bias quantization
qw = P.quantize_weights_pow2([-1.0, 0.5, 0.0, 1.0], [0.25, -0.5], 2.0**-7)
check(qw[:ws] == 2.0**-6, "w_scale = 2^-6 for absmax 1.0 (1.0/127 <= 2^-6)")
check(qw[:wq] == [-64, 32, 0, 64], "wq exact pow2 int8 values")
check(qw[:bs] >= qw[:acc_scale], "bias scale >= acc_scale")
check(qw[:wz] == 0 && qw[:bz] == 0, "symmetric zero points")

# 3. Unary 256-entry LUT builder (SiLU, ReLU, Clip)
silu_lut = P.build_unary_lut("SiLU", 2.0**-5, 2.0**-5)
check(silu_lut.length == 256, "LUT has 256 entries")
check(silu_lut[128] == 128, "SiLU(0) = 0 -> u8 128")
check(silu_lut[128 + 32] > 128 + 20, "SiLU(1.0) ~ 0.731 > 0.625")
clip_lut = P.build_unary_lut("Clip", 2.0**-4, 2.0**-4, min_val: 0.0, max_val: 6.0)
check(clip_lut[0] == 128 && clip_lut[255] == 128 + 96, "Clip(0, 6) LUT bounds")

# 4. Graph-level pow2 quantization plan: Conv+Relu fusion, SiLU LUT fusion, ShuffleNet, BN->DW, float tail
nodes = [
  { op_type: "Conv", name: "conv0", inputs: %w[x w0 b0], outputs: %w[c0] },
  { op_type: "Relu", name: "relu0", inputs: %w[c0], outputs: %w[r0] },
  { op_type: "Sigmoid", name: "sig0", inputs: %w[r0], outputs: %w[s0] },
  { op_type: "Mul", name: "mul0", inputs: %w[r0 s0], outputs: %w[m0] },
  { op_type: "BatchNormalization", name: "bn0", inputs: %w[m0 g0 bt0 mn0 vr0], outputs: %w[b_out] },
  { op_type: "Reshape", name: "shuf_r1", inputs: %w[b_out sh1], outputs: %w[sr1] },
  { op_type: "Transpose", name: "shuf_tr", inputs: %w[sr1], outputs: %w[st1], attrs: { perm: [0, 2, 1, 3, 4] } },
  { op_type: "Reshape", name: "shuf_r2", inputs: %w[st1 sh2], outputs: %w[sr2] },
  { op_type: "CustomDecode", name: "yolo_head", inputs: %w[sr2], outputs: %w[y] }
]
absmax = { "x" => 1.0, "c0" => 4.0, "r0" => 4.0, "m0" => 3.5, "b_out" => 2.0, "sr2" => 2.0 }
inits = %w[w0 b0 g0 bt0 mn0 vr0 sh1 sh2]
qplan = P.quantize_graph_plan(nodes, absmax: absmax, inputs: ["x"], outputs: ["y"], initializers: inits)
check(qplan[:fused_act] == [["conv0", "relu0"]], "Conv+Relu fused (c0 left raw)")
check(!qplan[:scales].key?("c0") && qplan[:scales].key?("r0"), "c0 skipped, r0 quantized")
check(qplan[:fused_silu] == [["sig0", "mul0"]], "Sigmoid+Mul detected as single SiLU LUT")
check(!qplan[:scales].key?("s0") && qplan[:scales].key?("m0"), "SiLU internal sigmoid left unquantized")
check(qplan[:bn_lowered_to_dw_conv] == ["bn0"], "standalone BN lowered to 1x1 DW Conv")
check(qplan[:channel_shuffles] == [["shuf_r1", "shuf_tr", "shuf_r2"]], "ShuffleNet 3-op channel shuffle")
check(qplan[:scales]["sr2"] == qplan[:scales]["b_out"], "channel shuffle preserves input scale")
check(qplan[:float_ops] == ["yolo_head"], "unsupported tail copied into float region")

# 5. MatMul tile selection & kernel key
check(P.select_matmul_tile("i8", 256, 64, 512, columns: 8) == [64, 64, 64], "large i8 GEMM picks 64x64x64")
check(P.select_matmul_tile("i8", 128, 32, 256, columns: 8) == [32, 32, 32], "divisible i8 GEMM picks 32x32x32")
prof = { "i8:256x64x512:c8" => [64, 32, 64] }
check(P.select_matmul_tile("i8", 256, 64, 512, columns: 8, profile: prof) == [64, 32, 64], "profile override honored")
check(P.matmul_kernel_key("int8", 256, 64, 512, columns: 8, output_dtype: "int32") == "matmul_i8_oi32_m64k64n64_c8",
      "matmul_kernel_key formatting")

# 6. Static Conv-to-GEMM lowering with QDQ transparency and fused ReLU
conv_graph = {
  nodes: [
    { op_type: "QuantizeLinear", name: "q0", inputs: %w[in s0 z0], outputs: %w[in_q] },
    { op_type: "DequantizeLinear", name: "dq0", inputs: %w[in_q s0 z0], outputs: %w[in_dq] },
    { op_type: "Conv", name: "conv1", inputs: %w[in_dq w1 b1], outputs: %w[c1],
      attrs: { strides: [2, 2], pads: [1, 1, 1, 1], dilations: [1, 1], group: 1 } },
    { op_type: "QuantizeLinear", name: "q1", inputs: %w[c1 s1 z1], outputs: %w[c1_q] },
    { op_type: "DequantizeLinear", name: "dq1", inputs: %w[c1_q s1 z1], outputs: %w[c1_dq] },
    { op_type: "Relu", name: "relu1", inputs: %w[c1_dq], outputs: %w[out] }
  ],
  shapes: { "in" => [0, 64, 16, 16] }, # dynamic batch 0 -> specialized to 1
  initializers: { "w1" => [128, 64, 3, 3], "b1" => [128] },
  outputs: ["out"]
}
plans = P.plan_all_convs(conv_graph, optimize_small_m: true)
check(plans.length == 1, "plan_all_convs found 1 Conv")
p0 = plans[0]
check(p0.input_shape == [1, 64, 16, 16], "batch-0 specialized to batch-1")
check(p0.output_shape == [1, 128, 8, 8], "Conv output shape inferred")
check(p0.gemm_shape == [64, 576, 128], "GEMM shape M=64, K=64*3*3=576, N=128")
check(p0.fused_relu && p0.kernel == "conv_im2col_gemm_int8_relu", "fused Relu across QDQ")
check(p0.tile[0] == 16, "optimize_small_m selects M-tile 16 when M <= 64")
check(p0.has_bias && p0.output_elements == 128 * 8 * 8, "bias flag & output_elements")

# 7. Public Conv output suppresses Relu fusion
pub_graph = conv_graph.merge(outputs: %w[c1 out])
p_pub = P.plan_conv_gemm(pub_graph, 2)
check(!p_pub.fused_relu && p_pub.kernel == "conv_im2col_gemm_int8", "public Conv output disables Relu fusion")

# 8. Depthwise / grouped Conv lowering
dw_graph = {
  nodes: [
    { op_type: "Conv", name: "dw", inputs: %w[x w], outputs: %w[y],
      attrs: { strides: [1, 1], pads: [1, 1, 1, 1], group: 32 } }
  ],
  shapes: { "x" => [1, 32, 8, 8] },
  initializers: { "w" => [32, 1, 3, 3] },
  outputs: ["y"]
}
p_dw = P.plan_conv_gemm(dw_graph, 0)
check(p_dw.groups == 32 && p_dw.gemm_shape == [64, 9, 1] && !p_dw.has_bias, "depthwise grouped Conv plan")

puts "tests/uop/xdna/test_pow2_conv.rb: #{$passed} checks passed"
