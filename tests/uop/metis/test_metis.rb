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

puts "#{$checks} checks passed"
