# frozen_string_literal: true
# A small ONNX ModelProto reader in Ruby (no protobuf gem): the graph's nodes, attributes, initializers (raw, typed or external
# data), inputs and outputs with their static shapes, and the opset imports. Enough for code generators that start from a model
# onnxsim has simplified (scripts/uopgen/targets/onnx_dsp.rb). Unknown fields are skipped.
module UopGen
  module OnnxModel
    class Error < StandardError; end

    # TensorProto.DataType
    FLOAT = 1
    UINT8 = 2
    INT8 = 3
    INT32 = 6
    INT64 = 7
    FLOAT16 = 10
    DOUBLE = 11
    ELEM_BYTES = { FLOAT => 4, UINT8 => 1, INT8 => 1, INT32 => 4, INT64 => 8, FLOAT16 => 2, DOUBLE => 8 }.freeze

    # data: the little-endian bytes (raw_data's layout). A large tensor in an external data file is read from the file each time
    # its data is asked for (external: [path, offset, length]), so a multi-GB model's weights are not all held at once
    Tensor = Struct.new(:name, :dtype, :dims, :data, :external) do
      def size = dims.reduce(1, :*)
      def nbytes = self[:data] ? self[:data].bytesize : external[2]

      def data
        self[:data] || (external && File.open(external[0], "rb") { |io| io.seek(external[1]); io.read(external[2]) })
      end
    end
    EXTERNAL_LAZY_BYTES = 1 << 20 # external tensors from this size on are read when used, smaller ones at load
    Value = Struct.new(:name, :dtype, :dims) # dims: Integer, or a String for a symbolic dimension
    Node = Struct.new(:op_type, :domain, :name, :inputs, :outputs, :attrs) do
      def [](key) = attrs[key]
    end
    Graph = Struct.new(:name, :nodes, :initializers, :inputs, :outputs, :value_info)
    Model = Struct.new(:ir_version, :opsets, :graph)

    # protobuf wire format: [field, wire type, value] (varint Integer, or the bytes of a length-delimited / fixed field)
    class Reader
      def initialize(bytes)
        @b = bytes.b
        @p = 0
      end

      def varint
        v = 0
        shift = 0
        loop do
          byte = @b.getbyte(@p) or raise Error, "truncated varint"
          @p += 1
          v |= (byte & 0x7f) << shift
          return v if byte < 0x80

          shift += 7
        end
      end

      def each
        while @p < @b.bytesize
          key = varint
          field, wire = key >> 3, key & 7
          val = case wire
                when 0 then varint
                when 1 then take(8)
                when 2 then take(varint)
                when 5 then take(4)
                else raise Error, "unsupported wire type #{wire}"
                end
          yield field, wire, val
        end
      end

      def done? = @p >= @b.bytesize

      def take(n)
        raise Error, "truncated field" if @p + n > @b.bytesize

        s = @b.byteslice(@p, n)
        @p += n
        s
      end

      def self.varints(bytes)
        r = new(bytes)
        out = []
        out << r.varint until r.done?
        out
      end
    end

    def self.signed64(v) = v >= (1 << 63) ? v - (1 << 64) : v

    # repeated int64 fields arrive packed (wire 2) or one by one (wire 0)
    def self.push_ints(acc, wire, val)
      wire == 2 ? acc.concat(Reader.varints(val).map { |v| signed64(v) }) : acc << signed64(val)
    end

    # path: the .onnx file (its directory holds external data); or bytes with dir
    def self.load(path) = parse(File.binread(path), File.dirname(path))

    def self.parse(bytes, dir = ".")
      ir = 0
      opsets = {}
      graph = nil
      Reader.new(bytes).each do |f, _w, v|
        case f
        when 1 then ir = v
        when 7 then graph = parse_graph(v, dir)
        when 8
          dom = ""
          ver = 0
          Reader.new(v).each { |g, _, x| g == 1 ? dom = x.force_encoding("UTF-8") : (ver = x if g == 2) }
          opsets[dom] = ver
        end
      end
      raise Error, "no graph" unless graph

      Model.new(ir, opsets, graph)
    end

    def self.parse_graph(bytes, dir)
      g = Graph.new("", [], {}, [], [], {})
      Reader.new(bytes).each do |f, _w, v|
        case f
        when 1 then g.nodes << parse_node(v, dir)
        when 2 then g.name = v.force_encoding("UTF-8")
        when 5 then (t = parse_tensor(v, dir)) && g.initializers[t.name] = t
        when 11 then g.inputs << parse_value(v)
        when 12 then g.outputs << parse_value(v)
        when 13 then (x = parse_value(v)) && g.value_info[x.name] = x
        end
      end
      # graph inputs that are initializers too (older exporters) are not inputs to feed
      g.inputs.reject! { |x| g.initializers.key?(x.name) }
      g
    end

    def self.parse_node(bytes, dir)
      n = Node.new("", "", "", [], [], {})
      Reader.new(bytes).each do |f, _w, v|
        case f
        when 1 then n.inputs << v.force_encoding("UTF-8")
        when 2 then n.outputs << v.force_encoding("UTF-8")
        when 3 then n.name = v.force_encoding("UTF-8")
        when 4 then n.op_type = v.force_encoding("UTF-8")
        when 5 then (k, x = parse_attr(v, dir)) && n.attrs[k] = x
        when 7 then n.domain = v.force_encoding("UTF-8")
        end
      end
      n.domain = "" if n.domain == "ai.onnx"
      n
    end

    def self.parse_attr(bytes, dir)
      name = nil
      type = nil
      vals = { f: nil, i: nil, s: nil, t: nil, g: nil, floats: [], ints: [], strings: [] }
      Reader.new(bytes).each do |f, w, v|
        case f
        when 1 then name = v.force_encoding("UTF-8")
        when 2 then vals[:f] = v.unpack1("e")
        when 3 then vals[:i] = signed64(v)
        when 4 then vals[:s] = v
        when 5 then vals[:t] = parse_tensor(v, dir)
        when 6 then vals[:g] = parse_graph(v, dir)
        when 7 then w == 2 ? vals[:floats].concat(v.unpack("e*")) : vals[:floats] << v.unpack1("e")
        when 8 then push_ints(vals[:ints], w, v)
        when 9 then vals[:strings] << v
        when 20 then type = v
        end
      end
      # AttributeProto.AttributeType: FLOAT 1, INT 2, STRING 3, TENSOR 4, GRAPH 5, FLOATS 6, INTS 7, STRINGS 8
      val = case type
            when 1 then vals[:f]
            when 2 then vals[:i]
            when 3 then vals[:s]
            when 4 then vals[:t]
            when 5 then vals[:g]
            when 6 then vals[:floats]
            when 7 then vals[:ints]
            when 8 then vals[:strings]
            else vals[:i] || vals[:f] || vals[:s] || vals[:t] || (vals[:ints].empty? ? vals[:floats] : vals[:ints])
            end
      [name, val]
    end

    def self.parse_tensor(bytes, dir)
      t = Tensor.new("", 0, [], nil)
      typed = { 4 => [], 5 => [], 7 => [], 10 => [] }
      ext = {}
      Reader.new(bytes).each do |f, w, v|
        case f
        when 1 then push_ints(t.dims, w, v)
        when 2 then t.dtype = v
        when 4 then w == 2 ? typed[4].concat(v.unpack("e*")) : typed[4] << v.unpack1("e")
        when 5, 7 then push_ints(typed[f], w, v)
        when 10 then w == 2 ? typed[10].concat(v.unpack("E*")) : typed[10] << v.unpack1("E")
        when 8 then t.name = v.force_encoding("UTF-8")
        when 9 then t.data = v
        when 13
          k = nil
          x = nil
          Reader.new(v).each { |g, _, y| g == 1 ? k = y.force_encoding("UTF-8") : (x = y.force_encoding("UTF-8") if g == 2) }
          ext[k] = x
        end
      end
      if t[:data].nil? && ext["location"]
        len = ext["length"]&.to_i || t.size * ELEM_BYTES.fetch(t.dtype)
        t.external = [File.join(dir, ext["location"]), ext.fetch("offset", "0").to_i, len]
        t.data = t.data unless len >= EXTERNAL_LAZY_BYTES
      end
      t.data = typed_bytes(t, typed) if t[:data].nil? && t.external.nil?
      t
    end

    # float_data / int32_data / int64_data / double_data -> the raw_data layout
    def self.typed_bytes(t, typed)
      case t.dtype
      when FLOAT then typed[4].pack("e*")
      when DOUBLE then typed[10].pack("E*")
      when INT64 then typed[7].pack("q<*")
      when INT32 then typed[5].pack("l<*")
      when UINT8 then typed[5].pack("C*")
      when INT8 then typed[5].pack("c*")
      when FLOAT16 then typed[5].pack("v*") # int32_data holds the binary16 bits
      else raise Error, "tensor #{t.name}: data type #{t.dtype} without raw_data"
      end
    end

    def self.parse_value(bytes)
      x = Value.new("", 0, [])
      Reader.new(bytes).each do |f, _w, v|
        case f
        when 1 then x.name = v.force_encoding("UTF-8")
        when 2
          Reader.new(v).each do |g, _, tt|
            next unless g == 1 # tensor_type

            Reader.new(tt).each do |h, _, y|
              if h == 1 then x.dtype = y
              elsif h == 2
                Reader.new(y).each do |_d, _, dim|
                  val = nil
                  Reader.new(dim).each { |k, _, z| val = k == 1 ? signed64(z) : z.force_encoding("UTF-8") }
                  x.dims << val
                end
              end
            end
          end
        end
      end
      x
    end
  end
end
