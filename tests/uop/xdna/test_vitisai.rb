#!/usr/bin/env ruby
# frozen_string_literal: true
require_relative "../../../scripts/uopgen/targets/xdna_vitisai"

V = UopGen::XdnaVitisAI
$checks = 0

def check(cond, msg = "assertion failed")
  $checks += 1
  abort "FAIL: #{msg}" unless cond
end

def check_raises(msg)
  $checks += 1
  raised = false
  begin
    yield
  rescue V::Error
    raised = true
  end
  abort "FAIL: expected UopGen::XdnaVitisAI::Error (#{msg})" unless raised
end

# 1. Conv default materialization through DequantizeLinear (QDQ weight chain)
inits = { "w_q" => { dims: [64, 32, 3, 3], dtype: "int8" }, "s" => { dims: [], dtype: "float32" } }
nodes = [
  { op: "DequantizeLinear", name: "dq_w", inputs: %w[w_q s], outputs: %w[w_f], attrs: {} },
  { op: "Conv", name: "conv0", inputs: %w[x w_f], outputs: %w[y], attrs: {} }
]
msgs_before = V.check_support(nodes: nodes, inputs: [{ name: "x", dtype: "float32" }], outputs: [{ name: "y", dtype: "float32" }], initializers: inits)
check(msgs_before.size == 1 && msgs_before[0].include?("default attributes"), "check_support catches default-attr Conv")

leg = V.legalize_conv_defaults(nodes, inits)
check(leg[:messages].size == 1, "legalize_conv_defaults rewrites conv0")
c_attrs = leg[:nodes][1][:attrs]
check(c_attrs["strides"] == [1, 1] && c_attrs["pads"] == [0, 0, 0, 0] && c_attrs["dilations"] == [1, 1] &&
      c_attrs["kernel_shape"] == [3, 3] && c_attrs["group"] == 1, "materialized Conv attrs exact")
check(V.check_support(nodes: leg[:nodes], inputs: [{ name: "x", dtype: "float32" }], outputs: [{ name: "y", dtype: "float32" }], initializers: inits).empty?, "legalized graph clean")

# 2. LSTM, If, and bf16 checks
bad_msgs = V.check_support(
  nodes: [
    { op: "LSTM", name: "lstm0", inputs: %w[x], outputs: %w[h], attrs: {} },
    { op: "If", name: "if0", inputs: %w[cond], outputs: %w[out], attrs: {} }
  ],
  inputs: [{ name: "x", dtype: "bfloat16" }],
  outputs: [{ name: "out", dtype: "float32" }]
)
check(bad_msgs.size == 3, "check_support flags LSTM + If + bf16")

# 3. split_graph at If boundary with side-input crossing the cut
g_nodes = [
  { op: "Conv", name: "c0", inputs: %w[img w0], outputs: %w[feat], attrs: {} },
  { op: "ReduceSum", name: "r0", inputs: %w[feat], outputs: %w[cond], attrs: {} },
  { op: "If", name: "if0", inputs: %w[cond feat w0 ext], outputs: %w[det], attrs: {} }
]
g_inits = { "w0" => { dims: [8, 3, 3, 3], dtype: "float32" } }
prefix, suffix = V.split_graph(nodes: g_nodes, inputs: %w[img ext], outputs: %w[det], initializers: g_inits, boundary: %w[cond])
check(prefix[:nodes].map { |n| n[:name] } == %w[c0 r0], "prefix holds upstream nodes")
check(suffix[:nodes].map { |n| n[:name] } == %w[if0], "suffix holds post-boundary nodes")
check(prefix[:outputs] == %w[cond feat], "side input feat auto-joins cut")
check(suffix[:inputs] == %w[cond feat ext], "suffix receives cut + external input")
check(prefix[:initializers].key?("w0") && suffix[:initializers].key?("w0"), "shared initializer duplicated to both sides")
check_raises("unknown boundary") { V.split_graph(nodes: g_nodes, inputs: %w[img], outputs: %w[det], boundary: %w[missing]) }

puts "tests/uop/xdna/test_vitisai.rb: #{$checks} checks passed"
