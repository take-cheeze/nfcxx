# frozen_string_literal: true

# MIT HAN Lab TinyEngine (ARMv7E-M / Cortex-M AOT C Code Generator) Static Op-Support Checker.
#
# Ported from onnx-simplifier `scripts/tinyengine/tinyengine_ops.py` into pure Ruby
# (CRuby 3.x stdlib only, zero external dependencies).

module UopGen
  module TinyEngine
    DIRECTLY_SUPPORTED_OPS = %w[
      Conv Add AveragePool GlobalAveragePool MaxPool GlobalMaxPool
      Pad ReduceMean Transpose Gemm MatMul
    ].freeze

    SKIP_OPS = %w[QuantizeLinear DequantizeLinear Reshape].freeze

    RESHAPE_SKIP_CAVEAT =
      'TinyEngine lists RESHAPE in SKIP_OPs with a "TODO: Handle RESHAPE during codegen" ' \
      "caveat — only safe when the reshape is a memory-layout no-op"

    UNSUPPORTED_WITH_REAL_TFLITE_OPCODE = %w[
      PRelu LeakyRelu Sigmoid HardSigmoid Softmax
    ].freeze

    FUSABLE_ACTIVATION_OPS = %w[Relu Clip].freeze
    SE_MUL_OP = "Mul"

    BlockingOp = Struct.new(:node_name, :op_type, :reason, keyword_init: true)

    module_function

    def attr_get(attrs, key, default = nil)
      return default unless attrs

      return attrs[key.to_sym] if attrs.key?(key.to_sym)
      return attrs[key.to_s] if attrs.key?(key.to_s)

      default
    end

    def iter_all_nodes(nodes, &block)
      return enum_for(:iter_all_nodes, nodes) unless block_given?

      (nodes || []).each do |node|
        yield node
        attrs = node[:attrs] || {}
        %i[body then_branch else_branch].each do |k|
          sub = attr_get(attrs, k)
          iter_all_nodes(sub, &block) if sub.is_a?(Array)
        end
      end
    end

    def producer_map(nodes)
      prods = {}
      iter_all_nodes(nodes) do |node|
        (node[:outputs] || []).each { |o| prods[o] = node if o && !o.empty? }
      end
      prods
    end

    def consumer_counts(nodes)
      counts = Hash.new(0)
      iter_all_nodes(nodes) do |node|
        (node[:inputs] || []).each { |i| counts[i] += 1 if i && !i.empty? }
      end
      counts
    end

    # True iff Relu/Clip is immediately and solely consumed from a Conv output.
    def fusable_activation?(node, producers, counts)
      inps = node[:inputs] || []
      return false if inps.empty?

      prod = producers[inps[0]]
      return false unless prod && prod[:op_type] == "Conv"

      counts[inps[0]] == 1
    end

    # Find names of both Mul nodes in every Add -> Mul -> Mul squeeze-and-excite window.
    def se_window_mul_names(nodes)
      consumers = Hash.new { |h, k| h[k] = [] }
      iter_all_nodes(nodes) do |node|
        (node[:inputs] || []).each { |i| consumers[i] << node if i && !i.empty? }
      end

      matched = {}
      iter_all_nodes(nodes) do |node|
        next unless node[:op_type] == "Add"

        (node[:outputs] || []).each do |out|
          consumers[out].each do |mid|
            next unless mid[:op_type] == "Mul"

            (mid[:outputs] || []).each do |mid_out|
              consumers[mid_out].each do |trailing|
                if trailing[:op_type] == "Mul"
                  matched[mid[:name]] = true
                  matched[trailing[:name]] = true
                end
              end
            end
          end
        end
      end
      matched.keys
    end

    def reason_for(node, producers, counts, se_muls)
      op = node[:op_type].to_s
      if op == "Resize"
        mode = attr_get(node[:attrs], :mode, "nearest").to_s
        return nil if mode == "nearest"

        return "Resize(mode=#{mode.inspect}) unsupported — only RESIZE_NEAREST_NEIGHBOR is handled"
      end
      return nil if DIRECTLY_SUPPORTED_OPS.include?(op)
      return nil if SKIP_OPS.include?(op)

      if op == SE_MUL_OP
        return nil if se_muls[node[:name]]

        return "Mul has no standalone dispatch case; only supported inside Add->Mul->Mul SE window"
      end

      if FUSABLE_ACTIVATION_OPS.include?(op)
        return nil if fusable_activation?(node, producers, counts)

        return "#{op} has no standalone dispatch case; must be the sole immediate consumer of a Conv"
      end

      if UNSUPPORTED_WITH_REAL_TFLITE_OPCODE.include?(op)
        return "#{op} has a TFLite opcode but no case in TinyEngine TfliteConvertor._handleOperator"
      end

      "#{op} has no TinyEngine dispatch case and no fallback exists"
    end

    def blocking_ops(graph)
      nodes = graph[:nodes] || []
      prods = producer_map(nodes)
      counts = consumer_counts(nodes)
      se_muls = se_window_mul_names(nodes).each_with_object({}) { |n, h| h[n] = true }

      out = []
      iter_all_nodes(nodes) do |node|
        r = reason_for(node, prods, counts, se_muls)
        out << BlockingOp.new(node_name: node[:name].to_s, op_type: node[:op_type].to_s, reason: r) if r
      end
      out
    end

    def blocking_op_types(graph)
      blocking_ops(graph).map(&:op_type).uniq.sort
    end

    def skip_op_nodes(graph)
      out = []
      iter_all_nodes(graph[:nodes] || []) do |n|
        out << n[:name].to_s if SKIP_OPS.include?(n[:op_type].to_s)
      end
      out
    end

    def has_dynamic_shape?(graph)
      inits = (graph[:initializers] || {}).keys.each_with_object({}) { |k, h| h[k] = true }
      shapes = graph[:shapes] || {}
      (graph[:inputs] || []).each do |inp|
        next if inits[inp]

        dims = shapes[inp]
        next if dims.nil? || dims.empty?

        return true if dims.any? { |d| d.nil? || d.is_a?(String) || d.to_i <= 0 }
      end
      false
    end
  end
end
