# frozen_string_literal: true

# AMD XDNA2 (AIE2P / Strix Halo) Power-of-Two QDQ Quantization Planner,
# Unary LUT Builder, MatMul Tile Selector, and Static INT8 Conv-to-GEMM Lowering.
#
# Ported from onnx-simplifier `scripts/xdna/quantize_pow2_graph.py`,
# `scripts/xdna/conv_lowering.py`, and `scripts/xdna/xdna_backend.py` into pure Ruby
# (CRuby 3.x stdlib only, zero external dependencies).

module UopGen
  module XdnaPow2Conv
    UNARY_OPS = %w[
      HardSwish HardSigmoid Sigmoid Tanh Relu Clip Erf Softplus Gelu Mish LeakyRelu
    ].freeze

    MATMUL_TILE_HINTS = {
      "i8"      => [[64, 64, 64], [64, 32, 64], [64, 32, 32], [32, 32, 32]].freeze,
      "int8"    => [[64, 64, 64], [64, 32, 64], [64, 32, 32], [32, 32, 32]].freeze,
      "i16"     => [[64, 32, 32], [32, 32, 32]].freeze,
      "int16"   => [[64, 32, 32], [32, 32, 32]].freeze,
      "bf16"    => [[64, 32, 32], [32, 32, 32]].freeze,
      "float16" => [[64, 32, 32], [32, 32, 32]].freeze
    }.freeze

    DTYPE_ALIASES = {
      "int8" => "i8", "uint8" => "u8", "int16" => "i16", "int32" => "i32",
      "uint16" => "u16", "float16" => "f16", "float32" => "f32", "float64" => "f64",
      "char" => "i8", "signed char" => "i8", "uchar" => "u8", "unsigned char" => "u8",
      "short" => "i16", "int" => "i32", "long" => "i64",
      "half" => "f16", "float" => "f32", "double" => "f64"
    }.freeze

    ConvGemmPlan = Struct.new(
      :node_index,
      :node_name,
      :input_shape,
      :weight_shape,
      :output_shape,
      :stride,
      :dilation,
      :pads,
      :groups,
      :gemm_shape,
      :group_count,
      :has_bias,
      :fused_relu,
      :tile,
      :kernel,
      keyword_init: true
    ) do
      def output_elements
        output_shape.reduce(1, :*)
      end
    end

    module_function

    # --- Power-of-two quantization math ---

    def pow2_up(value)
      v = [value.to_f, 1e-12].max
      2.0**Math.log2(v).ceil
    end

    def scale_exponent(scale)
      Math.log2(scale.to_f).round
    end

    # Round-half-to-even (matches numpy.rint).
    def rint(val)
      f = val.to_f
      fl = f.floor
      frac = f - fl
      if frac > 0.5
        fl + 1
      elsif frac < 0.5
        fl
      else
        fl.even? ? fl : fl + 1
      end
    end

    def clamp_i8(v)
      return -128 if v < -128
      return 127 if v > 127

      v
    end

    # Power-of-two int8 weight and bias quantization matching quantize_pow2_graph.py.
    def quantize_weights_pow2(weights, bias, input_scale)
      w_absmax = weights.map { |v| v.to_f.abs }.max || 0.0
      b_absmax = bias.map { |v| v.to_f.abs }.max || 0.0
      w_scale = pow2_up(w_absmax / 127.0)
      b_scale = [pow2_up(b_absmax / 127.0), input_scale.to_f * w_scale].max
      wq = weights.map { |v| clamp_i8(rint(v.to_f / w_scale)) }
      bq = bias.map { |v| clamp_i8(rint(v.to_f / b_scale)) }
      {
        wq: wq,
        ws: w_scale,
        wz: 0,
        bq: bq,
        bs: b_scale,
        bz: 0,
        acc_scale: input_scale.to_f * w_scale
      }
    end

    # Right-shift for Conv accumulator (acc_scale = in_scale * w_scale -> out_scale).
    def conv_shift(in_scale, w_scale, out_scale)
      scale_exponent(out_scale) - scale_exponent(in_scale * w_scale)
    end

    # Scale exponents (ea, eb) for Add(a, b) -> out_scale.
    def add_exponents(a_scale, b_scale, out_scale)
      out_e = scale_exponent(out_scale)
      [scale_exponent(a_scale) - out_e, scale_exponent(b_scale) - out_e]
    end

    # Build a 256-entry uint8 LUT (zero_point = 128 on both input and output) for a unary op.
    def build_unary_lut(op_name, in_scale, out_scale, alpha: 0.01, min_val: nil, max_val: nil)
      (0...256).map do |b|
        x = (b - 128) * in_scale.to_f
        y =
          case op_name.to_s
          when "Sigmoid"
            1.0 / (1.0 + Math.exp(-x))
          when "SiLU", "Swish"
            x / (1.0 + Math.exp(-x))
          when "Tanh"
            Math.tanh(x)
          when "Relu"
            x > 0.0 ? x : 0.0
          when "Clip"
            v = x
            v = min_val.to_f if !min_val.nil? && v < min_val.to_f
            v = max_val.to_f if !max_val.nil? && v > max_val.to_f
            v
          when "HardSigmoid"
            [[x / 6.0 + 0.5, 0.0].max, 1.0].min
          when "HardSwish"
            x * [[x / 6.0 + 0.5, 0.0].max, 1.0].min
          when "LeakyRelu"
            x >= 0.0 ? x : alpha.to_f * x
          when "Softplus"
            x > 20.0 ? x : Math.log(1.0 + Math.exp(x))
          when "Mish"
            sp = x > 20.0 ? x : Math.log(1.0 + Math.exp(x))
            x * Math.tanh(sp)
          when "Gelu"
            0.5 * x * (1.0 + Math.erf(x / Math.sqrt(2.0)))
          when "Erf"
            Math.erf(x)
          else
            raise ArgumentError, "unsupported unary LUT op: #{op_name}"
          end
        clamp_i8(rint(y / out_scale.to_f)) + 128
      end
    end

    # Graph-level power-of-two QDQ insertion planner.
    #
    # Input graph format:
    #   nodes: Array of Hash { op_type:, name:, inputs: [...], outputs: [...], attrs: {} }
    #   absmax: Hash { tensor_name => Float }
    #   inputs: Array of graph input tensor names
    #   outputs: Array of graph output tensor names
    #   initializers: Hash { tensor_name => { shape: [...], ... } } (or Set/Array of names)
    #
    # Returns:
    #   {
    #     scales: { tensor => Float },          # power-of-two scale per quantized tensor
    #     quantized_ops: [...],                 # node names kept in quantized int8/u8 domain
    #     float_ops: [...],                     # node names left in float tail
    #     fused_silu: [[sig_name, mul_name]],   # Sigmoid+Mul pairs fused into 1 LUT
    #     fused_act: [[prod_name, act_name]],   # Conv/Add/BN + Relu/Clip pairs (raw_conv)
    #     channel_shuffles: [[r1, tr, r2]],     # Reshape->Transpose[0,2,1,3,4]->Reshape
    #     bn_lowered_to_dw_conv: [...]          # standalone BatchNorm lowered to 1x1 DW Conv
    #   }
    def quantize_graph_plan(nodes, absmax:, inputs:, outputs: [], initializers: {})
      init_set = initializers.is_a?(Hash) ? initializers.keys : initializers.to_a
      init_lookup = init_set.each_with_object({}) { |k, h| h[k] = true }

      consumers = Hash.new { |h, k| h[k] = [] }
      nodes.each do |node|
        (node[:inputs] || []).each { |inp| consumers[inp] << node if inp && !inp.empty? }
      end

      dq_of = {}
      scale_of = {}
      silu_sigmoid = {}
      raw_conv = {}
      skip = {}
      after_shuffle = {}

      quantized_ops = []
      float_ops = []
      fused_silu = []
      fused_act = []
      channel_shuffles = []
      bn_lowered = []

      qdq = lambda do |tensor, scale = nil|
        sc = scale.nil? ? pow2_up((absmax[tensor] || 1.0) / 127.0) : scale.to_f
        scale_of[tensor] = sc
        dq_of[tensor] = "#{tensor}_dq"
      end

      all_quantized = lambda do |node, indices = nil|
        inps = node[:inputs] || []
        idxs = indices || (0...inps.length).to_a
        names = idxs.map { |i| inps[i] }.select { |n| n && !n.empty? && !init_lookup[n] }
        !names.empty? && names.all? { |n| dq_of.key?(n) }
      end

      ensure_q = lambda do |name|
        if name && !name.empty? && !dq_of.key?(name) && !init_lookup[name] && absmax.key?(name)
          qdq.call(name)
        end
      end

      shuffle_of = lambda do |node|
        after = consumers[node[:outputs][0]]
        return nil unless after.length == 1 && after[0][:op_type] == "Transpose"

        perm = (after[0][:attrs] || {})[:perm] || (after[0][:attrs] || {})["perm"]
        return nil unless perm == [0, 2, 1, 3, 4]

        last = consumers[after[0][:outputs][0]]
        (last.length == 1 && last[0][:op_type] == "Reshape") ? [after[0], last[0]] : nil
      end

      qdq.call(inputs[0], 2.0**-7) unless inputs.empty?

      nodes.each do |node|
        op = node[:op_type]
        name = node[:name]
        inps = node[:inputs] || []
        outs = node[:outputs] || []

        next if skip[name]

        if after_shuffle.key?(name)
          qdq.call(outs[0], after_shuffle[name])
          quantized_ops << name
          next
        end

        if %w[Conv ConvTranspose].include?(op) && !dq_of.key?(inps[0])
          ensure_q.call(inps[0])
        elsif %w[Add Concat].include?(op) && inps.any? { |i| i && dq_of.key?(i) }
          inps.each { |i| ensure_q.call(i) }
        end

        if op == "Constant"
          next
        elsif op == "Identity" && init_lookup[inps[0]]
          init_lookup[outs[0]] = true
          next
        elsif op == "Identity" && dq_of.key?(inps[0])
          dq_of[outs[0]] = dq_of[inps[0]]
          scale_of[outs[0]] = scale_of[inps[0]]
          quantized_ops << name
        elsif op == "ConvTranspose" && dq_of.key?(inps[0])
          qdq.call(outs[0])
          quantized_ops << name
        elsif op == "Conv" && dq_of.key?(inps[0])
          quantized_ops << name
          after = consumers[outs[0]]
          if after.length == 1 && %w[Relu Clip].include?(after[0][:op_type])
            raw_conv[outs[0]] = name
          else
            qdq.call(outs[0])
          end
        elsif %w[Relu Clip].include?(op) && raw_conv.key?(inps[0])
          fused_act << [raw_conv[inps[0]], name]
          qdq.call(outs[0])
          quantized_ops << name
        elsif op == "Sigmoid" && dq_of.key?(inps[0]) &&
              consumers[outs[0]].length == 1 &&
              consumers[outs[0]][0][:op_type] == "Mul" &&
              (consumers[outs[0]][0][:inputs] || []).include?(inps[0])
          silu_sigmoid[outs[0]] = name
          quantized_ops << name
        elsif op == "Mul" && inps.any? { |i| silu_sigmoid.key?(i) }
          sig_in = inps.find { |i| silu_sigmoid.key?(i) }
          fused_silu << [silu_sigmoid[sig_in], name]
          qdq.call(outs[0])
          quantized_ops << name
        elsif op == "Mul" && all_quantized.call(node)
          qdq.call(outs[0])
          quantized_ops << name
        elsif UNARY_OPS.include?(op) && dq_of.key?(inps[0])
          qdq.call(outs[0])
          quantized_ops << name
        elsif op == "Add" && all_quantized.call(node)
          quantized_ops << name
          after = consumers[outs[0]]
          if after.length == 1 && %w[Relu Clip].include?(after[0][:op_type])
            raw_conv[outs[0]] = name
          else
            qdq.call(outs[0])
          end
        elsif op == "Concat" && all_quantized.call(node)
          qdq.call(outs[0])
          quantized_ops << name
        elsif %w[Slice Resize].include?(op) && all_quantized.call(node, [0])
          qdq.call(outs[0])
          quantized_ops << name
        elsif op == "Split" && all_quantized.call(node, [0])
          outs.each { |o| qdq.call(o) }
          quantized_ops << name
        elsif op == "Reshape" && dq_of.key?(inps[0]) && !(shuf = shuffle_of.call(node)).nil?
          tr, back = shuf
          skip[tr[:name]] = true
          after_shuffle[back[:name]] = scale_of[inps[0]]
          channel_shuffles << [name, tr[:name], back[:name]]
          quantized_ops << name << tr[:name]
        elsif op == "BatchNormalization" && dq_of.key?(inps[0]) && init_lookup[inps[1]]
          bn_lowered << name
          quantized_ops << name
          after = consumers[outs[0]]
          if after.length == 1 && %w[Relu Clip].include?(after[0][:op_type])
            raw_conv[outs[0]] = name
          else
            qdq.call(outs[0])
          end
        elsif op == "Gemm" && dq_of.key?(inps[0]) && init_lookup[inps[1]]
          qdq.call(outs[0])
          quantized_ops << name
        elsif op == "Flatten" && dq_of.key?(inps[0])
          qdq.call(outs[0], scale_of[inps[0]])
          quantized_ops << name
        elsif op == "ReduceMean" && dq_of.key?(inps[0])
          qdq.call(outs[0])
          quantized_ops << name
        elsif %w[MaxPool AveragePool GlobalAveragePool].include?(op) && dq_of.key?(inps[0])
          qdq.call(outs[0], op == "MaxPool" ? scale_of[inps[0]] : nil)
          quantized_ops << name
        else
          float_ops << name
        end
      end

      {
        scales: scale_of,
        quantized_ops: quantized_ops,
        float_ops: float_ops,
        fused_silu: fused_silu,
        fused_act: fused_act,
        channel_shuffles: channel_shuffles,
        bn_lowered_to_dw_conv: bn_lowered,
        outputs_quantized: outputs.select { |o| dq_of.key?(o) }
      }
    end

    # --- MatMul tile selection & Conv-to-GEMM lowering ---

    def normalize_dtype(dtype)
      s = dtype.to_s.downcase.sub(/\Anumpy\./, "")
      DTYPE_ALIASES.fetch(s, s)
    end

    def select_matmul_tile(dtype, m, k, n, columns: 8, profile: nil)
      if [m, k, n, columns].min <= 0
        raise ArgumentError, "GEMM dimensions and columns must be positive"
      end

      dt = dtype.to_s.downcase
      candidates = MATMUL_TILE_HINTS.fetch(dt, MATMUL_TILE_HINTS["i16"]).dup
      if profile
        key = "#{dt}:#{m}x#{k}x#{n}:c#{columns}"
        measured = profile[key]
        if measured.is_a?(Array) && measured.length == 3
          cand = measured.map(&:to_i)
          candidates = [cand] + candidates.reject { |t| t == cand }
        end
      end

      candidates.each do |tm, tk, tn|
        if (m % (tm * 4) == 0) && (k % tk == 0) && (n % (tn * columns) == 0)
          return [tm, tk, tn]
        end
      end
      [32, 32, 32]
    end

    def matmul_kernel_key(dtype, m, k, n, columns: 8, profile: nil, output_dtype: nil)
      tm, tk, tn = select_matmul_tile(dtype, m, k, n, columns: columns, profile: profile)
      norm = normalize_dtype(dtype)
      out_dt = normalize_dtype(output_dtype || dtype)
      suffix = out_dt == norm ? "" : "_o#{out_dt}"
      "matmul_#{norm}#{suffix}_m#{tm}k#{tk}n#{tn}_c#{columns}"
    end

    def attr_get(attrs, key, default = nil)
      return default unless attrs

      return attrs[key.to_sym] if attrs.key?(key.to_sym)
      return attrs[key.to_s] if attrs.key?(key.to_s)

      default
    end

    def specialize_shape(dims)
      return nil unless dims.is_a?(Array) && !dims.empty?

      dims.each_with_index.map do |d, axis|
        v = d.to_i
        return nil if v < 0
        if v == 0
          return nil unless axis == 0
          1
        else
          v
        end
      end
    end

    # Propagate static shapes through QuantizeLinear/DequantizeLinear and Conv nodes.
    def propagate_shapes(nodes, shapes: {}, initializers: {})
      result = {}
      shapes.each do |k, v|
        s = specialize_shape(v)
        result[k] = s if s
      end
      initializers.each do |k, v|
        next if result.key?(k)

        dims = v.is_a?(Hash) ? (v[:shape] || v["shape"]) : v
        result[k] = dims.map(&:to_i) if dims.is_a?(Array)
      end

      (nodes.length + 1).times do
        changed = false
        nodes.each do |node|
          op = node[:op_type]
          inps = node[:inputs] || []
          outs = node[:outputs] || []
          next if inps.empty? || outs.empty?

          if %w[QuantizeLinear DequantizeLinear].include?(op)
            sh = result[inps[0]]
            if sh
              outs.each do |o|
                if result[o] != sh
                  result[o] = sh
                  changed = true
                end
              end
            end
          elsif op == "Conv" && inps.length >= 2
            ish = result[inps[0]]
            wsh = result[inps[1]]
            next unless ish && wsh && ish.length == 4 && wsh.length == 4

            attrs = node[:attrs] || {}
            stride = attr_get(attrs, :strides, [1, 1])
            dilation = attr_get(attrs, :dilations, [1, 1])
            pads = attr_get(attrs, :pads, [0, 0, 0, 0])
            next unless stride.length == 2 && dilation.length == 2 && pads.length == 4

            oh = (ish[2] + pads[0] + pads[2] - dilation[0] * (wsh[2] - 1) - 1) / stride[0] + 1
            ow = (ish[3] + pads[1] + pads[3] - dilation[1] * (wsh[3] - 1) - 1) / stride[1] + 1
            osh = [ish[0], wsh[0], oh, ow]
            if result[outs[0]] != osh
              result[outs[0]] = osh
              changed = true
            end
          end
        end
        break unless changed
      end

      result
    end

    def next_semantic(index, nodes, consumers)
      frontier = (nodes[index][:outputs] || []).dup
      seen = {}
      result = []
      until frontier.empty?
        val = frontier.pop
        next if seen[val]

        seen[val] = true
        (consumers[val] || []).each do |c_idx|
          consumer = nodes[c_idx]
          if %w[QuantizeLinear DequantizeLinear].include?(consumer[:op_type])
            frontier.concat(consumer[:outputs] || [])
          else
            result << c_idx unless result.include?(c_idx)
          end
        end
      end
      result
    end

    # Lower one static NCHW Conv node to grouped im2col GEMM metadata.
    def plan_conv_gemm(graph, node_index, dtype: "i8", columns: 8, profile: nil, optimize_small_m: false)
      nodes = graph[:nodes] || []
      node = nodes[node_index]
      raise ArgumentError, "node_index must refer to an ONNX Conv node" unless node && node[:op_type] == "Conv"

      shapes = propagate_shapes(
        nodes,
        shapes: graph[:shapes] || {},
        initializers: graph[:initializers] || {}
      )
      inps = node[:inputs] || []
      outs = node[:outputs] || []
      ish = shapes[inps[0]]
      wsh = shapes[inps[1]]
      osh = shapes[outs[0]]
      unless ish && wsh && osh
        raise ArgumentError, "Conv #{node_index} requires static input, weight, and output shapes"
      end
      unless ish.length == 4 && wsh.length == 4 && osh.length == 4
        raise ArgumentError, "XDNA Conv lowering currently requires rank-4 NCHW tensors"
      end

      attrs = node[:attrs] || {}
      stride = attr_get(attrs, :strides, [1, 1]).map(&:to_i)
      dilation = attr_get(attrs, :dilations, [1, 1]).map(&:to_i)
      groups = attr_get(attrs, :group, 1).to_i
      auto_pad = attr_get(attrs, :auto_pad, "NOTSET").to_s
      unless %w[NOTSET VALID].include?(auto_pad)
        raise ArgumentError, "Conv auto_pad #{auto_pad.inspect} needs explicit padding before lowering"
      end

      pads = attr_get(attrs, :pads, [0, 0, 0, 0]).map(&:to_i)
      raise ArgumentError, "Conv pads must contain four values" unless pads.length == 4

      if groups <= 0 || (wsh[0] % groups != 0) || (ish[1] % groups != 0)
        raise ArgumentError, "Conv groups are incompatible with channel dimensions"
      end
      if wsh[1] * groups != ish[1]
        raise ArgumentError, "Conv weight channels do not match grouped input channels"
      end

      m = ish[0] * osh[2] * osh[3]
      k = wsh[1] * wsh[2] * wsh[3]
      n = wsh[0] / groups
      tile = select_matmul_tile(dtype, m, k, n, columns: columns, profile: profile)
      tile = [16, tile[1], tile[2]] if optimize_small_m && m <= 64

      consumers = Hash.new { |h, key| h[key] = [] }
      nodes.each_with_index do |cand, idx|
        (cand[:inputs] || []).each { |v| consumers[v] << idx if v && !v.empty? }
      end
      following = next_semantic(node_index, nodes, consumers)
      graph_outputs = (graph[:outputs] || []).each_with_object({}) { |o, h| h[o] = true }
      public_out = outs.any? { |o| graph_outputs[o] }
      fused_relu = !public_out && following.length == 1 && nodes[following[0]][:op_type] == "Relu"
      kernel = fused_relu ? "conv_im2col_gemm_int8_relu" : "conv_im2col_gemm_int8"

      ConvGemmPlan.new(
        node_index: node_index,
        node_name: (node[:name] && !node[:name].empty?) ? node[:name] : "Conv_#{node_index}",
        input_shape: ish,
        weight_shape: wsh,
        output_shape: osh,
        stride: stride,
        dilation: dilation,
        pads: pads,
        groups: groups,
        gemm_shape: [m, k, n],
        group_count: groups,
        has_bias: inps.length >= 3 && !inps[2].nil? && !inps[2].empty?,
        fused_relu: fused_relu,
        tile: tile,
        kernel: kernel
      )
    end

    def plan_all_convs(graph, **kwargs)
      nodes = graph[:nodes] || []
      nodes.each_index.select { |i| nodes[i][:op_type] == "Conv" }.map do |i|
        plan_conv_gemm(graph, i, **kwargs)
      end
    end
  end
end
