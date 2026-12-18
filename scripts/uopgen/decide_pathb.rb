# The Path B inliner as a decision domain (docs/notes/uop-decide.md, docs/notes/pathb-ir-passes.md "A policy per call"): the hook of
# scripts/pathb-ir-opt.rb asks a policy once per call it could inline, and prints what it saw (--inline-trace). This file is the
# Ruby side: the domain, the file a trained network is given to the hook in, and the reading of a trace.
require_relative "decide"

module UopGen
  module Pathb
    FEATURES = %w[callee_cost callee_nodes caller_cost module_growth callee_refs callee_loop callee_calls const_args local_address round static].freeze
    INLINE = Decide::Domain.new("pathb-inline", %w[keep inline], FEATURES)

    # A decision read from a trace line: `vector` is what the hook's policy saw (the features come in millionths).
    Row = Struct.new(:key, :take, :vector)

    # The network in the text form the hook reads: "11 H 2", then w1 (H rows), b1, w2 (2 rows of H), b2.
    def self.policy_text(net)
      raise ArgumentError, "pathb-inline: a network of #{net.n_features} features and #{net.n_actions} actions" unless net.n_features == FEATURES.size && net.n_actions == 2
      nums = net.flat.map { |v| format("%.17g", v) }
      "#{net.n_features} #{net.hidden} #{net.n_actions}\n#{nums.join(" ")}\n"
    end

    def self.write_policy(net, path) = File.write(path, policy_text(net))

    # The rows of the stderr of `pathb-ir-opt.rb --inline-trace`.
    def self.parse_trace(text)
      text.each_line.filter_map do |l|
        next unless l.start_with?("inline-trace\t")
        _, key, take, feats = l.chomp.split("\t")
        Row.new(key, take == "1", feats.split(",").map { |v| v.to_i / 1_000_000.0 })
      end
    end
  end
end
