# Target environment and C++ language specification knowledge.
module PathbProof
  STD_YEARS = {
    "c++98" => 1998,
    "c++03" => 1998,
    "c++11" => 2011,
    "c++14" => 2014,
    "c++17" => 2017,
    "c++20" => 2020,
    "c++2a" => 2020,
    "c++23" => 2023,
    "c++2b" => 2023,
    "c++26" => 2026,
    "c++2c" => 2026,
    "c++29" => 2029,
    "c++2d" => 2029
  }.freeze

  class TargetInfo
    attr_reader :short_width, :int_width, :long_width, :long_long_width, :pointer_width, :size_width, :endianness

    def initialize(short_width: 16, int_width: 32, long_width: 64, long_long_width: 64,
                   pointer_width: 64, size_width: 64, endianness: "little")
      @short_width = short_width
      @int_width = int_width
      @long_width = long_width
      @long_long_width = long_long_width
      @pointer_width = pointer_width
      @size_width = size_width
      @endianness = endianness
    end

    def self.from_layout(layout)
      ptr_w = layout.fetch("pointer", 8) * 8
      new(
        short_width: layout.fetch("short", 2) * 8,
        int_width: layout.fetch("int", 4) * 8,
        long_width: layout.fetch("long", 8) * 8,
        long_long_width: layout.fetch("long_long", 8) * 8,
        pointer_width: ptr_w,
        size_width: layout.fetch("long", 8) * 8
      )
    end

    def describe
      [
        "int width     : #{@int_width} bit",
        "long width    : #{@long_width} bit",
        "pointer width : #{@pointer_width} bit",
        "endianness    : #{@endianness}"
      ]
    end
  end

  class LanguageModel
    attr_reader :std

    def initialize(std: "c++17")
      @std = std
    end

    def year
      STD_YEARS.fetch(@std.downcase, 2017)
    end

    def signed_overflow_is_ub; true; end
    def unsigned_wraps; true; end
    def left_shift_of_negative_is_ub; year < 2020; end
    def left_shift_overflow_is_ub; year < 2020; end
    def twos_complement_guaranteed; year >= 2020; end
    def uninitialized_read_is_ub; year < 2026; end

    def describe
      [
        "C++ standard          : #{@std} (#{year})",
        "signed overflow       : UB",
        "unsigned overflow     : wraps mod 2^N",
        "left shift negative   : #{left_shift_of_negative_is_ub ? 'UB' : 'defined (P0907R4)'}",
        "left shift overflow   : #{left_shift_overflow_is_ub ? 'UB' : 'wraps mod 2^N'}",
        "uninitialized read    : #{uninitialized_read_is_ub ? 'UB' : 'erroneous (P2795R5)'}"
      ]
    end
  end

  class Environment
    attr_reader :target, :language

    def initialize(target, language)
      @target = target
      @language = language
    end

    def constants
      char_bit = 8
      smax = ->(bits) { (1 << (bits - 1)) - 1 }
      smin = ->(bits) { -(1 << (bits - 1)) }
      umax = ->(bits) { (1 << bits) - 1 }

      table = {
        "CHAR_BIT" => char_bit,
        "SCHAR_MIN" => smin.call(char_bit),
        "SCHAR_MAX" => smax.call(char_bit),
        "UCHAR_MAX" => umax.call(char_bit),
        "SHRT_MIN" => smin.call(@target.short_width),
        "SHRT_MAX" => smax.call(@target.short_width),
        "USHRT_MAX" => umax.call(@target.short_width),
        "INT_MIN" => smin.call(@target.int_width),
        "INT_MAX" => smax.call(@target.int_width),
        "UINT_MAX" => umax.call(@target.int_width),
        "LONG_MIN" => smin.call(@target.long_width),
        "LONG_MAX" => smax.call(@target.long_width),
        "ULONG_MAX" => umax.call(@target.long_width),
        "LLONG_MIN" => smin.call(@target.long_long_width),
        "LLONG_MAX" => smax.call(@target.long_long_width),
        "ULLONG_MAX" => umax.call(@target.long_long_width),
        "SIZE_MAX" => umax.call(@target.size_width),
        "PTRDIFF_MIN" => smin.call(@target.size_width),
        "PTRDIFF_MAX" => smax.call(@target.size_width)
      }
      {
        "CHAR_BIT" => "charBit",
        "SCHAR_MIN" => "scharMin",
        "SCHAR_MAX" => "scharMax",
        "UCHAR_MAX" => "ucharMax",
        "SHRT_MIN" => "shortMin",
        "SHRT_MAX" => "shortMax",
        "USHRT_MAX" => "ushortMax",
        "INT_MIN" => "intMin",
        "INT_MAX" => "intMax",
        "UINT_MAX" => "uintMax",
        "LONG_MIN" => "longMin",
        "LONG_MAX" => "longMax",
        "ULONG_MAX" => "ulongMax",
        "LLONG_MIN" => "llongMin",
        "LLONG_MAX" => "llongMax",
        "ULLONG_MAX" => "ullongMax",
        "SIZE_MAX" => "sizeMax",
        "PTRDIFF_MIN" => "ptrdiffMin",
        "PTRDIFF_MAX" => "ptrdiffMax"
      }.each { |upper, lower| table[lower] = table[upper] }
      table
    end

    def describe
      @target.describe + @language.describe
    end
  end
end
