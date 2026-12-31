# frozen_string_literal: true
# ONNX for the Ruby port of the vision front end: makes the structs of UopGen::OnnxModel (the reader) and writes them as a
# ModelProto. The bytes are those Python's protobuf writes for the same model (fields in the order of their numbers, proto2:
# repeated int64 unpacked, the *_data of a TensorProto packed), so that a model made here can be compared with one made by
# scripts/vision_*.py. docs/notes/uop-vision-ruby.md
require_relative "../targets/onnx_model"

module UopGen
  module Vision
    # What Python raises as ValueError: something of the command that is refused
    class Error < StandardError; end
    class RangeLeft < StandardError; end # OverflowError

    module Onnx
      OM = OnnxModel
      # A tensor whose numbers are written in int32_data or float_data, as helper.make_tensor does, not in raw_data
      class Typed < OM::Tensor; end

      FLOAT = 1
      UINT8 = 2
      INT8 = 3
      INT32 = 6
      INT64 = 7
      DOUBLE = 11
      TYPES = { uint8: UINT8, int8: INT8, int32: INT32, int64: INT64, float32: FLOAT, float64: DOUBLE }.freeze
      PACK = { uint8: "C*", int8: "c*", int32: "l<*", int64: "q<*", float32: "e*", float64: "E*" }.freeze

      module_function

      # inputs, outputs: names; attrs: name => Integer, Float, String, Array of those, Tensor or Graph
      def node(op, inputs, outputs, domain: "", **attrs)
        OM::Node.new(op, domain, "", inputs.dup, outputs.dup, attrs.sort_by { |k, _| k.to_s }.to_h { |k, v| [k.to_s, v] })
      end

      # numpy_helper.from_array. values: flat, in row-major order
      def tensor(name, values, dtype, dims)
        OM::Tensor.new(name, TYPES.fetch(dtype), dims, values.pack(PACK.fetch(dtype)), nil)
      end

      # helper.make_tensor
      def typed_tensor(name, values, dtype, dims)
        Typed.new(name, TYPES.fetch(dtype), dims, values.pack(PACK.fetch(dtype)), nil)
      end

      # dims: nil for an unknown shape
      def value(name, elem, dims) = OM::Value.new(name, elem, dims)

      def graph(nodes, name, inputs, outputs, initializers = [])
        OM::Graph.new(name, nodes, initializers.to_h { |t| [t.name, t] }, inputs, outputs, {})
      end

      # opsets: domain => version, in order; meta: metadata_props
      Model = Struct.new(:ir_version, :opsets, :graph, :meta)

      def model(graph, opsets, ir_version) = Model.new(ir_version, opsets, graph, {})

      # --- protobuf

      def varint(out, v)
        v &= 0xffff_ffff_ffff_ffff
        while v >= 0x80
          out << ((v & 0x7f) | 0x80)
          v >>= 7
        end
        out << v
      end

      def key(out, field, wire) = varint(out, (field << 3) | wire)

      def int(out, field, v)
        key(out, field, 0)
        varint(out, v)
      end

      def bytes(out, field, s)
        key(out, field, 2)
        varint(out, s.bytesize)
        out << s.b
      end

      def message(out, field)
        sub = "".b
        yield sub
        bytes(out, field, sub)
      end

      def write_tensor(out, t)
        t.dims.each { |d| int(out, 1, d) }
        int(out, 2, t.dtype)
        if t.is_a?(Typed)
          case t.dtype
          when FLOAT then bytes(out, 4, t.data)
          when INT32, UINT8
            packed = "".b
            t.data.unpack(t.dtype == UINT8 ? "C*" : "l<*").each { |v| varint(packed, v) }
            bytes(out, 5, packed)
          else raise Error, "a typed tensor of #{t.dtype}"
          end
          bytes(out, 8, t.name)
        else
          bytes(out, 8, t.name) unless t.name.empty? # numpy_helper.from_array without a name
          bytes(out, 9, t.data)
        end
      end

      def write_attribute(out, name, v)
        bytes(out, 1, name)
        type = case v
               when Float
                 key(out, 2, 5)
                 out << [v].pack("e")
                 1
               when Integer, true, false
                 int(out, 3, v == true ? 1 : v == false ? 0 : v)
                 2
               when String
                 bytes(out, 4, v)
                 3
               when OM::Tensor
                 message(out, 5) { |m| write_tensor(m, v) }
                 4
               when OM::Graph
                 message(out, 6) { |m| write_graph(m, v) }
                 5
               when Array # as onnx.helper types it: strings; floats, if one of the numbers is; else ints
                 if !v.empty? && v.all?(String)
                   v.each { |x| bytes(out, 9, x) }
                   8
                 elsif v.any?(Float)
                   v.each do |x|
                     key(out, 7, 5)
                     out << [x.to_f].pack("e")
                   end
                   6
                 else
                   v.each { |x| int(out, 8, x) }
                   7
                 end
               else raise Error, "an attribute #{name} of #{v.class}"
               end
        int(out, 20, type)
      end

      def write_node(out, n)
        n.inputs.each { |i| bytes(out, 1, i) }
        n.outputs.each { |o| bytes(out, 2, o) }
        bytes(out, 3, n.name) unless n.name.to_s.empty?
        bytes(out, 4, n.op_type)
        n.attrs.each { |k, v| message(out, 5) { |m| write_attribute(m, k, v) } }
        bytes(out, 7, n.domain) unless n.domain.empty?
      end

      def write_value(out, v)
        bytes(out, 1, v.name)
        message(out, 2) do |type|
          message(type, 1) do |tensor|
            int(tensor, 1, v.dtype)
            next unless v.dims

            message(tensor, 2) do |shape|
              v.dims.each { |d| message(shape, 1) { |dim| d.is_a?(Integer) ? int(dim, 1, d) : bytes(dim, 2, d) } }
            end
          end
        end
      end

      def write_graph(out, g)
        g.nodes.each { |n| message(out, 1) { |m| write_node(m, n) } }
        bytes(out, 2, g.name)
        g.initializers.each_value { |t| message(out, 5) { |m| write_tensor(m, t) } }
        g.inputs.each { |v| message(out, 11) { |m| write_value(m, v) } }
        g.outputs.each { |v| message(out, 12) { |m| write_value(m, v) } }
      end

      def serialize(model)
        out = "".b
        int(out, 1, model.ir_version)
        message(out, 7) { |m| write_graph(m, model.graph) }
        model.opsets.each do |domain, version|
          message(out, 8) do |m|
            bytes(m, 1, domain)
            int(m, 2, version)
          end
        end
        model.meta.each do |k, v|
          message(out, 14) do |m|
            bytes(m, 1, k)
            bytes(m, 2, v)
          end
        end
        out
      end
    end
  end
end
