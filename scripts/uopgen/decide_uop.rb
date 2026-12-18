# The training loops of decide.rb on the UOp infrastructure (scripts/uopgen/decide_train.cpp, a persistent process): the policy network
# and its loss are a numpy-like graph of nfcuop, the gradients come from onnxsim (docs/notes/uop-autodiff.md), and each epoch is one run
# of the compiled C program on the whole batch. This side writes the batch and reads the parameters and Adam's state back.
require "open3"

module UopGen
  module Decide
    class UopTrainer
      ROOT = File.expand_path("../..", __dir__)
      Failed = Class.new(StandardError)

      # nil when the tool cannot be built or onnxsim is missing (the callers then train in Ruby)
      def self.shared
        return @shared if defined?(@shared)
        @shared = ENV["DECIDE_ENGINE"] == "ruby" ? nil : (new rescue nil)
      end

      def initialize
        out, st = Open3.capture2e(File.join(ROOT, "scripts/uopgen/build_tool.sh"), "decide_train")
        raise Failed, "building decide_train: #{out}" unless st.success?
        @in, @out, @err, @thr = Open3.popen3({ "NFCXX_ROOT" => ROOT }, File.join(ROOT, "build/decide_train"), chdir: ROOT)
        @err_text = +""
        Thread.new { @err_text << @err.read }
        at_exit { close }
        # a tiny request, so that a missing onnxsim shows now
        probe = Net.new(n_features: 1, n_actions: 2, hidden: 1, rng: Random.new(1))
        train("bc", probe, [[[0.5], 0, 1.0, 1.0]], epochs: 1, lr: 0.01)
      end

      def close
        @in&.close
        @in = nil
      end

      # rows: [[features, action, advantage, old probability], ...]. Trains `net` in place (mode "bc": cross entropy of the actions;
      # "ppo": the clipped surrogate). state: {t:, m:, v:} of Adam, nil to start; returns the new state and the last loss.
      def train(mode, net, rows, epochs:, lr:, clip: 0.2, state: nil)
        p = net.flat
        state ||= { t: 0, m: Array.new(p.size, 0.0), v: Array.new(p.size, 0.0) }
        req = +"#{mode} #{net.n_features} #{net.n_actions} #{net.hidden} #{rows.size} #{epochs} #{lr} #{clip}\n#{p.size} #{p.map { |v| format("%.17g", v) }.join(" ")}\n"
        req << "#{state[:t]} #{state[:m].map { |v| format("%.17g", v) }.join(" ")} #{state[:v].map { |v| format("%.17g", v) }.join(" ")}\n"
        rows.each { |x, a, adv, old| req << "#{x.map { |v| format("%.17g", v) }.join(" ")} #{a} #{format("%.17g", adv)} #{format("%.17g", old)}\n" }
        @in.write(req)
        @in.flush
        lines = Array.new(4) { @out.gets or raise Failed, "decide_train stopped: #{@err_text}" }
        net.flat = lines[0].split.map(&:to_f)
        t, loss = lines[3].split
        [{ t: t.to_i, m: lines[1].split.map(&:to_f), v: lines[2].split.map(&:to_f) }, loss.to_f]
      end
    end
  end
end
