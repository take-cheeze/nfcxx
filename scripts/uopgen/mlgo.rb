# Machine-learning-guided fusion for uopgen, after "Inlining MLIR with Machine Learning Guided Optimization" (arXiv 2612.27620).
#
# The paper learns, per call site, whether to inline, with a policy that sees features of the call site, the functions and the call graph.
# A UOp graph has no call sites, but it has the same decision: a node read by several consumers is either *inlined* into each consumer's
# loop nest (recomputed there: the C renderer's "fusion") or *materialized* (computed once into an arena buffer that the consumers load).
# The renderer's rule is a fixed heuristic ("used twice and more than an index change of a stored node: store it"); here a policy decides.
#
#   paper                          here
#   call site (caller, callee)     a node with more than one use that is not an index change of a stored one (a "candidate")
#   inline / do not inline         inline (recompute in every consumer) / materialize (store once)
#   call graph state               what is already stored, and the cost of the expression a candidate would inline
#   mandatory inlining             a node whose expression would exceed TREE_CAP is always stored (not a decision, not recorded)
#   MLInlineAdvisor                MLGO.plan(graph, policy), called by Renderer for the candidates, in graph order
#   reward from compilation        -cost of the plan (MLGO.cost), relative to the stored-everything plan
#
# Every plan computes what the interpreter computes bit for bit: an inlined node is an expression of its sources, as a node used once
# already is; only the loop nests and the arena differ (tests/uop/mlgo/test_mlgo.rb runs them against the default program).
require_relative "graph"

module UopGen
  module MLGO
    LOAD = 1.0        # one read of a stored node, an input or a constant
    STORE = 2.0       # one element written to a buffer
    FOOT = 0.05       # per byte of temporary buffer (the arena's footprint)
    MOVE = 1.0        # the index arithmetic of one movement op
    HEAVY = %w[SQRT EXP2 LOG2 SIN ACOS ACOSH ASIN ASINH ATAN ATANH COSH SINH TAN EXPM1 LOG1P LOG10 ROUND ATAN2].freeze
    SLOW = %w[FDIV IDIV MOD SHL SHR].freeze
    TREE_CAP = 256.0  # an inlined expression that would cost more than this is stored, whatever the policy says
    BYTES = { "bool" => 1, "int8" => 1, "int32" => 4, "int64" => 8, "float32" => 4, "float64" => 8 }.freeze

    module_function

    # A node that needs no buffer of its own: a constant, an input, or an index change of one (or of a node that is stored).
    def cheap?(n, real)
      return true if n.op == "CONST" || n.op == "VAR"
      return real[n.src[0]] || cheap?(n.src[0], real) if MOVEMENT.include?(n.op)
      false
    end

    def op_weight(n)
      return 16.0 if HEAVY.include?(n.op)
      return 4.0 if SLOW.include?(n.op)
      return MOVE if MOVEMENT.include?(n.op)
      1.0
    end

    # What a policy sees for one candidate. `vector` is the policy's input: log-scaled, as the paper's tensors are (call site,
    # function and graph features), then divided by SCALE so every entry is about 0..1.
    SCALE = [12.0, 4.0, 16.0, 10.0, 4.0, 10.0, 1.0, 1.0, 20.0, 10.0].freeze
    NFEAT = SCALE.size

    Decision = Struct.new(:tree, :fanout, :numel, :depth, :heavy, :amp, :float, :position, :stored_bytes, :loads) do
      def vector
        raw = [Math.log2(1 + tree), Math.log2(fanout), Math.log2(1 + numel), depth.to_f, Math.log2(1 + heavy), Math.log2(1 + amp),
               float ? 1.0 : 0.0, position, Math.log2(1 + stored_bytes), Math.log2(1 + loads)]
        raw.each_with_index.map { |v, i| v / SCALE[i] }
      end
    end

    # The plans. Each answers materialize?(decision) -> true to store the node, false to inline it.
    module Materialize   # the renderer's rule: every candidate is stored
      module_function

      def materialize?(_d) = true
    end

    module InlineAll     # every candidate is inlined, but for the mandatory ones
      module_function

      def materialize?(_d) = false
    end

    Threshold = Struct.new(:limit, :fanout) do   # inline a cheap expression with few users
      def materialize?(d) = d.tree > limit || d.fanout > fanout
    end

    # materialized-by-default baselines for BC-MAX, the paper's "available baseline policies"
    def baselines
      [["materialize", Materialize], ["inline-all", InlineAll]] +
        [3, 4, 5, 6, 8, 10, 12, 16, 24, 32, 64, 128].flat_map { |t| [2, 3, 4, 8].map { |f| ["threshold(tree<=#{t},fanout<=#{f})", Threshold.new(t, f)] } }
    end

    # A one-hidden-layer network on the decision's vector: the learned policy (materialize when sigmoid(logit) > 0.5).
    class Net
      attr_accessor :w1, :b1, :w2, :b2
      attr_reader :hidden

      def initialize(hidden: 8, rng: nil, w1: nil, b1: nil, w2: nil, b2: 0.0)
        @hidden = hidden
        n = NFEAT
        if w1
          @w1, @b1, @w2, @b2 = w1, b1, w2, b2
        else
          gauss = -> { Math.sqrt(-2 * Math.log(1 - rng.rand)) * Math.cos(2 * Math::PI * rng.rand) }
          @w1 = Array.new(hidden) { Array.new(n) { gauss.call * 0.5 } }
          @b1 = Array.new(hidden, 0.0)
          @w2 = Array.new(hidden) { gauss.call * 0.5 }
          @b2 = 0.0
        end
      end

      def forward(x)
        h = @w1.each_with_index.map { |row, j| Math.tanh(row.each_with_index.sum(@b1[j]) { |w, i| w * x[i] }) }
        [h.each_with_index.sum(@b2) { |v, j| v * @w2[j] }, h]
      end

      def p_materialize(d) = sigmoid(forward(d.vector)[0])

      def materialize?(d) = forward(d.vector)[0] > 0.0

      def sigmoid(z) = 1.0 / (1.0 + Math.exp(-z.clamp(-30.0, 30.0)))

      def dup = Net.new(hidden: @hidden, w1: @w1.map(&:dup), b1: @b1.dup, w2: @w2.dup, b2: @b2)

      def to_json(*) = JSON.generate({ version: 1, features: NFEAT, hidden: @hidden, w1: @w1, b1: @b1, w2: @w2, b2: @b2 })

      def self.load(text)
        d = JSON.parse(text)
        raise ArgumentError, "mlgo: policy version #{d["version"].inspect}, expected 1" unless d["version"] == 1
        raise ArgumentError, "mlgo: the policy has #{d["features"]} features, expected #{NFEAT}" unless d["features"] == NFEAT
        new(hidden: d["hidden"], w1: d["w1"], b1: d["b1"], w2: d["w2"], b2: d["b2"])
      end
    end

    Plan = Struct.new(:real, :trajectory, :cost, :forced)

    # The advisor's walk (the paper's MLInlineAdvisor, one decision per eligible call site, in order; what each decision sees depends
    # on the ones before it). Returns the set of stored nodes, the trajectory [[decision, materialize?], ...] and the cost of the plan.
    def plan(graph, policy = Materialize)
      order = graph.nodes
      roots = graph.roots
      uses = Hash.new(0).compare_by_identity
      users = Hash.new { |h, k| h[k] = [] }.compare_by_identity
      order.each { |u| u.src.each { |s| uses[s] += 1; users[s] << u } }
      roots.each { |r| uses[r] += 1 }
      is_root = roots.to_h { |r| [r, true] }.compare_by_identity
      real = {}.compare_by_identity
      body = {}.compare_by_identity    # the cost of the expression a node evaluates per element of its loop nest
      depth = {}.compare_by_identity
      heavy = {}.compare_by_identity
      loads = {}.compare_by_identity
      traj = []
      forced = 0
      stored_bytes = 0
      cost = 0.0
      # the cost of reading a node from inside an expression: a stored node or a leaf is one load, anything else is its expression
      read = ->(s) { real[s] || s.op == "CONST" || s.op == "VAR" ? LOAD : body[s] }
      order.each_with_index do |u, i|
        if u.op == "CONST" || u.op == "VAR"
          real[u] = true if is_root[u]
          body[u] = LOAD
          depth[u] = 0
          heavy[u] = 0
          loads[u] = 1
          cost += UopGen.numel(u.shape) * (LOAD + STORE) if is_root[u]
          next
        end
        body[u] = op_weight(u) + u.src.sum { |s| read.(s) }
        depth[u] = 1 + u.src.map { |s| real[s] ? 0 : depth[s] }.max.to_i
        heavy[u] = (HEAVY.include?(u.op) ? 1 : 0) + u.src.sum { |s| real[s] ? 0 : heavy[s] }
        loads[u] = u.src.sum { |s| real[s] || s.op == "CONST" || s.op == "VAR" ? 1 : loads[s] }
        n = UopGen.numel(u.shape)
        if is_root[u] || REDUCE.include?(u.op)
          real[u] = true
        elsif uses[u] > 1 && !cheap?(u, real)
          if body[u] > TREE_CAP
            real[u] = true
            forced += 1
          else
            amp = users[u].sum { |c| (REDUCE.include?(c.op) ? UopGen.numel(c.src[0].shape) : UopGen.numel(c.shape)).to_f / n }
            d = Decision.new(body[u], uses[u], n, depth[u], heavy[u], amp, UopGen.float?(u.dtype), i.to_f / order.size, stored_bytes,
                             loads[u])
            real[u] = policy.materialize?(d)
            traj << [d, real[u]]
          end
        end
        next unless real[u]
        iter = REDUCE.include?(u.op) ? UopGen.numel(u.src[0].shape) : n
        cost += iter * body[u] + n * STORE
        unless is_root[u]
          bytes = n * BYTES[u.dtype]
          stored_bytes += bytes
          cost += FOOT * bytes
        end
      end
      Plan.new(real, traj, cost, forced)
    end

    # The reward of a plan in the paper's terms: its saving relative to the default plan's cost (0 for the default plan).
    def reward(graph, policy, base = nil)
      base ||= plan(graph).cost
      p = plan(graph, policy)
      [(base - p.cost) / base, p]
    end

    def load_policy(name)
      case name
      when "materialize" then Materialize
      when "inline-all" then InlineAll
      else Net.load(File.read(name))
      end
    end
  end
end
