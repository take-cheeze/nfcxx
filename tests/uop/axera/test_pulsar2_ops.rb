#!/usr/bin/env ruby
# frozen_string_literal: true
require "json"
require "stringio"
require_relative "../../../scripts/uopgen/targets/axera_pulsar2_ops"

P2 = UopGen::AxeraPulsar2Ops
$checks = 0

def check(cond, msg = "assertion failed")
  $checks += 1
  abort "FAIL: #{msg}" unless cond
end

# 1. Op support & broken lists
check(P2::AX650_SUPPORTED_OPS.size == 93, "92 documented ops + TopK alias = 93")
check(P2.supported_op?("Conv") && P2.supported_op?("TopK") && P2.supported_op?("Topk"), "supported ops")
check(!P2.supported_op?("LRN") && P2.unsupported_ops(%w[Conv LRN Relu]) == ["LRN"], "LRN unsupported")
check(P2.confirmed_broken_ops(%w[Conv Xor Reciprocal]).keys.sort == %w[Reciprocal Xor], "confirmed broken ops")
check(P2.blocking_ops(%w[Conv If NonZero]) == %w[If NonZero], "blocking ops")
check(P2.below_min_opset?(9) && !P2.below_min_opset?(11), "min opset 11")

# 2. Out-of-band neu mode data key extraction & missing check
info_json = JSON.generate({ "const_data_key" => "npu_params", "sub" => [{ "neu_key" => "node0_b0_neu" }] })
check(P2.referenced_const_data_keys(info_json) == %w[node0_b0_neu npu_params], "referenced_const_data_keys")
check(P2.missing_npu_data([info_json], %w[npu_params]) == ["node0_b0_neu"], "missing_npu_data catches stripped blob")
check(P2.missing_npu_data([info_json], %w[npu_params node0_b0_neu]).empty?, "missing_npu_data empty when intact")

# 3. UopGen::Graph partitioning
g = UopGen::Graph.load(StringIO.new(JSON.generate({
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
part = P2.partition(g)
check(part[:coverage] == :full && part[:supported_nodes] == %w[MatMul Neg], "partition recognizes MatMul + confirmed-working Neg")

puts "tests/uop/axera/test_pulsar2_ops.rb: #{$checks} checks passed"
