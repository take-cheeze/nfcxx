#!/usr/bin/env ruby
# frozen_string_literal: true
# scripts/uopgen/targets/onnx_graph.rb: what the generators that read ONNX share. The values are worked out by hand, or here from the
# definition in the ONNX specification.
require "json"
require_relative "../../../scripts/uopgen/targets/onnx_graph"

OG = UopGen::OnnxGraph
OM = UopGen::OnnxModel
$checks = 0

def check(cond, msg)
  $checks += 1
  abort "FAIL: #{msg}" unless cond
end

def refused(what, pattern)
  yield
  check(false, "#{what} is not refused")
rescue OG::Error => e
  check(e.message.match?(pattern), "#{what}: #{e.message}")
end

def tensor(name, type, dims, vals, pack) = OM::Tensor.new(name, type, dims, vals.pack(pack))
def node(op, ins, out, **a) = OM::Node.new(op, "", "", ins, [out], a.transform_keys(&:to_s))
def graph(nodes, tensors, outputs = []) = OM::Graph.new("g", nodes, tensors.to_h { |t| [t.name, t] }, [], outputs.map { |o| OM::Value.new(o, 1, []) }, {})

# 1. padding: the cases that tests/uop/metis/test_onnx_legalize.py has too, then the definition itself
JSON.parse(File.read("#{__dir__}/same_pads.json")).each do |c|
  got = OG.same_pads(*c.values_at("auto_pad", "spatial", "kernel", "strides", "dilations"))
  check(got == c.values_at("begin", "end"), "same_pads #{c}: #{got}")
end
(1..12).to_a.product((1..5).to_a, (1..4).to_a, (1..3).to_a).each do |n, k, s, d|
  up, low = %w[SAME_UPPER SAME_LOWER].map { |a| OG.same_pads(a, [n], [k], [s], [d]).flatten }
  reach = (k - 1) * d + 1
  steps = (n + up.sum - reach) / s + 1
  check(up == low.reverse && [0, 1].include?(up[1] - up[0]), "SAME of #{[n, k, s, d]}: #{up} and #{low}")
  check(steps == (n.to_f / s).ceil, "SAME of #{[n, k, s, d]}: #{steps} steps")
end
refused("an unknown auto_pad", /auto_pad SAME/) { OG.same_pads("SAME", [5], [3]) }

w = OG.window(node("Conv", %w[x w], "y"), [9, 9], [3, 5])
check(w.to_a == [[3, 5], [1, 1], [1, 1], [0, 0], [0, 0]] && w.pads == [0, 0, 0, 0], "a window's defaults: #{w}")
w = OG.window(node("MaxPool", %w[x], "y", kernel_shape: [3, 2], strides: [2, 1], pads: [1, 0, 2, 1]), [9, 9])
check(w.begins == [1, 0] && w.ends == [2, 1] && w.pads == [1, 0, 2, 1], "a window's pads: #{w}")
w = OG.window(node("Conv", %w[x w], "y", auto_pad: "SAME_UPPER".b, dilations: [2, 2]), [7, 7], [3, 3])
check(w.pads == [2, 2, 2, 2], "a dilated window's SAME: #{w}")
refused("pads for another rank", /pads \[1, 1\]/) { OG.window(node("Conv", %w[x w], "y", pads: [1, 1]), [7, 7], [3, 3]) }

# 2. constants of every type, from initializers and Constant nodes
halves = { 0x3c00 => 1.0, 0xc000 => -2.0, 0x3555 => 1365 * 2.0**-12, 0x0001 => 2.0**-24, 0x8000 => -0.0, 0x7c00 => Float::INFINITY, 0x7bff => 65_504.0 }
halves.each { |bits, v| check(OG.half(bits) == v, "half #{bits.to_s(16)}: #{OG.half(bits)}") }
check(OG.half(0x7e00).nan?, "half NaN")
types = { f: [OM::FLOAT, [0.5, -2.0], "e*"], d: [OM::DOUBLE, [0.1, 3.0], "E*"], b: [OM::INT8, [-128, 127], "c*"], u: [OM::UINT8, [0, 255], "C*"],
          i: [OM::INT32, [-7, 1 << 30], "l<*"], l: [OM::INT64, [-1, 1 << 40], "q<*"] }
tensors = types.map { |n, (t, v, p)| tensor(n.to_s, t, [2], v, p) }
held = tensor("", OM::FLOAT16, [2], [0x3c00, 0xc000], "v*")
c = OG::Constants.new(graph([node("Constant", [], "h", value: held)], tensors + [tensor("bool", 9, [1], [1], "C")]))
types.each { |n, (t, v, _)| check(c[n.to_s].data == v && c[n.to_s].dtype == t && c[n.to_s].floats == v, "constant #{n}: #{c[n.to_s]}") }
check(c["h"].data == [1.0, -2.0] && c.key?("h") && c.tensor("h").equal?(held), "a Constant node: #{c["h"]}")
check(c["f"].equal?(c["f"]) && c["f"].data.frozen?, "a constant is read once, and nobody can change it")
check(c["none"].nil? && c[""].nil? && c[nil].nil? && !c.key?("none"), "what is not a constant")
refused("a type without numbers", /bool: data type 9/) { c["bool"] }

# 3. quantized constants
tensors = [tensor("w", OM::INT8, [2, 3], [1, 2, 3, -4, -5, -6], "c*"), tensor("s", OM::FLOAT, [], [0.5], "e*"), tensor("s2", OM::FLOAT, [2], [0.5, 2.0], "e*"),
           tensor("s3", OM::FLOAT, [3], [1.0, 2.0, 4.0], "e*"), tensor("z2", OM::INT8, [2], [1, -1], "c*"), tensor("u", OM::UINT8, [2], [0, 200], "C*"),
           tensor("zu", OM::UINT8, [], [128], "C*"), tensor("zi", OM::INT8, [], [-3], "c*")]
c = OG::Constants.new(graph([], tensors))
dq = ->(ins, **a) { c.dequantized(node("DequantizeLinear", ins, "r", **a)) }
check(dq.(%w[w s]).floats == [0.5, 1.0, 1.5, -2.0, -2.5, -3.0], "one scale, no zero point")
check(dq.(%w[w s2 z2], axis: 0).floats == [0.0, 0.5, 1.0, -6.0, -8.0, -10.0], "a scale and a zero point for each row")
check(dq.(%w[w s3]).floats == [1.0, 4.0, 12.0, -4.0, -10.0, -24.0], "a scale for each column: axis 1 if none is given")
check(dq.(%w[w s3], axis: -1).floats == dq.(%w[w s3]).floats, "a negative axis")
check(dq.(%w[u s zu]).floats == [-64.0, 36.0], "uint8 with a zero point")
check(dq.(%w[x s]).nil?, "an activation is no constant")
refused("scales that fit no axis", /scales of 3/) { dq.(%w[w s3], axis: 0) }
refused("a computed scale", /the scale t is not a constant/) { dq.(%w[w t]) }
refused("a computed zero point", /the zero point t is not a constant/) { dq.(%w[w s t]) }
check(c.quant("s", nil).to_a == [[0.5], [0], OM::UINT8] && c.quant("s", "zi").to_a == [[0.5], [-3], OM::INT8], "Quant's dtype is its zero point's")
# floats to 8 bits: half to even, saturated
c["f"] = OG::Const.new([2, 3], [0.25, 0.75, 1.0, -100.0, 3.1, 500.0], nil, nil, OM::FLOAT)
qu = ->(ins, **a) { c.quantized(node("QuantizeLinear", ins, "r", **a)) }
got = qu.(%w[f s zi])
check(got.data == [-3, -1, -1, -128, 3, 127] && got.dtype == OM::INT8 && got.scale.nil?, "to int8: #{got}")
got = qu.(%w[f s2 z2], axis: 0)
check(got.data == [1, 3, 3, -51, 1, 127], "to int8, a scale for each row: #{got}")
check(qu.(%w[f s]).data == [0, 2, 2, 0, 6, 255], "to uint8: #{qu.(%w[f s])}")
check(qu.(%w[x s]).nil?, "an activation is not quantized here")
# a type that a Constant node's zero point has, not only an initializer's
c = OG::Constants.new(graph([node("Constant", [], "z", value: tensor("", OM::INT8, [], [-3], "c*"))], tensors))
check(c.quant("s", "z").dtype == OM::INT8, "the dtype of a Constant node's zero point")

# 4. uses: a node counts once however often it reads the value, an output of the graph too
u = OG.uses(graph([node("Add", %w[a a], "b"), node("Relu", %w[b], "c"), node("Neg", %w[b], "d")], [], %w[c b]))
check(u["a"] == 1 && u["b"] == 3 && u["c"] == 1 && u["d"].zero?, "uses: #{u}")

# 5. who makes a value and who reads it: here a node that reads it twice is there twice
g = graph([node("Add", %w[a a], "b"), node("Split", %w[b], "c"), node("Clip", ["b", "", "a"], "d")], [])
g.nodes[1].outputs = %w[c e]
by, at = OG.makers(g), OG.readers(g)
check(by.keys == %w[b c e d] && by["e"].equal?(g.nodes[1]) && by["a"].nil?, "makers: #{by.keys}")
check(at["a"] == [0, 0, 2] && at["b"] == [1, 2] && at["d"] == [] && !at.key?("") && !at.key?("d"), "readers: #{at}")

# 6. a constant as one number or as integers, only of the types asked for; and one worked out when it is asked for
tensors = [tensor("h", OM::FLOAT16, [], [0x3c00], "v*"), tensor("f", OM::FLOAT, [1, 1], [0.5], "e*"), tensor("i", OM::INT32, [2], [3, -1], "l<*"),
           tensor("l", OM::INT64, [1], [7], "q<*")]
c = OG::Constants.new(graph([], tensors))
check(c.scalar("h") == 1.0 && c.scalar("f") == 0.5 && c.scalar("h", [OM::FLOAT]).nil?, "scalar")
check([c.scalar("i"), c.scalar("l"), c.scalar("none"), c.scalar(""), c.scalar(nil)].none?, "what is no real number")
check(c.ints("i") == [3, -1] && c.ints("l") == [7] && c.ints("i", [OM::INT64]).nil? && c.ints("f").nil? && c.ints("none").nil?, "ints")
made = 0
c.later("m") { made += 1; tensor("m", OM::FLOAT, [], [2.5], "e*") }
check(c.key?("m") && made.zero?, "not worked out before it is asked for")
check(c.scalar("m") == 2.5 && c.tensor("m").dims == [] && c["m"].data == [2.5] && made == 1, "worked out once: #{made}")

puts "tests/uop/onnx_graph: #{$checks} checks passed"
