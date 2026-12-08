#!/usr/bin/env ruby
# frozen_string_literal: true

require "tmpdir"
require "open3"
require_relative "../../../scripts/uopgen/targets/xdna_fusion"

F = UopGen::XdnaFusion

$passed = 0
def check(cond, msg)
  raise "FAIL: #{msg}" unless cond

  $passed += 1
end

# 1. QDQ ResNet fusion planning (Conv+Relu, Gemm+Relu, boundary vs internal QDQ, unsupported op reporting)
resnet_graph = {
  inputs: ["img"],
  outputs: ["logits"],
  initializers: {
    "w1" => [64, 3, 3, 3], "b1" => [64],
    "w2" => [64, 64, 3, 3], "b2" => [64],
    "w_fc" => [10, 64], "b_fc" => [10],
    "s0" => [1], "z0" => [1], "s1" => [1], "z1" => [1],
    "s2" => [1], "z2" => [1], "s3" => [1], "z3" => [1]
  },
  shapes: { "img" => [0, 3, 8, 8] },
  nodes: [
    { op_type: "QuantizeLinear", name: "q_in", inputs: %w[img s0 z0], outputs: %w[img_q] },
    { op_type: "DequantizeLinear", name: "dq_in", inputs: %w[img_q s0 z0], outputs: %w[img_dq] },
    { op_type: "Conv", name: "conv1", inputs: %w[img_dq w1 b1], outputs: %w[c1],
      attrs: { strides: [1, 1], pads: [1, 1, 1, 1] } },
    { op_type: "QuantizeLinear", name: "q1", inputs: %w[c1 s1 z1], outputs: %w[c1_q] },
    { op_type: "DequantizeLinear", name: "dq1", inputs: %w[c1_q s1 z1], outputs: %w[c1_dq] },
    { op_type: "Relu", name: "relu1", inputs: %w[c1_dq], outputs: %w[r1] },
    { op_type: "QuantizeLinear", name: "q2", inputs: %w[r1 s2 z2], outputs: %w[r1_q] },
    { op_type: "DequantizeLinear", name: "dq2", inputs: %w[r1_q s2 z2], outputs: %w[r1_dq] },
    { op_type: "Conv", name: "conv2", inputs: %w[r1_dq w2 b2], outputs: %w[c2],
      attrs: { strides: [1, 1], pads: [1, 1, 1, 1] } },
    { op_type: "Add", name: "res_add", inputs: %w[c2 r1_dq], outputs: %w[a2] },
    { op_type: "Relu", name: "relu2", inputs: %w[a2], outputs: %w[r2] },
    { op_type: "GlobalAveragePool", name: "gap", inputs: %w[r2], outputs: %w[g2] },
    { op_type: "Flatten", name: "flat", inputs: %w[g2], outputs: %w[f2], attrs: { axis: 1 } },
    { op_type: "Gemm", name: "fc", inputs: %w[f2 w_fc b_fc], outputs: %w[fc_out], attrs: { transB: 1 } },
    { op_type: "QuantizeLinear", name: "q_out", inputs: %w[fc_out s3 z3], outputs: %w[fc_q] },
    { op_type: "DequantizeLinear", name: "dq_out", inputs: %w[fc_q s3 z3], outputs: %w[logits] }
  ]
}

rplan = F.plan_qdq_resnet(resnet_graph)
check(rplan.total_nodes == 16, "total_nodes == 16")
check(rplan.semantic_nodes == 8, "semantic_nodes == 8")
check(rplan.boundary_qdq_nodes == [0, 15], "boundary QDQ at indices 0 and 15")
check(rplan.internal_qdq_nodes == 6, "internal QDQ count == 6")
check(rplan.unsupported_ops.empty?, "no unsupported ops in ResNet body")
check(rplan.fusions[0].kernel_kind == "conv_relu_int8" && rplan.fusions[0].node_indices == [2, 5],
      "Conv1+Relu1 fused across QDQ")
check(rplan.estimated_dispatches == 7, "estimated dispatches reduced from 8 -> 7")
check(rplan.fusion_reduction_percent == 12.5, "fusion reduction = 12.5%")

# 2. Connected Graph-Region partitioning and tensor-lifetime peak-live-bytes estimation
regions = F.plan_graph_regions(resnet_graph)
check(regions.length == 1, "ResNet forms 1 connected GraphRegion")
reg = regions[0]
check(reg.node_indices == [2, 5, 8, 9, 10, 11, 12, 13], "region contains all 8 semantic body ops")
check(reg.input_values == ["img"], "region input is graph input img")
check(reg.output_values == ["fc_out"], "region output is fc_out (before boundary DQ)")
check(reg.constant_values.include?("w1") && reg.constant_values.include?("w_fc"), "constants tracked")
check(reg.peak_live_bytes && reg.peak_live_bytes > 0, "peak_live_bytes computed (#{reg.peak_live_bytes})")
check(reg.device_lowering_gaps.include?("device_resident_conv_outputs"), "lowering gaps recorded")

# 3. Unsupported op splits graph into 2 disconnected regions
split_graph = {
  inputs: ["x"],
  outputs: ["y"],
  initializers: { "w1" => [8, 8, 1, 1], "w2" => [8, 8, 1, 1] },
  shapes: { "x" => [1, 8, 4, 4] },
  nodes: [
    { op_type: "Conv", name: "c1", inputs: %w[x w1], outputs: %w[t1] },
    { op_type: "Softmax", name: "sm", inputs: %w[t1], outputs: %w[t2] },
    { op_type: "Conv", name: "c2", inputs: %w[t2 w2], outputs: %w[y] }
  ]
}
rplan_split = F.plan_qdq_resnet(split_graph)
check(rplan_split.unsupported_ops == ["Softmax"], "Softmax flagged as unsupported")
regs_split = F.plan_graph_regions(split_graph)
check(regs_split.length == 2, "unsupported op splits into 2 regions")
check(regs_split[0].output_values == ["t1"] && regs_split[1].input_values == ["t2"],
      "split region boundaries match Softmax cut")

# 4. AIE2P kernel stub emission
stub = F.emit_aie2p_kernel_stub
check(stub.include?("#include <aie_api/aie.hpp>"), "stub includes aie_api")
check(stub.include?("aie::mmul<8, 8, 8, int8, int8>"), "stub uses 8x8x8 int8 AIE2P mmul")
check(stub.include?('extern "C" void layer_engine_step'), "stub exports layer_engine_step")

# 5. Compile & run C++17 host test against emitted descriptor header
cxx = %w[clang++ g++].find { |c| system("which #{c} >/dev/null 2>&1") }
check(!cxx.nil?, "C++ compiler available for descriptor header test")
Dir.mktmpdir do |dir|
  hdr_path = File.join(dir, "layer_engine_desc.hpp")
  cpp_path = File.join(dir, "test_desc.cpp")
  bin_path = File.join(dir, "test_desc")
  File.write(hdr_path, F.emit_descriptor_header)
  File.write(cpp_path, <<~CPP)
    #include <cassert>
    #include <cstring>
    #include "layer_engine_desc.hpp"

    int main() {
      using namespace xdna_engine;
      static_assert(DESC_BYTES == 192, "DESC_BYTES");
      static_assert(D_NB == 18, "D_NB");
      static_assert(D_KSZ == 36, "D_KSZ");

      uint8_t slot[512] = {};
      int32_t words[DESC_WORDS] = {};
      words[D_NBP] = 2;
      words[D_NCP] = 4;
      words[D_W] = 8;
      words[D_H] = 8;
      words[D_OW] = 4;
      words[D_OH] = 4;
      words[D_S] = 2;
      words[D_MODE] = MODE_CONV_GATHER;
      words[D_NTAPS] = 9;
      for (int i = 0; i < 9; ++i) words[D_TAP0 + i] = i;
      words[D_NB] = 1;
      words[D_SHIFT] = 6;
      words[D_RELU] = 1;
      words[D_BIAS] = 64;
      words[D_CLAMP] = 127;
      std::memcpy(slot, words, DESC_BYTES);

      int32_t bias0 = 42;
      std::memcpy(slot + DESC_BYTES + 64, &bias0, sizeof(bias0));

      LayerDesc L = load_layer_desc(slot);
      assert(L.nbp == 2 && L.ncp == 4 && L.ow == 4 && L.oh == 4);
      assert(L.op == 16 && L.t_out == 2);
      assert(L.mode == MODE_CONV_GATHER && L.taps[8] == 8);
      assert(L.bias[0] == 42);
      // Round-half-to-even checks
      assert(rse_shift(6, 2) == 2);   // 1.5 -> 2 (even)
      assert(rse_shift(10, 2) == 2);  // 2.5 -> 2 (even)
      assert(rse_shift(-10, 2) == -2);
      assert(rse_shift(11, 2) == 3);
      return 0;
    }
  CPP
  out, status = Open3.capture2e(cxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-I", dir, cpp_path, "-o", bin_path)
  check(status.success?, "C++17 descriptor header compile failed: #{out}")
  run_out, run_status = Open3.capture2e(bin_path)
  check(run_status.success?, "C++17 descriptor header run failed: #{run_out}")
end

puts "tests/uop/xdna/test_fusion.rb: #{$passed} checks passed"
