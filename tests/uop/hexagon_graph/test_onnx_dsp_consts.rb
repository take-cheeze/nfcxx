#!/usr/bin/env ruby
# frozen_string_literal: true
# scripts/uopgen/targets/onnx_dsp.rb's constants (onnx_graph.rb): a network whose constants are in Constant nodes is the same program, byte
# for byte, as with initializers; and scales that do not fit are refused. The values are test_onnx_dsp_conv.rb's. No compiler needed
require_relative "conv_harness"

program = lambda do |model|
  c = OD.capture(model)[0]
  [c.calls.map { |k| [k.name, k.src, k.args, k.outs] }, c.regions.map { |r| [r.nbytes, r.data.is_a?(Proc) ? r.data.call : r.data] }]
end
moved = lambda do |model|
  g = model.graph
  nodes = g.initializers.map { |name, t| OM::Node.new("Constant", "", name, [], [name], { "value" => t }) }
  OM::Model.new(model.ir_version, model.opsets, OM::Graph.new("g", nodes + g.nodes, {}, g.inputs, g.outputs, []))
end
same = lambda do |what, net, out, dims, call|
  m = net.model(out, dims)
  want = program.(m)
  check(want[0].any? { |k| k[0].start_with?(call) }, "#{what}: no #{call} in #{want[0].map(&:first)}")
  check(program.(moved.(m)) == want, "#{what}: its constants in Constant nodes give another program")
end

# 8 bits: weights with a scale for each channel, biases, scales, zero points, a Reshape's shape
n = Net.new(1, 3, 20, 22)
a = n.q(n.relu(n.conv8(n.q("x", 0.03, 100), 0.03, 3, 32, 7, s: 2)), 0.03, 0)
b = n.q(n.op("GlobalAveragePool", [n.q(n.conv8(a, 0.03, 32, 64, 3, s: 2), 0.04, 110)]), 0.03, 128)
o = n.op("Gemm", [n.q(n.reshape(b, 1, 64), 0.03, 128), n.fixed(OM::INT8, [10, 64], Array.new(640) { RNG.rand(255) - 127 }, 0.002), n.const([10], noise(10))], transB: 1)
same.("8 bits", n, n.q(o, 0.02, 128), [1, 10], "hmx_q8conv")
# 8-bit weights in a network that is not: read as floats
n = Net.new(1, 32, 6, 6)
o = n.op("Conv", ["x", n.fixed(OM::INT8, [32, 32, 1, 1], Array.new(1024) { RNG.rand(255) - 127 }, Array.new(32) { |i| 0.01 * (i + 1) })], kernel_shape: [1, 1])
same.("8-bit weights of an fp16 convolution", n, o, [1, 32, 6, 6], "hmx_conv")
n = Net.new(1, 32, 6, 6)
same.("fp16", n, n.relu6(n.conv("x", 32, 32, 3)), [1, 32, 6, 6], "hmx_conv")

# auto_pad is the pads it stands for
pads = lambda do |**how|
  n = Net.new(1, 32, 7, 8)
  program.(n.model(n.op("MaxPool", ["x"], kernel_shape: [3, 3], strides: [2, 2], **how), [1, 32, 4, 4]))
end
check(pads.(auto_pad: "SAME_UPPER") == pads.(pads: [1, 0, 1, 1]) && pads.(auto_pad: "SAME_LOWER") == pads.(pads: [1, 1, 1, 0]), "SAME")

n = Net.new(1, 32, 6, 6)
o = n.op("Conv", ["x", n.fixed(OM::INT8, [32, 32, 1, 1], [1] * 1024, [0.1] * 3)], kernel_shape: [1, 1])
check(refused(n, o, [1, 32, 6, 6])&.include?("scales of 3"), "3 scales for 32 channels")
puts "test_onnx_dsp_consts: #{$checks} checks passed"
