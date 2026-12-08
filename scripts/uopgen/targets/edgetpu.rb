# frozen_string_literal: true

# Google Coral Edge TPU Compatibility Checker & Compiler Log Parser.
#
# Ported from onnx-simplifier `onnxsim/edgetpu_export.py` into pure Ruby
# (CRuby 3.x stdlib only, zero external dependencies).

module UopGen
  module EdgeTpu
    # TFLite ops executed by Coral Edge TPU (compiler 16.0 / runtime 14).
    SUPPORTED_TFLITE_OPS = %w[
      ADD AVERAGE_POOL_2D CONCATENATION CONV_2D DEPTHWISE_CONV_2D EXPAND_DIMS
      FULLY_CONNECTED L2_NORMALIZATION LOGISTIC LSTM MAXIMUM MAX_POOL_2D MEAN
      MINIMUM MUL PACK PAD PRELU QUANTIZE REDUCE_MAX REDUCE_MIN RELU RELU6
      RELU_N1_TO_1 RESHAPE RESIZE_BILINEAR RESIZE_NEAREST_NEIGHBOR RSQRT SLICE
      SOFTMAX SPACE_TO_DEPTH SPLIT SQUEEZE STRIDED_SLICE SUB SUM
      SQUARED_DIFFERENCE TANH TRANSPOSE TRANSPOSE_CONV
    ].freeze

    BOUNDARY_TFLITE_OPS = %w[QUANTIZE DEQUANTIZE].freeze

    LARGE_ACTIVATION_CHANNELS = 8
    LARGE_ACTIVATION_ELEMENTS = 65_536

    # ONNX op -> [expected TFLite op(s), status ("supported"|"conditional"|"unsupported"), note]
    ONNX_SUPPORT = {
      "Add"               => ["ADD", "supported", ""],
      "Sub"               => ["SUB", "supported", ""],
      "Mul"               => ["MUL", "supported", ""],
      "Div"               => ["DIV", "unsupported", "no integer DIV kernel; constant div may fold into MUL, others run on CPU"],
      "Relu"              => ["RELU", "supported", ""],
      "Clip"              => ["MAXIMUM/MINIMUM", "supported", "constant bounds fold into clamp ops"],
      "Sigmoid"           => ["LOGISTIC", "supported", ""],
      "Tanh"              => ["TANH", "supported", ""],
      "PRelu"             => ["RELU/MINIMUM/MUL/ADD", "supported", "lowers to Relu/Minimum/Mul/Add"],
      "LeakyRelu"         => ["LEAKY_RELU", "unsupported", "TFLite has no integer LEAKY_RELU kernel; use Relu"],
      "Gelu"              => ["GELU", "unsupported", "unknown to edgetpu_compiler 16.0; runs on CPU"],
      "Erf"               => ["(no kernel)", "unsupported", "no Edge TPU kernel; implies Gelu is unsupported"],
      "Softmax"           => ["SOFTMAX", "conditional", "only 1-D inputs with at most 16000 elements map fully"],
      "Conv"              => ["CONV_2D/DEPTHWISE_CONV_2D", "conditional", "2-D only; depthwise needs group == in-channels; equal x/y dilation"],
      "Gemm"              => ["FULLY_CONNECTED", "supported", ""],
      "MatMul"            => ["FULLY_CONNECTED", "supported", ""],
      "MaxPool"           => ["MAX_POOL_2D", "conditional", "no fused activation, no dilation, no ceil_mode"],
      "AveragePool"       => ["AVERAGE_POOL_2D", "conditional", "no fused activation"],
      "GlobalAveragePool" => ["MEAN", "supported", ""],
      "GlobalMaxPool"     => ["REDUCE_MAX", "supported", "needs runtime >= 14"],
      "ReduceMean"        => ["MEAN", "conditional", "no batch-dimension reduction"],
      "ReduceSum"         => ["SUM", "conditional", "no batch-dimension reduction; needs runtime >= 13"],
      "ReduceMax"         => ["REDUCE_MAX", "conditional", "no batch-dimension reduction; needs runtime >= 14"],
      "ReduceMin"         => ["REDUCE_MIN", "conditional", "no batch-dimension reduction; needs runtime >= 14"],
      "ReduceProd"        => ["(no kernel)", "unsupported", "no Edge TPU kernel"],
      "BatchNormalization" => ["MUL/SUB/ADD", "supported", "constant scale/bias/mean/var fold into multiply-adds"],
      "Reshape"           => ["RESHAPE", "supported", "some very large reshapes may not map"],
      "Flatten"           => ["RESHAPE", "supported", ""],
      "Squeeze"           => ["SQUEEZE", "supported", ""],
      "Unsqueeze"         => ["EXPAND_DIMS", "supported", "needs runtime >= 13"],
      "Transpose"         => ["TRANSPOSE", "supported", "needs runtime >= 14"],
      "Concat"            => ["CONCATENATION", "conditional", "no fused activation; constant input forces 2 inputs and all-zero constants"],
      "Split"             => ["SPLIT", "conditional", "no batch-dimension split"],
      "Gather"            => ["GATHER", "unsupported", "no Edge TPU kernel; runs on CPU"],
      "Tile"              => ["TILE", "unsupported", "no Edge TPU kernel; runs on CPU"],
      "Pad"               => ["PAD", "conditional", "no batch-dimension padding"],
      "Slice"             => ["SLICE/STRIDED_SLICE", "conditional", "strided slices need all strides == 1"],
      "Shape"             => ["SHAPE", "unsupported", "shape queries run on CPU; constant-fold away"],
      "Constant"          => ["(folded)", "supported", "constants fold into the graph during conversion"],
      "Cast"              => ["CAST", "unsupported", "quantized graphs should not need casts; runs on CPU"],
      "Identity"          => ["(removed)", "supported", "removed by the converter"],
      "Dropout"           => ["(removed)", "supported", "inference-mode Dropout is removed"],
      "Neg"               => ["NEG", "unsupported", "no Edge TPU kernel; runs on CPU"],
      "Abs"               => ["ABS", "unsupported", "no Edge TPU kernel; runs on CPU"],
      "Sqrt"              => ["SQRT", "unsupported", "no Edge TPU kernel (RSQRT needs runtime >= 14); runs on CPU"],
      "Exp"               => ["EXP", "unsupported", "no Edge TPU kernel; runs on CPU"],
      "Log"               => ["LOG", "unsupported", "no Edge TPU kernel; runs on CPU"],
      "Pow"               => ["POW", "unsupported", "no Edge TPU kernel; runs on CPU"],
      "Max"               => ["MAXIMUM", "supported", ""],
      "Min"               => ["MINIMUM", "supported", ""]
    }.freeze

    NodeFinding = Struct.new(:node, :op_type, :level, :message, keyword_init: true)

    TfliteOpFinding = Struct.new(:op, :count, :status, keyword_init: true) do
      def mapped?
        status.to_s.include?("Mapped to Edge TPU")
      end
    end

    CompatibilityReport = Struct.new(:findings, keyword_init: true) do
      def errors
        findings.select { |f| f.level == "error" }
      end

      def warnings
        findings.select { |f| f.level == "warning" }
      end

      def fully_supported?
        errors.empty? && warnings.empty?
      end
    end

    module_function

    def static_dims(dims)
      return nil unless dims.is_a?(Array) && !dims.empty?
      return nil if dims.any? { |d| d.nil? || d.is_a?(String) || d.to_i <= 0 }

      dims.map(&:to_i)
    end

    def largest_4d_activation(graph)
      inits = (graph[:initializers] || {}).keys.each_with_object({}) { |k, h| h[k] = true }
      best = nil
      (graph[:shapes] || {}).each do |name, raw_dims|
        next if inits[name]

        dims = static_dims(raw_dims)
        next unless dims && dims.length == 4

        elems = dims.reduce(1, :*)
        next if elems <= 0

        if best.nil? || elems > best[1]
          best = [dims[1], elems, name]
        end
      end
      best
    end

    def check_onnx_for_edgetpu(graph)
      findings = []
      inits = (graph[:initializers] || {}).keys.each_with_object({}) { |k, h| h[k] = true }
      shapes = graph[:shapes] || {}

      (graph[:inputs] || []).each do |inp|
        next if inits[inp]

        if static_dims(shapes[inp]).nil?
          findings << NodeFinding.new(
            node: inp, op_type: "graph input", level: "error",
            message: "dynamic or missing dimensions; Edge TPU requires fully static shapes"
          )
        end
      end

      ((graph[:inputs] || []) + (graph[:outputs] || [])).uniq.each do |name|
        dims = static_dims(shapes[name])
        if dims && dims.length > 3 && dims[0...-3].any? { |d| d != 1 }
          findings << NodeFinding.new(
            node: name, op_type: "tensor shape", level: "error",
            message: "shape #{dims.inspect} has >3 dimensions with leading dim > 1; only 3 innermost dims may exceed 1"
          )
        end
      end

      largest = largest_4d_activation(graph)
      if largest
        ch, elems, tname = largest
        if ch >= LARGE_ACTIVATION_CHANNELS && elems >= LARGE_ACTIVATION_ELEMENTS
          findings << NodeFinding.new(
            node: tname, op_type: "activation size", level: "warning",
            message: "4-D activation (#{ch}ch, #{elems} elems) risks NCHW entry-transpose failure; use io_layout='nhwc'"
          )
        end
      end

      (graph[:nodes] || []).each do |node|
        op = node[:op_type].to_s
        name = (node[:name] && !node[:name].empty?) ? node[:name] : ((node[:outputs] || [])[0] || op)
        entry = ONNX_SUPPORT[op]
        if entry.nil?
          findings << NodeFinding.new(
            node: name, op_type: op, level: "warning",
            message: "op is not in the Edge TPU support table; will run on CPU"
          )
          next
        end
        tfl_op, status, note = entry
        case status
        when "unsupported"
          findings << NodeFinding.new(
            node: name, op_type: op, level: "warning",
            message: "expected to fall back to CPU (#{tfl_op}). #{note}".strip
          )
        when "conditional"
          findings << NodeFinding.new(
            node: name, op_type: op, level: "info",
            message: "maps only within limits (#{tfl_op}). #{note}".strip
          )
        end
      end

      CompatibilityReport.new(findings: findings)
    end

    def check_tflite_ops(op_counts, float_io: false)
      operators = op_counts.keys.sort.map do |op|
        status =
          if SUPPORTED_TFLITE_OPS.include?(op)
            "Mapped to Edge TPU"
          elsif BOUNDARY_TFLITE_OPS.include?(op)
            "Boundary quantize op: maps only with quantized I/O"
          else
            "Operation not supported: runs on CPU"
          end
        TfliteOpFinding.new(op: op, count: op_counts[op].to_i, status: status)
      end
      unmapped = operators.reject(&:mapped?)
      {
        operators: operators,
        unmapped: unmapped,
        float_io_boundaries: float_io,
        fully_supported: unmapped.empty?
      }
    end

    # Parse `edgetpu_compiler -s` stdout/log into operator findings & subgraph count.
    def parse_compiler_output(text)
      operators = []
      num_subgraphs = 0
      in_table = false
      text.to_s.each_line do |line|
        s = line.strip
        if s.start_with?("Number of Edge TPU subgraphs:")
          num_subgraphs = s.split(":", 2)[1].to_s.strip.split.first.to_i
        end
        if s.start_with?("Operator") && s.include?("Status")
          in_table = true
          next
        end
        next unless in_table
        break if s.start_with?("Compilation")
        next if s.empty?

        parts = s.split
        if parts.length >= 3 && parts[1] =~ /\A\d+\z/
          operators << TfliteOpFinding.new(op: parts[0], count: parts[1].to_i, status: parts[2..].join(" "))
        end
      end
      mapped = operators.select(&:mapped?).sum(&:count)
      total = operators.sum(&:count)
      {
        operators: operators,
        num_subgraphs: num_subgraphs,
        mapped_ops: mapped,
        total_ops: total,
        fully_mapped: total > 0 && mapped == total
      }
    end
  end
end
