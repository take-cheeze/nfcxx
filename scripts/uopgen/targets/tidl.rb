# frozen_string_literal: true

# TI EdgeAI / TIDL (C7x-MMA Jacinto/Sitara TDA4x, AM62A/68A) Op-Support Checker & Graph Legalizer.
#
# Ported from onnx-simplifier `scripts/edgeai/tidl_ops.py` and `scripts/edgeai/legalize.py`
# into pure Ruby (CRuby 3.x stdlib only, zero external dependencies).

module UopGen
  module Tidl
    CONTROL_FLOW_OPS = %w[If Loop Scan].freeze

    SEQUENCE_OPTIONAL_OPS = %w[
      SequenceConstruct SequenceAt SequenceEmpty SequenceErase SequenceInsert
      SequenceLength SequenceMap SplitToSequence ConcatFromSequence
      Optional OptionalGetElement OptionalHasElement
    ].freeze

    DATA_DEPENDENT_SHAPE_OPS = %w[NonZero Unique Compress].freeze
    HOST_ONLY_OPS = %w[NonMaxSuppression].freeze

    # TIDL supports ONNX QDQ (QuantizeLinear/DequantizeLinear) only, never fused QOperator ops.
    QOPERATOR_OPS = %w[
      QLinearConv QLinearMatMul QGemm QLinearAdd QLinearMul QLinearAveragePool
      QLinearGlobalAveragePool QLinearLeakyRelu QLinearSigmoid QLinearConcat
      ConvInteger MatMulInteger
    ].freeze

    BLOCKING_OP_TYPES = (
      CONTROL_FLOW_OPS + SEQUENCE_OPTIONAL_OPS + DATA_DEPENDENT_SHAPE_OPS +
      HOST_ONLY_OPS + QOPERATOR_OPS
    ).freeze

    DECOMPOSED_NORM_SIGNATURE_OPS = %w[ReduceMean Sqrt Pow].freeze

    BlockingOp = Struct.new(:node_name, :op_type, :reason, keyword_init: true)

    module_function

    def attr_get(attrs, key, default = nil)
      return default unless attrs

      return attrs[key.to_sym] if attrs.key?(key.to_sym)
      return attrs[key.to_s] if attrs.key?(key.to_s)

      default
    end

    def reason_for(op_type)
      return "control flow has no fixed-function TIDL accelerator equivalent" if CONTROL_FLOW_OPS.include?(op_type)
      return "Sequence/Optional container ops are not accelerator-schedulable" if SEQUENCE_OPTIONAL_OPS.include?(op_type)
      return "output shape depends on runtime data, not just input shape" if DATA_DEPENDENT_SHAPE_OPS.include?(op_type)
      return "documented as running on the host ARM core, not the accelerator" if HOST_ONLY_OPS.include?(op_type)
      return "QOperator-format fused-integer op; TIDL only supports the QDQ form" if QOPERATOR_OPS.include?(op_type)

      "unrecognized blocker category"
    end

    def iter_all_nodes(nodes, &block)
      return enum_for(:iter_all_nodes, nodes) unless block_given?

      (nodes || []).each do |node|
        yield node
        attrs = node[:attrs] || {}
        sub = attr_get(attrs, :body) || attr_get(attrs, :then_branch)
        iter_all_nodes(sub, &block) if sub.is_a?(Array)
        else_sub = attr_get(attrs, :else_branch)
        iter_all_nodes(else_sub, &block) if else_sub.is_a?(Array)
      end
    end

    def blocking_ops(graph)
      result = []
      iter_all_nodes(graph[:nodes] || []) do |node|
        op = node[:op_type].to_s
        if BLOCKING_OP_TYPES.include?(op)
          result << BlockingOp.new(node_name: node[:name].to_s, op_type: op, reason: reason_for(op))
        end
      end
      result
    end

    def blocking_op_types(graph)
      blocking_ops(graph).map(&:op_type).uniq.sort
    end

    # True if any graph input has a symbolic (String) or missing/non-positive (nil/0) dimension.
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

    def has_string_tensor?(graph)
      dtypes = graph[:dtypes] || {}
      return true if dtypes.values.any? { |t| t.to_s.upcase == "STRING" }

      (graph[:initializers] || {}).each_value do |v|
        return true if v.is_a?(Hash) && v[:dtype].to_s.upcase == "STRING"
      end
      false
    end

    def has_decomposed_normalization?(graph)
      ops = {}
      iter_all_nodes(graph[:nodes] || []) { |n| ops[n[:op_type].to_s] = true }
      DECOMPOSED_NORM_SIGNATURE_OPS.all? { |op| ops[op] }
    end

    # --- Legalization passes ---

    def scalar_constant(graph, name)
      inits = graph[:initializers] || {}
      if inits.key?(name)
        entry = inits[name]
        v = entry.is_a?(Hash) ? entry[:value] : entry
        return v[0].to_f if v.is_a?(Array) && v.length == 1
        return v.to_f if v.is_a?(Numeric)
      end
      (graph[:nodes] || []).each do |n|
        next unless n[:op_type] == "Constant" && (n[:outputs] || [])[0] == name

        v = attr_get(n[:attrs], :value)
        return v[0].to_f if v.is_a?(Array) && v.length == 1
        return v.to_f if v.is_a?(Numeric)
      end
      nil
    end

    def unique_name(graph, stem)
      used = {}
      (graph[:nodes] || []).each do |n|
        used[n[:name]] = true if n[:name]
        (n[:inputs] || []).each { |x| used[x] = true }
        (n[:outputs] || []).each { |x| used[x] = true }
      end
      (graph[:initializers] || {}).each_key { |k| used[k] = true }
      i = 0
      loop do
        cand = "#{stem}_#{i}"
        return cand unless used[cand]

        i += 1
      end
    end

    # Collapse ReduceMean(axes=[-1],keepdims=1) / Sub / Pow(2) / ReduceMean / Add(eps) / Sqrt / Div
    # (plus optional trailing Mul(scale) / Add(bias)) into a single LayerNormalization node.
    def fuse_decomposed_layernorm!(graph)
      nodes = graph[:nodes] || []
      inits = (graph[:initializers] ||= {})
      shapes = graph[:shapes] || {}

      producer = {}
      consumers = Hash.new { |h, k| h[k] = [] }
      nodes.each do |n|
        (n[:outputs] || []).each { |o| producer[o] = n if o && !o.empty? }
        (n[:inputs] || []).each { |i| consumers[i] << n if i && !i.empty? }
      end

      to_remove = {}
      to_add = []
      changed = 0

      nodes.each do |sub_node|
        next unless sub_node[:op_type] == "Sub" && !to_remove[sub_node.object_id]
        next unless (sub_node[:inputs] || []).length == 2

        x_name, mean_name = sub_node[:inputs]
        mean_node = producer[mean_name]
        next unless mean_node && mean_node[:op_type] == "ReduceMean" && !to_remove[mean_node.object_id]
        next unless (mean_node[:inputs] || [])[0] == x_name
        next unless attr_get(mean_node[:attrs], :axes) == [-1] && attr_get(mean_node[:attrs], :keepdims, 1).to_i == 1

        centered = sub_node[:outputs][0]
        cons = consumers[centered]
        pow_node = cons.find { |n| n[:op_type] == "Pow" }
        div_node = cons.find { |n| n[:op_type] == "Div" }
        next unless pow_node && div_node
        next unless scalar_constant(graph, pow_node[:inputs][1]) == 2.0

        var_node = consumers[pow_node[:outputs][0]].find { |n| n[:op_type] == "ReduceMean" }
        next unless var_node && attr_get(var_node[:attrs], :axes) == [-1] && attr_get(var_node[:attrs], :keepdims, 1).to_i == 1

        add_node = consumers[var_node[:outputs][0]].find { |n| n[:op_type] == "Add" }
        next unless add_node

        eps_name = add_node[:inputs].find { |i| i != var_node[:outputs][0] }
        eps = eps_name ? scalar_constant(graph, eps_name) : nil
        next if eps.nil?

        sqrt_node = consumers[add_node[:outputs][0]].find { |n| n[:op_type] == "Sqrt" }
        next unless sqrt_node
        next unless div_node[:inputs].sort == [centered, sqrt_node[:outputs][0]].sort

        chain = [mean_node, sub_node, pow_node, var_node, add_node, sqrt_node, div_node]
        y_name = div_node[:outputs][0]

        scale_name = nil
        bias_name = nil
        mul_node = consumers[y_name].find { |n| n[:op_type] == "Mul" }
        if mul_node
          cand_scale = mul_node[:inputs].find { |i| i != y_name }
          if cand_scale && inits.key?(cand_scale)
            add2_node = consumers[mul_node[:outputs][0]].find { |n| n[:op_type] == "Add" }
            if add2_node
              cand_bias = add2_node[:inputs].find { |i| i != mul_node[:outputs][0] }
              if cand_bias && inits.key?(cand_bias)
                chain << mul_node << add2_node
                scale_name = cand_scale
                bias_name = cand_bias
                y_name = add2_node[:outputs][0]
              end
            end
          end
        end

        if scale_name.nil?
          x_shape = shapes[x_name]
          next unless x_shape && !x_shape.empty? && x_shape[-1].is_a?(Integer) && x_shape[-1] > 0

          dim = x_shape[-1]
          scale_name = unique_name(graph, "ln_scale")
          inits[scale_name] = { shape: [dim], value: Array.new(dim, 1.0), dtype: "FLOAT" }
          bias_name = unique_name(graph, "ln_bias")
          inits[bias_name] = { shape: [dim], value: Array.new(dim, 0.0), dtype: "FLOAT" }
        end

        to_add << {
          op_type: "LayerNormalization",
          name: unique_name(graph, "fused_layer_norm"),
          inputs: [x_name, scale_name, bias_name],
          outputs: [y_name],
          attrs: { axis: -1, epsilon: eps }
        }
        chain.each { |n| to_remove[n.object_id] = true }
        changed += 1
      end

      if changed > 0
        graph[:nodes] = nodes.reject { |n| to_remove[n.object_id] } + to_add
        graph[:opset] = [graph[:opset].to_i, 17].max
      end
      changed
    end

    # Expand exact Gelu (approximate="none") -> 0.5 * x * (1 + Erf(x / sqrt(2))).
    # TIDL docs/vision_transformers.md matches this exact 5-node sequence, not opset-20 Gelu.
    def unfuse_gelu_to_erf!(graph)
      nodes = graph[:nodes] || []
      inits = (graph[:initializers] ||= {})
      to_remove = {}
      to_add = []
      changed = 0
      sqrt2 = Math.sqrt(2.0)

      nodes.each do |node|
        next unless node[:op_type] == "Gelu"
        next unless attr_get(node[:attrs], :approximate, "none").to_s == "none"

        x_name = node[:inputs][0]
        y_name = node[:outputs][0]
        sqrt2_name = unique_name(graph, "gelu_sqrt2")
        inits[sqrt2_name] = { shape: [], value: sqrt2, dtype: "FLOAT" }
        one_name = unique_name(graph, "gelu_one")
        inits[one_name] = { shape: [], value: 1.0, dtype: "FLOAT" }
        half_name = unique_name(graph, "gelu_half")
        inits[half_name] = { shape: [], value: 0.5, dtype: "FLOAT" }

        stem = unique_name(graph, "gelu_unfused")
        t0, t1, t2, t3 = (0...4).map { |i| "#{stem}_t#{i}" }
        to_add.concat([
          { op_type: "Div", name: "#{stem}_div", inputs: [x_name, sqrt2_name], outputs: [t0], attrs: {} },
          { op_type: "Erf", name: "#{stem}_erf", inputs: [t0], outputs: [t1], attrs: {} },
          { op_type: "Add", name: "#{stem}_add", inputs: [t1, one_name], outputs: [t2], attrs: {} },
          { op_type: "Mul", name: "#{stem}_mul1", inputs: [x_name, t2], outputs: [t3], attrs: {} },
          { op_type: "Mul", name: "#{stem}_mul2", inputs: [t3, half_name], outputs: [y_name], attrs: {} }
        ])
        to_remove[node.object_id] = true
        changed += 1
      end

      if changed > 0
        graph[:nodes] = nodes.reject { |n| to_remove[n.object_id] } + to_add
      end
      changed
    end

    RULES = {
      "fuse_decomposed_layernorm" => :fuse_decomposed_layernorm!,
      "unfuse_gelu_to_erf"        => :unfuse_gelu_to_erf!
    }.freeze

    def legalize!(graph, rules: nil)
      selected = rules ? rules.map(&:to_s) : RULES.keys
      selected.each_with_object({}) do |name, counts|
        m = RULES[name]
        raise ArgumentError, "unknown TIDL legalization rule: #{name}" unless m

        counts[name] = send(m, graph)
      end
    end
  end
end
