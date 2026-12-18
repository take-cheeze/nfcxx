#!/usr/bin/env ruby
# frozen_string_literal: true
# The fusion policy of uopgen (scripts/uopgen/mlgo.rb, mlgo_train.rb, docs/notes/uop-mlgo.md; after arXiv 2612.27620): the default
# policy changes nothing, every other policy computes the same bits, the trainers are deterministic and learn something.
require "open3"
require "stringio"
require "tmpdir"
require_relative "../../../scripts/uopgen/mlgo_train"

M = UopGen::MLGO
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

# NaN sign and payload are not fixed by C (which operand's NaN an addition returns is the compiler's choice, and recomputing an
# expression in another loop nest lets it choose differently), so outputs are compared with every float NaN as one value.
def canon(out, graph)
  out.lines.each_with_index.map do |line, k|
    next line unless graph.roots[k].dtype == "float32"
    line.strip.scan(/../).each_slice(4).map do |b|
      w = b.reverse.join.to_i(16)
      (w >> 23 & 0xff) == 0xff && (w & 0x7fffff) != 0 ? "7fc00000" : b.join
    end.join
  end
end

# 4. the host's C compiler: every policy's program gives the default program's outputs, bit for bit
net = M::Net.new(rng: Random.new(3))
policies = { "inline-all" => M::InlineAll, "threshold" => M::Threshold.new(8, 2), "random net" => net }
cc_ok = system(ENV.fetch("CC", "cc"), "--version", out: File::NULL, err: File::NULL)
if cc_ok
  Dir.mktmpdir("mlgo") do |dir|
    different = 0
    (1..24).each do |seed|
      graph = M::Corpus.graph(seed)
      h = UopGen::Fuzz.harness(graph, seed)
      ref, why = UopGen::Fuzz.execute(dir, "ref", UopGen::Renderer.new(graph).run.source, h)
      check(ref, "reference program, seed #{seed}: #{why}")
      policies.each do |name, pol|
        src = UopGen::Renderer.new(graph, fusion: pol).run.source
        different += 1 if src != UopGen::Renderer.new(graph).run.source
        got, why = UopGen::Fuzz.execute(dir, "prog", src, h)
        check(got && canon(got, graph) == canon(ref, graph), "#{name}, seed #{seed}: #{why || "the outputs differ from the default program's"}")
      end
    end
    check(different > 10, "the policies change programs (#{different})")
  end
else
  warn "no C compiler: step 4 skipped"
end

# 5. a policy file round-trips, and uopgen.rb takes it (host only)
Dir.mktmpdir("mlgo") do |dir|
  path = File.join(dir, "p.json")
  File.write(path, net.to_json)
  back = M.load_policy(path)
  d = M.plan(M::Corpus.graph(5)).trajectory.map(&:first).first
  check(d.nil? || back.p_materialize(d) == net.p_materialize(d), "a saved policy gives the same probability")
  gj = File.join(dir, "g.json")
  fg = UopGen::Fuzz::G.new(Random.new(4))
  a = fg.var([4, 8], "float32")
  b = fg.alu("MUL", a, a)
  fg.roots << fg.alu("ADD", b, b)
  File.write(gj, fg.to_json)
  script = File.expand_path("../../../scripts/uopgen/uopgen.rb", __dir__)
  out, _, st = Open3.capture3("ruby", script, "--fusion-policy=inline-all", "--c", gj)
  check(st.success? && out.include?("nfcuop_run"), "uopgen.rb --fusion-policy=inline-all")
  _, err, st = Open3.capture3("ruby", script, "--target=hexagon", "--fusion-policy=inline-all", "--c", gj)
  check(!st.success? && err.include?("host target only"), "the policy is refused on Hexagon: #{err}")
  _, err, st = Open3.capture3("ruby", script, "--fusion-policy=#{File.join(dir, "missing.json")}", "--c", gj)
  check(!st.success?, "a missing policy file is an error")
end

# 6. the trainers: deterministic, and the learned policy is better than the default on held-out graphs
train = M::Corpus.make((1..120).to_a)
test = M::Corpus.make((100_000...100_060).to_a)
bc = M::Train.bc_max(train, Random.new(1))
check(bc.to_json == M::Train.bc_max(train, Random.new(1)).to_json, "BC-MAX is deterministic")
e = M::Train.evaluate(bc, test)
check(e[:mean].positive?, "BC-MAX beats storing everything on held-out graphs: #{e}")
check(e[:better] > e[:worse], "BC-MAX is better on more graphs than it is worse on: #{e}")
small = M::Corpus.make((1..12).to_a)
p1 = M::Train.ppo(small, Random.new(2), init: bc, iters: 3)
check(p1.to_json == M::Train.ppo(small, Random.new(2), init: bc, iters: 3).to_json, "PPO is deterministic")
check(p1.to_json != bc.to_json, "PPO moved the policy")

puts "tests/uop/mlgo/test_mlgo.rb: #{$checks} checks passed"
