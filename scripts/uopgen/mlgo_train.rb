#!/usr/bin/env ruby
# frozen_string_literal: false
# Offline training of the fusion policy (scripts/uopgen/mlgo.rb), after arXiv 2612.27620: PPO from rewards, and BC-MAX, behavioral
# cloning of the best of the available baseline policies. Training is pure Ruby (decide.rb), seeded: the same arguments give the same policy.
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
# The result is a policy for `uopgen.rb --fusion-policy=FILE`: FILE.onnx is an ONNX model that the UOp infrastructure runs
# (decide_onnx.rb), FILE.json the network for Ruby.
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
    p.on("--out=FILE", "the policy: FILE.onnx (run by the UOp infrastructure when deployed) or FILE.json") { |v| o[:out] = v }
    p.on("--eval=FILE") { |v| o[:eval] = v }
    p.on("--onnx=DIR", "train on the ONNX models of DIR (made by mlgo_models.py when it has none) instead of random graphs") { |v| o[:onnx] = v }
    p.on("--count=N", Integer) { |v| o[:count] = v }
    p.on("--holdout=F,G", Array, "ONNX model families kept out of training and used as the test set") { |v| o[:holdout] = v }
    p.on("--reward=R", %w[static timed], "static: MLGO.cost; timed: compile with cc and time (BC-MAX only)") { |v| o[:reward] = v }
  end.parse!(ARGV)
  M = UopGen::MLGO
  D = UopGen::Decide
  timer = nil
  if o[:reward] == "timed"
    abort "mlgo_train: --reward=timed is for --algo=bc (PPO would compile thousands of programs)" unless o[:algo] == "bc"
    timer = M::Timer.new
  end
  env = ->(pairs) { pairs.map { |g, base| M::FusionEnv.new(g, base: timer ? nil : base, timer: timer) } }
  if o[:onnx]
    models = M::Corpus.onnx(o[:onnx], count: o[:count])
    held = ->(n) { o[:holdout].include?(M::Corpus.family(n)) }
    test = env.(models.select { |n, _, _| held.(n) }.map { |_, g, b| [g, b] })
    # a graph with no decision gives no signal
    train = env.(models.reject { |n, _, _| held.(n) }.map { |_, g, b| [g, b] }.select { |g, _| !M.plan(g).trajectory.empty? })
    puts "ONNX corpus: #{models.size} models, #{train.size} with decisions to train on, #{test.size} held out (#{o[:holdout].join(", ")})"
  else
    test = env.(M::Corpus.make((100_000...100_000 + o[:test]).to_a))
    train = nil
  end
  if o[:eval]
    D::Train.report($stdout, o[:eval], M.load_policy(o[:eval]), test)
    exit 0
  end
  train ||= env.(M::Corpus.make((1..o[:train]).to_a))
  rng = Random.new(o[:seed])
  bl = M.baselines
  bl = bl.select { |n, _| n =~ /\A(materialize|inline-all|threshold\(tree<=(3|6|12|32|128),)/ } if timer
  net = nil
  net, = D::Train.bc_max(M::FUSION, train, bl, rng, log: $stdout) if o[:algo].start_with?("bc")
  net = D::Train.ppo(M::FUSION, train, rng, init: net, iters: o[:iters], log: $stdout) if o[:algo].end_with?("ppo")
  puts "held-out graphs (#{test.size}), reward = #{timer ? "measured" : "estimated"} saving over storing every shared node:"
  D::Train.report($stdout, "materialize (default)", M::Materialize, test)
  D::Train.report($stdout, "inline-all", M::InlineAll, test)
  D::Train.report($stdout, "learned (#{o[:algo]})", net, test)
  if o[:out]
    if o[:out].end_with?(".onnx")
      require_relative "decide_onnx"
      D::Onnx.write(net, o[:out])
    else
      File.write(o[:out], net.to_json)
    end
  end
end
