# frozen_string_literal: true

# Rockchip RKNN Toolkit2 2.3.2 / RV1106 (Luckfox Pico) NPU Compatibility Checker & Graph Partitioner.
#
# Ported from onnx-simplifier `scripts/rknn/rv1106_compat.py` into pure Ruby
# (CRuby 3.x stdlib only, zero external dependencies).

module UopGen
  module Rknn
    UNSUPPORTED_OPS = %w[
      Abs Acos Acosh Asin Asinh Atan Atanh Bernoulli BitShift BitwiseAnd BitwiseNot
      BitwiseOr BitwiseXor BlackmanWindow CastLike Ceil Celu CenterCropPad Col2Im
      Compress ConcatFromSequence ConvInteger Cosh CumSum DeformConv Det DFT
      DynamicQuantizeLinear Einsum GlobalLpPool GridSample GroupNormalization
      HammingWindow HannWindow Hardmax IsInf IsNaN Loop LpPool MatMulInteger Mean
      MelWeightMatrix Multinomial Neg NegativeLogLikelihoodLoss NonMaxSuppression
      NonZero Not OneHot Optional OptionalGetElement OptionalHasElement Or
      QLinearConv QLinearMatMul RandomNormal RandomNormalLike RandomUniform
      RandomUniformLike Range ReduceL1 ReduceL2 ReduceLogSum ReduceLogSumExp
      ReduceProd ReduceSumSquare RNN Round Scan ScatterElements Selu SequenceAt
      SequenceConstruct SequenceEmpty SequenceErase SequenceInsert SequenceLength
      SequenceMap Shrink SoftmaxCrossEntropyLoss Softsign SplitToSequence STFT
      StringNormalizer Tan TfIdfVectorizer ThresholdedRelu Tile TopK Trilu Unique Xor
    ].freeze

    UNSUPPORTED_CUSTOM_OPS = [
      ["com.microsoft", "MatMulNBits"].freeze
    ].freeze

    PARTIAL_OPS = %w[
      Div EyeLike GRU If LSTM LogSoftmax Resize RoiAlign Slice Softmax Concat
    ].freeze

    SUPPORTED_OPS = %w[
      Add ArgMax ArgMin AveragePool BatchNormalization Cast Clip Concat Constant
      ConstantOfShape Conv ConvTranspose Cos DepthToSpace DequantizeLinear Div
      Dropout Elu Equal Erf Exp Expand Flatten Floor Gather GatherElements Gemm
      GlobalAveragePool GlobalMaxPool Greater GreaterOrEqual HardSigmoid HardSwish
      Identity InstanceNormalization LayerNormalization LeakyRelu Less LessOrEqual
      Log LpNormalization LRN MatMul Max MaxPool MaxRoiPool MaxUnpool Mish Min Mod
      Mul Pad Pow PRelu QuantizeLinear ReduceMax ReduceMean ReduceMin ReduceSum
      Relu Reshape ReverseSequence ScatterND Shape Sigmoid Sin Size Slice Softmax
      Softplus SpaceToDepth Split Sqrt Squeeze Sub Sum Tanh Transpose Unsqueeze Where
    ].freeze

    KNOWN_OPS = (UNSUPPORTED_OPS + PARTIAL_OPS + SUPPORTED_OPS).uniq.freeze

    BATCH1_PREFERRED_OPS = %w[
      Conv AveragePool MaxPool GlobalAveragePool GlobalMaxPool
      BatchNormalization Relu LeakyRelu PRelu
    ].freeze

    PARTIAL_RESTRICTED_OPS = %w[GRU LogSoftmax RoiAlign Slice Softmax].freeze

    PLATFORMS = {
      "rv1106" => { family: "rknn2", max_pool_stride: 8, quant: "i8", batch1_npu: true, supports_block_int4: false }.freeze,
      "rk3588" => { family: "rknn2", max_pool_stride: 16, quant: "i8/fp16", batch1_npu: false, supports_block_int4: false }.freeze,
      "rk1820" => { family: "rknn3", max_pool_stride: 16, quant: "w4a16/w8a8/fp16", batch1_npu: false, supports_block_int4: true }.freeze
    }.freeze

    Finding = Struct.new(:level, :node, :op_type, :message, keyword_init: true) do
      def to_h
        { level: level, node: node, op_type: op_type, message: message }
      end
    end

    module_function

    def attr_get(attrs, key, default = nil)
      return default unless attrs

      return attrs[key.to_sym] if attrs.key?(key.to_sym)
      return attrs[key.to_s] if attrs.key?(key.to_s)

      default
    end

    def attr_present?(attrs, key)
      return false unless attrs

      attrs.key?(key.to_sym) || attrs.key?(key.to_s)
    end

    # Static RV1106 / RKNN Toolkit2 compatibility preflight check.
    #
    # graph = {
    #   nodes: [{ name:, op_type:, domain: "", inputs: [...], outputs: [...], attrs: {} }, ...],
    #   shapes: { tensor_name => [N, C, H, W] }
    # }
    #
    # Returns Array<Finding> ordered by graph order (levels: "error", "warning", "unknown").
    def check_rv1106(graph, platform: "rv1106")
      spec = PLATFORMS.fetch(platform.to_s.downcase, PLATFORMS["rv1106"])
      shapes = graph[:shapes] || {}
      findings = []
      nodes = graph[:nodes] || []

      nodes.each_with_index do |node, index|
        op = node[:op_type].to_s
        name = (node[:name] && !node[:name].empty?) ? node[:name] : "#{op}[#{index}]"
        domain = (node[:domain] || "").to_s
        attrs = node[:attrs] || {}
        inps = node[:inputs] || []

        if UNSUPPORTED_CUSTOM_OPS.include?([domain, op]) && !spec[:supports_block_int4]
          findings << Finding.new(
            level: "error", node: name, op_type: op,
            message: "packed weight-only INT4 is not implemented by the #{platform.upcase} RKNN target"
          )
          next
        end

        if UNSUPPORTED_OPS.include?(op)
          findings << Finding.new(
            level: "error", node: name, op_type: op,
            message: "listed as unsupported by RKNN Toolkit2"
          )
          next
        end

        unless KNOWN_OPS.include?(op)
          findings << Finding.new(
            level: "unknown", node: name, op_type: op,
            message: "not present in the published support table"
          )
          next
        end

        case op
        when "Conv"
          groups = attr_get(attrs, :group, 1).to_i
          if groups < 1
            findings << Finding.new(level: "error", node: name, op_type: op, message: "group must be positive")
          elsif groups > 1
            findings << Finding.new(
              level: "warning", node: name, op_type: op,
              message: "grouped/depthwise Conv needs an RKNN build probe"
            )
          end
        when "AveragePool", "MaxPool"
          strides = attr_get(attrs, :strides, [1, 1])
          if strides.any? { |x| x.to_i > spec[:max_pool_stride] }
            findings << Finding.new(
              level: "error", node: name, op_type: op,
              message: "#{platform.upcase} pool stride exceeds published limit #{spec[:max_pool_stride]}"
            )
          end
        when "Resize"
          mode = attr_get(attrs, :mode, "nearest").to_s
          unless %w[nearest linear].include?(mode)
            findings << Finding.new(
              level: "error", node: name, op_type: op,
              message: "#{platform.upcase} supports nearest/bilinear Resize, got #{mode.inspect}"
            )
          end
        when "DequantizeLinear"
          if attr_present?(attrs, :block_size) && !spec[:supports_block_int4]
            findings << Finding.new(
              level: "error", node: name, op_type: op,
              message: "block-wise INT4 QDQ is not deployable on #{platform.upcase}: requires INT8 quantization build path"
            )
          end
        when *PARTIAL_RESTRICTED_OPS
          findings << Finding.new(
            level: "warning", node: name, op_type: op,
            message: "supported only with target-specific restrictions; verify with RKNN"
          )
        when "Concat"
          findings << Finding.new(
            level: "warning", node: name, op_type: op,
            message: "channel alignment/layout constraints require shape-aware RKNN verification"
          )
        end

        if spec[:batch1_npu] && BATCH1_PREFERRED_OPS.include?(op)
          inps.first(1).each do |inp|
            sh = shapes[inp]
            if sh && !sh[0].nil? && sh[0].to_i != 1
              findings << Finding.new(
                level: "warning", node: name, op_type: op,
                message: "RV1106 NPU path commonly requires batch=1; got #{sh[0]}"
              )
            end
          end
        end
      end

      findings
    end

    # Partition graph nodes into contiguous :npu / :cpu segments based on hard errors & unknowns.
    def partition_graph(graph, platform: "rv1106")
      findings = check_rv1106(graph, platform: platform)
      blocked_nodes = {}
      findings.each do |f|
        blocked_nodes[f.node] = true if %w[error unknown].include?(f.level)
      end

      segments = []
      (graph[:nodes] || []).each_with_index do |node, idx|
        op = node[:op_type].to_s
        name = (node[:name] && !node[:name].empty?) ? node[:name] : "#{op}[#{idx}]"
        target = blocked_nodes[name] ? :cpu : :npu
        if segments.empty? || segments.last[:target] != target
          segments << { target: target, node_indices: [idx], ops: [op] }
        else
          segments.last[:node_indices] << idx
          segments.last[:ops] << op
        end
      end
      { findings: findings, segments: segments }
    end
  end
end
