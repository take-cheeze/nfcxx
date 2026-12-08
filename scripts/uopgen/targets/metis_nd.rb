# frozen_string_literal: true
# Small dense arrays and the blob files of the Metis generator (metis_lower.rb, metis_emit.rb): just what the lowering
# and the weight packers need, with numpy's dtypes and C order, so the outputs compare byte for byte with the Python
# generator the Ruby one is a port of (~/layerprof/mtg: lower.py, metis.py).
#
# Blob files: NAME.json holds the document and {"tensors": {key: {"dtype", "shape", "offset"}}}, NAME.bin the
# little-endian C-order bytes (each tensor 8-byte aligned). In the document a tensor is {"t": key}, a LUT
# {"lut": key} (its packed 64-float table) and a numpy float32 scalar {"f32": value}.
require "json"

module UopGen
  module MetisGen
    class Error < StandardError; end

    PACK = { "int8" => "c*", "uint8" => "C*", "bool" => "C*", "int32" => "l<*", "int64" => "q<*",
             "float32" => "e*", "float64" => "E*" }.freeze
    SIZE = { "int8" => 1, "uint8" => 1, "bool" => 1, "int32" => 4, "int64" => 8, "float32" => 4, "float64" => 8 }.freeze

    module_function

    # IEEE single rounding of a Float (round to nearest even), as numpy's astype(np.float32).
    def f32(x) = [x].pack("e").unpack1("e")

    # rf18_np: round a float32 to 10 explicit mantissa bits (ties to even), the DPU's float18.
    def rf18(x)
      u = [x].pack("e").unpack1("L<")
      u = (u + 0xFFF + ((u >> 13) & 1)) & 0xFFFFE000 & 0xFFFFFFFF
      [u].pack("L<").unpack1("e")
    end

    # numpy's rint / round: half to even.
    def rint(x) = x.round(half: :even)

    def ceil64(c) = -(-c / 64) * 64

    # Python's repr of a float (as an f-string's !r writes it into the program).
    def py_repr(x)
      x = x.to_f
      return x.negative? ? "-inf" : "inf" if x.infinite?
      return "nan" if x.nan?
      return x.to_s if x.zero? # "0.0" / "-0.0"
      # Ruby's to_s has the shortest round-trip digits (as Python's repr) but its own notation thresholds
      neg = x.negative?
      s = x.abs.to_s
      mant, e = s.split("e")
      ip, fp = mant.split(".")
      digits = (ip + fp.to_s)
      exp = ip.size - 1 + e.to_i # value = d.ddd * 10^exp, before stripping leading zeros
      lead = digits.index(/[1-9]/)
      digits = digits[lead..].sub(/0+\z/, "")
      exp -= lead
      body =
        if exp >= -4 && exp < 16
          if exp >= 0
            i = digits[0, exp + 1].ljust(exp + 1, "0")
            f = digits[(exp + 1)..].to_s
            "#{i}.#{f.empty? ? "0" : f}"
          else
            "0.#{"0" * (-exp - 1)}#{digits}"
          end
        else
          m = digits.size > 1 ? "#{digits[0]}.#{digits[1..]}" : digits
          "#{m}e#{exp.negative? ? "-" : "+"}#{exp.abs.to_s.rjust(2, "0")}"
        end
      neg ? "-#{body}" : body
    end

    # Python's repr of a value written into the program with {...}: int, bool, str
    def py_lit(v)
      case v
      when true then "True"
      when false then "False"
      when nil then "None"
      when Float then py_repr(v)
      else v.to_s
      end
    end

    # A dense C-order array. Float arrays hold Floats that are exact in their dtype (the caller rounds with f32).
    class ND
      attr_reader :dtype, :shape, :data

      def initialize(dtype, shape, data = nil)
        raise Error, "dtype #{dtype}" unless PACK.key?(dtype)
        @dtype, @shape = dtype, shape.map(&:to_i)
        n = @shape.reduce(1, :*)
        @data = data || Array.new(n, float? ? 0.0 : 0)
        raise Error, "#{dtype}#{@shape}: #{@data.size} values" unless @data.size == n
      end

      def self.zeros(dtype, shape) = new(dtype, shape)

      def self.full(dtype, shape, v) = new(dtype, shape, Array.new(shape.reduce(1, :*), v))

      def self.arange(n) = new("int64", [n], (0...n).to_a)

      def float? = @dtype.start_with?("float")

      def size = @data.size

      def ndim = @shape.size

      def copy = ND.new(@dtype, @shape.dup, @data.dup)

      def reshape(*s)
        s = s.flatten
        if (i = s.index(-1))
          rest = s.each_with_index.reject { |_, j| j == i }.map(&:first).reduce(1, :*)
          s = s.dup
          s[i] = size / rest
        end
        ND.new(@dtype, s, @data.dup)
      end

      def strides
        st = Array.new(ndim, 1)
        (ndim - 2).downto(0) { |i| st[i] = st[i + 1] * @shape[i + 1] }
        st
      end

      def offset(idx)
        st = strides
        idx.each_with_index.sum { |v, i| v * st[i] }
      end

      def [](*idx) = @data[offset(idx)]

      def []=(*idx, v)
        @data[offset(idx)] = v
      end

      # the sub-array at a leading index (a copy), e.g. w.row(o) of a (Co, Ci, kh, kw) weight
      def row(i)
        n = size / @shape[0]
        ND.new(@dtype, @shape[1..], @data[i * n, n])
      end

      # leading-axis slice [a, b) (a copy)
      def rows(a, b)
        n = @shape[0].zero? ? 0 : size / @shape[0]
        ND.new(@dtype, [b - a] + @shape[1..], @data[a * n, (b - a) * n])
      end

      def transpose(*perm)
        perm = perm.flatten
        nshape = perm.map { |p| @shape[p] }
        st = strides
        pst = perm.map { |p| st[p] }
        out = Array.new(size)
        nd = nshape.size
        return ND.new(@dtype, nshape, @data.dup) if nd.zero?
        idx = Array.new(nd, 0)
        src = 0
        last = nd - 1
        inner = nshape[last]
        ist = pst[last]
        k = 0
        total = size
        while k < total
          s = src
          j = 0
          while j < inner
            out[k] = @data[s]
            k += 1
            s += ist
            j += 1
          end
          # advance the outer odometer
          d = last - 1
          while d >= 0
            idx[d] += 1
            src += pst[d]
            break if idx[d] < nshape[d]
            src -= pst[d] * nshape[d]
            idx[d] = 0
            d -= 1
          end
          break if d.negative?
        end
        ND.new(@dtype, nshape, out)
      end

      def any? = @data.any? { |v| v != 0 }

      def max = @data.max

      def ==(other) = other.is_a?(ND) && other.dtype == @dtype && other.shape == @shape && other.data == @data

      def inspect = "ND(#{@dtype}#{@shape})"
    end

    # A DPU LUT: its packed table (64 float32: 16 delimiters, 16 slopes, 16 offsets, 16 zero).
    LUT = Struct.new(:table) do
      def ==(other) = other.is_a?(LUT) && other.table == table
    end

    class Blob
      def initialize
        @parts = []
        @meta = {}
        @size = 0
      end

      def put(key, nd)
        raise Error, "duplicate tensor #{key}" if @meta.key?(key)
        @meta[key] = { "dtype" => nd.dtype, "shape" => nd.shape, "offset" => @size }
        b = nd.data.pack(PACK.fetch(nd.dtype))
        @parts << b
        @size += b.bytesize
        pad = -@size % 8
        @parts << ("\0" * pad)
        @size += pad
        { "t" => key }
      end

      # value -> JSON value (ND / LUT into the blob); keys starting with "_" are private to the Ruby side
      def enc(key, v)
        case v
        when ND then put(key, v)
        when LUT then { "lut" => put(key, v.table)["t"] }
        when Hash then v.reject { |k, _| k.to_s.start_with?("_") }.to_h { |k, x| [k.to_s, enc("#{key}.#{k}", x)] }
        when Array then v.each_with_index.map { |x, i| enc("#{key}.#{i}", x) }
        else v
        end
      end

      def write(dir, name, doc)
        Dir.mkdir(dir) unless Dir.exist?(dir)
        File.binwrite(File.join(dir, "#{name}.bin"), @parts.join)
        File.write(File.join(dir, "#{name}.json"), JSON.pretty_generate(doc.merge("tensors" => @meta)))
      end
    end

    # Reads NAME.json + NAME.bin; decode turns {"t"}, {"lut"}, {"f32"} into ND / LUT / Float.
    class BlobReader
      attr_reader :doc

      def initialize(dir, name)
        @doc = JSON.parse(File.read(File.join(dir, "#{name}.json")))
        @bin = File.binread(File.join(dir, "#{name}.bin"))
        @meta = @doc["tensors"]
      end

      def tensor(key)
        m = @meta.fetch(key)
        n = m["shape"].reduce(1, :*)
        bytes = @bin.byteslice(m["offset"], n * SIZE.fetch(m["dtype"]))
        ND.new(m["dtype"], m["shape"], bytes.unpack(PACK.fetch(m["dtype"])))
      end

      def decode(v)
        case v
        when Hash
          return tensor(v["t"]) if v.size == 1 && v.key?("t")
          return LUT.new(tensor(v["lut"])) if v.size == 1 && v.key?("lut")
          return v["f32"].to_f if v.size == 1 && v.key?("f32")
          v.transform_values { |x| decode(x) }
        when Array then v.map { |x| decode(x) }
        else v
        end
      end
    end
  end
end
