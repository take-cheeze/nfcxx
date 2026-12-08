# frozen_string_literal: true
# Axelera Metis AIPU (Voyager SDK) op-support, partition, and constraint estimator in Ruby.
#
# Ports the docs-derived Metis AIPU support table and graph partitioner from
# onnx-simplifier/scripts/axelera/ (voyager_op_support_data.py, voyager_ops.py, voyager_simulator.py),
# consuming UopGen::Graph (nfcuop::graph_json) with zero proprietary compiler/SDK dependency.
require_relative "../graph"

module UopGen
  module Metis
    # 31 Metis AIPU ops (opset 17 reference, Voyager SDK docs/reference/compiler/onnx-support.md).
    OP_SUPPORT = {
      "Add"                => { level: :constrained, prose_only: false },
      "AveragePool"        => { level: :constrained, prose_only: false },
      "BatchNormalization" => { level: :supported,   prose_only: false },
      "Clip"               => { level: :constrained, prose_only: false },
      "Concat"             => { level: :constrained, prose_only: false },
      "Conv"               => { level: :constrained, prose_only: false },
      "ConvTranspose"      => { level: :constrained, prose_only: false },
      "Flatten"            => { level: :constrained, prose_only: true },
      "Gemm"               => { level: :constrained, prose_only: false },
      "GlobalAveragePool"  => { level: :supported,   prose_only: false },
      "GlobalMaxPool"      => { level: :supported,   prose_only: false },
      "HardSigmoid"        => { level: :constrained, prose_only: false },
      "HardSwish"          => { level: :supported,   prose_only: false },
      "LeakyRelu"          => { level: :supported,   prose_only: false },
      "MatMul"             => { level: :constrained, prose_only: true },
      "MaxPool"            => { level: :constrained, prose_only: false },
      "Mul"                => { level: :constrained, prose_only: false },
      "PRelu"              => { level: :constrained, prose_only: false },
      "Pad"                => { level: :constrained, prose_only: false },
      "Relu"               => { level: :supported,   prose_only: false },
      "Reshape"            => { level: :constrained, prose_only: false },
      "Resize"             => { level: :constrained, prose_only: false },
      "Selu"               => { level: :constrained, prose_only: false },
      "Sigmoid"            => { level: :supported,   prose_only: false },
      "Slice"              => { level: :constrained, prose_only: false },
      "Softmax"            => { level: :supported,   prose_only: false },
      "Split"              => { level: :constrained, prose_only: false },
      "Squeeze"            => { level: :supported,   prose_only: false },
      "Sub"                => { level: :constrained, prose_only: false },
      "Tanh"               => { level: :supported,   prose_only: false },
      "Transpose"          => { level: :constrained, prose_only: false }
    }.freeze

    SUPPORTED_OPS = OP_SUPPORT.select { |_, v| v[:level] == :supported }.keys.freeze
    CONSTRAINED_OPS = OP_SUPPORT.select { |_, v| v[:level] == :constrained }.keys.freeze
    PROSE_ONLY_OPS = OP_SUPPORT.select { |_, v| v[:prose_only] }.keys.freeze

    def self.map_uop(node, graph)
      case node.op
      when "ADD" then "Add"
      when "SUB" then "Sub"
      when "MUL" then "Mul"
      when "MAX"
        node.src.any? { |s| s.op == "CONST" && s.value == 0 } ? "Relu" : "Max"
      when "TANH" then "Tanh"
      when "RESHAPE" then "Reshape"
      when "PERMUTE" then "Transpose"
      when "SHRINK" then "Slice"
      when "PAD" then "Pad"
      when "REDUCE_SUM"
        (node.src[0].op == "MUL" && graph.nodes.count { |u| u.src.include?(node.src[0]) } == 1) ? "MatMul" : "ReduceSum"
      else
        node.op
      end
    end

    # Evaluates Voyager SDK's documented static constraints on a UOp node.
    # Returns :satisfied, :violated, or :unknown.
    def self.evaluate_constraints(op_name, node)
      info = OP_SUPPORT[op_name]
      return :unknown unless info
      return :satisfied if info[:level] == :supported
      return :unknown if info[:prose_only]

      case op_name
      when "Add", "Sub", "Mul"
        a, b = node.src
        sa = a.shape
        sb = b.shape
        ca = (a.op == "CONST")
        cb = (b.op == "CONST")
        ok = (sa == sb && !ca && !cb) ||
             (sa.size == 4 && sa[1] != 1 && (sb == [1, sa[1], 1, 1] || sb.empty?)) ||
             (sb.size == 4 && sb[1] != 1 && (sa == [1, sb[1], 1, 1] || sa.empty?)) ||
             (op_name == "Mul" && (sb.empty? || sa.empty?))
        ok ? :satisfied : :violated
      when "Transpose"
        node.shape.size <= 4 ? :satisfied : :violated
      when "Pad"
        # nfcuop Pad uses constant 0 mode; Voyager requires non-negative pads on <= 4D tensors.
        (node.shape.size <= 4 && node.arg.all? { |p| p >= 0 }) ? :satisfied : :violated
      when "Slice"
        # nfcuop Shrink is static positive step=1 slicing.
        node.shape.size <= 4 ? :satisfied : :violated
      when "Reshape"
        node.shape.size <= 4 ? :satisfied : :violated
      else
        :unknown
      end
    end

    # Partitions a UopGen::Graph into Metis AIPU vs CPU fallback nodes.
    def self.partition(graph)
      compute = graph.nodes.reject { |u| u.op == "CONST" || u.op == "VAR" }
      # Skip MUL nodes fused into MatMul (REDUCE_SUM(MUL)).
      fused_muls = {}
      compute.each do |u|
        if u.op == "REDUCE_SUM" && u.src[0].op == "MUL" && graph.nodes.count { |n| n.src.include?(u.src[0]) } == 1
          fused_muls[u.src[0]] = true
        end
      end
      compute = compute.reject { |u| fused_muls[u] }

      supported = []
      constrained = []
      cpu_fallback = []
      violations = []

      compute.each do |u|
        op_name = map_uop(u, graph)
        info = OP_SUPPORT[op_name]
        if info.nil?
          cpu_fallback << op_name
        elsif info[:level] == :supported
          supported << op_name
        else
          verdict = evaluate_constraints(op_name, u)
          constrained << { op: op_name, verdict: verdict }
          violations << op_name if verdict == :violated
        end
      end

      total = compute.size
      npu_count = supported.size + constrained.size
      coverage =
        if total.zero? || npu_count.zero?
          :none
        elsif cpu_fallback.empty?
          :full
        else
          :partial
        end

      {
        coverage: coverage,
        total_nodes: total,
        npu_node_fraction: total.zero? ? 0.0 : npu_count.to_f / total,
        supported_nodes: supported,
        constrained_nodes: constrained,
        cpu_fallback_nodes: cpu_fallback,
        cpu_fallback_op_types: cpu_fallback.uniq.sort,
        violations: violations
      }
    end

    # Computes ONNX explicit [begin_pads, end_pads] from auto_pad ("VALID", "SAME_UPPER", "SAME_LOWER").
    def self.same_pads(auto_pad, spatial_in, kernel, strides = nil, dilations = nil)
      nd = kernel.size
      strides ||= Array.new(nd, 1)
      dilations ||= Array.new(nd, 1)
      return [Array.new(nd, 0), Array.new(nd, 0)] if auto_pad == "VALID"
      raise ArgumentError, "unsupported auto_pad #{auto_pad.inspect}" unless %w[SAME_UPPER SAME_LOWER].include?(auto_pad)

      b_pads = Array.new(nd, 0)
      e_pads = Array.new(nd, 0)
      nd.times do |i|
        out = (spatial_in[i] + strides[i] - 1) / strides[i]
        needed = [0, (out - 1) * strides[i] + ((kernel[i] - 1) * dilations[i] + 1) - spatial_in[i]].max
        if auto_pad == "SAME_UPPER"
          b_pads[i] = needed / 2
          e_pads[i] = needed - b_pads[i]
        else
          e_pads[i] = needed / 2
          b_pads[i] = needed - e_pads[i]
        end
      end
      [b_pads, e_pads]
    end

    # Legalizes ONNX op attributes for Metis/Voyager constraints:
    # - Conv / AveragePool / MaxPool: auto_pad -> "NOTSET" + explicit pads
    # - Gemm: transA=1 -> transA=0 + insert_transpose_a: [1, 0]
    # - MaxPool: storage_order=1 -> 0 when Indices output is unused
    # Returns { attrs: Hash, insert_transpose_a: Array<Integer> | nil, changed: Boolean }.
    def self.legalize_op_attrs(op_type, attrs, input_shape: nil, kernel_shape: nil, outputs: ["Y"])
      out_attrs = attrs.dup
      insert_transpose_a = nil
      changed = false

      case op_type
      when "Conv", "AveragePool", "MaxPool"
        auto_pad = out_attrs["auto_pad"] || "NOTSET"
        if auto_pad != "NOTSET"
          k = out_attrs["kernel_shape"] || kernel_shape
          if k && input_shape && input_shape.size == k.size + 2
            b_pads, e_pads = same_pads(auto_pad, input_shape[2..], k, out_attrs["strides"], out_attrs["dilations"])
            out_attrs["auto_pad"] = "NOTSET"
            out_attrs["pads"] = b_pads + e_pads
            changed = true
          end
        end
        if op_type == "MaxPool" && (out_attrs["storage_order"] || 0) != 0 && !(outputs.size > 1 && outputs[1] && !outputs[1].empty?)
          out_attrs["storage_order"] = 0
          changed = true
        end
      when "Gemm"
        if (out_attrs["transA"] || 0) != 0
          out_attrs["transA"] = 0
          insert_transpose_a = [1, 0]
          changed = true
        end
      end

      { attrs: out_attrs, insert_transpose_a: insert_transpose_a, changed: changed }
    end
  end
end
