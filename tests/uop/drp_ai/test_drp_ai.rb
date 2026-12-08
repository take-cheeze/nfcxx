#!/usr/bin/env ruby
# frozen_string_literal: true

require_relative "../../../scripts/uopgen/targets/drp_ai"

D = UopGen::DrpAi

$passed = 0
def check(cond, msg)
  raise "FAIL: #{msg}" unless cond

  $passed += 1
end

# 1. TVM v0.8 convert map size & membership
check(D::DRP_AI_TVM_IMPORTABLE_OPS.length == 159, "exact 159 TVM v0.8 ONNX ops")
check(D.importable?("Conv") && D.importable?("HardSigmoid") && D.importable?("Softplus"), "core ops importable")
check(!D.importable?("HardSwish") && !D.importable?("Mish") && !D.importable?("LayerNormalization") && !D.importable?("Gelu"),
      "newer ONNX ops absent from TVM v0.8")

# 2. Whole-graph import gate and primitive decomposition
graph = {
  initializers: { "gamma" => { shape: [64] }, "beta" => { shape: [64] } },
  nodes: [
    { name: "c0", op_type: "Conv", inputs: %w[x w0], outputs: %w[t0] },
    { name: "hs", op_type: "HardSwish", inputs: %w[t0], outputs: %w[t1] },
    { name: "ms", op_type: "Mish", inputs: %w[t1], outputs: %w[t2] },
    { name: "ln", op_type: "LayerNormalization", inputs: %w[t2 gamma beta], outputs: %w[t3], attrs: { axis: -1, epsilon: 1e-5 } },
    { name: "gl", op_type: "Gelu", inputs: %w[t3], outputs: %w[y], attrs: { approximate: "none" } }
  ]
}

before = D.check_importable(graph)
check(!before[:importable], "graph initially unimportable by TVM v0.8")
check(before[:unimportable_ops] == %w[Gelu HardSwish LayerNormalization Mish], "4 unimportable ops flagged")

counts = D.legalize!(graph)
check(counts["legalize_via_primitives"] == 4, "all 4 ops decomposed")
after = D.check_importable(graph)
check(after[:importable] && after[:unimportable_ops].empty?, "graph 100% importable after legalization")
check(graph[:nodes].any? { |n| n[:op_type] == "HardSigmoid" }, "HardSwish -> HardSigmoid + Mul")
check(graph[:nodes].any? { |n| n[:op_type] == "Softplus" }, "Mish -> Softplus + Tanh + Mul")
check(graph[:nodes].any? { |n| n[:op_type] == "ReduceMean" }, "LayerNormalization -> ReduceMean/Sub/Pow/Sqrt/Div/Mul/Add")
check(graph[:nodes].any? { |n| n[:op_type] == "Erf" }, "Gelu -> Div/Erf/Add/Mul/Mul")

# 3. Fail-closed behavior on unknown custom op
unknown_g = { nodes: [{ name: "u0", op_type: "DeformConv", inputs: %w[x w], outputs: %w[y] }] }
check(D.legalize_via_primitives!(unknown_g) == 0, "DeformConv left untouched (fail-closed)")
check(!D.check_importable(unknown_g)[:importable], "DeformConv remains unimportable")

puts "tests/uop/drp_ai/test_drp_ai.rb: #{$passed} checks passed"
