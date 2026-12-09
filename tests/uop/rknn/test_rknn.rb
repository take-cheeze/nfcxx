#!/usr/bin/env ruby
# frozen_string_literal: true

require_relative "../../../scripts/uopgen/targets/rknn"

R = UopGen::Rknn

$passed = 0
def check(cond, msg)
  raise "FAIL: #{msg}" unless cond

  $passed += 1
end

# 1. Clean CNN graph passes RV1106 with zero errors/warnings
clean = {
  shapes: { "x" => [1, 3, 224, 224] },
  nodes: [
    { name: "c0", op_type: "Conv", inputs: %w[x w0 b0], outputs: %w[t0], attrs: { group: 1 } },
    { name: "r0", op_type: "Relu", inputs: %w[t0], outputs: %w[t1] },
    { name: "p0", op_type: "MaxPool", inputs: %w[t1], outputs: %w[y], attrs: { strides: [2, 2] } }
  ]
}
check(R.check_rv1106(clean).empty?, "clean batch=1 Conv+Relu+MaxPool has 0 findings")

# 2. Unsupported ops, custom INT4 MatMulNBits, block_size DQ, pool stride > 8, cubic Resize, unknown op
bad = {
  shapes: { "x" => [4, 16, 32, 32] },
  nodes: [
    { name: "mm4", op_type: "MatMulNBits", domain: "com.microsoft", inputs: %w[x w], outputs: %w[a] },
    { name: "nms", op_type: "NonMaxSuppression", inputs: %w[a], outputs: %w[b] },
    { name: "pool_big", op_type: "MaxPool", inputs: %w[b], outputs: %w[c], attrs: { strides: [16, 16] } },
    { name: "res_cubic", op_type: "Resize", inputs: %w[c], outputs: %w[d], attrs: { mode: "cubic" } },
    { name: "dq_blk", op_type: "DequantizeLinear", inputs: %w[d s z], outputs: %w[e], attrs: { block_size: 32 } },
    { name: "dw_conv", op_type: "Conv", inputs: %w[x w], outputs: %w[f], attrs: { group: 16 } },
    { name: "mystery", op_type: "FutureOp2099", inputs: %w[f], outputs: %w[y] }
  ]
}
f = R.check_rv1106(bad)
errors = f.select { |x| x.level == "error" }.map(&:node)
warns = f.select { |x| x.level == "warning" }.map(&:node)
unknowns = f.select { |x| x.level == "unknown" }.map(&:node)
check(errors == %w[mm4 nms pool_big res_cubic dq_blk], "5 hard errors flagged: #{errors}")
check(warns.include?("dw_conv") && warns.count("dw_conv") == 2, "dw_conv emits grouped + batch!=1 warnings")
check(unknowns == ["mystery"], "unknown op reported as unknown")

# 3. RK1820 (RKNN3) allows block-wise INT4 & stride 16
f_rk1820 = R.check_rv1106(bad, platform: "rk1820")
err_1820 = f_rk1820.select { |x| x.level == "error" }.map(&:node)
check(!err_1820.include?("dq_blk") && !err_1820.include?("pool_big") && !err_1820.include?("mm4"),
      "rk1820 permits block INT4, MatMulNBits, and stride-16 pool")

# 4. Graph partitioner splits around unsupported ops
mixed = {
  shapes: { "x" => [1, 8, 8, 8] },
  nodes: [
    { name: "c1", op_type: "Conv", inputs: %w[x w1], outputs: %w[t1] },
    { name: "r1", op_type: "Relu", inputs: %w[t1], outputs: %w[t2] },
    { name: "ein", op_type: "Einsum", inputs: %w[t2], outputs: %w[t3] },
    { name: "c2", op_type: "Conv", inputs: %w[t3 w2], outputs: %w[y] }
  ]
}
part = R.partition_graph(mixed)
check(part[:segments].map { |s| s[:target] } == %i[npu cpu npu], "partition splits around Einsum")
check(part[:segments][0][:node_indices] == [0, 1] && part[:segments][2][:node_indices] == [3], "segment indices exact")

puts "tests/uop/rknn/test_rknn.rb: #{$passed} checks passed"
