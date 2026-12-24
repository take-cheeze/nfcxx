#!/usr/bin/env ruby
# ONNX to the NVDLA-style module (prototype, docs/notes/veryl-nvdla.md): a chain of int8 or uint8 layers, as onnxruntime's quantizer
# writes them in either format, becomes the layers of tests/veryl/nvdla/driver.h. Anything else is refused (exit 3).
#   scripts/onnx-nvdla.rb [--kernels=1|2|4] MODEL.onnx OUTDIR
# Layers: Conv (also depthwise), Gemm and MatMul by constants, MaxPool, AveragePool and GlobalAveragePool, each with what follows of adding a
# constant, Relu and Clip; as QLinear* or between DequantizeLinear and QuantizeLinear. Flatten and Reshape to a vector are free. A
# Softmax or ArgMax at the end is left to the CPU.
# OUTDIR gets weights.bin, operands.bin and net.h: the layers `net`, each with the bytes where its part of the files begins, and the NET_*
# sizes. The input is [row][column][channel] of int8: round(x / NET_IN_SCALE) + NET_IN_ZERO; so is the output, by atoms of 8 channels. A uint8
# tensor is taken for the int8 one of values less by 128.
# The module multiplies by a 16-bit integer / 2**shift, with one shift for a layer, and its bias has 16 bits and one shift for a layer too. What
# that can change of an output is printed for each layer, in steps of the output.
require "fileutils"
require_relative "uopgen/targets/onnx_model"
O = UopGen::OnnxModel

def refuse(why)
  warn "refused: #{why}"
  exit 3
end

kernels = 4
args = ARGV.reject { |arg| arg =~ /\A--kernels=([124])\z/ && (kernels = $1.to_i) }
abort "usage: onnx-nvdla.rb [--kernels=1|2|4] MODEL.onnx OUTDIR" unless args.size == 2 && args.none? { |a| a.start_with?("-") }
model_path, outdir = args
graph = O.load(model_path).graph
INITS = graph.initializers.is_a?(Hash) ? graph.initializers : graph.initializers.to_h { |t| [t.name, t] }

FORMATS = { O::FLOAT => "e*", O::UINT8 => "C*", O::INT8 => "c*", O::INT32 => "l<*", O::INT64 => "q<*" }.freeze
Constant = Struct.new(:dtype, :dims, :values)
def constant(name)
  t = INITS[name] or return nil
  format = FORMATS[t.dtype] or refuse "#{name}: element type #{t.dtype}"
  Constant.new(t.dtype, t.dims, t.data.unpack(format))
end

# How a tensor is stored: real = (stored - zero) * scale, with one scale and zero or one for each kernel. uint8 is moved to int8.
Quant = Struct.new(:scale, :zero, :dtype)
def quant(scale, zero, dtype = nil)
  s = constant(scale) or refuse "the scale #{scale} is not a constant"
  z = zero.to_s.empty? ? Constant.new(dtype || O::UINT8, [], [0]) : constant(zero)
  z or refuse "the zero point #{zero} is not a constant"
  Quant.new(s.values, z.values.map { |v| z.dtype == O::UINT8 ? v - 128 : v }, z.dtype)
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
  values = w.dtype == O::UINT8 ? w.values.map { |v| v - 128 } : w.values
  refuse "weights with a zero point that is not 0" unless q.zero.all?(&:zero?)
  refuse "weights of element type #{w.dtype}" unless [O::UINT8, O::INT8].include?(w.dtype)
  Weights.new(w.dims, values, q.scale)
end

# One layer in the reals: out[k] = sum or maximum of in * weight, + add[k], in low..high.
Layer = Struct.new(:name, :w, :h, :c, :k, :kw, :kh, :sx, :sy, :pads, :pad, :depthwise, :max, :input, :weight, :scale, :bias, :add, :low, :high, :out,
                   keyword_init: true)
layers = []
shape = nil      # [channels, rows, columns] of `current`, the tensor the chain is at
current = nil
stored = nil     # its Quant, or that of what a DequantizeLinear made it from
open = nil       # the layer whose output is not quantized yet
flat = false
floating = false # `current` is behind a DequantizeLinear
left = []        # nodes for the CPU
dequantized = {} # constants behind a DequantizeLinear: name => its node

real = ->(name) do # a constant's real values
  if (dq = dequantized[name])
    c, q = constant(dq.inputs[0]), quant(dq.inputs[1], dq.inputs[2], constant(dq.inputs[0]).dtype)
    values = c.dtype == O::UINT8 ? c.values.map { |v| v - 128 } : c.values
    per = q.scale.size == 1 ? 0 : 1
    refuse "#{name}: scales along more than one axis" if per == 1 && q.scale.size != values.size
    zero = q.dtype == O::UINT8 && c.dtype != O::UINT8 ? [0] : q.zero
    Constant.new(O::FLOAT, c.dims, values.each_with_index.map { |v, i| (v - zero[zero.size == 1 ? 0 : i]) * q.scale[i * per] })
  else
    constant(name)
  end
end
quantized_weights = ->(name) do
  dq = dequantized[name] or refuse "the weights #{name} are not quantized"
  weights(dq.inputs[0], dq.inputs[1], dq.inputs[2])
end

begin_layer = ->(node, **fields) do
  refuse "#{node.op_type} #{node.name}: the output of #{open.name} is not quantized" if open
  c, h, w = shape
  k = fields[:k] || c
  open = Layer.new(name: node.name.empty? ? "#{node.op_type}#{layers.size}" : node.name, w: w, h: h, c: c, k: k, kw: 1, kh: 1, sx: 1, sy: 1,
                   pads: [0, 0, 0, 0], pad: stored.zero, depthwise: false, max: false, input: stored, weight: nil, scale: [1.0], bias: [0] * k,
                   add: [0.0] * k, low: -Float::INFINITY, high: Float::INFINITY, **fields)
  shape = [k, (h + open.pads[0] + open.pads[2] - open.kh) / open.sy + 1, (w + open.pads[1] + open.pads[3] - open.kw) / open.sx + 1]
  refuse "#{open.name}: a kernel larger than its input" if shape.min < 1
end
finish = ->(q) do
  refuse "nothing to quantize" unless open || q == stored
  if open
    open.out = q
    layers << open
  end
  open, stored = nil, q
end
# Something onto the last layer: if its output was quantized already, that happens after this now, and once.
reopen = ->(what) do
  next if open
  refuse "#{what} before any layer" if layers.empty?
  open = layers.pop
end

window = ->(node, kh, kw) do # strides and [top, left, bottom, right]
  sy, sx = node["strides"] || [1, 1]
  refuse "#{node.op_type} with dilations" unless (node["dilations"] || []).all? { |d| d == 1 }
  _, h, w = shape
  pads = case (node["auto_pad"] || "NOTSET").to_s
         when "NOTSET", "" then node["pads"] || [0, 0, 0, 0]
         when "VALID" then [0, 0, 0, 0]
         when /\ASAME_(UPPER|LOWER)\z/
           less, more = [[h, sy, kh], [w, sx, kw]].map { |n, s, k| [((n + s - 1) / s - 1) * s + k - n, 0].max }
                                                 .map { |all| [all / 2, all - all / 2] }.transpose
           less, more = more, less if $1 == "LOWER"
           less + more
         else refuse "auto_pad #{node['auto_pad']}"
         end
  refuse "#{node.op_type} in #{pads.size / 2} dimensions" unless pads.size == 4
  { kh: kh, kw: kw, sy: sy, sx: sx, pads: pads }
end
convolution = ->(node, w, bias) do
  k, per, kh, kw = w.dims
  refuse "Conv in #{w.dims.size - 2} dimensions" unless w.dims.size == 4
  refuse "Conv behind a Flatten" if flat
  group = node["group"] || 1
  depthwise = group > 1
  refuse "Conv with #{group} groups for #{shape[0]} channels and #{k} kernels" if depthwise && !(group == shape[0] && k == group)
  refuse "Conv of #{per} channels on #{shape[0]}" unless per * group == shape[0]
  begin_layer.call(node, k: k, depthwise: depthwise, weight: w.values, scale: w.scale, bias: bias || [0] * k, **window.call(node, kh, kw))
end
# inputs * outputs weights, by inputs if `by_input`: a convolution whose kernels are as large as the input.
dense = ->(node, w, by_input, bias) do
  refuse "#{node.op_type} with weights of #{w.dims.size} dimensions" unless w.dims.size == 2
  inputs, k = by_input ? w.dims : w.dims.reverse
  c, h, wide = shape
  refuse "#{node.op_type} of #{inputs} inputs on #{shape.join('x')}" unless inputs == c * h * wide
  refuse "#{node.op_type} on something that is no vector" unless flat || h * wide == 1
  values = by_input ? w.values.each_slice(k).to_a.transpose.flatten : w.values
  begin_layer.call(node, k: k, kh: h, kw: wide, weight: values, scale: w.scale, bias: bias || [0] * k)
  flat = true
end
pool = ->(node, max, global) do
  _, h, w = shape
  kh, kw = global ? [h, w] : node["kernel_shape"]
  fields = global ? { kh: kh, kw: kw } : window.call(node, kh, kw)
  if (node["ceil_mode"] || 0) != 0 # more padding behind, but for a window that would begin in it
    refuse "AveragePool with ceil_mode" unless max
    top, left_, bottom, right = fields[:pads]
    bottom, right = [[h, top, bottom, kh, fields[:sy]], [w, left_, right, kw, fields[:sx]]].map do |n, a, b, size, s|
      rest = (n + a + b - size) % s
      more = rest.zero? ? 0 : s - rest
      (n + a + b - size) / s * s + s >= n + a ? b : b + more
    end
    fields[:pads] = [top, left_, bottom, right]
  end
  unless max || (node["count_include_pad"] || 0) != 0 || fields[:pads]&.all?(&:zero?) != false
    refuse "AveragePool that leaves the padding out"
  end
  begin_layer.call(node, depthwise: true, max: max, scale: [max ? 1.0 : 1.0 / (kh * kw)], pad: max ? -128 : stored.zero, **fields)
end
add = ->(name) do
  c = real.call(name) or refuse "Add of two tensors that are not constant"
  values = c.values
  refuse "Add of #{c.dims.join('x')}" unless values.size == 1 || (values.size == open.k && (c.dims.max == open.k))
  refuse "Add behind a Relu" unless open.low.infinite? && open.high.infinite?
  open.add = open.add.each_with_index.map { |a, i| a + values[values.size == 1 ? 0 : i] }
end
clamp = ->(low, high) { open.low, open.high = [open.low, low].max, [open.high, high].min }

inputs = graph.inputs.reject { |v| INITS.key?(v.name) }
refuse "#{inputs.size} inputs" unless inputs.size == 1
input = inputs[0]
dims = input.dims.dup
dims[0] = 1 unless dims[0].is_a?(Integer) && dims[0].positive? # any batch: one image at a time
refuse "an input of #{input.dims.inspect}: [batch, channels, rows, columns] only" unless dims.size == 4 && dims.all? { |d| d.is_a?(Integer) && d.positive? }
_, *shape = dims
in_shape = shape.dup
current = input.name

graph.nodes.each do |node|
  op, ins = node.op_type, node.inputs
  if op == "DequantizeLinear" && INITS.key?(ins[0])
    dequantized[node.outputs[0]] = node
    next
  end
  if %w[Add Mul].include?(op) && ins[1] == current && ins[0] != current then ins = ins.reverse
  elsif op == "QLinearAdd" && ins[3] == current && ins[0] != current then ins = ins[3, 3] + ins[0, 3] + ins[6..]
  end
  refuse "#{op} #{node.name}: not on the output of the node before it (a chain only)" unless ins[0] == current
  unless left.empty?
    refuse "#{op} behind #{left.join(', ')}" unless %w[QuantizeLinear DequantizeLinear].include?(op)
    current = node.outputs[0]
    next
  end
  given = ->(q) { stored ? (refuse "#{op}: its input's scale is not the one it was made with" unless q.scale == stored.scale && q.zero == stored.zero) : stored = q }
  case op
  when "QuantizeLinear"
    q = activation(ins[1], ins[2])
    stored.nil? ? stored = q : (open || q == stored ? finish.call(q) : (begin_layer.call(node, depthwise: true); finish.call(q)))
    floating = false
  when "DequantizeLinear"
    given.call(activation(ins[1], ins[2]))
    floating = true
  when "QLinearConv"
    given.call(activation(ins[1], ins[2]))
    convolution.call(node, weights(ins[3], ins[4], ins[5]), ins[8] && constant(ins[8]).values)
    finish.call(activation(ins[6], ins[7]))
  when "QLinearMatMul", "QGemm"
    given.call(activation(ins[1], ins[2]))
    gemm = op == "QGemm"
    refuse "QGemm with transA or alpha" if gemm && ((node["transA"] || 0) != 0 || (node["alpha"] || 1.0) != 1.0)
    dense.call(node, weights(ins[3], ins[4], ins[5]), !gemm || (node["transB"] || 0) == 0, gemm && !ins[6].to_s.empty? ? constant(ins[6]).values : nil)
    finish.call(gemm ? activation(ins[7], ins[8]) : activation(ins[6], ins[7]))
  when "QLinearAdd"
    given.call(activation(ins[1], ins[2]))
    dequantized[ins[3]] = O::Node.new("DequantizeLinear", "", "", ins[3, 3], [], {})
    reopen.call(op)
    add.call(ins[3])
    finish.call(activation(ins[6], ins[7]))
  when "QLinearGlobalAveragePool", "QLinearAveragePool"
    given.call(activation(ins[1], ins[2]))
    refuse "#{op} of channels_last" unless (node["channels_last"] || 0) == 0
    pool.call(node, false, op.include?("Global"))
    finish.call(activation(ins[3], ins[4]))
  when "Conv"
    w = quantized_weights.call(ins[1])
    convolution.call(node, w, nil)
    open.add = real.call(ins[2]).values if ins[2] && !ins[2].empty?
  when "Gemm", "MatMul"
    gemm = op == "Gemm"
    refuse "Gemm with transA, alpha or beta" if gemm && ((node["transA"] || 0) != 0 || (node["alpha"] || 1.0) != 1.0 || (node["beta"] || 1.0) != 1.0)
    dense.call(node, quantized_weights.call(ins[1]), !gemm || (node["transB"] || 0) == 0, nil)
    add.call(ins[2]) if gemm && ins[2] && !ins[2].empty?
  when "MaxPool"
    refuse "MaxPool with indices" if node.outputs.size > 1
    pool.call(node, true, false)
    finish.call(stored) unless floating # a quantized tensor's maximum has its scale
  when "AveragePool" then pool.call(node, false, false)
  when "GlobalAveragePool" then pool.call(node, false, true)
  when "Relu", "Clip", "Add"
    reopen.call(op)
    if op == "Add" then add.call(ins[1])
    elsif op == "Relu"
      refuse "Relu on a quantized tensor with zero point #{stored.zero}" unless floating || stored.zero.zero?
      clamp.call(0.0, Float::INFINITY)
    else
      bounds = [1, 2].map { |i| ins[i] && !ins[i].empty? ? real.call(ins[i]).values[0] : nil }
      clamp.call(bounds[0] || node["min"] || -Float::INFINITY, bounds[1] || node["max"] || Float::INFINITY)
    end
    finish.call(stored) unless floating
  when "Flatten", "Reshape", "Squeeze"
    if op == "Flatten" then refuse "Flatten of axis #{node['axis']}" unless (node["axis"] || 1) == 1
    elsif op == "Reshape"
      to = constant(ins[1]) or refuse "Reshape to a shape that is not a constant"
      n = shape.reduce(:*)
      refuse "Reshape to #{to.values.inspect}: a vector only" unless to.values.size == 2 && [-1, n].include?(to.values[1])
    end
    flat = true
  when "Softmax", "QLinearSoftmax", "ArgMax" then left << op
  else refuse "#{op} #{node.name}"
  end
  current = node.outputs[0]
end
refuse "the output of #{open.name} is not quantized" if open
refuse "no layers" if layers.empty?
refuse "the graph's output is not the last node's" unless graph.outputs.map(&:name) == [current]

# The integers of each layer.
FileUtils.mkdir_p(outdir)
weight_file, operand_file, text = "".b, "".b, +""
layers.each_with_index do |l, i|
  image = i.zero? && l.c <= 4 && !l.depthwise
  refuse "#{l.name}: an input of #{l.c} channels only for a convolution of 1 to 4, or as atoms of 8" if i.zero? && !image && l.c < 8
  per_kernel = l.depthwise ? 1 : l.c
  one = l.weight.nil?
  size = per_kernel * l.kh * l.kw
  refuse "#{l.name}: scales for #{l.scale.size} kernels of #{l.k}" unless [1, l.k].include?(l.scale.size)
  scale = ->(k) { l.scale[l.scale.size == 1 ? 0 : k] }
  # out = (sum + bias) * ratio, with all that is added in the bias
  ratio = (0...l.k).map { |k| l.input.scale * scale.call(k) / l.out.scale }
  refuse "#{l.name}: scale #{ratio.min}" unless ratio.all? { |r| r.positive? && r.finite? }
  bias = (0...l.k).map do |k|
    sum = one ? (l.max ? 1 : size) : l.weight[k * size, size].sum
    l.bias[k] - l.input.zero * sum + (l.add[k] / (l.input.scale * scale.call(k))) + l.out.zero / ratio[k]
  end
  relu = false
  at = ->(v) { v.infinite? ? v : (v / l.out.scale).round + l.out.zero }
  low, high = at.call(l.low), at.call(l.high)
  if low > -128 then low.zero? && l.out.zero.zero? ? relu = true : refuse("#{l.name}: its smallest output is stored as #{low}, not -128 or a zero point of 0") end
  refuse "#{l.name}: its largest output is stored as #{high}, below 127" if high < 127
  shift = [31, Math.log2(32767 / ratio.max).floor].min
  refuse "#{l.name}: scale #{ratio.max}" if shift.negative?
  multiplier = ratio.map { |r| (r * 2.0**shift).round }
  bias_shift = [0, Math.log2([bias.map(&:abs).max / 32767, 1e-9].max).ceil].max
  refuse "#{l.name}: a bias of #{bias.map(&:abs).max.round}" if bias_shift > 16
  bias16 = bias.map { |b| (b / 2.0**bias_shift).round.clamp(-32768, 32767) }
  off = (0...l.k).map { |k| 255 * (multiplier[k] / 2.0**shift / ratio[k] - 1).abs + (bias16[k] * 2.0**bias_shift - bias[k]).abs * ratio[k] }.max

  atoms, columns = 1, l.kw
  pixels = 8 / l.c if image
  if image then atoms, columns = (l.kw + pixels - 1) / pixels, 1
  elsif !l.depthwise then atoms = (l.c + 7) / 8
  end
  rounded = (l.k + kernels - 1) / kernels * kernels
  top, left_, bottom, right = l.pads
  # in the order of driver.h's Layer
  numbers = [l.w, l.h, l.c, l.k, l.kw, l.kh, l.sx, l.sy, left_, right, top, bottom, l.pad, 0, bias_shift, shift]
  text << "    {{#{(numbers + [relu, image, l.depthwise, l.max]).join(', ')}}, #{weight_file.bytesize}, #{operand_file.bytesize}}, // #{l.name.gsub(/[^\w.\/ ]/, '_')}\n"
  bytes = []
  (0...rounded).step(8) do |group|
    atoms.times do |a|
      l.kh.times do |r|
        columns.times do |s|
          (group...[group + 8, rounded].min).each do |k|
            8.times do |b| # driver.h's weight_at
              column, channel, there = if l.depthwise then [s, 0, b == k % 8]
                                       elsif image then [l.kw - 1 - a * pixels - (7 - b) / l.c, l.c - 1 - (7 - b) % l.c, (7 - b) / l.c < pixels]
                                       else [s, a * 8 + b, a * 8 + b < l.c]
                                       end
              there &&= column >= 0 && k < l.k
              bytes << (!there ? 0 : one ? 1 : l.weight[((k * per_kernel + channel) * l.kh + r) * l.kw + column])
            end
          end
        end
      end
    end
  end
  weight_file << bytes.pack("c*")
  operand_file << (0...rounded).flat_map { |k| k < l.k ? [bias16[k], multiplier[k]] : [0, 0] }.pack("s<*")
  kind = l.max ? "maximum" : one ? "average" : l.depthwise ? "depthwise" : "convolution"
  puts format("%-24s %dx%dx%d, %d kernels %dx%d, %s: %.3f of a step at most", l.name[-24..] || l.name, l.w, l.h, l.c, l.k, l.kw, l.kh, kind, off)
end
puts "left to the CPU: #{left.join(', ')}" unless left.empty?
File.binwrite("#{outdir}/weights.bin", weight_file)
File.binwrite("#{outdir}/operands.bin", operand_file)
last = layers.last
in_quant = layers[0].input
File.write("#{outdir}/net.h", <<~H)
  // By scripts/onnx-nvdla.rb from #{File.basename(model_path)} for #{kernels} kernels at a time: each layer, and where its weights and operands
  // begin in the files, in bytes.
  static const struct { Layer l; int weight, operand; } net[] = {
  #{text}};
  #define WEIGHT_BYTES #{weight_file.bytesize}
  #define OPERAND_BYTES #{operand_file.bytesize}
  #define NET_IN #{in_shape.reduce(:*)}
  // #{in_shape[1]} rows of #{in_shape[2]} columns of #{in_shape[0]} channels
  #define NET_IN_SCALE #{in_quant.scale}
  #define NET_IN_ZERO #{in_quant.zero}
  #define NET_OUT #{shape.reduce(:*)}
  // #{shape[1]} rows of #{shape[2]} columns of #{shape[0]} channels
  #define NET_OUT_SCALE #{last.out.scale}
  #define NET_OUT_ZERO #{last.out.zero}
H
