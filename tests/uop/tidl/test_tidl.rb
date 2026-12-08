#!/usr/bin/env ruby
# frozen_string_literal: true

require_relative "../../../scripts/uopgen/targets/tidl"

T = UopGen::Tidl

$passed = 0
def check(cond, msg)
  raise "FAIL: #{msg}" unless cond

  $passed += 1
end

# 1. Blocking ops, dynamic shape, string tensor detection
bad_graph = {
  inputs: ["x"],
  shapes: { "x" => ["batch", 3, 224, 224] },
  dtypes: { "lbl" => "STRING" },
  nodes: [
    { name: "qconv", op_type: "QLinearConv", inputs: %w[x], outputs: %w[a] },
    { name: "nms", op_type: "NonMaxSuppression", inputs: %w[a], outputs: %w[b] },
    { name: "nz", op_type: "NonZero", inputs: %w[b], outputs: %w[c] },
    { name: "loop", op_type: "Loop", inputs: %w[c], outputs: %w[y], attrs: {
      body: [{ name: "seq", op_type: "SequenceConstruct", inputs: %w[c], outputs: %w[s] }]
    } }
  ]
}
check(T.blocking_op_types(bad_graph) == %w[Loop NonMaxSuppression NonZero QLinearConv SequenceConstruct],
      "all 5 blocker categories detected including subgraph recursion")
check(T.has_dynamic_shape?(bad_graph), "symbolic batch flagged as dynamic shape")
check(T.has_string_tensor?(bad_graph), "STRING tensor flagged")

# 2. Decomposed LayerNorm detection & fusion + literal Gelu unfusion to Erf
vit_graph = {
  inputs: ["x"],
  outputs: ["out"],
  opset: 13,
  shapes: { "x" => [1, 16, 64] },
  initializers: {
    "two" => { value: 2.0 },
    "eps" => { value: 1e-5 },
    "gamma" => { shape: [64], value: Array.new(64, 1.0) },
    "beta" => { shape: [64], value: Array.new(64, 0.0) }
  },
  nodes: [
    { name: "m1", op_type: "ReduceMean", inputs: %w[x], outputs: %w[mean], attrs: { axes: [-1], keepdims: 1 } },
    { name: "s1", op_type: "Sub", inputs: %w[x mean], outputs: %w[cent] },
    { name: "p1", op_type: "Pow", inputs: %w[cent two], outputs: %w[sq] },
    { name: "m2", op_type: "ReduceMean", inputs: %w[sq], outputs: %w[var], attrs: { axes: [-1], keepdims: 1 } },
    { name: "a1", op_type: "Add", inputs: %w[var eps], outputs: %w[veps] },
    { name: "sq1", op_type: "Sqrt", inputs: %w[veps], outputs: %w[std] },
    { name: "d1", op_type: "Div", inputs: %w[cent std], outputs: %w[norm] },
    { name: "mul", op_type: "Mul", inputs: %w[norm gamma], outputs: %w[scaled] },
    { name: "add2", op_type: "Add", inputs: %w[scaled beta], outputs: %w[ln_out] },
    { name: "g1", op_type: "Gelu", inputs: %w[ln_out], outputs: %w[out], attrs: { approximate: "none" } }
  ]
}
check(!T.has_dynamic_shape?(vit_graph), "static ViT shape accepted")
check(T.has_decomposed_normalization?(vit_graph), "decomposed LayerNorm flagged before legalize")

counts = T.legalize!(vit_graph)
check(counts == { "fuse_decomposed_layernorm" => 1, "unfuse_gelu_to_erf" => 1 }, "both rules rewrote 1 pattern")
check(!T.has_decomposed_normalization?(vit_graph), "decomposed LayerNorm cleared after fusion")
check(vit_graph[:opset] >= 17, "opset bumped to >= 17 for LayerNormalization")
ops_after = vit_graph[:nodes].map { |n| n[:op_type] }
check(ops_after == %w[LayerNormalization Div Erf Add Mul Mul], "final ops: #{ops_after}")
ln = vit_graph[:nodes][0]
check(ln[:inputs] == %w[x gamma beta] && ln[:outputs] == ["ln_out"] && ln[:attrs][:epsilon] == 1e-5,
      "LayerNormalization folded affine gamma/beta & epsilon")

# 3. Gelu(approximate="tanh") conservatively left alone
tanh_gelu = {
  inputs: ["x"], outputs: ["y"], shapes: { "x" => [1, 8] },
  nodes: [{ name: "g_t", op_type: "Gelu", inputs: %w[x], outputs: %w[y], attrs: { approximate: "tanh" } }]
}
check(T.unfuse_gelu_to_erf!(tanh_gelu) == 0 && tanh_gelu[:nodes][0][:op_type] == "Gelu",
      "approximate=tanh Gelu untouched")

# 4. Decomposed LayerNorm without affine synthesizes ones/zeros
bare_ln = {
  inputs: ["x"], outputs: ["norm"], shapes: { "x" => [1, 32] },
  initializers: { "two" => 2.0, "eps" => 1e-6 },
  nodes: [
    { name: "m1", op_type: "ReduceMean", inputs: %w[x], outputs: %w[mean], attrs: { axes: [-1], keepdims: 1 } },
    { name: "s1", op_type: "Sub", inputs: %w[x mean], outputs: %w[cent] },
    { name: "p1", op_type: "Pow", inputs: %w[cent two], outputs: %w[sq] },
    { name: "m2", op_type: "ReduceMean", inputs: %w[sq], outputs: %w[var], attrs: { axes: [-1], keepdims: 1 } },
    { name: "a1", op_type: "Add", inputs: %w[var eps], outputs: %w[veps] },
    { name: "sq1", op_type: "Sqrt", inputs: %w[veps], outputs: %w[std] },
    { name: "d1", op_type: "Div", inputs: %w[cent std], outputs: %w[norm] }
  ]
}
check(T.fuse_decomposed_layernorm!(bare_ln) == 1, "bare LayerNorm fused")
ln_b = bare_ln[:nodes][0]
check(bare_ln[:initializers][ln_b[:inputs][1]][:shape] == [32], "synthesized scale shape [32]")

puts "tests/uop/tidl/test_tidl.rb: #{$passed} checks passed"
