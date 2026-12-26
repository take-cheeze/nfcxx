#!/usr/bin/env ruby
# frozen_string_literal: true
# Feature maps that change shape, and what is computed on them element by element or pixel by pixel (scripts/uopgen/targets/onnx_dsp_views.rb,
# onnx_dsp_maps.rb): which kernels a graph becomes and, with CLANG, their values (conv_harness.rb).
require_relative "conv_harness"
VW = UopGen::OnnxDSPViews
MP = UopGen::OnnxDSPMaps

# ***** views against arrays: random chains of shape ops, each element where numpy would have it *****
def element(view, x, geom)
  view.axes.reduce([[view.c0, view.p0]]) { |s, a| s.flat_map { |c, p| a.at.map { |v| a.kind == :p ? [c, p + v] : [c + v, p] } } }
      .map { |c, p| x[view.channel(c) * geom.pixels + p] }
end
rng = Random.new(5)
through = 0
300.times do
  dims = [[1, 12, 4, 6], [1, 24, 36], [6, 48], [1, 8, 3, 5]].sample(random: rng)
  v = OD::Val.new(0, 0, :px16, dims)
  view, g = VW::View.of(v), CV.geom(dims)
  x = (0...dims.reduce(:*)).to_a # an element's channel * pixels + pixel, its number
  plain = [dims, element(view, x, g)]
  6.times do
    d = plain[0]
    case rng.rand(3)
    when 0
      perm = d.each_index.to_a.shuffle(random: rng)
      st = UopGen::OnnxDSPOps.strides(d)
      od = perm.map { |i| d[i] }
      plain = [od, indices(od).map { |ix| plain[1][ix.each_with_index.sum { |i, k| i * st[perm[k]] }] }]
      view = view.transpose(perm)
    when 1
      ax = rng.rand(d.size)
      at = (0...d[ax]).to_a.then { |a| a.size > 3 ? a[rng.rand(2)..rng.rand(2..a.size - 1)] : a }
      plain = taken(d, plain[1], d.each_with_index.map { |n, i| i == ax ? at : (0...n).to_a })
      view = view.pick(ax, at)
    else
      i = rng.rand(d.size)
      nd = if rng.rand(2).zero? && i + 1 < d.size then d[0...i] + [d[i] * d[i + 1]] + d[i + 2..]
           elsif (k = [2, 3].find { |q| (d[i] % q).zero? }) then d[0...i] + [k, d[i] / k] + d[i + 1..]
           else d + [1]
           end
      nv = view.reshape(nd) or next
      through += 1
      plain[0], view = nd, nv
    end
    check(view.dims == plain[0] && element(view, x, g) == plain[1], "a view of #{dims}: #{plain[0]}")
  end
end
check(through > 200, "#{through} reshapes stayed views")
v = VW::View.of(OD::Val.new(0, 0, :px16, [1, 8, 4, 4]))
check(v.reshape([1, 128]).nil?, "channels and pixels in one axis")
check(VW::View.of(OD::Val.new(0, 0, :px16, [1, 192, 14, 14])).reshape([1, 192, 196]).transpose([0, 2, 1]).natural == [(0...192).to_a, (0...196).to_a], "a transformer's patches are the map itself")

# ***** graphs *****
def net(*dims, &b)
  n = Net.new(*dims)
  [n, b.call(n)]
end

def shuffle(n, x, c, h, w) = n.reshape(n.op("Transpose", [n.reshape(x, 1, 2, c / 2, h, w)], perm: [0, 2, 1, 3, 4]), 1, c, h, w)

# ShuffleNet's units: a slice of a shuffle goes by the branch and into the next shuffle
shuffles = lambda do |n, q = ->(x) { x }|
  a = q.(n.relu(n.conv(q.("x"), 40, 44, 1)))
  3.times do
    l, r = [[0, 22], [22, 44]].map { |lo, hi| q.(n.op("Slice", [a, n.ints(lo), n.ints(hi), n.ints(1)])) }
    a = q.(shuffle(n, q.(n.op("Concat", [l, q.(n.relu(n.conv(r, 22, 22, 1)))], axis: 1)), 44, 5, 6))
  end
  a
end
dense = lambda do |n|
  parts = [n.conv("x", 3, 40, 3)]
  bn = ->(x, c) { n.relu(n.op("BatchNormalization", [x, n.const([c], noise(c)), n.const([c], noise(c)), n.const([c], noise(c)), n.const([c], noise(c).map(&:abs))], epsilon: 1e-5)) }
  3.times { |i| parts << n.conv(bn.(i.zero? ? parts[0] : n.op("Concat", parts.dup, axis: 1), 40 + 24 * i), 40 + 24 * i, 24, 3) }
  bn.(n.op("Concat", parts, axis: 1), 112)
end
# squeeze and excite, MobileNetV3's way or EfficientNet's
excite = lambda do |n, act, gate, images = 1|
  a = n.op(act, [n.conv("x", 40, 40, 1)])
  m = images == 1 ? n.op("ReduceMean", [a], axes: [2, 3], keepdims: 1) : n.op("GlobalAveragePool", [a])
  g = n.op(gate, [n.conv(n.relu(n.conv(m, 40, 16, 1)), 16, 40, 1)], **(gate == "HardSigmoid" ? { alpha: 1.0 / 6 } : {}))
  n.op("Mul", [a, g])
end
swish = ->(n, x) { n.op("Mul", [x, n.op("Sigmoid", [x])]) }
matmul = ->(n, x, k, o) { n.op("Add", [n.const([o], noise(o)), n.op("MatMul", [x, n.const([k, o], noise(k * o, 2.0 / Math.sqrt(k)))])]) }
gelu = lambda do |n, x|
  e = n.op("Add", [n.op("Erf", [n.op("Div", [x, n.number(Math.sqrt(2))])]), n.number(1.0)])
  n.op("Mul", [n.op("Mul", [x, e]), n.number(0.5)])
end
# a transformer's layer: t tokens, h heads of d
layer = lambda do |n, x, t, h, d, images = 1|
  c = h * d
  norm = ->(v) { n.op("LayerNormalization", [v, n.const([c], noise(c).map { |e| 1 + e }), n.const([c], noise(c))], axis: -1, epsilon: 1e-6) }
  qkv = n.op("Transpose", [n.reshape(matmul.(n, norm.(x), c, 3 * c), images, t, 3, h, d)], perm: [2, 0, 3, 1, 4])
  q, k, v = n.split(qkv, 0, 1, 1, 1).map { |e| n.op("Squeeze", [e, n.ints(0)]) }
  s = n.number(d**-0.25)
  a = n.op("Softmax", [n.op("MatMul", [n.op("Mul", [q, s]), n.op("Mul", [n.op("Transpose", [k], perm: [0, 1, 3, 2]), s])])], axis: -1)
  y = n.reshape(n.op("Transpose", [n.op("MatMul", [a, v])], perm: [0, 2, 1, 3]), images, t, c)
  x = n.op("Add", [x, matmul.(n, y, c, c)])
  n.op("Add", [x, matmul.(n, gelu.(n, matmul.(n, norm.(x), c, 2 * c)), 2 * c, c)])
end
vit = lambda do |n|
  p = n.op("Transpose", [n.reshape(n.conv("x", 3, 64, 4, s: 4, pads: [0] * 4), 1, 64, 36)], perm: [0, 2, 1])
  x = n.op("Add", [n.op("Concat", [n.const([1, 1, 64], noise(64)), p], axis: 1), n.const([1, 37, 64], noise(37 * 64))])
  x = layer.(n, layer.(n, x, 37, 2, 32), 37, 2, 32)
  n.op("Gemm", [n.op("Gather", [x, n.ints(0, dims: [])], axis: 1), n.const([10, 64], noise(640, 0.2)), n.const([10], noise(10))], transB: 1)
end

kinds = ->(n, o) { OD.capture(n.model(o, reference(n.model(o, []), noise(n.input.dims.reduce(:*)))[o][0]))[0].calls.map { |c| c.name.sub(/_\d.*/, "") } }
n, o = net(1, 40, 5, 6) { |k| shuffles.(k) }
check(kinds.(n, o) == %w[nx_to_px hmx_conv] + %w[nx_select hmx_conv] * 3 + %w[nx_select nx_from_px], "a channel shuffle is a selection: #{kinds.(n, o)}")
n, o = net(1, 3, 6, 7) { |k| dense.(k) }
check(kinds.(n, o) == %w[nx_fold hmx_conv] + %w[nx_map hmx_conv] * 3 + %w[nx_map nx_from_px], "Concat, BatchNormalization and Relu in one kernel: #{kinds.(n, o)}")
n, o = net(1, 40, 5, 6) { |k| excite.(k, "HardSwish", "HardSigmoid") }
check(kinds.(n, o) == %w[nx_to_px hmx_conv nx_map nx_px_mean hmx_conv hmx_conv nx_map nx_map nx_from_px], "the gate, a pixel, then the product: #{kinds.(n, o)}")
n, o = net(1, 4, 6, 6) { |k| k.op("Mul", [k.conv("x", 4, 1, 1), k.conv("x", 4, 32, 1)]) }
check(kinds.(n, o).last == "nx_ew", "a map of one channel times others goes by float32: #{kinds.(n, o)}")

# what is x * k + b within bounds, a number a channel, and what is not
MP = UopGen::OnnxDSPMaps
x, two = [:in, 0], [:in, 1]
lin = ->(e) { MP.linear(e, [nil, [2.0, 4.0]], 2) }
check(lin.([:max, [:add, [:mul, x, two], [:const, 1.0]], [:const, 0.0]]) == [[2.0, 4.0], [1.0, 1.0], 0.0, nil], "x * c + 1, a Relu")
check(lin.([:sub, two, [:div, x, two]]) == [[-0.5, -0.25], [2.0, 4.0], nil, nil], "c - x / c")
check(lin.([:min, [:max, [:neg, x], [:const, -1.0]], [:const, 6.0]]) == [[-1.0, -1.0], [0.0, 0.0], -1.0, 6.0], "bounds")
check(lin.([:add, x, [:mul, x, two]]) == [[3.0, 5.0], [0.0, 0.0], nil, nil], "x twice")
[[:mul, x, x], [:div, two, x], [:sigmoid, x], [:mul, [:max, x, [:const, 0.0]], two], [:div, x, [:const, 0.0]]].each { |e| check(lin.(e).nil?, "#{e} is not linear") }

unless CC
  puts "test_onnx_dsp_maps: #{$checks} checks passed (CLANG not set: no values)"
  exit
end

# ***** values *****
LIMIT = 1e-2 # fp16's rounding over the rms, through as many as four products and an exponential
first = ->(n, c = 40) { n.conv("x", c, c, 1) }
cases = {
  "channel shuffles" => net(1, 40, 5, 6) { |n| shuffles.(n) },
  "a dense block" => net(1, 3, 6, 7) { |n| dense.(n) },
  "2 images: Concat of uneven parts" => net(2, 40, 5, 5) { |n| n.op("Concat", [first.(n), n.conv("x", 40, 7, 1), "x"], axis: 1) },
  "every other channel, some rows" => net(1, 40, 6, 7) { |n| n.op("Slice", [first.(n), n.ints(1, 2), n.ints(40, 5), n.ints(1, 2), n.ints(2, 1)]) },
  "channels backwards" => net(1, 40, 3, 3) { |n| n.op("Slice", [first.(n), n.ints(39), n.ints(-1000), n.ints(1), n.ints(-1)]) },
  "Split into uneven parts" => net(1, 40, 4, 5) { |n| a, b, c = n.split(first.(n), 1, 3, 32, 5); n.op("Concat", [c, n.relu(b), a], axis: 1) },
  "HardSwish, squeeze and excite" => net(1, 40, 5, 6) { |n| excite.(n, "HardSwish", "HardSigmoid") },
  "3 images: Sigmoid gates" => net(3, 40, 5, 7) { |n| excite.(n, "Relu", "Sigmoid", 3) },
  "Swish of -300 .. 300" => net(1, 40, 5, 6) { |n| swish.(n, n.op("Mul", [first.(n), n.number(100.0)])) },
  "float32: Swish of -150 .. 150" => net(4, 6, 64) { |n| swish.(n, n.op("Mul", ["x", n.number(100.0)])) },
  "Swish" => net(1, 40, 5, 6) { |n| swish.(n, first.(n)) },
  "a Clip from below 0" => net(1, 40, 5, 6) { |n| n.op("Clip", [first.(n), n.number(-0.5), n.number(1.0)]) },
  "Tanh, LeakyRelu, Exp" => net(1, 33, 4, 5) { |n| n.op("Add", [n.op("Tanh", [first.(n, 33)]), n.op("LeakyRelu", [n.op("Exp", [n.op("Mul", [n.conv("x", 33, 33, 1), n.number(0.25)])])], alpha: 0.1)]) },
  "Gelu, both ways" => net(1, 33, 4, 5) { |n| n.op("Sub", [n.op("Gelu", [first.(n, 33)], approximate: "tanh"), n.op("Gelu", [n.conv("x", 33, 33, 1)])]) },
  "a constant a channel" => net(2, 40, 4, 5) { |n| n.op("Div", [n.op("Sub", [first.(n), n.const([1, 40, 1, 1], noise(40))]), n.const([40, 1, 1], noise(40).map { |e| 2 + e })]) },
  "channels last and back" => net(1, 40, 5, 6) do |n|
    x = n.op("Transpose", [n.conv("x", 40, 40, 3)], perm: [0, 2, 3, 1])
    x = matmul.(n, gelu.(n, matmul.(n, n.op("LayerNormalization", [x, n.const([40], noise(40)), n.const([40], noise(40))], axis: -1, epsilon: 1e-6), 40, 70)), 70, 40)
    n.op("Transpose", [n.op("Mul", [x, n.const([40], noise(40))])], perm: [0, 3, 1, 2])
  end,
  "heads between tokens and channels" => net(1, 21, 64) { |n| n.op("Transpose", [n.op("Softmax", [n.op("Transpose", [n.reshape(matmul.(n, n.op("LayerNormalization", ["x", n.const([64], noise(64)), n.const([64], noise(64))], axis: -1, epsilon: 1e-6), 64, 64), 1, 21, 2, 32)], perm: [0, 2, 1, 3])], axis: -1)], perm: [0, 2, 1, 3]) },
  "a map turned for float32" => net(1, 40, 5, 6) { |n| n.op("Transpose", [first.(n)], perm: [0, 3, 1, 2]) },
  "a layer of 37 tokens, 2 heads" => net(1, 37, 64) { |n| layer.(n, "x", 37, 2, 32) },
  "2 texts, 3 heads of 40" => net(2, 33, 120) { |n| layer.(n, "x", 33, 3, 40, 2) },
  "a vision transformer" => net(1, 3, 24, 24) { |n| vit.(n) },
  "the mean of the tokens" => net(2, 21, 70) { |n| n.op("ReduceMean", [n.op("LayerNormalization", ["x", n.const([70], noise(70)), n.const([70], noise(70))], axis: -1, epsilon: 1e-6)], axes: [1], keepdims: 0) },
  "attention scores as they are" => net(1, 35, 64) do |n|
    a, b = [0, 1].map { n.op("Transpose", [n.reshape(matmul.(n, n.op("LayerNormalization", ["x", n.const([64], noise(64)), n.const([64], noise(64))], axis: -1, epsilon: 1e-6), 64, 64), 1, 35, 2, 32)], perm: [0, 2, 1, 3]) }
    n.op("MatMul", [a, n.op("Transpose", [b], perm: [0, 1, 3, 2])])
  end,
  "float32: Slice, Gather, HardSwish" => net(4, 6, 64) { |n| n.op("HardSwish", [n.op("Gather", [n.op("Slice", ["x", n.ints(1), n.ints(4), n.ints(0)]), n.ints(2, dims: [])], axis: 1)]) }
}
in_parallel(cases) { |n, o| compare(n, o) }.each do |what, (e, _)|
  puts format("  %-45s largest error / rms %.1e", what, e)
  check(e < LIMIT, "#{what}: off by #{e} of the rms")
end

# ***** 8 bits *****
eight = lambda do |*dims, sy: 0.05, zy: 120, &b|
  n = Net.new(*dims)
  [n, n.q(b.call(n, n.q("x", 0.02, 114)), sy, zy), sy]
end
cases8 = {
  "8 bits: a sigmoid is a table" => [eight.(1, 40, 5, 7, sy: 1 / 128.0, zy: 0) { |n, x| n.op("Sigmoid", [x]) }, "nx_table_q8"],
  "8 bits: a hard swish is a table" => [eight.(2, 40, 5, 7, sy: 0.02, zy: 30) { |n, x| n.op("HardSwish", [x]) }, "nx_table_q8"],
  "8 bits: a gelu of six ops is a table" => [eight.(1, 9, 70, sy: 0.015, zy: 12) { |n, x| gelu.(n, x) }, "nx_table_q8"],
  "8 bits: a gate" => [eight.(1, 40, 5, 7, sy: 0.01) { |n, x| n.op("Mul", [x, n.q(n.op("HardSigmoid", [n.q(n.op("GlobalAveragePool", [x]), 0.005, 128)]), 1 / 255.0, 0)]) }, "nx_map_q8"],
  "8 bits: a swish" => [eight.(1, 40, 5, 7, sy: 0.02, zy: 20) { |n, x| n.op("Mul", [x, n.q(n.op("Sigmoid", [x]), 1 / 256.0, 0)]) }, "nx_map_q8"],
  "8 bits: a shuffle" => [eight.(1, 44, 5, 6, sy: 0.02, zy: 114) { |n, x| shuffle(n, x, 44, 5, 6) }, "nx_select_q8"],
  "8 bits: Concat of two scales" => [eight.(1, 44, 5, 6, sy: 0.025, zy: 128) { |n, x| n.op("Concat", [x, n.q("x", 0.013, 128)], axis: 1) }, "nx_select_q8"],
  "8 bits: Concat of four, uneven" => [eight.(1, 44, 5, 6, sy: 0.025, zy: 128) { |n, x| n.op("Concat", [x, n.split(x, 1, 7, 37)[1], n.q("x", 0.013, 128), n.q("x", 0.025, 128)], axis: 1) }, "nx_select_q8"],
  "8 bits: a Gemm by an unturned matrix" => [eight.(21, 70) { |n, x| n.op("Gemm", [x, n.fixed(OM::INT8, [70, 40], Array.new(2800) { RNG.rand(255) - 127 }, 0.003), n.const([40], noise(40))]) }, "hmx_q8conv"],
  "8 bits: tokens by a constant" => [eight.(2, 21, 70) { |n, x| n.op("MatMul", [x, n.fixed(OM::INT8, [70, 40], Array.new(2800) { RNG.rand(255) - 127 }, 0.003)]) }, "hmx_q8conv"]
}
in_parallel(cases8) { |(n, o, step), _| compare(n, o, step: step) }.each do |what, (e, names)|
  kernel = cases8[what][1]
  puts format("  %-45s within %.2f steps, %.1f %% the same", what, e[0], 100.0 * e[1])
  names = names.map { |x| x.sub(/_\d.*/, "") }
  check(names.last(3) == [kernel, "nx_q8_px", "nx_from_px"], "#{what}: #{names}")
  check(e[0] < 1.2 && e[1] > 0.9, "#{what}: off by #{e[0]} steps, #{e[1]} the same")
end
# attention with 8 bits between its ops
n = Net.new(1, 35, 64)
x = n.q("x", 0.02, 128)
heads = lambda do |to|
  y = n.q(n.op("MatMul", [x, n.fixed(OM::INT8, [64, 64], Array.new(4096) { RNG.rand(255) - 127 }, 0.002)]), 0.04, 128)
  n.q(n.op("Transpose", [n.q(n.reshape(y, 1, 35, 2, 32), 0.04, 128)], perm: to), 0.04, 128)
end
s = n.q(n.op("Softmax", [n.q(n.op("Mul", [n.q(n.op("MatMul", [heads.([0, 2, 1, 3]), heads.([0, 2, 3, 1])]), 0.2, 128), n.number(0.18)]), 0.04, 128)], axis: -1), 1 / 256.0, 0)
o = n.q(n.reshape(n.q(n.op("Transpose", [n.q(n.op("MatMul", [s, heads.([0, 2, 1, 3])]), 0.03, 128)], perm: [0, 2, 1, 3]), 0.03, 128), 1, 35, 64), 0.03, 128)
e, names = compare(n, o, step: 0.03)
puts format("  %-45s within %.2f steps, %.1f %% the same", "8 bits: an attention", e[0], 100.0 * e[1])
check(e[0] < 3.2 && e[1] > 0.7, "8-bit attention: off by #{e[0]} steps, #{e[1]} the same (#{names})")
puts "test_onnx_dsp_maps: #{$checks} checks passed"
