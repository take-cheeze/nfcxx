#!/usr/bin/env ruby
# frozen_string_literal: true

require_relative "../../../scripts/uopgen/targets/xdna_chain"
require_relative "../../../scripts/uopgen/targets/xdna_chain_onnx"

X = UopGen::XdnaChain
OM = UopGen::OnnxModel
$passed = 0
def check(cond, msg)
  raise "FAIL: #{msg}" unless cond

  $passed += 1
end

# A decoder's graph as ONNX Runtime GenAI exports it: 2 layers.  qwen: q/k norms, ropes of their own, a tied head;
# otherwise Llama: the rope inside the attention.  plain: residual adds and norms apart instead of fused
class Decoder
  H, NH, NKV, INTER, V = 1024, 16, 8, 1536, 1000
  attr_reader :g

  def initialize(qwen: true, plain: false, eps: 1e-6)
    @g = OM::Graph.new("g", [], {}, [], [], {})
    @hd = qwen ? 128 : 64
    @plain = plain
    @eps = eps
    %w[input_ids attention_mask position_ids].each { |n| input(n, OM::INT64) }
    init("embed", [V, H])
    init("cos", [64, @hd / 2])
    init("sin", [64, @hd / 2])
    ints("ax", [1])
    ints("heads", [0, -1, @hd])
    node("ReduceSum", %w[attention_mask ax], "seqlens")
    node("Gather", %w[embed input_ids], "s0")
    node("SimplifiedLayerNormalization", ["s0", init("l0.n1", [H])], "x0", norm)
    2.times { |i| layer(i, qwen) }
    if qwen
      node("Transpose", ["embed"], "head", { "perm" => [1, 0] })
    else
      init("head", [H, V])
    end
    node("MatMul", %w[x2 head], "raw")
    node("Cast", ["raw"], "logits", { "to" => OM::FLOAT })
    @g.outputs << OM::Value.new("logits", OM::FLOAT, [])
  end

  def norm = { "epsilon" => @eps, "axis" => -1, "stash_type" => 1 }
  def input(n, t) = (@g.inputs << OM::Value.new(n, t, [])) && n
  def init(n, dims, type = OM::FLOAT16) = (@g.initializers[n] = OM::Tensor.new(n, type, dims, nil)) && n
  def ints(n, v) = @g.initializers[n] = OM::Tensor.new(n, OM::INT64, [v.size], v.pack("q<*"))

  def node(op, ins, outs, attrs = {}, dom = "")
    @g.nodes << OM::Node.new(op, dom, "", ins, Array(outs), attrs)
    Array(outs)[0]
  end

  def mm(x, name, k, n) = node("MatMul", [x, init("#{name}.w", [k, n])], name)

  # s + y, normed -> x; the new stream s2
  def add_norm(s, y, gain, x, s2)
    init(gain, [H])
    if @plain
      node("Add", [s, y], s2)
      node("SimplifiedLayerNormalization", [s2, gain], x, norm)
    else
      node("SkipSimplifiedLayerNormalization", [s, y, gain], [x, "", "", s2], { "epsilon" => @eps }, "com.microsoft")
    end
  end

  def layer(i, qwen)
    l = "l#{i}."
    x = "x#{i}"
    q, k, v = { "q" => NH, "k" => NKV, "v" => NKV }.map { |n, h| mm(x, l + n, H, h * @hd) }
    if qwen
      q, k = [[q, NH], [k, NKV]].map do |t, h|
        node("Reshape", [t, "heads"], "#{t}.a")
        node("SimplifiedLayerNormalization", ["#{t}.a", init("#{t}n", [@hd])], "#{t}.b", norm.merge("epsilon" => 1e-6))
        ints("w#{h}", [0, -1, h * @hd])
        node("Reshape", ["#{t}.b", "w#{h}"], "#{t}.c")
        node("RotaryEmbedding", ["#{t}.c", "position_ids", "cos", "sin"], "#{t}.d", { "interleaved" => 0 }, "com.microsoft")
      end
    end
    past = %w[pk pv].map { |n| input(l + n, OM::FLOAT16) }
    a = node("GroupQueryAttention", [q, k, v, *past, "seqlens", "seqlens", *(qwen ? [] : %w[cos sin])], ["#{l}att", "#{l}nk", "#{l}nv"],
             { "num_heads" => NH, "kv_num_heads" => NKV, "do_rotary" => qwen ? 0 : 1 }, "com.microsoft")
    %w[nk nv].each { |n| @g.outputs << OM::Value.new(l + n, OM::FLOAT16, []) }
    add_norm("s#{i}", mm(a, "#{l}o", NH * @hd, H), "#{l}n2", "#{l}m", "#{l}s")
    add_norm("#{l}s", mm(mlp(l), "#{l}down", INTER, H), "l#{i + 1}.n1", "x#{i + 1}", "s#{i + 1}")
  end

  def mlp(l)
    gate = mm("#{l}m", "#{l}gate", H, INTER)
    up = mm("#{l}m", "#{l}up", H, INTER)
    node("Sigmoid", [gate], "#{l}sig")
    node("Mul", [gate, "#{l}sig"], "#{l}act")
    node("Mul", ["#{l}act", up], "#{l}prod")
  end

  def [](out) = @g.nodes.find { |n| n.outputs.include?(out) }
  def import = UopGen::XdnaChainOnnx::Importer.new(@g).run
end

config = ->(hd, eps) do
  X.decoder({ "hidden_size" => 1024, "intermediate_size" => 1536, "num_attention_heads" => 16, "num_key_value_heads" => 8,
              "head_dim" => hd, "num_hidden_layers" => 2, "vocab_size" => 1000, "hidden_act" => "silu", "rms_norm_eps" => eps }, 8)
end
[false, true].each do |plain|
  m = Decoder.new(plain: plain).import
  check(m[:spec] == config[128, 1e-6], "Qwen3's spec is its config's (plain #{plain})")
  l = m[:model][:layers]
  check(l.size == 2 && l[1][:mats]["down"] == { name: "l1.down.w", t: true } && l[1][:attn_norm] == "l1.n1", "layer 1")
  check(l[0].values_at(:qn, :kn, :mlp_norm) == %w[l0.qn l0.kn l0.n2], "norms")
  check(m[:model].values_at(:final_norm, :head, :vocab) == ["l2.n1", { name: "embed", t: false }, 1000], "the end")
  check((m[:model][:scale] - (128**-0.5)).abs < 1e-9 && m[:model][:layers][0][:window].zero? && m[:model][:embed_scale] == 1.0, "attention")
  m = Decoder.new(qwen: false, plain: plain, eps: 9.999999747378752e-06).import
  check(m[:spec] == config[64, 1e-5], "Llama's spec is its config's (plain #{plain})")
  check(m[:model][:layers][0][:qn].nil? && m[:model][:layers][0][:cos] == "cos" && m[:model][:hd] == 64, "no q/k norms")
  check(m[:model][:head] == { name: "head", t: true }, "a head of its own")
end
d = Decoder.new
d["l0.act"].inputs.reverse!
d["l1.prod"].inputs.reverse!
d["l0.m"].inputs[0, 2] = d["l0.m"].inputs[0, 2].reverse
check(d.import[:spec] == config[128, 1e-6], "either order of a product or a sum")
d = Decoder.new(qwen: false)
d.g.nodes.each { |n| n.attrs["local_window_size"] = 512 if n.op_type == "GroupQueryAttention" }
check(d.import[:model][:layers][1][:window] == 512, "a window")

# what must not pass: msg, the error, the change (Qwen3's graph, or Llama's)
refused = lambda do |msg, pattern, qwen: true, plain: false, &change|
  d = Decoder.new(qwen: qwen, plain: plain)
  change.call(d)
  begin
    d.import
  rescue X::Unplannable => e
    check(e.message.match?(pattern), "#{msg}: #{e.message}")
    next
  end
  raise "FAIL: accepted #{msg}"
end
refused.("an interleaved rope", /interleaved/) { |d| d["l1.q.d"].attrs["interleaved"] = 1 }
refused.("an interleaved rope inside", /rotary_interleaved/, qwen: false) { |d| d["l1.att"].attrs["rotary_interleaved"] = 1 }
refused.("another op's attribute", /attribute quux/) { |d| d["l0.att"].attrs["quux"] = 1 }
refused.("a softcap", /softcap/) { |d| d["l0.att"].attrs["softcap"] = 30.0 }
refused.("q and k swapped", /widths/) { |d| d["l0.att"].inputs[0, 2] = d["l0.att"].inputs[0, 2].reverse }
refused.("values as keys", /not of this layer|norm or a rope/) { |d| d["l0.att"].inputs[1, 2] = d["l0.att"].inputs[1, 2].reverse }
refused.("only q turned", /turn differently|expected/) { |d| d["l0.att"].inputs[1] = "l0.k.c"; d.g.nodes.delete(d["l0.k.d"]) }
refused.("no rope", /no rope|turn differently/, qwen: false) { |d| d["l0.att"].attrs["do_rotary"] = 0 }
refused.("a positions' shift", /positions from/) { |d| d.node("Add", %w[position_ids ax], "p2"); d["l0.q.d"].inputs[1] = "p2" }
refused.("another epsilon of the heads' norm", /epsilon/) { |d| d["l0.q.b"].attrs["epsilon"] = 1e-5 }
refused.("two epsilons", /different epsilons/) { |d| d["l0.m"].attrs["epsilon"] = 1e-5 }
refused.("a bias", /does not add|expected/) do |d|
  d.init("b", [1024])
  d.node("Add", %w[l0.o b], "l0.o2")
  d["l0.m"].inputs[1] = "l0.o2"
end
refused.("an op that is not an activation", /Softsign/) { |d| d["l0.sig"].op_type = "Softsign" }
refused.("layers of two activations", /not like layer 0/) { |d| d["l0.sig"].op_type = "Relu" }
refused.("a gate that nothing takes", /beside the MLP|not every matmul/) { |d| d["l0.prod"].inputs[1] = "l0.act" }
refused.("an MLP's value read elsewhere", /beside the MLP|no matmul after/) { |d| d.node("Relu", ["l0.act"], "extra") }
refused.("a residual from the layer before", /readers|does not add/) { |d| d["l1.m"].inputs[0] = "l0.s" }
refused.("a reader beside the layers", /readers/) { |d| d.node("Relu", ["l0.o"], "extra") }
refused.("a value that the graph returns", /output of the graph/) { |d| d.g.outputs << OM::Value.new("l0.down", OM::FLOAT16, []) }
refused.("another output", /not of a layer/) { |d| d.node("Relu", ["attention_mask"], "e"); d.g.outputs << OM::Value.new("e", 1, []) }
refused.("a layer of another shape", /not like layer 0/) do |d|
  %w[gate up].each { |n| d.init("l1.#{n}.w", [1024, 2048]) }
  d.init("l1.down.w", [2048, 1024])
end
refused.("quantized weights", /type 3/) { |d| d.init("l0.o.w", [2048, 1024], OM::INT8) }
refused.("a softmax after the logits", /Softmax/) { |d| d["logits"].op_type = "Softmax" }
refused.("an embedding times a vector", /not a number/) { |d| d["s0"].outputs[0] = "e0"; d.node("Mul", %w[e0 cos], "s0") }
refused.("a cache that the graph computes", /cache/) { |d| d.g.inputs.reject! { |i| i.name == "l0.pk" } }
refused.("a graph without input_ids", /no embedding/) { |d| d["s0"].inputs[1] = "tokens" }
refused.("a residual without its norm", /no norm after/, plain: true) { |d| d["l0.m"].op_type = "LayerNormalization" }

# Gemma 3's form: norms of what a layer adds, an activation that is one node, a scaled embedding, two windows and ropes,
# casts around the norms and clips after the adds, a mask added to the scores
class Gemma < Decoder
  def initialize(gated: true, act: ["Gelu", { "approximate" => "tanh" }, ""], clip: 65_000.0)
    @gated, @act = gated, act
    super(plain: true)
    { "mul" => 32.0, "lo" => -clip, "hi" => clip }.each { |n, v| @g.initializers[n] = OM::Tensor.new(n, OM::FLOAT, [], [v].pack("e")) }
    init("cos2", [64, @hd / 2])
    self["s0"].outputs[0] = "e0"
    @g.nodes.insert(@g.nodes.index(self["e0"]) + 1, OM::Node.new("Mul", "", "", %w[e0 mul], ["s0"], {}))
    @g.nodes.insert(0, OM::Node.new("Cast", "", "", ["attention_mask"], ["mask"], { "to" => OM::FLOAT16 }))
    2.times do |i|
      a = self["l#{i}.att"]
      a.inputs.concat(["", "", "", "mask"])
      a.attrs["local_window_size"] = i.zero? ? 512 : -1
    end
    %w[q k].each { |t| self["l1.#{t}.d"].inputs[2] = "cos2" }
  end

  def add_norm(s, y, gain, x, s2)
    node("Cast", [y], "#{y}.c1", { "to" => OM::FLOAT })
    node("SimplifiedLayerNormalization", ["#{y}.c1", init("#{y}.n", [H])], "#{y}.c2", norm)
    node("Cast", ["#{y}.c2"], "#{y}.p", { "to" => OM::FLOAT16 })
    node("Add", [s, "#{y}.p"], "#{s2}.a")
    node("Clip", ["#{s2}.a", "lo", "hi"], s2)
    node("Cast", [s2], "#{s2}.c", { "to" => OM::FLOAT })
    node("SimplifiedLayerNormalization", ["#{s2}.c", init(gain, [H])], "#{x}.c", norm)
    node("Cast", ["#{x}.c"], x, { "to" => OM::FLOAT16 })
  end

  def mlp(l)
    g = mm("#{l}m", "#{l}gate", H, INTER)
    op, attrs, dom = @act
    node(op, [g], "#{l}act", attrs, dom)
    @gated ? node("Mul", [mm("#{l}m", "#{l}up", H, INTER), "#{l}act"], "#{l}prod") : "#{l}act"
  end
end
spec = lambda do |act, post|
  X.layers_spec(hid: 1024, q: 2048, kv: 1024, inter: 1536, vocab: 1000, layers: 2, bits: 8, eps: 1e-6, act: act, post: post)
end
m = Gemma.new.import
check(m[:spec] == spec[X.glu("gelu_tanh"), true], "Gemma's spec")
l = m[:model][:layers]
check(l.map { |x| x.values_at(:window, :cos) } == [[512, "cos"], [0, "cos2"]] && m[:model][:embed_scale] == 32.0, "a layer's own window and rope")
check(l[1].values_at(:post_attn, :post_mlp) == %w[l1.o.n l1.down.n], "the norms of what is added")
check(l[0][:mats].values_at("gate", "up").map { |w| w[:name] } == %w[l0.gate.w l0.up.w], "gate and up")
{ ["FastGelu", {}, "com.microsoft"] => "gelu_tanh", ["Gelu", {}, ""] => "gelu", ["Relu", {}, ""] => "relu" }.each do |act, f|
  check(Gemma.new(act: act).import[:spec] == spec[X.glu(f), true], "a gate with #{f}")
  m = Gemma.new(act: act, gated: false).import
  check(m[:spec] == spec[[f, "a"], true] && m[:model][:layers][0][:mats]["up"][:name] == "l0.gate.w", "#{f} without a gate")
end
hard = ["*", "a", ["min", ["max", ["+", ["*", "a", 1.0 / 6], 0.5], 0.0], 1.0]]
check(Gemma.new(act: ["HardSwish", {}, ""], gated: false).import[:spec] == spec[hard, true], "a hard swish")
check(Gemma.new(act: ["LeakyRelu", { "alpha" => 0.25 }, ""], gated: false).import[:spec] == spec[["max", "a", ["*", "a", 0.25]], true], "a leaky relu")
d = Gemma.new(act: ["Relu", {}, ""], gated: false)
{ "zero" => 0.0, "six" => 6.0 }.each { |n, v| d.g.initializers[n] = OM::Tensor.new(n, OM::FLOAT, [], [v].pack("e")) }
2.times { |i| d["l#{i}.act"].then { |n| n.op_type, n.inputs = "Clip", [n.inputs[0], "zero", "six"] } }
check(d.import[:spec] == spec[["min", ["max", "a", 0.0], 6.0], true], "a relu6")
# the bounds, the embedding's factor and the shapes in Constant nodes, and the numbers in fp16
moved = %w[mul lo hi zero six heads].map do |name|
  t = d.g.initializers.delete(name)
  t = OM::Tensor.new(name, OM::FLOAT16, [], [{ "mul" => 0x5000, "lo" => 0xfbff, "hi" => 0x7bff, "zero" => 0, "six" => 0x4600 }[name]].pack("v")) unless name == "heads"
  OM::Node.new("Constant", "", "", [], [name], { "value" => t })
end
d.g.nodes.unshift(*moved)
m = d.import
check(m[:spec] == spec[["min", ["max", "a", 0.0], 6.0], true] && m[:model][:embed_scale] == 32.0, "constants in Constant nodes")
gemma = lambda do |msg, pattern, **o, &change|
  d = Gemma.new(**o)
  change&.call(d)
  begin
    d.import
  rescue X::Unplannable => e
    check(e.message.match?(pattern), "#{msg}: #{e.message}")
    next
  end
  raise "FAIL: accepted #{msg}"
end
gemma.call("a clip that acts", /no norm after|readers/, clip: 100.0)
gemma.call("a steep leaky relu", /slope 2/, act: ["LeakyRelu", { "alpha" => 2.0 }, ""])
gemma.call("another approximation", /approximate/, act: ["Gelu", { "approximate" => "quick" }, ""])
gemma.call("a norm of only one sum", /only one of/) do |d|
  2.times do |i|
    d["s#{i + 1}.a"].inputs[1] = "l#{i}.down"
    d.g.nodes.reject! { |n| n.outputs[0].start_with?("l#{i}.down.") }
  end
end
gemma.call("a bias of the scores from the layers", /bias of the scores/) { |d| d["l1.att"].inputs[10] = "pk0"; d.input("pk0", OM::FLOAT16) }
puts "xdna chain ONNX import: #{$passed} checks passed"
