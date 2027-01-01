#!/usr/bin/env ruby
# frozen_string_literal: true
# The operators of the custom domains (scripts/uopgen/vision/define.rb --ops), each by its definition in the model, by the
# fused standard graph, and, with VISION_OPS=LIBRARY (tools/vision-ops/build.sh), by its kernel alone: a model without the
# definitions, which only the kernel can run. All must be equal in every pixel. check.rb compares the standard graphs with
# ffmpeg and OpenCV themselves. ONNX Runtime is run by peer.py, through peer.rb.
require "tmpdir"
require_relative "peer"
require_relative "../../../scripts/uopgen/vision"
require_relative "../../../scripts/uopgen/vision/define"

V = UopGen::Vision
LIBRARY = ENV["VISION_OPS"].to_s.empty? ? nil : ENV["VISION_OPS"]
CV = V::CV
FF = V::FF
NO_KERNEL = [[FF, "convolution"]].freeze
G5 = [1, 2, 3, 2, 1].flat_map { |a| [1, 2, 3, 2, 1].map { |b| a * b } }
H = 67
W = 50
$count = $bad = 0
RNG = Random.new(5)
PEER = Peer.new
TMP = Dir.mktmpdir("custom")
at_exit { FileUtils.rm_rf(TMP) }

def expect(name, ok)
  $count += 1
  return if ok

  $bad += 1
  puts "FAIL #{name}"
end

def refused(name)
  yield
  expect("#{name} is not refused", false)
rescue V::Error
  expect(name, true)
end

def u8(shape, values) = Peer::Array_.new("uint8", shape, values.pack("C*"))

def result(model, x, kernels = false)
  path = File.join(TMP, "m#{$models = ($models || 0) + 1}.onnx")
  File.binwrite(path, model)
  PEER.run(path, { "x" => x }, library: kernels ? LIBRARY : nil)[0]
end

def same(a, b) = a.dtype == b.dtype && a.shape == b.shape && a.bytes == b.bytes

def functions_of(model) = V::Wire.fields(model).count { |f| f[0] == 25 }

# Without the definitions.
def bare(model)
  w = V::Wire
  top = w.fields(model).reject { |f| f[0] == 25 }.map do |number, encoded, payload|
    next [number, encoded] unless number == 7

    graph = w.fields(payload).map do |n, s, node|
      next [n, s] unless n == 1

      kept = w.join(w.fields(node).reject { |f| f[0] == 8 }) # the overload
      [n, +"".b.tap { |out| V::Onnx.bytes(out, 1, kept) }]
    end
    [number, +"".b.tap { |out| V::Onnx.bytes(out, 7, w.join(graph)) }]
  end
  w.join(top)
end

def model_of(nodes, out = "y", elem = V::Onnx::UINT8, inits = [], shape = nil, size: [H, W])
  graph = V::Onnx.graph(nodes, "g", [V::Define.image("x", size)], [V::Onnx.value(out, elem, shape)], inits)
  V::Onnx.serialize(V::Onnx.model(graph, { "" => 18, CV => 1, FF => 1 }, 10))
end

def custom(domain, name, inp, out, **attrs) = V::Nodes.custom_node(domain, name, inp, out, **attrs)

def cases
  table = RNG.bytes(256).bytes
  list = [[CV, "BitwiseNot"], [CV, "Transpose"], [FF, "negate"], [FF, "hflip"], [FF, "vflip"], [FF, "transpose"], [FF, "erosion"], [FF, "dilation"]]
           .map { |d, n| [d, n, {}] }
  list << [CV, "LUT", { table: table }] << [FF, "lut", { table: table }]
  [0, 1].each { |code| list << [CV, "Flip", { flipCode: code }] }
  %w[binary binary_inv trunc tozero tozero_inv].each { |kind| list << [CV, "Threshold", { thresh: 100, maxval: 200, type: kind }] }
  %w[reflect101 reflect replicate wrap].each { |kind| list << [CV, "CopyMakeBorder", { top: 3, bottom: 5, left: 7, right: 2, borderType: kind }] }
  [3, 5].each { |n| list << [CV, "GaussianBlur", { ksize: n }] }
  [3, 5, 7].each { |n| %w[Blur Erode Dilate].each { |name| list << [CV, name, { ksize: n }] } }
  list << [CV, "Filter2D", { kernel: [0, -1, 0, -1, 5, -1, 0, -1, 0], divisor: 1 }]
  list << [CV, "Filter2D", { kernel: [1, 2, 1, 2, 4, 2, 1, 2, 1], divisor: 16 }]
  list << [FF, "crop", { x: 4, y: 3, w: 20, h: 31 }]
  %w[ffmpeg reflect101].each do |border|
    list << [FF, "convolution", { matrix: G5, rdiv: V.f32(1.0 / 81), bias: 0.0, border: border }]
    list << [FF, "convolution", { matrix: [1, 0, -1, 2, 0, -2, 1, 0, -1], rdiv: 0.25, bias: 127.5, border: border }]
  end
  list
end

def main
  noise = Peer::Array_.new("uint8", [1, 1, H, W], RNG.bytes(H * W))
  ends = u8([1, 1, H, W], Array.new(H * W) { RNG.rand(2) * 255 })
  seen = {}
  cases.each do |domain, name, attrs|
    seen[[domain, name]] = true
    what = "#{domain}::#{name} #{attrs.to_s[0, 60]}"
    m = V::Define.define(model_of([custom(domain, name, "x", "y", **attrs)]))
    line = V::Nodes.filter_of(V::Define.parsed(m).graph.nodes[0])
    again = V::Nodes.filter_of(V::Nodes.node_of(line, "x", "y"))
    expect("#{what}: line to node and back", V::Nodes.compile_text([H, W], [line]) == V::Nodes.compile_text([H, W], [again]))
    [noise, ends].each do |x|
      want = result(V::Define.build([H, W], [line]), x)
      expect("#{what}, the definition", same(result(m, x), want))
      expect("#{what}, lowered", same(result(V::Define.lower(bare(m)), x), want))
      expect("#{what}, the kernel", same(result(bare(m), x, true), want)) if LIBRARY && !NO_KERNEL.include?([domain, name])
      expect("#{what}, both there", same(result(m, x, true), want)) if LIBRARY
    end
  end
  expect("every operator has a case", seen.keys.sort == V::Nodes::OPS.keys.sort)

  larger(noise)
  small = [custom(CV, "Blur", "x", "a", ksize: 3), custom(CV, "Blur", "a", "b", ksize: 3),
           custom(FF, "crop", "b", "c", x: 0, y: 0, w: 20, h: 20), custom(CV, "Blur", "c", "y", ksize: 3)]
  expect("one definition for each operator and size", functions_of(V::Define.define(model_of(small))) == 3)

  node = ->(op, ins, outs, **more) { V::Onnx.node(op, ins, outs, **more) }
  refused("a missing attribute") { V::Define.define(model_of([node.("GaussianBlur", ["x"], ["y"], domain: CV)])) }
  refused("an unknown operator") { V::Define.define(model_of([node.("Canny", ["x"], ["y"], domain: CV)])) }
  refused("an even window") { V::Define.define(model_of([custom(CV, "Blur", "x", "y", ksize: 4)])) }
  refused("a crop outside") { V::Define.lower(model_of([custom(FF, "crop", "x", "y", x: 40, y: 0, w: 20, h: 20)])) }
  refused("a kernel with no exact form") { V::Define.define(model_of([custom(CV, "Filter2D", "x", "y", kernel: [0, 0, 0, 0, 200, 0, 0, 0, 0], divisor: 1)])) }
  refused("a size that is not known") { V::Define.define(model_of([custom(CV, "BitwiseNot", "x", "y")], size: ["H", W])) }
  puts "#{$count - $bad} of #{$count} checks of the custom operators hold (#{LIBRARY ? 'with' : 'without'} the kernels)"
  $bad.zero?
end

# Filters in a larger model: a value read twice is kept, standard nodes stay, and what is in a row is fused.
def larger(noise)
  n = ->(op, ins, outs, **more) { V::Onnx.node(op, ins, outs, **more) }
  nodes = [custom(CV, "BitwiseNot", "x", "a"), custom(CV, "Flip", "a", "b", flipCode: 1),
           custom(CV, "GaussianBlur", "b", "c", ksize: 3), custom(CV, "BitwiseNot", "b", "d"),
           n.("Max", ["c", "d"], ["e"]), custom(FF, "crop", "e", "f", x: 1, y: 2, w: 32, h: 48),
           custom(FF, "transpose", "f", "g"), n.("Cast", ["g"], ["h"], to: V::Onnx::FLOAT), n.("Mul", ["h", "s"], ["y"])]
  m = model_of(nodes, "y", V::Onnx::FLOAT, [V::Onnx.tensor("s", [1.0 / 256], :float32, [])], [1, 1, 32, 48])
  with_defs = V::Define.define(m)
  flat = V::Define.lower(m)
  a = result(with_defs, noise)
  b = result(flat, noise)
  blurred = result(V::Define.build([H, W], ["negate", "hflip", "cv.gaussian 3"]), noise).bytes
  neg = noise.bytes.bytes.each_slice(W).flat_map { |row| row.reverse.map { |v| 255 - v } }
  most = blurred.bytes.zip(neg).map { |p, v| [p, 255 - v].max }.each_slice(W).to_a
  # [..., 2:50, 1:33], turned over, over 256
  turned = most[2...50].map { |row| row[1...33] }.transpose
  want = Peer::Array_.new("float32", [1, 1, 32, 48], turned.flatten.map { |v| v / 256.0 }.pack("e*"))
  expect("a larger model, by definitions", same(a, want))
  expect("a larger model, lowered", same(b, want))
  parsed = UopGen::OnnxModel.parse(flat)
  expect("lowering leaves standard operators only", parsed.graph.nodes.all? { |k| k.domain.empty? } && functions_of(flat).zero?)
  expect("lowering what has definitions", same(result(V::Define.lower(with_defs), noise), want))
  expect("a larger model, by kernels", same(result(bare(with_defs), noise, true), want)) if LIBRARY
  twice = model_of([custom(CV, "BitwiseNot", "x", "a"), custom(CV, "BitwiseNot", "a", "y")])
  expect("two that cancel are gone", UopGen::OnnxModel.parse(V::Define.lower(twice)).graph.nodes.map(&:op_type) == ["Identity"])
end

exit(main ? 0 : 1)
