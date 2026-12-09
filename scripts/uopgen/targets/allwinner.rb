# frozen_string_literal: true

# Allwinner A733 / T527 / V853 (VeriSilicon Acuity / Vivante VIP9000 NPU)
# Operator-Support Table, FP16-Safe Transformer Graph Rewriter, NBG Compile Config,
# and Acuity Quantization Simulator.
#
# Ported from onnx-simplifier `scripts/allwinner/{npu_rewrite.py,compile_nbg.py,transformer_accuracy/quantsim.py}`
# into pure Ruby (CRuby 3.x stdlib only, zero external dependencies).

module UopGen
  module Allwinner
    # ONNX operators in Allwinner's NPU operator-support list v1.5 (A733 chapter).
    DOCUMENTED_ONNX_OPS = %w[
      Abs Acos Acosh Add And ArgMax ArgMin Asin Asinh Atan Atanh AveragePool
      BatchNormalization BitwiseAnd BitwiseOr BitwiseXor Cast CastLike Ceil Celu
      CenterCropPad Clip Col2Im Concat ConstantOfShape Conv ConvTranspose Cos
      Cumsum Elu Equal Erf Exp Expand Flatten Floor Gather GatherElements
      GatherND Gemm GlobalAveragePool GlobalMaxPool Greater GreaterOrEqual
      GridSample GroupNormalization GRU HammingWindow HannWindow HardSigmoid
      HardSwish InstanceNormalization LeakyRelu Less LessOrEqual Log Logsoftmax
      LRN LSTM MatMul Max MaxPool MaxRoiPool Mean MeanVarianceNormalization Min
      Mish Mod Mul Neg NonZero OneHot Or Pad Pow Prelu QLinearConv QLinearMatMul
      QuantizeLinear Range Reciprocal ReduceL1 ReduceL2 ReduceLogSum
      ReduceLogSumExp ReduceMax ReduceMean ReduceMin ReduceProd ReduceSum
      ReduceSumSquare Relu Reshape Resize ReverseSequence Round ScatterElements
      ScatterND Selu Shape Sigmoid Sign Silu Sin Size Slice Softmax Softplus
      Softsign SpaceToDepth Split Sqrt Squeeze STFT Sub Sum Tan Tanh Tile TopK
      Transpose Unsqueeze Upsample Where Xor
    ].freeze

    DOCUMENTED_SET = DOCUMENTED_ONNX_OPS.each_with_object({}) { |op, h| h[op] = true }.freeze

    NORM_FLOOR = 2.0**-14
    SIZE_LIMIT = 8191
    SIZE_LIMITED_OPS = %w[Softmax MatMul Gemm].freeze
    FLOAT_DTYPES = %w[FLOAT FLOAT16 DOUBLE BFLOAT16].freeze

    PLATFORM_OPTIMIZE = {
      "v853"  => "VIP9000PICO_PID0XEE",
      "v85x"  => "VIP9000PICO_PID0XEE",
      "r853"  => "VIP9000PICO_PID0XEE",
      "t527"  => "VIP9000NANOSI_PLUS_PID0X10000016",
      "mr527" => "VIP9000NANOSI_PLUS_PID0X10000016",
      "a733"  => "VIP9000NANODI_PLUS_PID0X1000003B",
      "t736"  => "VIP9000NANODI_PLUS_PID0X1000003B",
      "t536"  => "VIP9000NANODI_PLUS_PID0X1000003B",
      "mr536" => "VIP9000NANODI_PLUS_PID0X1000003B"
    }.freeze

    QUANT_SCHEMES = {
      "uint8" => %w[asymmetric_affine uint8].freeze,
      "pcq"   => %w[perchannel_symmetric_affine int8].freeze,
      "int16" => %w[dynamic_fixed_point int16].freeze,
      "bf16"  => %w[qbfloat16 qbfloat16].freeze
    }.freeze

    module_function

    def attr_get(attrs, key, default = nil)
      return default unless attrs

      return attrs[key.to_sym] if attrs.key?(key.to_sym)
      return attrs[key.to_s] if attrs.key?(key.to_s)

      default
    end

    def op_histogram(graph)
      counts = Hash.new(0)
      (graph[:nodes] || []).each { |n| counts[n[:op_type].to_s] += 1 }
      counts
    end

    def undocumented(graph)
      op_histogram(graph).reject { |op, _| DOCUMENTED_SET[op] }
    end

    def large_dims(graph, limit: SIZE_LIMIT)
      shapes = (graph[:shapes] || {}).dup
      (graph[:initializers] || {}).each do |k, v|
        sh = v.is_a?(Hash) ? v[:shape] : nil
        shapes[k] ||= sh if sh
      end
      found = []
      (graph[:nodes] || []).each do |n|
        op = n[:op_type].to_s
        next unless SIZE_LIMITED_OPS.include?(op)

        ((n[:inputs] || []) + (n[:outputs] || [])).each do |t|
          next if t.nil? || t.empty?

          sh = shapes[t]
          if sh && sh.any? { |d| d.to_i > limit }
            found << [n[:name] || (n[:outputs] || [])[0], op, t, sh]
          end
        end
      end
      found
    end

    # --- FP16-safe Acuity Transformer Rewriter (from npu_rewrite.py) ---

    class Rewriter
      attr_reader :stats

      def initialize(graph, norm_scaling: "max")
        unless %w[max none].include?(norm_scaling.to_s)
          raise ArgumentError, "norm_scaling must be 'max' or 'none', not #{norm_scaling.inspect}"
        end

        @norm_scaling = norm_scaling.to_s
        @graph = graph
        @opset = (graph[:opset] || 13).to_i
        @dtypes = (graph[:dtypes] || {}).dup
        @inits = (graph[:initializers] ||= {})
        @inits.each { |k, v| @dtypes[k] ||= v[:dtype] if v.is_a?(Hash) && v[:dtype] }
        @counter = 0
        @new_nodes = []
        @stats = Hash.new(0)
      end

      def next_name(base, tag)
        @counter += 1
        "#{base}__#{tag}#{@counter}"
      end

      def const(base, tag, value, dtype: "FLOAT")
        nm = next_name(base, tag)
        sh = value.is_a?(Array) ? [value.length] : []
        @inits[nm] = { shape: sh, value: value, dtype: dtype }
        @dtypes[nm] = dtype
        nm
      end

      def emit(op, inputs, base, tag, out: nil, attrs: {})
        out_name = out || next_name(base, tag)
        @new_nodes << {
          op_type: op,
          name: "#{out_name}_n",
          inputs: inputs,
          outputs: [out_name],
          attrs: attrs
        }
        out_name
      end

      def reduce(op, x, axes, base, tag)
        if @opset >= 18
          ax = const(base, "#{tag}ax", axes, dtype: "INT64")
          emit(op, [x, ax], base, tag, attrs: { keepdims: 1 })
        else
          emit(op, [x], base, tag, attrs: { keepdims: 1, axes: axes.dup })
        end
      end

      def reduce_mean(x, axes, base, tag)
        reduce("ReduceMean", x, axes, base, tag)
      end

      # d / sqrt(mean(d^2) + eps) without forming full-scale d^2 (prevents fp16 overflow > 65504).
      def normalize(d, axes, eps, dtype, base, out: nil)
        if @norm_scaling == "none"
          sq = emit("Mul", [d, d], base, "sq")
          veps = emit("Add", [reduce_mean(sq, axes, base, "var"), const(base, "eps", eps, dtype: dtype)], base, "veps")
          inv = emit("Reciprocal", [emit("Sqrt", [veps], base, "std")], base, "inv")
          return emit("Mul", [d, inv], base, "n", out: out)
        end

        mx = reduce("ReduceMax", emit("Abs", [d], base, "ad"), axes, base, "mx")
        rm = emit("Reciprocal", [emit("Max", [mx, const(base, "fl", NORM_FLOOR, dtype: dtype)], base, "mxs")], base, "rm")
        ds = emit("Mul", [d, rm], base, "ds")
        var = reduce_mean(emit("Mul", [ds, ds], base, "sq"), axes, base, "var")
        eps_s = emit("Mul", [emit("Mul", [rm, rm], base, "rr"), const(base, "eps", eps, dtype: dtype)], base, "epss")
        veps = emit("Add", [var, eps_s], base, "veps")
        inv = emit("Reciprocal", [emit("Sqrt", [veps], base, "std")], base, "inv")
        emit("Mul", [ds, inv], base, "n", out: out)
      end

      def rewrite_layer_norm(node)
        inps = node[:inputs] || []
        x = inps[0]
        scale = inps[1]
        bias = (inps.length > 2 && inps[2] && !inps[2].empty?) ? inps[2] : nil
        attrs = node[:attrs] || {}
        axis = Allwinner.attr_get(attrs, :axis, -1).to_i
        eps = Allwinner.attr_get(attrs, :epsilon, 1e-5).to_f
        raise ArgumentError, "LayerNormalization positive axis #{axis} needs static rank" if axis >= 0

        dtype = @dtypes.fetch(x, "FLOAT")
        base = (node[:name] && !node[:name].empty?) ? node[:name] : node[:outputs][0]
        axes = (axis...0).to_a
        mean = reduce_mean(x, axes, base, "mean")
        d = emit("Sub", [x, mean], base, "d")
        normed = normalize(d, axes, eps, dtype, base)
        if bias
          scaled = emit("Mul", [normed, scale], base, "scaled")
          @new_nodes << {
            op_type: "Add", name: "#{base}_bias", inputs: [scaled, bias], outputs: [node[:outputs][0]], attrs: {}
          }
        else
          emit("Mul", [normed, scale], base, "scaled", out: node[:outputs][0])
        end
        @stats["LayerNormalization"] += 1
      end

      def rewrite_gelu(node)
        x = node[:inputs][0]
        approx = Allwinner.attr_get(node[:attrs], :approximate, "none").to_s
        dtype = @dtypes.fetch(x, "FLOAT")
        base = (node[:name] && !node[:name].empty?) ? node[:name] : node[:outputs][0]

        t =
          if approx == "tanh"
            x2 = emit("Mul", [x, x], base, "x2")
            x3 = emit("Mul", [x2, x], base, "x3")
            kx3 = emit("Mul", [x3, const(base, "k", 0.044715, dtype: dtype)], base, "kx3")
            inner = emit("Add", [x, kx3], base, "inner")
            arg = emit("Mul", [inner, const(base, "s", Math.sqrt(2.0 / Math::PI), dtype: dtype)], base, "arg")
            emit("Tanh", [arg], base, "t")
          else
            arg = emit("Mul", [x, const(base, "r", 1.0 / Math.sqrt(2.0), dtype: dtype)], base, "arg")
            emit("Erf", [arg], base, "t")
          end

        one_plus = emit("Add", [t, const(base, "one", 1.0, dtype: dtype)], base, "onep")
        half_x = emit("Mul", [x, const(base, "half", 0.5, dtype: dtype)], base, "hx")
        @new_nodes << {
          op_type: "Mul", name: "#{base}_out", inputs: [half_x, one_plus], outputs: [node[:outputs][0]], attrs: {}
        }
        @stats["Gelu"] += 1
      end

      def rewrite_div(node)
        a, b = node[:inputs]
        dtype = @dtypes.fetch(a, @dtypes.fetch(b, "FLOAT"))
        unless FLOAT_DTYPES.include?(dtype.to_s.upcase)
          @new_nodes << node
          return
        end

        base = (node[:name] && !node[:name].empty?) ? node[:name] : node[:outputs][0]
        if @inits.key?(b)
          entry = @inits[b]
          val = entry.is_a?(Hash) ? entry[:value] : entry
          arr = val.is_a?(Array) ? val : [val]
          if arr.all? { |v| v.is_a?(Numeric) && v.to_f != 0.0 }
            inv_val = val.is_a?(Array) ? arr.map { |v| 1.0 / v.to_f } : (1.0 / arr[0].to_f)
            rb = const(base, "rcp", inv_val, dtype: dtype)
            @new_nodes << {
              op_type: "Mul", name: "#{base}_mul", inputs: [a, rb], outputs: [node[:outputs][0]], attrs: {}
            }
            @stats["Div(const)"] += 1
            return
          end
        end

        rcp = emit("Reciprocal", [b], base, "rcp")
        @new_nodes << {
          op_type: "Mul", name: "#{base}_mul", inputs: [a, rcp], outputs: [node[:outputs][0]], attrs: {}
        }
        @stats["Div"] += 1
      end

      def scalar_const(name)
        entry = @inits[name]
        return nil unless entry

        v = entry.is_a?(Hash) ? entry[:value] : entry
        return v[0].to_f if v.is_a?(Array) && v.length == 1 && v[0].is_a?(Numeric)
        return v.to_f if v.is_a?(Numeric)

        nil
      end

      def find_rms_norms
        nodes = @graph[:nodes] || []
        consumers = Hash.new { |h, k| h[k] = [] }
        nodes.each_with_index do |n, idx|
          (n[:inputs] || []).each { |t| consumers[t] << idx if t && !t.empty? }
        end
        outputs = (@graph[:outputs] || []).each_with_object({}) { |o, h| h[o] = true }

        sole = lambda do |tensor, *ops|
          idxs = consumers[tensor]
          return nil unless idxs.length == 1 && !outputs[tensor]

          ops.include?(nodes[idxs[0]][:op_type]) ? idxs[0] : nil
        end

        matches = {}
        nodes.each_with_index do |pw, i|
          next unless pw[:op_type] == "Pow" && ["", "ai.onnx"].include?((pw[:domain] || "").to_s)

          exp = scalar_const(pw[:inputs][1])
          next unless exp && (exp - 2.0).abs < 1e-6

          x = pw[:inputs][0]
          m = sole.call(pw[:outputs][0], "ReduceMean")
          next unless m

          attrs = nodes[m][:attrs] || {}
          axes = Allwinner.attr_get(attrs, :axes)
          if axes.nil? && (nodes[m][:inputs] || []).length > 1
            entry = @inits[nodes[m][:inputs][1]]
            axes = entry.is_a?(Hash) ? entry[:value] : entry
          end
          next unless Allwinner.attr_get(attrs, :keepdims, 1).to_i == 1 && axes == [-1]

          e = sole.call(nodes[m][:outputs][0], "Add")
          next unless e

          others = nodes[e][:inputs].reject { |t| t == nodes[m][:outputs][0] }
          eps = others.length == 1 ? scalar_const(others[0]) : nil
          next if eps.nil?

          q = sole.call(nodes[e][:outputs][0], "Sqrt")
          next unless q

          r = sole.call(nodes[q][:outputs][0], "Reciprocal", "Div")
          next unless r

          if nodes[r][:op_type] == "Div"
            num = scalar_const(nodes[r][:inputs][0])
            next unless num && (num - 1.0).abs < 1e-6 && nodes[r][:inputs][1] == nodes[q][:outputs][0]
          end

          n_idx = sole.call(nodes[r][:outputs][0], "Mul")
          next unless n_idx && nodes[n_idx][:inputs].include?(x) && !outputs[nodes[n_idx][:outputs][0]]

          matches[n_idx] = [x, eps, nodes[n_idx][:outputs][0], [i, m, e, q, r]]
        end
        matches
      end

      def run!
        matches = find_rms_norms
        drop = {}
        matches.each_value { |_, _, _, idxs| idxs.each { |i| drop[i] = true } }
        rename = {}

        (@graph[:nodes] || []).each_with_index do |node, i|
          next if drop[i]

          node[:inputs] = (node[:inputs] || []).map { |t| rename.fetch(t, t) }
          if matches.key?(i)
            x, eps, final_out, _ = matches[i]
            dtype = @dtypes.fetch(x, "FLOAT")
            rename[final_out] = normalize(x, [-1], eps, dtype, final_out)
            @stats["RMSNorm"] += 1
          elsif !["", "ai.onnx"].include?((node[:domain] || "").to_s)
            @new_nodes << node
          elsif node[:op_type] == "LayerNormalization"
            rewrite_layer_norm(node)
          elsif node[:op_type] == "Gelu"
            rewrite_gelu(node)
          elsif node[:op_type] == "Div"
            rewrite_div(node)
          else
            @new_nodes << node
          end
        end

        @graph[:nodes] = @new_nodes
        [@graph, @stats]
      end
    end

    def rewrite!(graph, norm_scaling: "max")
      Rewriter.new(graph, norm_scaling: norm_scaling).run!
    end

    # --- Acuity NBG Compile Config & Hybrid Layer Validation (from compile_nbg.py) ---

    def platform_optimize(platform)
      PLATFORM_OPTIMIZE.fetch(platform.to_s.downcase) do
        raise ArgumentError, "unknown platform #{platform.inspect}; known: #{PLATFORM_OPTIMIZE.keys.sort.join(', ')}"
      end
    end

    def parse_hybrid_layers(text)
      lines = []
      text.to_s.each_line.with_index(1) do |raw, lineno|
        s = raw.strip
        next if s.empty? || s.start_with?("#")

        name, sep, dtype = s.rpartition(": ")
        if sep.empty? || name.strip.empty? || dtype.strip.empty?
          raise ArgumentError, "line #{lineno}: expected 'layer_name: dtype', got #{s.inspect}"
        end

        lines << [name.strip, dtype.strip]
      end
      raise ArgumentError, "hybrid layers spec names no layers" if lines.empty?

      lines
    end

    def build_nbg_manifest(platform:, quant: "pcq", inputs: [], outputs: [], rewrites: {}, n_calib: 0, n_hybrid: 0)
      opt = platform_optimize(platform)
      unless quant == "float" || QUANT_SCHEMES.key?(quant)
        raise ArgumentError, "unknown quant mode #{quant.inspect}"
      end

      {
        schema_version: 1,
        compiler: { name: "acuity-pegasus", version: "acuity" },
        target: { backend: "viplite", device: platform.to_s.downcase, optimize: opt },
        artifact: { format: "nbg", abi: "viplite" },
        quantization: { mode: quant, calibration_samples: n_calib, hybrid_layers: n_hybrid },
        rewrites: rewrites,
        io: { dtype: "float32", inputs: inputs, outputs: outputs },
        legalization: { profile: "acuity", version: 1 }
      }
    end

    # --- Acuity Quantization Math (from transformer_accuracy/quantsim.py) ---

    def dfp_fl(maxabs, bits: 16)
      maxabs.to_f > 0.0 ? (bits - 1) - Math.log2(maxabs.to_f).ceil : 0
    end

    def fq_affine(values, lo, hi, bits: 8)
      lo_f = [lo.to_f, 0.0].min
      hi_f = [hi.to_f, 0.0].max
      return values.map(&:to_f) if (hi_f - lo_f) < 1e-38

      qmax = (1 << bits) - 1
      scale = (hi_f - lo_f) / qmax
      zp = [[-lo_f / scale, 0.0].max.round, qmax].min
      values.map do |x|
        q = [[(x.to_f / scale).round + zp, 0].max, qmax].min
        (q - zp) * scale
      end
    end

    def fq_dfp(values, bits: 16)
      maxabs = values.map { |v| v.to_f.abs }.max || 0.0
      s = 2.0**dfp_fl(maxabs, bits: bits)
      lo = -(1 << (bits - 1))
      hi = (1 << (bits - 1)) - 1
      values.map do |x|
        q = [[(x.to_f * s).round, lo].max, hi].min
        q / s
      end
    end

    def to_bf16(val)
      bits = [val.to_f].pack("e").unpack1("V")
      rounded = (bits + ((bits >> 16) & 1) + 0x7FFF) & 0xFFFF0000
      [rounded].pack("V").unpack1("e")
    end
  end
end
