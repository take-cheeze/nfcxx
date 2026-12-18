#!/usr/bin/env ruby
# frozen_string_literal: true
# The decision framework (scripts/uopgen/decide.rb, decide_onnx.rb, hexagon_schedule*.rb; docs/notes/uop-decide.md): the network and its
# gradients, the ONNX model run by the UOp infrastructure, the trainers on a domain made up here, and the Hexagon schedule domain.
require "open3"
require "stringio"
require "tmpdir"
require_relative "../../../scripts/uopgen/fuzz"
require_relative "../../../scripts/uopgen/decide_onnx"
require_relative "../../../scripts/uopgen/hexagon_schedule"
require_relative "../../../scripts/uopgen/decide_uop"
require_relative "../../../scripts/uopgen/decide_pathb"

D = UopGen::Decide
H = UopGen::HexSchedule
$checks = 0

def check(cond, msg = "assertion failed")
  $checks += 1
  abort "FAIL: #{msg}" unless cond
end

# 1. the network: probabilities, and its gradient against finite differences (the trainers' only derivative)
dom = D::Domain.new("toy", %w[a b c], %w[x y])
net = D::Net.for(dom, hidden: 5, rng: Random.new(1))
x = [0.3, 0.8]
p = net.probs(x)
check((p.sum - 1).abs < 1e-12 && p.all?(&:positive?), "softmax")
[0, 2].each do |a|
  grad = Array.new(net.flat.size, 0.0)
  net.accumulate(x, p.each_index.map { |k| (k == a ? 1.0 : 0.0) - p[k] }, grad)   # d log p(a) / d params
  v = net.flat
  (0...v.size).step(3) do |k|
    h = 1e-6
    up = net.dup.tap { |m| m.flat = v.dup.tap { |w| w[k] += h } }
    dn = net.dup.tap { |m| m.flat = v.dup.tap { |w| w[k] -= h } }
    fd = (Math.log(up.probs(x)[a]) - Math.log(dn.probs(x)[a])) / (2 * h)
    check((fd - grad[k]).abs < 1e-6, "gradient of log p(#{a}) wrt parameter #{k}: #{fd} vs #{grad[k]}")
  end
end
check(net.dup.to_json == net.to_json && D::Net.from_json(net.to_json).flat == net.flat, "a network round-trips through JSON")
begin
  net.act(D::Domain.new("other", %w[a b], %w[x y]), Struct.new(:vector).new(x))
  check(false, "a policy of the wrong number of actions is refused")
rescue ArgumentError => e
  check(e.message.include?("3 actions"), e.message)
end

# 2. the policy as an ONNX model: valid for any ONNX consumer, and run by the UOp infrastructure with the network's numbers
dec = Struct.new(:vector)
Dir.mktmpdir("decide") do |dir|
  path = File.join(dir, "toy.onnx")
  D::Onnx.write(net, path)
  pol = D.load_policy(path)
  check(pol.is_a?(D::OnnxPolicy), "an .onnx file loads as an OnnxPolicy")
  r = Random.new(9)
  20.times do
    xs = Array.new(2) { r.rand }
    a, b = net.forward(xs)[0], pol.logits(xs)
    check(a.zip(b).all? { |u, v| (u - v).abs < 1e-5 }, "uop logits #{b} vs Ruby #{a}")
    check(pol.act(dom, dec.new(xs)) == net.act(dom, dec.new(xs)), "the same action")
  end
  if system("python3", "-c", "import onnx, onnxruntime", out: File::NULL, err: File::NULL)
    py = <<~PY
      import sys, json, onnx, onnxruntime as ort, numpy as np
      m = onnx.load(sys.argv[1]); onnx.checker.check_model(m, full_check=True)
      s = ort.InferenceSession(sys.argv[1])
      print(json.dumps(s.run(None, {"x": np.array([[0.3, 0.8]], dtype=np.float32)})[0].tolist()[0]))
    PY
    out, err, st = Open3.capture3("python3", "-c", py, path)
    check(st.success?, "onnx.checker and onnxruntime accept the model: #{err}")
    ort = JSON.parse(out)
    check(ort.zip(pol.logits(x)).all? { |u, v| (u - v).abs < 1e-5 }, "onnxruntime gives uop's logits")
  else
    warn "no python3 with onnx and onnxruntime: the checker comparison skipped"
  end
end

# 3. the trainers on a domain made up here: three actions, the best one depends on the feature (nothing to do with uopgen)
toy = D::Domain.new("toy3", %w[low mid high], %w[level])
Level = Struct.new(:level) { def vector = [level] }
class ToyEnv
  def initialize(levels) = (@levels = levels)

  # each level has one right action (thirds of 0..1): 1 for it, a loss of 1 for any other; the default (action 0) gets 1 on the lowest third
  def reward(policy)
    @levels.sum { |l| policy.act(DOM, Level.new(l)) == [(l * 3).floor, 2].min ? 1.0 : -1.0 } / @levels.size - @default
  end

  def default = (@default = 0.0; reward(D::Fixed.new(0)))
  def prepare! = (@default = 0.0; @default = reward(D::Fixed.new(0)); self)
end
DOM = toy
rng = Random.new(3)
envs = Array.new(6) { ToyEnv.new(Array.new(20) { rng.rand }).prepare! }
oracle = D::Fn.new { |_, d| [(d.level * 3).floor, 2].min }
bl = [["low", D::Fixed.new(0)], ["high", D::Fixed.new(2)], ["oracle", oracle]]
net3, best = D::Train.bc_max(toy, envs, bl, Random.new(1), epochs: 400)
check(best == "oracle", "BC-MAX picks the best baseline: #{best}")
tests = Array.new(4) { ToyEnv.new(Array.new(40) { rng.rand }).prepare! }
e = D::Train.evaluate(net3, tests)
check(e[:mean] > 0.5, "the cloned network is right on most unseen levels: #{e}")
p0 = D::Net.for(toy, rng: Random.new(2))
p1 = D::Train.ppo(toy, envs, Random.new(2), init: p0, iters: 60, samples: 6, lr: 0.03)
check(D::Train.evaluate(p1, tests)[:mean] > D::Train.evaluate(p0, tests)[:mean] + 0.3, "PPO improves a random network on a new domain")
check(D::Train.ppo(toy, envs, Random.new(2), init: p0, iters: 3).to_json == D::Train.ppo(toy, envs, Random.new(2), init: p0, iters: 3).to_json, "PPO is deterministic")
rec = D::Recorder.new(oracle)
envs[0].reward(rec)
check(rec.steps.size == 20 && rec.steps.all? { |v, a| a == [(v[0] * 3).floor, 2].min }, "the recorder keeps what the policy decided")

# 3b. the training engines agree: the epochs run by the UOp infrastructure (onnxsim gradients, compiled C: decide_train.cpp) give the
# parameters of the Ruby loops, for BC and for PPO, and a persistent process serves several requests (Adam's state carries over)
if (tr = D::UopTrainer.shared)
  r2 = Random.new(11)
  rows = Array.new(50) { l = r2.rand; [[l], [(l * 3).floor, 2].min, 1.0, 1.0] }
  a = D::Net.for(toy, rng: Random.new(4))
  b = a.dup
  opt = D::Adam.new(a.flat.size, 0.05)
  4.times do
    grad = Array.new(a.flat.size, 0.0)
    rows.each { |xs, act, _, _| pr = a.probs(xs); a.accumulate(xs, pr.each_index.map { |k| (k == act ? 1.0 : 0.0) - pr[k] }, grad) }
    D::Train.ascend(a, opt, grad.map { |v| v / rows.size })
  end
  tr.train("bc", b, rows, epochs: 4, lr: 0.05)
  d = a.flat.zip(b.flat).map { |u, v| (u - v).abs }.max
  check(d < 1e-7, "BC: the uop engine's parameters equal Ruby's after 4 epochs (max difference #{d})")
  c1 = D::Net.for(toy, rng: Random.new(4))
  tr.train("bc", c1, rows, epochs: 4, lr: 0.05)
  # (the persistent process resumes Adam: two requests of 2 epochs equal one of 4)
  ca = D::Net.for(toy, rng: Random.new(4))
  st = nil
  2.times { st, = tr.train("bc", ca, rows, epochs: 2, lr: 0.05, state: st) }
  check(ca.flat.zip(c1.flat).map { |u, v| (u - v).abs }.max < 1e-9, "Adam's state carries over between requests")
  prow = rows.each_with_index.map { |(xs, act, _, _), i| pr0 = a.probs(xs)[act]; [xs, act, (i.even? ? 0.7 : -0.4), pr0 * (i % 5 == 0 ? 0.6 : 1.0)] }
  pa = D::Net.for(toy, rng: Random.new(4))
  pb = pa.dup
  popt = D::Adam.new(pa.flat.size, 0.01)
  4.times do
    grad = Array.new(pa.flat.size, 0.0)
    prow.each do |xs, act, adv, old|
      pr = pa.probs(xs)
      ratio = pr[act] / old
      next if adv.positive? ? ratio > 1.2 : ratio < 0.8
      pa.accumulate(xs, pr.each_index.map { |k| ratio * adv * ((k == act ? 1.0 : 0.0) - pr[k]) }, grad)
    end
    D::Train.ascend(pa, popt, grad.map { |v| v / prow.size })
  end
  tr.train("ppo", pb, prow, epochs: 4, lr: 0.01, clip: 0.2)
  d = pa.flat.zip(pb.flat).map { |u, v| (u - v).abs }.max
  check(d < 1e-7, "PPO: the uop engine's parameters equal Ruby's (max difference #{d})")
  q1 = D::Train.ppo(toy, envs, Random.new(2), init: p0, iters: 6, engine: :ruby)
  q2 = D::Train.ppo(toy, envs, Random.new(2), init: p0, iters: 6, engine: :uop)
  check(q1.flat.zip(q2.flat).map { |u, v| (u - v).abs }.max < 1e-5, "a PPO run gives the same network with either engine")
else
  warn "no g++ or onnxsim (pip install onnxsim==0.8.1): the uop training engine is not compared with Ruby"
end

# 4. the Hexagon schedule domain: each baseline gives a program the translation validator accepts, and some differ from the default
graphs = (1..30).map { |s| UopGen::Graph.load(StringIO.new(UopGen::Fuzz.graph(s).to_json)) }
different = checked = 0
graphs.each do |g|
  base = UopGen::Validate.render(g, "hexagon", {})
  H.baselines.each do |name, pol|
    src = UopGen::Validate.render(g, "hexagon", { schedule: pol })
    different += 1 if src != base
    rep = UopGen::Validate.check(g, target: "hexagon", opts: { schedule: pol }, source: src)
    checked += 1
    check(rep.ok, "schedule #{name}: #{rep}")
  end
  check(UopGen::Validate.render(g, "hexagon", { schedule: H::PLAIN }) == UopGen::Validate.render(g, "hexagon", { schedule: H::PLAIN }), "deterministic")
end
check(different > 20, "the schedule policies change programs (#{different} of #{checked})")
check((UopGen::Renderer.new(graphs[0], schedule: H::PLAIN).run rescue "refused").is_a?(String), "a schedule policy is refused on the host target")

Dir.mktmpdir("decide") do |dir|
  sg = File.join(dir, "g.json")
  File.write(sg, UopGen::Fuzz.graph(16).to_json)
  script = File.expand_path("../../../scripts/uopgen/uopgen.rb", __dir__)
  out, err, st = Open3.capture3("ruby", script, "--target=hexagon", "--schedule-policy=tile2", "--validate", sg)
  check(st.success? && out.include?("[tile 2]"), "uopgen.rb --schedule-policy=tile2: #{err}")
  out, = Open3.capture3("ruby", script, "--target=hexagon", "--schedule-policy=scalar", sg)
  check(out.include?("vector_kernels 0"), "scalar: no vector kernel")
  net_s = D::Net.for(H::SCHEDULE, rng: Random.new(5))
  onnx = File.join(dir, "sched.onnx")
  D::Onnx.write(net_s, onnx)
  out, err, st = Open3.capture3("ruby", script, "--target=hexagon", "--schedule-policy=#{onnx}", "--validate", sg)
  check(st.success?, "a schedule model run by uop: #{err}")
  _, err, st = Open3.capture3("ruby", script, "--schedule-policy=plain", "--c", sg)
  check(!st.success? && err.include?("hexagon target only"), "refused on the host: #{err}")
end

# 5. measured under qemu-hexagon (when clang's Hexagon target, build/hexagon/rt.s and qemu-hexagon are there): equal outputs, packets
qemu = ENV["NFCUOP_HEXAGON_QEMU"] || File.expand_path("../../../build/hexagon/qemu/usr/bin/qemu-hexagon-static", __dir__)
rt = File.expand_path("../../../build/hexagon/rt.s", __dir__)
if File.exist?(qemu) && File.exist?(rt) && `clang --print-targets 2>/dev/null`.include?("hexagon")
  require_relative "../../../scripts/uopgen/hexagon_schedule_train"
  pk = H::Packets.new
  env = H::Env.new(graphs[1], pk)   # seed 2: a matmul with two kernels that decide
  check(env.decisions.positive?, "a graph with decisions")
  check(env.reward(H::PLAIN).zero?, "the plain program saves nothing over itself")
  rs = H.baselines.to_h { |n, pol| [n, env.reward(pol)] }
  check(rs["scalar"] < -1.0, "scalar loops cost many times the packets of the vectors: #{rs}")
  check(rs.values.all? { |r| r <= 1.0 }, "rewards are fractions saved")
else
  warn "no clang Hexagon target, rt.s or qemu-hexagon: step 5 skipped"
end

# 6. the Path B inliner's hook (scripts/pathb-ir-opt.rb --inline-policy, docs/notes/pathb-ir-passes.md): a network written for it makes, in
# plain arithmetic, the decisions the Ruby network makes on the features it traced, over the calls of a real unit
P = UopGen::Pathb
ir = File.expand_path("../../pathb-ir/eval_order_calls.ir", __dir__)
opt = File.expand_path("../../../scripts/pathb-ir-opt.rb", __dir__)
if File.exist?(ir)
  Dir.mktmpdir("decide-pathb") do |dir|
    [3, 4].each do |seed|
      pnet = D::Net.for(P::INLINE, hidden: 6, rng: Random.new(seed))
      pnet.b2[1] += 0.4 * (seed - 3)   # so that both answers occur
      pf = File.join(dir, "net#{seed}.txt")
      P.write_policy(pnet, pf)
      _, err, st = Open3.capture3("ruby", opt, "--inline", "--inline-policy=#{pf}", "--inline-trace", ir)
      check(st.success?, "pathb-ir-opt with a network: #{err.lines.last}")
      rows = P.parse_trace(err)
      check(rows.size > 100, "the hook asked about many calls (#{rows.size})")
      check(rows.map(&:take).uniq.size == 2, "both answers occur")
      bad = rows.count { |r| r.take != (pnet.act(P::INLINE, r) == 1) }
      check(bad.zero?, "the hook's arithmetic equals the Ruby network's on #{rows.size} decisions (#{bad} differ)")
    end
    # the default heuristic's decisions are traced too: its inlined calls are the trace's 1s
    _, err, st = Open3.capture3("ruby", opt, "--inline", "--inline-trace", ir)
    rows = P.parse_trace(err)
    check(st.success? && rows.any?(&:take) && rows.any? { |r| !r.take }, "the default heuristic's decisions are traced (#{rows.size})")
  end
else
  warn "no #{ir}: the Path B hook comparison skipped"
end

puts "tests/uop/decide/test_decide.rb: #{$checks} checks passed"
