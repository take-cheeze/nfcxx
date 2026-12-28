#!/usr/bin/env ruby
# ONNX to the NVDLA-style module (prototype, docs/notes/veryl-nvdla.md): a network of int8 or uint8 layers, as onnxruntime's
# quantizer writes them in either format, becomes the layers of tests/veryl/nvdla/driver.h. Anything else is refused (exit 3).
#   scripts/onnx-nvdla.rb [--kernels=1|2|4] [--reader=uop|own] MODEL.onnx OUTDIR
# The model is read by uop's importer (lib/uop, built into build/onnx2hir with the host's g++ on first use), as the rest of uop reads it. One that
# it does not take, such as with QLinear* operators, is read by the reader of scripts/uopgen/targets and that is said. --reader takes only one.
# Layers: Conv (also depthwise), Gemm and MatMul by constants, MaxPool, AveragePool, GlobalAveragePool and Add, each with what follows of adding a
# constant, Relu and Clip; as QLinear* or between DequantizeLinear and QuantizeLinear. Flatten and Reshape to a vector are free. A
# Softmax or ArgMax at the end is left to the CPU.
# What the module cannot do but the CPU can in integers (tests/veryl/nvdla/cpu.h) is a layer for the CPU, between those of the module: Sigmoid and
# Tanh, convolutions with dilations or groups, Add with broadcasting and averages that leave the padding out.
# OUTDIR gets weights.bin, operands.bin and net.h: the layers `net`, each with the bytes where its part of the files begins, and the NET_*
# sizes. The input is [row][column][channel] of int8: round(x / NET_IN_SCALE) + NET_IN_ZERO; so is the output, by atoms of 8 channels. A uint8
# tensor is taken for the int8 one of values less by 128.
# The module multiplies by a 16-bit integer / 2**shift, with one shift for a layer, and its bias has 16 bits and one shift for a layer too. What
# that can change of an output is printed for each layer, in steps of the output.
# With 4 kernels at a time the weights of a layer that is not depthwise are stored in 4 bits if all of them are from -8 to 7: they load twice as fast.
# With 4 kernels at a time the module takes 8 kernels a step where a sum has 2 steps or more, and a row of the weights has 64 bytes (driver.h).
require "fileutils"
require_relative "uopgen/targets/onnx_graph"
require_relative "uopgen/targets/onnx_hir"
O = UopGen::OnnxModel
OG = UopGen::OnnxGraph

def refuse(why)
  warn "refused: #{why}"
  exit 3
end

kernels = 4
reader = nil
args = ARGV.reject { |arg| (arg =~ /\A--kernels=([124])\z/ && (kernels = $1.to_i)) || (arg =~ /\A--reader=(uop|own)\z/ && (reader = $1)) }
abort "usage: onnx-nvdla.rb [--kernels=1|2|4] [--reader=uop|own] MODEL.onnx OUTDIR" unless args.size == 2 && args.none? { |a| a.start_with?("-") }
model_path, outdir = args
graph, why = UopGen::OnnxHir.load(model_path) unless reader == "own"
if graph.nil?
  refuse why if reader == "uop"
  puts "read without uop's importer: #{why}" if why
  graph = O.load(model_path).graph
end
CONSTANTS = OG::Constants.new(graph)

# What the shared reader does not take, as a refusal.
def shared
  yield
rescue OG::Error => e
  refuse e.message
end
def constant(name) = shared { CONSTANTS[name] }

# How a tensor is stored: real = (stored - zero) * scale, with one scale and zero or one for each kernel. uint8 is moved to int8.
Quant = Struct.new(:scale, :zero, :dtype)
def quant(scale, zero, dtype = nil)
  q = shared { CONSTANTS.quant(scale, zero, dtype || O::UINT8) }
  Quant.new(q.scales, q.zeros.map { |v| q.dtype == O::UINT8 ? v - 128 : v }, q.dtype)
end
def activation(...)
  q = quant(...)
  refuse "an activation of element type #{q.dtype}" unless [O::UINT8, O::INT8].include?(q.dtype)
  refuse "an activation with more than one scale" unless q.scale.size == 1 && q.zero.size == 1
  Quant.new(q.scale[0], q.zero[0], q.dtype)
end

# A constant with its scales: straight from QLinear*'s inputs, or through a DequantizeLinear.
Weights = Struct.new(:dims, :values, :scale)
def weights(name, scale, zero)
  w = constant(name) or refuse "the weights #{name} are not a constant"
  q = quant(scale, zero, w.dtype)
  values = w.dtype == O::UINT8 ? w.data.map { |v| v - 128 } : w.data.dup # (a layer changes its own)
  refuse "weights with a zero point that is not 0" unless q.zero.all?(&:zero?)
  refuse "weights of element type #{w.dtype}" unless [O::UINT8, O::INT8].include?(w.dtype)
  Weights.new(w.dims, values, q.scale)
end

# One layer in the reals: out[k] = sum or maximum of in * weight, + add[k], in low..high; or with `other`, in + other + add.
# With `cpu` it is for the CPU (tests/veryl/nvdla/cpu.h): w, h and c are then its output's, and the hash says what it does.
Layer = Struct.new(:name, :from, :w, :h, :c, :k, :kw, :kh, :sx, :sy, :pads, :pad, :depthwise, :max, :input, :other, :weight, :scale, :bias, :add,
                   :low, :high, :out, :shared, :cpu, keyword_init: true)
# A tensor of the graph: what `layer` puts out (nil: the input), stored as `quant` says, which is nil until a layer's output is quantized.
# `floating`: it is behind a DequantizeLinear, or in front of a QuantizeLinear.
Value = Struct.new(:layer, :shape, :quant, :flat, :floating, keyword_init: true)
layers = []
values = {}
left = []        # nodes for the CPU
left_values = [] # what they put out
dequantized = {} # constants behind a DequantizeLinear: name => its node
uses = OG.uses(graph)

real = ->(name) do # a constant's real values
  (dq = dequantized[name]) ? shared { CONSTANTS.dequantized(dq) } : constant(name)
end
quantized_weights = ->(name) do
  dq = dequantized[name] or refuse "the weights #{name} are not quantized"
  weights(dq.inputs[0], dq.inputs[1], dq.inputs[2])
end
quant_of = ->(v) { v.quant || v.layer&.out }

begin_layer = ->(node, v, **fields) do
  q = quant_of.call(v) or refuse "#{node.op_type} #{node.name}: the output of #{v.layer&.name || 'the input'} is not quantized"
  c, h, w = v.shape
  k = fields[:k] || c
  l = Layer.new(name: node.name.empty? ? "#{node.op_type}#{layers.size}" : node.name, from: [v.layer], w: w, h: h, c: c, k: k, kw: 1, kh: 1, sx: 1,
                sy: 1, pads: [0, 0, 0, 0], pad: q.zero, depthwise: false, max: false, input: q, scale: [1.0], bias: [0] * k,
                add: [0.0] * k, low: -Float::INFINITY, high: Float::INFINITY, **fields)
  shape = [k, (h + l.pads[0] + l.pads[2] - l.kh) / l.sy + 1, (w + l.pads[1] + l.pads[3] - l.kw) / l.sx + 1]
  refuse "#{l.name}: a kernel larger than its input" if shape.min < 1
  layers << l
  Value.new(layer: l, shape: shape, flat: v.flat, floating: true)
end
# The layer whose output v is, for something to be done to that: with nothing else that uses it, or a layer that does nothing.
open = ->(node, v) do
  if v.layer.nil? || v.layer.shared then begin_layer.call(node, v, depthwise: true)
  else
    v.layer.out = nil
    Value.new(layer: v.layer, shape: v.shape, flat: v.flat, floating: true)
  end
end
quantize = ->(v, q) do
  refuse "two ways to store the output of #{v.layer.name}" unless v.layer.out.nil? || v.layer.out == q
  v.layer.out = q
  Value.new(layer: v.layer, shape: v.shape, quant: q, flat: v.flat, floating: false)
end

# A layer the module cannot run, of an output of `shape`. input, scale, bias: as the module's layers have them.
cpu_layer = ->(node, from, shape, **cpu) do
  k, h, w = shape
  q = quant_of.call(from[0]) or refuse "#{node.op_type} #{node.name}: its input is not quantized"
  l = Layer.new(name: node.name.empty? ? "#{node.op_type}#{layers.size}" : node.name, from: from.map(&:layer), w: w, h: h, c: k, k: k, kw: 1, kh: 1,
                sx: 1, sy: 1, pads: [0, 0, 0, 0], pad: 0, depthwise: false, max: false, input: q, scale: cpu.delete(:scale) || [1.0],
                bias: cpu.delete(:bias) || [0] * k, add: [0.0] * k, low: -Float::INFINITY, high: Float::INFINITY, cpu: cpu)
  refuse "#{l.name}: a kernel larger than its input" if shape.min < 1
  layers << l
  Value.new(layer: l, shape: shape, flat: from[0].flat, floating: true)
end
window = ->(node, v, kh, kw) do # strides and [top, left, bottom, right]
  refuse "#{node.op_type} with dilations" unless (node["dilations"] || []).all? { |d| d == 1 }
  at = shared { OG.window(node, v.shape[1..], [kh, kw]) }
  { kh: kh, kw: kw, sy: at.strides[0], sx: at.strides[1], pads: at.pads }
end
convolution = ->(node, v, w, bias) do
  k, per, kh, kw = w.dims
  refuse "Conv in #{w.dims.size - 2} dimensions" unless w.dims.size == 4
  refuse "Conv behind a Flatten" if v.flat
  group, c = node["group"] || 1, v.shape[0]
  depthwise = group > 1
  refuse "Conv of #{per} channels on #{c}" unless per * group == c
  refuse "Conv of #{k} kernels in #{group} groups" unless (k % group).zero?
  if (node["dilations"] || []).any? { |d| d != 1 } || (depthwise && !(group == c && k == group))
    at = shared { OG.window(node, v.shape[1..], [kh, kw]) }
    top, left_, bottom, right = at.pads
    (dy, dx), (sy, sx) = at.dilations, at.strides
    shape = [k, (v.shape[1] + top + bottom - (kh - 1) * dy - 1) / sy + 1, (v.shape[2] + left_ + right - (kw - 1) * dx - 1) / sx + 1]
    next cpu_layer.call(node, [v], shape, op: "CPU_CONV", weight: w.values, scale: w.scale, bias: bias || [0] * k, of: v.shape,
                        window: [kw, kh, sx, sy, dx, dy, left_, top, right, bottom, group])
  end
  begin_layer.call(node, v, k: k, depthwise: depthwise, weight: w.values, scale: w.scale, bias: bias || [0] * k, **window.call(node, v, kh, kw))
end
# inputs * outputs weights, by inputs if `by_input`: a convolution whose kernels are as large as the input.
dense = ->(node, v, w, by_input, bias) do
  refuse "#{node.op_type} with weights of #{w.dims.size} dimensions" unless w.dims.size == 2
  inputs, k = by_input ? w.dims : w.dims.reverse
  c, h, wide = v.shape
  refuse "#{node.op_type} of #{inputs} inputs on #{v.shape.join('x')}" unless inputs == c * h * wide
  refuse "#{node.op_type} on something that is no vector" unless v.flat || h * wide == 1
  by_kernel = by_input ? w.values.each_slice(k).to_a.transpose.flatten : w.values
  begin_layer.call(node, v, k: k, kh: h, kw: wide, weight: by_kernel, scale: w.scale, bias: bias || [0] * k).tap { |y| y.flat = true }
end
pool = ->(node, v, max, global) do
  _, h, w = v.shape
  kh, kw = global ? [h, w] : node["kernel_shape"]
  fields = global ? { kh: kh, kw: kw, pads: [0] * 4 } : window.call(node, v, kh, kw)
  if (node["ceil_mode"] || 0) != 0 # more padding behind, but for a window that would begin in it
    refuse "AveragePool with ceil_mode" unless max
    top, left_, bottom, right = fields[:pads]
    bottom, right = [[h, top, bottom, kh, fields[:sy]], [w, left_, right, kw, fields[:sx]]].map do |n, a, b, size, s|
      rest = (n + a + b - size) % s
      rest.zero? || (n + a + b - size) / s * s + s >= n + a ? b : b + s - rest
    end
    fields[:pads] = [top, left_, bottom, right]
  end
  unless max || (node["count_include_pad"] || 0) != 0 || fields[:pads].all?(&:zero?)
    top, left_, bottom, right = fields[:pads]
    sy, sx = fields[:sy] || 1, fields[:sx] || 1
    shape = [v.shape[0], (h + top + bottom - kh) / sy + 1, (w + left_ + right - kw) / sx + 1]
    next cpu_layer.call(node, [v], shape, op: "CPU_AVERAGE", of: v.shape, window: [kw, kh, sx, sy, 1, 1, left_, top, right, bottom, 1])
  end
  part = ->(from, **of) do
    begin_layer.call(node, from, depthwise: true, max: max, scale: [max ? 1.0 : 1.0 / (of[:kh] * of[:kw])], **(max ? { pad: -128 } : {}), **of)
  end
  return part.call(v, **fields) if kh * kw <= 64
  # A window takes 8 bytes of weights for each of its pixels and channels. Along the rows and then along the columns it is much less.
  q = quant_of.call(v) or refuse "#{node.op_type} #{node.name}: its input is not quantized"
  top, left_, bottom, right = fields[:pads]
  rows = quantize.call(part.call(v, kh: 1, kw: kw, sy: 1, sx: fields[:sx] || 1, pads: [0, left_, 0, right]), q)
  part.call(rows, kh: kh, kw: 1, sy: fields[:sy] || 1, sx: 1, pads: [top, 0, bottom, 0])
end
add_constant = ->(v, c) do
  l = v.layer
  add = c.floats
  refuse "Add of #{c.dims.join('x')}" unless add.size == 1 || (add.size == l.k && c.dims.max == l.k)
  refuse "Add behind a Relu" unless l.low.infinite? && l.high.infinite?
  l.add = l.add.each_with_index.map { |a, i| a + add[add.size == 1 ? 0 : i] }
  v
end
add_tensors = ->(node, a, b) do
  unless a.shape == b.shape
    shape = a.shape.zip(b.shape).map(&:max)
    refuse "Add of #{a.shape.join('x')} and #{b.shape.join('x')}" unless [a, b].all? { |v| v.shape.zip(shape).all? { |d, most| d == 1 || d == most } }
    a, b = b, a unless a.shape == shape
    refuse "Add of #{a.shape.join('x')} and #{b.shape.join('x')}: neither has the whole shape" unless a.shape == shape
    qb = quant_of.call(b) or refuse "#{node.op_type} #{node.name}: the output of #{b.layer&.name || 'the input'} is not quantized"
    next cpu_layer.call(node, [a, b], shape, op: "CPU_ADD", of: a.shape, other_of: b.shape, other_quant: qb)
  end
  q = quant_of.call(b) or refuse "#{node.op_type} #{node.name}: the output of #{b.layer&.name || 'the input'} is not quantized"
  begin_layer.call(node, a, depthwise: true, other: q).tap { |y| y.layer.from << b.layer }
end

inputs = graph.inputs
refuse "#{inputs.size} inputs" unless inputs.size == 1
input = inputs[0]
dims = input.dims.dup
dims[0] = 1 unless dims[0].is_a?(Integer) && dims[0].positive? # any batch: one image at a time
refuse "an input of #{input.dims.inspect}: [batch, channels, rows, columns] only" unless dims.size == 4 && dims.all? { |d| d.is_a?(Integer) && d.positive? }
in_shape = dims[1..]
values[input.name] = Value.new(shape: in_shape, flat: false, floating: input.dtype == O::FLOAT)
in_quant = nil
shapes = {} # of tensors and what is computed from them: name => whole numbers, for one image at a time

graph.nodes.each do |node|
  op, ins = node.op_type, node.inputs
  next if op == "Constant"
  whole = ->(name) { shapes[name] || (CONSTANTS.key?(name) ? constant(name).data : refuse("#{op} #{node.name}: #{name} is not known")) }
  if op == "Shape" && (of = values[ins[0]])
    refuse "Shape #{node.name} of a part" if node["start"] || node["end"]
    shapes[node.outputs[0]] = of.flat ? [1, of.shape.reduce(:*)] : [1, *of.shape]
    next
  elsif shapes.key?(ins[0]) || (op == "Concat" && ins.any? { |i| shapes.key?(i) })
    shapes[node.outputs[0]] = case op
                              when "Gather" then whole.call(ins[1]).map { |i| shapes[ins[0]].fetch(i) }
                              when "Unsqueeze", "Squeeze", "Cast" then shapes[ins[0]]
                              when "Concat" then ins.flat_map(&whole)
                              else refuse "#{op} #{node.name} of a shape"
                              end
    next
  end
  if op == "DequantizeLinear" && CONSTANTS.key?(ins[0])
    dequantized[node.outputs[0]] = node
    next
  end
  if left_values.include?(ins[0])
    refuse "#{op} behind #{left.join(', ')}" unless %w[QuantizeLinear DequantizeLinear].include?(op)
    left_values << node.outputs[0]
    next
  end
  # The tensor first, then what may be a constant.
  if op == "Add" && !values.key?(ins[0]) then ins = ins.reverse
  elsif op == "QLinearAdd" && !values.key?(ins[0]) then ins = ins[3, 3] + ins[0, 3] + ins[6..]
  end
  v = values[ins[0]] or refuse "#{op} #{node.name}: its input #{ins[0]} is a constant or was not computed"
  # v, or another input, with the scale the node says it has
  stored = ->(value, i) do
    q = activation(ins[i], ins[i + 1])
    is = quant_of.call(value)
    if value.layer.nil? && (is.nil? || is == q) # the input, which the node before did not have to quantize
      in_quant ||= q
      refuse "two ways to store the input" unless in_quant == q
      value.quant = q
    elsif is.nil? || is.scale != q.scale || is.zero != q.zero then refuse "#{op} #{node.name}: its input's scale is not the one it was made with"
    end
    value
  end
  y = case op
      when "QuantizeLinear"
        q = activation(ins[1], ins[2])
        if v.layer.nil? && quant_of.call(v).nil?
          in_quant ||= q
          refuse "two ways to store the input" unless in_quant == q
          Value.new(shape: v.shape, quant: q, flat: v.flat, floating: false)
        elsif quant_of.call(v) == q then v.dup.tap { |same| same.floating = false }
        else quantize.call(quant_of.call(v) ? begin_layer.call(node, v, depthwise: true) : v, q)
        end
      when "DequantizeLinear" then stored.call(v, 1).dup.tap { |same| same.floating = true }
      when "QLinearConv"
        quantize.call(convolution.call(node, stored.call(v, 1), weights(ins[3], ins[4], ins[5]), ins[8] && constant(ins[8]).data), activation(ins[6], ins[7]))
      when "QLinearMatMul"
        quantize.call(dense.call(node, stored.call(v, 1), weights(ins[3], ins[4], ins[5]), true, nil), activation(ins[6], ins[7]))
      when "QGemm"
        refuse "QGemm with transA or alpha" if (node["transA"] || 0) != 0 || (node["alpha"] || 1.0) != 1.0
        bias = ins[6].to_s.empty? ? nil : constant(ins[6]).data
        quantize.call(dense.call(node, stored.call(v, 1), weights(ins[3], ins[4], ins[5]), (node["transB"] || 0) == 0, bias), activation(ins[7], ins[8]))
      when "QLinearAdd"
        stored.call(v, 1)
        sum = if (b = values[ins[3]]) then add_tensors.call(node, v, stored.call(b, 4))
              else
                dequantized[ins[3]] = O::Node.new("DequantizeLinear", "", "", ins[3, 3], [], {})
                add_constant.call(open.call(node, v), real.call(ins[3]))
              end
        quantize.call(sum, activation(ins[6], ins[7]))
      when "QLinearGlobalAveragePool", "QLinearAveragePool"
        refuse "#{op} of channels_last" unless (node["channels_last"] || 0) == 0
        quantize.call(pool.call(node, stored.call(v, 1), false, op.include?("Global")), activation(ins[3], ins[4]))
      when "Conv"
        convolution.call(node, v, quantized_weights.call(ins[1]), nil).tap { |c| c.layer.add = real.call(ins[2]).floats if ins[2] && !ins[2].empty? }
      when "Gemm", "MatMul"
        gemm = op == "Gemm"
        refuse "Gemm with transA, alpha or beta" if gemm && ((node["transA"] || 0) != 0 || (node["alpha"] || 1.0) != 1.0 || (node["beta"] || 1.0) != 1.0)
        product = dense.call(node, v, quantized_weights.call(ins[1]), !gemm || (node["transB"] || 0) == 0, nil)
        gemm && ins[2] && !ins[2].empty? ? add_constant.call(product, real.call(ins[2])) : product
      when "Sigmoid", "Tanh" # any function of one value would do: a table of it, made when the output's scale is known
        refuse "#{op} on a quantized tensor" unless v.floating
        cpu_layer.call(node, [v], v.shape, op: "CPU_TABLE", of: v.shape,
                       function: op == "Tanh" ? ->(x) { Math.tanh(x) } : ->(x) { 1.0 / (1.0 + Math.exp(-x)) })
      when "MaxPool"
        refuse "MaxPool with indices" if node.outputs.size > 1
        most = pool.call(node, v, true, false)
        v.floating ? most : quantize.call(most, v.quant) # a quantized tensor's maximum has its scale
      when "AveragePool" then pool.call(node, v, false, false)
      when "GlobalAveragePool" then pool.call(node, v, false, true)
      when "Add"
        if (b = values[ins[1]]) then add_tensors.call(node, v, b)
        else add_constant.call(open.call(node, v), real.call(ins[1]) || refuse("Add #{node.name}: #{ins[1]} is not known"))
        end
      when "Relu", "Clip"
        refuse "Relu on a quantized tensor with zero point #{v.quant.zero}" if op == "Relu" && !v.floating && !v.quant.zero.zero?
        low, high = if op == "Relu" then [0.0, nil]
                    else [1, 2].map { |i| ins[i] && !ins[i].empty? ? real.call(ins[i]).floats[0] : nil }.zip([node["min"], node["max"]]).map { |a, b| a || b }
                    end
        q = v.quant
        r = open.call(node, v)
        r.layer.low, r.layer.high = [r.layer.low, low || -Float::INFINITY].max, [r.layer.high, high || Float::INFINITY].min
        v.floating ? r : quantize.call(r, q)
      when "Flatten", "Reshape", "Squeeze"
        n = v.shape.reduce(:*)
        if op == "Flatten" then refuse "Flatten of axis #{node['axis']}" unless (node["axis"] || 1) == 1
        elsif op == "Reshape"
          to = whole.call(ins[1])
          refuse "Reshape to #{to.inspect}: a vector only" unless to.size == 2 && [-1, n].include?(to[1])
        end
        v.dup.tap { |same| same.flat = true }
      when "Softmax", "QLinearSoftmax", "ArgMax"
        refuse "#{op} on a tensor that something else uses" if uses[ins[0]] > 1
        left << op
        left_values << node.outputs[0]
        v
      else refuse "#{op} #{node.name}"
      end
  values[node.outputs[0]] = y
  y.layer.shared = true if y.layer && uses[node.outputs[0]] > 1
end
refuse "no layers" if layers.empty?
layers.each { |l| refuse "the output of #{l.name} is not quantized" unless l.out }
refuse "#{graph.outputs.size} outputs" unless graph.outputs.size == 1
result = values[graph.outputs[0].name] || (left_values.include?(graph.outputs[0].name) && values.values.find { |v| v.layer.equal?(layers.last) })
refuse "the graph's output is not the last layer's" unless result && result.layer.equal?(layers.last)
shape = result.shape

# The integers of each layer.
FileUtils.mkdir_p(outdir)
# Where each layer's output goes in one piece of memory: a place is free again after the last layer that reads it.
numbers_of = {}.compare_by_identity
layers.each_with_index { |l, i| numbers_of[l] = i + 1 }
last_use = layers.each_index.map { |i| i }
layers.each_with_index { |l, i| l.from.compact.each { |f| last_use[numbers_of[f] - 1] = i } }
# A depthwise layer may take turns with the one before it (`Pair` in driver.h), which then still reads its input.
layers.each_with_index do |l, i|
  next unless l.depthwise && !l.other && i > 0 && numbers_of[l.from[0]] == i

  layers[i - 1].from.compact.each { |f| last_use[numbers_of[f] - 1] = [last_use[numbers_of[f] - 1], i].max if numbers_of[f] > 0 }
end
used, net_bytes = [], 0 # [from, to, the last layer that reads it]
places = layers.each_with_index.map do |l, i|
  h, w = (l.h + l.pads[0] + l.pads[2] - l.kh) / l.sy + 1, (l.w + l.pads[1] + l.pads[3] - l.kw) / l.sx + 1
  size = (l.k + 7) / 8 * 8 * h * w
  used.reject! { |_, _, till| till < i }
  at = 0
  used.sort.each { |from, to, _| at = to if from < at + size && at < to }
  used << [at, at + size, last_use[i]]
  net_bytes = [net_bytes, at + size].max
  at
end

# A CPU layer's row of `net`, the arrays it points to (in net.h: the module's files are only for the module), and how far off it can be.
cpu_row = ->(l, i, from) do
  n = l.cpu
  image = ->(f) { f.nil? && in_shape[0] <= 4 ? 1 : 0 }
  c, h, w = n[:of]
  cb, hb, wb = n[:other_of] || [0, 0, 0]
  kw, kh, sx, sy, dx, dy, left_, top, right, bottom, group = n[:window] || [1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 1]
  out = l.out
  at = ->(v, unbounded) { v.infinite? ? unbounded : ((v / out.scale).round + out.zero).clamp(-128, 127) }
  low, high = at.call(l.low, l.low.positive? ? 127 : -128), at.call(l.high, l.high.negative? ? -128 : 127)
  za, zb = l.input.zero, n[:other_quant]&.zero || 0
  arrays = +""
  array = ->(type, name, values) do
    arrays << "static const #{type} cpu#{i}_#{name}[] = {#{values.join(', ')}};\n"
    "cpu#{i}_#{name}"
  end
  weight, multiplier, offset, shift = "nullptr", "nullptr", "nullptr", 0
  if n[:op] == "CPU_TABLE"
    table = (-128..127).map do |x|
      y = n[:function].call((x - l.input.zero) * l.input.scale) + l.add[0]
      refuse "#{l.name}: constants for each channel behind it" unless l.add.uniq.size == 1
      ((y.clamp(l.low, l.high) / out.scale).round(half: :even) + out.zero).clamp(-128, 127)
    end
    weight = array.call("int8_t", "table", table)
  else
    ratios = case n[:op]
             when "CPU_ADD" then [l.input.scale / out.scale, n[:other_quant].scale / out.scale]
             when "CPU_AVERAGE" then [l.input.scale / out.scale]
             else (0...l.k).map { |k| l.input.scale * l.scale[l.scale.size == 1 ? 0 : k] / out.scale }
             end
    refuse "#{l.name}: scale #{ratios.max}" unless ratios.all? { |r| r.positive? && r.finite? }
    shift = [40, 30 - Math.log2(ratios.max).ceil].min
    refuse "#{l.name}: scale #{ratios.max}" if shift < 1
    multiplier = array.call("int32_t", "multiplier", ratios.map { |r| (r * 2.0**shift).round })
    offsets = (0...l.k).map do |k|
      steps = l.add[k] / out.scale
      steps += l.bias[k] * ratios[l.scale.size == 1 ? 0 : k] if n[:op] == "CPU_CONV"
      refuse "#{l.name}: its biases are too large" if steps.abs >= 2.0**20
      "#{(steps * 2.0**shift).round}LL"
    end
    offset = array.call("int64_t", "offset", offsets)
    weight = array.call("int8_t", "weight", n[:weight]) if n[:weight]
  end
  fields = [n[:op], image.call(l.from[0]), l.from.size > 1 ? image.call(l.from[1]) : 0, c, h, w, cb, hb, wb, kw, kh, sx, sy, dx, dy, left_, top,
            right, bottom, group, za, zb, out.zero, low, high, shift, weight, multiplier, offset]
  numbers = [l.w, l.h, l.k, l.k, 1, 1, 1, 1] + [0] * 8 + [false] * 8
  row = "    {{#{numbers.join(', ')}}, 0, 0, #{from[0]}, #{from[1] || 0}, #{places[i]}, {#{fields.join(', ')}}}, // #{l.name.gsub(/[^\w.\/ ]/, '_')}\n"
  [row, arrays]
end

weight_file, operand_file, text, any_small, cpu_arrays = "".b, "".b, +"", false, +""
layers.each_with_index do |l, i|
  if l.cpu
    row, arrays = cpu_row.call(l, i, l.from.map { |f| f ? numbers_of[f] : 0 })
    text << row
    cpu_arrays << arrays
    puts format("%-24s %dx%dx%d out, on the CPU", l.name[-24..] || l.name, l.w, l.h, l.k)
    next
  end
  image = l.from[0].nil? && in_shape[0] <= 4
  refuse "#{l.name}: an input of #{l.c} channels only for a convolution" if l.depthwise && l.from.any?(&:nil?) && in_shape[0] <= 4
  per_kernel = l.depthwise ? 1 : l.c
  one = l.weight.nil?
  size = per_kernel * l.kh * l.kw
  refuse "#{l.name}: scales for #{l.scale.size} kernels of #{l.k}" unless [1, l.k].include?(l.scale.size)
  scale = ->(k) { l.scale[l.scale.size == 1 ? 0 : k] }
  # out = (sum + bias) * ratio, with all that is added in the bias
  if l.other # in * p + other * q, with the whole numbers below 128 that are nearest to the scales' ratio
    a, b = l.input.scale, l.other.scale
    p, q = (1..127).map { |n| [(a / b * n).round, n] }.select { |m, _| m <= 127 }.min_by { |m, n| (m * b / n - a).abs }
    refuse "#{l.name}: scales #{a} and #{b}" unless q
    l.scale = [b / q / a]
  end
  ratio = (0...l.k).map { |k| l.input.scale * scale.call(k) / l.out.scale }
  refuse "#{l.name}: scale #{ratio.min}" unless ratio.all? { |r| r.positive? && r.finite? }
  relu = false
  at = ->(v) { v.infinite? ? v : (v / l.out.scale).round + l.out.zero }
  low, high = at.call(l.low), at.call(l.high)
  if low > -128 then low.zero? && l.out.zero.zero? ? relu = true : refuse("#{l.name}: its smallest output is stored as #{low}, not -128 or a zero point of 0") end
  refuse "#{l.name}: its largest output is stored as #{high}, below 127" if high < 127
  shift = [31, Math.log2(32767 / ratio.max).floor].min
  refuse "#{l.name}: scale #{ratio.max}" if shift.negative?
  sums = (0...l.k).map { |k| l.other ? nil : one ? (l.max ? 1 : size) : l.weight[k * size, size].sum }
  # A kernel in the module's integers, and what they can change of its output, in steps. Its weights are made smaller by `by` and its multiplier
  # larger. The multiplier's rounding would change a zero point in the bias too, so the bias has it as that multiplier needs it.
  integers = ->(k, by, bias_shift) do
    w = by == 1.0 ? nil : l.weight[k * size, size].map { |v| (v * by).round }
    m = (ratio[k] / by * 2.0**shift).round.clamp(1, 32767)
    zeros = l.other ? l.input.zero * p + l.other.zero * q : l.input.zero * (w ? w.sum : sums[k])
    exact = by * (l.bias[k] + l.add[k] / (l.input.scale * scale.call(k))) - zeros + l.out.zero * 2.0**shift / m
    stored = (exact / 2.0**bias_shift).round
    next if stored.abs > 32767
    largest = l.other ? 255 * (p + q) : one ? 255 * (l.max ? 1 : size) : 255 * l.weight[k * size, size].sum(&:abs)
    off = [255.0, largest * ratio[k]].min * (m / 2.0**shift / ratio[k] * by - 1).abs + (stored * 2.0**bias_shift - exact).abs * ratio[k] / by
    off += 255 * ratio[k] * w.each_with_index.sum { |v, i| (v / by - l.weight[k * size + i]).abs } if w
    [w, stored, m, off]
  end
  # The biases of a layer have one shift. A few kernels with small scales, whose biases are large, would make it too coarse for the others.
  all = nil
  (0..16).each do |bias_shift|
    these = (0...l.k).map do |k|
      found = integers.call(k, 1.0, bias_shift)
      next found if found || one
      need = (l.bias[k] + l.add[k] / (l.input.scale * scale.call(k)) - l.input.zero * sums[k] + l.out.zero / ratio[k]).abs
      by = 32000 * 2.0**bias_shift / need
      by >= ratio[k] / ratio.max ? integers.call(k, by, bias_shift) : nil
    end
    next if these.any?(&:nil?)
    off = these.map(&:last).max
    all = [off, bias_shift, these] if all.nil? || off < all[0]
    break if these.all? { |w, *| w.nil? }
  end
  refuse "#{l.name}: its biases are too large" unless all
  off, bias_shift, these = all
  bias16, multiplier = these.map { |t| t[1] }, these.map { |t| t[2] }
  these.each_with_index { |(w, *), k| l.weight[k * size, size] = w if w }
  off += 255 * (p * ratio[0] - l.input.scale / l.out.scale).abs if l.other

  atoms, columns = 1, l.kw
  pixels = 8 / l.c if image
  two = false
  slide = kernels == 4 && l.depthwise && !l.max && !l.other && l.kw == 3 && l.kh == 3 # driver.h's
  if image then atoms, columns = (l.kw + pixels - 1) / pixels, 1
  elsif slide then columns = 1 # and driver.h's `two`, behind a layer of 1x1, as these two are computed in turns
    two = l.sy == 1 && l.from[0] && (before = layers[numbers_of[l.from[0]] - 1]) && !before.weight.nil? && !before.depthwise && before.kw == 1 && before.kh == 1
  elsif !l.depthwise then atoms = (l.c + 7) / 8
  end
  steps = (l.other ? 2 : l.kh) * columns * atoms
  wide = kernels == 4 && steps > 1 # driver.h's
  at_once = wide ? 8 : kernels
  rounded = (l.k + at_once - 1) / at_once * at_once
  top, left_, bottom, right = l.pads
  # in the order of driver.h's Layer
  numbers = [l.w, l.h, l.c, l.k, l.kw, l.kh, l.sx, l.sy, left_, right, top, bottom, l.pad, 0, bias_shift, shift]
  from = l.from.map { |f| f ? numbers_of[f] : 0 }
  small = kernels == 4 && !one && !l.other && !l.depthwise && l.weight.all? { |v| v.between?(-8, 7) }
  any_small ||= small
  text << "    {{#{(numbers + [relu, image, l.depthwise, l.max, !l.other.nil?, one, small, two ? true : false]).join(', ')}}, #{weight_file.bytesize}, #{operand_file.bytesize}, #{from[0]}, #{from[1] || 0}, #{places[i]}}, // #{l.name.gsub(/[^\w.\/ ]/, '_')}\n"
  bytes = []
  (0...rounded).step(8) do |group|
    atoms.times do |a|
      (l.other ? 2 : two ? 4 : l.kh).times do |r|
        columns.times do |s|
          in_group = [8, rounded - group].min
          # driver.h's slots: of a row of 64 bytes, without wide the first 4 are used
          (0...(kernels == 4 ? (wide ? 8 : in_group * 2) : in_group)).each do |n|
            slot = group + n
            8.times do |b| # driver.h's weight_at
              k = kernels != 4 || wide ? slot : n % 8 < 4 ? group + n / 8 * 4 + n % 8 : -1
              next bytes << 0 if k < 0
              row = two ? r - b / 4 : r
              column, channel, there = if two then [2 - b % 4, 0, b % 4 < 3 && row.between?(0, 2)]
                                       elsif wide && l.depthwise then [slide ? 2 - b : s, 0, b < (slide ? 3 : 1)]
                                       elsif l.depthwise then [s, 0, b == k % 8]
                                       elsif image then [l.kw - 1 - a * pixels - (7 - b) / l.c, l.c - 1 - (7 - b) % l.c, (7 - b) / l.c < pixels]
                                       else [s, a * 8 + b, a * 8 + b < l.c]
                                       end
              there &&= column >= 0 && k < l.k
              bytes << (!there ? 0 : l.other ? [p, q][r] : one ? 1 : l.weight[((k * per_kernel + channel) * l.kh + row) * l.kw + column])
            end
          end
        end
      end
    end
  end
  bytes = bytes.each_slice(2).map { |low, high| (low & 15) | (high & 15) << 4 } if small
  weight_file << bytes.pack("C*")
  operand_file << (0...rounded).flat_map { |k| k < l.k ? [bias16[k], multiplier[k]] : [0, 0] }.pack("s<*")
  kind = l.other ? "sum" : l.max ? "maximum" : one ? "average" : l.depthwise ? "depthwise" : "convolution"
  puts format("%-24s %dx%dx%d, %d kernels %dx%d, %s: %.3f of a step at most", l.name[-24..] || l.name, l.w, l.h, l.c, l.k, l.kw, l.kh, kind, off)
end
puts "left to the CPU: #{left.join(', ')}" unless left.empty?
File.binwrite("#{outdir}/weights.bin", weight_file)
File.binwrite("#{outdir}/operands.bin", operand_file)
last = layers.last
File.write("#{outdir}/net.h", <<~H)
  // By scripts/onnx-nvdla.rb from #{File.basename(model_path)} for #{kernels} kernels at a time: each layer, and where its weights and operands
  // begin in the files, in bytes, and whose output its input is (and for a sum the other one): 0 for the network's input, i for net[i - 1].
  // Its own output is at byte `at` of NET_BYTES for all of them, which later ones take over once nothing needs it any more.
  #{cpu_arrays}static const struct { Layer l; int weight, operand, from, with, at; Cpu cpu; } net[] = {
  #{text}};
  #define NET_CPU #{layers.count(&:cpu)}
  #define WEIGHT_BYTES #{weight_file.bytesize}
  #define NET_SMALL #{any_small ? 1 : 0}
  // 1: a layer has its weights in 4 bits
  #define OPERAND_BYTES #{operand_file.bytesize}
  #define NET_BYTES #{net_bytes}
  #define NET_IN #{in_shape.reduce(:*)}
  // #{in_shape[1]} rows of #{in_shape[2]} columns of #{in_shape[0]} channels
  #define NET_IN_SCALE #{in_quant.scale}
  #define NET_IN_ZERO #{in_quant.zero}
  #define NET_OUT #{shape.reduce(:*)}
  // #{shape[1]} rows of #{shape[2]} columns of #{shape[0]} channels
  #define NET_OUT_SCALE #{last.out.scale}
  #define NET_OUT_ZERO #{last.out.zero}
H
