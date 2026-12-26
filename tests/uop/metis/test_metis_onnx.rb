#!/usr/bin/env ruby
# frozen_string_literal: true
# Quantized ONNX models into the Metis generator (targets/metis_onnx.rb): small ones, computed in floats while they are built. The lowered
# IR has to be close to those values, and the program for it (in metis_sim.rb) equal to the IR.
require_relative "metis_sim"
require_relative "../../../scripts/uopgen/targets/metis_onnx"

M = UopGen::MetisGen
OM = UopGen::OnnxModel
MO = UopGen::MetisOnnx
RNG = Random.new(5)
$checks = 0

def check(cond, msg)
  $checks += 1
  abort "FAIL: #{msg}" unless cond
end

# A model and its values for one image, [c][h][w]; every result goes through a QuantizeLinear / DequantizeLinear pair of its own range
class Net
  attr_reader :nodes, :values

  def initialize(c, h, w)
    @nodes, @inits, @values = [], {}, {}
    @inputs = [OM::Value.new("x", OM::FLOAT, [1, c, h, w])]
    @values["x"] = Array.new(c) { |k| Array.new(h) { |i| Array.new(w) { |j| Math.sin(0.7 * i + k) * 1.5 + Math.cos(0.9 * j) + RNG.rand } } }
    @x = pair("x", *range("x"))
  end

  attr_reader :x

  def node(op, ins, out, **a) = (@nodes << OM::Node.new(op, "", out, ins, [out], a.transform_keys(&:to_s))) && out
  def init(name, type, dims, vals, pack) = (@inits[name] = OM::Tensor.new(name, type, dims, vals.pack(pack))) && name
  def floats(name, dims, vals) = init(name, OM::FLOAT, dims, vals, "e*")
  def ints(name, vals) = init(name, OM::INT64, [vals.size], vals, "q<*")
  def range(name) = @values[name].flatten.minmax

  def pair(name, lo, hi)
    lo, hi = [lo, 0.0].min, [hi, 0.0].max
    s = [(hi - lo) / 255, 1e-6].max
    floats("#{name}_s", [], [s])
    init("#{name}_z", OM::UINT8, [], [(-lo / s).round], "C*")
    node("QuantizeLinear", [name, "#{name}_s", "#{name}_z"], "#{name}_q")
    node("DequantizeLinear", ["#{name}_q", "#{name}_s", "#{name}_z"], "#{name}_d")
    @values["#{name}_d"] = @values[name]
    "#{name}_d"
  end

  # weights to int8 with a scale for each index of axis
  def weight(name, dims, axis = 0)
    v = Array.new(dims.reduce(:*)) { RNG.rand(-1.0..1.0) }
    inner = dims[axis + 1..].reduce(1, :*)
    s = Array.new(dims[axis]) { |i| v.each_with_index.filter_map { |x, j| x.abs if j / inner % dims[axis] == i }.max / 127 }
    q = v.each_with_index.map { |x, j| (x / s[j / inner % dims[axis]]).round }
    init("#{name}_wq", OM::INT8, dims, q, "c*")
    floats("#{name}_ws", [dims[axis]], s)
    init("#{name}_wz", OM::INT8, [dims[axis]], [0] * dims[axis], "c*")
    node("DequantizeLinear", ["#{name}_wq", "#{name}_ws", "#{name}_wz"], "#{name}_w", axis: axis)
    q.each_with_index.map { |x, j| x * s[j / inner % dims[axis]] }
  end

  def put(name, quantize: true) = (@values[name] = yield) && (quantize ? pair(name, *range(name)) : name)

  def conv(name, src, co, k, stride: 1, pad: 0, groups: 1, act: nil, quantize: true, dilation: 1)
    x = @values[src]
    ci = x.size / groups
    w = weight(name, [co, ci, k, k])
    b = Array.new(co) { RNG.rand(-1.0..1.0) }
    node("Conv", [src, "#{name}_w", floats("#{name}_b", [co], b)], name, strides: [stride] * 2, pads: [pad] * 4, group: groups, dilations: [dilation] * 2)
    reach = (k - 1) * dilation + 1
    put(name, quantize:) do
      h, wd = [x[0].size, x[0][0].size].map { |n| (n + 2 * pad - reach) / stride + 1 }
      Array.new(co) do |o|
        g = o / (co / groups)
        Array.new(h) do |i|
          Array.new(wd) do |j|
            v = b[o]
            ci.times do |c|
              k.times do |p|
                y = i * stride - pad + p * dilation
                next unless y.between?(0, x[0].size - 1)
                k.times { |q| (z = j * stride - pad + q * dilation).between?(0, x[0][0].size - 1) && v += w[((o * ci + c) * k + p) * k + q] * x[g * ci + c][y][z] }
              end
            end
            act == :relu ? [v, 0.0].max : v
          end
        end
      end
    end
  end

  def map(name, op, src, quantize: true, extra: [], **a, &f)
    node(op, [src] + extra, name, **a)
    put(name, quantize:) { @values[src].map { |p| p.map { |r| r.map(&f) } } }
  end

  def two(name, op, a, b, relu: false)
    node(op, [a, b], name)
    y = @values[b]
    put(name) do
      @values[a].each_with_index.map do |p, c|
        p.each_with_index.map { |r, i| r.each_with_index.map { |v, j| (z = v.send(op == "Add" ? :+ : :*, y[c][i % y[c].size][j % y[c][0].size])) && relu ? [z, 0.0].max : z } }
      end
    end
  end

  def other(name, op, srcs, extra: [], **a, &f)
    node(op, Array(srcs) + extra, name, **a)
    put(name) { f.call(*Array(srcs).map { |s| @values[s] }) }
  end

  def gemm(name, src, n, quantize: true)
    x = @values[src].flatten
    node("Flatten", [src], "#{name}_f", axis: 1)
    w = weight(name, [n, x.size])
    b = Array.new(n) { RNG.rand(-1.0..1.0) }
    node("Gemm", ["#{name}_f", "#{name}_w", floats("#{name}_b", [n], b)], name, transB: 1)
    put(name, quantize:) { Array.new(n) { |o| [[b[o] + x.each_with_index.sum { |v, i| v * w[o * x.size + i] }]] } }
  end

  def import(*outs) = MO::Importer.new(OM::Graph.new("t", @nodes, @inits, @inputs, outs.map { |o| OM::Value.new(o, OM::FLOAT, nil) }, {})).run
end

# steps: how far the results may be from the floats', in steps of 1 / 255 of their range
def try(what, net, out, steps: 4, lower: {}, program: true)
  imp = net.import(out)
  ir = M::Lower.lower(imp.graph, lower)
  imp.graph.nodes.each { |q| check(q.layer["m"].data.all?(&:positive?), "#{what}: #{q.name}'s multipliers") if q.layer.is_a?(Hash) && q.layer["m"] }
  scale = imp.scales["x"][0]
  c = ir.t["x"].c
  x = net.values["x"]
  input = Array.new(x[0].size) { |i| Array.new(x[0][0].size) { |j| x.map { |p| (p[i][j] / scale).round.clamp(-128, 127) } + [0] * (c - x.size) } }
  check(ir.ops[0].a["layout"] == "plain", "#{what}: a stem")
  got = MetisReference.new(ir, input)[ir.outputs[0]]
  want = net.values[out]
  lo, hi = want.flatten.minmax
  s = imp.scales[imp.graph.outputs[0]][0]
  off = ir.t[ir.outputs[0]].cmap.each_with_index.map { |k, o| got.each_with_index.map { |r, i| r.each_with_index.map { |p, j| (p[k] * s - want[o][i][j]).abs }.max }.max }.max
  check(off <= steps * (hi - lo) / 255, "#{what}: off by #{(off * 255 / (hi - lo)).round(1)} steps, not #{steps}")
  run(ir, what, 2, 1) if program
  ir
end

# 1. a convolution whose relu is only in its quantization, a depthwise and a dilated one, a relu6 with a scale that does not clip
n = Net.new(3, 9, 9)
a = n.conv("a", n.x, 24, 3, pad: 1, act: :relu)
b = n.conv("b", a, 24, 3, pad: 1, groups: 24, quantize: false)
b = n.map("b6", "Clip", b, extra: [n.floats("six0", [], [0.0]), n.floats("six", [], [2.0])]) { |v| v.clamp(0.0, 2.0) }
c = n.conv("c", b, 16, 3, dilation: 2)
ir = try("chain", n, c)
check(ir.ops.size == 4, "a Clip is part of its convolution")

# 2. sums of operands with scales of their own: apart, with a relu, and as one with a 1x1 convolution
[[4, 1], [20, 3]].each do |min, k|
  n = Net.new(3, 8, 8)
  a = n.conv("a", n.x, 64, 3, pad: 1, act: :relu)
  b = n.conv("b", a, 64, 1, act: :relu)
  c = n.conv("c", b, 64, k, pad: k / 2)
  o = n.two("o", "Add", c, a, relu: true)
  d = n.conv("d", o, 32, 1)
  MO.send(:remove_const, :FUSE_MIN_HW)
  MO.const_set(:FUSE_MIN_HW, min)
  ir = try("sum with a relu, #{k}x#{k}", n, d, lower: { "fuse_min_hw" => min }, steps: 5)
  check(ir.ops.map(&:kind).include?(k == 1 ? "convres" : "qadd"), "sum: #{ir.ops.map(&:kind)}")
  check(ir.t[ir.ops.find { |q| %w[convres qadd].include?(q.kind) }.name].off, "a sum's relu is 0..255")
end
n = Net.new(3, 6, 6)
a = n.conv("a", n.x, 16, 3, pad: 1)
b = n.map("b", "Mul", n.conv("b0", a, 16, 1), extra: [n.floats("tenth", [], [0.1])]) { |v| v * 0.1 }
o = n.two("o", "Add", a, b)
ir = try("sum of int8", n, n.two("p", "Add", o, a))
check(ir.ops.count { |q| q.kind == "qadd" } == 2, "two sums")

# 3. functions: in one op, in pieces around a value, and of a value that something else reads too
hard = ->(v) { v * (v / 6 + 0.5).clamp(0.0, 1.0) }
n = Net.new(3, 7, 7)
a = n.conv("a", n.x, 16, 1)
s = n.map("s", "HardSigmoid", a, alpha: 1.0 / 6, beta: 0.5) { |v| (v / 6 + 0.5).clamp(0.0, 1.0) }
b = n.two("b", "Mul", a, s)
c = n.conv("c", b, 16, 1, quantize: false)
c = n.map("silu", "HardSwish", c, &hard)
ir = try("hard swishes", n, c, steps: 6)
check(ir.ops.map(&:kind) == %w[input conv conv] && ir.ops[1..].all? { |q| q.a["lut"] }, "functions in their convolutions: #{ir.ops.map(&:kind)}")
n = Net.new(3, 7, 7)
a = n.conv("a", n.x, 16, 1)
s = n.map("s", "Sigmoid", a) { |v| 1 / (1 + Math.exp(-v)) }
ir = try("a value and its function", n, n.two("b", "Add", n.map("t", "Tanh", a) { |v| Math.tanh(v) }, n.conv("c", s, 16, 1)), steps: 6)

# sums whose range is what the weights can make at most: some channel can fill int8
n = Net.new(3, 6, 6)
a = n.map("tenth", "Mul", n.conv("a", n.x, 8, 1, quantize: false), extra: [n.floats("k", [], [0.1])], quantize: false) { |v| v * 0.1 }
o = n.map("s", "Sigmoid", a) { |v| 1 / (1 + Math.exp(-v)) }
l = n.import(o).graph.nodes.last.layer
fill = l["w"].data.each_slice(3).zip(l["m"].data, l["b"].data).map { |w, m, b| w.sum(&:abs) * m * 127 + b.abs }.max
check(fill >= 120, "a range from weights: #{fill.round} of 127 at most")

# 4. a gate for each channel, over means
n = Net.new(3, 8, 8)
a = n.conv("a", n.x, 32, 3, pad: 1, act: :relu)
mean = ->(v) { v.map { |p| [[p.flatten.sum / p.flatten.size]] } }
g = n.other("g", "GlobalAveragePool", a, &mean)
g = n.conv("g1", g, 8, 1, act: :relu)
g = n.map("g2", "Sigmoid", n.conv("g20", g, 32, 1)) { |v| 1 / (1 + Math.exp(-v)) }
try("gate", n, n.two("o", "Mul", a, g), steps: 6)

# lopsided values: a zero point, taken out by padded convolutions and products, with a gate of one pixel and one of all
hs = ->(v) { v * (v / 6 + 0.5).clamp(0.0, 1.0) }
n = Net.new(3, 8, 8)
a = n.map("a", "HardSwish", n.conv("a0", n.x, 32, 1, quantize: false), &hs)
b = n.map("b", "HardSwish", n.conv("b0", a, 32, 3, pad: 1, groups: 32, quantize: false), &hs)
g = n.conv("g1", n.other("g", "GlobalAveragePool", b, &mean), 32, 1, quantize: false)
g = n.map("g2", "Sigmoid", g) { |v| 1 / (1 + Math.exp(-v)) }
c = n.two("c", "Mul", b, g)
d = n.two("d", "Mul", c, n.map("d1", "HardSwish", n.conv("d0", a, 32, 1, quantize: false), &hs))
out = n.conv("out", d, 16, 3, pad: 1)
imp = n.import(out)
zero = imp.graph.nodes.filter_map { |q| q.layer["zeros"] }
check(zero.size == 2 && zero[0][0] < -100 && zero[0][2] < -90 && zero[1].all? { |z| z < -90 }, "zero points: #{zero}")
check(imp.graph.nodes.count { |q| (q.layer["pad_val"] || 0) < -90 && q.layer["padding"] == 1 } == 2, "padding is the zero point")
ir = try("zero points", n, out, steps: 5)
check(ir.ops.count { |q| q.kind == "qmul" } == 2 && ir.t[ir.ops.find { |q| q.kind == "qmul" }.srcs[1]].dtype == "float16", "a gate in float16")

# 5. channels: parts of other scales and signs side by side, a shuffle, a part of them; pools; a dense layer over a map
n = Net.new(3, 8, 8)
a = n.conv("a", n.x, 8, 3, pad: 1, act: :relu)
b = n.conv("b", n.x, 8, 1)
c = n.other("c", "Concat", [a, b], axis: 1) { |p, q| p + q }
n.node("Reshape", [c, n.ints("to", [1, 2, 8, 8, 8])], "r")
n.node("Transpose", ["r"], "t", perm: [0, 2, 1, 3, 4])
n.node("Reshape", ["t", n.ints("back", [1, 16, 8, 8])], "u")
s = n.put("u") { (0...16).map { |i| n.values[c][i / 2 + i % 2 * 8] } }
s = n.other("half", "Slice", s, extra: [n.ints("s0", [4]), n.ints("s1", [16]), n.ints("s2", [1])]) { |p| p[4..] }
pool = ->(p, &f) { p.map { |r| Array.new(4) { |i| Array.new(4) { |j| f.call([r[2 * i][2 * j], r[2 * i][2 * j + 1], r[2 * i + 1][2 * j], r[2 * i + 1][2 * j + 1]]) } } } }
m = n.other("m", "MaxPool", s, kernel_shape: [2, 2], strides: [2, 2]) { |p| pool.call(p, &:max) }
v = n.other("v", "AveragePool", s, kernel_shape: [2, 2], strides: [2, 2]) { |p| pool.call(p) { |q| q.sum / 4 } }
n2 = n.other("mv", "Concat", [m, v], axis: 1) { |p, q| p + q }
try("channels", n, n.gemm("y", n2, 40), steps: 8)

# 6. BatchNormalization, a bias behind the last quantization, constants with a negative factor
n = Net.new(3, 6, 6)
a = n.conv("a", n.x, 8, 1, quantize: false)
p = [[0.5, -2.0, 1.0, 3.0, 0.1, 1.0, 1.0, 2.0], (0...8).map { |i| i / 4.0 }, (0...8).map { |i| 0.3 - i / 9.0 }, (1..8).map { |i| i / 5.0 }]
names = p.each_with_index.map { |q, i| n.floats("bn#{i}", [8], q) }
b = n.other("b", "BatchNormalization", a, extra: names, epsilon: 1e-3) do |x|
  x.each_with_index.map { |q, c| q.map { |r| r.map { |w| (w - p[2][c]) / Math.sqrt(p[3][c] + 1e-3) * p[0][c] + p[1][c] } } }
end
e = n.other("e", "ReduceMean", b, axes: [2, 3], &mean)
g = n.gemm("g", e, 12)
off = (0...12).map { |i| i - 5.5 }
n.node("Add", [g, n.floats("late", [12], off)], "y")
n.put("y", quantize: false) { n.values["g"].each_with_index.map { |q, i| [[q[0][0] + off[i]]] } }
try("BatchNormalization, a late bias", n, "y", steps: 6)

# 6b. one model written in other ways is the same graph: weights as floats behind a QuantizeLinear, Constant nodes, auto_pad
n = Net.new(3, 8, 8)
n.conv("b", n.conv("a", n.x, 8, 3, pad: 1, act: :relu), 8, 3, pad: 2, dilation: 2)
inits = n.instance_variable_get(:@inits)
n.init("b_z", OM::INT8, [], [3], "c*") # (another type than uint8, and not 0)
written = -> { n.import("b_d").graph.nodes.map { |q| q.to_a.map(&:inspect) } }
want = written.call
n.nodes.select { |q| q.op_type == "Conv" }.each { |q| q.attrs["auto_pad"] = "SAME_UPPER".b; q.attrs.delete("pads") }
check(written.call == want, "auto_pad SAME")
%w[a b].each do |c|
  w, s = inits["#{c}_wq"], inits["#{c}_ws"].data.unpack("e*")
  n.floats("#{c}_wf", w.dims, w.data.unpack("c*").each_with_index.map { |v, i| v * s[i / (w.size / s.size)] })
  n.node("QuantizeLinear", ["#{c}_wf", "#{c}_ws", "#{c}_wz"], "#{c}_wq", axis: 0)
  n.nodes.unshift(n.nodes.pop)
  inits.delete("#{c}_wq")
end
check(written.call == want, "weights as floats behind a QuantizeLinear")
n.nodes.unshift(*inits.map { |k, t| OM::Node.new("Constant", "", "", [], [k], { "value" => t }) })
inits.clear
check(written.call == want, "Constant nodes")

# 7. the table: close to f for functions with kinks and curves (float18 itself is off by up to 0.06 there), and constant past its ends
x = [:in, 0]
sigmoid = [:sigmoid, x]
[[[:max, x, [:const, 0.0]], 0.07], [[:mul, x, sigmoid], 1.1], [sigmoid, 0.8], [[:mul, x, [:min, [:max, [:add, [:mul, x, [:const, 1 / 6.0]], [:const, 0.5]], [:const, 0.0]], [:const, 1.0]]], 0.8]].each do |e, most|
  fn = MO::Fn.new(e)
  from = 8 / 127.0
  to = (-127..127).map { |i| fn.call(i * from).abs }.max / 127
  t = MO.table(fn, from, to, -127.0, 127.0).table.data
  worst = (-1270..1270).map { |i| (MetisSim.lut(t, M.rf18(i / 10.0)) - fn.call(i / 10.0 * from) / to).abs }.max
  check(worst <= most, "table of #{e}: #{worst}")
end

t = MO.table(MO::Fn.new([:mul, x, [:const, 0.5]]), 1.0, 1.0, -40.0, 60.0).table.data
check([-100.0, -40.0, 60.0, 110.0].map { |v| MetisSim.lut(t, v) } == [-20.0, -20.0, 30.0, 30.0], "a table past its ends")

# 8. what it does not do is refused, by name
refused = lambda do |what, pattern, &f|
  n = Net.new(3, 8, 8)
  begin
    M::Lower.lower(n.import(f.call(n)).graph)
    check(false, "#{what}: accepted")
  rescue M::Error => e
    check(e.message.match?(pattern), "#{what}: #{e.message}")
  end
end
refused.call("pads", /pads \[0, 0, 1, 1\]/) { |n| n.conv("a", n.x, 8, 3).then { n.nodes.find { |q| q.op_type == "Conv" }.attrs["pads"] = [0, 0, 1, 1]; "a" } }
refused.call("an op", /LayerNormalization y: not supported/) { |n| n.node("LayerNormalization", [n.x], "y") }
refused.call("no quantization", /not quantized/) { |n| n.conv("a", n.x, 8, 3, quantize: false) }
refused.call("a view left open", /nothing puts back/) { |n| n.node("Reshape", [n.conv("a", n.x, 8, 1), n.ints("to", [1, 2, 4, 8, 8])], "r") }

puts "test_metis_onnx: #{$checks} checks passed"
