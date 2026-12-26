#!/usr/bin/env ruby
# frozen_string_literal: true
# Convolutional graphs through scripts/uopgen/targets/onnx_dsp.rb and onnx_dsp_conv.rb without a board: which kernels they become, and
# (CLANG, e.g. clang-19) the whole program compiled for this machine, its HVX intrinsics and HMX instructions written in C, against the
# ONNX ops done plainly in double precision. The emulated HMX refuses a read across a 256 KB page of VTCM. Every region ends at an unmapped
# page. qf32 and qf16 are plain floats here; speed and their rounding need a board.
require_relative "conv_harness"

# ***** a step's operands fit VTCM, for every shape of a ResNet or a MobileNet *****
[[392, 7, 2], [98, 18, 2], [25, 36, 4], [7, 72, 8], [2, 144, 16], [98, 1, 3], [1, 40, 32], [1, 64, 32], [392, 1, 3], [1568, 9, 2], [7, 32, 64]].each do |m, k, n|
  p = CV.plan(m, k, n)
  check(p.tiles <= CV::VTCM_KB / 2 - CV::TABLES && p.rows <= m && p.cols <= n && 2 * p.cols * 256 <= CV::TABLES * CV::TILE, "plan of #{[m, k, n]}: #{p}")
end
check(CV.f16([1.0, -2.5, 65_504.0, 1e-7, 6.0e-8, 0.1, 1.0009765625, 1.00048828125, 1.00146484375].pack("e*")) == [0x3C00, 0xC100, 0x7BFF, 2, 1, 0x2E66, 0x3C01, 0x3C00, 0x3C02], "fp16")
check((CV.f16([7e4].pack("e")) rescue "no") == "no", "a weight past fp16's range is refused")

# ***** what a graph becomes *****
def resnet(images = 1)
  n = Net.new(images, 3, 20, 22)
  a = n.op("MaxPool", [n.relu(n.conv("x", 3, 32, 7, s: 2))], kernel_shape: [3, 3], strides: [2, 2], pads: [1, 1, 1, 1])
  b = n.relu(n.op("Add", [n.conv(n.relu(n.conv(a, 32, 32, 3)), 32, 32, 3), a]))
  c = n.conv(n.relu(n.conv(b, 32, 64, 3, s: 2)), 64, 64, 3)
  d = n.relu(n.op("Add", [c, n.conv(b, 32, 64, 1, s: 2)]))
  e = n.op("Flatten", [n.op("GlobalAveragePool", [d])], axis: 1)
  [n, n.op("Gemm", [e, n.const([10, 64], noise(640, 0.2)), n.const([10], noise(10))], alpha: 1.0, beta: 1.0, transB: 1)]
end
net, out = resnet
names = OD.capture(net.model(out, [1, 10]))[0].calls.map { |c| c.name.sub(/_\d.*/, "") }
check(names == %w[nx_fold hmx_conv nx_px_max hmx_conv hmx_conv hmx_conv hmx_conv hmx_conv nx_px_mean hmx_conv nx_from_px], "a ResNet's Relus and Adds stay inside its convolutions: #{names}")

# the input blocks an output block of a grouped convolution reads: its own (ResNeXt's 32 groups), or all that its groups touch
check(CV.spans(128, 128, 32) == [[0, 1, 2, 3], 1], "32 groups of 4")
check(CV.spans(1024, 512, 32) == [(0..15).map { |b| 2 * b }, 2], "32 groups of 32 -> 16")
check(CV.spans(240, 240, 3) == [[0, 0, 0, 2, 2, 3, 3, 3], 5], "3 groups of 80: #{CV.spans(240, 240, 3)}")
check(CV.spans(96, 64, 1) == [[0, 0], 3], "one group reads everything")
n = Net.new(1, 32, 6, 6)
check(refused(n, n.op("AveragePool", ["x"], kernel_shape: [2, 2], strides: [2, 2], auto_pad: "SOME"), [1, 32, 3, 3])&.include?("auto_pad"), "an unknown auto_pad")
n = Net.new(1, 32, 6, 6)
check(refused(n, n.op("Clip", ["x", "x"]), [1, 32, 6, 6])&.include?("Clip"), "a Clip from a computed bound")

n = Net.new(8, 256)
names = OD.capture(n.model(n.relu6("x"), [8, 256]))[0].calls.map(&:name)
check(names.size == 1 && names[0].start_with?("nx_ew"), "a Clip of a matrix is an elementwise kernel: #{names}")

# which maps are cut into tiles of whole rows, and how
sl = ->(c, h, w, n, q: false, images: 1, **at) { CV.plan_of(CV::Geom.new(c, h, w, images, q), CV::Geom.new(n, h, w, images, q), { kh: 3, kw: 3, sh: 1, sw: 1, dh: 1, dw: 1, pt: 1, pl: 1 }.merge(at)).slide }
check([sl.(96, 12, 45, 32), sl.(128, 13, 15, 128), sl.(128, 31, 7, 32, kh: 5), sl.(96, 14, 29, 64, q: true), sl.(96, 21, 15, 32, kh: 5, q: true)].map { |s| s && [s.across, s.down, s.each] } ==
      [[2, 12, 1], [1, 7, 2], [1, 8, 4], [1, 7, 2], [1, 6, 4]], "tiles of rows")
check([sl.(64, 12, 12, 64, kh: 1), sl.(64, 12, 12, 64, dh: 2), sl.(64, 12, 12, 64, images: 2), sl.(64, 12, 12, 64, sh: 3)].none?, "no window that slides")

# a kernel writes over an operand that nothing reads again, and only then
n = Net.new(1, 32, 8, 8)
a = n.conv("x", 32, 32, 1)
b = n.op("Sigmoid", [a])               # a is read again: kept
c = n.op("Add", [n.conv(b, 32, 32, 3), a])
o = n.op("Sigmoid", [n.conv(n.op("Exp", [c]), 32, 32, 1)])
cap, = OD.capture(n.model(o, [1, 32, 8, 8]))
at = cap.calls.to_h { |k| [k, k.args.map(&:first)] }
live = cap.calls.reject { |k| k.name.start_with?("nx_function") }
sig, exp, sig2 = live.select { |k| k.name.start_with?("nx_map") }
check(at[sig][0] != at[sig][1], "the first Sigmoid keeps its operand, which the Add reads")
check([exp, sig2].all? { |k| at[k][0] == at[k][1] }, "Exp and the last Sigmoid write in place: #{at.values}")
add = live.select { |k| k.name.start_with?("hmx_conv") }[1]
check(at[add][0] == at[add].last, "the residual's sum is written over its other operand")
check(cap.calls.count { |k| k.name.start_with?("nx_function") } == 2, "a table a function, loaded once")
Dir.mktmpdir do |dir| # its table lies in one page of the VTCM: a vgather reads no further
  DG.emit_capture(dir, cap, cap.env)
  h = File.read(File.join(dir, "graph.h"))
  vtcm = h[/G_REG_VTCM\[G_NREG\] = \{(.*?)\}/, 1].split(",").map(&:to_i)
  bytes = h[/G_REG_BYTES\[G_NREG\] = \{(.*?)\}/, 1].split(",").map(&:to_i)
  tables = bytes.each_index.select { |i| bytes[i] >= UopGen::OnnxDSPMaps::FUNCTION_REGION && bytes[i] < UopGen::OnnxDSPMaps::FUNCTION_REGION + 512 && vtcm[i] >= 0 }
  check(tables.size == 2 && tables.all? { |i| (vtcm[i] % 131_072).zero? }, "tables at #{tables.map { |i| vtcm[i] }}")
end

unless CC
  puts "test_onnx_dsp_conv: #{$checks} checks passed (CLANG not set: no values)"
  exit
end

# ***** values *****
some = lambda do |*dims, &b|
  n = Net.new(*dims)
  [n, b.call(n)]
end
one = ->(*dims, &b) { some.(1, *dims, &b) }
cases = {
  "a ResNet" => resnet,
  "3x3, 40 -> 48 channels, 7x7 pixels" => one.(40, 7, 7) { |k| k.conv("x", 40, 48, 3) },
  "stride 2, an odd map, no bias" => one.(33, 9, 11) { |k| k.conv("x", 33, 20, 3, s: 2, bias: false) },
  "5x3, uneven padding" => one.(32, 8, 10) { |k| k.conv("x", 32, 32, [5, 3], pads: [0, 2, 3, 1]) },
  "dilation 2" => one.(16, 12, 9) { |k| k.conv("x", 16, 32, 3, d: 2) },
  "1x1, then Relu6" => one.(64, 6, 6) { |k| k.relu6(k.conv("x", 64, 32, 1)) },
  "the first layer, stride 1, dilated columns" => one.(3, 11, 37) { |k| k.conv("x", 3, 32, 3, d: 2) },
  "the first layer, 7x7 stride 2, 35 columns" => one.(3, 13, 35) { |k| k.conv("x", 3, 32, 7, s: 2) },
  "depthwise 3x3" => one.(40, 9, 12) { |k| k.relu6(k.conv("x", 40, 40, 3, group: 40)) },
  "depthwise 5x5 stride 2, an odd map" => one.(32, 13, 11) { |k| k.conv("x", 32, 32, 5, s: 2, group: 32) },
  "depthwise 4x2, dilated, 3 columns of padding" => one.(33, 11, 7) { |k| k.conv("x", 33, 33, [4, 2], pads: [2, 3, 1, 0], d: 2, group: 33) },
  "depthwise 7x7 stride 3" => one.(32, 15, 16) { |k| k.conv("x", 32, 32, 7, s: 3, group: 32) },
  "stride 3, past the last column" => one.(32, 10, 11) { |k| k.conv("x", 32, 32, 2, s: 3, pads: [0, 0, 1, 1]) },
  "patches of 4x4, a row and a column left over" => one.(3, 13, 21) { |k| k.conv("x", 3, 40, 4, s: 4, pads: [0] * 4) },
  "patches of 16x16, 2 images" => some.(2, 3, 32, 48) { |k| k.conv("x", 3, 32, 16, s: 16, pads: [0] * 4) },
  "a max pool, 5x5 stride 1" => one.(40, 7, 9) { |k| k.op("MaxPool", ["x"], kernel_shape: [5, 5], strides: [1, 1], pads: [2, 2, 2, 2]) },
  "sliding: 2 tiles a row" => one.(96, 12, 45) { |k| k.conv("x", 96, 32, 3) },
  "sliding: 2 rows a tile, a residual" => one.(128, 13, 15) { |k| k.op("Relu", [k.op("Add", [k.conv("x", 128, 128, 3), "x"])]) },
  "sliding: 4 rows a tile, 5x3" => one.(128, 31, 7) { |k| k.conv("x", 128, 32, [5, 3], pads: [2, 1, 2, 1]) },
  "sliding: 7x3 stride 2" => one.(64, 30, 29) { |k| k.conv("x", 64, 64, [7, 3], s: 2, pads: [3, 1, 3, 1]) },
  "a depthwise residual" => one.(32, 6, 7) { |k| k.op("Add", [k.conv(y = k.conv("x", 32, 32, 1), 32, 32, 3, group: 32), y]) },
  "a max pool of negative values, no padding" => one.(35, 9, 9) { |k| k.op("MaxPool", ["x"], kernel_shape: [2, 3], strides: [2, 2]) },
  "an Add of two convolutions" => one.(32, 5, 5) { |k| k.relu(k.op("Add", [k.conv("x", 32, 32, 1), k.conv("x", 32, 32, 3)])) },
  "the mean of an odd map" => one.(40, 5, 7) { |k| k.op("GlobalAveragePool", ["x"]) },
  "32 groups of 4 (ResNeXt)" => one.(128, 7, 6) { |k| k.relu(k.conv("x", 128, 128, 3, group: 32)) },
  "3 groups across channel blocks, stride 2" => one.(120, 6, 7) { |k| k.conv("x", 120, 60, 3, s: 2, group: 3) },
  "2 groups of an odd width" => one.(70, 5, 5) { |k| k.conv("x", 70, 38, 1, group: 2) },
  "2 outputs a channel" => one.(40, 5, 6) { |k| k.conv("x", 40, 80, 3, group: 40) },
  "average pool 2x2 stride 2" => one.(40, 8, 10) { |k| k.op("AveragePool", ["x"], kernel_shape: [2, 2], strides: [2, 2]) },
  "average pool 3x3, padded, not counted" => one.(33, 7, 9) { |k| k.op("AveragePool", ["x"], kernel_shape: [3, 3], strides: [1, 1], pads: [1, 1, 1, 1]) },
  "average pool 3x3, padded, counted" => one.(33, 7, 9) { |k| k.op("AveragePool", ["x"], kernel_shape: [3, 3], strides: [2, 2], pads: [1, 1, 1, 1], count_include_pad: 1) },
  "average pool, ceil_mode" => one.(32, 7, 9) { |k| k.op("AveragePool", ["x"], kernel_shape: [2, 2], strides: [2, 2], ceil_mode: 1) },
  "max pool, ceil_mode" => one.(32, 8, 10) { |k| k.op("MaxPool", ["x"], kernel_shape: [3, 3], strides: [2, 2], ceil_mode: 1) },
  "a ResNet, 3 images" => resnet(3),
  "3 images: 3x3, stride 2, an odd map" => some.(3, 33, 9, 11) { |k| k.conv("x", 33, 20, 3, s: 2) },
  "5 images: depthwise 5x5, stride 2" => some.(5, 40, 7, 5) { |k| k.conv("x", 40, 40, 5, s: 2, group: 40) },
  "2 images: 8 groups" => some.(2, 64, 5, 7) { |k| k.conv("x", 64, 64, 3, group: 8) },
  "3 images: average and max pools" => some.(3, 35, 7, 9) do |k|
    k.op("AveragePool", [k.op("MaxPool", ["x"], kernel_shape: [3, 3], strides: [2, 2])], kernel_shape: [3, 3], strides: [1, 1], pads: [1, 1, 1, 1])
  end,
  "a matrix, 40 rows" => some.(40, 70) { |k| k.op("Gemm", ["x", k.const([50, 70], noise(3500, 0.2)), k.const([50], noise(50))], transB: 1) }
}
LIMIT = 6e-3 # fp16's rounding, over the rms
in_parallel(cases) { |n, o| compare(n, o) }.each do |what, (e, _)|
  puts format("  %-45s largest error / rms %.1e", what, e)
  check(e < LIMIT, "#{what}: off by #{e} of the rms")
end
net, out = resnet
check(compare(net, out, helpers_first: true)[0] < LIMIT, "the helpers before the matrix thread")
check(compare(net, out, pool: 1)[0] < LIMIT, "one thread")
n = Net.new(1, 40, 7, 9)
o = n.op("Mul", [n.op("Sigmoid", ["x"]), "x"])
check(compare(n, o, gather: false)[0] < LIMIT, "a function without VTCM")

# ***** 8 bits: the kernels are the byte ones, and a result is within one step of the exact one *****
Q = OM::INT8
eight = lambda do |*dims, sx: 0.02, zx: 114, sy: 0.05, zy: 120, type: OM::UINT8, &b|
  n = Net.new(*dims)
  x = n.q("x", sx, zx, type)
  [n, n.q(b.call(n, x, sx), sy, zy, type), sy]
end
cases8 = {
  "8 bits: 3x3, 40 -> 48 channels" => [eight.(1, 40, 7, 9) { |k, x, s| k.conv8(x, s, 40, 48, 3) }, %w[nx_to_q8 hmx_q8conv]],
  "8 bits: stride 2, a Relu, a dead output" => [eight.(1, 33, 9, 11, zy: 30) { |k, x, s| k.relu(k.conv8(x, s, 33, 40, 3, s: 2, dead: true)) }, %w[nx_to_q8 hmx_q8conv]],
  "8 bits: the first layer, 7x7 stride 2, 2 images" => [eight.(2, 3, 13, 35) { |k, x, s| k.conv8(x, s, 3, 32, 7, s: 2) }, %w[nx_q8fold hmx_q8conv]],
  "8 bits: int8 maps, Relu6" => [eight.(1, 32, 6, 6, zx: -14, zy: -110, sy: 0.03, type: Q) { |k, x, s| k.relu6(k.conv8(x, s, 32, 64, 1)) }, %w[nx_to_q8 hmx_q8conv]],
  "8 bits: 8 groups" => [eight.(1, 64, 5, 7) { |k, x, s| k.conv8(x, s, 64, 64, 3, group: 8) }, %w[nx_to_q8 hmx_q8conv]],
  "8 bits: depthwise 3x3" => [eight.(1, 40, 9, 13, zy: 0) { |k, x, s| k.conv8(x, s, 40, 40, 3, group: 40, dead: true) }, %w[nx_to_q8 nx_q8_dw]],
  "8 bits: depthwise 5x5 stride 2, 3 images" => [eight.(3, 32, 13, 11) { |k, x, s| k.conv8(x, s, 32, 32, 5, s: 2, group: 32) }, %w[nx_to_q8 nx_q8_dw]],
  "8 bits: depthwise 5x4, stride 1" => [eight.(1, 40, 7, 9) { |k, x, s| k.conv8(x, s, 40, 40, [5, 4], pads: [2, 1, 2, 2], group: 40) }, %w[nx_to_q8 nx_q8_dw]],
  "8 bits: patches of 5x5, 2 images" => [eight.(2, 3, 16, 25, zy: 100) { |k, x, s| k.conv8(x, s, 3, 40, 5, s: 5, pads: [0] * 4) }, %w[nx_q8patches hmx_q8conv]],
  "8 bits: an Add of two scales, a Relu" => [eight.(1, 35, 6, 7, zy: 9) { |k, x, _| k.relu(k.op("Add", [x, k.q("x", 0.013, 128)])) }, %w[nx_to_q8 nx_to_q8 nx_q8_add]],
  "8 bits: sliding, 2 rows a tile" => [eight.(1, 96, 14, 29) { |k, x, s| k.conv8(x, s, 96, 64, 3) }, %w[nx_to_q8 hmx_q8conv]],
  "8 bits: sliding, 4 rows a tile, 5x3" => [eight.(1, 96, 21, 15) { |k, x, s| k.conv8(x, s, 96, 32, [5, 3], pads: [2, 1, 2, 1]) }, %w[nx_to_q8 hmx_q8conv]],
  "8 bits: max pool, 3x5 stride 1" => [eight.(1, 35, 9, 10, sy: 0.02, zy: 114) { |k, x, _| k.op("MaxPool", [x], kernel_shape: [3, 5], strides: [1, 1], pads: [1, 2, 1, 2]) }, %w[nx_to_q8 nx_q8_max]],
  "8 bits: max pool, stride 3" => [eight.(1, 35, 9, 13, sy: 0.02, zy: 114) { |k, x, _| k.op("MaxPool", [x], kernel_shape: [3, 3], strides: [3, 3], pads: [0] * 4) }, %w[nx_to_q8 nx_q8_max]],
  "8 bits: max pool" => [eight.(1, 35, 9, 9, sy: 0.02, zy: 114) { |k, x, _| k.op("MaxPool", [x], kernel_shape: [3, 3], strides: [2, 2], pads: [1, 1, 1, 1]) }, %w[nx_to_q8 nx_q8_max]],
  "8 bits: a MatMul of 3 rows" => [eight.(3, 70) { |k, x, _| k.op("MatMul", [x, k.fixed(OM::INT8, [70, 40], Array.new(2800) { RNG.rand(255) - 127 }, 0.003)]) }, %w[nx_to_q8 hmx_q8conv]],
  "8 bits: a mean between, in fp16" => [eight.(2, 40, 5, 7, sy: 0.005) { |k, x, _| k.op("GlobalAveragePool", [x]) }, %w[nx_to_q8 nx_q8_px nx_px_mean nx_px_q8]],
  "8 bits: float32 weights, in fp16" => [eight.(1, 32, 5, 5) { |k, x, _| k.conv(x, 32, 32, 1) }, %w[nx_to_q8 nx_q8_px hmx_conv nx_px_q8]]
}
in_parallel(cases8) { |(n, o, step), _| compare(n, o, step: step) }.each do |what, (e, names)|
  kernels = cases8[what][1]
  puts format("  %-48s within %.2f steps, %.1f %% the same", what, e[0], 100.0 * e[1])
  check(names.map { |x| x[/\A(hmx_q8conv|hmx_conv|nx_q8fold|nx_q8patches|nx_to_q8|nx_q8_[a-z]+|nx_px_(?:q8|mean))/] || x } == kernels + %w[nx_q8_px] + [names.last], "#{what}: #{names}")
  check(e[0] < 1.2 && e[1] > 0.9, "#{what}: off by #{e[0]} steps, #{e[1]} the same")
end

# a whole network in 8 bits: every convolution keeps its own weights, and a map is quantized once for all that read it
n = Net.new(1, 3, 20, 22)
sx = 0.03
a = n.op("MaxPool", [n.q(n.relu(n.conv8(n.q("x", sx, 100), sx, 3, 32, 7, s: 2)), sx, 0)], kernel_shape: [3, 3], strides: [2, 2], pads: [1, 1, 1, 1])
b = n.q(n.relu(n.op("Add", [n.q(n.conv8(n.q(n.relu(n.conv8(a, sx, 32, 32, 3)), sx, 0), sx, 32, 32, 3), 0.04, 128), a])), sx, 0)
c = n.q(n.conv8(b, sx, 32, 64, 3, s: 2), 0.04, 110)
d = n.q(n.op("Add", [c, n.q(n.conv8(b, sx, 32, 64, 1, s: 2), 0.03, 130)]), 0.06, 128)
e = n.q(n.op("Flatten", [n.q(n.op("GlobalAveragePool", [d]), sx, 128)], axis: 1), sx, 128)
o = n.q(n.op("Gemm", [e, n.fixed(OM::INT8, [10, 64], Array.new(640) { RNG.rand(255) - 127 }, 0.002), n.const([10], noise(10))], transB: 1), 0.02, 128)
e, names = compare(n, o, step: 0.02)
puts format("  %-48s within %.2f steps, %.1f %% the same", "8 bits: a ResNet", e[0], 100.0 * e[1])
names = names.map { |x| x.sub(/_\d.*/, "") }
check(names == %w[nx_q8fold hmx_q8conv nx_q8_max hmx_q8conv hmx_q8conv nx_q8_add hmx_q8conv hmx_q8conv nx_q8_add nx_q8_px nx_px_mean nx_px_q8 hmx_q8conv nx_q8_px nx_from_px], "an 8-bit ResNet: #{names}")
check(e[0] < 3.2, "an 8-bit ResNet: off by #{e[0]} steps")

# steps of a small VTCM: blocks of rows and groups of columns, both more than two
small = CV.method(:plan)
steps = []
CV.define_singleton_method(:plan) { |m, k, t, **| small.call(m, k, t, tiles: k * 6 + 8).tap { |p| steps << [p.blocks, p.groups] } }
n = Net.new(1, 32, 16, 18)
e, = compare(n, n.relu(n.conv("x", 32, 160, 3)))
check(steps.all? { |a, b| a > 2 && b > 2 } && e < LIMIT, "blocks and groups #{steps}: off by #{e}")
# the check itself: results written out a step too early must not pass
real = CV::HMX.dup
CV.send(:remove_const, :HMX)
CV.const_set(:HMX, real.sub("unpack(s - 2, u - nprep_w)", "unpack(s - 1, u - nprep_w)"))
e, = compare(n, n.nodes.last.outputs[0], helpers_first: true)
check(e > 10 * LIMIT, "a broken pipeline passes (#{e})")
puts "test_onnx_dsp_conv: #{$checks} checks passed"
