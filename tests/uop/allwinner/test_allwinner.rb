#!/usr/bin/env ruby
# frozen_string_literal: true

require_relative "../../../scripts/uopgen/targets/allwinner"

A = UopGen::Allwinner

$passed = 0
def check(cond, msg)
  raise "FAIL: #{msg}" unless cond

  $passed += 1
end

# 1. Documented op table & platform map
check(A::DOCUMENTED_ONNX_OPS.include?("Conv") && A::DOCUMENTED_ONNX_OPS.include?("Reciprocal"), "documented Acuity ops")
check(!A::DOCUMENTED_SET["LayerNormalization"] && !A::DOCUMENTED_SET["Gelu"] && !A::DOCUMENTED_SET["Div"],
      "LayerNormalization/Gelu/Div absent from Allwinner table")
check(A.platform_optimize("a733") == "VIP9000NANODI_PLUS_PID0X1000003B", "a733 VIP9000 optimize ID")

# 2. Transformer rewrite: LayerNormalization (fp16-safe max-scaled) + Gelu(none & tanh) + Div(const & dynamic) + RMSNorm
g = {
  opset: 17,
  outputs: ["y"],
  dtypes: { "x" => "FLOAT", "a" => "FLOAT", "b" => "FLOAT", "c" => "FLOAT", "d" => "FLOAT", "i_in" => "INT64" },
  initializers: {
    "gamma" => { shape: [64], dtype: "FLOAT" },
    "beta"  => { shape: [64], dtype: "FLOAT" },
    "two"   => { shape: [], value: 2.0, dtype: "FLOAT" },
    "eps"   => { shape: [], value: 1e-6, dtype: "FLOAT" },
    "k_div" => { shape: [], value: 8.0, dtype: "FLOAT" }
  },
  nodes: [
    { name: "ln", op_type: "LayerNormalization", inputs: %w[x gamma beta], outputs: %w[a], attrs: { axis: -1, epsilon: 1e-5 } },
    { name: "g_erf", op_type: "Gelu", inputs: %w[a], outputs: %w[b], attrs: { approximate: "none" } },
    { name: "g_tanh", op_type: "Gelu", inputs: %w[b], outputs: %w[c], attrs: { approximate: "tanh" } },
    { name: "div_c", op_type: "Div", inputs: %w[c k_div], outputs: %w[d] },
    { name: "div_d", op_type: "Div", inputs: %w[d a], outputs: %w[e] },
    # RMSNorm pattern: Pow(2) -> ReduceMean([-1]) -> Add(eps) -> Sqrt -> Reciprocal -> Mul(e, .)
    { name: "rm_p", op_type: "Pow", inputs: %w[e two], outputs: %w[r_sq] },
    { name: "rm_m", op_type: "ReduceMean", inputs: %w[r_sq], outputs: %w[r_v], attrs: { axes: [-1], keepdims: 1 } },
    { name: "rm_a", op_type: "Add", inputs: %w[r_v eps], outputs: %w[r_ve] },
    { name: "rm_s", op_type: "Sqrt", inputs: %w[r_ve], outputs: %w[r_st] },
    { name: "rm_r", op_type: "Reciprocal", inputs: %w[r_st], outputs: %w[r_inv] },
    { name: "rm_mul", op_type: "Mul", inputs: %w[e r_inv], outputs: %w[r_out] },
    { name: "fin", op_type: "Mul", inputs: %w[r_out gamma], outputs: %w[y] }
  ]
}
check(!A.undocumented(g).empty?, "undocumented ops before rewrite")
_, stats = A.rewrite!(g, norm_scaling: "max")
check(stats["LayerNormalization"] == 1 && stats["Gelu"] == 2 && stats["Div(const)"] == 1 && stats["Div"] == 1 && stats["RMSNorm"] == 1,
      "all rewrite counters exact: #{stats}")
check(A.undocumented(g).empty?, "zero undocumented ops remain after rewrite")
check(g[:nodes].any? { |n| n[:op_type] == "ReduceMax" }, "fp16-safe max-scaling emits ReduceMax")

# 3. Large dimension warning (> 8191)
big_g = {
  shapes: { "logits" => [1, 32_000] },
  nodes: [{ name: "sm", op_type: "Softmax", inputs: %w[logits], outputs: %w[probs] }]
}
check(A.large_dims(big_g).length == 1, "large_dims flags 32000 > 8191 Softmax")

# 4. Hybrid layers parser & NBG manifest
hl = A.parse_hybrid_layers("# comment\nlayer_0: dynamic_fixed_point-i16\nlayer_1: float16\n")
check(hl == [["layer_0", "dynamic_fixed_point-i16"], ["layer_1", "float16"]], "parse_hybrid_layers")
man = A.build_nbg_manifest(platform: "a733", quant: "pcq", n_calib: 32, n_hybrid: 2)
check(man[:target][:optimize] == "VIP9000NANODI_PLUS_PID0X1000003B" && man[:quantization][:hybrid_layers] == 2,
      "build_nbg_manifest")

# 5. Acuity quantization math (dfp_fl, fq_affine, fq_dfp, to_bf16)
check(A.dfp_fl(1.0, bits: 16) == 15 && A.dfp_fl(2.5, bits: 16) == 13, "dfp_fl fractional length")
fq = A.fq_affine([-1.0, 0.0, 1.0], -1.0, 1.0, bits: 8)
check((fq[1] - 0.0).abs < 1e-5 && (fq[2] - 1.0).abs < 0.01, "fq_affine preserves zero and endpoints")
check((A.to_bf16(1.5) - 1.5).abs < 1e-6 && (A.to_bf16(3.1415926) - 3.140625).abs < 1e-6, "to_bf16 IEEE RNE")

puts "tests/uop/allwinner/test_allwinner.rb: #{$passed} checks passed"
