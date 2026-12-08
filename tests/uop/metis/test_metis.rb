#!/usr/bin/env ruby
# frozen_string_literal: true
require "json"
require "stringio"
require_relative "../../../scripts/uopgen/targets/metis"

M = UopGen::Metis
$checks = 0

def check(cond, msg = "assertion failed")
  $checks += 1
  abort "FAIL: #{msg}" unless cond
end

# 1. Op support catalog counts (31 Voyager opset-17 ops)
check(M::OP_SUPPORT.size == 31, "31 Metis AIPU ops")
check(M::SUPPORTED_OPS.include?("Relu") && M::SUPPORTED_OPS.include?("Sigmoid"), "supported ops")
check(M::CONSTRAINED_OPS.include?("Add") && M::CONSTRAINED_OPS.include?("Conv"), "constrained ops")
check(M::PROSE_ONLY_OPS.include?("MatMul") && M::PROSE_ONLY_OPS.include?("Flatten"), "prose-only ops")

# 2. Full AIPU graph: Relu -> Add(x, z) -> Permute -> Pad
g_full = UopGen::Graph.load(StringIO.new(JSON.generate({
  "version" => 1,
  "nodes" => [
    { "op" => "VAR", "dtype" => "float32", "shape" => [1, 64, 56, 56], "arg" => [], "src" => [], "name" => "x" },
    { "op" => "VAR", "dtype" => "float32", "shape" => [1, 64, 56, 56], "arg" => [], "src" => [], "name" => "z" },
    { "op" => "CONST", "dtype" => "float32", "shape" => [1, 64, 56, 56], "arg" => [], "src" => [], "value" => "0x0p+0" },
    { "op" => "MAX", "dtype" => "float32", "shape" => [1, 64, 56, 56], "arg" => [], "src" => [0, 2] },
    { "op" => "ADD", "dtype" => "float32", "shape" => [1, 64, 56, 56], "arg" => [], "src" => [3, 1] },
    { "op" => "PERMUTE", "dtype" => "float32", "shape" => [1, 56, 56, 64], "arg" => [0, 2, 3, 1], "src" => [4] },
    { "op" => "PAD", "dtype" => "float32", "shape" => [1, 58, 58, 64], "arg" => [0, 1, 1, 0, 0, 1, 1, 0], "src" => [5] }
  ],
  "roots" => [6], "inputs" => %w[x z]
})))
p_full = M.partition(g_full)
check(p_full[:coverage] == :full && p_full[:npu_node_fraction] == 1.0, "full AIPU coverage")
check(p_full[:violations].empty?, "no constraint violations")
check(p_full[:supported_nodes] == ["Relu"], "Relu supported")
check(p_full[:constrained_nodes].all? { |c| c[:verdict] == :satisfied }, "all constrained satisfied")

# 3. Violated constraint: same-shape Add with constant operand
g_viol = UopGen::Graph.load(StringIO.new(JSON.generate({
  "version" => 1,
  "nodes" => [
    { "op" => "VAR", "dtype" => "float32", "shape" => [1, 64, 56, 56], "arg" => [], "src" => [], "name" => "x" },
    { "op" => "CONST", "dtype" => "float32", "shape" => [1, 64, 56, 56], "arg" => [], "src" => [], "value" => "0x1p+0" },
    { "op" => "ADD", "dtype" => "float32", "shape" => [1, 64, 56, 56], "arg" => [], "src" => [0, 1] }
  ],
  "roots" => [2], "inputs" => ["x"]
})))
p_viol = M.partition(g_viol)
check(p_viol[:violations] == ["Add"], "const Add violated")

# 4. Partial graph with CPU fallback (Neg) and prose-only MatMul (REDUCE_SUM(MUL))
g_part = UopGen::Graph.load(StringIO.new(JSON.generate({
  "version" => 1,
  "nodes" => [
    { "op" => "VAR", "dtype" => "float32", "shape" => [1, 4, 8], "arg" => [], "src" => [], "name" => "a" },
    { "op" => "VAR", "dtype" => "float32", "shape" => [1, 4, 8], "arg" => [], "src" => [], "name" => "b" },
    { "op" => "MUL", "dtype" => "float32", "shape" => [1, 4, 8], "arg" => [], "src" => [0, 1] },
    { "op" => "REDUCE_SUM", "dtype" => "float32", "shape" => [1, 4, 1], "arg" => [2], "src" => [2] },
    { "op" => "NEG", "dtype" => "float32", "shape" => [1, 4, 1], "arg" => [], "src" => [3] }
  ],
  "roots" => [4], "inputs" => %w[a b]
})))
p_part = M.partition(g_part)
check(p_part[:coverage] == :partial && p_part[:cpu_fallback_op_types] == ["NEG"], "partial + CPU fallback NEG")
check(p_part[:constrained_nodes] == [{ op: "MatMul", verdict: :unknown }], "MatMul prose-only unknown")

# 5. Legalization helpers (same_pads, legalize_op_attrs)
check(M.same_pads("VALID", [5, 5], [3, 3]) == [[0, 0], [0, 0]], "same_pads VALID")
check(M.same_pads("SAME_UPPER", [5, 4], [3, 3], [2, 2]) == [[1, 0], [1, 1]], "same_pads SAME_UPPER")
check(M.same_pads("SAME_LOWER", [5, 4], [3, 3], [2, 2]) == [[1, 1], [1, 0]], "same_pads SAME_LOWER")

leg_conv = M.legalize_op_attrs("Conv", { "auto_pad" => "SAME_UPPER", "strides" => [2, 2] }, input_shape: [1, 3, 5, 4], kernel_shape: [3, 3])
check(leg_conv[:changed] && leg_conv[:attrs]["auto_pad"] == "NOTSET" && leg_conv[:attrs]["pads"] == [1, 0, 1, 1], "legalize Conv auto_pad")

leg_gemm = M.legalize_op_attrs("Gemm", { "transA" => 1, "transB" => 0 })
check(leg_gemm[:changed] && leg_gemm[:attrs]["transA"].zero? && leg_gemm[:insert_transpose_a] == [1, 0], "legalize Gemm transA")

leg_mp_unused = M.legalize_op_attrs("MaxPool", { "storage_order" => 1 }, outputs: ["Y"])
check(leg_mp_unused[:changed] && leg_mp_unused[:attrs]["storage_order"].zero?, "legalize MaxPool unused Indices")

leg_mp_used = M.legalize_op_attrs("MaxPool", { "storage_order" => 1 }, outputs: %w[Y Indices])
check(!leg_mp_used[:changed] && leg_mp_used[:attrs]["storage_order"] == 1, "keep MaxPool used Indices")

puts "#{$checks} checks passed"
