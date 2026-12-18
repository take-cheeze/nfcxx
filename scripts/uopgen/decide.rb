# A framework for learned decisions in uopgen (docs/notes/uop-decide.md), after arXiv 2612.27620 (MLGO: a policy advises the compiler at
# each decision point; it is trained offline from rewards, by PPO or by cloning the best baseline policy, and deployed in the compiler).
#
# A *decision domain* names one kind of decision (store or recompute a shared node: mlgo.rb; how to schedule a Hexagon loop nest:
# hexagon_schedule.rb), its actions and the features its decision points give. The code that has the decision (the renderer) builds a
# *decision* object (it answers `vector`, the features as numbers about 0..1, and carries the raw ones) and asks a *policy*:
#
#     action = policy.act(domain, decision)     # an index into domain.actions
#
# A policy is a baseline (Fn, Fixed), a network being trained (Net), or a trained network run by the UOp infrastructure (OnnxPolicy,
# decide_onnx.rb: an ONNX model, read by hir::Graph::from_onnx, rendered to C by uopgen and called). An *environment* is one thing to
# optimize (a graph): `env.reward(policy)` runs the decision process with the policy and returns the saving over the default, so BC-MAX
# and PPO are the same code for every domain.
require "json"

module UopGen
  module Decide
    Domain = Struct.new(:name, :actions, :features) do
      def n_actions = actions.size
      def n_features = features.size
    end

    class Fn   # a baseline: a block of (domain, decision) returning an action index
      def initialize(&block) = @block = block
      def act(domain, decision) = @block.call(domain, decision)
    end

    class Fixed   # always one action
      def initialize(action) = @action = action
      def act(_domain, _decision) = @action
    end

    # Records the decisions of the policy it wraps: steps = [[features, action], ...]
    class Recorder
      attr_reader :steps

      def initialize(policy) = (@policy = policy; @steps = [])

      def act(domain, decision)
        a = @policy.act(domain, decision)
        @steps << [decision.vector, a]
        a
      end
    end

    # A one-hidden-layer tanh network, features -> action logits (softmax for sampling, argmax for deployment).
    class Net
      attr_accessor :w1, :b1, :w2, :b2
      attr_reader :hidden, :n_features, :n_actions

      def initialize(n_features:, n_actions:, hidden: 8, rng: nil, w1: nil, b1: nil, w2: nil, b2: nil)
        @n_features, @n_actions, @hidden = n_features, n_actions, hidden
        if w1
          @w1, @b1, @w2, @b2 = w1, b1, w2, b2
        else
          gauss = -> { Math.sqrt(-2 * Math.log(1 - rng.rand)) * Math.cos(2 * Math::PI * rng.rand) }
          @w1 = Array.new(hidden) { Array.new(n_features) { gauss.call * 0.5 } }
          @b1 = Array.new(hidden, 0.0)
          @w2 = Array.new(n_actions) { Array.new(hidden) { gauss.call * 0.5 } }
          @b2 = Array.new(n_actions, 0.0)
        end
      end

      def self.for(domain, **kw) = new(n_features: domain.n_features, n_actions: domain.n_actions, **kw)

      def forward(x)
        f = @n_features
        h = Array.new(@hidden)
        j = 0
        while j < @hidden
          row = @w1[j]
          acc = @b1[j]
          i = 0
          while i < f
            acc += row[i] * x[i]
            i += 1
          end
          h[j] = Math.tanh(acc)
          j += 1
        end
        z = Array.new(@n_actions)
        k = 0
        while k < @n_actions
          row = @w2[k]
          acc = @b2[k]
          j = 0
          while j < @hidden
            acc += row[j] * h[j]
            j += 1
          end
          z[k] = acc
          k += 1
        end
        [z, h]
      end

      def probs(x)
        z = forward(x)[0]
        m = z.max
        e = z.map { |v| Math.exp(v - m) }
        s = e.sum
        e.map { |v| v / s }
      end

      def act(domain, decision)
        raise ArgumentError, "decide: a policy for #{@n_actions} actions given the #{domain.name} domain (#{domain.n_actions})" unless domain.n_actions == @n_actions
        z = forward(decision.vector)[0]
        z.each_index.max_by { |k| [z[k], -k] }
      end

      def dup = Net.new(n_features: @n_features, n_actions: @n_actions, hidden: @hidden, w1: @w1.map(&:dup), b1: @b1.dup, w2: @w2.map(&:dup), b2: @b2.dup)

      def flat = @w1.flatten + @b1 + @w2.flatten + @b2

      def flat=(v)
        f, h, a = @n_features, @hidden, @n_actions
        @w1 = Array.new(h) { |j| v[j * f, f] }
        @b1 = v[h * f, h]
        @w2 = Array.new(a) { |k| v[h * f + h + k * h, h] }
        @b2 = v[h * f + h + a * h, a]
      end

      # grad += sum_k dz[k] * d logit_k / d parameters at x
      def accumulate(x, dz, grad)
        _, h = forward(x)
        f, hid, a = @n_features, @hidden, @n_actions
        dh = Array.new(hid, 0.0)
        a.times do |k|
          grad[hid * f + hid + a * hid + k] += dz[k]
          hid.times do |j|
            grad[hid * f + hid + k * hid + j] += dz[k] * h[j]
            dh[j] += dz[k] * @w2[k][j]
          end
        end
        hid.times do |j|
          dpre = dh[j] * (1 - h[j] * h[j])
          f.times { |i| grad[j * f + i] += dpre * x[i] }
          grad[hid * f + j] += dpre
        end
      end

      def to_json(*) = JSON.generate({ version: 2, features: @n_features, actions: @n_actions, hidden: @hidden, w1: @w1, b1: @b1, w2: @w2, b2: @b2 })

      def self.from_json(text)
        d = JSON.parse(text)
        raise ArgumentError, "decide: policy version #{d["version"].inspect}, expected 2" unless d["version"] == 2
        new(n_features: d["features"], n_actions: d["actions"], hidden: d["hidden"], w1: d["w1"], b1: d["b1"], w2: d["w2"], b2: d["b2"])
      end
    end

    # Samples its actions from the network's softmax and remembers what PPO needs: [features, action, probability of the action]
    class Sampler
      attr_reader :steps

      def initialize(net, rng) = (@net, @rng, @steps = net, rng, [])

      def act(_domain, decision)
        x = decision.vector
        p = @net.probs(x)
        u = @rng.rand
        a = p.each_index.find { |k| (u -= p[k]) < 0 } || p.size - 1
        @steps << [x, a, p[a]]
        a
      end
    end

    class Adam
      def initialize(size, lr) = (@lr = lr; @m = Array.new(size, 0.0); @v = Array.new(size, 0.0); @t = 0)

      def step(params, direction)   # moves params along `direction` (an ascent direction)
        @t += 1
        params.each_index do |k|
          @m[k] = 0.9 * @m[k] + 0.1 * direction[k]
          @v[k] = 0.999 * @v[k] + 0.001 * direction[k]**2
          params[k] += @lr * (@m[k] / (1 - 0.9**@t)) / (Math.sqrt(@v[k] / (1 - 0.999**@t)) + 1e-8)
        end
      end
    end

    module Train
      module_function

      # The engine that runs the epochs: the UOp infrastructure (decide_uop.rb: onnxsim gradients, compiled C), or Ruby (the reference;
      # also what DECIDE_ENGINE=ruby, engine: :ruby, or a machine without g++ and onnxsim gets).
      def trainer(engine)
        return nil if engine == :ruby
        require_relative "decide_uop"
        UopTrainer.shared
      end

      def ascend(net, opt, grad)
        v = net.flat
        opt.step(v, grad)
        net.flat = v
      end

      # BC-MAX: score every baseline by its cumulative reward over the environments, take the best, clone its decisions.
      # baselines: [[name, policy], ...]. Returns [net, name of the best baseline].
      def bc_max(domain, envs, baselines, rng, epochs: 300, lr: 0.05, hidden: 8, log: nil, engine: nil)
        scored = baselines.map { |name, pol| [name, pol, envs.sum { |e| e.reward(pol) }] }
        name, pol, total = scored.max_by { |_, _, t| t }
        log&.puts format("BC-MAX (%s): best baseline %s, cumulative reward %.4f (%s)", domain.name, name, total,
                         scored.map { |n, _, t| format("%s %.3f", n, t) }.first(4).join(", "))
        data = envs.flat_map { |e| r = Recorder.new(pol); e.reward(r); r.steps }
        net = Net.for(domain, hidden: hidden, rng: rng)
        return [net, name] if data.empty?
        if (trainer = trainer(engine))
          trainer.train("bc", net, data.map { |x, a| [x, a, 1.0, 1.0] }, epochs: epochs, lr: lr)
          return [net, name]
        end
        opt = Adam.new(net.flat.size, lr)
        epochs.times do
          grad = Array.new(net.flat.size, 0.0)
          data.each do |x, a|
            p = net.probs(x)
            net.accumulate(x, p.each_index.map { |k| (k == a ? 1.0 : 0.0) - p[k] }, grad)   # ascent on log p(a)
          end
          ascend(net, opt, grad.map { |v| v / data.size })
        end
        [net, name]
      end

      # PPO (the paper's Algorithm 1): samples from the current policy, reward minus the mean of the environment's samples, clipped objective.
      def ppo(domain, envs, rng, init: nil, iters: 40, samples: 4, epochs: 4, clip: 0.2, lr: 0.01, hidden: 8, log: nil, engine: nil)
        net = init ? init.dup : Net.for(domain, hidden: hidden, rng: rng)
        opt = Adam.new(net.flat.size, lr)
        trainer = trainer(engine)
        state = nil
        iters.times do |it|
          batch = []
          mean_r = 0.0
          envs.each do |e|
            rolls = Array.new(samples) { s = Sampler.new(net, rng); [e.reward(s), s.steps] }
            b = rolls.sum { |r, _| r } / samples
            mean_r += b
            rolls.each { |r, steps| batch << [r - b, steps] unless steps.empty? }
          end
          sd = Math.sqrt(batch.sum { |a, _| a * a } / [batch.size, 1].max)
          batch.each { |e| e[0] /= sd } if sd > 1e-9
          if trainer
            rows = batch.flat_map { |adv, steps| steps.map { |x, a, old| [x, a, adv, old] } }
            state, = trainer.train("ppo", net, rows, epochs: epochs, lr: lr, clip: clip, state: state) unless rows.empty?
            epochs_left = 0
          else
            epochs_left = epochs
          end
          epochs_left.times do
            grad = Array.new(net.flat.size, 0.0)
            n = 0
            batch.each do |adv, steps|
              steps.each do |x, a, old|
                p = net.probs(x)
                ratio = p[a] / old
                n += 1
                next if adv.positive? ? ratio > 1 + clip : ratio < 1 - clip   # clipped: no gradient
                net.accumulate(x, p.each_index.map { |k| ratio * adv * ((k == a ? 1.0 : 0.0) - p[k]) }, grad)
              end
            end
            ascend(net, opt, grad.map { |v| v / [n, 1].max }) if n.positive?
          end
          log&.puts format("PPO (%s) iter %3d: mean sampled reward %.4f", domain.name, it + 1, mean_r / envs.size) if (it + 1) % 10 == 0 || it.zero?
        end
        net
      end

      # The deterministic policy on environments: mean reward, how many it beats the default on, how many it loses on.
      def evaluate(policy, envs)
        rs = envs.map { |e| e.reward(policy) }
        { mean: rs.sum / rs.size, better: rs.count { |r| r > 1e-9 }, worse: rs.count { |r| r < -1e-9 }, n: rs.size }
      end

      def report(log, name, policy, envs)
        e = evaluate(policy, envs)
        log.puts format("  %-30s mean reward %+.4f  better on %3d, worse on %3d of %d", name, e[:mean], e[:better], e[:worse], e[:n])
        e
      end
    end
  end
end
