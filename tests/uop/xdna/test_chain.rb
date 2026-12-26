#!/usr/bin/env ruby
# frozen_string_literal: true

require_relative "../../../scripts/uopgen/targets/xdna_chain"

X = UopGen::XdnaChain
$passed = 0
def check(cond, msg)
  raise "FAIL: #{msg}" unless cond

  $passed += 1
end

def refused(msg, pattern)
  yield
  raise "FAIL: accepted #{msg}"
rescue X::Unplannable => e
  check(e.message.match?(pattern), "#{msg}: #{e.message}")
end

# What the cores and DMAs would do with a plan, by shape: every fill reads what is already there, the cores' records take
# exactly the pieces and weight chunks that the transfers bring, and give exactly the objects that they fetch.
def simulate(plan, kind)
  k = plan[:kinds][kind]
  cfg = k[:config]
  nt = plan[:nt]
  field = ->(f, i) { cfg[1 + X::MAX_RECS * X::FIELDS.index(f) + i] }
  sp = nt / 16
  want = [[:in, plan[:head_words] + plan[:hid] * nt]] # words that a core takes and gives, in order
  chunks = 0
  cfg[0].times do |i|
    field[:rep, i].times do
      want << [:in, field[:nk, i] * plan[:kc] * nt / 2]
      chunks += field[:nk, i] * field[:groups, i]
      if field[:residual, i] == 1
        want << [:out, sp * 16] << [:in, sp * X::PIECE]
      end
      if field[:norm, i] == 1
        want << [:out, sp * 16] << [:in, sp * X::PIECE] << [:out, plan[:gh] * nt / 2 * 16]
      end
      check(field[:maps, i] * field[:mstep, i] == field[:groups, i], "#{kind}: every group is mapped") if field[:maps, i].positive?
      want << [:out, field[:maps, i] * nt / 2 * 16]
      want << [:out, field[:output, i] * 16]
    end
  end
  want << [:out, plan[:gh] * nt * 16]
  check(chunks * X::NCORE * (16 * plan[:kc] * plan[:bits] / 8 + 64) == k[:weight_bytes], "#{kind}: the weight stream's length")

  ready = [[0, plan[:a_input] + plan[:input] * nt / 2]] # what the host wrote
  got = []
  k[:steps].each do |step|
    wrote = []
    step.each do |op, *a|
      if op == :fill
        buf, off, n = a
        check(ready.any? { |lo, hi| lo <= off && off + n <= hi }, "#{kind}: fill of unwritten #{off}") if buf == :a
        check((n % X::PIECE).zero?, "#{kind}: whole pieces")
        got << [:in, n]
      else
        off, per, blocks, stride = a
        check(blocks == 1 || stride == X::PIECE, "#{kind}: blocks are pieces")
        wrote << [off, off + per * blocks * X::NCORE]
        check(wrote.last[1] <= plan[:arena], "#{kind}: inside the arena")
        got << [:out, per * blocks]
      end
    end
    ready.concat(wrote)
  end
  ins = ->(t) { t.select { |d, _| d == :in }.sum(&:last) }
  outs = ->(t) { t.select { |d, _| d == :out }.sum(&:last) }
  check(ins[want] == ins[got] && outs[want] == outs[got], "#{kind}: words in and out")
  # an output may only wait for inputs that were sent before it: after every drain, no more was asked than sent
  need = want.each_with_object([[0, 0]]) { |(d, n), l| l << [l.last[0] + (d == :in ? n : 0), l.last[1] + (d == :out ? n : 0)] }
  i = o = 0
  got.each do |d, n|
    d == :in ? i += n : o += n
    next if d == :in

    check(need.find { |_, y| y >= o }[0] <= i, "#{kind}: drain #{o} needs input that comes later")
  end
end

p16 = X.plan(X::PLAMO3, 16)
p32 = X.plan(X::PLAMO3, 32)
# the sizes that the hand-written design had
check([p16[:kc], p16[:ga]] == [512, 21] && [p32[:kc], p32[:ga]] == [256, 10], "slice and accumulators")
parts = ->(p, k) { p[:kinds][k][:matrices].to_h { |m| [m[:name], m[:parts]] } }
check(parts[p16, "rlast"] == { "o" => 1, "gu" => 2, "d" => 1, "head" => 10 }, "parts for 16")
check(parts[p32, "rlast"] == { "o" => 1, "gu" => 4, "d" => 1, "head" => 21 }, "parts for 32")
check(p16[:kinds]["rmid"][:weight_bytes] == 49_254_400, "weight stream")
check(p16[:kinds].values.map { |k| k[:config].size }.uniq == [X::CFG_WORDS], "config size")
check((p16[:kinds]["rmid"][:us] - 1117).abs < 60 && (p32[:kinds]["rmid"][:us] - 1302).abs < 60, "time model")

# another shape: two residuals in a row, a plain MLP matmul whose output goes on through a norm, one output matrix
other = { hid: 1536, input: 1024, gains: 3,
          kinds: { "a" => [[:matmul, "p", 1024, 1536], [:residual, "g0"], [:norm, "g1"], [:matmul, "q", 1536, 1536],
                           [:residual, "g0"], [:norm, "g2"], [:matmul, "gu", 1536, 8192], [:map, X::SWIGLU],
                           [:matmul, "out", 4096, 30_720], [:output]],
                   "b" => [[:norm, "g1"], [:matmul, "out", 1536, 2048], [:output]] } }
# Qwen3-0.6B, from its config: plain adds, int8 weights, a vocabulary that is padded to whole groups
qwen = { "hidden_size" => 1024, "intermediate_size" => 3072, "num_attention_heads" => 16, "num_key_value_heads" => 8,
         "head_dim" => 128, "num_hidden_layers" => 28, "vocab_size" => 151_936, "hidden_act" => "silu", "rms_norm_eps" => 1e-6 }
q16 = X.plan(X.decoder(qwen, 8), 16)
head = q16[:kinds]["rlast"][:matrices].last
check(head[:n] == 153_600 && head[:rows] == 151_936 && head[:parts] == 20, "a vocabulary padded to 300 groups: 297 would take more parts")
check(q16[:kinds]["rmid"][:gains] == %w[mlp next], "gains of a pre-norm layer")
check(q16[:kinds].transform_values { |k| k[:host_input] } == { "rfirst" => false, "rmid" => true, "rlast" => true }, "host input")
plans = [p16, p32, X.plan(other, 16), X.plan(other, 32), q16, X.plan(X.decoder(qwen, 8), 32),
         X.plan(X.decoder(qwen.merge("hidden_size" => 2048, "intermediate_size" => 6144), 8), 32)]
plans.each do |p|
  check(p[:core_bytes] <= X::CORE_BYTES, "fits a core")
  p[:kinds].each_key { |k| simulate(p, k) }
end
check(plans[2][:kinds]["a"][:gains] == %w[g0 g1 g2], "a gain used twice is kept once")

one = ->(ops, **o) { X.plan({ hid: 2560, input: 3072, gains: 4, kinds: { "x" => ops } }.merge(o), 16) }
refused("64 rows of PLaMo", /do not fit a core/) { X.plan(X::PLAMO3, 64) }
refused("24 rows", /16, 32/) { X.plan(X::PLAMO3, 24) }
refused("a wrong input width", /takes 2560/) { one[[[:matmul, "o", 2560, 2560], [:residual, "g"]]] }
refused("a matrix without rows", /is 0 x/) { one[[[:matmul, "o", 3072, 0], [:output]]] }
refused("no stream", /a stream of/) { one[[[:matmul, "o", 3072, 2560], [:output]], hid: nil] }
refused("a residual of another width", /residual/) { one[[[:matmul, "o", 3072, 4096], [:residual, "g"]]] }
refused("too many gains", /gains/) { one[(0..4).map { |i| [:norm, "g#{i}"] }] }
refused("too many records", /records/) { one[Array.new(9) { [:norm, "g"] }] }
refused("a matmul of a matmul", /nothing takes o's/) { one[[[:matmul, "o", 3072, 2560], [:matmul, "d", 2560, 2560], [:output]]] }
refused("a dropped result", /nothing takes o's/) { one[[[:matmul, "o", 3072, 2560]]] }
refused("an add of another width", /an add of/) { one[[[:matmul, "o", 3072, 4096], [:add]]] }
refused("an add of nothing", /add/) { one[[[:add]]] }
refused("2-bit weights", /2 bits/) { one[[[:matmul, "o", 3072, 2560], [:output]], bits: 2] }
refused("a config with gelu", /gelu/) { X.decoder(qwen.merge("hidden_act" => "gelu"), 8) }
check(X.plan(X.decoder(qwen.merge("rms_norm_eps" => 1e-5), 8), 16)[:eps] == 1e-5 && p16[:eps] == 1e-6, "eps")
refused("a config with biases", /bias/) { X.decoder(qwen.merge("attention_bias" => true), 8) }
refused("an unknown op", /unknown op/) { one[[[:gelu]]] }
refused("a function that is not there", /unknown function/) { one[[[:matmul, "o", 3072, 2560], [:map, %w[sine a]], [:matmul, "d", 2560, 2560], [:add]]] }
refused("a map of the stream", /must follow a matmul/) { one[[[:norm, "g"], [:map, %w[silu a]], [:output]]] }
refused("halves of an odd width", /halves/) { one[[[:matmul, "o", 3072, 2561], [:map, X::SWIGLU], [:output]]] }
refused("Gemma's config", /only its ONNX/) { X.decoder(qwen.merge("model_type" => "gemma3_text"), 8) }

# widths that do not divide: Gemma 3 270M's (640, with norms after o and down) and SmolLM2's (576, 9 heads); an MLP
# without a gate; more than one function
gemma = X.layers_spec(hid: 640, q: 1024, kv: 256, inter: 2048, vocab: 262_144, layers: 18, bits: 8, eps: 1e-6, act: X.glu("gelu_tanh"), post: true)
smol = X.layers_spec(hid: 576, q: 576, kv: 192, inter: 1536, vocab: 49_152, layers: 30, bits: 8, eps: 1e-5)
plain = X.layers_spec(hid: 1000, q: 1024, kv: 512, inter: 3000, vocab: 9999, layers: 4, bits: 8, eps: 1e-5, act: %w[gelu a])
two = { hid: 1024, input: 700, gains: 1,
        kinds: { "a" => [[:matmul, "p", 700, 900], [:map, %w[relu a]], [:matmul, "q", 900, 1500], [:map, X.glu("tanh")], [:matmul, "r", 750, 1024], [:add]] } }
[gemma, smol, plain, two].product([16, 32]).each do |s, nt|
  p = X.plan(s, nt)
  check(p[:core_bytes] <= X::CORE_BYTES && p[:width] == s[:hid] && p[:hid] >= s[:hid], "fits a core")
  p[:kinds].each do |k, v|
    simulate(p, k)
    v[:matrices].each do |m|
      check((m[:n] % 512).zero? && (m[:k] % p[:kc]).zero? && m[:n] >= m[:rows] && m[:k] >= m[:cols], "#{m[:name]}: padding")
    end
  end
end
g16 = X.plan(gemma, 16)
check(g16[:kc] == 128 && g16[:kinds]["rmid"][:matrices].all? { |m| m[:k] == m[:cols] }, "slices of 128 leave 640 columns as they are")
fns = X.plan(two, 16)[:kinds]["a"][:config]
check([:mfn, :mstep].map { |f| fns[1 + X::MAX_RECS * X::FIELDS.index(f), 2] } == [[0, 1], [1, 2]], "two functions")

# the generated element-wise functions: their steps on numbers (fp32, bf16) against the real thing
M = UopGen::XdnaMap
{ "silu" => ->(x) { x / (1 + Math.exp(-x)) }, "sigmoid" => ->(x) { 1 / (1 + Math.exp(-x)) }, "tanh" => ->(x) { Math.tanh(x) },
  "gelu" => ->(x) { x / 2 * Math.erfc(-x / Math.sqrt(2)) }, "relu" => ->(x) { [x, 0].max }, "exp" => ->(x) { Math.exp(x) },
  "gelu_tanh" => ->(x) { x / 2 * (1 + Math.tanh(Math.sqrt(2 / Math::PI) * (x + (0.044715 * (x**3))))) } }.each do |f, ref|
  one_in = M.compile([f, "a"])
  glu = M.compile(["*", [f, "a"], "b"])
  err = (-1600..1600).map do |i|
    x = M.f32((i / 80.0) + 0.00123)
    y = ref[x]
    check((M.run(glu, x, -1.5) + (1.5 * y)).abs <= (1.5 * y).abs * 0.0042 + 1e-5, "#{f}(#{x}) * b")
    (M.run(one_in, x) - y).abs - (y.abs * 0.0040) # half a unit of bf16
  end.max
  check(err < 5e-6, "#{f}: #{err}")
  check(glu.buffers <= M::FREE_BUFFERS, "#{f}: #{glu.buffers} buffers")
end
[-1e4, -300.0, 300.0, 1e4].each do |x|
  check(M.run(M.compile(%w[silu a]), x) == (x.positive? ? M.bf16(x) : 0.0) || M.run(M.compile(%w[silu a]), x).abs < 1e-30, "silu(#{x})")
  check((M.run(M.compile(%w[gelu_tanh a]), x) - [x, 0].max).abs <= x.abs * 0.004, "gelu_tanh(#{x})")
end
poly = M.compile(["+", ["*", ["-", "a", 2], ["/", "b", 4]], ["neg", ["/", ["abs", "a"], ["+", "b", 3]]]])
check((M.run(poly, 5.0, 2.0) - 0.5).abs < 0.004, "arithmetic")
check(M.compile(["*", ["silu", "a"], "b"]).steps.count { |s, _| s == :fma } == 13, "SwiGLU's 13 steps")
begin
  M.compile(%w[silu b])
  raise "FAIL: accepted a function of b alone"
rescue M::Error
  check(true, "b alone")
end

# trees of expr.rb, the ones other chips' generators take: values, and in few enough buffers
require_relative "../../../scripts/uopgen/expr"
N = Struct.new(:op_type, :name, :inputs, :attrs) { def [](k) = attrs[k] }
{ "HardSwish" => ->(x) { x * (x / 6 + 0.5).clamp(0.0, 1.0) }, "HardSigmoid" => ->(x) { (x * 0.2 + 0.5).clamp(0.0, 1.0) }, "Exp" => ->(x) { Math.exp(x) },
  "LeakyRelu" => ->(x) { x.negative? ? x * 0.01 : x }, "Neg" => ->(x) { -x }, "Clip" => ->(x) { x.clamp(-1.5, 6.0) },
  "Sigmoid" => ->(x) { 1 / (1 + Math.exp(-x)) }, "Tanh" => ->(x) { Math.tanh(x) } }.each do |op, ref|
  tree = UopGen::Expr.from_onnx(N.new(op, op, %w[x lo hi], {}), [[:in, 0]], { "lo" => -1.5, "hi" => 6.0 }.method(:fetch))
  prog = M.compile(M.from_shared(tree))
  (-400..400).each do |i|
    x = M.f32((i / 40.0) + 0.00123)
    check((UopGen::Expr.value(tree, x) - ref[x]).abs < 1e-9, "#{op}'s tree at #{x}")
    check((M.run(prog, x) - ref[x]).abs <= ref[x].abs * 0.0042 + 0.012, "#{op}(#{x}): #{M.run(prog, x)}, not #{ref[x]}")
  end
  check(prog.buffers <= M::FREE_BUFFERS, "#{op}: #{prog.buffers} buffers") unless op == "Tanh" # (its own function above is smaller)
end
two = M.compile(M.from_shared([:max, [:in, 0], [:min, [:in, 1], [:const, 2.0]]]))
check([[1.0, 3.0], [1.0, -3.0], [5.0, 3.0]].map { |v| M.run(two, *v) } == [2.0, 1.0, 5.0], "max and min of two values")
begin
  M.from_shared([:erf, [:in, 0]])
  raise "FAIL: accepted erf"
rescue M::Error
  check(true, "erf")
end
puts "xdna chain planner: #{$passed} checks passed"
