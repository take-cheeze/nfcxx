#!/usr/bin/env ruby
# frozen_string_literal: true

require_relative "../../../scripts/uopgen/targets/voyager"
require_relative "../../../scripts/uopgen/targets/tinyengine"

V = UopGen::Voyager
TE = UopGen::TinyEngine

$passed = 0
def check(cond, msg)
  raise "FAIL: #{msg}" unless cond

  $passed += 1
end

# === 1. Axelera Voyager SDK checks & legalizer ===
check(V::OP_LEVEL.length == 31, "31 Voyager opset-17 entries (8 Supported + 4 prose + 19 rule-constrained)")

vg = {
  shapes: { "x" => [1, 16, 7, 7], "m" => [1, 16, 4, 4] },
  initializers: { "w" => { shape: [32, 16, 3, 3] } },
  nodes: [
    { name: "c0", op_type: "Conv", inputs: %w[x w], outputs: %w[c_out],
      attrs: { auto_pad: "SAME_UPPER", strides: [2, 2] } },
    { name: "mp", op_type: "MaxPool", inputs: %w[m], outputs: %w[mp_out],
      attrs: { auto_pad: "VALID", kernel_shape: [2, 2], strides: [2, 2], storage_order: 1 } },
    { name: "fc", op_type: "Gemm", inputs: %w[a b], outputs: %w[fc_out], attrs: { transA: 1 } },
    { name: "mm", op_type: "MatMul", inputs: %w[q k], outputs: %w[att] },
    { name: "sm", op_type: "LayerNormalization", inputs: %w[att], outputs: %w[y] }
  ]
}

before = V.evaluate_graph(vg)
check(before[0][:status] == "violated", "Conv auto_pad=SAME_UPPER violated")
check(before[1][:status] == "violated" && before[1][:reasons].length == 2, "MaxPool auto_pad + storage_order violated")
check(before[2][:status] == "violated", "Gemm transA=1 violated")
check(before[3][:status] == "unverified", "MatMul is prose-only unverified")
check(before[4][:status] == "cpu_fallback", "LayerNormalization falls back to CPU")

counts = V.legalize!(vg)
check(counts == { "explicit_auto_pad" => 2, "gemm_transA_to_transpose" => 1, "maxpool_rowmajor_when_indices_unused" => 1 },
      "all 3 Voyager rules fired")
check(vg[:nodes][0][:attrs][:auto_pad] == "NOTSET" && vg[:nodes][0][:attrs][:pads] == [1, 1, 1, 1],
      "Conv SAME_UPPER [7,7] k=3 s=2 -> pads [1,1,1,1]")
check(vg[:nodes][1][:attrs][:storage_order] == 0 && vg[:nodes][1][:attrs][:pads] == [0, 0, 0, 0],
      "MaxPool VALID + row-major legalized")
after = V.evaluate_graph(vg)
check(after[0][:status] == "ok" && after[1][:status] == "ok", "Conv and MaxPool now ok")
check(vg[:nodes][2][:op_type] == "Transpose" && vg[:nodes][3][:op_type] == "Gemm" && vg[:nodes][3][:attrs][:transA] == 0,
      "Gemm transA=1 lowered to Transpose(perm=[1,0]) + Gemm(transA=0)")

# Grouped Conv > 128 effective kernel area violation
big_dw = { name: "dw_big", op_type: "Conv", inputs: %w[x w], outputs: %w[y], attrs: { group: 16, dilations: [2, 2] } }
res_dw = V.evaluate_node(big_dw, shapes: { "w" => [16, 1, 7, 7] }) # (6*2+1)^2 = 169 >= 128
check(res_dw[:status] == "violated", "grouped Conv effective kernel 13x13=169 >= 128 rejected")

# === 2. MIT TinyEngine checks ===
te_good = {
  inputs: ["x"],
  shapes: { "x" => [1, 3, 64, 64] },
  nodes: [
    { name: "c0", op_type: "Conv", inputs: %w[x w0], outputs: %w[c0_out] },
    { name: "r0", op_type: "Clip", inputs: %w[c0_out], outputs: %w[r0_out] }, # sole immediate consumer of Conv -> fused
    { name: "se_add", op_type: "Add", inputs: %w[r0_out three], outputs: %w[a0] },
    { name: "se_m1", op_type: "Mul", inputs: %w[a0 inv6], outputs: %w[m1] },
    { name: "se_m2", op_type: "Mul", inputs: %w[r0_out m1], outputs: %w[m2] }, # Add->Mul->Mul SE gate -> allowed
    { name: "rs", op_type: "Resize", inputs: %w[m2], outputs: %w[rs_out], attrs: { mode: "nearest" } },
    { name: "sh", op_type: "Reshape", inputs: %w[rs_out], outputs: %w[y] }
  ]
}
check(TE.blocking_ops(te_good).empty?, "TinyEngine accepts Conv+Clip, Add->Mul->Mul SE gate, nearest Resize, Reshape")
check(TE.skip_op_nodes(te_good) == ["sh"], "Reshape flagged in skip_op_nodes")
check(!TE.has_dynamic_shape?(te_good), "static shape ok")

te_bad = {
  inputs: ["x"],
  shapes: { "x" => ["N", 3, 64, 64] },
  nodes: [
    { name: "c0", op_type: "Conv", inputs: %w[x w0], outputs: %w[c0_out] },
    { name: "r0", op_type: "Relu", inputs: %w[c0_out], outputs: %w[r0_out] },
    { name: "add_res", op_type: "Add", inputs: %w[c0_out r0_out], outputs: %w[a_out] }, # c0_out has 2 consumers -> Relu not fusable!
    { name: "sig", op_type: "Sigmoid", inputs: %w[a_out], outputs: %w[s_out] },
    { name: "swish_mul", op_type: "Mul", inputs: %w[a_out s_out], outputs: %w[m_out] }, # standalone Mul -> blocked
    { name: "rs_lin", op_type: "Resize", inputs: %w[m_out], outputs: %w[y], attrs: { mode: "linear" } }
  ]
}
check(TE.blocking_op_types(te_bad) == %w[Mul Relu Resize Sigmoid],
      "TinyEngine blocks non-fusable Relu, standalone Mul, linear Resize, and Sigmoid")
check(TE.has_dynamic_shape?(te_bad), "symbolic N flagged as dynamic shape")

puts "tests/uop/voyager_tinyengine/test_voyager_tinyengine.rb: #{$passed} checks passed"
