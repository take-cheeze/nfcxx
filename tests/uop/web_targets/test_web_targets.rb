#!/usr/bin/env ruby
# frozen_string_literal: true

require_relative "../../../scripts/uopgen/targets/web_targets"

W = UopGen::WebTargets

$passed = 0
def check(cond, msg)
  raise "FAIL: #{msg}" unless cond

  $passed += 1
end

# 1. WebNN: INT64 boundary + non-constant Reshape/Expand + island fragmentation
webnn_graph = {
  inputs: %w[ids x],
  outputs: %w[y],
  dtypes: { "ids" => "INT64", "x" => "FLOAT", "y" => "FLOAT" },
  initializers: { "fixed_sh" => [1, 16] },
  nodes: [
    { name: "c0", op_type: "Conv", inputs: %w[x w0], outputs: %w[t0] },
    { name: "sh_dyn", op_type: "Shape", inputs: %w[t0], outputs: %w[dyn_shape] },
    { name: "r_dyn", op_type: "Reshape", inputs: %w[t0 dyn_shape], outputs: %w[t1] }, # flagged!
    { name: "r_const", op_type: "Reshape", inputs: %w[t1 fixed_sh], outputs: %w[t2] }, # constant -> ok
    { name: "c1", op_type: "Relu", inputs: %w[t2], outputs: %w[y] }
  ]
}
nn_msgs = W.check_webnn_support(webnn_graph)
check(nn_msgs.length == 2, "WebNN flags 1 INT64 input + 1 dynamic Reshape (got #{nn_msgs.length})")
check(nn_msgs[0].include?("INT64") && nn_msgs[1].include?("r_dyn"), "WebNN messages identify ids and r_dyn")

nn_rep = W.estimate_webnn_islands(webnn_graph)
check(nn_rep.island_count == 2, "r_dyn splits graph into 2 WebNN islands (got #{nn_rep.island_count})")
check(nn_rep.boundary_edge_count == 3, "r_dyn touches 3 boundary edges (c0->r_dyn, sh_dyn->r_dyn, r_dyn->r_const)")
check(nn_rep.flagged_node_names == ["r_dyn"], "flagged node name is r_dyn")

# 2. WebGPU: Attention mask_index/past, Conv3d, Resize align_corners downsampling
webgpu_graph = {
  initializers: {
    "w3d" => { shape: [16, 8, 3, 3, 3] },
    "scales_down" => { value: [1.0, 1.0, 0.5, 0.5] },
    "scales_up" => { value: [1.0, 1.0, 2.0, 2.0] }
  },
  nodes: [
    { name: "att_ok", domain: "com.microsoft", op_type: "Attention", inputs: %w[x w b], outputs: %w[a0] },
    { name: "att_mask", domain: "com.microsoft", op_type: "Attention", inputs: %w[a0 w b mask past_kv], outputs: %w[a1] },
    { name: "c3d", op_type: "Conv", inputs: %w[a1 w3d], outputs: %w[c0] },
    { name: "rs_down", op_type: "Resize", inputs: ["c0", "", "scales_down"], outputs: %w[r0],
      attrs: { coordinate_transformation_mode: "align_corners" } },
    { name: "rs_up", op_type: "Resize", inputs: ["r0", "", "scales_up"], outputs: %w[y],
      attrs: { coordinate_transformation_mode: "align_corners" } }
  ]
}
check(W.check_webgpu_attention_support(webgpu_graph).length == 1, "Attention with mask_index+past flagged (att_ok clean)")
check(W.check_webgpu_conv3d_support(webgpu_graph).length == 1, "Conv3d flagged from W initializer rank 5")
check(W.check_webgpu_resize_support(webgpu_graph).length == 1, "Resize align_corners downsample flagged (upsample clean)")
check(W.check_webgpu_support(webgpu_graph).length == 3, "check_webgpu_support aggregates all 3 gaps")

gpu_rep = W.estimate_webgpu_islands(webgpu_graph)
check(gpu_rep.island_count == 2, "WebGPU islands = 2 (att_ok and rs_up separated by 3 flagged nodes)")
check(gpu_rep.boundary_edge_count == 2, "2 boundary edges (att_ok->att_mask, rs_down->rs_up)")
check(gpu_rep.flagged_node_names == %w[att_mask c3d rs_down], "flagged nodes exact")

# 3. Clean graph has 0 messages and 1 contiguous island
clean_g = {
  inputs: %w[x], outputs: %w[y], dtypes: { "x" => "FLOAT", "y" => "FLOAT" },
  initializers: { "w" => { shape: [8, 8, 3, 3] } },
  nodes: [
    { name: "c0", op_type: "Conv", inputs: %w[x w], outputs: %w[t0] },
    { name: "r0", op_type: "Relu", inputs: %w[t0], outputs: %w[y] }
  ]
}
check(W.check_webnn_support(clean_g).empty? && W.check_webgpu_support(clean_g).empty?, "clean 2D CNN has 0 warnings")
check(W.estimate_webgpu_islands(clean_g).island_count == 1 && W.estimate_webgpu_islands(clean_g).boundary_edge_count == 0,
      "clean graph forms 1 contiguous island with 0 copy boundaries")

puts "tests/uop/web_targets/test_web_targets.rb: #{$passed} checks passed"
