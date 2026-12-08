# frozen_string_literal: true
# Axera AX650 Pulsar2 V7.0 op-support table, confirmed-broken registry, and
# UopGen::Graph partitioner in Ruby.
#
# Ports onnx-simplifier/scripts/axera/pulsar2_ops.py (AX650_SUPPORTED_OPS,
# AX650_CONFIRMED_BROKEN_OPS, AX650_MIN_OPSET, out-of-band neu mode data checks)
# with zero Python/ONNX dependency.
require "json"
require_relative "../graph"

module UopGen
  module AxeraPulsar2Ops
    AX650_MIN_OPSET = 11
    AXERA_NPU_OP_TYPE = "neu mode"
    STANDARD_DOMAINS = ["", "ai.onnx", "ai.onnx.ml", "ai.onnx.training"].freeze

    # 92 op names from Pulsar2 V7.0 appendix/op_support_list_ax650.html (+ "TopK" alias for vendor "Topk").
    AX650_SUPPORTED_OPS = %w[
      Abs Add And ArgMax ArgMin AveragePool BatchNormalization Cast Ceil Clip Concat Constant ConstantOfShape
      Conv ConvTranspose Cos DepthToSpace Div Elu Equal Erf Exp Expand Flatten Floor Gather GatherElements
      GatherND Gelu Gemm GlobalAveragePool GlobalMaxPool Greater GreaterOrEqual GridSample GroupNormalization
      HardSigmoid HardSwish Identity InstanceNormalization InverseSigmoid LSTM LayerNormalization LeakyRelu
      Less LessOrEqual LogSoftmax LpNormalization MatMul Max MaxPool Min Mish Mul Not PRelu Pad Pow
      RMSNormalization ReduceL2 ReduceMax ReduceMean ReduceMin ReduceSum Relu Reshape Resize RoiAlign
      RotaryEmbedding Round ScatterElements ScatterND Sigmoid Silu Sin Slice Softmax Softplus SpaceToDepth
      SpatialTransformer Split Sqrt Squeeze Sub Swish Tanh Tile Topk TopK Transpose Unsqueeze Where Xor
    ].each_with_object({}) { |op, h| h[op] = true }.freeze

    # Unlisted ops confirmed to work on real AX650 hardware (pulsar2:7.0-lite).
    AX650_CONFIRMED_WORKING_UNLISTED = %w[Neg Log].each_with_object({}) { |op, h| h[op] = true }.freeze

    # Op types confirmed to fail in single-node real pulsar2 builds.
    AX650_CONFIRMED_BROKEN_OPS = {
      "ConvTranspose" => "RuntimeError during quantization",
      "Xor" => "KeyError: dont support Xor opr",
      "Squeeze" => "ZeroDivisionError in backend scheduler when standalone (safe when fused into Gemm)",
      "LpNormalization" => "internal exception on U8 intermediate tensor",
      "RotaryEmbedding" => "unimplemented even with explicit attributes",
      "Swish" => "Swish get opr failed (use HardSwish)",
      "InverseSigmoid" => "InverseSigmoid pyrun failed",
      "Reciprocal" => "Quant doesn't support Reciprocal operation",
      "ReduceSumSquare" => "KeyError: dont support ReduceSumSquare opr",
      "Selu" => "KeyError: dont support Selu opr",
      "Softsign" => "KeyError: dont support Softsign opr",
      "Sign" => "KeyError: dont support Sign opr",
      "Sum" => "KeyError: dont support Sum opr",
      "Mean" => "KeyError: dont support Mean opr",
      "Scatter" => "KeyError: dont support Scatter opr",
      "OneHot" => "KeyError: dont support OneHot opr",
      "SoftmaxCrossEntropyLoss" => "KeyError: dont support SoftmaxCrossEntropyLoss opr"
    }.freeze

    NPU_BLOCKING_OPS = %w[
      If Loop Scan NonZero Unique Compress NonMaxSuppression
      SequenceConstruct SequenceAt SequenceInsert SequenceErase SequenceEmpty SequenceLength
      Optional OptionalHasElement OptionalGetElement
      StringNormalizer RegexFullMatch
    ].each_with_object({}) { |op, h| h[op] = true }.freeze

    def self.supported_op?(op_type)
      AX650_SUPPORTED_OPS.key?(op_type.to_s)
    end

    def self.unsupported_ops(op_types)
      op_types.map(&:to_s).uniq.reject { |op| op == AXERA_NPU_OP_TYPE || AX650_SUPPORTED_OPS.key?(op) }.sort
    end

    def self.confirmed_broken_ops(op_types)
      op_types.map(&:to_s).uniq.each_with_object({}) do |op, h|
        h[op] = AX650_CONFIRMED_BROKEN_OPS[op] if AX650_CONFIRMED_BROKEN_OPS.key?(op)
      end
    end

    def self.blocking_ops(op_types)
      op_types.map(&:to_s).uniq.select { |op| NPU_BLOCKING_OPS.key?(op) }.sort
    end

    def self.below_min_opset?(opset)
      opset.to_i < AX650_MIN_OPSET
    end

    # Extracts out-of-band initializer keys (`const_data_key`, `neu_key`) referenced by a `neu mode` npu_graph_info JSON.
    def self.referenced_const_data_keys(npu_graph_info_json)
      obj = npu_graph_info_json.is_a?(String) ? JSON.parse(npu_graph_info_json) : npu_graph_info_json
      keys = {}
      walk = lambda do |val|
        case val
        when Hash
          val.each do |k, v|
            keys[v] = true if (k.to_s == "const_data_key" || k.to_s == "neu_key") && v.is_a?(String) && !v.empty?
            walk.call(v)
          end
        when Array
          val.each { |item| walk.call(item) }
        end
      end
      walk.call(obj)
      keys.keys.sort
    end

    # Checks which out-of-band NPU keys referenced by `neu mode` nodes are missing from initializer names.
    def self.missing_npu_data(npu_graph_info_jsons, initializer_names)
      present = initializer_names.each_with_object({}) { |n, h| h[n.to_s] = true }
      referenced = npu_graph_info_jsons.flat_map { |j| referenced_const_data_keys(j) }.uniq
      referenced.reject { |k| present.key?(k) }.sort
    end

    def self.map_uop(node, graph)
      case node.op
      when "ADD" then "Add"
      when "SUB" then "Sub"
      when "MUL" then "Mul"
      when "FDIV", "IDIV" then "Div"
      when "NEG" then "Neg"
      when "SQRT" then "Sqrt"
      when "EXP2" then "Exp"
      when "LOG2" then "Log"
      when "SIN" then "Sin"
      when "TANH" then "Tanh"
      when "MAX" then node.src.any? { |s| s.op == "CONST" && s.value == 0 } ? "Relu" : "Max"
      when "RESHAPE" then "Reshape"
      when "PERMUTE" then "Transpose"
      when "SHRINK" then "Slice"
      when "PAD" then "Pad"
      when "EXPAND" then "Expand"
      when "REDUCE_SUM"
        (node.src[0].op == "MUL" && graph.nodes.count { |u| u.src.include?(node.src[0]) } == 1) ? "MatMul" : "ReduceSum"
      when "REDUCE_MAX" then "ReduceMax"
      else node.op
      end
    end

    # Partitions a UopGen::Graph against AX650 Pulsar2 V7.0 support & confirmed-broken lists.
    def self.partition(graph)
      compute = graph.nodes.reject { |u| u.op == "CONST" || u.op == "VAR" }
      fused_muls = {}
      compute.each do |u|
        if u.op == "REDUCE_SUM" && u.src[0].op == "MUL" && graph.nodes.count { |n| n.src.include?(u.src[0]) } == 1
          fused_muls[u.src[0]] = true
        end
      end
      compute = compute.reject { |u| fused_muls[u] }

      ops = compute.map { |u| map_uop(u, graph) }
      supported = ops.select { |o| AX650_SUPPORTED_OPS.key?(o) || AX650_CONFIRMED_WORKING_UNLISTED.key?(o) }
      unsupported = ops.reject { |o| AX650_SUPPORTED_OPS.key?(o) || AX650_CONFIRMED_WORKING_UNLISTED.key?(o) }
      broken = confirmed_broken_ops(ops)
      {
        total_nodes: ops.size,
        supported_nodes: supported,
        unsupported_nodes: unsupported,
        unsupported_op_types: unsupported.uniq.sort,
        confirmed_broken: broken,
        npu_node_fraction: ops.empty? ? 0.0 : supported.size.to_f / ops.size,
        coverage: ops.empty? || supported.empty? ? :none : (unsupported.empty? ? :full : :partial)
      }
    end
  end
end
