# frozen_string_literal: true
# Pure-Ruby ONNX protobuf wire-format reader and in-place initializer patcher
# for compiled Axera `.axmodel` / `.axmodel.gz` files (zero Python/protobuf dependency).
#
# Preserves every unrelated ModelProto, GraphProto, NodeProto, value_info, and
# TensorProto field verbatim (critical for AX650 `neu mode` models whose
# out-of-band `npu_params`, `npu_dyn_params`, and `*_neu` initializers + value_info
# are stripped by generic ONNX graph rewriters).
require "zlib"

module UopGen
  module AxeraAxmodel
    class Error < StandardError; end

    # ONNX protobuf field numbers
    MODEL_GRAPH_FIELD = 7
    GRAPH_NODE_FIELD = 1
    GRAPH_INITIALIZER_FIELD = 5
    TENSOR_DIMS_FIELD = 1
    TENSOR_DATA_TYPE_FIELD = 2
    TENSOR_NAME_FIELD = 8
    TENSOR_RAW_DATA_FIELD = 9
    NODE_OP_TYPE_FIELD = 4

    # Wire types
    WT_VARINT = 0
    WT_64BIT = 1
    WT_LEN = 2
    WT_32BIT = 5

    def self.encode_varint(n)
      raise Error, "negative varint not supported: #{n}" if n < 0

      out = +"".b
      loop do
        b = n & 0x7f
        n >>= 7
        if n.zero?
          out << b.chr
          break
        else
          out << (b | 0x80).chr
        end
      end
      out
    end

    def self.decode_varint(buf, pos)
      val = 0
      shift = 0
      loop do
        raise Error, "truncated varint at #{pos}" if pos >= buf.bytesize

        b = buf.getbyte(pos)
        pos += 1
        val |= (b & 0x7f) << shift
        return [val, pos] if (b & 0x80).zero?

        shift += 7
        raise Error, "varint overflow" if shift > 63
      end
    end

    def self.encode_tag(field, wire)
      encode_varint((field << 3) | wire)
    end

    def self.encode_len_field(field, bytes)
      b = bytes.b
      encode_tag(field, WT_LEN) + encode_varint(b.bytesize) + b
    end

    # Parses raw protobuf message into array of { field:, wire:, value:, raw: } preserving exact wire bytes.
    def self.parse_fields(buf)
      b = buf.b
      pos = 0
      out = []
      while pos < b.bytesize
        start = pos
        tag, pos = decode_varint(b, pos)
        field = tag >> 3
        wire = tag & 7
        case wire
        when WT_VARINT
          val, pos = decode_varint(b, pos)
        when WT_64BIT
          raise Error, "truncated 64-bit field at #{pos}" if pos + 8 > b.bytesize

          val = b.byteslice(pos, 8)
          pos += 8
        when WT_LEN
          len, pos = decode_varint(b, pos)
          raise Error, "truncated length-delimited field at #{pos}" if pos + len > b.bytesize

          val = b.byteslice(pos, len)
          pos += len
        when WT_32BIT
          raise Error, "truncated 32-bit field at #{pos}" if pos + 4 > b.bytesize

          val = b.byteslice(pos, 4)
          pos += 4
        else
          raise Error, "unsupported protobuf wire type #{wire} at #{start}"
        end
        out << { field: field, wire: wire, value: val, raw: b.byteslice(start, pos - start) }
      end
      out
    end

    def self.serialize_fields(fields)
      fields.map { |f| f[:raw] }.join.b
    end

    def self.tensor_info(tensor_bytes)
      fields = parse_fields(tensor_bytes)
      name = nil
      raw_data = "".b
      data_type = nil
      dims = []
      fields.each do |f|
        case f[:field]
        when TENSOR_NAME_FIELD then name = f[:value].force_encoding("UTF-8") if f[:wire] == WT_LEN
        when TENSOR_RAW_DATA_FIELD then raw_data = f[:value] if f[:wire] == WT_LEN
        when TENSOR_DATA_TYPE_FIELD then data_type = f[:value] if f[:wire] == WT_VARINT
        when TENSOR_DIMS_FIELD
          if f[:wire] == WT_VARINT
            dims << f[:value]
          elsif f[:wire] == WT_LEN
            p2 = 0
            while p2 < f[:value].bytesize
              d, p2 = decode_varint(f[:value], p2)
              dims << d
            end
          end
        end
      end
      { name: name, dims: dims, data_type: data_type, raw_data: raw_data }
    end

    # Rewrites a TensorProto's raw_data (and updates 1-D byte dims when update_dims is true).
    def self.rewrite_tensor_raw_data(tensor_bytes, new_raw, update_dims: true)
      nb = new_raw.b
      fields = parse_fields(tensor_bytes)
      out = []
      wrote_raw = false
      wrote_dims = false

      fields.each do |f|
        if f[:field] == TENSOR_RAW_DATA_FIELD && f[:wire] == WT_LEN
          out << encode_len_field(TENSOR_RAW_DATA_FIELD, nb) unless wrote_raw
          wrote_raw = true
        elsif update_dims && f[:field] == TENSOR_DIMS_FIELD
          unless wrote_dims
            out << (encode_tag(TENSOR_DIMS_FIELD, WT_VARINT) + encode_varint(nb.bytesize))
            wrote_dims = true
          end
        else
          out << f[:raw]
        end
      end
      out << encode_len_field(TENSOR_RAW_DATA_FIELD, nb) unless wrote_raw
      out.join.b
    end

    # Reads `.axmodel` or `.axmodel.gz` file into raw ModelProto bytes.
    def self.read_file(path)
      if path.end_with?(".gz")
        Zlib::GzipReader.open(path) { |gz| gz.read.b }
      else
        File.binread(path)
      end
    end

    def self.write_file(path, model_bytes)
      if path.end_with?(".gz")
        Zlib::GzipWriter.open(path) { |gz| gz.write(model_bytes.b) }
      else
        File.binwrite(path, model_bytes.b)
      end
    end

    # Extracts { op_types: [...], initializers: { name => { dims:, data_type:, raw_data: } } }.
    def self.inspect_model(model_bytes)
      m_fields = parse_fields(model_bytes)
      g_field = m_fields.find { |f| f[:field] == MODEL_GRAPH_FIELD && f[:wire] == WT_LEN }
      raise Error, "ModelProto has no GraphProto (field 7)" unless g_field

      op_types = []
      inits = {}
      parse_fields(g_field[:value]).each do |f|
        if f[:field] == GRAPH_NODE_FIELD && f[:wire] == WT_LEN
          nf = parse_fields(f[:value]).find { |x| x[:field] == NODE_OP_TYPE_FIELD && x[:wire] == WT_LEN }
          op_types << nf[:value].force_encoding("UTF-8") if nf
        elsif f[:field] == GRAPH_INITIALIZER_FIELD && f[:wire] == WT_LEN
          ti = tensor_info(f[:value])
          inits[ti[:name]] = ti if ti[:name]
        end
      end
      { op_types: op_types, initializers: inits }
    end

    # Returns new ModelProto bytes with named initializers' raw_data replaced (Hash: { name => bytes }).
    def self.patch_initializers(model_bytes, replacements, update_dims: true)
      want = replacements.transform_keys(&:to_s)
      found = {}
      m_fields = parse_fields(model_bytes)
      g_idx = m_fields.index { |f| f[:field] == MODEL_GRAPH_FIELD && f[:wire] == WT_LEN }
      raise Error, "ModelProto has no GraphProto (field 7)" unless g_idx

      g_fields = parse_fields(m_fields[g_idx][:value])
      new_g_raw = g_fields.map do |f|
        if f[:field] == GRAPH_INITIALIZER_FIELD && f[:wire] == WT_LEN
          ti = tensor_info(f[:value])
          if ti[:name] && want.key?(ti[:name])
            found[ti[:name]] = true
            patched_t = rewrite_tensor_raw_data(f[:value], want[ti[:name]], update_dims: update_dims)
            encode_len_field(GRAPH_INITIALIZER_FIELD, patched_t)
          else
            f[:raw]
          end
        else
          f[:raw]
        end
      end.join.b

      missing = want.keys - found.keys
      raise Error, "initializers not found in model: #{missing.inspect}" unless missing.empty?

      m_fields.each_with_index.map do |f, idx|
        idx == g_idx ? encode_len_field(MODEL_GRAPH_FIELD, new_g_raw) : f[:raw]
      end.join.b
    end

    # Builds a minimal synthetic ModelProto for testing (one node + named UINT8 initializers).
    def self.build_synthetic_model(op_type: "neu mode", initializers: {})
      node_bytes = encode_len_field(NODE_OP_TYPE_FIELD, op_type)
      graph_parts = [encode_len_field(GRAPH_NODE_FIELD, node_bytes)]
      initializers.each do |name, raw|
        rb = raw.b
        t_bytes = encode_tag(TENSOR_DIMS_FIELD, WT_VARINT) + encode_varint(rb.bytesize) +
                  encode_tag(TENSOR_DATA_TYPE_FIELD, WT_VARINT) + encode_varint(2) + # UINT8 = 2
                  encode_len_field(TENSOR_NAME_FIELD, name.to_s) +
                  encode_len_field(TENSOR_RAW_DATA_FIELD, rb)
        graph_parts << encode_len_field(GRAPH_INITIALIZER_FIELD, t_bytes)
      end
      encode_len_field(MODEL_GRAPH_FIELD, graph_parts.join.b)
    end
  end
end
