#!/usr/bin/env ruby
# frozen_string_literal: true

require_relative "../../../scripts/uopgen/targets/xdna_graph"

G = UopGen::XdnaGraph

$passed = 0
def check(cond, msg)
  raise "FAIL: #{msg}" unless cond

  $passed += 1
end

# 1. Stem 7x7 Conv + ReLU + MaxPool geometry, descriptor, im2col chunks, and emulation
stem = {
  weights_shape: [16, 3, 7, 7],
  weights: Array.new(16 * 3 * 7 * 7, 1),
  bias: Array.new(16, 0),
  shift: 4,
  in_scale: 2.0**-7,
  in_zero: 128,
  strides: [2, 2],
  pads: [3, 3, 3, 3]
}
geom = G.stem_geometry(stem, image_shape: [1, 3, 32, 32])
check(geom[:k] == 147 && geom[:k_pad] == 152, "stem k=147 padded to k_pad=152")
check(geom[:oh] == 16 && geom[:ow] == 16 && geom[:pixels] == 256 && geom[:chunks] == 4, "stem 16x16 = 4 chunks of 64")

sdesc = G.stem_descriptor(stem, image_shape: [1, 3, 32, 32])
check(sdesc.length == 48 && sdesc[3] == 4 && sdesc[8] == 152 && sdesc[36] == 2, "stem int32[48] descriptor")
check(G.stem_slot_bytes(stem, image_shape: [1, 3, 32, 32]) == 192 + 16 * 152 + 16 * 4, "stem slot bytes")

img = Array.new(3 * 32 * 32, 0.25)
chunks = G.stem_im2col_chunks(img, stem, image_shape: [1, 3, 32, 32])
check(chunks.bytesize == 4 * (152 / 8) * 64 * 8, "im2col chunk byte size exact")
emu = G.emulate_stem(img, stem, image_shape: [1, 3, 32, 32])
check(emu[:shape] == [1, 16, 8, 8] && emu[:data].bytesize == 16 * 8 * 8, "emulate_stem output [1,16,8,8]")
check(emu[:data].bytes.all? { |b| b >= 128 }, "emulate_stem ReLU output >= 128")

# 2. stem_nodes transitive producer tracing
mini_nodes = [
  { op_type: "Constant", name: "c0", inputs: [], outputs: ["w"] },
  { op_type: "QuantizeLinear", name: "q0", inputs: %w[img s z], outputs: ["iq"] },
  { op_type: "DequantizeLinear", name: "dq0", inputs: %w[iq s z], outputs: ["idq"] },
  { op_type: "Conv", name: "conv0", inputs: %w[idq w], outputs: ["c_out"] },
  { op_type: "MaxPool", name: "pool0", inputs: ["c_out"], outputs: ["p_out"] },
  { op_type: "Conv", name: "body0", inputs: ["p_out"], outputs: ["b_out"] }
]
check(G.stem_nodes(mini_nodes, "p_out") == [1, 2, 3, 4], "stem_nodes excludes Constant and stops at p_out")

# 3. General QDQ Graph compilation: Conv+Relu, SiLU LUT, Residual Add, Concat, MaxPool, ShuffleNet, GAP, Host Tail
graph = {
  input_name: "x",
  input_shape: [1, 16, 4, 4],
  outputs: ["y"],
  initializers: {
    "s0" => { value: 2.0**-7 }, "z0" => { value: 128 },
    "ws1" => { value: 2.0**-6 }, "wz1" => { value: 0 }, "w1" => { shape: [16, 16, 3, 3] },
    "s1" => { value: 2.0**-5 }, "z1" => { value: 128 },
    "s2" => { value: 2.0**-5 }, "z2" => { value: 128 },
    "s3" => { value: 2.0**-4 }, "z3" => { value: 128 },
    "sh_perm" => { value: [1, 2, 8, 4, 4] }, "sh_back" => { value: [1, 16, 4, 4] },
    "s4" => { value: 2.0**-4 }, "z4" => { value: 128 },
    "s5" => { value: 2.0**-4 }, "z5" => { value: 128 }
  },
  nodes: [
    { op_type: "QuantizeLinear", name: "q_in", inputs: %w[x s0 z0], outputs: %w[x_q] },
    { op_type: "DequantizeLinear", name: "dq_in", inputs: %w[x_q s0 z0], outputs: %w[x_dq] },
    { op_type: "DequantizeLinear", name: "w1_dq", inputs: %w[w1 ws1 wz1], outputs: %w[w1_f] },
    { op_type: "Conv", name: "conv1", inputs: %w[x_dq w1_f], outputs: %w[c1], attrs: { strides: [1, 1], pads: [1, 1, 1, 1] } },
    { op_type: "Relu", name: "relu1", inputs: %w[c1], outputs: %w[r1] },
    { op_type: "QuantizeLinear", name: "q1", inputs: %w[r1 s1 z1], outputs: %w[r1_q] },
    { op_type: "DequantizeLinear", name: "dq1", inputs: %w[r1_q s1 z1], outputs: %w[r1_dq] },
    # SiLU = Sigmoid(r1_dq) * r1_dq -> single LUT job
    { op_type: "Sigmoid", name: "sig1", inputs: %w[r1_dq], outputs: %w[sg1] },
    { op_type: "Mul", name: "mul1", inputs: %w[r1_dq sg1], outputs: %w[silu1] },
    { op_type: "QuantizeLinear", name: "q2", inputs: %w[silu1 s2 z2], outputs: %w[silu1_q] },
    { op_type: "DequantizeLinear", name: "dq2", inputs: %w[silu1_q s2 z2], outputs: %w[silu1_dq] },
    # Residual Add(silu1_dq, r1_dq) -> Q
    { op_type: "Add", name: "add1", inputs: %w[silu1_dq r1_dq], outputs: %w[a1] },
    { op_type: "QuantizeLinear", name: "q3", inputs: %w[a1 s3 z3], outputs: %w[a1_q] },
    { op_type: "DequantizeLinear", name: "dq3", inputs: %w[a1_q s3 z3], outputs: %w[a1_dq] },
    # Channel shuffle -> cgather job
    { op_type: "Reshape", name: "sh_r1", inputs: %w[a1_dq sh_perm], outputs: %w[sr1] },
    { op_type: "Transpose", name: "sh_tr", inputs: %w[sr1], outputs: %w[st1], attrs: { perm: [0, 2, 1, 3, 4] } },
    { op_type: "Reshape", name: "sh_r2", inputs: %w[st1 sh_back], outputs: %w[sr2] },
    { op_type: "QuantizeLinear", name: "q4", inputs: %w[sr2 s4 z4], outputs: %w[sr2_q] },
    { op_type: "DequantizeLinear", name: "dq4", inputs: %w[sr2_q s4 z4], outputs: %w[sr2_dq] },
    # GlobalAveragePool -> gap job
    { op_type: "GlobalAveragePool", name: "gap1", inputs: %w[sr2_dq], outputs: %w[g1] },
    { op_type: "QuantizeLinear", name: "q5", inputs: %w[g1 s5 z5], outputs: %w[g1_q] },
    { op_type: "DequantizeLinear", name: "dq5", inputs: %w[g1_q s5 z5], outputs: %w[g1_dq] },
    # Host tail Softmax
    { op_type: "Softmax", name: "head_sm", inputs: %w[g1_dq], outputs: %w[y] }
  ]
}

compiled = G.compile_graph(graph, reuse_slots: true)
check(compiled.host_jobs.empty?, "4x4x16 fits on device (0 host jobs)")
check(compiled.jobs.map(&:kind) == %w[conv lut add cgather gap], "emitted job kinds: #{compiled.jobs.map(&:kind)}")
check(compiled.jobs[0].relu && compiled.jobs[0].shift == 8, "conv1 fused Relu with shift 8")
check(compiled.jobs[1].lut_ops == %w[Sigmoid Mul], "SiLU compiled into 1 LUT job")
check(compiled.jobs[2].ea == -1 && compiled.jobs[2].eb == -1, "Add scale exponents (-5 - -4 = -1)")
check(compiled.jobs[3].chan_spec.length == 16 && compiled.jobs[3].chan_spec[1] == [0, 8], "ShuffleNet channel permutation")
check(compiled.jobs[4].out_layout.pixels == 1 && compiled.jobs[4].shift == 4, "GAP shift = log2(16) = 4")
check(compiled.boundaries.key?("g1_q"), "boundary readback at g1_q before Softmax")
check(compiled.host_nodes.map(&:first).include?("head_sm"), "Softmax scheduled in host tail")
check(compiled.slot_count <= 4, "slot reuse keeps arena compact (slots=#{compiled.slot_count})")

# 4. Large-map automatic host offload (> REGION_BYTES = 512 per core)
big_graph = {
  input_name: "x",
  input_shape: [1, 16, 20, 20], # output 10x10 = 100 px * 8 B = 800 B > REGION_BYTES (512 B)
  outputs: ["y"],
  initializers: {
    "s0" => { value: 2.0**-7 }, "z0" => { value: 128 },
    "s1" => { value: 2.0**-7 }, "z1" => { value: 128 }
  },
  nodes: [
    { op_type: "QuantizeLinear", name: "q0", inputs: %w[x s0 z0], outputs: %w[x_q] },
    { op_type: "DequantizeLinear", name: "dq0", inputs: %w[x_q s0 z0], outputs: %w[x_dq] },
    { op_type: "MaxPool", name: "mp0", inputs: %w[x_dq], outputs: %w[m0], attrs: { kernel_shape: [2, 2], strides: [2, 2], pads: [0, 0, 0, 0] } },
    { op_type: "QuantizeLinear", name: "q1", inputs: %w[m0 s1 z1], outputs: %w[m0_q] },
    { op_type: "DequantizeLinear", name: "dq1", inputs: %w[m0_q s1 z1], outputs: %w[y] }
  ]
}
big_c = G.compile_graph(big_graph)
check(big_c.host_jobs.length == 1 && big_c.jobs.empty?, "oversized 16x16 map automatically offloaded to host_jobs")

puts "tests/uop/xdna/test_graph.rb: #{$passed} checks passed"
