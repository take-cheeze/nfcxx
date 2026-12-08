# frozen_string_literal: true

# Renesas RZ/V DRP-AI TVM (Apache TVM v0.8 Relay ONNX Frontend) Import Gate & Legalizer.
#
# Ported from onnx-simplifier `scripts/renesas/drp_ai_tvm_ops.py`,
# `scripts/renesas/tvm_v08_onnx_frontend_op_support_data.py`, and
# `scripts/renesas/legalize.py` into pure Ruby (CRuby 3.x stdlib only).

module UopGen
  module DrpAi
    # Exact 159 ONNX op_types in apache/tvm v0.8 `python/tvm/relay/frontend/onnx.py`
    # `_get_convert_map()`, pinned by `renesas-rz/rzv_drp-ai_tvm`.
    TVM_V08_ONNX_CONVERT_MAP_OPS = %w[
      ATen Abs Acos Acosh Adagrad Adam Add Affine And ArgMax ArgMin Asin Asinh
      Atan Atanh AveragePool BatchNormalization BitShift Cast Ceil Celu Clip
      Compress Concat Constant ConstantOfShape Conv ConvInteger ConvTranspose
      Cos Cosh CumSum DepthToSpace DequantizeLinear Div Dropout
      DynamicQuantizeLinear Einsum Elu Equal Erf Exp Expand EyeLike FC Flatten
      Floor GRU Gather GatherElements GatherND Gemm GlobalAveragePool
      GlobalLpPool GlobalMaxPool Greater GreaterOrEqual HardSigmoid Hardmax
      Identity If InstanceNormalization IsInf IsNaN LRN LSTM LeakyRelu Less
      LessOrEqual Log LogSoftmax Loop LpPool MatMul Max MaxPool MaxRoiPool
      MaxUnpool Mean Min Mod Momentum Mul Neg NegativeLogLikelihoodLoss
      NonMaxSuppression NonZero Not OneHot Or PRelu Pad ParametricSoftplus Pow
      QLinearAdd QLinearAveragePool QLinearConcat QLinearConv
      QLinearGlobalAveragePool QLinearLeakyRelu QLinearMatMul QLinearMul
      QLinearSigmoid QuantizeLinear RandomUniform Range Reciprocal ReduceL1
      ReduceL2 ReduceLogSum ReduceLogSumExp ReduceMax ReduceMean ReduceMin
      ReduceProd ReduceSum ReduceSumSquare Relu Reshape Resize ReverseSequence
      RoiAlign Round Scale ScaledTanh Scatter ScatterElements ScatterND Selu
      Shape Shrink Sigmoid Sign Sin Sinh Size Slice Softmax
      SoftmaxCrossEntropyLoss Softplus Softsign SpaceToDepth SpatialBN Split
      Sqrt Squeeze Sub Sum Tan Tanh ThresholdedRelu Tile TopK Transpose Unique
      Unsqueeze Upsample Where Xor
    ].freeze

    DRP_AI_TVM_IMPORTABLE_OPS = TVM_V08_ONNX_CONVERT_MAP_OPS

    IMPORTABLE_SET = DRP_AI_TVM_IMPORTABLE_OPS.each_with_object({}) { |op, h| h[op] = true }.freeze

    module_function

    def importable?(op_type)
      IMPORTABLE_SET.key?(op_type.to_s)
    end

    # Whole-graph importability check: TVM v0.8 raises OpNotImplemented if ANY node is absent.
    def unimportable_nodes(graph)
      (graph[:nodes] || []).each_with_index.each_with_object([]) do |(node, idx), acc|
        op = node[:op_type].to_s
        next if IMPORTABLE_SET[op]

        acc << { index: idx, name: node[:name] || "#{op}[#{idx}]", op_type: op }
      end
    end

    def check_importable(graph)
      bad = unimportable_nodes(graph)
      {
        importable: bad.empty?,
        unimportable_nodes: bad,
        unimportable_ops: bad.map { |b| b[:op_type] }.uniq.sort
      }
    end

    def attr_get(attrs, key, default = nil)
      return default unless attrs

      return attrs[key.to_sym] if attrs.key?(key.to_sym)
      return attrs[key.to_s] if attrs.key?(key.to_s)

      default
    end

    def unique_name(graph, stem, reserved)
      taken = reserved.dup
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
      reserved[cand] = true
      cand
    end

    # Decompose an unimportable op into TVM-v0.8-importable ONNX primitives.
    # Returns Array<Hash> of replacement nodes, or nil if unsupported/incomplete.
    def decompose_node(graph, node, reserved)
      op = node[:op_type].to_s
      inps = node[:inputs] || []
      outs = node[:outputs] || []
      attrs = node[:attrs] || {}
      inits = (graph[:initializers] ||= {})

      case op
      when "HardSwish"
        # HardSwish(x) = x * HardSigmoid(x, alpha=1/6, beta=0.5)
        x = inps[0]
        y = outs[0]
        hs = unique_name(graph, "hardswish_hs", reserved)
        [
          { op_type: "HardSigmoid", name: unique_name(graph, "hardswish_hsig", reserved),
            inputs: [x], outputs: [hs], attrs: { alpha: 1.0 / 6.0, beta: 0.5 } },
          { op_type: "Mul", name: unique_name(graph, "hardswish_mul", reserved),
            inputs: [x, hs], outputs: [y], attrs: {} }
        ]
      when "Mish"
        # Mish(x) = x * Tanh(Softplus(x))
        x = inps[0]
        y = outs[0]
        sp = unique_name(graph, "mish_sp", reserved)
        th = unique_name(graph, "mish_tanh", reserved)
        [
          { op_type: "Softplus", name: unique_name(graph, "mish_softplus", reserved),
            inputs: [x], outputs: [sp], attrs: {} },
          { op_type: "Tanh", name: unique_name(graph, "mish_tanh_n", reserved),
            inputs: [sp], outputs: [th], attrs: {} },
          { op_type: "Mul", name: unique_name(graph, "mish_mul", reserved),
            inputs: [x, th], outputs: [y], attrs: {} }
        ]
      when "Gelu"
        # Exact Gelu(x) = 0.5 * x * (1 + Erf(x / sqrt(2)))
        return nil unless attr_get(attrs, :approximate, "none").to_s == "none"

        x = inps[0]
        y = outs[0]
        c_s2 = unique_name(graph, "gelu_sqrt2", reserved)
        c_1  = unique_name(graph, "gelu_one", reserved)
        c_h  = unique_name(graph, "gelu_half", reserved)
        inits[c_s2] = { shape: [], value: Math.sqrt(2.0) }
        inits[c_1]  = { shape: [], value: 1.0 }
        inits[c_h]  = { shape: [], value: 0.5 }
        t0 = unique_name(graph, "gelu_div", reserved)
        t1 = unique_name(graph, "gelu_erf", reserved)
        t2 = unique_name(graph, "gelu_add", reserved)
        t3 = unique_name(graph, "gelu_mul1", reserved)
        [
          { op_type: "Div", name: unique_name(graph, "gelu_div_n", reserved), inputs: [x, c_s2], outputs: [t0], attrs: {} },
          { op_type: "Erf", name: unique_name(graph, "gelu_erf_n", reserved), inputs: [t0], outputs: [t1], attrs: {} },
          { op_type: "Add", name: unique_name(graph, "gelu_add_n", reserved), inputs: [t1, c_1], outputs: [t2], attrs: {} },
          { op_type: "Mul", name: unique_name(graph, "gelu_mul1_n", reserved), inputs: [x, t2], outputs: [t3], attrs: {} },
          { op_type: "Mul", name: unique_name(graph, "gelu_mul2_n", reserved), inputs: [t3, c_h], outputs: [y], attrs: {} }
        ]
      when "LayerNormalization"
        # LayerNormalization(x, scale, [bias], axis=-1, epsilon=1e-5) -> ReduceMean/Sub/Pow/ReduceMean/Add/Sqrt/Div/Mul/[Add]
        x = inps[0]
        scale = inps[1]
        bias = inps[2]
        y = outs[0]
        axis = attr_get(attrs, :axis, -1).to_i
        eps = attr_get(attrs, :epsilon, 1e-5).to_f
        return nil if axis != -1 # multi-axis normalization requires static rank to enumerate axes

        c_two = unique_name(graph, "ln_two", reserved)
        c_eps = unique_name(graph, "ln_eps", reserved)
        inits[c_two] = { shape: [], value: 2.0 }
        inits[c_eps] = { shape: [], value: eps }

        t_mean = unique_name(graph, "ln_mean", reserved)
        t_cent = unique_name(graph, "ln_cent", reserved)
        t_sq   = unique_name(graph, "ln_sq", reserved)
        t_var  = unique_name(graph, "ln_var", reserved)
        t_veps = unique_name(graph, "ln_veps", reserved)
        t_std  = unique_name(graph, "ln_std", reserved)
        t_norm = unique_name(graph, "ln_norm", reserved)
        has_bias = !bias.nil? && !bias.empty?
        t_scaled = has_bias ? unique_name(graph, "ln_scaled", reserved) : y

        rep = [
          { op_type: "ReduceMean", name: unique_name(graph, "ln_m1", reserved), inputs: [x], outputs: [t_mean], attrs: { axes: [-1], keepdims: 1 } },
          { op_type: "Sub", name: unique_name(graph, "ln_sub", reserved), inputs: [x, t_mean], outputs: [t_cent], attrs: {} },
          { op_type: "Pow", name: unique_name(graph, "ln_pow", reserved), inputs: [t_cent, c_two], outputs: [t_sq], attrs: {} },
          { op_type: "ReduceMean", name: unique_name(graph, "ln_m2", reserved), inputs: [t_sq], outputs: [t_var], attrs: { axes: [-1], keepdims: 1 } },
          { op_type: "Add", name: unique_name(graph, "ln_add_eps", reserved), inputs: [t_var, c_eps], outputs: [t_veps], attrs: {} },
          { op_type: "Sqrt", name: unique_name(graph, "ln_sqrt", reserved), inputs: [t_veps], outputs: [t_std], attrs: {} },
          { op_type: "Div", name: unique_name(graph, "ln_div", reserved), inputs: [t_cent, t_std], outputs: [t_norm], attrs: {} },
          { op_type: "Mul", name: unique_name(graph, "ln_mul", reserved), inputs: [t_norm, scale], outputs: [t_scaled], attrs: {} }
        ]
        if has_bias
          rep << { op_type: "Add", name: unique_name(graph, "ln_bias_add", reserved), inputs: [t_scaled, bias], outputs: [y], attrs: {} }
        end
        rep
      else
        nil
      end
    end

    # Replace unimportable ops with TVM-v0.8-importable primitive decompositions (fails closed).
    def legalize_via_primitives!(graph, op_types: nil)
      reserved = {}
      out = []
      changed = 0
      (graph[:nodes] || []).each do |node|
        op = node[:op_type].to_s
        if IMPORTABLE_SET[op] || (!op_types.nil? && !op_types.include?(op))
          out << node
          next
        end
        rep = decompose_node(graph, node, reserved)
        if rep.nil? || !rep.all? { |n| IMPORTABLE_SET[n[:op_type].to_s] }
          out << node
          next
        end
        out.concat(rep)
        changed += 1
      end
      graph[:nodes] = out if changed > 0
      changed
    end

    def hardswish_to_primitives!(graph)
      legalize_via_primitives!(graph, op_types: ["HardSwish"])
    end

    def mish_to_primitives!(graph)
      legalize_via_primitives!(graph, op_types: ["Mish"])
    end

    def layer_normalization_to_primitives!(graph)
      legalize_via_primitives!(graph, op_types: ["LayerNormalization"])
    end

    def gelu_to_primitives!(graph)
      legalize_via_primitives!(graph, op_types: ["Gelu"])
    end

    RULES = {
      "legalize_via_primitives"           => :legalize_via_primitives!,
      "hardswish_to_primitives"           => :hardswish_to_primitives!,
      "mish_to_primitives"                => :mish_to_primitives!,
      "layer_normalization_to_primitives" => :layer_normalization_to_primitives!,
      "gelu_to_primitives"                => :gelu_to_primitives!
    }.freeze

    def legalize!(graph, rules: nil)
      selected = rules ? rules.map(&:to_s) : ["legalize_via_primitives"]
      selected.each_with_object({}) do |name, counts|
        m = RULES[name]
        raise ArgumentError, "unknown DRP-AI rule: #{name}" unless m

        counts[name] = send(m, graph)
      end
    end
  end
end
