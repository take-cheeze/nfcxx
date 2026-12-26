# frozen_string_literal: true
# What every generator that starts from an ONNX graph asks of it, whatever its target: the numbers in a constant, how often a value is used,
# how a tensor is quantized, and the window of a convolution or pooling with its padding resolved. The file's reader is onnx_model.rb; what a
# target makes of the operators is its own. docs/notes/uop-onnx-graph.md
require_relative "onnx_model"

module UopGen
  module OnnxGraph
    OM = OnnxModel
    # What the graph has that is not handled here. The generators have errors of their own, with the name of the node
    class Error < ArgumentError; end

    # TensorProto.DataType -> the String#unpack format of its numbers (FLOAT16: of its bits)
    FORMATS = { OM::FLOAT => "e*", OM::DOUBLE => "E*", OM::INT8 => "c*", OM::UINT8 => "C*", OM::INT32 => "l<*", OM::INT64 => "q<*",
                OM::FLOAT16 => "v*" }.freeze

    # A constant's numbers. scale: nil, or it is quantized: data times one scale, or the scale of its index of axis (the zero point is taken off)
    Const = Struct.new(:dims, :data, :scale, :axis, :dtype) do
      def floats
        return data if scale.nil?
        return data.map { |v| v * scale[0] } if scale.size == 1

        inner = dims[axis + 1..].reduce(1, :*)
        n = dims[axis]
        data.each_with_index.map { |v, i| v * scale[i / inner % n] }
      end
    end

    # real = (stored - zero) * scale. scales, zeros: one, or one for each index of an axis; dtype: the stored numbers'
    Quant = Struct.new(:scales, :zeros, :dtype)

    # A convolution's or pooling's window, a number for each spatial axis. begins, ends: the padding (without what ceil_mode adds)
    Window = Struct.new(:kernel, :strides, :dilations, :begins, :ends) do
      def pads = begins + ends # as the attribute has them
    end

    module_function

    # the bits of a binary16 number -> Float
    def half(bits)
      e, m = (bits >> 10) & 31, bits & 1023
      v = if e.zero? then m * 2.0**-24
          elsif e == 31 then m.zero? ? Float::INFINITY : Float::NAN
          else (1 + m / 1024.0) * 2.0**(e - 15)
          end
      bits[15] == 1 ? -v : v
    end

    # OnnxModel::Tensor -> Const. Its data is frozen: all who ask for the constant get the same
    def const(tensor)
      format = FORMATS[tensor.dtype] or raise Error, "#{tensor.name}: data type #{tensor.dtype}"
      data = tensor.data.unpack(format)
      data.map! { |b| half(b) } if tensor.dtype == OM::FLOAT16
      Const.new(tensor.dims, data.freeze, nil, nil, tensor.dtype)
    end

    # auto_pad VALID, SAME_UPPER or SAME_LOWER -> [[at the begin of each axis], [at the end]]
    def same_pads(auto_pad, spatial, kernel, strides = nil, dilations = nil)
      nd = kernel.size
      return [[0] * nd, [0] * nd] if auto_pad == "VALID"
      raise Error, "auto_pad #{auto_pad}" unless %w[SAME_UPPER SAME_LOWER].include?(auto_pad)

      strides ||= [1] * nd
      dilations ||= [1] * nd
      less, more = Array.new(nd) do |i|
        steps = (spatial[i] + strides[i] - 1) / strides[i]
        all = [(steps - 1) * strides[i] + (kernel[i] - 1) * dilations[i] + 1 - spatial[i], 0].max
        [all / 2, all - all / 2]
      end.transpose
      auto_pad == "SAME_UPPER" ? [less, more] : [more, less]
    end

    # node: a Conv or a pooling. spatial: its input's rows, columns, ...; kernel: the weights' for a Conv without kernel_shape
    def window(node, spatial, kernel = node["kernel_shape"])
      nd = kernel.size
      strides, dilations = node["strides"] || [1] * nd, node["dilations"] || [1] * nd
      auto = node["auto_pad"].to_s
      begins, ends = if ["", "NOTSET"].include?(auto)
                       all = node["pads"] || [0] * (2 * nd)
                       raise Error, "pads #{all} for a kernel of #{kernel}" unless all.size == 2 * nd

                       [all.first(nd), all.last(nd)]
                     else same_pads(auto, spatial, kernel, strides, dilations)
                     end
      Window.new(kernel, strides, dilations, begins, ends)
    end

    # The constants of a graph by name: its initializers, and what its Constant nodes hold
    class Constants
      def initialize(graph)
        @tensors = graph.initializers.dup
        graph.nodes.each { |n| @tensors[n.outputs[0]] = n["value"] if n.op_type == "Constant" && n["value"].is_a?(OM::Tensor) }
        @read = {}
      end

      def key?(name) = !(@read[name] || @tensors[name]).nil?
      def tensor(name) = @tensors[name]

      # Const, or nil: it is not a constant
      def [](name)
        return nil if name.nil? || name.empty?

        @read[name] ||= (t = @tensors[name]) && OnnxGraph.const(t)
      end

      # what a generator worked out itself
      def []=(name, const)
        @read[name] = const
      end

      # the scale and the zero point that a node names -> Quant. dtype: of the stored numbers if it names no zero point
      def quant(scale, zero, dtype = OM::UINT8)
        s = self[scale] or raise Error, "the scale #{scale} is not a constant"
        return Quant.new(s.data, [0], dtype) if zero.to_s.empty?

        z = self[zero] or raise Error, "the zero point #{zero} is not a constant"
        Quant.new(s.data, z.data, z.dtype || dtype)
      end

      # the result of a QuantizeLinear of a constant, nil: it is not of one. Stored numbers without a scale, as an initializer has them
      def quantized(node)
        c = self[node.inputs[0]] or return nil
        q = quant(node.inputs[1], node.inputs[2])
        least, most = { OM::UINT8 => [0, 255], OM::INT8 => [-128, 127] }[q.dtype]
        raise Error, "to data type #{q.dtype}: only 8 bits" unless least

        each = along(node, c, q)
        data = c.floats.each_with_index.map { |v, i| ((v / q.scales[each.call(i, q.scales)]).round(half: :even) + q.zeros[each.call(i, q.zeros)]).clamp(least, most) }
        Const.new(c.dims, data.freeze, nil, nil, q.dtype)
      end

      # the result of a DequantizeLinear of a constant, nil: it is not of one
      def dequantized(node)
        c = self[node.inputs[0]] or return nil
        q = quant(node.inputs[1], node.inputs[2], c.dtype)
        each = along(node, c, q)
        data = q.zeros.all?(&:zero?) ? c.data : c.data.each_with_index.map { |v, i| v - q.zeros[each.call(i, q.zeros)] }
        Const.new(c.dims, data, q.scales, q.scales.size == 1 ? nil : axis_of(node, c), c.dtype)
      end

      private

      def axis_of(node, const) = (node["axis"] || 1) % [const.dims.size, 1].max

      # -> which of the scales (or zero points) the i-th number has
      def along(node, const, quant)
        axis = axis_of(node, const)
        s, z = quant.scales.size, quant.zeros.size
        raise Error, "a constant's scales of #{s}, zero points of #{z}" unless [1, const.dims[axis]].include?(s) && [1, s].include?(z)

        inner = (const.dims[axis + 1..] || []).reduce(1, :*)
        ->(i, list) { list.size == 1 ? 0 : i / inner % list.size }
      end
    end

    # value -> how many nodes read it, and one more for each time the graph returns it
    def uses(graph)
      uses = Hash.new(0)
      graph.nodes.each { |n| n.inputs.uniq.each { |i| uses[i] += 1 } }
      graph.outputs.each { |o| uses[o.name] += 1 }
      uses
    end
  end
end
