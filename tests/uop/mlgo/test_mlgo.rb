#!/usr/bin/env ruby
# frozen_string_literal: true
# The fusion policy of uopgen (scripts/uopgen/mlgo.rb, mlgo_train.rb, docs/notes/uop-mlgo.md; after arXiv 2612.27620): the default
# policy changes nothing, every other policy computes the same bits, the trainers are deterministic and learn something.
require "open3"
require "stringio"
require "tmpdir"
require_relative "../../../scripts/uopgen/mlgo_train"
require_relative "../../../scripts/uopgen/decide_onnx"

M = UopGen::MLGO
D = UopGen::Decide
$checks = 0

def check(cond, msg = "assertion failed")
  $checks += 1
  abort "FAIL: #{msg}" unless cond
end

def load(g) = UopGen::Graph.load(StringIO.new(g.to_json))

# 1. the default plan stores what the renderer always stored
g1 = M::Corpus.graph(7)
r = UopGen::Renderer.new(g1).run
check(r.source == UopGen::Renderer.new(g1, fusion: M::Materialize).run.source, "the default fusion policy is Materialize")
plan = M.plan(g1)
check(plan.trajectory.all? { |_, stored| stored }, "the default policy stores every candidate")
check(M.reward(g1, M::Materialize)[0].abs < 1e-12, "the default plan's reward is 0")

# 2. a cheap shared node is recomputed when the policy says so: one temporary fewer, the same outputs
g = UopGen::Fuzz::G.new(Random.new(1))
x = g.var([4, 8], "float32")
s = g.alu("ADD", x, g.const(1, [4, 8], "float32"))
g.roots << g.alu("MUL", s, s)
tiny = load(g)
check(UopGen::Renderer.new(tiny).run.temporaries == 1, "default: s is stored")
check(UopGen::Renderer.new(tiny, fusion: M::InlineAll).run.temporaries == 0, "inline-all: s is recomputed")
check(M.reward(tiny, M::InlineAll)[0].positive?, "recomputing x + 1 is cheaper than storing it (the cost model)")

# 3. a policy cannot blow up a program: an expression above TREE_CAP is stored whatever the policy says
g = UopGen::Fuzz::G.new(Random.new(2))
v = g.var([2, 4], "float32")
30.times { v = g.alu("ADD", v, v) }   # inlined everywhere it would be 2^30 operations
g.roots << v
deep = load(g)
pl = M.plan(deep, M::InlineAll)
check(pl.forced.positive?, "the mandatory stores were counted")
check(UopGen::Renderer.new(deep, fusion: M::InlineAll).run.source.size < 100_000, "the program stays small")

# 4. the host's C compiler: every policy's program gives the default program's outputs, bit for bit
net = D::Net.for(M::FUSION, rng: Random.new(3))
policies = { "inline-all" => M::InlineAll, "threshold" => M::Threshold.new(8, 2), "random net" => net }
cc_ok = system(ENV.fetch("CC", "cc"), "--version", out: File::NULL, err: File::NULL)
if cc_ok
  Dir.mktmpdir("mlgo") do |dir|
    different = 0
    (1..24).each do |seed|
      graph = M::Corpus.graph(seed)
      h = UopGen::Fuzz.harness(graph, seed)
      # the reference: the default plan with canonical NaNs (a policy turns them on by itself: NaN bits are not fixed by C otherwise)
      ref, why = UopGen::Fuzz.execute(dir, "ref", UopGen::Renderer.new(graph, canon_nan: true).run.source, h)
      check(ref, "reference program, seed #{seed}: #{why}")
      policies.each do |name, pol|
        src = UopGen::Renderer.new(graph, fusion: pol).run.source
        different += 1 if src != UopGen::Renderer.new(graph).run.source
        got, why = UopGen::Fuzz.execute(dir, "prog", src, h)
        check(got == ref, "#{name}, seed #{seed}: #{why || "the outputs differ from the default program's"}")
      end
    end
    check(different > 10, "the policies change programs (#{different})")
  end
else
  warn "no C compiler: step 4 skipped"
end

# 4b. ONNX models (scripts/uopgen/mlgo_models.py through onnx2graph): each converts, and every policy's program gives the default's outputs
onnx_ok = system("python3", "-c", "import onnx", out: File::NULL, err: File::NULL) && system("g++", "--version", out: File::NULL, err: File::NULL)
if onnx_ok && cc_ok
  Dir.mktmpdir("mlgo-onnx") do |dir|
    models = M::Corpus.onnx(File.join(dir, "models"), count: 1)
    check(models.size == 12, "one model per family: #{models.size}")
    check(models.count { |_, gr, _| !M.plan(gr).trajectory.empty? } >= 8, "most models have decisions to make")
    models.each do |name, graph, _|
      h = UopGen::Fuzz.harness(graph, 1)
      ref, why = UopGen::Fuzz.execute(dir, "ref", UopGen::Renderer.new(graph, canon_nan: true).run.source, h)
      check(ref, "#{name} reference: #{why}")
      { "inline-all" => M::InlineAll, "threshold" => M::Threshold.new(6, 2) }.each do |pname, pol|
        got, why = UopGen::Fuzz.execute(dir, "prog", UopGen::Renderer.new(graph, fusion: pol).run.source, h)
        check(got == ref, "#{name} under #{pname}: #{why || "the outputs differ from the default program's"}")
      end
    end
  end
else
  warn "no python3 with onnx, or no g++: step 4b skipped"
end

# 5. a policy file is an ONNX model that the UOp infrastructure runs: the same actions as the network in Ruby; uopgen.rb takes it (host only)
Dir.mktmpdir("mlgo") do |dir|
  path = File.join(dir, "p.onnx")
  D::Onnx.write(net, path)
  back = M.load_policy(path)
  check(back.is_a?(D::OnnxPolicy), "an .onnx policy is run by the UOp infrastructure")
  ds = (1..8).flat_map { |sd| M.plan(M::Corpus.graph(sd)).trajectory.map(&:first) }
  check(ds.size >= 8, "decisions to compare")
  ds.each do |d|
    want = net.forward(d.vector)[0]
    got = back.logits(d.vector)
    check(want.zip(got).all? { |a, b| (a - b).abs < 1e-5 }, "the model's logits equal the network's: #{want} #{got}")
    check(back.act(M::FUSION, d) == net.act(M::FUSION, d), "the model chooses the network's action")
  end
  jpath = File.join(dir, "p.json")
  File.write(jpath, net.to_json)
  check(M.load_policy(jpath).act(M::FUSION, ds[0]) == net.act(M::FUSION, ds[0]), "a .json policy round-trips")
  gj = File.join(dir, "g.json")
  fg = UopGen::Fuzz::G.new(Random.new(4))
  a = fg.var([4, 8], "float32")
  b = fg.alu("MUL", a, a)
  fg.roots << fg.alu("ADD", b, b)
  File.write(gj, fg.to_json)
  script = File.expand_path("../../../scripts/uopgen/uopgen.rb", __dir__)
  out, _, st = Open3.capture3("ruby", script, "--fusion-policy=inline-all", "--c", gj)
  check(st.success? && out.include?("nfcuop_run"), "uopgen.rb --fusion-policy=inline-all")
  out, _, st = Open3.capture3("ruby", script, "--fusion-policy=#{path}", "--c", gj)
  check(st.success? && out.include?("nfcuop_run"), "uopgen.rb --fusion-policy=model.onnx")
  _, err, st = Open3.capture3("ruby", script, "--target=hexagon", "--fusion-policy=inline-all", "--c", gj)
  check(!st.success? && err.include?("host target only"), "the fusion policy is refused on Hexagon: #{err}")
  _, err, st = Open3.capture3("ruby", script, "--fusion-policy=#{File.join(dir, "missing.json")}", "--c", gj)
  check(!st.success?, "a missing policy file is an error")
end

# 6. the trainers: deterministic, and the learned policy is better than the default on held-out graphs
env = ->(seeds) { M::Corpus.make(seeds).map { |g, base| M::FusionEnv.new(g, base: base) } }
train = env.((1..120).to_a)
test = env.((100_000...100_060).to_a)
bc, = D::Train.bc_max(M::FUSION, train, M.baselines, Random.new(1))
check(bc.to_json == D::Train.bc_max(M::FUSION, train, M.baselines, Random.new(1))[0].to_json, "BC-MAX is deterministic")
e = D::Train.evaluate(bc, test)
check(e[:mean].positive?, "BC-MAX beats storing everything on held-out graphs: #{e}")
check(e[:better] > e[:worse], "BC-MAX is better on more graphs than it is worse on: #{e}")
small = train.first(12)
p1 = D::Train.ppo(M::FUSION, small, Random.new(2), init: bc, iters: 3)
check(p1.to_json == D::Train.ppo(M::FUSION, small, Random.new(2), init: bc, iters: 3).to_json, "PPO is deterministic")
check(p1.to_json != bc.to_json, "PPO moved the policy")

puts "tests/uop/mlgo/test_mlgo.rb: #{$checks} checks passed"
