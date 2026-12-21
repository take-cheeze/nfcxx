# Path B IR types, preserving signedness and bit width.
require_relative "sexp"

module PathbProof
  module Types
    class Type; end

    class IntType < Type
      attr_reader :signed, :width

      def initialize(signed, width)
        @signed = signed
        @width = width
      end

      def to_s
        "#{@signed ? 's' : 'u'}#{@width}"
      end

      def min_value
        @signed ? -(1 << (@width - 1)) : 0
      end

      def max_value
        @signed ? (1 << (@width - 1)) - 1 : (1 << @width) - 1
      end
    end

    class BoolType < Type
      def to_s; "bool"; end
    end

    class VoidType < Type
      def to_s; "void"; end
    end

    class FloatType < Type
      attr_reader :name, :width

      def initialize(name, width)
        @name = name
        @width = width
      end

      def to_s; @name; end
    end

    class PtrType < Type
      attr_reader :pointee

      def initialize(pointee)
        @pointee = pointee
      end

      def to_s; "ptr<#{@pointee}>"; end
    end

    class ArrayType < Type
      attr_reader :element, :count

      def initialize(element, count)
        @element = element
        @count = count
      end

      def to_s
        cnt = @count.nil? ? "?" : @count.to_s
        "array<#{@element} x #{cnt}>"
      end
    end

    class StructType < Type
      attr_reader :name

      def initialize(name)
        @name = name
      end

      def to_s; "struct #{@name}"; end
    end

    class UnionType < Type
      attr_reader :name

      def initialize(name)
        @name = name
      end

      def to_s; "union #{@name}"; end
    end

    class OpaqueType < Type
      attr_reader :text

      def initialize(text)
        @text = text
      end

      def to_s; @text; end
    end

    DEFAULT_LAYOUT = {
      "short" => 2,
      "int" => 4,
      "long" => 8,
      "long_long" => 8,
      "pointer" => 8,
      "float" => 4,
      "double" => 8,
      "long_double" => 16
    }.freeze

    def self.parse_type(sexp, layout = nil)
      lay = layout || DEFAULT_LAYOUT
      if sexp.is_a?(Atom)
        case sexp.to_s
        when "bool" then return BoolType.new
        when "void" then return VoidType.new
        when "char", "signed_char" then return IntType.new(true, 8)
        when "unsigned_char" then return IntType.new(false, 8)
        when "short" then return IntType.new(true, lay.fetch("short", 2) * 8)
        when "unsigned_short" then return IntType.new(false, lay.fetch("short", 2) * 8)
        when "int" then return IntType.new(true, lay.fetch("int", 4) * 8)
        when "unsigned_int" then return IntType.new(false, lay.fetch("int", 4) * 8)
        when "long" then return IntType.new(true, lay.fetch("long", 8) * 8)
        when "unsigned_long" then return IntType.new(false, lay.fetch("long", 8) * 8)
        when "long_long" then return IntType.new(true, lay.fetch("long_long", 8) * 8)
        when "unsigned_long_long" then return IntType.new(false, lay.fetch("long_long", 8) * 8)
        when "__int128" then return IntType.new(true, 128)
        when "unsigned___int128" then return IntType.new(false, 128)
        when "float" then return FloatType.new("float", lay.fetch("float", 4) * 8)
        when "double" then return FloatType.new("double", lay.fetch("double", 8) * 8)
        when "long_double" then return FloatType.new("long_double", lay.fetch("long_double", 16) * 8)
        when "nullptr_t" then return PtrType.new(VoidType.new)
        else return OpaqueType.new(sexp.to_s)
        end
      end

      if sexp.is_a?(Array) && !sexp.empty?
        head = sexp[0].to_s
        if (head == "const" || head == "volatile") && sexp.length == 2
          return parse_type(sexp[1], lay)
        elsif head == "byval" && sexp.length >= 2
          return PtrType.new(parse_type(sexp[1], lay))
        elsif head == "ptr" && sexp.length == 2
          return PtrType.new(parse_type(sexp[1], lay))
        elsif head == "array" && sexp.length == 3
          cnt = sexp[1].to_s == "?" ? nil : sexp[1].to_s.to_i
          return ArrayType.new(parse_type(sexp[2], lay), cnt)
        elsif head == "struct" && sexp.length >= 2
          n = sexp[1].is_a?(Str) ? sexp[1].value : sexp[1].to_s
          return StructType.new(n)
        elsif head == "union" && sexp.length >= 2
          n = sexp[1].is_a?(Str) ? sexp[1].value : sexp[1].to_s
          return UnionType.new(n)
        elsif head == "fn"
          return OpaqueType.new("fn")
        elsif head == "vec" && sexp.length >= 3
          return OpaqueType.new("vec(#{sexp[1]}, #{sexp[2]})")
        end
      end
      OpaqueType.new(sexp.to_s)
    end

    def self.type_size(ty, layout = nil)
      lay = layout || DEFAULT_LAYOUT
      return 1 if ty.is_a?(BoolType)
      return [1, ty.width / 8].max if ty.is_a?(IntType) || ty.is_a?(FloatType)
      return lay.fetch("pointer", 8) if ty.is_a?(PtrType)
      return ty.count * type_size(ty.element, lay) if ty.is_a?(ArrayType) && !ty.count.nil?

      lay.fetch("pointer", 8)
    end
  end
end
