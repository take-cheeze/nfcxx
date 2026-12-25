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
      want << [:out, field[:groups, i] / 2 * nt / 2 * 16] if field[:swiglu, i] == 1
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
                           [:residual, "g0"], [:norm, "g2"], [:matmul, "gu", 1536, 8192], [:swiglu],
                           [:matmul, "out", 4096, 30_720], [:output]],
                   "b" => [[:norm, "g1"], [:matmul, "out", 1536, 2048], [:output]] } }
# Qwen3-0.6B, from its config: plain adds, int8 weights, a vocabulary that is padded to whole groups
qwen = { "hidden_size" => 1024, "intermediate_size" => 3072, "num_attention_heads" => 16, "num_key_value_heads" => 8,
         "head_dim" => 128, "vocab_size" => 151_936, "hidden_act" => "silu", "rms_norm_eps" => 1e-6 }
q16 = X.plan(X.decoder(qwen, 8), 16)
head = q16[:kinds]["rlast"][:matrices].last
check(head[:n] >= 151_936 && (head[:n] % 512).zero?, "padded vocabulary")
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
refused("rows that do not divide", /do not divide/) { one[[[:matmul, "o", 3072, 2570], [:output]]] }
refused("a stream that does not divide", /do not divide/) { one[[[:matmul, "o", 3072, 2560], [:output]], hid: 1000] }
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
puts "xdna chain planner: #{$passed} checks passed"
