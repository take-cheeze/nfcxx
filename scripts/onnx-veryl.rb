#!/usr/bin/env ruby
# ONNX to Veryl (prototype, docs/notes/veryl-hls.md): a chain of int8 QLinearMatMul, each with an optional Relu, becomes a
# C++ kernel and, through Path B and scripts/pathb-veryl-emit.rb, one state machine. Anything else is refused (exit 3).
#   scripts/onnx-veryl.rb [--lanes=N] MODEL.onnx OUTDIR
# --lanes (2, 4 or 8) computes N products a cycle: the ports of x, w<i> and h<i> are N elements wide, the inputs of every
# layer have to be a multiple of N, and weights<i>.bin has one output's weights after another instead of row-major order.
# OUTDIR gets model.cpp, model.ir and model.veryl (module onnx_model). Its RAM ports: x (the input), y (the output), and
# for layer i w<i> (int8 weights), t<i> (256 int32 thresholds) and h<i> (its output, but the last). Their contents for
# w<i> and t<i> are weights<i>.bin (row-major) and thresholds<i>.bin (little-endian); dims.h has the sizes. Needs
# scripts/setup-pathb.sh.
require "rbconfig"
require "fileutils"
require_relative "uopgen/targets/onnx_model"

def refuse(why)
  warn "refused: #{why}"
  exit 3
end

lanes = 1
args = ARGV.reject { |arg| arg =~ /\A--lanes=([1248])\z/ && (lanes = $1.to_i) }
abort "usage: onnx-veryl.rb [--lanes=1|2|4|8] MODEL.onnx OUTDIR" unless args.size == 2 && args.none? { |a| a.start_with?("-") }
model_path, outdir = args
graph = UopGen::OnnxModel.load(model_path).graph
inits = graph.initializers.is_a?(Hash) ? graph.initializers : graph.initializers.to_h { |t| [t.name, t] }

# A chain: QLinearMatMul, optionally Relu, and again, each on the output of the one before it.
nodes = graph.nodes.dup
chain = []
last = nil
until nodes.empty?
  matmul = nodes.shift
  refuse "#{matmul.op_type} where a QLinearMatMul was expected" unless matmul.op_type == "QLinearMatMul"
  refuse "a layer that does not take the output of the one before it" if last && matmul.inputs[0] != last
  relu = nodes.first&.op_type == "Relu" ? nodes.shift : nil
  refuse "Relu on something other than the matmul before it" if relu && relu.inputs != matmul.outputs
  last = (relu || matmul).outputs[0]
  chain << [matmul, !relu.nil?]
end
refuse "no QLinearMatMul" if chain.empty?
refuse "the graph output is not the last node's" unless graph.outputs.map(&:name) == [last]

constant = lambda do |name, dtype, format|
  t = inits[name] or refuse "#{name} is not a constant"
  refuse "#{name}: element type #{t.dtype}" unless t.dtype == dtype
  refuse "#{name}: one scale and zero point for the whole tensor only" unless t.size == 1
  t.data.unpack1(format)
end
float = ->(n) { constant.call(n, UopGen::OnnxModel::FLOAT, "e") }
byte = ->(n) { constant.call(n, UopGen::OnnxModel::INT8, "c") }
single = ->(v) { [v].pack("f").unpack1("f") }

x_name = chain[0][0].inputs[0]
x = graph.inputs.find { |v| v.name == x_name } or refuse "#{x_name} is not a graph input"
refuse "int8 operands only" unless x.dtype == UopGen::OnnxModel::INT8
refuse "static two-dimensional shapes only" unless x.dims.size == 2 && x.dims.all?(Integer)
m, inputs = x.dims

k = inputs
layers = chain.map do |matmul, relu|
  _, xs, xz, w_name, ws, wz, ys, yz = matmul.inputs
  w = inits[w_name] or refuse "the weights are not a constant"
  refuse "int8 operands only" unless w.dtype == UopGen::OnnxModel::INT8
  refuse "shapes do not multiply" unless w.dims.size == 2 && w.dims[0] == k
  n = w.dims[1]
  refuse "a tensor of one element" if [m * k, k * n, m * n].min < 2
  refuse "#{lanes} lanes for a layer of #{k} inputs: not a multiple with two rows or more" if lanes > 1 && (k % lanes != 0 || k == lanes)
  x_zero, w_zero, y_zero = byte.call(xz), byte.call(wz), byte.call(yz)
  # Requantization, as onnxruntime computes it in float32: round(acc * scale) half to even, plus the zero point,
  # saturated.
  scale = single.call(single.call(float.call(xs) * float.call(ws)) / float.call(ys))
  refuse "scale #{scale}" unless scale > 0 && scale.finite?
  requantize = lambda do |acc|
    product = single.call(single.call(acc.to_f) * scale)
    product.finite? ? (product.round(half: :even) + y_zero).clamp(-128, 127) : (acc > 0 ? 127 : -128)
  end
  # It rises with acc, so it is the number of thresholds that acc reaches, minus 128. thresholds[u] is the smallest
  # sum whose output is u - 128 or more, found once here; the hardware searches them in 8 steps.
  bound = k * 255 * 255
  refuse "#{k} terms can overflow the sum" if bound >= 2**31 - 1
  thresholds = (0..255).map do |u|
    next -2**31 if requantize.call(-bound) >= u - 128
    next 2**31 - 1 if requantize.call(bound) < u - 128
    (-bound..bound).bsearch { |acc| requantize.call(acc) >= u - 128 }
  end
  layer = { k: k, n: n, x_zero: x_zero, w_zero: w_zero, relu: relu, weights: w.data, thresholds: thresholds }
  k = n
  layer
end

FileUtils.mkdir_p(outdir)
layers.each_with_index do |l, i|
  weights = lanes == 1 ? l[:weights] : l[:weights].bytes.each_slice(l[:n]).to_a.transpose.flatten.pack("C*")
  File.binwrite("#{outdir}/weights#{i}.bin", weights)
  File.binwrite("#{outdir}/thresholds#{i}.bin", l[:thresholds].pack("l<*"))
end
count = layers.size
File.write("#{outdir}/dims.h", <<~H)
  #define M #{m}
  #define K #{inputs}
  #define N #{layers.last[:n]}
  #define LAYERS #{count}
  #define LANES #{lanes}
  #define FOR_LAYERS(F) #{(0...count).map { |i| "F(#{i})" }.join(' ')}
  #define FOR_HIDDEN(F) #{(0...count - 1).map { |i| "F(#{i})" }.join(' ')}
  #{layers.each_with_index.map { |l, i| "#define W#{i} #{l[:k] * l[:n]}\n#define H#{i} #{m * l[:n]}" }.join("\n")}
H

# One function, a loop nest for each layer; h<i> is the RAM between layer i and the next.
params = ["const signed char x[]"]
layers.each_index { |i| params.push("const signed char w#{i}[]", "const int t#{i}[]") }
(0...count - 1).each { |i| params << "signed char h#{i}[]" }
params << "signed char y[]"
loops = layers.each_with_index.map do |l, i|
  from = i == 0 ? "x" : "h#{i - 1}"
  to = i == count - 1 ? "y" : "h#{i}"
  product = ->(a, b) { "acc += (#{from}[#{a}] - (#{l[:x_zero]})) * (w#{i}[#{b}] - (#{l[:w_zero]}));" }
  sum = if lanes == 1
          <<~CPP
            for (int k = 0; k < #{l[:k]}; k++)
                #{product.call("i * #{l[:k]} + k", "k * #{l[:n]} + j")}
          CPP
        else
          <<~CPP
            for (int k = 0; k < #{l[:k]}; k += #{lanes})
                for (int l = 0; l < #{lanes}; l++)
                    #{product.call("i * #{l[:k]} + k + l", "j * #{l[:k]} + k + l")}
          CPP
        end
  <<~CPP.gsub(/^(?=.)/, "    ")
    // Layer #{i}: #{m}x#{l[:k]} by #{l[:k]}x#{l[:n]}#{', Relu' if l[:relu]}.
    for (int i = 0; i < #{m}; i++)
        for (int j = 0; j < #{l[:n]}; j++) {
            int acc = 0;
    #{sum.chomp.gsub("\n", "\n        ").prepend("        ")}
            int u = 0; // requantize: the largest u with acc >= t[u]
            for (int step = 128; step > 0; step >>= 1)
                if (acc >= t#{i}[u + step]) u += step;
            int v = u - 128;
    #{"        v = v < 0 ? 0 : v;\n" if l[:relu]}        #{to}[i * #{l[:n]} + j] = v;
        }
  CPP
end
File.write("#{outdir}/model.cpp", <<~CPP)
  // Generated by scripts/onnx-veryl.rb from #{File.basename(model_path)}: #{count} QLinearMatMul layer#{'s' if count > 1}.
  extern "C" void onnx_model(#{params.join(', ')}) {
  #{loops.join}}
CPP

depth = ["x=#{m * inputs}", "y=#{m * layers.last[:n]}"]
layers.each_with_index { |l, i| depth.push("w#{i}=#{l[:k] * l[:n]}", "t#{i}=256") }
(0...count - 1).each { |i| depth << "h#{i}=#{m * layers[i][:n]}" }
wide = ["x", *layers.each_index.map { |i| "w#{i}" }, *(0...count - 1).map { |i| "h#{i}" }].map { |port| "#{port}=#{lanes}" }
ir = IO.popen([RbConfig.ruby, "#{__dir__}/pathb-dump.rb", "--ir", "#{outdir}/model.cpp"], &:read)
abort "onnx-veryl: pathb-dump.rb failed" unless $?.success?
File.write("#{outdir}/model.ir", ir)
veryl = IO.popen([RbConfig.ruby, "#{__dir__}/pathb-veryl-emit.rb", "--top=onnx_model", "--depth=#{depth.join(',')}",
                  *(["--lanes=#{wide.join(',')}"] if lanes > 1), "--unroll=#{[lanes, 8].max}", # 8: the steps of the search
                  "#{outdir}/model.ir"], &:read)
exit $?.exitstatus unless $?.success?
File.write("#{outdir}/model.veryl", veryl)
