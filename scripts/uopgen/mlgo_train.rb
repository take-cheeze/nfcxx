#!/usr/bin/env ruby
# frozen_string_literal: false
# Offline training of the fusion policy (scripts/uopgen/mlgo.rb), after arXiv 2612.27620: PPO from rewards, and BC-MAX, behavioral
# cloning of the best of the available baseline policies. Pure Ruby, no dependencies, seeded: the same arguments give the same policy.
#
#   ruby scripts/uopgen/mlgo_train.rb [--algo=bc|ppo|bc+ppo] [--seed=N] [--train=N] [--test=N] [--iters=N] [--out=FILE]
#   ruby scripts/uopgen/mlgo_train.rb --eval=FILE [--seed=N] [--test=N]
#
# The corpus is random float32 elementwise graphs with shared subexpressions (the paper's C/C++ program corpora): train graphs are
# seeded 1..train, test graphs (unseen by the training) from 100_000. The reward of a plan is its saving relative to storing every
# shared node (MLGO.reward), one number per compilation that PPO spreads over its decisions, minus a baseline (the mean of the
# samples of the same graph), as in the paper's Algorithm 1.
#
#   ruby scripts/uopgen/mlgo_train.rb --onnx=DIR [--count=N] [--holdout=attention,mish,poly]   # an ONNX corpus (needs python3 with onnx, g++)
#
# The result is a JSON policy for `uopgen.rb --fusion-policy=FILE`.
require "json"
require "optparse"
require "stringio"
require_relative "fuzz"
require_relative "mlgo"
require_relative "mlgo_time"

module UopGen
  module MLGO
    module Corpus
      module_function

      def pick(rng, a) = a[rng.rand(a.size)]

      # a graph of float32 [r, c] nodes: leaves, then nodes of two operands (mostly recent ones, so chains; sometimes old ones, so
      # sharing), a few of them expensive (libm, division), and a matmul that reads a shared node many times through a broadcast
      def graph(seed)
        rng = Random.new(seed)
        g = Fuzz::G.new(rng)
        r = pick(rng, [1, 4, 16, 64])
        c = pick(rng, [8, 32, 128])
        pool = Array.new(2 + rng.rand(3)) do
          case rng.rand(5)
          when 0 then g.expand(g.var([r, 1], "float32"), [r, c])
          when 1 then g.const(pick(rng, [1, 2, 3]), [r, c], "float32")
          else g.var([r, c], "float32")
          end
        end
        (3 + rng.rand(12)).times do
          a = rng.rand < 0.6 ? pick(rng, pool.last(3)) : pick(rng, pool)
          b = rng.rand < 0.6 ? pick(rng, pool.last(3)) : pick(rng, pool)
          pool << case rng.rand(11)
                  when 0, 1, 2 then g.alu(pick(rng, %w[ADD SUB MUL MAX]), a, b)
                  when 3 then g.alu("FDIV", a, b)
                  when 4 then g.node(pick(rng, %w[EXP2 SIN SQRT]), "float32", [r, c], src: [a])
                  when 5 then g.node("NEG", "float32", [r, c], src: [a])
                  when 6 then g.flip(a, [1])
                  else g.alu("ADD", a, g.alu("MUL", a, b))
                  end
        end
        g.roots << pool.last
        g.roots << pick(rng, pool.first(pool.size - 1)) if rng.rand(3).zero? && pool.size > 1
        g.roots << g.reduce("REDUCE_SUM", pick(rng, pool.last(4)), 1) if rng.rand(3).zero?
        g.roots << g.matmul(pick(rng, pool.last(4)), g.var([c, pick(rng, [4, 16])], "float32")) if rng.rand(2).zero?
        Graph.load(StringIO.new(g.to_json))
      end

      # [[graph, default plan's cost], ...]
      def make(seeds) = seeds.map { |s| g = graph(s); [g, MLGO.plan(g).cost] }

      ROOT = File.expand_path("../..", __dir__)

      # ONNX models as a corpus: the models of mlgo_models.py (written into dir when it holds none), each read by onnx2graph
      # (scripts/uopgen/onnx2graph.cpp: hir::Graph::from_onnx, lowered to UOps) into dir/<model>.json. Returns [[name, graph, cost]].
      def onnx(dir, count: 5)
        require "open3"
        require "fileutils"
        FileUtils.mkdir_p(dir)
        if Dir[File.join(dir, "*.onnx")].empty?
          out, st = Open3.capture2e("python3", File.join(ROOT, "scripts/uopgen/mlgo_models.py"), dir, "--count", count.to_s)
          raise "mlgo_models.py: #{out}" unless st.success?
        end
        tool = File.join(ROOT, "build/onnx2graph")
        out, st = Open3.capture2e(File.join(ROOT, "scripts/uopgen/build_onnx2graph.sh"), tool)
        raise "building onnx2graph: #{out}" unless st.success?
        Dir[File.join(dir, "*.onnx")].sort.map do |f|
          json = f.sub(/\.onnx\z/, ".json")
          unless File.exist?(json) && File.mtime(json) >= File.mtime(f)
            out, err, st = Open3.capture3(tool, f)
            raise "onnx2graph #{File.basename(f)}: #{err}" unless st.success?
            File.write(json, out)
          end
          g = File.open(json) { |io| Graph.load(io) }
          [File.basename(f, ".onnx"), g, MLGO.plan(g).cost]
        end
      end

      def family(name) = name.sub(/-\d+\z/, "")
    end

    module Train
      module_function

      def flat(net) = net.w1.flatten + net.b1 + net.w2 + [net.b2]

      def set_flat(net, v)
        h = net.hidden
        n = NFEAT
        net.w1 = Array.new(h) { |j| v[j * n, n] }
        net.b1 = v[h * n, h]
        net.w2 = v[h * n + h, h]
        net.b2 = v[h * n + 2 * h]
      end

      # grad += coef * (d logit / d parameters) at x
      def accumulate(net, x, coef, grad)
        z, h = net.forward(x)
        hid = net.hidden
        n = NFEAT
        hid.times do |j|
          dpre = coef * net.w2[j] * (1 - h[j] * h[j])
          n.times { |i| grad[j * n + i] += dpre * x[i] }
          grad[hid * n + j] += dpre
          grad[hid * n + hid + j] += coef * h[j]
        end
        grad[hid * n + 2 * hid] += coef
        z
      end

      class Adam
        def initialize(size, lr) = (@lr = lr; @m = Array.new(size, 0.0); @v = Array.new(size, 0.0); @t = 0)

        # a step that moves params along `direction` (a descent direction: the negative gradient of the loss)
        def step(params, direction)
          @t += 1
          params.each_index do |k|
            @m[k] = 0.9 * @m[k] + 0.1 * direction[k]
            @v[k] = 0.999 * @v[k] + 0.001 * direction[k]**2
            params[k] += @lr * (@m[k] / (1 - 0.9**@t)) / (Math.sqrt(@v[k] / (1 - 0.999**@t)) + 1e-8)
          end
        end
      end

      def update(net, opt, direction)
        v = flat(net)
        opt.step(v, direction)
        set_flat(net, v)
      end

      # ---- BC-MAX: the baseline policy with the highest cumulative reward over the corpus, imitated ----
      def bc_max(corpus, rng, epochs: 300, lr: 0.05, hidden: 8, log: nil, baselines: MLGO.baselines, reward: nil)
        reward ||= ->(g, base, pol) { MLGO.reward(g, pol, base)[0] }
        scored = baselines.map { |name, pol| [name, pol, corpus.sum { |g, base| reward.(g, base, pol) }] }
        name, pol, total = scored.max_by { |_, _, t| t }
        log&.puts format("BC-MAX: best baseline %s, cumulative reward %.4f (materialize: 0, inline-all: %.4f)", name, total,
                         scored.find { |n, _, _| n == "inline-all" }[2])
        data = corpus.flat_map { |g, _| MLGO.plan(g, pol).trajectory.map { |d, a| [d.vector, a ? 1.0 : 0.0] } }
        net = Net.new(hidden: hidden, rng: rng)
        return net if data.empty?
        opt = Adam.new(flat(net).size, lr)
        epochs.times do
          grad = Array.new(flat(net).size, 0.0)
          data.each do |x, a|
            z = net.forward(x)[0]
            accumulate(net, x, a - net.sigmoid(z), grad)   # ascent on log p(a)
          end
          update(net, opt, grad.map { |v| v / data.size })
        end
        net
      end

      # A policy that samples its actions and remembers what PPO needs: the input, the action, the probability it had.
      class Sampler
        attr_reader :steps

        def initialize(net, rng) = (@net = net; @rng = rng; @steps = [])

        def materialize?(d)
          x = d.vector
          p = @net.sigmoid(@net.forward(x)[0])
          a = @rng.rand < p
          @steps << [x, a ? 1.0 : 0.0, a ? p : 1 - p]
          a
        end
      end

      # ---- PPO (Algorithm 1): trajectories from the current policy, rewards minus a baseline, the clipped objective ----
      def ppo(corpus, rng, init: nil, iters: 40, samples: 4, epochs: 4, clip: 0.2, lr: 0.01, hidden: 8, log: nil)
        net = init ? init.dup : Net.new(hidden: hidden, rng: rng)
        opt = Adam.new(flat(net).size, lr)
        iters.times do |it|
          batch = []
          mean_r = 0.0
          corpus.each do |g, base|
            rolls = Array.new(samples) do
              s = Sampler.new(net, rng)
              r = MLGO.reward(g, s, base)[0]
              [r, s.steps]
            end
            b = rolls.sum { |r, _| r } / samples   # the baseline B: what this graph gets on average
            mean_r += b
            rolls.each { |r, steps| batch << [r - b, steps] unless steps.empty? }
          end
          sd = Math.sqrt(batch.sum { |a, _| a * a } / [batch.size, 1].max)
          batch.each { |e| e[0] /= sd } if sd > 1e-9
          epochs.times do
            grad = Array.new(flat(net).size, 0.0)
            n = 0
            batch.each do |adv, steps|
              steps.each do |x, a, old|
                p = net.sigmoid(net.forward(x)[0])
                ratio = (a == 1.0 ? p : 1 - p) / old
                n += 1
                next if adv.positive? ? ratio > 1 + clip : ratio < 1 - clip   # clipped: no gradient
                accumulate(net, x, ratio * adv * (a - p), grad)
              end
            end
            update(net, opt, grad.map { |v| v / [n, 1].max }) if n.positive?
          end
          log&.puts format("PPO iter %3d: mean sampled reward %.4f", it + 1, mean_r / corpus.size) if (it + 1) % 10 == 0 || it.zero?
        end
        net
      end

      # The deterministic policy on a corpus: mean reward, graphs it beats the default plan on, graphs it loses on.
      def evaluate(policy, corpus, reward: nil)
        reward ||= ->(g, base, pol) { MLGO.reward(g, pol, base)[0] }
        rs = corpus.map { |g, base| reward.(g, base, policy) }
        { mean: rs.sum / rs.size, better: rs.count { |r| r > 1e-9 }, worse: rs.count { |r| r < -1e-9 } }
      end

      def report(log, name, policy, corpus, reward: nil)
        e = evaluate(policy, corpus, reward: reward)
        log.puts format("  %-28s mean reward %+.4f  better on %3d, worse on %3d of %d", name, e[:mean], e[:better], e[:worse], corpus.size)
        e
      end
    end
  end
end

if $PROGRAM_NAME == __FILE__
  o = { algo: "bc+ppo", seed: 1, train: 120, test: 60, iters: 40, out: nil, eval: nil, onnx: nil, count: 5,
        holdout: %w[attention mish poly], reward: "static" }
  OptionParser.new do |p|
    p.on("--algo=A", %w[bc ppo bc+ppo]) { |v| o[:algo] = v }
    p.on("--seed=N", Integer) { |v| o[:seed] = v }
    p.on("--train=N", Integer) { |v| o[:train] = v }
    p.on("--test=N", Integer) { |v| o[:test] = v }
    p.on("--iters=N", Integer) { |v| o[:iters] = v }
    p.on("--out=FILE") { |v| o[:out] = v }
    p.on("--eval=FILE") { |v| o[:eval] = v }
    p.on("--onnx=DIR", "train on the ONNX models of DIR (made by mlgo_models.py when it has none) instead of random graphs") { |v| o[:onnx] = v }
    p.on("--count=N", Integer) { |v| o[:count] = v }
    p.on("--reward=R", %w[static timed], "static: MLGO.cost; timed: compile with cc and time (BC-MAX only)") { |v| o[:reward] = v }
    p.on("--holdout=F,G", Array, "ONNX model families kept out of training and used as the test set") { |v| o[:holdout] = v }
  end.parse!(ARGV)
  M = UopGen::MLGO
  if o[:onnx]
    models = M::Corpus.onnx(o[:onnx], count: o[:count])
    test = models.select { |n, _, _| o[:holdout].include?(M::Corpus.family(n)) }.map { |_, g, b| [g, b] }
    pool = models.reject { |n, _, _| o[:holdout].include?(M::Corpus.family(n)) }
    # a graph with no decision gives no signal
    train = pool.map { |_, g, b| [g, b] }.select { |g, _| !M.plan(g).trajectory.empty? }
    puts "ONNX corpus: #{models.size} models, #{train.size} with decisions to train on, #{test.size} held out (#{o[:holdout].join(", ")})"
  else
    test = M::Corpus.make((100_000...100_000 + o[:test]).to_a)
    train = nil
  end
  if o[:eval]
    M::Train.report($stdout, o[:eval], M.load_policy(o[:eval]), test)   # estimated reward
    exit 0
  end
  train ||= M::Corpus.make((1..o[:train]).to_a)
  rng = Random.new(o[:seed])
  net = nil
  rw = nil
  bl = M.baselines
  if o[:reward] == "timed"
    abort "mlgo_train: --reward=timed is for --algo=bc (PPO would compile thousands of programs)" unless o[:algo] == "bc"
    timer = M::Timer.new
    train = train.map { |g, _| [g, timer.time(g, M::Materialize)] }
    test = test.map { |g, _| [g, timer.time(g, M::Materialize)] }
    rw = ->(g, base, pol) { timer.reward(g, pol, base) }
    bl = bl.select { |n, _| n =~ /\A(materialize|inline-all|threshold\(tree<=(3|6|12|32|128),)/ }
  end
  net = M::Train.bc_max(train, rng, log: $stdout, baselines: bl, reward: rw) if o[:algo].start_with?("bc")
  net = M::Train.ppo(train, rng, init: net, iters: o[:iters], log: $stdout) if o[:algo].end_with?("ppo")
  puts "held-out graphs (#{test.size}), reward = #{rw ? "measured" : "estimated"} saving over storing every shared node:"
  M::Train.report($stdout, "materialize (default)", M::Materialize, test, reward: rw)
  M::Train.report($stdout, "inline-all", M::InlineAll, test, reward: rw)
  M::Train.report($stdout, "learned (#{o[:algo]})", net, test, reward: rw)
  File.write(o[:out], net.to_json) if o[:out]
end
