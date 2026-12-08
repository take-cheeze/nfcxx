# frozen_string_literal: true

# Axelera Voyager SDK (Metis AIPU opset-17) Op-Support Table, Constraint Evaluator & Legalizer.
#
# Ported from onnx-simplifier `scripts/axelera/voyager_ops.py`,
# `scripts/axelera/voyager_op_support_data.py`, and `scripts/axelera/legalize.py`
# into pure Ruby (CRuby 3.x stdlib only, zero external dependencies).

module UopGen
  module Voyager
    UNCONSTRAINED_OPS = %w[
      BatchNormalization GlobalAveragePool GlobalMaxPool HardSwish
      LeakyRelu Relu Sigmoid Tanh
    ].freeze

    PROSE_ONLY_CONSTRAINED_OPS = %w[
      Flatten MatMul Softmax Squeeze
    ].freeze

    RULE_CONSTRAINED_OPS = %w[
      Add AveragePool Clip Concat Conv ConvTranspose Gemm HardSigmoid
      MaxPool Mul PRelu Pad Reshape Resize Selu Slice Split Sub Transpose
    ].freeze

    OP_LEVEL = (
      UNCONSTRAINED_OPS.each_with_object({}) { |op, h| h[op] = "Supported" }
        .merge((PROSE_ONLY_CONSTRAINED_OPS + RULE_CONSTRAINED_OPS).each_with_object({}) { |op, h| h[op] = "Constrained" })
    ).freeze

    module_function

    def attr_get(attrs, key, default = nil)
      return default unless attrs

      return attrs[key.to_sym] if attrs.key?(key.to_sym)
      return attrs[key.to_s] if attrs.key?(key.to_s)

      default
    end

    def set_attr!(node, key, value)
      attrs = (node[:attrs] ||= {})
      attrs.delete(key.to_s)
      attrs[key.to_sym] = value
    end

    def same_pads(auto_pad, spatial_in, kernel, strides, dilations)
      nd = kernel.length
      return [Array.new(nd, 0), Array.new(nd, 0)] if auto_pad == "VALID"

      b = Array.new(nd, 0)
      e = Array.new(nd, 0)
      nd.times do |i|
        out = (spatial_in[i] + strides[i] - 1) / strides[i]
        needed = [0, (out - 1) * strides[i] + ((kernel[i] - 1) * dilations[i] + 1) - spatial_in[i]].max
        if auto_pad == "SAME_UPPER"
          b[i] = needed / 2
          e[i] = needed - b[i]
        else # SAME_LOWER
          e[i] = needed / 2
          b[i] = needed - e[i]
        end
      end
      [b, e]
    end

    # Evaluate Voyager SDK opset-17 constraints on one node.
    # Returns { status: "ok" | "violated" | "unverified" | "cpu_fallback", reasons: [...] }
    def evaluate_node(node, shapes: {}, initializers: {})
      op = node[:op_type].to_s
      level = OP_LEVEL[op]
      return { status: "cpu_fallback", reasons: ["#{op} not in Voyager opset-17 AIPU table"] } unless level
      return { status: "ok", reasons: [] } if level == "Supported"
      return { status: "unverified", reasons: ["#{op} has prose-only Voyager constraints"] } if PROSE_ONLY_CONSTRAINED_OPS.include?(op)

      attrs = node[:attrs] || {}
      inps = node[:inputs] || []
      outs = node[:outputs] || []
      reasons = []

      case op
      when "Conv"
        auto_pad = attr_get(attrs, :auto_pad, "NOTSET").to_s
        reasons << "Conv requires auto_pad == 'NOTSET', got #{auto_pad.inspect}" unless auto_pad == "NOTSET"
        group = attr_get(attrs, :group, 1).to_i
        if group > 1
          wsh = shapes[inps[1]] || (initializers[inps[1]].is_a?(Hash) ? initializers[inps[1]][:shape] : initializers[inps[1]])
          dils = attr_get(attrs, :dilations)
          strs = attr_get(attrs, :strides)
          if wsh && wsh.length == 4
            kh, kw = wsh[2].to_i, wsh[3].to_i
            reasons << "grouped Conv requires square kernel" unless kh == kw
            reasons << "grouped Conv requires symmetric dilations" if dils && dils[0] != dils[1]
            reasons << "grouped Conv requires symmetric strides" if strs && strs[0] != strs[1]
            eff_h = dils ? (kh - 1) * dils[0].to_i + 1 : kh
            eff_w = dils ? (kw - 1) * dils[1].to_i + 1 : kw
            reasons << "grouped Conv effective kernel area #{eff_h * eff_w} >= 128" unless eff_h * eff_w < 128
          end
        end
      when "ConvTranspose"
        auto_pad = attr_get(attrs, :auto_pad, "NOTSET").to_s
        reasons << "ConvTranspose requires auto_pad == 'NOTSET'" unless auto_pad == "NOTSET"
        reasons << "ConvTranspose requires group == 1" unless attr_get(attrs, :group, 1).to_i == 1
        pads = attr_get(attrs, :pads)
        if pads && pads[0...(pads.length / 2)] != pads[(pads.length / 2)..]
          reasons << "ConvTranspose requires symmetric pads"
        end
        reasons << "ConvTranspose output_shape is unsupported" unless attr_get(attrs, :output_shape).nil?
      when "AveragePool"
        auto_pad = attr_get(attrs, :auto_pad, "NOTSET").to_s
        reasons << "AveragePool requires auto_pad == 'NOTSET'" unless auto_pad == "NOTSET"
        pads = attr_get(attrs, :pads)
        ks = attr_get(attrs, :kernel_shape)
        if pads
          reasons << "AveragePool requires 4 pad values" unless pads.length == 4
          if pads.length == 4 && ks && ks.length == 2 && pads[0] == pads[2] && pads[1] == pads[3]
            if pads[0] > 0.5 * ks[0] || pads[1] > 0.5 * ks[1]
              reasons << "AveragePool symmetric pad exceeds half kernel size"
            end
          end
          if pads != [0, 0, 0, 0] && attr_get(attrs, :count_include_pad, 0).to_i != 1
            reasons << "AveragePool with non-zero pads requires count_include_pad == 1"
          end
        end
      when "MaxPool"
        auto_pad = attr_get(attrs, :auto_pad, "NOTSET").to_s
        reasons << "MaxPool requires auto_pad == 'NOTSET'" unless auto_pad == "NOTSET"
        reasons << "MaxPool requires storage_order == 0" unless attr_get(attrs, :storage_order, 0).to_i == 0
      when "Gemm"
        reasons << "Gemm requires transA == 0" unless attr_get(attrs, :transA, 0).to_i == 0
      when "HardSigmoid"
        alpha = attr_get(attrs, :alpha, 0.2).to_f
        beta = attr_get(attrs, :beta, 0.5).to_f
        reasons << "HardSigmoid requires alpha ~= 1/6" unless (alpha - 0.166667).abs < 5e-6
        reasons << "HardSigmoid requires beta ~= 0.5" unless (beta - 0.5).abs < 5e-6
      when "Selu"
        alpha = attr_get(attrs, :alpha, 1.67326).to_f
        gamma = attr_get(attrs, :gamma, 1.0507).to_f
        reasons << "Selu requires default alpha=1.67326" unless (alpha - 1.67326).abs < 5e-6
        reasons << "Selu requires default gamma=1.0507" unless (gamma - 1.0507).abs < 5e-6
      when "Clip"
        mn = attr_get(attrs, :min)
        mx = attr_get(attrs, :max)
        if !mn.nil? && !mx.nil?
          ok = (mn.to_f == 0.0 && mx.to_f == 6.0) || (mn.to_f == -1.0 && mx.to_f == 1.0)
          reasons << "Clip only supports ReLU6 [0,6] or HardTanh [-1,1]" unless ok
        end
      when "Concat"
        axis = attr_get(attrs, :axis, 0).to_i
        reasons << "Concat axis must be in [-3,-2,-1,1,2,3]" unless [-3, -2, -1, 1, 2, 3].include?(axis)
        ishs = inps.map { |i| shapes[i] }.compact
        reasons << "Concat requires 4D feature maps" if !ishs.empty? && ishs.any? { |s| s.length != 4 }
      when "Split"
        axis = attr_get(attrs, :axis, 0).to_i
        reasons << "Split requires axis > 0" unless axis > 0
      when "Transpose"
        perm = attr_get(attrs, :perm)
        reasons << "Transpose only supports identity perm [0,1,2,3]" if perm && perm != [0, 1, 2, 3]
      when "Pad"
        mode = attr_get(attrs, :mode, "constant").to_s
        reasons << "Pad mode #{mode.inspect} unsupported (constant only)" if %w[reflect edge].include?(mode)
        cval = attr_get(attrs, :constant_value)
        reasons << "Pad constant_value must be 0.0" if !cval.nil? && cval.to_f != 0.0
      when "Resize"
        mode = attr_get(attrs, :mode, "nearest").to_s
        ctm = attr_get(attrs, :coordinate_transformation_mode, "half_pixel").to_s
        nm = attr_get(attrs, :nearest_mode, "round_prefer_floor").to_s
        reasons << "Resize mode must be nearest or linear" unless %w[nearest linear].include?(mode)
        unless %w[half_pixel pytorch_half_pixel asymmetric].include?(ctm)
          reasons << "Resize coordinate_transformation_mode #{ctm.inspect} unsupported"
        end
        if mode == "nearest" && nm == "floor" && ctm != "asymmetric"
          reasons << "Resize nearest floor requires asymmetric coordinate_transformation_mode"
        end
        xsh = shapes[inps[0]]
        ysh = shapes[outs[0]]
        if mode == "linear" && xsh && ysh && xsh.length >= 2 && ysh.length >= 2
          unless (ysh[-2] % xsh[-2] == 0) && (ysh[-1] % xsh[-1] == 0) && (ysh[-2] / xsh[-2] == ysh[-1] / xsh[-1])
            reasons << "Resize linear requires symmetric integer scale factors"
          end
        end
      end

      { status: reasons.empty? ? "ok" : "violated", reasons: reasons }
    end

    def evaluate_graph(graph)
      shapes = graph[:shapes] || {}
      inits = graph[:initializers] || {}
      (graph[:nodes] || []).each_with_index.map do |node, idx|
        res = evaluate_node(node, shapes: shapes, initializers: inits)
        res.merge(index: idx, name: node[:name] || "#{node[:op_type]}[#{idx}]", op_type: node[:op_type])
      end
    end

    # --- 3 Exact Voyager Legalization Rules (from scripts/axelera/legalize.py) ---

    def unique_name(graph, stem)
      taken = {}
      (graph[:initializers] || {}).each_key { |k| taken[k] = true }
      (graph[:nodes] || []).each do |n|
        taken[n[:name]] = true if n[:name]
        (n[:outputs] || []).each { |o| taken[o] = true }
      end
      cand = stem
      k = 0
      while taken[cand]
        k += 1
        cand = "#{stem}_#{k}"
      end
      cand
    end

    def explicit_auto_pad!(graph)
      shapes = graph[:shapes] || {}
      inits = graph[:initializers] || {}
      changed = 0
      (graph[:nodes] || []).each do |node|
        next unless %w[Conv AveragePool MaxPool].include?(node[:op_type])

        attrs = node[:attrs] || {}
        auto_pad = attr_get(attrs, :auto_pad, "NOTSET").to_s
        next if auto_pad == "NOTSET"

        kernel = attr_get(attrs, :kernel_shape)
        if kernel.nil? && node[:op_type] == "Conv" && (node[:inputs] || []).length > 1
          w_entry = inits[node[:inputs][1]]
          wsh = shapes[node[:inputs][1]] || (w_entry.is_a?(Hash) ? w_entry[:shape] : w_entry)
          kernel = wsh[2..] if wsh.is_a?(Array) && wsh.length > 2
        end
        xsh = shapes[node[:inputs][0]]
        next unless kernel && xsh && xsh.length == kernel.length + 2

        nd = kernel.length
        strides = attr_get(attrs, :strides, Array.new(nd, 1))
        dilations = attr_get(attrs, :dilations, Array.new(nd, 1))
        b, e = same_pads(auto_pad, xsh[2..], kernel, strides, dilations)
        set_attr!(node, :auto_pad, "NOTSET")
        set_attr!(node, :pads, b + e)
        changed += 1
      end
      changed
    end

    def gemm_transa_to_transpose!(graph)
      out = []
      changed = 0
      (graph[:nodes] || []).each do |node|
        if node[:op_type] != "Gemm" || attr_get(node[:attrs], :transA, 0).to_i == 0
          out << node
          next
        end
        stem = (node[:name] && !node[:name].empty?) ? node[:name] : node[:outputs][0]
        transposed = unique_name(graph, "#{stem}_A_T")
        out << {
          op_type: "Transpose",
          name: unique_name(graph, "#{stem}_transA"),
          inputs: [node[:inputs][0]],
          outputs: [transposed],
          attrs: { perm: [1, 0] }
        }
        node[:inputs][0] = transposed
        set_attr!(node, :transA, 0)
        out << node
        changed += 1
      end
      graph[:nodes] = out if changed > 0
      changed
    end

    def maxpool_rowmajor_when_indices_unused!(graph)
      changed = 0
      (graph[:nodes] || []).each do |node|
        next unless node[:op_type] == "MaxPool"
        next if attr_get(node[:attrs], :storage_order, 0).to_i == 0

        outs = node[:outputs] || []
        next if outs.length > 1 && outs[1] && !outs[1].empty?

        set_attr!(node, :storage_order, 0)
        changed += 1
      end
      changed
    end

    RULES = {
      "explicit_auto_pad"                    => :explicit_auto_pad!,
      "gemm_transA_to_transpose"             => :gemm_transa_to_transpose!,
      "maxpool_rowmajor_when_indices_unused" => :maxpool_rowmajor_when_indices_unused!
    }.freeze

    def legalize!(graph, rules: nil)
      selected = rules ? rules.map(&:to_s) : RULES.keys
      selected.each_with_object({}) do |name, counts|
        m = RULES[name]
        raise ArgumentError, "unknown Voyager rule: #{name}" unless m

        counts[name] = send(m, graph)
      end
    end
  end
end
