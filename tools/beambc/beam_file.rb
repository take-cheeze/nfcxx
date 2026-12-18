# frozen_string_literal: true

# Reader and writer of BEAM files (OTP's BEAM_FORMAT_NUMBER 0): the IFF chunks, the atom, import, export, local, fun and
# literal tables, and the generic instructions of the Code chunk with their compact-term operands. The format is the one
# erts's beam_file.c reads (docs/notes/beam-pathb.md, "What a .beam file gives the lowerer").
#
# An operand is a small array whose first element names its kind:
#   [:u, n]        an unsigned number (an arity, a count, a label of func_info)
#   [:i, n]        an integer
#   [:a, n]        an atom, n an index into the atom table (0 is nil, the empty list)
#   [:x, n] [:y, n]            registers; [:xt, n, t] [:yt, n, t] with an index t into the Type chunk
#   [:f, n]        a label (0: none)
#   [:h, n]        a character
#   [:list, ops]   an operand list (the extended tag 1), its elements operands
#   [:alloc, [[kind, n], ...]]  an allocation list (kind 0 words, 1 floats, 2 funs)
#   [:fr, n]       a floating point register
#   [:lit, n]      a literal, n an index into the literal table
# An instruction is [opcode, name, [operands]].
require "zlib"
require_relative "genop_table"

module Beambc
  class FormatError < StandardError; end

  TAG_NAMES = %i[u i a x y f h z].freeze

  # The compact term reader/writer of the Code chunk.
  module Compact
    module_function

    # Returns [tag, value] where tag is 0..7 and value a (possibly large, possibly negative for tag 1) integer.
    def read_tagged(s, pos)
      b = s.getbyte(pos) or raise FormatError, "truncated term"
      pos += 1
      tag = b & 7
      if b & 0x08 == 0
        [tag, b >> 4, pos]
      elsif b & 0x10 == 0
        e = s.getbyte(pos) or raise FormatError, "truncated term"
        [tag, ((b >> 5) << 8) | e, pos + 1]
      else
        code = b >> 5
        if code < 7
          count = code + 2
        else
          t, n, pos = read_tagged(s, pos)
          raise FormatError, "bad size prefix" unless t.zero?

          count = n + 9
        end
        raw = s.byteslice(pos, count)
        raise FormatError, "truncated term" if raw.nil? || raw.bytesize < count

        v = raw.unpack("C*").inject(0) { |a, x| (a << 8) | x }
        v -= 1 << (8 * count) if tag == 1 && raw.getbyte(0) >= 0x80
        [tag, v, pos + count]
      end
    end

    def write_tagged(tag, v)
      return [(v << 4) | tag].pack("C") if v >= 0 && v < 16
      return [((v >> 8) << 5) | 0x08 | tag, v & 0xff].pack("CC") if v >= 0 && v < 0x800

      n = 1
      if v >= 0
        n += 1 while v >= (1 << (8 * n - 1)) # the compiler keeps the top bit clear for every tag, as for a signed value
      else
        n += 1 while v < -(1 << (8 * n - 1))
      end
      n = 2 if n < 2
      w = v.negative? ? v + (1 << (8 * n)) : v
      bytes = (0...n).map { |i| (w >> (8 * (n - 1 - i))) & 0xff }
      if n <= 8
        ([((n - 2) << 5) | 0x18 | tag] + bytes).pack("C*")
      else
        [(7 << 5) | 0x18 | tag].pack("C") + write_tagged(0, n - 9) + bytes.pack("C*")
      end
    end
  end

  class BeamFile
    attr_reader :chunks, :atoms, :imports, :exports, :locals, :funs, :literals, :code_header, :instructions, :labels_count,
                :strings, :module_name

    def self.read(path) = new(File.binread(path))

    def initialize(data)
      raise FormatError, "not a BEAM file" unless data.byteslice(0, 4) == "FOR1" && data.byteslice(8, 4) == "BEAM"

      @chunks = {}
      @chunk_order = []
      pos = 12
      total = 8 + data.unpack1("@4N")
      while pos + 8 <= total
        id = data.byteslice(pos, 4)
        size = data.unpack1("@#{pos + 4}N")
        @chunks[id] = data.byteslice(pos + 8, size)
        @chunk_order << id
        pos += 8 + ((size + 3) & ~3)
      end
      parse_atoms
      parse_imports
      parse_exports(@chunks["ExpT"], :exports)
      parse_exports(@chunks["LocT"], :locals)
      parse_funs
      parse_literals
      @strings = @chunks["StrT"] || "".b
      parse_code
    end

    def atom_name(i) = i.zero? ? "[]" : @atoms.fetch(i - 1)

    private

    def parse_atoms
      c = @chunks["AtU8"] or raise FormatError, "no AtU8 chunk (a latin-1 Atom chunk is not supported)"
      n = c.unpack1("l>")
      long = n.negative?
      n = n.abs
      pos = 4
      @atoms = Array.new(n) do
        if long
          t, len, pos = Compact.read_tagged(c, pos)
          raise FormatError, "bad atom length" unless t.zero?
        else
          len = c.getbyte(pos)
          pos += 1
        end
        s = c.byteslice(pos, len).force_encoding(Encoding::UTF_8)
        pos += len
        s
      end
      @module_name = @atoms.first
    end

    def parse_imports
      c = @chunks["ImpT"] or (@imports = [] and return)
      n = c.unpack1("N")
      @imports = Array.new(n) { |i| m, f, a = c.unpack("@#{4 + 12 * i}NNN"); [m, f, a] }
    end

    def parse_exports(c, which)
      list = if c.nil?
               []
             else
               n = c.unpack1("N")
               Array.new(n) { |i| f, a, l = c.unpack("@#{4 + 12 * i}NNN"); [f, a, l] }
             end
      instance_variable_set(which == :exports ? :@exports : :@locals, list)
    end

    def parse_funs
      c = @chunks["FunT"]
      @funs = if c.nil?
                []
              else
                n = c.unpack1("N")
                Array.new(n) { |i| c.unpack("@#{4 + 24 * i}N6") } # function atom, arity, label, index, free, old uniq
              end
    end

    def parse_literals
      c = @chunks["LitT"]
      @literals = []
      return if c.nil?

      body = c.byteslice(4, c.bytesize - 4)
      raw = c.unpack1("N").zero? ? body : Zlib::Inflate.inflate(body) # an uncompressed size of 0 marks stored literals
      n = raw.unpack1("N")
      pos = 4
      n.times do
        len = raw.unpack1("@#{pos}N")
        @literals << raw.byteslice(pos + 4, len) # external term format, kept as bytes
        pos += 4 + len
      end
    end

    def parse_code
      c = @chunks["Code"] or raise FormatError, "no Code chunk"
      head, @format_version, @max_opcode, @labels_count, @function_count = c.unpack("N5")
      @code_header = [head, @format_version, @max_opcode, @labels_count, @function_count]
      raise FormatError, "BEAM instruction set #{@format_version}, expected #{BEAM_FORMAT_NUMBER}" unless @format_version == BEAM_FORMAT_NUMBER

      @code_head_extra = c.byteslice(20, head - 16)
      code = c.byteslice(4 + head, c.bytesize - 4 - head)
      @instructions = []
      pos = 0
      while pos < code.bytesize
        op = code.getbyte(pos)
        pos += 1
        entry = GENOP[op] or raise FormatError, "unknown opcode #{op} at #{pos - 1}"
        name, arity = entry
        ops = []
        arity.times do
          o, pos = read_operand(code, pos)
          ops << o
        end
        @instructions << [op, name, ops]
        break if name == "int_code_end"
      end
      @code_tail = code.byteslice(pos, code.bytesize - pos)
    end

    def read_operand(s, pos)
      tag, v, pos = Compact.read_tagged(s, pos)
      case tag
      when 0 then [[:u, v], pos]
      when 1 then [[:i, v], pos]
      when 2 then [[:a, v], pos]
      when 3 then [[:x, v], pos]
      when 4 then [[:y, v], pos]
      when 5 then [[:f, v], pos]
      when 6 then [[:h, v], pos]
      else
        case v
        when 1
          t, n, pos = Compact.read_tagged(s, pos)
          raise FormatError, "bad list length" unless t.zero?

          elems = Array.new(n) do
            o, pos = read_operand(s, pos)
            o
          end
          [[:list, elems], pos]
        when 2
          t, n, pos = Compact.read_tagged(s, pos)
          raise FormatError, "bad fr" unless t.zero?

          [[:fr, n], pos]
        when 3
          t, n, pos = Compact.read_tagged(s, pos)
          raise FormatError, "bad alloc list" unless t.zero? && n <= 3

          pairs = Array.new(n) do
            _, kind, pos = Compact.read_tagged(s, pos)
            _, num, pos = Compact.read_tagged(s, pos)
            [kind, num]
          end
          [[:alloc, pairs], pos]
        when 4
          t, n, pos = Compact.read_tagged(s, pos)
          raise FormatError, "bad literal" unless t.zero?

          [[:lit, n], pos]
        when 5
          rt, r, pos = Compact.read_tagged(s, pos)
          raise FormatError, "bad typed register" unless rt == 3 || rt == 4

          _, ti, pos = Compact.read_tagged(s, pos)
          [[rt == 3 ? :xt : :yt, r, ti], pos]
        else
          raise FormatError, "extended tag #{v}"
        end
      end
    end

    public

    # The Code chunk's bytes again from the decoded instructions (for the round-trip test).
    def encode_code
      out = +"".b
      @instructions.each do |op, _name, ops|
        out << [op].pack("C")
        ops.each { |o| out << encode_operand(o) }
      end
      out << @code_tail
      [@code_header[0]].pack("N") + [@code_header[1], @code_header[2], @code_header[3], @code_header[4]].pack("N4") + @code_head_extra + out
    end

    def encode_operand(o)
      case o[0]
      when :u then Compact.write_tagged(0, o[1])
      when :i then Compact.write_tagged(1, o[1])
      when :a then Compact.write_tagged(2, o[1])
      when :x then Compact.write_tagged(3, o[1])
      when :y then Compact.write_tagged(4, o[1])
      when :f then Compact.write_tagged(5, o[1])
      when :h then Compact.write_tagged(6, o[1])
      when :list then Compact.write_tagged(7, 1) + Compact.write_tagged(0, o[1].size) + o[1].map { |e| encode_operand(e) }.join
      when :fr then Compact.write_tagged(7, 2) + Compact.write_tagged(0, o[1])
      when :alloc
        Compact.write_tagged(7, 3) + Compact.write_tagged(0, o[1].size) +
          o[1].map { |k, n| Compact.write_tagged(0, k) + Compact.write_tagged(0, n) }.join
      when :lit then Compact.write_tagged(7, 4) + Compact.write_tagged(0, o[1])
      when :xt, :yt
        Compact.write_tagged(7, 5) + Compact.write_tagged(o[0] == :xt ? 3 : 4, o[1]) + Compact.write_tagged(0, o[2])
      else raise FormatError, "operand #{o.inspect}"
      end
    end

    # The functions: [{name:, arity:, entry:, label:, code: [instructions]}], cut at the func_info triple
    #   label L1; func_info M F A; label L2; ... (the next label/func_info or int_code_end ends the function)
    def functions
      @functions ||= begin
        fs = []
        cur = nil
        i = 0
        ins = @instructions
        while i < ins.size
          # label L1; [line N]; func_info M F A; label L2   (the line instruction is the function's own location)
          j = i + 1
          j += 1 if ins[j] && ins[j][1] == "line"
          if ins[i][1] == "label" && ins[j] && ins[j][1] == "func_info"
            fi = ins[j][2]
            cur = { name: fi[1][1], arity: fi[2][1], info_label: ins[i][2][0][1], entry: ins[j + 1][2][0][1], header_len: j + 2 - i, code: [] }
            fs << cur
            i = j + 2
          elsif ins[i][1] == "int_code_end"
            break
          else
            cur[:code] << ins[i] if cur
            i += 1
          end
        end
        fs
      end
    end
  end
end
