#!/usr/bin/env ruby
# frozen_string_literal: true
#
# SSA to QBE (docs/notes/pathb-ssa-qbe.md). Reads the SSA text of a module (scripts/pathb-ssa.rb, optionally optimised
# by scripts/pathb-egraph.rb) and writes QBE IL, which is SSA with blocks and phi. The first subset: integer and pointer
# scalars, arithmetic, comparisons, integer conversions, loads and stores of scalar objects, phi, branches and return.
# A function outside the subset raises QbeUnsupported; nothing is emitted for it.
#
#   scripts/pathb-ssa-qbe.rb FILE.ssa > FILE.qbe      then:  build/pathb-cg/pathb-cg FILE.qbe > FILE.s
#
require_relative "pathb-ssa"
require_relative "pathb-nothrow"

class QbeUnsupported < StandardError; end

module Qbe
  # The text helpers below stand where the script used Regexp, Digest, Base64 and format("%a"): the script world has none
  # of them. Each is the character scan of the pattern named, and pathb-ssa-qbe is fuzzed against the originals.
  DIGITS = "0123456789"
  DBG_FILE_BASE = 1_000_000   # a dbgloc column from here on names a file (Fn#asan_dbgloc)
  HEX_DIGITS = "0123456789abcdef"

  # /\A\d+\z/
  def self.all_digits?(s)
    s = s.to_s
    n = s.bytesize
    return false if n == 0

    i = 0
    while i < n
      c = s.getbyte(i)
      return false unless c >= 48 && c <= 57

      i += 1
    end
    true
  end

  # /\A%\d+\z/
  def self.reg_name?(s) = s.start_with?("%") && all_digits?(s[1..])

  # /nan/i
  def self.nan_text?(text) = text.to_s.downcase.include?("nan")

  # The number of significant digits a float literal prints: text.sub(/[eE].*/, "").delete("-+.").sub(/\A0+/, "").length
  def self.sig_digits(text)
    cut = [text.index("e"), text.index("E")].compact.min
    mant = (cut ? text[0, cut] : text).delete("-+.")
    i = 0
    i += 1 while i < mant.size && mant[i] == "0"
    mant.size - i
  end

  # raw.gsub(/\\(.)/, '\1'): a backslash and the character after it become that character (a newline is not matched by .)
  def self.unescape_backslashes(raw)
    out = +""
    i = 0
    while i < raw.size
      if raw[i] == "\\" && i + 1 < raw.size && raw[i + 1] != "\n"
        out << raw[i + 1]
        i += 2
      else
        out << raw[i]
        i += 1
      end
    end
    out
  end

  # line.gsub(/@@J(\d+)_(\d+)@@/) { yield target, pred }
  def self.each_phi_placeholder(line)
    return line unless line.include?("@@J")   # (most lines: no copy)

    out = +""
    i = 0
    while i < line.size
      j = line.index("@@J", i)
      unless j
        out << line[i..]
        break
      end
      out << line[i, j - i]
      a = j + 3
      b = a
      b += 1 while b < line.size && DIGITS.include?(line[b])
      c = b + 1
      d = c
      d += 1 while d < line.size && DIGITS.include?(line[d])
      if b > a && line[b] == "_" && d > c && line[d, 2] == "@@"
        out << yield(line[a, b - a], line[c, d - c])
        i = d + 2
      else
        out << "@"
        i = j + 1
      end
    end
    out
  end

  # The hex float C's %a prints for a finite double (Ruby's spelling: 0x1.8p+1, 0x0p+0, a subnormal normalised).
  def self.hex_float(v)
    lo, hi = [v].pack("E").unpack("L<L<") # (two halves: unpack1("Q<") is refused above 2**63)
    sign = hi >> 31 == 1 ? "-" : ""
    ebits = (hi >> 20) & 0x7ff
    mant = ((hi & 0xfffff) << 32) | lo
    return "#{sign}0x0p+0" if ebits.zero? && mant.zero?

    exp = ebits - 1023
    if ebits.zero? # a subnormal is normalised, as Ruby's %a spells it: shift the leading one up to bit 52
      n = 0
      n += 1 while (mant >> n) > 0
      shift = 53 - n
      mant = (mant << shift) & 0xfffffffffffff
      exp = -1022 - shift
    end
    lead = 1
    frac = +""
    13.times { |k| frac << HEX_DIGITS[(mant >> (48 - 4 * k)) & 15] }
    n = frac.size
    n -= 1 while n > 0 && frac[n - 1] == "0"
    frac = frac[0, n]
    "#{sign}0x#{lead}#{frac.empty? ? "" : "."}#{frac}p#{exp >= 0 ? "+" : "-"}#{exp.abs}"
  end

  # Digest::SHA1.hexdigest(str) (FIPS 180-4, 32-bit words held in Integers).
  def self.sha1_hex(str)
    m = 0xffffffff
    rotl = ->(x, n) { ((x << n) | (x >> (32 - n))) & m }
    msg = str.b.bytes
    len = msg.size * 8
    msg << 0x80
    msg << 0 while msg.size % 64 != 56
    8.times { |k| msg << ((len >> (56 - 8 * k)) & 0xff) }
    h = [0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0]
    (msg.size / 64).times do |block|
      off = block * 64
      w = Array.new(80, 0)
      16.times { |t| w[t] = (msg[off + 4 * t] << 24) | (msg[off + 4 * t + 1] << 16) | (msg[off + 4 * t + 2] << 8) | msg[off + 4 * t + 3] }
      (16...80).each { |t| w[t] = rotl.call(w[t - 3] ^ w[t - 8] ^ w[t - 14] ^ w[t - 16], 1) }
      a, b, c, d, e = h
      80.times do |t|
        if t < 20 then f = (b & c) | ((~b & m) & d); k = 0x5a827999
        elsif t < 40 then f = b ^ c ^ d; k = 0x6ed9eba1
        elsif t < 60 then f = (b & c) | (b & d) | (c & d); k = 0x8f1bbcdc
        else f = b ^ c ^ d; k = 0xca62c1d6
        end
        tmp = (rotl.call(a, 5) + f + e + k + w[t]) & m
        e = d
        d = c
        c = rotl.call(b, 30)
        b = a
        a = tmp
      end
      h = [(h[0] + a) & m, (h[1] + b) & m, (h[2] + c) & m, (h[3] + d) & m, (h[4] + e) & m]
    end
    h.map { |x| format("%08x", x) }.join
  end

  INT_W = %w[bool char signed_char unsigned_char short unsigned_short int unsigned_int].freeze
  INT_L = %w[long long_long unsigned_long unsigned_long_long].freeze
  # The QBE class of each plain type (cls), looked up first: most types are one.
  CLASS = (INT_W.map { |t| [t, "w"] } + INT_L.map { |t| [t, "l"] } + [["float", "s"], ["double", "d"]]).to_h.freeze
  LOAD = { "bool" => "loadub", "char" => "loadsb", "signed_char" => "loadsb", "unsigned_char" => "loadub",
           "short" => "loadsh", "unsigned_short" => "loaduh", "int" => "loadsw", "unsigned_int" => "loaduw",
           "long" => "loadl", "long_long" => "loadl", "unsigned_long" => "loadl", "unsigned_long_long" => "loadl",
           "float" => "loads", "double" => "loadd", "std::float16_t" => "loaduh", "std::bfloat16_t" => "loaduh" }.freeze
  STORE = { "bool" => "storeb", "char" => "storeb", "signed_char" => "storeb", "unsigned_char" => "storeb",
            "short" => "storeh", "unsigned_short" => "storeh", "int" => "storew", "unsigned_int" => "storew",
            "long" => "storel", "long_long" => "storel", "unsigned_long" => "storel", "unsigned_long_long" => "storel",
            "float" => "stores", "double" => "stored", "std::float16_t" => "storeh", "std::bfloat16_t" => "storeh" }.freeze
  # The std:: float typedefs whose objects are emitted as their bit patterns (storage only): the byte count of each.
  FLOAT_STORAGE = { "std::float16_t" => 2, "std::bfloat16_t" => 2, "std::float32_t" => 4, "std::float64_t" => 8 }.freeze
  SIZE = { "bool" => 1, "char" => 1, "signed_char" => 1, "unsigned_char" => 1, "short" => 2, "unsigned_short" => 2,
           "int" => 4, "unsigned_int" => 4, "long" => 8, "long_long" => 8, "unsigned_long" => 8,
           "unsigned_long_long" => 8, "float" => 4, "double" => 8, "std::float16_t" => 2, "std::bfloat16_t" => 2 }.freeze
  EXT = { "char" => "sb", "signed_char" => "sb", "unsigned_char" => "ub", "short" => "sh", "unsigned_short" => "uh" }.freeze
  PACKED = EXT.merge("bool" => "ub").freeze
  BIN = { "wadd" => "add", "wsub" => "sub", "wmul" => "mul", "and" => "and", "or" => "or", "xor" => "xor" }.freeze
  CMP = { "eq" => "ceq", "ne" => "cne", "lt.s" => "cslt", "lt.u" => "cult", "le.s" => "csle", "le.u" => "cule" }.freeze
  # Float operations: the comparisons are ordered (false on NaN), as the interpreter's < and <= are.
  FBIN = { "fadd" => "add", "fsub" => "sub", "fmul" => "mul", "fdiv" => "div" }.freeze
  FCMP = { "lt.f" => "clt", "le.f" => "cle" }.freeze
  CMP_HEADS = (CMP.keys + FCMP.keys).freeze
  # The access of a bit-field's storage unit, by its size in bytes (pathb-qbe-emit.rb's BF_LOAD and BF_STORE).
  BF_LOAD = { 1 => "loadub", 2 => "loaduh", 4 => "loadw", 8 => "loadl" }.freeze
  BF_STORE = { 1 => "storeb", 2 => "storeh", 4 => "storew", 8 => "storel" }.freeze

  # --safe (-fsafe-pointers, pathb-qbe-emit.rb's rules): set by the driver. module_has_data: the module defines a global
  # or a string, which the safe-pointers constructor registers (slice 3); a function that makes a memory access in such a
  # module is refused until then, as is one with a stack slot (its frame registration is slice 3 too).
  class << self
    # pic: the object goes into a shared object (-fPIC): the address of an object or function that another object may
    # interpose (not static) is read through the GOT or a pointer cell, never as a PC-relative reference, which ld rejects for
    # a symbol of a shared object (R_X86_64_PC32 "can not be used when making a shared object").
    # darwin: the module is for a Darwin target (the builder sets it from the host; a closed script world has no RbConfig).
    # win64: the QBE target is amd64_win (docs/notes/pathb-windows.md).
    attr_accessor :ptr32, :csky, :mips, :rv32, :hardfp, :regparm3, :xadd, :cmpxchg, :jtab, :weak_order, :safe, :asan, :prof, :darwin, :got_extern, :pic, :win64
    attr_accessor :ubsan, :module_has_data, :sp_objects, :sp_funcs, :asan_objects, :aarch64, :hidden_thunks, :trap_checks, :no_pie, :weak_funcs, :nothrow, :extern_nothrow, :debug_lines, :cxx, :guard
    attr_accessor :dbg_files, :memcpy_max
  end
  # --asan, milestone 2: the redzone on each side of a slot that stays in memory (poisoned at the function's entry, unpoisoned
  # before its return). 32 bytes, as the qbe backend's (docs/notes/asan.md).
  ASAN_RZ = 32
  # The size of a frame object that QBE lays out with no padding byte after it (pathb-qbe-emit.rb's SP_NOPAD).
  SP_NOPAD = -(1 << 63)
  # The library's block functions whose pointer arguments are range-checked at a call (pathb-qbe-emit.rb's SP_MEMFN):
  # the argument indices, the length being argument 2.
  SP_MEMFN = { "memcpy" => [0, 1], "memmove" => [0, 1], "memset" => [0], "memcmp" => [0, 1], "bcmp" => [0, 1] }.freeze
  self.safe = false
  # --profile (docs/notes/profiler.md): each defined function calls the profiler hooks at its entry and before each return.
  self.prof = false
  # --cxx (with --profile, scripts/pathb-cc.rb for a C++ source): a function that unwinds through a call gets the landing pad
  # PROF_PAD. Only a C++ unit can throw into the profiled function; a C object refers to no personality (libstdc++ is not linked).
  self.cxx = false
  # --i386 (the 32-bit targets, i386 and i386_regparm3): pointers are 32-bit, of class w; `long` is read as `int` by the driver
  # (scripts/pathb-ssa-build renames the IR's tokens), long long stays class l. docs/notes/nfcc-pathb.md, docs/il/i386.txt.
  self.ptr32 = false
  self.memcpy_max = 16   # the most constant bytes of a memcpy that is written as loads and stores (small_memcpy)
  self.csky = false      # the 32-bit C-SKY target (--target=csky)
  self.mips = false      # the PSP's Allegrex (--target=mips_psp): as csky, but a long long and a double are aligned on 8
  # csky and mips_psp: a 32-bit target of tools/pathb-cg that traps an access off its alignment, and has exception tables, jump tables
  # and emulated thread-local storage
  def self.strict = csky || mips || rv32
  self.rv32 = false      # bare-metal 32-bit RISC-V (--target=rv32, rv32i): aligned as mips_psp, with native thread-local objects
  self.hardfp = false    # csky_fpu: an FPU that computes single precision only
  self.regparm3 = false   # the 32-bit target passes the first three word arguments in registers (-mregparm=3)
  # --asan (NFCXX_PATHB_ASAN=1, docs/notes/asan-plan.md): a call of libasan's check before each access through a computed address.
  self.asan = false
  self.module_has_data = false
  self.sp_objects = []
  self.sp_funcs = []
  self.ubsan = false   # -fsanitize=undefined (docs/notes/ubsan.md): a failed check reports its kind, file and line
  self.debug_lines = false   # -g (pathb-cc): the line table of every function, as --asan has it
  self.dbg_files = {}        # -g: the files of locations outside their function's own file, name => number (asan_dbgloc)
  self.nothrow = {}   # the callees that let no exception out (module_context, nothrow_callees): symbol => true
  # Functions this module does not define that are known to let no exception out, by name: the ones the other parts of a
  # link-time module define, as the analysis of the whole module finds them (pathb-ssa-build --nothrow-exchange,
  # nothrow_facts)
  self.extern_nothrow = {}
  self.asan_objects = []   # --asan, milestone 3: [symbol, size rounded up to 8] of each global with a redzone after it

  module_function

  def float?(t) = FLOAT_TYPES.key?(unqual(t))

  # The class and the byte size of a pointer, and its load and store operations: w and 4 on a 32-bit target, else l and 8.
  def kp = ptr32 ? "w" : "l"
  def kz = ptr32 ? 4 : 8
  def kload = ptr32 ? "loadw" : "loadl"
  def kstore = ptr32 ? "storew" : "storel"

  # _Float16 (std::float16_t): QBE has no half type. A value is its binary16 pattern, zero-extended, in a w register; every
  # operation is a call of a __nfcxx_f16_* helper of be/nfcxx_ldrt.c (libnfcxxld.a), which rounds to half after each
  # operation as gcc does. Only at a call, a parameter and a return does it become the C convention's: the low 16 bits of
  # an SSE register (QBE's s class, by `cast`; see f16_to_sse and f16_from_sse in Fn).
  # std::bfloat16_t (the first 16 bits of a float; GCC 16's <format> has it) is the same with __nfcxx_bf16_* helpers.
  F16 = { "std::float16_t" => "f16", "std::bfloat16_t" => "bf16" }.freeze
  def f16?(t) = F16.key?(unqual(t))
  def f16_helper(t, name) = "$__nfcxx_#{F16.fetch(unqual(t))}_#{name}"

  # The class of a value as it is passed or returned: s for a _Float16, else its own class.
  def abi_cls(t) = f16?(t) ? "s" : cls(t)

  # The class of a parameter, and of an argument for Darwin. On arm64 a byte or a halfword has the class of its size: Darwin packs the
  # ones on the stack, and elsewhere (AAPCS64) the caller leaves anything in the bits above it, so the callee has to extend it.
  def param_cls(t) = (aarch64 && t && PACKED[unqual(t)]) || cls(t)

  # The QBE class of a scalar type: w for 32-bit and narrower integers, l for 64-bit ones and pointers, s and d for
  # float and double.
  def cls(t)
    if t.is_a?(String) && (c = CLASS[t])
      return c
    end
    t = unqual(t)
    return kp if head(t) == "ptr"
    return "w" if INT_W.include?(t)
    return "l" if INT_L.include?(t)
    return "s" if t == "float"
    return "d" if t == "double"
    return "w" if F16.key?(t)

    raise QbeUnsupported, "type #{sx(t)}"
  end

  def size(t)
    if t.is_a?(String) && (n = SIZE[t])
      return n
    end
    t = unqual(t)
    return size(t[1]) if head(t) == "volatile"
    return kz if head(t) == "ptr"
    if head(t) == "array"
      # (array COUNT ELEM): a variable-length array's count is a register, which has no size here: refused.
      return size(t[2]) * int_lit(t[1])
    end

    SIZE.fetch(t) { raise QbeUnsupported, "object of type #{sx(t)}" }
  end

  def load_op(t)
    if t.is_a?(String) && (o = LOAD[t])
      return o
    end
    t = unqual(t)
    return kload if head(t) == "ptr"

    LOAD.fetch(t) { raise QbeUnsupported, "load of #{sx(t)}" }
  end

  def store_op(t)
    if t.is_a?(String) && (o = STORE[t])
      return o
    end
    t = unqual(t)
    return kstore if head(t) == "ptr"

    STORE.fetch(t) { raise QbeUnsupported, "store of #{sx(t)}" }
  end

  def signed?(t)
    t = unqual(t)
    return false if head(t) == "ptr"

    INT_TYPES.fetch(t) { raise QbeUnsupported, "type #{sx(t)}" }[1]
  end

  # The type of an operator expression: a comparison is bool, an address is a pointer, and any other operator carries its type in its second element.
  def expr_type(x)
    return "bool" if CMP_HEADS.include?(head(x))
    return ["ptr", "void"] if %w[addr index offset].include?(head(x))

    x[1]
  end

  # The frame's objects as QBE call arguments, `l TEMP, l SIZE, ...` (pathb-qbe-emit.rb's sp_frame).
  def sp_pairs(objs) = objs.map { |q, n| "l #{q}, l #{n}" }.join(", ")

  # An integer literal: decimal, or hexadecimal with a 0x prefix (the reader keeps the spelling of a literal).
  def int_lit(s)
    return s if s.is_a?(Integer)
    raise QbeUnsupported, "not an integer literal: #{s.inspect}" unless s.is_a?(String)
    return Integer(s, 16) if s.start_with?("0x", "0X")
    return -Integer(s[1..], 16) if s.start_with?("-0x", "-0X")

    Integer(s, 10)
  rescue ArgumentError, TypeError
    # A register (a variable-length array's count or bound) or another non-literal has no value here: refused.
    raise QbeUnsupported, "not an integer literal: #{s.inspect}"
  end

  # The IEEE binary16 pattern of a decimal float literal (`(const std::float16_t 2.71875)`): the value nearest to it in
  # half precision, ties to even. The literal's printed digits set the precision; the half value must agree with it to
  # within the last printed digit, else the literal is refused. Infinities and NaN are not literals of this emitter.
  def half_bits(lit, type = "std::float16_t")
    text = (lit.is_a?(Array) && head(lit) == "const" ? lit[2] : lit).to_s
    brain = unqual(type) == "std::bfloat16_t"
    bits, bias, inf = brain ? [7, 127, 0x7f80] : [10, 15, 0x7c00] # the bits of the significand, the exponent's bias, infinity
    return inf | 1 << (bits - 1) if Qbe.nan_text?(text) # the positive quiet NaN, as float_bits spells a NaN

    v = Float(text)
    raise QbeUnsupported, "float16 literal #{text}" if v.nan?
    return v.positive? ? inf : inf | 0x8000 if v.infinite?

    sig = Qbe.sig_digits(text)
    sign = text.start_with?("-") ? 0x8000 : 0
    a = v.abs
    return sign if a.zero?

    e = Math.log2(a).floor
    e -= 1 while a < 2.0**e
    e += 1 while a >= 2.0**(e + 1)
    if e < 1 - bias
      pattern = sign | (a / 2.0**(1 - bias - bits)).round(half: :even)
    else
      m = (a / 2.0**(e - bits)).round(half: :even)
      if m == 2 << bits
        m = 1 << bits
        e += 1
      end
      raise QbeUnsupported, "float16 literal #{text} overflows" if e > bias

      pattern = sign | ((e + bias) << bits) | (m - (1 << bits))
    end
    # (EDG keeps a std::bfloat16_t as a float, and a hexadecimal literal with a float's digits)
    return pattern if brain

    decoded = half_value(pattern, bits, bias)
    # The half value must print, to the literal's significant digits, as the literal does.
    same = format("%.#{sig - 1}e", decoded.abs) == format("%.#{sig - 1}e", a)
    raise QbeUnsupported, "float16 literal #{text} is not a half value" unless same
    pattern
  end

  # The bit pattern of a float literal of n bytes (2 binary16, 4 binary32, 8 binary64): nearest value, ties to even,
  # checked against the literal's printed significant digits as half_bits does. Refused where the literal is not that
  # precision.
  def float_bits(lit, n, type = "std::float16_t")
    return half_bits(lit, type) if n == 2

    text = (lit.is_a?(Array) && head(lit) == "const" ? lit[2] : lit).to_s
    # NaN is written as text (`(const float NaN)`, the emitter's spelling); its bits are the positive quiet NaN, as
    # float_lit spells it.
    return n == 4 ? 0x7fc00000 : 0x7ff8000000000000 if Qbe.nan_text?(text)

    v = Float(text)
    raise QbeUnsupported, "float literal #{text}" if v.nan?
    # An infinity (the reader gives +Infinity as 1e999): `double d = INFINITY;`, numeric_limits<double>::infinity() as a
    # static initializer. It was refused, and a unit with one fell back to gcc.
    return v.positive? ? (n == 4 ? 0x7f800000 : 0x7ff00000 << 32) : (n == 4 ? 0xff800000 : 0xfff00000 << 32) if v.infinite?

    sig = Qbe.sig_digits(text)
    if n == 4
      packed = [to_float32(v)].pack("e")   # FLT_MAX is the literal 3.4028235E38: pack("e") alone would make it an infinity
      back = packed.unpack1("e")
      bits = packed.unpack1("L<")
    else
      packed = [v].pack("E")
      back = v
      lo, hi = packed.unpack("L<L<") # (two halves: unpack1("Q<") is refused above 2**63 by the script world's mruby)
      bits = (hi << 32) | lo
    end
    same = sig.zero? || format("%.#{[sig - 1, 0].max}e", back.abs) == format("%.#{[sig - 1, 0].max}e", v.abs)
    raise QbeUnsupported, "float literal #{text} is not of its type" unless same

    bits
  end

  # The value of a pattern of 1 sign bit, the exponent and `bits` bits of significand (for the check in half_bits).
  def half_value(pattern, bits, bias)
    sign = pattern & 0x8000 != 0 ? -1.0 : 1.0
    ebits = (pattern & 0x7fff) >> bits
    mant = pattern & ((1 << bits) - 1)
    mag = ebits.zero? ? mant * 2.0**(1 - bias - bits) : ((1 << bits) + mant) * 2.0**(ebits - bias - bits)
    sign * mag
  end

  # A constant of type t, wrapped to its QBE class (w: 32 bits, l: 64 bits), as the target computes it.
  def wrap_lit(v, t)
    bits = cls(t) == "w" ? 32 : 64
    v &= (1 << bits) - 1
    v >= 1 << (bits - 1) ? v - (1 << bits) : v
  end

  # A float literal of type t: the value is rounded to t as the interpreter rounds it, then written as an exact hex float
  # (QBE reads it with scanf). Infinities are written as inf; NaN is not a literal of the subset.
  def float_lit(t, text)
    # NaN is the positive quiet NaN, as the emitter spells it (its sign and payload are not in the IR).
    return "#{cls(t)}_nan" if Qbe.nan_text?(text)

    v = round_float(Float(text.to_s), unqual(t))
    return "#{cls(t)}_nan" if v.nan?

    body = v.infinite? ? (v.positive? ? "inf" : "-inf") : Qbe.hex_float(v)
    "#{cls(t)}_#{body}"
  end

  # The QBE symbol of a quoted SSA name: letters, digits, `_` and `.` stay, and `$` past the first byte (QBE reads it in
  # a name, and C's own `$` names, mrustc's among them, must keep their spelling to link with gcc's objects); any other
  # byte is escaped. Once per name (frozen, shared): a module names the same symbols many times.
  SYMBOLS = {}

  def symbol(raw)
    SYMBOLS[raw] ||= symbol_of(raw).freeze
  end

  def symbol_of(raw)
    s = raw.delete('"')
    i = 0
    n = s.bytesize
    while i < n   # (most names need no escape: then the name is the symbol)
      c = s.getbyte(i)
      break unless (c >= 65 && c <= 90) || (c >= 97 && c <= 122) || (c >= 48 && c <= 57) || c == 95 || c == 46 || (c == 36 && i > 0) || c >= 128

      i += 1
    end
    return s if i == n

    s.each_char.with_index.map do |c, j|
      (c >= "A" && c <= "Z") || (c >= "a" && c <= "z") || DIGITS.include?(c) || c == "_" || c == "." || (c == "$" && j > 0) || c.ord >= 128 ? c : "_x#{c.ord.to_s(16)}_"
    end.join
  end

  # The data of one global (install_module's rules, emitted as QBE data): zero bytes, integer and pointer scalars, and
  # addresses of other module globals. A global with an extern or thread-local storage class, a float, a bitfield or
  # any other initialiser is not emitted; a reference to it raises QbeUnsupported. Returns the data line or nil.
  def global_data(g, by_name, state)
    name = g[1].raw
    if state.key?(name)
      # A global that is being built is reached again through a cycle of addresses (serial8250_reg and univ8250_console
      # point at each other): its address is a link-time symbol, so the reference stands, and is withdrawn below if the
      # global turns out not to be emitted.
      return state[name] == :busy ? true : state[name]
    end

    kept = @checked_data&.delete(name)
    return state[name] = kept[1] if kept && kept[0].equal?(g)

    state[name] = :busy
    state[name] = build_data(g, by_name, state)
    withdraw_users(name, state) if state[name].nil?
    state[name]
  end

  # The globals whose data names the address of `name` (state[[:users, name]]) lose theirs when `name` is not emitted.
  def withdraw_users(name, state)
    (state.delete([:users, name]) || []).each do |user|
      next if state[user].nil?

      state[user] = nil
      withdraw_users(user, state)
    end
  end

  def global_flags(g) = g.map { |x| x.is_a?(Array) ? head(x) : x }

  # An extern global is declared elsewhere: nothing is emitted, and a reference to it is a reference to that symbol.
  # Otherwise the data is emitted with the linkage of the existing emitter: thread-local when (thread), exported unless
  # (static), and a `# pathb-weak` marker for (weak) (the driver writes the .weak directive; see scripts/pathb-ssa-build).
  def build_data(g, by_name, state)
    flags = global_flags(g)
    return :extern if flags.include?("extern")
    # (section "S" [ro]), from __attribute__((section("S"))): the data goes into that section (ELF: the linker delimits
    # it with __start_S / __stop_S), allocated, and writable unless the object is const (gcc: "a", else "aw"). `used`
    # needs nothing more: a static object is emitted whether or not anything refers to it (no --gc-sections here).
    sec = g.find { |x| head(x) == "section" }
    raise QbeUnsupported, "section attribute on a thread-local #{sx(sec)}" if sec && flags.include?("thread")

    init = g.find { |x| head(x) == "init" } or return nil
    size = int_lit(g[3])
    align = [int_lit(g[4]), 1].max
    # x86-64 SysV ABI (3.1.2): align large global/static objects (>= 16 B, outside custom sections)
    # to 16 bytes so vector loads/stores do not split cache lines.
    align = [align, 16].max if size >= 16 && !Qbe.ptr32 && !sec
    items = []
    bits = {}   # byte offset -> the bits that the bit-field items put in that byte
    init[1..].each do |item|
      case head(item)
      when "zero" then next
      when "bitfield"
        # (bitfield OFF UNIT BOFF WIDTH TYPE (const TYPE V)): WIDTH bits at bit BOFF of the unit at byte OFF, as
        # pathb-qbe-emit.rb places them, collected per byte (a field's unit may overlap another field's).
        off, _unit, boff, width, _type, val = item[1..]
        return nil unless head(val) == "const"

        width = int_lit(width)
        v = int_lit(val[2]) & ((1 << width) - 1)
        width.times do |i|
          pos = int_lit(off) * 8 + int_lit(boff) + i
          bits[pos / 8] = (bits[pos / 8] || 0) | (((v >> i) & 1) << (pos % 8))
        end
      when "scalar"
        off, type, v = item[1..]
        if (n = FLOAT_STORAGE[unqual(type)])
          # Storage only: the bit pattern of the literal, written as an integer of the same size (no arithmetic on it).
          letter = { 2 => "h", 4 => "w", 8 => "l" }.fetch(n)
          items << [int_lit(off), n, "#{letter} #{Qbe.float_bits(v, n, type)}"]
          next
        end
        if (fsize = { "float" => 4, "double" => 8 }[unqual(type)])
          # The same storage-only rule for the built-in floating types (a thread-local or volatile object of a double needs
          # its initializer too): the bit pattern of the literal, no arithmetic.
          items << [int_lit(off), fsize, "#{fsize == 4 ? "w" : "l"} #{Qbe.float_bits(v, fsize)}"]
          next
        end
        return nil if FLOAT_TYPES.key?(unqual(type))

        bytes = Qbe.size(type)
        letter = { 1 => "b", 2 => "h", 4 => "w", 8 => "l" }.fetch(bytes) { return nil }
        items << [int_lit(off), bytes, "#{letter} #{literal(v, type)}"]
      when "bytes"
        # (bytes OFF N @"NAME"): the first N bytes of a string literal, one item per byte at the same offsets.
        off, n, target = item[1..]
        src = target.is_a?(Ref) && target.sigil == "@" ? state[[:bytes, target.raw]] : nil
        return nil unless src && int_lit(n) <= src.size

        (0...int_lit(n)).each { |i| items << [int_lit(off) + i, 1, "b #{src[i]}"] }
      when "addr"
        off, _type, target, add = item[1..]
        if target.is_a?(Ref) && target.sigil == "&"
          # A function's address is its symbol, a link-time constant (as pathb-qbe-emit.rb writes it).
          suffix = int_lit(add).zero? ? "" : " + #{int_lit(add)}"
          items << [int_lit(off), kz, "#{kp} $#{symbol(target.raw)}#{suffix}"]
          next
        end
        return nil unless target.is_a?(Ref) && target.sigil == "@" && by_name.key?(target.raw)
        # The address of a thread-local object is not a link-time constant: it is left out.
        return nil if global_flags(by_name[target.raw]).include?("thread")
        # A global may point into itself; a longer cycle of addresses is left out (global_data returns nil for it).
        return nil unless target.raw == g[1].raw || global_data(by_name[target.raw], by_name, state)

        (state[[:users, target.raw]] ||= []) << g[1].raw unless target.raw == g[1].raw
        suffix = int_lit(add).zero? ? "" : " + #{int_lit(add)}"
        items << [int_lit(off), kz, "#{kp} $#{symbol(target.raw)}#{suffix}"]
      else return nil
      end
    end
    # A bit-field's byte is written only by bit-field items: a byte another item also writes is not modelled.
    return nil if bits.keys.any? { |b| items.any? { |off, n, _| b >= off && b < off + n } }

    bits.each { |b, v| items << [b, 1, "b #{v}"] }
    parts = []
    cur = 0
    items.sort_by(&:first).each do |off, bytes, text|
      parts << "z #{off - cur}" if off > cur
      parts << text
      cur = off + bytes
    end
    parts << "z #{size - cur}" if size > cur
    parts = ["z #{size}"] if parts.empty?
    if Qbe.asan && !flags.include?("thread")
      # --asan (milestone 3): a redzone after the object, in its own data item. The object is aligned to 8 (the shadow granule) and
      # padded to a multiple of 8, so the redzone starts on a granule; asan_constructor poisons it at startup.
      align = [align, 8].max
      osz = (size + 7) & ~7
      parts << "z #{osz - size + Qbe::ASAN_RZ}"
      Qbe.asan_objects << [symbol(g[1].raw), osz]
    end
    if Qbe.safe && !flags.include?("thread")
      parts << "z 1"   # padding: see the safe-pointers section of docs/notes/safe-pointers.md
      Qbe.sp_objects << [symbol(g[1].raw), size]
    end
    return emutls_data(symbol(g[1].raw), flags, size, align, parts) if Qbe.win64 && flags.include?("thread")

    linkage = (flags.include?("thread") ? "thread " : "") + (flags.include?("static") ? "" : "export ")
    marker = flags.include?("weak") ? "# pathb-weak #{symbol(g[1].raw)}\n" : ""
    marker += "# pathb-weak-attr #{symbol(g[1].raw)}\n" if g.any? { |x| x.is_a?(Array) && x.length == 2 && x[0] == "weak" }
    marker += "# pathb-rodata #{symbol(g[1].raw)}\n" if flags.include?("rodata")
    if sec
      sec_flags = Qbe.win64 ? (sec[2] == "ro" ? "dr" : "dw") : sec[2] == "ro" ? "a" : "aw"
      linkage += "section " + sec[1].raw + " " + '"' + sec_flags + '"' + " "
    end
    "#{marker}#{linkage}data $#{symbol(g[1].raw)} = align #{align} { #{parts.join(', ')} }"
  end

  # Windows x64: a thread-local object as MinGW's gcc makes it (emulated TLS, libgcc's __emutls_get_address): the control object
  # __emutls_v.SYM (size, alignment, the runtime's index, the initial value) and the initial value __emutls_t.SYM, which an
  # object of zeros has none of. SYM itself is not a symbol of the program, so nothing else can refer to it by mistake.
  def emutls_data(sym, flags, size, align, parts)
    linkage = flags.include?("static") ? "" : "export "
    weak = flags.include?("weak")
    zero = parts.all? { |x| x.start_with?("z ") }
    out = +""
    unless zero
      out << "# pathb-weak __emutls_t.#{sym}\n# pathb-rodata __emutls_t.#{sym}\n" if weak
      out << "#{linkage}data $__emutls_t.#{sym} = align #{align} { #{parts.join(", ")} }\n"
    end
    out << "# pathb-weak __emutls_v.#{sym}\n" if weak
    out << "#{linkage}data $__emutls_v.#{sym} = align 8 { l #{size}, l #{align}, l 0, l #{zero ? "0" : "$__emutls_t.#{sym}"} }"
  end

  # One function. An SSA register %N is %vN, a parameter %k is %pk, and an object of a slot that was not promoted
  # is %o<i>, allocated on the stack at entry.
  class Fn
    attr_reader :lines, :dbg_file, :asan_data

    # globals: the raw names of the module globals that are emitted (a reference to any other global raises).
    # facts: the function's FnFacts, from the module's walk (scan_functions), or nil: then it is walked here.
    def initialize(form, globals = {}, abi = {}, link = {}, facts = nil)
      @facts = facts
      if @facts.nil?
        @facts = FnFacts.new({}, false, 0, false, false, true)
        Qbe.scan_form(form, @facts, nil)
      end
      @ubfiles = (link[:ubfiles] ||= {})
      @loc = nil
      @form = form
      @globals = globals
      @abi = abi
      @link = link
      @name = Qbe.symbol(form[1].raw)
      @ret = nil
      @params = nil
      @slots = []
      @blocks = []
      fi = 2
      fn_len = form.size
      while fi < fn_len
        fx = form[fi]
        fh = head(fx)
        if fh == "bb"
          @blocks << fx
        elsif fh == "slot"
          @slots << fx
        elsif fh == "ret"
          @ret ||= fx
        elsif fh == "params"
          @params ||= fx.drop(1)
        end
        fi += 1
      end
      @sret = nil      # the AbiInfo of an aggregate result (the function returns its buffer, the C convention)
      @alias = {}      # a register that names another value: the sret parameter names the result buffer
      @tls_cache = {}  # a thread-local global (raw name) => the temporary that holds its address (hoist_tls)
      @empty_bufs = [] # the buffers of the empty by-value parameters (their registers name them)
      @lines = []
      @zeroed = {}     # a local slot that a bit-field access reads before any store: zeroed (see zero_slot_once)
      @temps = 0
      @types = {}
      @narrow_loads = {}
      @wide_loads = {}
      @params_set = {}
      @param_cache = {}
      @reg_cache = {}
      @f16_params = [] # the numbers of the _Float16 parameters (they arrive in an SSE register)
      @slot = {}
      @jumper = {}     # [target block, source block] => the emitted label whose jump reaches target
      @phi_expr = {}   # [block, pred, phi register] => the temporary of an expression phi operand
      @sp_objs = []    # --safe: [temporary, size] of the frame objects this function registers
      @asan_alloca = false   # --asan: the function has an alloca, so it keeps the head of its chain in the slot %aah
      @asan_data = []  # --asan: the data items of the fake frames' descriptions (function_text writes them before the function)
      @asan_fakes = [] # --asan, use after return: [fake frame temporary, its size, its class] of each slot that has one
      @asan_ssz = {}   # --asan: the slot's name ($"x") => its exact size, for the elision of checks
      @asan_known = {} # --asan: a register => [slot name, byte offset] when it holds a constant offset into a slot's own object
      @asan_osz = {}   # --asan: the slot's temporary (%oN) => its size rounded up to 8, for the scope facts
      @asan_objs = []  # --asan: [index, temporary of the left redzone, size of the object rounded up to 8] of each slot in memory
    end

    def emit
      split_wide_phis
      header
      allocs
      escape_slots if @facts.callees.any? { |raw, _| RETURNS_TWICE.key?(raw) }
      drop_halted_edges
      plan_phis
      moved, late = late_increments
      @prof_pad_used = false
      @prof_pass_through = Qbe.prof && Qbe.cxx && @form.drop(2).none? { |p| p.is_a?(Array) && %w[eh-noexcept eh-spec].include?(head(p)) }
      @blocks.each do |b|
        @cur = b[1].to_s
        @label = block_label(@cur)
        @loc = Qbe.ubsan ? ub_block_loc : nil
        @lines << "@#{@label}"
        items = b
        first = 2
        # A trap or unreachable ends the block in QBE (hlt): what follows it in the SSA block is dead, and QBE rejects an
        # instruction after hlt, so the block is cut there.
        ehu = nil
        halt = nil
        i = 2
        while i < b.size
          h = b[i][0]
          if h == "eh-unwind"
            ehu ||= b[i]
          elsif h == "trap" || h == "unreachable"
            halt ||= i
          end
          i += 1
        end
        @eh_block_line ||= {}
        @eh_block_line[@label] = ehu && "  ehunwind #{ehu[1] == "0" ? "0" : "@#{block_label(ehu[1])}"}"
        if @prof_pass_through && ehu.nil? && prof_pass_through?(b[2..])
          items = b[2..]
          items.insert(items.index { |it| head(it) != "phi" } || items.size, ["prof-unwind"])
          first = 0
          halt = items.index { |it| %w[trap unreachable].include?(head(it)) }
          @eh_block_line[@label] = "  ehunwind @#{PROF_PAD}"
          @prof_pad_used = true
        end
        @pad_line = @eh_block_line[@label]
        last = halt || items.size - 1
        i = first
        while i < last
          item = items[i]
          item_lines(item) unless !moved.empty? && head(item) == "let" && moved[item[1]]
          i += 1
        end
        late[@cur]&.each { |item| item_lines(item) } unless halt
        pending_phi_operands(@cur)
        item_lines(items[last]) if last >= first
      end
      @lines.concat(prof_pad_lines) if @prof_pad_used
      @lines << "}"
      resolve_phi_predecessors
      eh_relabel if @eh_block_line&.values&.any?
      drop_bare_dbgloc if Qbe.asan || Qbe.debug_lines
      self
    end

    private

    # A dbgloc with nothing after it in its block but the jmp or ret locates no instruction of its own, and it stands
    # between a call and the ret, where QBE then makes no tail call: with -g the code would differ from the code without
    # it. Such a line goes. (QBE itself threads a jump through a block of dbgloc lines, and its vectorizer skips them.)
    def drop_bare_dbgloc
      out = []
      @lines.each_with_index do |l, i|
        if l.start_with?("  dbgloc ")
          j = i + 1
          j += 1 while j < @lines.length && (@lines[j].start_with?("  dbgloc ") || @lines[j].start_with?("  ehunwind "))
          next if j < @lines.length && (@lines[j].start_with?("  jmp ") || @lines[j].start_with?("  ret"))
        end
        out << l
      end
      @lines = out
    end

    # The symbol the function is defined under: the body of a hidden entry is NAME.nfcxxhid. --profile names this symbol.
    def prof_symbol
      @hidden_name ? "#{@name}.nfcxxhid" : @name
    end

    # --profile and an exception (docs/notes/profiler.md, "Path B"): the exit hook must run when the unwinder leaves the function,
    # or the profile keeps the call open. A call with no state (no landing pad of its own) unwinds through the function, so its
    # block gets a landing pad of the function, PROF_PAD: a cleanup that runs the exit hook and resumes the unwind. A pad's own
    # state (the cleanups and catch clauses of a try) resumes through _Unwind_Resume, which is where the exit hook is called
    # (item_lines, "eval"). A function with a noexcept or dynamic exception specification keeps its own states: an exception
    # that leaves it is the terminate or unexpected path, not an unwind through the function.
    PROF_PAD = "nfprofpad"

    # Whether a block with no eh-unwind line needs the function's profiling pad: it makes a call, and it is not the block that
    # resumes the unwind (that one is a call of _Unwind_Resume and gets the exit hook instead).
    def prof_pass_through?(items)
      return false unless @prof_pass_through
      return false if items.any? { |it| resume_eval?(it) }

      items.any? { |it| contains_call?(it) }
    end

    def resume_eval?(item)
      head(item) == "eval" && head(item[1]) == "call" && item[1][2].is_a?(Ref) && item[1][2].sigil == "&" &&
        Qbe.symbol(item[1][2].raw) == "_Unwind_Resume"
    end

    # The landing pad of the profiled function's pass-through calls: its exit hook, then the unwind goes on. QBE gives the
    # calls of a landing pad block no call site (ehpad makes the block EhTerm), and the unwinder looks the resume call up
    # in the LSDA when it re-enters the frame: so the exit hook and _Unwind_Resume are in a block of their own, which is
    # not a pad and has the call site of an unwind through the function (no pad, action 0).
    PROF_RESUME = "nfprofresume"

    def prof_pad_lines
      [ "@#{PROF_PAD}", "  ehpad 1", "  %nfprof_exc =l ehptr", "  jmp @#{PROF_RESUME}",
        "@#{PROF_RESUME}", "  call $__nfcxx_prof_exit_addr(l $#{prof_symbol})",
        "  call $_Unwind_Resume(l %nfprof_exc)", "  hlt" ]
    end

    def header
      sig = []
      @ints = 0             # integer argument registers taken so far (AArch64)
      @ints_unknown = false
      @hidden_name = nil
      @variadic = false
      @params.each_with_index do |p, i|
        case head(p)
        when "param"
          if Qbe.aarch64 && p.drop(4).any? { |x| head(x) == "hidden-result" }
            # EDG's class result (a void function with a result pointer first). On AArch64 the pointer arrives in x8, so the body
            # takes it after the integer arguments; the entry (pathb-hidden-entry, scripts/pathb-ssa-build) moves x8 there.
            raise QbeUnsupported, "more than one hidden result" if @hidden_name
            @hidden_name = p[1][1..]
            @types[p[1]] = p[3]
            @params_set[p[1]] = true
          elsif head(p[3]) == "byval"
            info = aggregate_info(p[3][1], "passed")
            @types[p[1]] = ["ptr", "void"]
            if info.shape == "empty"
              # An empty class is passed as nothing; the function sees the address of a buffer of its own.
              @alias[p[1]] = "%ebuf#{i}"
              @empty_bufs << "%ebuf#{i}"
            else
              # A by-value aggregate is passed as its QBE aggregate type; the register is the address of that copy.
              if even_pad?(info, @ints)
                sig << "l %ppad#{i}"   # the register AAPCS64 skips before the 16-byte aligned aggregate (even_pad?)
                @ints += 1
              end
              sig << "#{info.tn} %p#{p[1][1..]}"
              @ints += info.ints || 0
              @ints_unknown ||= info.ints.nil?
              @params_set[p[1]] = true
              @sp_objs << ["%p#{p[1][1..]}", info.size + Qbe::SP_NOPAD] if Qbe.safe
            end
          elsif p.drop(4).any? { |x| head(x) == "static-chain" }
            # the second entry of a nested C function (be/nfcxx_nested_ir.h): QBE's env parameter, in rax (x9 on AArch64)
            raise QbeUnsupported, "a static chain that is not the first parameter" unless sig.empty?
            @types[p[1]] = p[3]
            sig << "env %p#{p[1][1..]}"
            @params_set[p[1]] = true
          elsif Qbe.f16?(p[3])
            # A _Float16 arrives in the low 16 bits of an SSE register: its pattern is taken from there.
            @types[p[1]] = p[3]
            sig << "s %p#{p[1][1..]}"
            @alias[p[1]] = "%h#{p[1][1..]}"
            @f16_params << p[1][1..]
          else
            @types[p[1]] = p[3]
            sig << "#{Qbe.param_cls(p[3])} %p#{p[1][1..]}"
            @ints += 1 unless %w[s d].include?(Qbe.cls(p[3]))
            @params_set[p[1]] = true
          end
        when "sret"
          raise QbeUnsupported, "more than one sret parameter" if @sret
          @sret = aggregate_info(p[2], "returned")
          @alias[p[1]] = "%sretbuf"
          @types[p[1]] = ["ptr", "void"]
        when "ellipsis"
          # A variadic function: the `...` follows the named parameters (its arguments are read with vastart/vaarg).
          sig << "..."
          @variadic = true
        else raise QbeUnsupported, "#{head(p)} parameter"
        end
      end
      if @hidden_name
        if @variadic || @ints_unknown || @ints > 7
          # No integer argument register is known to be free: x9, QBE's environment parameter, which is no argument's.
          sig.unshift("env %p#{@hidden_name}")
          @hidden_ints = 9
        else
          sig << "l %p#{@hidden_name}"
          @hidden_ints = @ints
        end
      end
      ret = if @sret && @sret.shape != "empty" then "#{@sret.tn} "
            elsif @sret || @ret[1] == "void" then ""
            else "#{Qbe.abi_cls(@ret[1])} "
            end
      # A (weak) function (an inline or template instance) is weak in the object file, as the IR says: the driver writes
      # the .weak directive for the marker.
      # (weak attr), __attribute__((weak)) on a definition, is the same: a weak symbol that is also an interface symbol.
      weak = @form.drop(2).any? { |p| p.is_a?(Array) && head(p) == "weak" }
      @lines << "# pathb-weak #{@name}" if weak
      @lines << "# pathb-weak-attr #{@name}" if weak && @form.drop(2).any? { |p| p.is_a?(Array) && head(p) == "weak" && p.length == 2 }
      # A static function has internal linkage: without `export` the symbol is local to the object (two units with a static
      # inline `read32le` each, TinyCC's, otherwise collide at link time).
      static = @form.drop(2).any? { |p| p.is_a?(Array) && head(p) == "static" }
      # (section "S"): __attribute__((section("S"))) on the function, allocated and executable (the kernel's __init: .init.text).
      sec = @form.drop(2).find { |p| p.is_a?(Array) && head(p) == "section" }
      secl = sec ? "section #{sec[1].raw} \"ax\" " : ""
      if @hidden_name
        # The entry (NAME, the AAPCS64 symbol, assembled by scripts/pathb-ssa-build) is global unless static or weak.
        @lines << "# pathb-hidden-entry #{@name} #{@hidden_ints} #{static ? "local" : (weak ? "weak" : "global")}"
        @lines << "#{secl}function #{ret}$#{@name}.nfcxxhid(#{sig.join(", ")}) {"
      else
        @lines << "#{static ? "" : "export "}#{secl}function #{ret}$#{@name}(#{sig.join(", ")}) {"
      end
      @lines << "@start"
      @lines << "  call $__nfcxx_prof_enter_addr(l $#{prof_symbol})" if Qbe.prof
      eh_header
      @f16_params.each { |n| f16_from_sse("%h#{n}", "%p#{n}") }
    end

    # The AbiInfo of an aggregate that is passed or returned by value: it must have an abi-type, and its class must be
    # one this emitter passes (not an empty class, not an unsupported one).
    def aggregate_info(tyform, what)
      # A const or volatile struct is passed and returned as the struct: the qualifier does not change its layout.
      tyform = unqual(tyform)
      raise QbeUnsupported, "#{what} aggregate #{sx(tyform)}" unless head(tyform) == "struct" || head(tyform) == "union"

      info = @abi[Qbe.name_of(tyform[1])]
      raise QbeUnsupported, "#{what} aggregate #{sx(tyform)} has no abi-type" if info.nil?
      raise QbeUnsupported, "#{what} by value: #{info.why}" if info.shape == "unsupported"

      info
    end

    # The order of the locals under the stack protector: a scalar, a struct or a union, an array, a character array.
    # (A long double is an array of 16 unsigned char in the IR: it is among the arrays.)
    def guard_rank(type)
      type = Qbe.unqual(type)
      type = Qbe.unqual(type[1]) if head(type) == "volatile"
      case head(type)
      when "array" then %w[char signed_char unsigned_char].include?(Qbe.unqual(type[2])) ? 3 : 2
      when "struct", "union" then 1
      else 0
      end
    end

    # [size, alignment] of a slot's object: the slot's own (slot NAME TYPE SIZE ALIGN), or a scalar's type size.
    def slot_size_align(s)
      size = s.size > 4 ? Qbe.int_lit(s[3]) : Qbe.size(s[2])
      [size, s.size > 4 ? Qbe.int_lit(s[4]) : size]
    end

    # Stack slots whose lifetimes never overlap share one object, so a function that inlined a callee (or a dozen) has the frame of
    # the largest, not of all of them (QBE gives each alloc a frame offset of its own). The lifetimes are the facts that the inliner
    # puts around each inlined body (scripts/pathb-ir-opt.rb --scope-facts): (life-start $"x") where the callee's frame is entered and
    # (life-end $"x") where it is left. A slot is in scope from a life-start along every path to a life-end; two slots conflict when
    # one starts while the other is in scope on some path, and a slot with no facts conflicts with all (it is not shared). A slot
    # that is named outside its scope (a direct use the facts do not cover) is not shared either: only addresses derived from
    # inside the scope are trusted to die with it, as the language requires. Returns { index of a slot => index of the first slot
    # of its group }; a slot that does not share is not a key. --asan and --safe register every slot as an object of its own.
    def share_slots
      return {} if Qbe.asan || Qbe.safe || !@facts.lifetimes

      index = {}
      @slots.each_with_index { |s, i| index[s[1].raw] = i }
      has_life = false
      @blocks.each do |b|
        k = 2
        while k < b.size
          if head(b[k]) == "life-start"
            has_life = true
            break
          end
          k += 1
        end
        break if has_life
      end
      return {} unless has_life

      by_num = {}
      succs = {}
      scope_in = {}
      work = []
      queued = {}
      @blocks.each do |b|
        bn = b[1].to_s
        by_num[bn] = b
        succs[bn] = block_successors(b[-1])
        scope_in[bn] = {}
        work << bn
        queued[bn] = true
      end
      until work.empty?
        n = work.shift
        queued[n] = false
        cur = scope_in[n].dup
        blk = by_num[n]
        k = 2
        blen = blk.size
        while k < blen
          scope_step(blk[k], index, cur, nil, nil, nil)
          k += 1
        end
        succs[n].each do |s|
          next unless scope_in[s]

          grew = false
          cur.each_key do |k2|
            next if scope_in[s][k2]

            scope_in[s][k2] = true
            grew = true
          end
          next if !grew || queued[s]

          queued[s] = true
          work << s
        end
      end
      conflict = {}
      rogue = {}
      @derived = derived_slots(index)
      return {} if @derived.nil?
      tmp_out = []
      @blocks.each do |b|
        cur = scope_in[b[1].to_s].dup
        k = 2
        blen = b.size
        while k < blen
          scope_step(b[k], index, cur, conflict, rogue, tmp_out)
          k += 1
        end
      end
      share = {}
      members = {}   # representative => its members' indexes (itself included)
      @slots.each_index do |i|
        next if rogue[i] || !conflict.key?(i)   # no (life-start) of its own: no facts, or one that was never entered

        rep = members.keys.find { |r| members[r].none? { |m| conflict[i][m] } }
        if rep
          share[i] = rep
          members[rep] << i
        else
          members[i] = [i]
        end
      end
      share
    end

    # The slots a statement or terminator names: [index, ...] of the slot atoms inside it, and of the registers that hold an address
    # derived from a slot (derived_slots).
    def slots_named(x, index, out)
      if x.is_a?(Ref)
        i = x.sigil == "$" ? index[x.raw] : nil
        out << i if i
      elsif x.is_a?(String)
        if @derived && (d = @derived[x])
          out.concat(d)
        end
      elsif x.is_a?(Array)
        k = 0
        n = x.size
        while k < n
          slots_named(x[k], index, out)
          k += 1
        end
      end
      out
    end

    # Registers that hold an address derived from slots (a slot's own address, an offset, index or bitcast of it, a select, a phi or a
    # copy of those, and the pointer a call returns when it is given one): register => the indexes of the slots. A use of such a
    # register outside a slot's scope counts as naming the slot there, so a slot whose address is still in a register after its scope
    # has ended is not shared (the facts say where the language puts the end; the address may outlive it by a mistake of the facts).
    DERIVING = { "offset" => true, "index" => true, "bitcast" => true, "addr" => true, "select" => true, "p2i" => true, "i2p" => true }.freeze
    DERIVED_LIMIT = 256
    DERIVED_WORK = 40

    def derived_slots(index)
      derived = {}
      items = []
      users = {}   # register => the indexes of the items that read it
      reads = []
      @blocks.each do |b|
        k = 2
        blen = b.size
        while k < blen
          it = b[k]
          k += 1
          h = head(it)
          if h == "phi"
            idx = items.size
            items << it
            reads.clear
            collect_register_reads_from(it, 3, reads)
            reads.each { |r| (users[r] ||= []) << idx }
          elsif h == "let"
            rv = it[3]
            if rv.is_a?(Ref) || rv.is_a?(String) ||
               (rv.is_a?(Array) && (DERIVING.key?(head(rv)) || (head(rv) == "call" && it[2].is_a?(Array) && head(it[2]) == "ptr")))
              idx = items.size
              items << it
              reads.clear
              collect_register_reads(rv, reads)
              reads.each { |r| (users[r] ||= []) << idx }
            end
          end
        end
      end
      # A worklist, not passes over the whole function until nothing changes: an item is looked at again only when a register it
      # reads got a new set of slots (prism.c's parse_expression has 400,000 of them, and a pass is a pass too many).
      work = (0...items.size).to_a
      queued = Array.new(items.size, true)
      pos = 0
      while pos < work.size
        k = work[pos]
        pos += 1
        queued[k] = false
        it = items[k]
        src = []
        if head(it) == "phi"
          j = 3
          n = it.size
          while j < n
            slots_of_operand(it[j][1], index, derived, src)
            j += 1
          end
        elsif it[3].is_a?(Array) && head(it[3]) == "call"
          slots_of_call(it, index, derived, src)
        else
          slots_of_operand(it[3], index, derived, src)
        end
        next if src.empty? || derived[it[1]] == src
        # A register derived from hundreds of slots, or a worklist that keeps going: a function that big (prism.c's parse_expression:
        # thousands of slots, phis that merge them) has no frame worth sharing, and the sets make this quadratic. Not shared.
        return nil if src.size > DERIVED_LIMIT || pos > DERIVED_WORK * items.size

        derived[it[1]] = src
        (users[it[1]] || []).each do |u|
          next if queued[u]

          queued[u] = true
          work << u
        end
      end
      derived
    end

    # The registers (strings) inside an item's operands.
    def collect_register_reads(x, out)
      if x.is_a?(String)
        out << x if x.getbyte(0) == 37
      elsif x.is_a?(Array)
        k = 0
        n = x.size
        while k < n
          collect_register_reads(x[k], out)
          k += 1
        end
      end
    end

    def collect_register_reads_from(x, k, out)
      n = x.size
      while k < n
        collect_register_reads(x[k], out)
        k += 1
      end
    end

    # Adds to out the slots an operand or an address expression derives from.
    def slots_of_operand(v, index, derived, out)
      if v.is_a?(Ref)
        i = v.sigil == "$" ? index[v.raw] : nil
        out << i if i && !out.include?(i)
      elsif v.is_a?(String)
        if (d = derived[v])
          d.each { |i| out << i unless out.include?(i) }
        end
      elsif v.is_a?(Array) && DERIVING.key?(head(v))
        k = 1
        n = v.size
        while k < n
          y = v[k]
          slots_of_operand(y, index, derived, out) if y.is_a?(Ref) || y.is_a?(String) || y.is_a?(Array)
          k += 1
        end
      end
      out
    end

    # A call that returns a pointer (let R (ptr ...) (call ...)) may return one of its arguments.
    def slots_of_call(it, index, derived, out)
      return out unless it[2].is_a?(Array) && head(it[2]) == "ptr"

      call = it[3]
      k = 3
      n = call.size
      while k < n
        slots_of_operand(call[k], index, derived, out)
        k += 1
      end
      out
    end

    # One statement of a block, run on the set `cur` of the slots in scope (indexes). With `conflict` and `rogue` (the last pass, on
    # the sets that the fixpoint found) it also records which slots overlap and which are named outside their scope.
    def scope_step(it, index, cur, conflict, rogue, tmp_out)
      case head(it)
      when "life-start"
        i = it[1].is_a?(Ref) ? index[it[1].raw] : nil
        return unless i

        if conflict
          conflict[i] ||= {}
          cur.each_key do |o|
            next if o == i

            conflict[i][o] = true
            (conflict[o] ||= {})[i] = true
          end
        end
        cur[i] = true
      when "life-end"
        i = it[1].is_a?(Ref) ? index[it[1].raw] : nil
        cur.delete(i) if i
      else
        return unless rogue

        tmp_out.clear
        slots_named(it, index, tmp_out)
        tmp_out.each { |i| rogue[i] = true unless cur[i] }
      end
    end

    # The block numbers a terminator jumps to.
    def block_successors(term)
      case head(term)
      when "br" then [term[1].to_s]
      when "eh-entry" then term[1..].map(&:to_s)
      when "condbr" then [term[2].to_s, term[3].to_s]
      when "switch" then term[2..].select { |c| head(c) == "case" || head(c) == "default" }.map { |c| c.last.to_s }
      else []
      end
    end

    # AArch64 (AAPCS64 C.8): an aggregate with 16-byte alignment that is passed in integer registers starts at an even one,
    # so a call or a definition with `ints` integer registers used before it skips one. QBE's arm64 ABI does skip it, but
    # leaves the skipped register live through the call (spill.c: the register set at a block end is not rglob, an assertion).
    # The emitter takes the skipped register itself instead: a zero integer argument before the aggregate, and an unused
    # integer parameter before it in the definition. The aggregate then starts at the same register AAPCS64 gives it.
    # Darwin's convention skips none.
    def even_pad?(info, ints)
      Qbe.aarch64 && !Qbe.darwin && info.shape == "leaves" && info.align == 16 && info.ints.to_i > 0 && ints.odd? && ints + info.ints <= 8
    end

    def allocs
      @lines << "  %sretbuf =#{Qbe.kp} alloc#{@sret.align >= 16 ? 16 : Qbe.csky && @sret.align <= 4 ? 4 : 8} #{[@sret.size, 1].max}" if @sret
      @sp_objs << ["%sretbuf", @sret.size + Qbe::SP_NOPAD] if @sret && @sret.size > 0 && Qbe.safe
      @empty_bufs.each do |name|
        @lines << "  #{name} =#{Qbe.kp} alloc8 8"
        @sp_objs << [name, 8 + Qbe::SP_NOPAD] if Qbe.safe
      end
      # The scratch word of the inline __atomic_exchange_N loops (atomic_xchg_lines): one per function, as they never nest.
      @lines << "  %axs =l alloc8 8" if xchg_inline? && @facts.callees.any? { |raw, _| raw.start_with?('"__atomic_exchange_') } &&
                                         @blocks.any? { |b| b[2..].any? { |it| contains_xchg?(it) } }
      # The operand block of the asm-block statements (asm_block_lines): one per function, as the statements never nest. A
      # block allocated at its statement is dynamic stack in QBE (only an alloc in the start block is a frame slot), so a
      # statement in a loop that does not return (the emulator loop of erts, process_main) grew the stack at every execution.
      asm_ops = @facts.asm_operands
      @lines << "  %asmb =#{Qbe.kp} alloc#{Qbe.kz} #{Qbe.kz * asm_ops}" if asm_ops > 0
      @share = share_slots
      group = {}   # a representative's index => [size, align] of its group's object: the largest of its members
      @share.each do |m, r|
        group[r] ||= slot_size_align(@slots[r])
        sz, al = slot_size_align(@slots[m])
        group[r] = [[group[r][0], sz].max, [group[r][1], al].max]
      end
      order = (0...@slots.size).to_a
      if Qbe.guard
        # The stack protector: the arrays go next to the guard word at the top of the frame, and the scalars below the
        # aggregates (gcc's order too), so that an overflow does not change a pointer on its way to the guard. QBE lays out the allocs by
        # alignment, then in this order, the last one highest: an array or an aggregate is an alloc16.
        rank = @slots.map { |s| guard_rank(s[2]) }
        @share.each { |m, r| rank[r] = [rank[r], rank[m]].max }
        order.sort_by! { |i| [rank[i], i] }
      end
      order.each do |i|
        s = @slots[i]
        @slot[s[1].raw] = "%o#{@share[i] || i}"
        next if @share.key?(i)   # a member of a group: its representative's object

        # A slot carries its own size and alignment (slot NAME TYPE SIZE ALIGN); a scalar's size is also its type's.
        size, align = group[i] || slot_size_align(s)
        a = [16, 8, 4, 2].find { |k| align >= k } || 1
        a = 16 if rank && rank[i] > 0
        # csky: QBE moves an aggregate (a by-value argument or result) in halfwords and words, which trap off their
        # alignment: every object of the frame is at least word aligned
        a = 4 if Qbe.strict && a < 4
        # csky aligns long long and double on 4 (gcc's BIGGEST_ALIGNMENT), and its frames are only word aligned: an 8 would
        # make every such slot a dynamic allocation
        a = 4 if Qbe.csky && a == 8
        if Qbe.asan
          @asan_ssz["$#{s[1].raw}"] = size
          asan_slot(i, [size, 1].max, align, s[1].raw)
          next
        end
        # --safe: a slot is registered, with one byte of padding after it (as the emitter pads an escaped slot).
        pad = Qbe.safe ? 1 : 0
        @sp_objs << ["%o#{i}", size] if Qbe.safe
        if align > 16
  # QBE's alloc has no alignment past 16: take the object from a 16-aligned block with align - 16 bytes spare,
  # and round its address up (as pathb-qbe-emit.rb does for an over-aligned slot).
  @lines << "  %o#{i}r =#{Qbe.kp} alloc16 #{[size, 1].max + pad + align}"
  @lines << "  %o#{i}a =#{Qbe.kp} add %o#{i}r, #{align - 1}"
  @lines << "  %o#{i} =#{Qbe.kp} and %o#{i}a, #{-align}"
else
  @lines << "  %o#{i} =#{Qbe.kp} alloc#{a} #{[size, 1].max + pad}"
end
      end
      unless @sp_objs.empty?
        @lines << "  call $__nfcxx_sp_frame(w #{@sp_objs.length}, ..., #{Qbe.sp_pairs(@sp_objs)})"
      end
      if Qbe.asan && @blocks.any? { |b| b[2..].any? { |it| head(it) == "let" && it[3].is_a?(Array) && head(it[3]) == "alloca" } }
        @asan_alloca = true
        @lines << "  %aah =l alloc8 8"
        @lines << "  storel 0, %aah"
      end
      asan_poison
      @blocks.each do |b|
        k = 2
        while k < b.size
          note_type(b[k])
          k += 1
        end
      end
      hoist_tls if @facts.thread_locals
    end

    # The address of a thread-local object, in a temporary. On -fPIC x86-64 Linux it is the general-dynamic model: a call to
    # the helper __pathb_tlsaddr_SYM (scripts/pathb-ssa-build appends it), which calls __tls_get_addr. The initial-exec form
    # (the thread pointer plus an offset from the GOT, the only TLS form QBE has) makes the linker mark a shared object
    # DF_STATIC_TLS, and dlopen then fails once the static TLS surplus is used up ("cannot allocate memory in static TLS
    # block", tests/eval). An executable keeps initial-exec, which the linker resolves for any module.
    def tls_address(raw)
      sym = Qbe.symbol(raw)
      t = fresh
      if Qbe.win64
        info = @globals[raw]
        cell = "$__emutls_v.#{sym}"
        if info && info[:extern]
          cell = fresh
          @lines << "  #{cell} =l copy extern $__emutls_v.#{sym}"
        end
        @lines << "  #{t} =l call $__emutls_get_address(l #{cell})"
      elsif Qbe.pic && !Qbe.aarch64 && !Qbe.darwin && !Qbe.ptr32 && sym.match?(/\A[A-Za-z_][A-Za-z0-9_]*\z/)
        helper = "tlsaddr:#{sym}"
        asm_helpers << helper unless asm_helpers.include?(helper)
        @lines << "  #{t} =l call $__pathb_tlsaddr_#{sym}()"
      else
        @lines << "  #{t} =l copy extern thread $#{sym}"
      end
      t
    end

    # Whether op() addresses x (a @ref) as a thread-local object: the thread pointer plus the object's offset.
    def tls_global?(x)
      info = @globals[x.raw]
      return false unless info && info[:thread]
      return false if info[:weak] && info[:extern]

      true
    end

    # A thread-local object's address is `mov %fs:0, r; add sym@gottpoff(%rip), r` at every reference, and QBE does not share
    # them. The EH stack top and the current region (__curr_eh_stack_entry, __eh_curr_region) are read and written at every
    # push and pop of every frame. A global the function names three times or more has its address computed once, in the entry block,
    # and shared (as GCC does: a function runs on one thread, so the address does not change under it).
    def hoist_tls
      counts = {}
      walk = lambda do |x|
        if x.is_a?(Ref)
          counts[x.raw] = (counts[x.raw] || 0) + 1 if x.sigil == "@" && tls_global?(x)
        elsif x.is_a?(Array)
          x.each { |y| walk.call(y) }
        end
      end
      @blocks.each { |b| walk.call(b[2..]) }
      counts.each do |raw, n|
        next if n < 3
        @tls_cache[raw] = tls_address(raw)
      end
    end

    # --asan: the slot as [left redzone | object | right redzone]. The object keeps its alignment (a 16-aligned block with
    # the left redzone before it, so an object of up to 16 stays aligned; a larger alignment is rounded up inside a block
    # with that much spare). Its size is rounded up to 8, the shadow granule, so the right redzone starts on a granule.
    def asan_slot(i, size, align, name = '""')
      rz = Qbe::ASAN_RZ
      osz = (size + 7) & ~7
      total = rz + osz + rz
      if align > 16
        @lines << "  %o#{i}r =l alloc16 #{total + align}"
        @lines << "  %o#{i}q =l add %o#{i}r, #{rz + align - 1}"
        @lines << "  %o#{i} =l and %o#{i}q, #{-align}"
        @lines << "  %o#{i}l =l sub %o#{i}, #{rz}"
      else
        frame = (total + 63) & ~63
        cls = (0..10).find { |c| (64 << c) >= frame }
        if cls
          asan_fake_frame(i, size, total, frame, cls, name)
        else
          @lines << "  %o#{i}l =l alloc16 #{total}"
        end
        @lines << "  %o#{i} =l add %o#{i}l, #{rz}"
      end
      @asan_objs << [i, "%o#{i}l", osz]
      @asan_osz["%o#{i}"] = osz
    end

    # --asan, milestone 6 (use after scope): (decl $"x" val|ref) unpoisons the local's object, (scope-end $"x") poisons it, with
    # libasan's stack-memory calls, so a read after the scope reports stack-use-after-scope (the front end prints the facts under
    # NFCXX_IR_SCOPES=1). Only a slot in memory has an object; the facts of a promoted slot never get here (pathb-ssa.rb).
    def asan_scope(item, entering)
      return unless Qbe.asan

      ref = item[1]
      return unless ref.is_a?(Ref) && ref.sigil == "$"

      tmp = @slot[ref.raw]
      osz = tmp && @asan_osz[tmp]
      return unless osz

      @lines << "  call $__asan_#{entering ? 'unpoison' : 'poison'}_stack_memory(l #{tmp}, l #{osz})"
    end

    # --asan, milestone 7 (use after return): the slot's frame is libasan's fake frame when it can give one (the runtime keeps a fake
    # stack per thread; __asan_stack_malloc_N(frame) returns 0 when detect_stack_use_after_return is off or the class is full), else
    # the real frame, which is always allocated too (qbe's asanalloc, docs/notes/asan.md): the base is picked branch-free,
    # and gcc's header goes in front of the object (the magic, the description, the pc), as libasan reads it for the report.
    # asan_leave gives the fake frame back, and libasan then poisons it as stack-use-after-return.
    def asan_fake_frame(i, size, total, frame, cls, name)
      nm = name.delete('"').chars.map { |c| (c >= "A" && c <= "Z") || (c >= "a" && c <= "z") || (c >= "0" && c <= "9") || c == "_" || c == "." ? c : "_" }.join
      desc = "__asan_desc.#{@name}.#{i}"
      @asan_data << "data $#{desc} = align 1 { b \"1 #{Qbe::ASAN_RZ} #{size} #{nm.length} #{nm}\", b 0 }"
      @lines << "  %o#{i}rl =l alloc16 #{total}"
      @lines << "  %o#{i}f =l call $__asan_stack_malloc_#{cls}(l #{frame})"
      @lines << "  %o#{i}n =l sub 0, %o#{i}f"
      @lines << "  %o#{i}m0 =l or %o#{i}f, %o#{i}n"
      @lines << "  %o#{i}m =l sar %o#{i}m0, 63"
      @lines << "  %o#{i}x0 =l xor %o#{i}rl, %o#{i}f"
      @lines << "  %o#{i}x =l and %o#{i}x0, %o#{i}m"
      @lines << "  %o#{i}l =l xor %o#{i}rl, %o#{i}x"
      @lines << "  storel #{0x41B58AB3}, %o#{i}l"
      @lines << "  %o#{i}h8 =l add %o#{i}l, 8"
      @lines << "  storel $#{desc}, %o#{i}h8"
      @lines << "  %o#{i}h16 =l add %o#{i}l, 16"
      @lines << "  storel $#{@name}, %o#{i}h16"
      @asan_fakes << ["%o#{i}f", frame, cls]
    end

    # --asan: poison both redzones of every slot (after all the allocations, at the function's entry).
    def asan_poison
      @asan_objs.each do |i, left, osz|
        @lines << "  call $__asan_poison_memory_region(l #{left}, l #{Qbe::ASAN_RZ})"
        @lines << "  %o#{i}e =l add %o#{i}, #{osz}"
        @lines << "  call $__asan_poison_memory_region(l %o#{i}e, l #{Qbe::ASAN_RZ})"
      end
    end

    # --asan: before a return, the whole of each slot's block is addressable again, for the next frame on this stack.
    def asan_leave
      if @asan_alloca
        h = fresh
        @lines << "  #{h} =l loadl %aah"
        @lines << "  call $__nfcxx_asan_alloca_release(l #{h})"
      end
      @asan_objs.each do |_i, left, osz|
        @lines << "  call $__asan_unpoison_memory_region(l #{left}, l #{osz + 2 * Qbe::ASAN_RZ})"
      end
      # Each fake frame is given back on a branch (libasan's free reads the frame, so it is not called with 0).
      @asan_fakes.each do |fake, frame, cls|
        @temps += 1
        fr = "afr#{@temps}"
        nx = "afn#{@temps}"
        @lines << "  jnz #{fake}, @#{fr}, @#{nx}"
        @lines << "@#{fr}"
        @lines << "  call $__asan_stack_free_#{cls}(l #{fake}, l #{frame})"
        @lines << "@#{nx}"
        @label = nx
      end
    end

    def note_type(item)
      h = item[0]
      return unless h == "let" || h == "phi"

      @types[item[1]] = item[2]
      return if h == "phi" || Qbe.ptr32

      r = item[1]
      t = item[2]
      rv = item[3]
      # An integer load can extend directly to a long. QBE also
      # accepts the low word of that long at any original word uses.
      if head(rv) == "load" && t == rv[1] && t != "bool" && Qbe::CLASS[t] == "w"
        @narrow_loads[r] = true
      elsif head(rv) == "iconv" && Qbe.cls(t) == "l"
        @wide_loads[rv[2]] = true
      end
    end

    # -fsanitize: the location at the start of the block @label, which is the one at the end of the first block written that jumps to it
    # (a statement goes on over the blocks of its conditions, and only its first block has the (loc ...)).
    def ub_block_loc
      @ub_locs ||= {}
      @lines[(@ub_from || 0)..].each do |l|
        l.scan(/@([^\s,]+)/) { |(name)| @ub_locs[name] ||= @loc } if @loc && l.start_with?("  j")
      end
      @ub_from = @lines.size
      @ub_locs[@label]
    end

    # -fsanitize: the report of a failed check (be/nfcxx_ldrt.c, __nfcxx_ubsan_report), which does not return. KIND is scripts/pathb-qbe-emit.rb's
    # UB_KIND.
    def ub_report(kind) = "  call $__nfcxx_ubsan_report(w #{kind}, #{@loc ? sp_where : "l $__nfcxx_ubf#{@ubfiles["??"] ||= @ubfiles.length}, w 0"})"

    # the kinds of check_call's codes: a zero divisor, an overflow, a shift count, a conversion from a float, a null pointer, a subscript
    UB_CODE = [0, 2, 1, 3, 8, 5, 4, 9].freeze

    # The location a failed check reports: the file (its data name, see Qbe.ubfile_data) and the line of the last
    # (loc ...) statement before the check in its block, or 0 when there is none (pathb-qbe-emit.rb's sp_where).
    def sp_where
      return "l 0, w 0" if @loc.nil?

      idx = (@ubfiles[@loc[0]] ||= @ubfiles.length)
      "l $__nfcxx_ubf#{idx}, w #{@loc[1]}"
    end

    # A (loc FILE LINE) statement: the statements after it in the block are at that location.
    def set_loc(item)
      file = item[1].respond_to?(:raw) ? item[1].raw : item[1].to_s
      @loc = [Qbe.unescape_backslashes(file.delete_prefix('"').delete_suffix('"')), Qbe.int_lit(item[2])]
      asan_dbgloc
    end

    # --asan: the source line of an access, for libasan's report. QBE's `dbgfile` is a top-level directive that applies to the
    # functions after it, so a function takes the file of its first (loc ...) (module_il writes the `dbgfile` before it), and
    # a `dbgloc LINE` follows each (loc ...) of that file (a location from another file, an inlined header, is left out).
    # The assembler turns them into .file and .loc, so the object has a line table whether or not -g was given. With -g
    # (Qbe.debug_lines, pathb-ssa-build --debug-lines) every function has them too.
    def asan_dbgloc
      return unless Qbe.asan || Qbe.debug_lines

      file, line = @loc
      return if line <= 0 || file.empty? || (file.include?('"') || file.include?("\\") || file.include?("\n"))

      @dbg_file ||= file
      if file == @dbg_file
        @lines << "  dbgloc #{line}"
      elsif Qbe.debug_lines && !Qbe.asan
        # -g: a location of another file (code inlined from a header or, in a link-time module, from another unit). QBE's
        # dbgloc has a line and a column and no file, so the file travels in the column, DBG_FILE_BASE and its number in
        # Qbe.dbg_files, and the build's pass over QBE's assembly (pathb-ssa-build, dbg_file_locs!) turns the .loc back
        # into one of that file. Not with --asan, whose report reads the function's own file.
        id = (Qbe.dbg_files[file] ||= Qbe.dbg_files.size + 1)
        @lines << "  dbgloc #{line}, #{DBG_FILE_BASE + id}"
      end
    end

    # (asm-block "HEX" (opnd KIND "CODE" SIZE ARG)...): a general x86 template (be/nfcxx_ir.c). The operand block holds eight
    # bytes per operand: an input's value (zero-extended to 64 bits), a memory operand's address. The helper
    # (Qbe.asm_block) reads them, runs the template and writes the outputs back; they are stored to their addresses here.
    # The symbol and constant offset an address register stands for ([Ref, offset]), through the (bitcast), (offset) and
    # (index) lets that built it from an object's address; nil when it is anything else.
    def asm_symbol_of(x, depth = 0)
      return [x, 0] if x.is_a?(Ref) && x.sigil == "@"
      return nil unless x.is_a?(String) && depth < 16

      rv = @ptr_defs && @ptr_defs[x]
      return nil if rv.nil?

      case head(rv)
      when "bitcast"
        asm_symbol_of(rv[2], depth + 1)
      when "offset", "index"
        # (offset BASE BYTES) has its byte count as a literal; (index BASE N SCALE) an operand that must have folded to a const
        # (an inlined parameter: `&((const char *)boot_cpu_data.x86_capability)[bit >> 3]` is an offset and then an index).
        if head(rv) == "offset"
          return nil if rv[2].is_a?(String) && rv[2].start_with?("%")
          return nil if rv[2].is_a?(Array) && head(rv[2]) != "const"

          step = rv[2].is_a?(Array) ? rv[2][2] : rv[2]
        else
          return nil unless head(rv[2]) == "const"

          step = Qbe.int_lit(rv[2][2]) * Qbe.int_lit(rv[3])
        end
        base, off = asm_symbol_of(rv[1], depth + 1)
        return nil if base.nil?

        [base, off + Qbe.int_lit(step)]
      end
    end

    def asm_block_lines(item)
      ops = []
      clobbers = []
      labels = []
      item[2..].each do |o|
        if head(o) == "clobber"
          clobbers << o[1].raw.delete('"')
        elsif head(o) == "label"
          labels << o[1].raw.delete('"')
        elsif head(o) == "opnd"
          ops << { kind: o[1].to_s, code: o[2].raw.delete('"'), size: Qbe.int_lit(o[3]), arg: o[4],
                   name: o[5] ? o[5].raw.delete('"') : "", off: o[6] ? Qbe.int_lit(o[6]) : 0 }
        else
          raise QbeUnsupported, "asm-block: an operand that is not opnd"
        end
      end
      # immv / symv: an immediate that the front end could not fold ("i"(1 << (bit & 7)) of an inlined parameter): the
      # operand's value, after the folding of the e-graph, must be an integer constant or a symbol plus a constant offset.
      ops.each do |o|
        if o[:kind] == "immv"
          raise QbeUnsupported, "asm: an immediate operand that is not a constant" unless head(o[:arg]) == "const"

          o[:kind] = "imm"
          o[:arg] = ["const", Qbe.ptr32 ? "int" : "long", Qbe.int_lit(o[:arg][2]).to_s]
        elsif o[:kind] == "symv"
          base, off = asm_symbol_of(o[:arg])
          raise QbeUnsupported, "asm: an address operand that is not a symbol and a constant offset" if base.nil?

          o[:kind] = "sym"
          o[:arg] = base
          o[:off] = off
        end
      end
      # A memory operand on a global object ("m"(startup_gdt_descr), the kernel's lgdt of head64.c) is the object itself, `sym(%rip)`, as
      # gcc writes it: the pointer that the operand block would carry is an absolute address in a .head.text unit (qbe -A), and the code
      # runs identity-mapped there, before the page tables that map that address.
      ops.each do |o|
        next unless o[:kind] == "mem" && o[:code] == "m" && o[:arg].is_a?(Ref) && o[:arg].sigil == "@" && !Qbe.pic

        info = @globals[o[:arg].raw]
        next if info.nil? || info[:thread] || info[:weak]

        o[:kind] = "msym"
        o[:sym] = Qbe.symbol(o[:arg].raw)
      end
      ops.each { |o| o[:sym] = Qbe.symbol(o[:arg].raw) if o[:kind] == "sym" }
      ops.each { |o| o[:imm] = Qbe.int_lit(o[:arg][2]) if o[:kind] == "imm" }
      # A helper that names a symbol (a memory operand on a global, an "i" address) goes into the section of the function that calls it:
      # the kernel's modpost refuses a reference from .text to an __init object, which the helper of head64.c's `lgdt %0` of
      # startup_gdt_descr (.init.data) would be in .text.
      fsec = @form.drop(2).find { |p| p.is_a?(Array) && head(p) == "section" }
      sect = fsec && ops.any? { |o| %w[sym msym].include?(o[:kind]) } ? fsec[1].raw.delete('"') : nil
      raise QbeUnsupported, "an asm block on mips_psp" if Qbe.mips
      name, text = Qbe.rv32 ? Qbe.asm_block_rv32(item[1].raw.delete('"'), ops, clobbers, labels) : Qbe.csky ? Qbe.asm_block_csky(item[1].raw.delete('"'), ops, clobbers, labels) : Qbe.ptr32 ? Qbe.asm_block32(item[1].raw.delete('"'), ops, clobbers, labels) : Qbe.asm_block(item[1].raw.delete('"'), ops, clobbers, labels, sect)
      # `%=` is a number of the helper's own: two templates of a unit can define labels of one name with it (gmp's asm_%=_top)
      text = text.split(Qbe::ASM_UNIQUE, -1).join(name[-12..].to_i(16).to_s) if text.include?(Qbe::ASM_UNIQUE)
      (@link[:asm_texts] ||= {})[name] ||= text
      # The operand block: a cell for each operand, of the machine's word (8 bytes; 4 on the 32-bit targets, where an operand of
      # 8 bytes, a register pair, is refused).
      ws = Qbe.kz
      kp = Qbe.kp
      raise QbeUnsupported, "asm-block operand of 8 bytes on a 32-bit target" if Qbe.ptr32 && ops.any? { |o| o[:size] == 8 }
      blk = "%asmb" # allocated in the start block (allocs)
      addrs = {}
      ops.each_with_index do |o, i|
        slot = fresh
        @lines << "  #{slot} =#{kp} add #{blk}, #{ws * i}"
        if o[:kind] == "sym" || o[:kind] == "msym"
          # The symbol's address goes into the cell although the template names the symbol: the reference keeps a static
          # object that only the asm uses from being pruned.
          @lines << "  store#{kp} #{op(o[:arg])}, #{slot}"
        elsif o[:size] > 8 && %w[in out inout].include?(o[:kind])
          # a vector: the cell has the address of the value, which the helper reads and writes itself
          @lines << "  store#{kp} #{op(o[:arg])}, #{slot}"
        elsif %w[in inout mem].include?(o[:kind])
          v = op(o[:arg])
          val = v
          cls = nil
          if o[:kind] == "inout"
            # The operand is read first: its current value, at its address (the statement passes the address).
            ld = { 1 => "loadub", 2 => "loaduh", 4 => "loaduw", 8 => "loadl" }.fetch(o[:size]) do
              raise QbeUnsupported, "asm-block operand of #{o[:size]} bytes"
            end
            cls = o[:size] == 8 ? "l" : "w"
            val = fresh
            @lines << "  #{val} =#{cls} #{ld} #{v}"
          elsif o[:kind] == "in"
            # the address of a local or a global (the front end names the slot or the object: "D"(&val)) is a pointer
            cls = o[:arg].is_a?(Ref) ? "l" : Qbe.cls(operand_type(o[:arg]))
            if cls == "s" || cls == "d"
              bits = fresh
              @lines << "  #{bits} =#{cls == "s" ? "w" : "l"} cast #{v}"
              v = bits
              val = bits
              cls = cls == "s" ? "w" : "l"
            end
            raise QbeUnsupported, "asm-block input of class #{cls}" unless %w[w l].include?(cls)
          end
          if cls == "w" && !Qbe.ptr32
            ext = fresh
            @lines << "  #{ext} =l extuw #{val}"
            val = ext
          end
          @lines << "  store#{kp} #{val}, #{slot}"
        end
        addrs[i] = op(o[:arg]) if %w[out inout flag gsel].include?(o[:kind])
      end
      @lines << "  call $#{name}(#{kp} #{blk})"
      ops.each_with_index do |o, i|
        next unless %w[out inout flag gsel].include?(o[:kind]) && o[:size] <= 8

        slot = fresh
        @lines << "  #{slot} =#{kp} add #{blk}, #{ws * i}"
        load, store = { 1 => %w[loadub storeb], 2 => %w[loaduh storeh], 4 => %w[loaduw storew], 8 => %w[loadl storel] }
                      .fetch(o[:size]) { raise QbeUnsupported, "asm-block output of #{o[:size]} bytes" }
        t = fresh
        @lines << "  #{t} =#{o[:size] == 8 ? "l" : "w"} #{load} #{slot}"
        @lines << "  #{store} #{t}, #{addrs[i]}"
      end
    end

    def reg(name) = @reg_cache[name] ||= "%v#{name.byteslice(1, name.bytesize - 1)}"

    # How often each SSA register (`%N`) appears in the function: a `let` names its register once, so 1 means unused.
    def reg_uses
      @reg_uses ||= begin
        counts = Hash.new(0)
        walk = lambda do |x|
          if x.is_a?(String)
            counts[x] += 1 if Qbe.reg_name?(x)
          elsif x.is_a?(Array)
            x.each { |y| walk.call(y) }
          end
        end
        walk.call(@form)
        counts
      end
    end

    # If the only use of i + constant is the incoming value of i on
    # an unconditional back edge, compute it just before that jump.
    # This lets QBE update i in place after the body's last read.
    def late_increments
      edges = {}
      @phi_list.each do |num, phi|
        k = 3
        while k < phi.size
          pred, val = phi[k]
          k += 1
          next unless val.is_a?(String)

          src = @block_by_num[pred.to_s]
          next unless src && head(src.last) == "br" && src.last[1].to_s == num

          edges[val] = [phi[1], src[1].to_s]
        end
      end
      moved = {}
      late = {}
      return moved, late if edges.empty?

      @blocks.each do |b|
        b[2..].each do |it|
          next unless it[0] == "let" && head(it[3]) == "wadd" && (edge = edges[it[1]])

          rv = it[3]
          next unless head(rv) == "wadd" && rv[2] == edge[0] && head(rv[3]) == "const"
          next unless reg_uses[it[1]] == 2
          moved[it[1]] = true
          (late[edge[1]] ||= []) << it
        end
      end
      [moved, late]
    end

    def block_label(num) = "b#{num}"

    # Zero-cost exception tables (docs/notes/pathb-zero-cost-eh.md): the function's catch clause types and noexcept.
    def eh_header
      eh_nothrow_line
      @form.drop(2).each do |p|
        next unless p.is_a?(Array)
        # QBE's i386 target writes no exception tables (no CFI either): an exception would reach std::terminate
        if Qbe.ptr32 && !Qbe.strict && %w[eh-types eh-noexcept eh-spec].include?(head(p))
          raise QbeUnsupported, "exception tables on the 32-bit x86 target (QBE's i386 writes none)"
        end

        case head(p)
        when "eh-noexcept" then @lines << "  ehnoexcept"
        when "eh-spec" then @lines << "  ehspec #{p[1..].join(' ')}"
        when "eh-types"
          p[1..].each_with_index do |t, i|
            @lines << "  ehtype #{i + 1} #{t.is_a?(Ref) ? "$#{Qbe.symbol(t.raw)}" : "0"}"
          end
        end
      end
    end

    # The direct callees of a function with exception tables that let no exception out (Qbe.nothrow): their calls have
    # no call site entry.
    def eh_nothrow_line
      return unless @facts.exception_tables

      names = []
      @facts.callees.each_key do |raw|
        n = Qbe.symbol(raw)
        names << "$#{n}" if Qbe.nothrow.key?(n) || n.start_with?("__atomic_")
      end
      @lines << "  ehnothrow #{names.uniq.sort.join(" ")}" unless names.empty?
    end

    # A label the emitter writes inside an SSA block (a loop of an expansion) begins a QBE block, whose calls unwind to
    # the SSA block's pad too: its ehunwind line is written again after every such label.
    def eh_relabel
      cur = nil
      out = []
      @lines.each do |l|
        out << l
        if l.start_with?("@")
          name = l[1..]
          if @eh_block_line.key?(name)
            cur = @eh_block_line[name]
          elsif cur && name != "start" && name != PROF_PAD && name != PROF_RESUME
            out << cur
          end
        end
      end
      @lines = out
    end

    # QBE reads at most 63 predecessors in a phi ("too many arguments"). A block that has more (the join of the dispatch
    # switches of a computed-goto interpreter: Lua's lvm.c has 83 `goto *` and a label every one of them reaches) gets
    # its predecessors in groups of PHI_GROUP: each group jumps to a block of its own that merges the group's values with a
    # phi and jumps on, and the phi of the block reads one value per group.
    PHI_GROUP = 48

    def split_wide_phis
      extra = []
      next_num = @blocks.map { |b| b[1].to_s.to_i }.max.to_i + 1
      @blocks.each do |b|
        phis = b[2..].select { |it| head(it) == "phi" }
        next if phis.empty? || phis[0].size - 3 <= PHI_GROUP

        preds = phis[0][3..].map { |pr, _| pr }
        groups = []
        preds.each_slice(PHI_GROUP) { |g| groups << g }
        names = groups.each_index.map { |k| b[1].is_a?(Integer) ? next_num + k : (next_num + k).to_s }
        next_num += groups.size
        route = {}
        groups.each_with_index { |g, k| g.each { |pr| route[pr.to_s] = names[k] } }
        groups.each_with_index do |g, k|
          merged = phis.map do |ph|
            ["phi", "%wp#{ph[1][1..]}_#{k}", ph[2]] + ph[3..].select { |pr, _| route[pr.to_s] == names[k] }
          end
          extra << (["bb", names[k]] + merged + [["br", b[1]]])
        end
        target = b[1].to_s
        @blocks.each do |pb|
          next unless route.key?(pb[1].to_s)

          term = pb[-1]
          pb[-1] = retarget_term(term, target, route[pb[1].to_s]) if %w[br condbr switch].include?(head(term))
        end
        b.map! do |it|
          next it unless head(it) == "phi"

          ["phi", it[1], it[2]] + names.each_index.map { |k| [names[k], "%wp#{it[1][1..]}_#{k}"] }
        end
      end
      @blocks.concat(extra)
    end

    def retarget_term(term, target, to)
      return term unless to

      case term[0]
      when "br" then term[1].to_s == target ? ["br", to] : term
      when "condbr" then ["condbr", term[1], term[2].to_s == target ? to : term[2], term[3].to_s == target ? to : term[3]]
      else ["switch", term[1], term[2].map { |v, bl| [v, bl.to_s == target ? to : bl] }, term[3].to_s == target ? to : term[3]]
      end
    end

    # A block with a trap or unreachable is cut there (emit), so the jump at its end is not written: no phi may name the block.
    # `c ? x : (__builtin_trap(), 0)` has such a phi. A phi with no operand left is in a block that nothing reaches.
    def drop_halted_edges
      halted = {}
      @blocks.each { |b| halted[b[1].to_s] = true if b.drop(2).any? { |it| it[0] == "trap" || it[0] == "unreachable" } }
      return if halted.empty?

      @blocks.each do |b|
        k = 2
        while k < b.size
          it = b[k]
          b[k] = it[0, 3] + it.drop(3).reject { |pred, _| halted[pred.to_s] } if it[0] == "phi"
          k += 1
        end
      end
    end

    # Checks that need no emission: a switch's targets may not repeat where a phi reads them, and a phi operand that is an
    # expression is computed at the end of its predecessor, so the phi reads a temporary.
    def plan_phis
      @phi_blocks = {}
      @block_by_num = {}
      @pending = Hash.new { |h, k| h[k] = [] }
      phis = []       # [block, phi], and the switches
      switches = []
      @blocks.each do |b|
        num = b[1].to_s
        @block_by_num[num] = b
        k = 2
        while k < b.size
          it = b[k]
          h = it[0]
          if h == "phi"
            @phi_blocks[num] = true
            phis << [num, it]
          elsif h == "switch"
            switches << it
          end
          k += 1
        end
      end
      @phi_list = phis
      switches.each do |it|
        cases, default = switch_parts(it)
        seen = {}
        targets = cases.map(&:last) << default
        targets.each { |t| seen[t] = (seen[t] || 0) + 1 }
        dup = targets.find { |t| seen[t] > 1 }
        raise QbeUnsupported, "switch edges to block #{dup} that has phi" if dup && @phi_blocks[dup]
      end
      phis.each do |num, it|
        k = 3
        while k < it.size
          pred, v = it[k]
          k += 1
          next if v.is_a?(String) || !phi_computed?(v)

          name = "%pe#{it[1][1..]}_#{pred}"
          @pending[pred.to_s] << [name, v]
          @phi_expr[[num, pred.to_s, it[1]]] = name
        end
      end
    end

    # A phi names its predecessors by block. The label that jumps to a block is known only once the predecessor is
    # emitted (a split block may take the jump), so the phi carries a placeholder, resolved at the end.
    def phi_placeholder(target, pred) = "@@J#{target}_#{pred}@@"

    def resolve_phi_predecessors
      return if @phi_list.empty?   # (only a phi's line has a placeholder)

      @lines.map! do |l|
        Qbe.each_phi_placeholder(l) do |target, pred|
          key = [target, pred]
          "@#{@jumper.fetch(key) { block_label(key[1]) }}"
        end
      end
    end

    # A jump from the current block to target: the phi of target names the label that jumps.
    def jump_to(target)
      @jumper[[target.to_s, @cur]] = @label
    end

    def expression?(v) = v.is_a?(Array) && v[0] != "const" && v[0] != "null"

    # The cell of a pointer constant that does not fit in 32 bits (module_context), else nil.
    def wide_pointer_cell(v)
      return nil unless v.is_a?(Array) && @link[:wides]
      return @link[:wides][Qbe.wrap_lit(Qbe.int_lit(v[2]), v[1])] if head(v) == "const" && head(v[1]) == "ptr" && v[2].is_a?(String)
      return nil unless head(v) == "i2p" && head(v[2]) == "const" && v[2][2].is_a?(String)

      @link[:wides][Qbe.wrap_lit(Qbe.int_lit(v[2][2]), v[1])]
    end

    # A phi operand that takes instructions: an expression, or the address of a function this module does not define
    # (loaded from its pointer cell, see op). QBE wants nothing but phis at the top of a block, and the operand must be
    # defined where its edge starts, so the predecessor computes it (pending_phi_operands).
    def phi_computed?(v)
      return true if expression?(v)
      return true if v.is_a?(Ref) && v.sigil == "@" && global_copy?(v.raw)

      v.is_a?(Ref) && v.sigil == "&" && !Qbe.ptr32 && @link.key?(:funcs) && !@link[:funcs].include?(Qbe.symbol(v.raw))
    end

    # A global whose address op reads through a `copy extern` line (a weak undefined object, the GOT, a thread-local): the
    # line is an instruction, so a phi operand that is such a global is computed by its predecessor too (see op). Its line
    # would otherwise come between the phis at the top of the block (QBE: "unexpected phi instruction").
    def global_copy?(raw)
      info = @globals[raw]
      return false unless info

      (info[:weak] && info[:extern]) || info[:thread] ||
        (info[:extern] && Qbe.got_extern) || (Qbe.pic && !info[:static])
    end

    def pending_phi_operands(num)
      @pending.fetch(num, []).each do |name, v|
        if v.is_a?(Ref)
          @lines << "  #{reg(name)} =#{Qbe.kp} copy #{op(v)}"
          @types[name] = ["ptr", "void"]
          next
        end
        let_lines(name, v[1], v)
        @types[name] = v[1]
      end
    end

    def switch_parts(item)
      cases = item[2..].select { |c| head(c) == "case" }.map { |c| [c[1], c[2].to_s] }
      default = item[2..].find { |c| head(c) == "default" } or raise QbeUnsupported, "switch without a default"
      [cases, default[1].to_s]
    end

    # The type of an operand: a constant's or an expression's own type, or the declared type of a register.
    def switch_operand_type(x)
      return x[1] if x.is_a?(Array) && head(x) == "const"
      return(x[1].is_a?(Array) ? x[1] : ["ptr", "void"]) if x.is_a?(Array) && head(x) == "null"
      return Qbe.expr_type(x) if expression?(x)

      @types.fetch(x) { raise QbeUnsupported, "operand #{sx(x)} has no declared type" }
    end

    # A switch is a chain of tests; the first is in the block where the switch is emitted, each later one in its own
    # block. QBE has no switch, so each test is `jnz` on an equality. Each jump is recorded for the phi of its target.
    def switch_lines(item)
      cases, default = switch_parts(item)
      if cases.empty?
        jump_to(default)
        @lines << "  jmp @#{block_label(default)}"
        return
      end
      opnd = item[1]
      if expression?(opnd)
        # An operator in operand position: computed into a temporary first, in the switch's own block.
        name = "%swop#{@cur}"
        let_lines(name, opnd[1], opnd)
        @types[name] = opnd[1]
        operand = reg(name)
      else
        operand = op(opnd)
      end
      cls = Qbe.cls(switch_operand_type(opnd))
      # A bit test, or four or more items: a balanced tree (GCC's decision tree; docs/notes/pathb-switch.md, which
      # cites https://xoranth.net/gcc-switch/). Fewer: the chain, which is cheaper.
      # The tree's targets skip the blocks that only jump on (a case label that falls into the next one, or an empty arm),
      # so labels with one body share a target and can form a bit test.
      tree_cases = cases.map { |value, target| [value, switch_forward(target)] }
      tree_default = switch_forward(default)
      ranges = switch_ranges(tree_cases)
      # Dense: a jump table (QBE's jtab), GCC's rule of 8 table entries per case label, from five labels up (docs/notes/
      # pathb-switch.md). 32-bit operands only: the index is the operand less the lowest value, a 32-bit value.
      span = ranges.empty? ? 0 : ranges[-1][1] - ranges[0][0] + 1
      if Qbe.jtab && (!Qbe.ptr32 || Qbe.strict) && cls == "w" && cases.size >= 5 && span <= 8 * cases.size && span <= 1024
        switch_jtab_lines(operand, ranges, tree_default)
        return
      end
      # A 64-bit operand (the `goto *p` of a computed-goto interpreter: the label id as a pointer-sized integer) is the same
      # table behind one range test in 64 bits: x - lo below the span, then the low 32 bits index the table. Without it the
      # dispatch of erts's emulator loop (about 500 labels) was a tree of ten compares per instruction.
      if Qbe.jtab && (!Qbe.ptr32 || Qbe.strict) && cls == "l" && cases.size >= 5 && span <= 8 * cases.size && span <= 1024
        switch_jtab_lines(operand, ranges, tree_default, true)
        return
      end
      items = switch_items(ranges, cls)
      if items.any? { |it| it[0] == :bits } || items.size >= 4
        switch_tree_lines(operand, cls, Qbe.signed?(switch_operand_type(opnd)), items, tree_default)
      else
        switch_chain_lines(operand, cls, cases, default)
      end
    end

    # A jump table: the index x - lo below the span jumps to its slot (jtab), any other value to the default. Each slot is
    # its own block (jtab's targets are distinct) and jumps to one shared block per target, so a target has one
    # predecessor in the IL and a phi there names that block (the jumper, as the chain and the tree do). Holes go to the
    # default. QBE checks the index against the count itself (amd64 emit).
    def switch_jtab_lines(operand, ranges, default, wide = false)
      lo = ranges[0][0]
      span = ranges[-1][1] - lo + 1
      slot_target = Array.new(span, default)
      ranges.each { |a, b, t| (a..b).each { |v| slot_target[v - lo] = t } }
      shared = {}
      shared_label = lambda do |t|
        shared[t] = "#{block_label(@cur)}.S#{t}" unless shared[t]
        shared[t]
      end
      idx = "%swi#{@cur}"
      if wide
        # the range test in 64 bits (unsigned, so a value below lo is out of range too), then the table index in 32
        idx64 = "%swl#{@cur}"
        @lines << "  #{idx64} =l sub #{operand}, #{lo}"
        @lines << "  %swc#{@cur} =w cultl #{idx64}, #{span}"
        tab = "#{block_label(@cur)}.JT"
        @lines << "  jnz %swc#{@cur}, @#{tab}, @#{shared_label.call(default)}"
        @lines << "@#{tab}"
        @lines << "  #{idx} =w copy #{idx64}"
      else
        @lines << "  #{idx} =w sub #{operand}, #{lo}"
      end
      slots = (0...span).map { |k| "#{block_label(@cur)}.E#{k}" }
      @lines << "  jtab #{idx}, @#{shared_label.call(default)}, " + slots.map { |l| "@#{l}" }.join(", ")
      slots.each_with_index do |label, k|
        @lines << "@#{label}"
        @lines << "  jmp @#{shared_label.call(slot_target[k])}"
      end
      shared.each do |t, label|
        @lines << "@#{label}"
        @lines << "  jmp @#{block_label(t)}"
        @jumper[[t, @cur]] = label if @phi_blocks[t.to_s]
      end
    end

    # The chain of equality tests, one per case, in source order.
    def switch_chain_lines(operand, cls, cases, default)
      labels = [@label] + (1...cases.size).map { |k| "#{block_label(@cur)}.s#{k}" }
      cases.each_with_index do |(value, target), k|
        cond = "%sw#{@cur}_#{k}"
        @lines << "  #{cond} =w ceq#{cls} #{operand}, #{Qbe.int_lit(value)}"
        @jumper[[target, @cur]] = labels[k]
        if k + 1 < cases.size
          @lines << "  jnz #{cond}, @#{block_label(target)}, @#{labels[k + 1]}"
          @lines << "@#{labels[k + 1]}"
        else
          @jumper[[default, @cur]] = labels[k]
          @lines << "  jnz #{cond}, @#{block_label(target)}, @#{block_label(default)}"
        end
      end
    end

    # GCC's clusters: the case values in order as [lo, hi, target], adjacent values with one target merged into one range.
    def switch_ranges(cases)
      out = []
      pairs = cases.map { |value, target| [Qbe.int_lit(value), target] }
      pairs = pairs.sort { |a, b| a[0] <=> b[0] }
      pairs.each do |v, target|
        last = out.last
        if last && last[2] == target && last[1] + 1 == v
          last[1] = v
        else
          out << [v, v, target]
        end
      end
      out
    end

    # The block a jump to target reaches: target itself, or the block it forwards to while that block only jumps on (its one
    # item is a br) and the block it jumps to has no phi (a phi would name the forwarding block as its predecessor).
    def switch_forward(target)
      t = target.to_s
      seen = {}
      while !seen[t] && @block_by_num[t] && @block_by_num[t].size == 3 && head(@block_by_num[t][2]) == "br"
        seen[t] = true
        nxt = @block_by_num[t][2][1].to_s
        break if @phi_blocks[nxt]

        t = nxt
      end
      t
    end

    # The items the tree is built over, in value order. A range is [:range, lo, hi, target]. A bit-test group is
    # [:bits, lo, span, tests]: the values of ranges i..j, all within span <= 30 of lo, reaching at most three targets, with
    # tests [[target, mask], ...] where bit v - lo of mask is set for each value v of that target (GCC's bit_test_cluster,
    # gcc/tree-switch-conversion.cc: 3 case labels for one target, 5 for two, 6 for three). Only for 32-bit operands: a shift
    # count is a 32-bit value in QBE.
    def switch_items(ranges, cls)
      return ranges.map { |lo, hi, t| [:range, lo, hi, t] } unless cls == "w"

      items = []
      i = 0
      while i < ranges.size
        j = i + 1
        j += 1 while j < ranges.size && switch_fits?(ranges, i, j)
        taken = nil
        last = j - 1
        while last > i
          if switch_beneficial?(ranges, i, last)
            taken = last
            break
          end
          last -= 1
        end
        if taken
          items << switch_bits_item(ranges, i, taken)
          i = taken + 1
        else
          items << [:range, ranges[i][0], ranges[i][1], ranges[i][2]]
          i += 1
        end
      end
      items
    end

    def switch_fits?(ranges, i, j)
      ranges[j][1] - ranges[i][0] <= 30 && switch_targets(ranges, i, j).size <= 3
    end

    def switch_targets(ranges, i, j)
      out = []
      (i..j).each { |k| out << ranges[k][2] unless out.include?(ranges[k][2]) }
      out
    end

    def switch_beneficial?(ranges, i, j)
      uniq = switch_targets(ranges, i, j).size
      count = 0
      (i..j).each { |k| count += ranges[k][1] - ranges[k][0] + 1 }
      (uniq == 1 && count >= 3) || (uniq == 2 && count >= 5) || (uniq == 3 && count >= 6)
    end

    def switch_bits_item(ranges, i, j)
      lo = ranges[i][0]
      tests = switch_targets(ranges, i, j).map { |t| [t, 0] }
      (i..j).each do |k|
        slot = tests.find { |t, _| t == ranges[k][2] }
        (ranges[k][0]..ranges[k][1]).each { |v| slot[1] |= 1 << (v - lo) }
      end
      [:bits, lo, ranges[j][1] - lo, tests]
    end

    # A balanced binary tree over the items. Each inner block splits its items at the lower bound of the middle one: a value
    # below it goes left. A range leaf tests its range (x == lo for one value, else x - lo <=u hi - lo) and jumps to its target,
    # or to the default. A bit-test leaf tests the window, then one bit per target, each failing on to the next. The tree
    # sends several jumps to the default, and to a target reached from several leaves: a phi of such a target names one
    # predecessor, so those jumps go through one block that jumps on.
    def switch_tree_lines(operand, cls, signed, items, default)
      st = { uses: Hash.new(0), seq: 0, traps: {} }
      items.each do |it|
        if it[0] == :range
          st[:uses][it[3]] += 1
          st[:uses][default] += 1
        else
          it[3].each { |t, _| st[:uses][t] += 1 }
          st[:uses][default] += 2
        end
      end
      switch_tree_node(st, operand, cls, signed, items, @label, true, default)
      st[:traps].each do |target, label|
        @lines << "@#{label}"
        @lines << "  jmp @#{block_label(target)}"
      end
    end

    # The label a jump from block `from` to target goes to; records the jump for the phi of target.
    def switch_tree_edge(st, target, from)
      if @phi_blocks[target.to_s]
        if st[:uses][target] > 1
          st[:traps][target] ||= "#{block_label(@cur)}.j#{target}"
          @jumper[[target, @cur]] = st[:traps][target]
          return st[:traps][target]
        end
        @jumper[[target, @cur]] = from
      end
      block_label(target)
    end

    def switch_tree_node(st, operand, cls, signed, items, label, root, default)
      @lines << "@#{label}" unless root
      st[:seq] += 1
      n = st[:seq]
      if items.size == 1
        it = items[0]
        if it[0] == :bits
          switch_bits_leaf(st, operand, it, label, default, n)
          return
        end
        _, lo, hi, target = it
        cond = "%swc#{@cur}_#{n}"
        if lo == hi
          @lines << "  #{cond} =w ceq#{cls} #{operand}, #{lo}"
        else
          shifted = "%swr#{@cur}_#{n}"
          @lines << "  #{shifted} =#{cls} sub #{operand}, #{lo}"
          @lines << "  #{cond} =w cule#{cls} #{shifted}, #{hi - lo}"
        end
        yes = switch_tree_edge(st, target, label)
        no = switch_tree_edge(st, default, label)
        @lines << "  jnz #{cond}, @#{yes}, @#{no}"
        return
      end
      mid = items.size / 2
      cond = "%swc#{@cur}_#{n}"
      @lines << "  #{cond} =w c#{signed ? "slt" : "ult"}#{cls} #{operand}, #{items[mid][1]}"
      left = "#{block_label(@cur)}.t#{n}l"
      right = "#{block_label(@cur)}.t#{n}r"
      @lines << "  jnz #{cond}, @#{left}, @#{right}"
      switch_tree_node(st, operand, cls, signed, items[0, mid], left, false, default)
      switch_tree_node(st, operand, cls, signed, items[mid, items.size - mid], right, false, default)
    end

    # A bit-test leaf (32-bit operand): the window test, then for each target `(mask >> (x - lo)) & 1`. A test that fails
    # goes on to the next; the last one fails to the default.
    def switch_bits_leaf(st, operand, it, label, default, n)
      _, lo, span, tests = it
      shifted = "%swr#{@cur}_#{n}"
      inside = "%swc#{@cur}_#{n}"
      @lines << "  #{shifted} =w sub #{operand}, #{lo}"
      @lines << "  #{inside} =w culew #{shifted}, #{span}"
      first = "#{label}.b#{n}_0"
      @lines << "  jnz #{inside}, @#{first}, @#{switch_tree_edge(st, default, label)}"
      tests.each_with_index do |(target, mask), k|
        block = "#{label}.b#{n}_#{k}"
        @lines << "@#{block}"
        bit = "%swb#{@cur}_#{n}_#{k}"
        hit = "%swh#{@cur}_#{n}_#{k}"
        @lines << "  #{bit} =w shr #{mask}, #{shifted}"
        @lines << "  #{hit} =w and #{bit}, 1"
        miss = k + 1 < tests.size ? "#{label}.b#{n}_#{k + 1}" : switch_tree_edge(st, default, block)
        @lines << "  jnz #{hit}, @#{switch_tree_edge(st, target, block)}, @#{miss}"
      end
    end

    # An operand: a register, a parameter, an integer constant, null, or the address of an object.
    def op(x)
      case x
      when Ref
        if x.sigil == "@"
          # mrbrt.h's runtime state (mrbbc_rt_*), which the lowering names without declaring: the host's data, as
          # pathb-c-emit.rb and pathb-qbe-emit.rb take it
          info = @globals.fetch(x.raw) do
            raise QbeUnsupported, "global #{x.raw}" unless x.raw.start_with?('"mrbbc_rt_')

            { extern: true }
          end
          # A weak undefined object is loaded through the GOT in the existing emitter; that is not modelled here.
          # A weak undefined object is read through the GOT (`copy extern`), so an absent definition reads as null.
          raise QbeUnsupported, "a thread-local object on a 32-bit target" if info[:thread] && Qbe.ptr32 && !Qbe.strict
          if info[:thread] && Qbe.win64
            return @tls_cache[x.raw] if @tls_cache.key?(x.raw)

            return tls_address(x.raw)
          end
          if info[:weak] && info[:extern] && !Qbe.ptr32   # the 32-bit targets are not position independent: a direct reference
            t = fresh
            @lines << "  #{t} =l copy extern $#{Qbe.symbol(x.raw)}"
            return t
          end
          # On Darwin an extern object is usually in a dylib (libc++'s vtable or typeinfo for std::length_error): the
          # adrp/add pair to its @page is a relocation ld64 cannot resolve for an imported data symbol ("does not have
          # address"), so its address is read through the GOT, as clang does (QBE's extern on an Apple target).
          # -fPIC: an object that another object of the shared object's process may interpose goes through the GOT as well.
          # Not a thread-local extern: on ELF the linker rejects a non-TLS reference to it, and on Darwin the GOT has the
          # address of its descriptor, not of the variable (QBE's `extern thread` calls the descriptor's function).
          if !Qbe.ptr32 && ((info[:extern] && Qbe.got_extern && !info[:thread]) || (Qbe.pic && !info[:static] && !info[:thread]))
            t = fresh
            @lines << "  #{t} =l copy extern $#{Qbe.symbol(x.raw)}"
            return t
          end
          # A thread-local object: its address is the thread pointer plus the object's offset (initial-exec, as the
          # existing emitter does it).
          if info[:thread]
            return @tls_cache[x.raw] if @tls_cache.key?(x.raw)

            return tls_address(x.raw)
          end
          return "$#{Qbe.symbol(x.raw)}"
        end
# A function used as a value. A function this module defines is addressed by its symbol. Any other function
# is loaded from a pointer cell (`pathb_got.NAME`, one data word the module defines), as scripts/pathb-qbe-emit.rb
# does: `leaq f(%rip)` is a PC-relative reference that a PIE link rejects for a symbol of a shared library.
if x.sigil == "&"
  sym = Qbe.symbol(x.raw)
  # --no-pie on arm64: adrp and add cannot give the 0 of a weak function that no object defines (ld makes them the page of the code), so
  # its address is read through the GOT, as a weak object's is.
  if Qbe.no_pie && Qbe.aarch64 && Qbe.weak_funcs&.key?(sym) && @link.key?(:funcs) && !@link[:funcs].include?(sym)
    t = fresh
    @lines << "  #{t} =l copy extern $#{sym}"
    return t
  end
  return "$#{sym}" if !@link.key?(:funcs) || @link[:funcs].include?(sym) || Qbe.no_pie || Qbe.ptr32
  t = fresh
  @lines << "  #{t} =l loadl $pathb_got.#{sym}"
  return t
end
        raise QbeUnsupported, "address #{x.raw}" unless x.sigil == "$"

        @slot.fetch(x.raw) { raise QbeUnsupported, "slot #{x.raw}" }
      when String
        raise QbeUnsupported, "operand #{x}" unless x.start_with?("%")

        return @alias[x] if @alias.key?(x)

        @params_set[x] ? (@param_cache[x] ||= "%p#{x.byteslice(1, x.bytesize - 1)}") : reg(x)
      when Array
        case head(x)
        when "const"
          return Qbe.half_bits(x, x[1]).to_s if Qbe.f16?(x[1])
          return Qbe.float_lit(x[1], x[2]) if float_type?(x[1])

          Qbe.wrap_lit(Qbe.int_lit(x[2]), x[1]).to_s
        when "null" then "0"
        when "addr" then op(x[1])
        else
          # A nested expression: computed into a temporary, whose line is appended before the caller's line.
          raise QbeUnsupported, "operand #{sx(x)}" unless expression?(x)

          name = "%ne#{@temps += 1}"
          t = Qbe.expr_type(x)
          let_lines(name, t, x)
          @types[name] = t
          reg(name)
        end
      else raise QbeUnsupported, "operand #{sx(x)}"
      end
    end

    def item_lines(item)
      case head(item)
      when "phi"
        return @lines << "  #{reg(item[1])} =#{Qbe.cls(item[2])} copy 0" if item.size == 3 # no block jumps here

        pairs = item[3..].map do |pred, v|
          text = phi_computed?(v) ? reg(@phi_expr.fetch([@cur, pred.to_s, item[1]])) : op(v)
          "#{phi_placeholder(@cur, pred)} #{text}"
        end.join(", ")
        @lines << "  #{reg(item[1])} =#{Qbe.cls(item[2])} phi #{pairs}"
      when "let" then let_lines(item[1], item[2], item[3])
      when "eh-unwind" then @lines << "  ehunwind #{item[1] == "0" ? "0" : "@#{block_label(item[1])}"}"
      when "prof-unwind" then @lines << "  ehunwind @#{PROF_PAD}"
      when "eh-pad"
        raise QbeUnsupported, "exception tables on the 32-bit x86 target (QBE's i386 writes none)" if Qbe.ptr32 && !Qbe.strict
        @lines << "  ehpad #{item[1]}#{item[2..].map { |t| " #{t}" }.join}"
      # the pad's own dynamic exception specification (ehspecpad: its chain ends with this list's filter), in its own block
      when "eh-spec-pad" then @lines << "  ehspecpad @#{block_label(@cur)} #{item[1]}#{item[2..].map { |t| " #{t}" }.join}"
      # A volatile store is a call of its helper (QBE merges, forwards and drops plain volatile stores; a call is kept).
      when "store"
        v = op(item[3])
        a = op(item[2])
        safe_check(item[2], a, Qbe.size(item[1]))
        asan_check(item[2], a, Qbe.size(item[1]), "store")
        if Qbe.size(item[1]) > 1 && unaligned?(item[2])
          byte_store(v, Qbe.cls(item[1]), Qbe.size(item[1]), a)
        else
          @lines << "  #{Qbe.store_op(item[1])} #{v}, #{a}"
        end
      when "store.v" then volatile_store_lines(item)
      # `(copy N DST SRC)`: N bytes from SRC to DST (the interpreter's copy_cells).
      when "copy"
        # The addresses of a copy are pointers. A register holding a by-value aggregate (a byval parameter) is not one:
        # that ABI case is refused, not emitted.
        [item[2], item[3]].each do |a|
          next unless a.is_a?(String) && a.start_with?("%")

          t = @types[a]
          raise QbeUnsupported, "copy of an address with no declared type #{a}" if t.nil?
          raise QbeUnsupported, "copy of the by-value aggregate #{a}" unless head(unqual(t)) == "ptr"
        end
        src = op(item[3])
        dst = op(item[2])
        n = Qbe.int_lit(item[1])
        # csky: QBE cannot see that a blit's pointers are aligned and copies bytes; the IR says they are
        if Qbe.strict && item[4] && Qbe.int_lit(item[4]) >= 4 && n % 4 == 0 && n <= 32
          word_copy_lines(src, dst, n)
          return
        # csky: a packed aggregate's words are not where a load may read them
        elsif Qbe.strict && item[4] && Qbe.int_lit(item[4]) < [n, 4].min
          # byte by byte (QBE turns a short memmove of a known length back into word moves); every byte is read
          # before one is written, as a blit does
          if n <= 64
            bytes = (0...n).map do |i|
              at = fresh
              @lines << "  #{at} =w add #{src}, #{i}"
              b = fresh
              @lines << "  #{b} =w loadub #{at}"
              b
            end
            bytes.each_with_index do |b, i|
              at = fresh
              @lines << "  #{at} =w add #{dst}, #{i}"
              @lines << "  storeb #{b}, #{at}"
            end
          else
            @lines << "  call $memmove(w #{dst}, w #{src}, w #{n})"
          end
          return
        end
        safe_check(item[2], dst, n)
        safe_check(item[3], src, n)
        asan_check(item[3], src, n, "load")
        asan_check(item[2], dst, n, "store")
        copy_lines(src, dst, n)
      # `(zero-fill N DST)`: clear N bytes at DST (be/nfcxx_ir.c emits it for a zero-initialised object of more than 128
      # stores, as the QBE emitter does: one call of memset).
      when "zero-fill"
        raise QbeUnsupported, "zero-fill of a register count" unless item[1].is_a?(Integer) || Qbe.all_digits?(item[1])
        if item[2].is_a?(String) && item[2].start_with?("%")
          t = @types[item[2]]
          raise QbeUnsupported, "zero-fill of an address with no declared type #{item[2]}" if t.nil?
          raise QbeUnsupported, "zero-fill of the by-value aggregate #{item[2]}" unless head(unqual(t)) == "ptr"
        end
        n = Qbe.int_lit(item[1])
        dst = op(item[2])
        safe_check(item[2], dst, n)
        asan_check(item[2], dst, n, "store")
        @lines << "  call $memset(#{Qbe.kp} #{dst}, w 0, #{Qbe.kp} #{n})" unless n.to_i.zero?
      when "br", "eh-entry"   # eh-entry: the landing pads after the body block are no jump's targets
        jump_to(item[1])
        @lines << "  jmp @#{block_label(item[1])}"
      when "switch" then switch_lines(item)
      when "eval"
        if head(item[1]) == "rdtsc"
          # A time-stamp read whose value is discarded: the helper is called for its effect on nothing.
          asm_helpers << "rdtsc"
          @lines << "  call $__pathb_rdtsc()"
          return
        end
        raise QbeUnsupported, "statement #{sx(item)}" unless head(item[1]) == "call"
        if item[1][2].is_a?(Ref) && item[1][2].raw.start_with?('"__nfcxx_target_mismatch.')
          raise QbeUnsupported, "inlining failed in call to 'always_inline' '#{item[1][2].raw[25..-2]}': target specific option mismatch"
        end
        if item[1][2].is_a?(Ref) && item[1][2].raw.start_with?('"__nfcxx_bad_selector.')
          raise QbeUnsupported, "selector must be an integer constant in the range [0, #{item[1][2].raw[22..-2]}]"
        end

        special = builtin_call?(item[1])
        return if special && nonzero_scan?(item[1])

        # A thread fence (be/nfcxx_ir.c: an `or` of 0 to a word of its own, that returns void) orders nothing but itself there.
        if special && Qbe.weak_order && unqual(item[1][1]) == "void" && item[1][2].raw.delete('"') == "__atomic_fetch_or_4"
          fence_lines
          return
        end
        # A fetch-and-add whose old value is discarded (a shared_ptr's count) is the same locked xadd, not a libatomic call.
        if special && atomic_fetch?(item[1])
          atomic_fetch_lines(fresh, nil, item[1])
          return
        end
        if special && atomic_store?(item[1])
          atomic_store_lines(item[1])
          return
        end
        if special && atomic_cas?(item[1])
          atomic_cas_lines(fresh, item[1])
          return
        end
        if special && atomic_xchg?(item[1])
          atomic_xchg_lines(fresh, item[1])
          return
        end

        # --profile: an exception that leaves the function resumes through here, and the exit hook runs first.
        @lines << "  call $__nfcxx_prof_exit_addr(l $#{prof_symbol})" if Qbe.prof && resume_eval?(item)
        return if special && small_memcpy(item[1])

        sret, dest, sym, args = call_parts(item[1])
        if sret.nil? || sret.shape == "empty"
          @lines << "  call #{sym}(#{args.join(', ')})"
        else
          # The callee returns the aggregate in its own buffer; it is copied to the destination the caller named.
          t = fresh
          @lines << "  #{t} =#{sret.tn} call #{sym}(#{args.join(', ')})"
          # Keeping the address local lets QBE share result slots across calls.
          if sret.size.to_i <= 4096
            # csky: words, where both are word aligned (see "copy")
            if Qbe.strict && sret.align >= 4 && sret.size % 4 == 0 && sret.size <= 32
              word_copy_lines(t, dest, sret.size)
            else
              copy_lines(t, dest, sret.size)
            end
          else
            @lines << "  call $memmove(#{Qbe.kp} #{dest}, #{Qbe.kp} #{t}, #{Qbe.kp} #{sret.size})"
          end
        end
      when "condbr"
        cond = op(item[1])
        jump_to(item[2])
        jump_to(item[3])
        @lines << "  jnz #{cond}, @#{block_label(item[2])}, @#{block_label(item[3])}"
      when "ret"
        @lines << "  call $__nfcxx_prof_exit_addr(l $#{prof_symbol})" if Qbe.prof
        asan_leave
        # --safe: the frame is released before the return (pathb-qbe-emit.rb's SP_LEAVE, with the first object).
        @lines << "  call $__nfcxx_sp_leave(l #{@sp_objs.first[0]})" if Qbe.safe && !@sp_objs.empty?
        # A function with an sret parameter returns its result buffer (the C convention; the caller copies it out).
        if @sret
          @lines << (@sret.shape == "empty" ? "  ret" : "  ret %sretbuf")
        elsif item.size > 1 && Qbe.f16?(@ret[1])
          @lines << "  ret #{f16_to_sse(op(item[1]))[2..]}"
        else
          @lines << (item.size > 1 ? "  ret #{op(item[1])}" : "  ret")
        end
      when "unreachable", "trap"
        @lines << ub_report(item[1] == "missing-return" ? 7 : 6) if Qbe.ubsan && !Qbe.trap_checks && head(item) == "unreachable"
        @lines << "  hlt"
      when "loc" then set_loc(item)
      when "decl" then asan_scope(item, true)
      when "scope-end" then asan_scope(item, false)
      when "life-start", "life-end" then nil   # the inliner's lifetime facts: only share_slots reads them
      when "bfstore", "bfstore.v" then bfstore_lines(item)
      when "nonnull" then nonnull_lines(item[1])
      when "bounds" then bounds_lines(item[1], item[2])
      # A compiler barrier is a call of an empty helper; a fence a call of a helper that executes mfence. QBE has no
      # fence instruction, so the driver (scripts/pathb-ssa-build) appends the helpers named by the marker comments.
      when "barrier" then barrier_lines
      # (asm-block ...): a general x86 template (see asm_block_lines).
      when "asm-block" then asm_block_lines(item)
      when "fence" then fence_lines
      # A branch-likelihood hint (likely/unlikely) changes only the layout the optimiser would choose, never the
      # meaning of the code; QBE has no such hint, so the hint emits nothing.
      when "likely", "unlikely", "own", "dead" then nil
      # (vastart ADDR): the va_list at ADDR starts reading the variadic arguments (the function has an ellipsis).
      when "vastart" then @lines << "  vastart #{op(item[1])}"
      # An `unsupported` statement carries the lowering's reason, which is reported as the form itself (as pathb-qbe-emit.rb does).
      when "unsupported" then raise QbeUnsupported, sx(item)
      else raise QbeUnsupported, "statement #{head(item) || sx(item)}"
      end
    end

    # The helpers the assembly needs ("barrier", "fence"); module_il writes them as marker comments.
    def asm_helpers = @asm_helpers ||= []
    public :asm_helpers

    # A function that calls one that returns twice (setjmp and its kin) keeps its slots in memory: QBE does not know
    # that the function returns twice, and it would promote a slot to a temporary holding the value from the setjmp
    # call. Passing each slot's address to an empty helper makes the address escape, as pathb-qbe-emit.rb does.
    RETURNS_TWICE = %w[setjmp _setjmp sigsetjmp __sigsetjmp savectx vfork getcontext __pathb_bsetjmp].to_h { |n| ["\"#{n}\"", true] }.freeze

    def escape_slots
      asm_helpers << "escape"
      @slots.each_index { |i| @lines << "  call $__pathb_escape(#{Qbe.kp} %o#{i})" unless @share.key?(i) }
    end

# `pathb_check(cond, code)`: a check that traps when cond is nonzero. The module names the `check` helper, which
# the driver appends (scripts/pathb-ssa-build): an abort, as scripts/pathb-qbe-emit.rb's shared abort block.
# The call is out of the flow: a `jnz` to a trap block of its own (the call, then hlt: the helper does not return),
# and the operation goes on in the block after it. A call in the hot path cost about 40% of token generation.
# The checks of a function with the same code, in blocks that unwind to the same place, share the trap block of the first: a null
# check was 17 bytes of code for each, and they were a tenth of a C++ unit's. With -g too, as -g must not
# change the code: the line of the call is then the first check's.
    def check_call(cond, code)
      # The 32-bit targets (the kernel's real-mode code) run bare: no runtime to trap into, and gcc makes no such checks. The
      # hardware's own traps (#DE) and shift count masking are the behaviour of the code gcc makes.
      return if Qbe.ptr32

      # Qbe.trap_checks (a unit with no hosted libc: the kernel's -mno-sse, -ffreestanding, -nostdinc): the trap block is
      # the trap instruction alone (hlt is ud2 on x86-64, as __builtin_trap), with no helper and so no reference to abort.
      ubsan = Qbe.ubsan && !Qbe.trap_checks
      asm_helpers << "check" unless ubsan || Qbe.trap_checks || asm_helpers.include?("check")
      @temps += 1
      ok = "cko#{@temps}"
      shared = (@traps ||= {})
      key = "#{code} #{@pad_line}"
      key += @loc.inspect if ubsan
      if (trap = shared[key])
        @lines << "  jnz #{cond}, @#{trap}, @#{ok}"
        @lines << "@#{ok}"
        @label = ok
        return
      end
      trap = shared[key] = "ckt#{@temps}"
      @lines << "  jnz #{cond}, @#{trap}, @#{ok}"
      @lines << "@#{trap}"
      @lines << (ubsan ? ub_report(UB_CODE.fetch(code)) : "  call $pathb_check(w 1, w #{code})") unless Qbe.trap_checks
      @lines << "  hlt"
      @lines << "@#{ok}"
      @label = ok # a jump out of the split block is the one that the phi of its target names
    end

    def barrier_lines
      asm_helpers << "barrier"
      @lines << "  call $__pathb_barrier()"
    end

    def fence_lines
      asm_helpers << "fence"
      @lines << "  call $__pathb_fence()"
    end

    # the value of an integer literal operand that is negative as a 32-bit int, else nil
    def negative_word(text)
      return nil unless text.match?(/\A-?\d+\z/)
      v = text.to_i & 0xffffffff
      v >= 0x80000000 ? v - 0x100000000 : nil
    end

    POINTER_DEF = { "offset" => true, "bitcast" => true, "index" => true, "unaligned-ptr" => true }.freeze

    # Whether the call c may be one that has instructions of its own (an atomic, a short memcpy, a scan). Most calls are not.
    def builtin_call?(c)
      f = c[2]
      f.is_a?(Ref) && (f.raw.start_with?('"__atomic_') || f.raw == '"memcpy"' || f.raw == '"__nfcxx_cttz_nonzero64"')
    end

    def let_lines(r, t, rv)
      dst = reg(r)
      (@ptr_defs ||= {})[r] = rv if POINTER_DEF.key?(head(rv))
      if Qbe.asan && %w[offset bitcast].include?(head(rv)) && (k = asan_slot_addr(rv))
        @asan_known[r] = k
      end
      c = Qbe.cls(t)
      case head(rv)
      when "wadd", "wsub", "wmul"
        # A wrapping sum, difference or product of a narrow type is wrapped to that type: the 32-bit register would
        # keep the high bits, and a later comparison or overflow test of the value (the sign bit) would see them.
        if Qbe::EXT.key?(t)
          raw = fresh
          @lines << "  #{raw} =#{c} #{Qbe::BIN[head(rv)]} #{op(rv[2])}, #{op(rv[3])}"
          canon_lines(dst, t, raw)
        else
          a = op(rv[2])
          b = op(rv[3])
          # `x + CONST` of 64 bits whose constant does not fit in a displacement: see index_lines (`__va(x)` of the kernel).
          if head(rv) == "wadd" && c == "l" && wide_literal?(b)
            @lines << "  #{dst} =l sub #{a}, #{-b.to_i}"
          elsif head(rv) == "wadd" && c == "l" && wide_literal?(a)
            @lines << "  #{dst} =l sub #{b}, #{-a.to_i}"
          elsif c == "w" && head(rv) != "wmul" && (n = negative_word(b))
            # x + -1 is x - 1, and x - -1 is x + 1: QBE's loop strength reduction reads the step of `i = i + C` as 64 bits, so an
            # address indexed by i would move by (2**32 - 1) elements
            @lines << "  #{dst} =w #{head(rv) == "wadd" ? "sub" : "add"} #{a}, #{-n}"
          else
            @lines << "  #{dst} =#{c} #{Qbe::BIN[head(rv)]} #{a}, #{b}"
          end
        end
      when "and", "or", "xor"
        @lines << "  #{dst} =#{c} #{Qbe::BIN[head(rv)]} #{op(rv[2])}, #{op(rv[3])}"
      when "wneg" then @lines << "  #{dst} =#{c} sub 0, #{op(rv[2])}"
      when "cdiv", "crem" then checked_div_lines(dst, t, rv)
      when "cshl", "cshr", "wshl" then checked_shift_lines(dst, t, rv)
      when "cadd", "csub", "cmul", "cneg" then checked_arith_lines(dst, t, rv)
      when "fadd", "fsub", "fmul", "fdiv"
        if Qbe.f16?(t)
          f16_call(dst, t, Qbe::FBIN[head(rv)], ["w #{op(rv[2])}", "w #{op(rv[3])}"])
        else
          @lines << "  #{dst} =#{c} #{Qbe::FBIN[head(rv)]} #{op(rv[2])}, #{op(rv[3])}"
        end
      when "fneg" then @lines << (Qbe.f16?(t) ? "  #{dst} =w xor #{op(rv[2])}, 32768" : "  #{dst} =#{c} neg #{op(rv[2])}")
      when "eq", "ne", "lt.s", "lt.u", "le.s", "le.u"
        if Qbe.f16?(rv[1])
          f16_call(dst, rv[1], head(rv), ["w #{op(rv[2])}", "w #{op(rv[3])}"])
          return
        end
        oc = Qbe.cls(rv[1])
        @lines << "  #{dst} =w #{Qbe::CMP[head(rv)]}#{oc} #{op(rv[2])}, #{op(rv[3])}"
      when "lt.f", "le.f"
        if Qbe.f16?(rv[1])
          f16_call(dst, rv[1], head(rv)[0, 2], ["w #{op(rv[2])}", "w #{op(rv[3])}"])
          return
        end
        oc = Qbe.cls(rv[1])
        @lines << "  #{dst} =w #{Qbe::FCMP[head(rv)]}#{oc} #{op(rv[2])}, #{op(rv[3])}"
      when "iconv" then conv_lines(dst, t, rv[2])
      # An integer to pointer conversion widens the integer as an iconv to a 64-bit type does (pathb-qbe-emit.rb's i2p).
      when "i2p"
        if (cell = wide_pointer_cell(rv))
          @lines << "  #{dst} =l loadl $#{cell}"
        else
          conv_lines(dst, t, rv[2])
        end
      when "i2f", "u2f" then int_to_float_lines(dst, t, rv[2])
      when "fconv" then float_conv_lines(dst, t, rv[2])
      when "cf2i" then float_to_int_lines(dst, t, rv[2])
      when "call"
        special = builtin_call?(rv)
        if special && (to = small_memcpy(rv))
          @lines << "  #{dst} =#{c} copy #{to}"
        elsif special && nonzero_scan?(rv)
          @lines << "  #{dst} =l xbsf #{op(rv[3])}"
        elsif special && atomic_fetch?(rv)
          atomic_fetch_lines(dst, c, rv)
        elsif special && atomic_cas?(rv)
          atomic_cas_lines(dst, rv)
        elsif special && atomic_xchg?(rv)
          atomic_xchg_lines(dst, rv)
        elsif Qbe.f16?(rv[1])
          # The result is the low 16 bits of xmm0.
          raw = fresh
          @lines << "  #{raw} =s #{call_text(rv)}"
          f16_from_sse(dst, raw)
        elsif special && atomic_load?(rv)
          @lines << "  #{dst} =#{atomic_load_op(rv)} #{op(rv[3])}"
        elsif special && atomic_small_result?(rv)
          # A 1- or 2-byte __atomic_* result is defined in its low bits only (the ABI): extend it to the object's type.
          raw = fresh
          @lines << "  #{raw} =w #{call_text(rv)}"
          ext = if unqual(rv[1]) == "bool"   # a compare-exchange's result, whatever the size of the object
                  "extub"
                elsif unqual(rv[1]).include?("unsigned")
                  rv[2].raw.delete('"')[-1] == "1" ? "extub" : "extuh"
                else
                  rv[2].raw.delete('"')[-1] == "1" ? "extsb" : "extsh"
                end
          @lines << "  #{dst} =w #{ext} #{raw}"
        # A bool result is defined in its low byte only (the ABI sets %al): take that byte, then normalise it to 0 or 1.
        elsif unqual(rv[1]) == "bool"
          raw = fresh
          @lines << "  #{raw} =w #{call_text(rv)}"
          low = fresh
          @lines << "  #{low} =w extub #{raw}"
          @lines << "  #{dst} =w cnew #{low}, 0"
        # A char or short result is defined in its low 8 or 16 bits only (gcc leaves the rest of %eax as it is, and
        # mrustc's C returns u8 and u16 so): extend it to the register as a load of the type would.
        elsif Qbe::EXT.key?(unqual(rv[1]))
          raw = fresh
          @lines << "  #{raw} =w #{call_text(rv)}"
          @lines << "  #{dst} =w ext#{Qbe::EXT[unqual(rv[1])]} #{raw}"
        else
          @lines << "  #{dst} =#{c} #{call_text(rv)}"
        end
      # (vaarg TYPE ADDR): the next variadic argument of the va_list at ADDR. QBE reads w, l, s and d only.
      when "vaarg"
        raise QbeUnsupported, "vaarg of #{sx(rv[1])}" unless %w[w l s d].include?(Qbe.cls(rv[1])) && !Qbe.f16?(rv[1])

        @lines << "  #{dst} =#{c} vaarg #{op(rv[2])}"
        # QBE drops a vaarg whose value is unused, and then the va_list does not advance: keep the read alive.
        if reg_uses["%#{dst[2..]}"] <= 1
          sink = "vasink_#{c}"
          asm_helpers << sink unless asm_helpers.include?(sink)
          @lines << "  call $__pathb_#{sink}(#{c} #{dst})"
        end
        # QBE does not know that vaarg writes the va_list: a load of it after this read would reuse an earlier load.
        # The barrier call is a memory clobber for QBE.
        barrier_lines
      when "addr" then @lines << "  #{dst} =#{Qbe.kp} copy #{op(rv)}"
      # `(not T A)`: a bitwise complement of an integer, or a logical negation of a bool. The complement is narrowed to
      # the type's canonical form. Floats are not integers and are refused.
      when "not"
        raise QbeUnsupported, "not on a floating type #{sx(t)}" if FLOAT_TYPES.key?(unqual(t))

        if unqual(t) == "bool"
          @lines << "  #{dst} =w xor #{op(rv[2])}, 1"
        else
          raw = fresh
          @lines << "  #{raw} =#{c} xor #{op(rv[2])}, -1"
          canon_lines(dst, t, raw)
        end
      # `(p2i T P)`: a pointer's address as an integer of type T, truncated or kept as the type's canonical form.
      when "p2i" then canon_lines(dst, t, op(rv[2]))
      # `(eh-exc)`, `(eh-sel)`: in a landing pad, the exception and the selector the personality installed (QBE's ehptr and
      # ehsel: the unwinder's registers, docs/notes/pathb-zero-cost-eh.md).
      when "eh-exc" then @lines << "  #{dst} =#{Qbe.kp} ehptr"
      when "eh-sel" then @lines << "  #{dst} =#{Qbe.kp} ehsel"
      # `(rdtsc)`: the time-stamp counter, from the helper the driver appends.
      when "rdtsc"
        asm_helpers << "rdtsc"
        @lines << "  #{dst} =l call $__pathb_rdtsc()"
      # `(retaddr)`, `(frameaddr)`: __builtin_return_address(0) and __builtin_frame_address(0). QBE gives each function a frame
      # pointer, so the helper the driver appends reads this function's frame (%rbp on x86-64, x29 on arm64: the frame record).
      # `(sp)`: the stack pointer register (a global register variable bound to rsp, the kernel's current_stack_pointer): the
      # helper returns its caller's %rsp (x86-64 only).
      when "sp"
        asm_helpers << "sp"
        asm_helpers << "barrier" unless asm_helpers.include?("barrier")
        @lines << "  #{dst} =l call $__pathb_sp()"
        @lines << "  call $__pathb_barrier()"
      when "retaddr", "frameaddr"
        # The empty call after it keeps QBE from turning `return __builtin_return_address(0);` into a tail call (`leave; jmp`),
        # which would run the helper in the caller's frame.
        asm_helpers << head(rv)
        asm_helpers << "barrier" unless asm_helpers.include?("barrier")
        @lines << "  #{dst} =l call $__pathb_#{head(rv)}()"
        @lines << "  call $__pathb_barrier()"
      when "bitcast" then bitcast_lines(dst, rv)
      # csky: an address a load or store must not use whole (see unaligned?)
      when "unaligned-ptr" then @lines << "  #{dst} =#{Qbe.kp} copy #{op(rv[2])}"
      when "bfload", "bfload.v" then bfload_lines(dst, rv)
      when "offset"
        # (mrbbc's lowering has byte counts that are operands: an index of bytes)
        return index_lines(dst, ["index", rv[1], rv[2], "1"]) if rv[2].is_a?(Array) || (rv[2].is_a?(String) && rv[2].start_with?("%"))

        base = op(rv[1])
        if Qbe.safe
          sum = fresh
          @lines << "  #{sum} =l add #{base}, #{Qbe.int_lit(rv[2])}"
          @lines << "  #{dst} =l call $__nfcxx_sp_derive(l #{base}, l #{sum}, #{sp_where})"
        else
          @lines << "  #{dst} =#{Qbe.kp} add #{base}, #{Qbe.int_lit(rv[2])}"
        end
      when "index" then index_lines(dst, rv)
      when "alloca" then alloca_lines(dst, rv)
      when "pdiff" then pdiff_lines(dst, t, rv)
      # A volatile load is a call of its helper (see volatile_load_lines).
      when "load.v" then volatile_load_lines(dst, rv)
      when "load"
        # A bool object holding another byte is read as true, and a load yields 0 or 1 (EDG's model): normalise the byte.
        a = op(rv[2])
        safe_check(rv[2], a, Qbe.size(rv[1]))
        asan_check(rv[2], a, Qbe.size(rv[1]), "load")
        if Qbe.size(rv[1]) > 1 && unaligned?(rv[2])
          if Qbe.size(rv[1]) == 2 && Qbe.load_op(rv[1]) == "loadsh"
            raw = fresh
            byte_load(raw, "w", 2, a)
            @lines << "  #{dst} =#{Qbe.cls(rv[1])} extsh #{raw}"
          else
            byte_load(dst, Qbe.cls(rv[1]), Qbe.size(rv[1]), a)
          end
        elsif unqual(rv[1]) == "bool"
          raw = fresh
          @lines << "  #{raw} =w loadub #{a}"
          @lines << "  #{dst} =w cnew #{raw}, 0"
        else
          c = "l" if @wide_loads[r] && @narrow_loads[r]
          @lines << "  #{dst} =#{c} #{Qbe.load_op(rv[1])} #{a}"
        end
      when "const", "null", nil
        # A bare slot address (a Ref): the inliner's copies of an argument's slot (an SSA rewrite can leave one as a let's value).
        if (cell = wide_pointer_cell(rv))
          @lines << "  #{dst} =l loadl $#{cell}"
          return
        end
        @lines << "  #{dst} =#{c} copy #{op(rv)}" if rv.is_a?(Array) || rv.is_a?(String) || rv.is_a?(Ref)
        raise QbeUnsupported, "let of #{sx(rv)}" unless rv.is_a?(Array) || rv.is_a?(String) || rv.is_a?(Ref)
      else raise QbeUnsupported, "operator #{head(rv) || sx(rv)}"
      end
    end

    # An integer conversion to type t from the operand x. A widening keeps the value; a conversion to bool compares
    # with zero; a conversion to a narrower type sign- or zero-extends the low bits.
    def conv_lines(dst, t, x)
      src = x.is_a?(Array) && head(x) == "const" ? x[1] : @types[x]
      src = ["ptr", "void"] if src.nil? && x.is_a?(Ref) # a function's or an object's address (an inlined cast of &fn to an integer)
      raise QbeUnsupported, "conversion of an untyped operand #{sx(x)}" unless src
      raise QbeUnsupported, "float to integer by iconv" if float_type?(src)

      dc = Qbe.cls(t)
      sc = Qbe.cls(src)
      xo = op(x)
      if x.is_a?(Ref) && Qbe::EXT.key?(t)
        # A symbol is an address constant, which an extension cannot take as its operand (`movzwl $buf, %eax`): the narrowing is a
        # mask, or a shift pair, of the address
        bits = { "sb" => 24, "ub" => 24, "sh" => 16, "uh" => 16 }.fetch(Qbe::EXT[t])
        if Qbe::EXT[t][0] == "u"
          @lines << "  #{dst} =w and #{xo}, #{(1 << (32 - bits)) - 1}"
        else
          up = fresh
          @lines << "  #{up} =w shl #{xo}, #{bits}"
          @lines << "  #{dst} =w sar #{up}, #{bits}"
        end
        return
      end
      if dc == "l" && @wide_loads[x] && @narrow_loads[x]
        @lines << "  #{dst} =l copy #{xo}"
      elsif dc == "l" && sc == "w"
        @lines << "  #{dst} =l #{Qbe.signed?(src) ? 'extsw' : 'extuw'} #{xo}"
      elsif dc == "w" && sc == "l" && t != "bool" && !Qbe::EXT.key?(t)
        @lines << "  #{dst} =w copy #{xo}"
      elsif t == "bool"
        @lines << "  #{dst} =w cne#{sc} #{xo}, 0"
      elsif Qbe::EXT.key?(t)
        @lines << "  #{dst} =w ext#{Qbe::EXT[t]} #{xo}"
      else
        @lines << "  #{dst} =#{dc} copy #{xo}"
      end
    end

    # N (a multiple of 4) bytes between word-aligned addresses, every word read before one is written.
    def word_copy_lines(src, dst, n)
      words = (0...n / 4).map do |i|
        at = fresh
        @lines << "  #{at} =w add #{src}, #{i * 4}"
        w = fresh
        @lines << "  #{w} =w loadw #{at}"
        w
      end
      words.each_with_index do |w, i|
        at = fresh
        @lines << "  #{at} =w add #{dst}, #{i * 4}"
        @lines << "  storew #{w}, #{at}"
      end
    end

    # Expose short copies to QBE's load forwarding before it lowers blit.
    # Fetch every word before writing any of them, even for overlapping
    # ranges. Keep the original byte count for partial words and large copies.
    def copy_lines(src, dst, size)
      n = size.to_i
      if Qbe.ptr32 || n < 8 || n > 32 || n % 8 != 0
        @lines << "  blit #{src}, #{dst}, #{size}"
        return
      end
      words = []
      (n / 8).times do |i|
        addr = copy_address(src, i)
        value = fresh
        @lines << "  #{value} =l loadl #{addr}"
        words << value
      end
      words.each_with_index do |value, i|
        addr = copy_address(dst, i)
        @lines << "  storel #{value}, #{addr}"
      end
    end

    def copy_address(base, i)
      return base if i == 0
      addr = fresh
      @lines << "  #{addr} =l add #{base}, #{i * 8}"
      addr
    end

    # The checks of the interpreter (pathb-ssa.rb, Machine#eval_rv; pathb-egraph.rb, CheckedMachine for the shifts).
    # Each check is a call `pathb_check(cond, code)` before the operation: the runtime does not return when cond is
    # nonzero (it traps, or longjmps out in the test driver), so the operation after it is never reached with the
    # bad operands and no block is split. Codes: 1 division by zero, 2 signed overflow, 3 shift count out of range.
    def fresh = "%ck#{@temps += 1}"

    # `(alloca N)`: N bytes of dynamic stack, 16-byte aligned, as pathb-qbe-emit.rb's r_alloca. A 32-bit size is widened.
    def alloca_lines(dst, rv)
      n = rv[1]
      t = operand_type(n)
      Qbe.signed?(t) # refuses a size that is not an integer
      size = op(n)
      if Qbe.cls(t) == "w" && !Qbe.ptr32
        wide = fresh
        @lines << "  #{wide} =l extuw #{size}"
        size = wide
      end
      if Qbe.asan
        # --asan (milestone 4): [32 | object | 32], the object's size rounded up to 8, linked into the frame's chain
        # (lib/asan/nfcxx_vla_asan.c) that asan_leave releases before the return.
        up = fresh
        osz = fresh
        total = fresh
        blk = fresh
        @lines << "  #{up} =l add #{size}, 7"
        @lines << "  #{osz} =l and #{up}, -8"
        @lines << "  #{total} =l add #{osz}, #{2 * Qbe::ASAN_RZ}"
        @lines << "  #{blk} =l alloc16 #{total}"
        @lines << "  call $__nfcxx_asan_alloca_mark(l #{blk}, l #{osz}, l %aah)"
        @lines << "  #{dst} =l add #{blk}, #{Qbe::ASAN_RZ}"
        return
      end
      @lines << "  #{dst} =#{Qbe.kp} alloc16 #{size}"
    end

    def memory_access?(x)
      return false unless x.is_a?(Array)
      return true if %w[load load.v store store.v copy index offset].include?(head(x))
      x.any? { |y| memory_access?(y) }
    end

    # A volatile load is an operation of its own, a volatile store a call of the module's helper (see Qbe.volatile_helpers).
    def volatile_load_lines(dst, rv)
      op_name = Qbe.load_op(rv[1])
      a = op(rv[2])
      safe_check(rv[2], a, Qbe.size(rv[1]))
      asan_check(rv[2], a, Qbe.size(rv[1]), "load")
      if Qbe.volatile_load_call?(op_name)
        @lines << "  #{dst} =#{Qbe.cls(rv[1])} call $#{Qbe.volatile_name("ld", op_name)}(#{Qbe.kp} #{a})"
      else
        @lines << "  #{dst} =#{Qbe.cls(rv[1])} #{Qbe::VOLATILE_LOADS.fetch(op_name)} #{a}"
      end
    end

    def volatile_store_lines(item)
      op_name = Qbe.store_op(item[1])
      a = op(item[2])
      v = op(item[3])
      safe_check(item[2], a, Qbe.size(item[1]))
      asan_check(item[2], a, Qbe.size(item[1]), "store")
      @lines << "  call $#{Qbe.volatile_name("st", op_name)}(#{Qbe.kp} #{a}, #{Qbe.store_class(op_name)} #{v})"
    end

    # --safe (-fsafe-pointers): the check of an access of `bytes` bytes at `addr` (the text of the IR operand `x`), which
    # the existing emitter makes before every load and store through a computed address. A static address (a slot, a
    # global, an address-of) is not checked. The location is not in the SSA text, so a report has none ("?").
    def safe_check(x, addr, bytes)
      return unless Qbe.safe
      return if x.is_a?(Ref) || (x.is_a?(Array) && head(x) == "addr")
      @lines << "  call $__nfcxx_sp_check(l #{addr}, l #{bytes}, #{sp_where})"
    end

    # --asan: before an access of `bytes` bytes at `addr` (the text of the IR operand `x`), a call of libasan's check:
    # __asan_load1/2/4/8/16 or __asan_store1/2/4/8/16, and __asan_loadN/__asan_storeN(addr, size) for any other size. The
    # call also keeps QBE from forwarding or merging the access, as a volatile access is kept. A static address (a slot,
    # a global, an address-of) is not checked: nothing poisons those yet (milestones 2 and 3 of the plan).
    # --asan: [slot name, offset] when the address operand `x` is a constant offset into a slot's own object (the slot, or
    # (offset X C) and (bitcast T X) of one, or a register holding one), else nil.
    def asan_slot_addr(x)
      case x
      when Ref then x.sigil == "$" && @asan_ssz.key?("$#{x.raw}") ? ["$#{x.raw}", 0] : nil
      when String then @asan_known[x]
      when Array
        case head(x)
        when "bitcast" then asan_slot_addr(x[2])
        when "offset"
          b = asan_slot_addr(x[1])
          c = (Qbe.int_lit(x[2]) rescue nil)
          b && c ? [b[0], b[1] + c] : nil
        end
      end
    end

    # --asan: a check is not needed for an access that stays inside a local's own object through its own address: the slot's
    # redzones and its poison are for pointers that reach it from elsewhere. (A fixed offset in bounds cannot overflow.)
    def asan_known_inbounds?(x, bytes)
      k = asan_slot_addr(x)
      k && k[1] >= 0 && k[1] + bytes <= @asan_ssz[k[0]]
    end

    def asan_check(x, addr, bytes, kind)
      return unless Qbe.asan
      return if x.is_a?(Ref) || (x.is_a?(Array) && head(x) == "addr")
      n = bytes.to_i
      return if n <= 0
      return if asan_known_inbounds?(x, n)
      if [1, 2, 4, 8, 16].include?(n)
        @lines << "  call $__asan_#{kind}#{n}(l #{addr})"
      else
        @lines << "  call $__asan_#{kind}N(l #{addr}, l #{n})"
      end
    end

    # The unqualified type: const and volatile are access qualifiers, not part of the value's class.
    def unqual(t) = Qbe.unqual(t)

    # The class of an operand whose type is known: a constant, a declared register, or an expression's type.
    def operand_type(x) = expression?(x) ? Qbe.expr_type(x) : switch_operand_type(x)

    # `(index BASE I SIZE)`: BASE plus I times SIZE. A 32-bit index is widened (signed or unsigned as its type) first.
    def index_lines(dst, rv)
      base = op(rv[1])
      idx = rv[2]
      signed = Qbe.signed?(operand_type(idx))
      i = op(idx)
      kp = Qbe.kp
      if Qbe.cls(operand_type(idx)) == "w" && !Qbe.ptr32
        wide = fresh
        @lines << "  #{wide} =l #{signed ? 'extsw' : 'extuw'} #{i}"
        i = wide
      elsif Qbe.cls(operand_type(idx)) == "l" && Qbe.ptr32
        narrow = fresh   # a long long index: its low word
        @lines << "  #{narrow} =w copy #{i}"
        i = narrow
      end
      scaled = fresh
      @lines << "  #{scaled} =#{kp} mul #{i}, #{Qbe.int_lit(rv[3])}"
      if Qbe.safe
        # --safe: the derived address must stay in base's object (sp_derive in pathb-qbe-emit.rb).
        sum = fresh
        @lines << "  #{sum} =l add #{base}, #{scaled}"
        @lines << "  #{dst} =l call $__nfcxx_sp_derive(l #{base}, l #{sum}, #{sp_where})"
      elsif wide_literal?(base) && !Qbe.ptr32
        # QBE folds `add CONST, x` into the displacement of the load or store that uses it, without checking that the
        # constant fits in 32 bits (the assembler: "out of range of signed 32bit displacement", for the kernel's
        # `((long *)0xffff888000000000)[i]`). `sub x, -CONST` is not folded; the constant goes to a register.
        @lines << "  #{dst} =l sub #{scaled}, #{-base.to_i}"
      else
        @lines << "  #{dst} =#{kp} add #{base}, #{scaled}"
      end
    end

    # An integer literal operand that does not fit in a signed 32-bit displacement.
    def wide_literal?(text)
      return false unless text.is_a?(String)

      return false unless Qbe.all_digits?(text.start_with?("-") ? text[1..] : text)

      v = text.to_i
      v < -2**31 || v >= 2**31
    end

    # Bit-fields, with pathb-qbe-emit.rb's rules: `(bfload T UNIT ADDR BOFF WIDTH)` reads the whole UNIT-byte unit and
    # extracts WIDTH bits from bit BOFF (little-endian bit numbering), sign- or zero-extended to T. The extraction is a
    # shift pair, never an `and` with a low mask. `(bfstore T UNIT ADDR BOFF WIDTH VALUE)` replaces those bits of the
    # unit, leaves the others alone, and stores the whole unit back.
    # Whether the address x is one that (unaligned-ptr ...) made, or an offset from one (csky traps on a misaligned access).
    def unaligned?(x, depth = 0)
      rv = x.is_a?(String) && depth < 16 && @ptr_defs && @ptr_defs[x]
      return false unless rv

      case head(rv)
      when "unaligned-ptr" then true
      when "offset", "index" then unaligned?(rv[1], depth + 1)
      when "bitcast" then unaligned?(rv[2], depth + 1)
      else false
      end
    end

    # A little-endian access of size bytes at a, one byte at a time, into or from a value of class cls.
    def byte_load(dst, cls, size, a)
      words = (size + 3) / 4
      parts = (0...words).map do |w|
        acc = nil
        [size - 4 * w, 4].min.times do |i|
          at = fresh
          @lines << "  #{at} =w add #{a}, #{4 * w + i}"
          b = fresh
          @lines << "  #{b} =w loadub #{at}"
          if i > 0
            sh = fresh
            @lines << "  #{sh} =w shl #{b}, #{8 * i}"
            b = fresh
            @lines << "  #{b} =w or #{acc}, #{sh}"
          end
          acc = b
        end
        acc
      end
      if words == 1
        @lines << "  #{dst} =#{cls == "s" ? "s cast" : "#{cls} copy"} #{parts[0]}"
      else
        lo = fresh
        @lines << "  #{lo} =l extuw #{parts[0]}"
        hi = fresh
        @lines << "  #{hi} =l extuw #{parts[1]}"
        up = fresh
        @lines << "  #{up} =l shl #{hi}, 32"
        v = fresh
        @lines << "  #{v} =l or #{lo}, #{up}"
        @lines << "  #{dst} =#{cls == "d" ? "d cast" : "l copy"} #{v}"
      end
    end

    def byte_store(v, cls, size, a)
      if cls == "s" || cls == "d"
        bits = fresh
        @lines << "  #{bits} =#{cls == "s" ? "w" : "l"} cast #{v}"
        v = bits
        cls = cls == "s" ? "w" : "l"
      end
      size.times do |i|
        b = v
        if i > 0
          b = fresh
          @lines << "  #{b} =#{cls} shr #{v}, #{8 * i}"
        end
        at = fresh
        @lines << "  #{at} =w add #{a}, #{i}"
        @lines << "  storeb #{b}, #{at}"
      end
    end

    def bf_args(x, nargs)
      raise QbeUnsupported, "#{head(x)} form" unless x.length == nargs

      unit = Qbe.int_lit(x[2])
      boff = Qbe.int_lit(x[4])
      width = Qbe.int_lit(x[5])
      raise QbeUnsupported, "#{head(x)} of a #{unit}-byte unit" unless Qbe::BF_LOAD.key?(unit)
      raise QbeUnsupported, "#{head(x)}: bits #{boff}+#{width} outside the unit" if width < 1 || boff < 0 || boff + width > unit * 8

      [unit, boff, width]
    end

    def bf_type!(ty)
      raise QbeUnsupported, "bit-field of type #{sx(ty)}" unless Qbe::INT_W.include?(ty) || Qbe::INT_L.include?(ty)
    end

    # A bit-field access reads its storage unit before the first store (a read-modify-write, or a read of a field that the
    # object never set). QBE's slot promotion rejects a read before any store as "used undefined", so a local slot that
    # a bit-field access reaches is zeroed right after its alloc: a memset of the whole slot (its address escapes, so the
    # promotion leaves it in memory). Only the local slots (%oN); a slot that is already zeroed is not zeroed again.
    # "%oN": a local slot of the function. Plain string tests: the bundled script runs under mruby, which has no regexps.
    def local_slot_name?(addr)
      return false unless addr.is_a?(String) && addr.length > 2 && addr[0, 2] == "%o"
      i = 2
      while i < addr.length
        c = addr[i]
        return false unless c >= "0" && c <= "9"
        i += 1
      end
      true
    end

    def zero_slot_once(addr)
      return unless local_slot_name?(addr)
      return if @zeroed[addr]
      @zeroed[addr] = true
      idx = @lines.index { |l| l.start_with?("  #{addr} =#{Qbe.kp} alloc") }
      return unless idx
      size = @lines[idx].split.last.to_i
      @lines.insert(idx + 1, "  call $memset(#{Qbe.kp} #{addr}, w 0, #{Qbe.kp} #{size})")
    end

    def bfload_lines(dst, rv)
      ty = rv[1]
      bf_type!(ty)
      unit, boff, width = bf_args(rv, 6)
      zero_slot_once(op(rv[3]))
      uc = unit == 8 ? "l" : "w"
      # The field goes to the top of the register (32 or 64 bits), not of the storage unit: a 1- or 2-byte unit then
      # sign-extends from its own top bit.
      rb = uc == "l" ? 64 : 32
      t = fresh
      asan_check(rv[3], op(rv[3]), unit, "load")
      if unit > 1 && unaligned?(rv[3])
        byte_load(t, uc, unit, op(rv[3]))
      else
        @lines << "  #{t} =#{uc} #{Qbe::BF_LOAD[unit]} #{op(rv[3])}"
      end
      if rb - boff - width > 0
        t2 = fresh
        @lines << "  #{t2} =#{uc} shl #{t}, #{rb - boff - width}"
        t = t2
      end
      signed = Qbe.signed?(ty)
      if rb - width > 0
        t2 = fresh
        @lines << "  #{t2} =#{uc} #{signed ? 'sar' : 'shr'} #{t}, #{rb - width}"
        t = t2
      end
      tc = Qbe.cls(ty)
      if tc != uc
        t2 = fresh
        @lines << (tc == "l" ? "  #{t2} =l #{signed ? 'extsw' : 'extuw'} #{t}" : "  #{t2} =w copy #{t}")
        t = t2
      end
      @lines << "  #{dst} =#{tc} copy #{t}"
    end

    def bfstore_lines(x)
      ty = x[1]
      bf_type!(ty)
      unit, boff, width = bf_args(x, 7)
      uc = unit == 8 ? "l" : "w"
      ub = unit * 8
      tc = Qbe.cls(ty)
      raise QbeUnsupported, "bit-field store of a value of another class" unless Qbe.cls(operand_type(x[6])) == tc

      addr = op(x[3])
      zero_slot_once(addr)
      v = op(x[6])
      if tc != uc
        t2 = fresh
        @lines << (uc == "l" ? "  #{t2} =l extuw #{v}" : "  #{t2} =w copy #{v}")
        v = t2
      end
      old = fresh
      asan_check(x[3], addr, unit, "store")
      split = unit > 1 && unaligned?(x[3])
      if split
        byte_load(old, uc, unit, addr)
      else
        @lines << "  #{old} =#{uc} #{Qbe::BF_LOAD[unit]} #{addr}"
      end
      # The value is cut to the field in the register width: a unit narrower than the register keeps high bits otherwise.
      rb = uc == "l" ? 64 : 32
      if width < rb
        t2 = fresh
        @lines << "  #{t2} =#{uc} shl #{v}, #{rb - width}"
        v = t2
        if rb - width - boff > 0
          t3 = fresh
          @lines << "  #{t3} =#{uc} shr #{v}, #{rb - width - boff}"
          v = t3
        end
      end
      clear = ((1 << ub) - 1) ^ (((1 << width) - 1) << boff)
      nw = v
      if clear != 0
        keep = fresh
        if boff + width == ub
          # the field is the top of the unit: keep the low bits by a shift pair
          k1 = fresh
          @lines << "  #{k1} =#{uc} shl #{old}, #{rb - boff}"
          @lines << "  #{keep} =#{uc} shr #{k1}, #{rb - boff}"
        elsif boff.zero?
          # the field is the bottom of the unit: keep the high bits by a shift pair
          k1 = fresh
          @lines << "  #{k1} =#{uc} shr #{old}, #{width}"
          @lines << "  #{keep} =#{uc} shl #{k1}, #{width}"
        else
          signed_clear = uc == "w" && clear >= 1 << 31 ? clear - (1 << 32) : clear
          @lines << "  #{keep} =#{uc} and #{old}, #{signed_clear}"
        end
        nw = fresh
        @lines << "  #{nw} =#{uc} or #{keep}, #{v}"
      end
      if split
        byte_store(nw, uc, unit, addr)
      else
        @lines << "  #{Qbe::BF_STORE[unit]} #{nw}, #{addr}"
      end
    end

    # `(bitcast (ptr T) P)`: a pointer reinterpreted as a pointer keeps its address (the interpreter's rule). Any other
    # reinterpretation is refused: the interpreter does not model it either.
    def bitcast_lines(dst, rv)
      raise QbeUnsupported, "bitcast to #{sx(rv[1])}" unless head(unqual(rv[1])) == "ptr"

      src = rv[2]
      src_type = src.is_a?(String) ? @types[src] : nil
      pointer = src.is_a?(Ref) || (src_type && head(unqual(src_type)) == "ptr") ||
                (src.is_a?(Array) && %w[null addr].include?(head(src))) ||
                (src.is_a?(Array) && head(src) == "const" && head(unqual(src[1])) == "ptr")   # an MMIO or load address
      raise QbeUnsupported, "bitcast of #{sx(src)}" unless pointer

      @lines << "  #{dst} =#{Qbe.kp} copy #{op(src)}"
    end

    # `(pdiff A B SIZE)`: (A - B) / SIZE, signed, in the 64-bit pointer difference type (docs/notes/pathb-stage2.md).
    # A VLA element size is a register, which is not a constant here, so it is refused.
    def pdiff_lines(dst, t, rv)
      raise QbeUnsupported, "pdiff of type #{sx(t)}" unless Qbe.cls(t) == Qbe.kp

      n = begin
        Qbe.int_lit(rv[3])
      rescue ArgumentError, TypeError
        raise QbeUnsupported, "pdiff with a non-constant element size"
      end
      raise QbeUnsupported, "pdiff with element size 0" if n.zero?

      a = op(rv[1])
      b = op(rv[2])
      d = fresh
      @lines << "  #{d} =#{Qbe.kp} sub #{a}, #{b}"
      # The difference of two pointers into one object is a multiple of n: a shift, and a product with the inverse of n's odd part.
      shift = 0
      shift += 1 while n > 0 && (n >> shift).even?
      odd = n >> shift
      if n == 1
        @lines << "  #{dst} =#{Qbe.kp} copy #{d}"
      elsif n > 0 && odd == 1
        @lines << "  #{dst} =#{Qbe.kp} sar #{d}, #{shift}"
      elsif n > 0 && !Qbe.ptr32
        if shift > 0
          e = fresh
          @lines << "  #{e} =l sar #{d}, #{shift}"
          d = e
        end
        inv = odd   # Newton's iteration: each step doubles the correct low bits (3 to begin with)
        5.times { inv = (inv * (2 - odd * inv)) & 0xffff_ffff_ffff_ffff }
        inv -= 1 << 64 if inv >= 1 << 63
        @lines << "  #{dst} =l mul #{d}, #{inv}"
      else
        @lines << "  #{dst} =#{Qbe.kp} div #{d}, #{n}"
      end
    end

    # `(nonnull P)`: a null pointer traps (code 5).
    def nonnull_lines(p)
      return if Qbe.ptr32   # no checks on the 32-bit targets (check_call)

      cond = fresh
      @lines << "  #{cond} =w ceql #{op(p)}, 0"
      check_call(cond, 5)
    end

    # `(bounds I N)`: an index outside [0, N) traps (code 6). The unsigned comparison also rejects a negative index.
    def bounds_lines(idx, n)
      # --asan: no trap. A variable-length array is a malloc block of its own under -fsanitize=address
      # (lib/asan/nfcxx_vla_asan.c), and stack and global arrays have redzones (milestones 2 and 3 of docs/notes/asan-plan.md), so
      # libasan reports an access past the end, and the trap would hide that report. As with gcc's ASan, an overflow that stays
      # inside the enclosing object (an array member of a struct) is not reported.
      return if Qbe.asan || Qbe.ptr32

      c = Qbe.cls(operand_type(idx))
      i = op(idx)
      # The bound: a typed constant, or a register (a variable-length array's element count) of the index's class, so
      # the unsigned comparison is of equal width.
      bound =
        if n.is_a?(Array) && head(n) == "const"
          Qbe.int_lit(n[2]).to_s
        elsif (n.is_a?(String) && n.start_with?("%")) || expression?(n)
          nc = Qbe.cls(operand_type(n))
          raise QbeUnsupported, "bounds of class #{nc} against an index of class #{c}" unless nc == c

          op(n)
        else
          Qbe.int_lit(n).to_s
        end
      bad = fresh
      @lines << "  #{bad} =w cuge#{c} #{i}, #{bound}"
      check_call(bad, 6)
    end

    def checked_div_lines(dst, t, rv)
      raise QbeUnsupported, "#{head(rv)} of bool" if t == "bool"

      c = Qbe.cls(t)
      w, signed = int_info(t)
      a = op(rv[2])
      b = op(rv[3])
      zero = fresh
      @lines << "  #{zero} =w ceq#{c} #{b}, 0"
      check_call(zero, 1)
      if signed
        lo = fresh
        minus_one = fresh
        both = fresh
        @lines << "  #{lo} =w ceq#{c} #{a}, #{-(1 << (w - 1))}"
        @lines << "  #{minus_one} =w ceq#{c} #{b}, -1"
        @lines << "  #{both} =w and #{lo}, #{minus_one}"
        check_call(both, Qbe.ubsan ? 7 : 2)
      end
      d = const_int_value(rv[3])
      # (csky has a divide instruction and no 32x32->64 multiply: the magic number would be a libcall)
      if signed && !Qbe.csky && w == 32 && d && d >= 3 && (d & (d - 1)) != 0 && const_int_value(rv[2]).nil?
        return magic_div32_lines(dst, head(rv) == "crem", a, d)
      end
      name = head(rv) == "cdiv" ? (signed ? "div" : "udiv") : (signed ? "rem" : "urem")
      @lines << "  #{dst} =#{c} #{name} #{a}, #{b}"
    end

    # The value of an integer constant operand as a number, or nil (a register, or a constant that is not an integer literal).
    def const_int_value(x)
      return nil unless x.is_a?(Array) && head(x) == "const"

      int_lit(x[2])
    rescue QbeUnsupported
      nil
    end

    # Signed 32-bit division or remainder by a constant d >= 3 that is not a power of two: no division instruction (Lemire,
    # "Beating the compiler at signed 32-bit division", 2026, https://lemire.me/blog/2026/10/31/beating-the-compiler-at-signed-32-bit-division/).
    # With s = 31 + ceil(log2 d) and c = floor(2^s / d) + 1 (c fits
    # in 32 bits), the quotient is the low 32 bits of ((int64)x * c) >> s, plus 1 when x is negative (x >> 31 is -1). The
    # 64-bit product is below 2^63 in magnitude, so it does not overflow; the whole sequence is exact for every int32 x.
    # The remainder is x - q * d. tests/pathb-ssa-qbe/cases/div_const_signed32.ir checks it against the interpreter.
    def magic_div32_lines(dst, rem, a, d)
      s = 31 + (d - 1).bit_length
      c = (1 << s) / d + 1
      raise QbeUnsupported, "signed division by #{d}: multiplier #{c} is not 32 bits" if c >= (1 << 32)

      wide = fresh
      prod = fresh
      hi64 = fresh
      hi = fresh
      sign = fresh
      @lines << "  #{wide} =l extsw #{a}"
      @lines << "  #{prod} =l mul #{wide}, #{c}"
      @lines << "  #{hi64} =l sar #{prod}, #{s}"
      @lines << "  #{hi} =w copy #{hi64}"
      @lines << "  #{sign} =w sar #{a}, 31"
      q = rem ? fresh : dst
      @lines << "  #{q} =w sub #{hi}, #{sign}"
      return unless rem

      back = fresh
      @lines << "  #{back} =w mul #{q}, #{d}"
      @lines << "  #{dst} =w sub #{a}, #{back}"
    end

    # Checked signed add, sub, mul and negate: the exact result must fit the type, else the check traps (code 2, signed
    # overflow). A narrow type is computed in 64 bits and range-checked, then truncated; an 8-byte add or sub uses the
    # sign-bit identities; an 8-byte multiply asks the runtime (__nfcxx_smul64_ovf, be/nfcxx_ldrt.c) since QBE has no
    # 128-bit product. The IR emits these only for signed types, so an unsigned one is refused (as the flat emitter does).
    def checked_arith_lines(dst, t, rv)
      raise QbeUnsupported, "#{head(rv)} of bool" if t == "bool"

      w, signed = int_info(t)
      a = head(rv) == "cneg" ? "0" : op(rv[2])
      b = head(rv) == "cneg" ? op(rv[2]) : op(rv[3])
      name = { "cadd" => "add", "csub" => "sub", "cneg" => "sub", "cmul" => "mul" }[head(rv)]
      return unsigned_checked_lines(dst, w, name, a, b) unless signed
      if w == 64
        r = fresh
        if name == "mul"
          # The product, and the test that dividing it back by a gives b. A divisor of 0 or -1 would trap (the quotient
          # overflows for -1), so those use 1 instead: 0 never overflows, and -1 overflows only for the minimum b.
          @lines << "  #{r} =l mul #{a}, #{b}"
          zero = fresh
          minus_one = fresh
          special = fresh
          special_l = fresh
          mask = fresh
          divisor = fresh
          masked = fresh
          @lines << "  #{zero} =w ceql #{a}, 0"
          @lines << "  #{minus_one} =w ceql #{a}, -1"
          @lines << "  #{special} =w or #{zero}, #{minus_one}"
          @lines << "  #{special_l} =l extuw #{special}"
          @lines << "  #{mask} =l sub 0, #{special_l}"
          flipped = fresh
          @lines << "  #{flipped} =l xor #{a}, 1"
          @lines << "  #{masked} =l and #{flipped}, #{mask}"
          @lines << "  #{divisor} =l xor #{a}, #{masked}"
          quotient = fresh
          @lines << "  #{quotient} =l div #{r}, #{divisor}"
          differs = fresh
          @lines << "  #{differs} =w cnel #{quotient}, #{b}"
          not_special = fresh
          @lines << "  #{not_special} =w xor #{special}, 1"
          general = fresh
          @lines << "  #{general} =w and #{differs}, #{not_special}"
          min_value = fresh
          @lines << "  #{min_value} =l shl 1, 63"
          min_b = fresh
          @lines << "  #{min_b} =w ceql #{b}, #{min_value}"
          at_minus_one = fresh
          @lines << "  #{at_minus_one} =w and #{minus_one}, #{min_b}"
          bad = fresh
          @lines << "  #{bad} =w or #{general}, #{at_minus_one}"
          check_call(bad, 2)
        else
          @lines << "  #{r} =l #{name} #{a}, #{b}"
          # the overflow of a + b or a - b: the sign of the result differs from the sign the operands imply
          x1 = fresh
          x2 = fresh
          x3 = fresh
          if name == "add"
            @lines << "  #{x1} =l xor #{a}, #{r}"
            @lines << "  #{x2} =l xor #{b}, #{r}"
          else
            @lines << "  #{x1} =l xor #{a}, #{b}"
            @lines << "  #{x2} =l xor #{a}, #{r}"
          end
          @lines << "  #{x3} =l and #{x1}, #{x2}"
          bad = fresh
          @lines << "  #{bad} =w csltl #{x3}, 0"
          check_call(bad, 2)
        end
        @lines << "  #{dst} =l copy #{r}"
      else
        ea = fresh
        eb = fresh
        r = fresh
        @lines << "  #{ea} =l extsw #{a}"
        @lines << "  #{eb} =l extsw #{b}"
        @lines << "  #{r} =l #{name} #{ea}, #{eb}"
        lo = -(1 << (w - 1))
        hi = (1 << (w - 1)) - 1
        below = fresh
        above = fresh
        bad = fresh
        @lines << "  #{below} =w csltl #{r}, #{lo}"
        @lines << "  #{above} =w csgtl #{r}, #{hi}"
        @lines << "  #{bad} =w or #{below}, #{above}"
        check_call(bad, 2)
        @lines << "  #{dst} =w copy #{r}"
      end
    end

    # Checked unsigned add, subtract, multiply and negate (a negate is 0 minus the operand). A narrow type is computed in
    # 64 bits from zero-extended operands and must not exceed its maximum; the 64-bit forms test the wrapped result with
    # unsigned comparisons (an add wraps below an operand, a subtract is a borrow, a multiply divides back).
    def unsigned_checked_lines(dst, w, name, a, b)
      if w < 64
        ea = fresh
        eb = fresh
        r = fresh
        @lines << "  #{ea} =l extuw #{a}"
        @lines << "  #{eb} =l extuw #{b}"
        @lines << "  #{r} =l #{name} #{ea}, #{eb}"
        bad = fresh
        @lines << "  #{bad} =w cugtl #{r}, #{(1 << w) - 1}"
        check_call(bad, 2)
        @lines << "  #{dst} =w copy #{r}"
        return
      end
      r = fresh
      @lines << "  #{r} =l #{name} #{a}, #{b}"
      bad = fresh
      case name
      when "add" then @lines << "  #{bad} =w cultl #{r}, #{a}"        # the sum wrapped below a
      when "sub" then @lines << "  #{bad} =w cultl #{a}, #{b}"        # a borrow: a < b
      else
        # a != 0 and r / a != b, with a divisor of 0 replaced by 1 (0 never overflows)
        zero = fresh
        mask = fresh
        zero_l = fresh
        divisor = fresh
        masked = fresh
        quotient = fresh
        differs = fresh
        @lines << "  #{zero} =w ceql #{a}, 0"
        @lines << "  #{zero_l} =l extuw #{zero}"
        @lines << "  #{mask} =l sub 0, #{zero_l}"
        flipped = fresh
        @lines << "  #{flipped} =l xor #{a}, 1"
        @lines << "  #{masked} =l and #{flipped}, #{mask}"
        @lines << "  #{divisor} =l xor #{a}, #{masked}"
        @lines << "  #{quotient} =l udiv #{r}, #{divisor}"
        @lines << "  #{differs} =w cnel #{quotient}, #{b}"
        not_zero = fresh
        @lines << "  #{not_zero} =w xor #{zero}, 1"
        @lines << "  #{bad} =w and #{differs}, #{not_zero}"
      end
      check_call(bad, 2)
      @lines << "  #{dst} =l copy #{r}"
    end

    # The count must be in [0, w): an unsigned comparison of the count against w also rejects a negative count.
    def checked_shift_lines(dst, t, rv)
      raise QbeUnsupported, "#{head(rv)} of bool" if t == "bool"

      c = Qbe.cls(t)
      w, signed = int_info(t)
      a = op(rv[2])
      count_cls = Qbe.cls(switch_operand_type(rv[3]))
      n = op(rv[3])
      # The count is checked at its own width (a long count such as 0x100000005 must trap, not wrap to 5 when narrowed).
      unless n =~ /\A\d+\z/ && n.to_i < w
        bad = fresh
        @lines << "  #{bad} =w cuge#{count_cls} #{n}, #{w}"
        check_call(bad, 3)
        if count_cls == "l" && c == "w"
          narrowed = fresh
          @lines << "  #{narrowed} =w copy #{n}"
          n = narrowed
        end
      end
      if %w[cshl wshl].include?(head(rv))
        shifted = fresh
        @lines << "  #{shifted} =#{c} shl #{a}, #{n}"
        canon_lines(dst, t, shifted)
      else
        @lines << "  #{dst} =#{c} #{signed ? 'sar' : 'shr'} #{a}, #{n}"
      end
    end

    # The value of t in its low bits, sign- or zero-extended as the canonical form of t (a cshl wraps to the type).
    def canon_lines(dst, t, src)
      if Qbe::EXT.key?(t)
        @lines << "  #{dst} =w ext#{Qbe::EXT[t]} #{src}"
      else
        @lines << "  #{dst} =#{Qbe.cls(t)} copy #{src}"
      end
    end

    # A call `(call RET &"name" ARG...)`: a direct call of a C symbol. The module's functions are exported under their
    # names, and any other callee is linked as a C function. Each argument is passed with the class of its value.
    # The parts of a call: the sret result (its AbiInfo and destination, or nil), the callee, and the arguments. A byval
    # argument is passed as its aggregate type; an sret argument is the result, not an argument.
    def call_parts(c)
      f = c[2]
      # The callee is a function (its symbol) or a pointer operand (an indirect call).

      sret = nil
      dest = nil
      hdest = nil     # the result object of a hidden-result call (AArch64): passed last, in x8 through a thunk
      ints = 0        # integer argument registers of the arguments (the hidden result's register follows them)
      pad_slots = []  # the positions in args of the integer padding arguments (even_pad?)
  ints_unknown = false
      args = []
      nfixed = nil
      c[3..].each do |a|
        case head(a)
        when "sret"
          raise QbeUnsupported, "sret argument is not the first" unless args.empty? && sret.nil?

          sret = aggregate_info(a[1], "returned")
          dest = op(a[2])
        when "hidden-dest"
          raise QbeUnsupported, "hidden-dest argument is not first" unless args.empty? && hdest.nil?

          aggregate_info(a[1], "returned")
          hdest = op(a[2])
        when "byval"
          info = aggregate_info(a[1], "passed")
          # An empty class is passed as nothing (its argument is dropped, as the callee does not take it).
          unless info.shape == "empty"
            if even_pad?(info, ints)
              # the register AAPCS64 skips before the 16-byte aligned aggregate
              pad_slots << args.size
              args << "l 0"
              ints += 1
            end
            args << "#{info.tn} #{op(a[2])}"
            ints += info.ints || 0
            ints_unknown ||= info.ints.nil?
          end
        when "variadic"
          # (variadic N): the first N arguments are named; QBE takes "..." after them (as pathb-qbe-emit.rb does).
          nfixed = Qbe.int_lit(a[1])
        else
          half = Qbe.f16?(arg_type(a))
          k = arg_cls(a)
          k = Qbe.param_cls(arg_type(a)) if k == "w" && Qbe.darwin
          args << (half ? f16_to_sse(op(a)) : "#{k} #{op(a)}")
          ints += 1 unless half || k == "s" || k == "d"
        end
      end
      if nfixed
        # (variadic N) counts the hidden result pointer among the leading arguments (be/nfcxx_ir.c); `args` does not hold it.
        nfixed -= 1 if sret || hdest
        raise QbeUnsupported, "variadic call with #{nfixed} named arguments but #{args.size}" if nfixed > args.size

        # a padding argument before the "..." boundary is a named argument: the boundary moves past it
        pad_slots.each { |sl| nfixed += 1 if sl < nfixed }
        args.insert(nfixed, "...")
      end
      callee = f.is_a?(Ref) && f.sigil == "&" ? "$#{Qbe.symbol(f.raw)}" : op(f)
      if hdest
        # AAPCS64 (Qbe.aarch64): the callee takes its result object in x8. A thunk moves the register after the integer
        # arguments into x8 and branches to the callee's entry (scripts/pathb-ssa-build assembles it). A call through a
        # pointer goes through a thunk that also takes the pointer (in the register after the result) and branches via x16.
        raise QbeUnsupported, "hidden result with --safe" if Qbe.safe
        # Without a register that is free for certain it is x9, QBE's environment argument. So for each variadic callee: its calls
        # share a thunk, and differ in the number of arguments.
        Qbe.hidden_thunks ||= {}
        if f.is_a?(Ref) && f.sigil == "&"
          sym = Qbe.symbol(f.raw)
          if ints_unknown || ints > 7 || args.include?("...")
            ints = 9
            args.unshift("env #{hdest}")
          else
            args << "l #{hdest}"
          end
          Qbe.hidden_thunks[["direct", sym, ints]] = true
          callee = "$#{sym}.nfcxxx8"
        else
          # Apple: what follows the "..." is on the stack, where the thunk does not look. The two go before it: the variadic arguments
          # take no register, so the callee does not see the difference.
          at = Qbe.darwin && args.index("...")
          if at
            named = args[0...at]
            ints_unknown = named.any? { |a| a.start_with?(":") }
            ints = named.count { |a| !a.start_with?("s ", "d ") }
          end
          raise QbeUnsupported, "hidden result through a pointer after an aggregate of an unknown integer size" if ints_unknown
          raise QbeUnsupported, "hidden result through a pointer with #{ints} integer arguments" if ints > 6
          Qbe.hidden_thunks[["ind", nil, ints]] = true
          args.insert(at || args.size, "l #{hdest}", "l #{callee}")
          callee = "$nfcxxx8.ind#{ints}"
        end
        sret = nil
        dest = nil
      end
      sp_call_checks(c, f, sret, callee, args) if Qbe.safe
      [sret, dest, callee, args]
    end

    # --safe (pathb-qbe-emit.rb's call rules): a call through a pointer is checked against the function's signature
    # (__nfcxx_sp_call); a direct call of a block function (SP_MEMFN) checks its pointer arguments over the length.
    def sp_call_checks(c, f, sret, callee, args)
      rcls = sret ? (sret.shape == "empty" ? "" : sret.tn) : (c[1] == "void" ? "" : Qbe.abi_cls(c[1]))
      classes = args.map { |a| a.split(" ", 2)[0] }
      sig = Qbe.sp_sig(@abi, rcls, classes)
      # A call through a pointer that the converter has turned into a direct call (a function address stored in a
      # promoted slot): the callee of the defined function it names must have this signature, or the call is wrong.
      direct_entry = f.is_a?(Ref) && f.sigil == "&" && (Qbe.sp_funcs || []).find { |sym, _| sym == Qbe.symbol(f.raw) }
      if !(f.is_a?(Ref) && f.sigil == "&")
        @lines << "  call $__nfcxx_sp_call(l #{callee}, l #{sig}, #{sp_where})"
      elsif direct_entry && direct_entry[1] != sig
        @lines << "  call $__nfcxx_sp_call(l #{callee}, l #{sig}, #{sp_where})"
      elsif (name = f.raw.delete('"')) && Qbe::SP_MEMFN.key?(name) && args.length == 3 && args[2].start_with?("l ")
        Qbe::SP_MEMFN[name].each do |i|
          @lines << "  call $__nfcxx_sp_check(l #{args[i].split(" ", 2)[1]}, l #{args[2].split(" ", 2)[1]}, #{sp_where})"
        end
      end
    end

    # __atomic_fetch_add_N and __atomic_fetch_sub_N (N = 4 or 8, be/nfcxx_ir.c lowers every atomic to a call): a locked xadd (QBE's xadd op, amd64 lock xadd). Only without --safe, which checks the calls.
    # (Plain string tests: the bundled script runs under mruby, which has no regular expressions.)
    ATOMIC_FETCH_PREFIX = "__atomic_fetch_"

    # [op, size] of a __atomic_fetch_{add,sub}_{4,8} call, or nil.
    def atomic_fetch_kind(c)
      f = c[2]
      return nil if Qbe.safe || !f.is_a?(Ref) || f.sigil != "&" || c.length != 6
      name = f.raw.delete('"')
      return nil unless name.start_with?(ATOMIC_FETCH_PREFIX)
      rest = name[ATOMIC_FETCH_PREFIX.length..]
      op = rest[0, 3]
      size = rest[4..]
      return nil unless rest[3] == "_" && (op == "add" || op == "sub") && (size == "4" || size == "8")
      [op, size]
    end

    # On: the old value is in the result's register (the isel), a load is not forwarded
    # across the locked add (load.c), and the add is kept when its old value is unused (a shared_ptr's count). Before them the
    # lowering read a stale register (tests/cases/qbe_atomics.cpp, tests/pathb-qbe/cases/gaps_atomic.cpp), and was off.
    ATOMIC_XADD = true

    # Private monomir intrinsic emitted only after the driver probes QBE.
    def nonzero_scan?(c)
      c.length == 4 && c[2].is_a?(Ref) && c[2].sigil == "&" &&
        c[2].raw.delete('"') == "__nfcxx_cttz_nonzero64"
    end

    def atomic_fetch?(c)
      return false unless ATOMIC_XADD && Qbe.xadd
      return false unless atomic_fetch_kind(c)
      order = c[5]
      # Any memory order: a locked xadd is a full barrier, so it satisfies relaxed, acquire, release, acq_rel and seq_cst alike
      # (libstdc++'s shared_ptr counts use acq_rel, 4). A runtime order (an out-of-line std::atomic_fetch_add_explicit, whose
      # order is a parameter) is the same, provided its expression holds no call: the order is not evaluated.
      return !contains_call?(order) unless head(order) == "const"
      %w[0 1 2 3 4 5].include?(order[2].to_s)
    end

    # A call of __atomic_*_1 or __atomic_*_2 (fetch, exchange, compare-exchange): its result is an integer of 1 or 2 bytes.
    def atomic_small_result?(c)
      f = c[2]
      return false unless f.is_a?(Ref) && f.sigil == "&"
      name = f.raw.delete('"')
      return false unless name.start_with?("__atomic_") && (name.end_with?("_1") || name.end_with?("_2"))
      return false if name.start_with?("__atomic_load_") || name.start_with?("__atomic_store_")

      true
    end

    # __atomic_load_N (N = 1, 2, 4 or 8): a plain load, which on x86 is already acquire (and sequentially consistent with the
    # locked stores and exchanges the lowering uses), whatever the memory order: a load has no order that x86 must fence. The
    # order is not evaluated then, so it must have no call in it (a std::atomic::load with a runtime order passes a variable).
    # Only without --safe. Where loads are weaker (Qbe.weak_order), only a relaxed one is plain: the others are tools/pathb-cg's aload
    # (sequentially consistent), or libatomic's for QBE. A plain one is a volatile load (vload...), which no pass takes out of a loop: one
    # that waits for another thread has to see its store. (Not of 8 bytes on a 32-bit target, which takes the two halves apart.)
    ATOMIC_LOAD = %w[__atomic_load_1 __atomic_load_2 __atomic_load_4 __atomic_load_8].freeze
    ATOMIC_LOAD_OP = { "1" => "w loadub", "2" => "w loaduh", "4" => "w loadw", "8" => "l loadl" }.freeze
    ATOMIC_LOAD_PLAIN = { "1" => "w vloadub", "2" => "w vloaduh", "4" => "w vloadsw", "8" => "l vload" }.freeze

    def atomic_load?(c)
      f = c[2]
      return false if Qbe.safe || !f.is_a?(Ref) || f.sigil != "&"
      return false unless ATOMIC_LOAD.include?(f.raw.delete('"')) && c.length == 5
      return false if Qbe.weak_order && !Qbe.xadd && !atomic_relaxed?(c[4])
      return false if Qbe.rv32 && !atomic_relaxed?(c[4]) # RISC-V reorders: the call fences (be/nfcxx_atomic32.c)

      # A load is plain for every order (x86 loads are acquire), so a non-constant order (a std::atomic member function
      # emitted out of line, whose order is a parameter) is a plain load too, unless the order holds a call: the order is not
      # evaluated, so a call in it would lose its effects.
      return !contains_call?(c[4]) unless head(c[4]) == "const"
      %w[0 1 2 3 4 5].include?(c[4][2].to_s)
    end

    def atomic_relaxed?(order) = head(order) == "const" && order[2].to_s == "0"

    def atomic_load_op(c)
      size = c[2].raw.delete('"')[-1]
      o = ATOMIC_LOAD_OP[size]
      return "#{o[0, 2]}a#{o[2..]}" if Qbe.weak_order && !atomic_relaxed?(c[4])

      Qbe.ptr32 && size == "8" ? o : ATOMIC_LOAD_PLAIN[size]
    end

    # Whether a form (an operand or an expression) holds a call, which may have effects that dropping the call would lose.
    def contains_call?(x)
      return false unless x.is_a?(Array)
      return true if head(x) == "call"

      x.any? { |y| contains_call?(y) }
    end

    # __atomic_store_N (N = 1, 2, 4, 8) with a constant order: a plain store, which on x86 is already a release store. A
    # sequentially consistent store (order 5) needs a full barrier after it: a locked add of 0 (xadd) on the object, or for 1 and
    # 2 bytes on the aligned 4-byte word that holds it (adding 0 changes no byte; the word is in the object's page).
    # Qbe.weak_order: an astore, unless it is relaxed.
    ATOMIC_STORE_OP = { "1" => "storeb", "2" => "storeh", "4" => "storew", "8" => "storel" }.freeze

    def atomic_store?(c)
      f = c[2]
      return false unless ATOMIC_XADD && Qbe.xadd
      return false if Qbe.safe || !f.is_a?(Ref) || f.sigil != "&" || c.length != 6

      name = f.raw.delete('"')
      return false unless name.start_with?("__atomic_store_") && ATOMIC_STORE_OP.key?(name[-1])

      # A non-constant order is taken as sequentially consistent (the strongest: the barrier below), since the order is
      # a parameter of an out-of-line member function.
      return true unless head(c[5]) == "const"
      o = c[5][2].to_s
      return true if o == "0" || o == "3"

      o == "5"
    end

    def atomic_store_seq_cst?(c)
      head(c[5]) != "const" || c[5][2].to_s == "5"
    end

    def atomic_store_lines(c)
      size = c[2].raw.delete('"')[-1]
      addr = op(c[3])
      a = Qbe.weak_order && !atomic_relaxed?(c[5]) ? "a" : ""
      @lines << "  #{a}#{ATOMIC_STORE_OP[size]} #{op(c[4])}, #{addr}"
      return if Qbe.weak_order || !atomic_store_seq_cst?(c)

      if size == "1" || size == "2"
        word = fresh
        @lines << "  #{word} =l and #{addr}, -4"
        @lines << "  #{fresh} =w xadd #{word}, 0"
      else
        @lines << "  #{fresh} =#{size == "4" ? "w" : "l"} xadd #{addr}, 0"
      end
    end

    # __atomic_compare_exchange_N (N = 4 or 8; the call has the pointer, the expected pointer, the desired value, weak, and the
    # two orders): a locked compare-exchange (QBE's cmpxchg0/cmpxchg1 pair, amd64 lock cmpxchg), a full barrier, so every
    # constant order is the same. Only without --safe, and only where the fork has the pair (Qbe.cmpxchg).
    CAS_SIZES = %w[4 8].freeze

    def atomic_cas?(c)
      return false unless ATOMIC_XADD && Qbe.cmpxchg && !Qbe.safe
      f = c[2]
      return false unless f.is_a?(Ref) && f.sigil == "&" && c.length == 9
      name = f.raw.delete('"')
      return false unless name.start_with?("__atomic_compare_exchange_") && CAS_SIZES.include?(name[-1])
      return false unless name.length == "__atomic_compare_exchange_".length + 1

      # The orders may be runtime values (as for fetch): then they must hold no call, as they are not evaluated.
      [7, 8].all? { |i| head(c[i]) == "const" ? %w[0 1 2 3 4 5].include?(c[i][2].to_s) : !contains_call?(c[i]) }
    end

    # The expected value is loaded, the exchange is made on the object, and the old value is stored back to the expected
    # object (on success it is the same value, on failure it is what the object held). The result is old == expected.
    def atomic_cas_lines(dst, c)
      size = c[2].raw.delete('"')[-1]
      k = size == "4" ? "w" : "l"
      addr = op(c[3])
      exp = op(c[4])
      des = op(c[5])
      ev = fresh
      @lines << "  #{ev} =#{k} load#{k} #{exp}"
      h = fresh
      @lines << "  #{h} =#{k} cmpxchg0 #{addr}, #{ev}"
      old = fresh
      @lines << "  #{old} =#{k} cmpxchg1 #{h}, #{des}"
      @lines << "  store#{k} #{old}, #{exp}"
      @lines << "  #{dst} =w ceq#{k} #{old}, #{ev}"
    end

    # __atomic_exchange_4 and __atomic_exchange_8 (any order: every locked compare-exchange is a full barrier, so the order is not
    # needed). QBE has no public exchange op (its swap is internal to the register allocator), so the inline form is a loop of
    # cmpxchg0/cmpxchg1 (atomic_xchg_lines). Only without --safe and --asan, which check the calls. The order is not evaluated,
    # so it must hold no call.
    XCHG_SIZES = %w[4 8].freeze

    def xchg_inline?
      ATOMIC_XADD && Qbe.cmpxchg && !Qbe.safe && !Qbe.asan
    end

    # The size (4 or 8) of a __atomic_exchange_N call that the loop lowers, or nil.
    def xchg_size(c)
      return nil unless xchg_inline? && c.length == 6
      f = c[2]
      return nil unless f.is_a?(Ref) && f.sigil == "&"
      name = f.raw.delete('"')
      return nil unless name.start_with?("__atomic_exchange_") && name.length == "__atomic_exchange_".length + 1
      return nil unless XCHG_SIZES.include?(name[-1])
      return nil if contains_call?(c[5])

      name[-1]
    end

    def atomic_xchg?(c) = !xchg_size(c).nil?

    # Whether a form holds an exchange this lowering takes (the scratch slot is needed).
    # The most operands of an asm-block statement in x, a form (0 for none): the size of the function's operand block.
    def contains_xchg?(x)
      return false unless x.is_a?(Array)
      return true if head(x) == "call" && !xchg_size(x).nil?

      x.any? { |y| contains_xchg?(y) }
    end

    # The expected value is in the scratch word %axs. The loop reads it, compare-exchanges the object (expected value, then the
    # desired one), and falls out when the object held the expected value: then the old value is the result, which the word
    # holds. On failure the word takes what the object held, and the loop retries. The first value is the object's own, read
    # once before the loop, so the first attempt usually succeeds.
    def atomic_xchg_lines(dst, c)
      size = xchg_size(c)
      k = size == "4" ? "w" : "l"
      addr = op(c[3])
      des = op(c[4])
      n = (@temps += 1)
      init = fresh
      @lines << "  #{init} =#{k} load#{k} #{addr}"
      @lines << "  store#{k} #{init}, %axs"
      @lines << "@axh#{n}"
      old = fresh
      @lines << "  #{old} =#{k} load#{k} %axs"
      h = fresh
      @lines << "  #{h} =#{k} cmpxchg0 #{addr}, #{old}"
      got = fresh
      @lines << "  #{got} =#{k} cmpxchg1 #{h}, #{des}"
      same = fresh
      @lines << "  #{same} =w ceq#{k} #{got}, #{old}"
      @lines << "  jnz #{same}, @axd#{n}, @axr#{n}"
      @lines << "@axr#{n}"
      @lines << "  store#{k} #{got}, %axs"
      @lines << "  jmp @axh#{n}"
      @lines << "@axd#{n}"
      @label = "axd#{n}"
      @lines << "  #{dst} =#{k} load#{k} %axs"
    end

    def atomic_fetch_lines(dst, cls, c)
      op, size = atomic_fetch_kind(c)
      w = size == "4" ? "w" : "l"
      addr = op(c[3])
      val = op(c[4])
      if op == "sub"
        neg = fresh
        @lines << "  #{neg} =#{w} sub 0, #{val}"
        val = neg
      end
      @lines << "  #{dst} =#{w} xadd #{addr}, #{val}"
    end

    # csky and x86-64: memcpy of a few constant bytes is a blit (loads and stores, as gcc writes it), not a call. The destination
    # operand, or nil when C is no such call. Up to Qbe.memcpy_max bytes: 16, and 64 on x86-64 (pathb-ssa-build), which copies 16
    # with one load and one store (the assignment of a structure of 17 bytes was a call of libc for each capture of a match
    # in scept:re).
    def small_memcpy(c)
      return nil unless (Qbe.strict || (!Qbe.ptr32 && !Qbe.aarch64)) && !Qbe.safe && !Qbe.asan && c.size == 6 && c[2].is_a?(Ref) && c[2].raw == '"memcpy"'
      return nil unless head(c[5]) == "const" && (n = Qbe.int_lit(c[5][2])) > 0 && n <= Qbe.memcpy_max

      src = op(c[4])
      dst = op(c[3])
      @lines << "  blit #{src}, #{dst}, #{n}"
      dst
    end

    def call_text(c)
      sret, _dest, sym, args = call_parts(c)
      raise QbeUnsupported, "a call with an aggregate result used as a value" if sret

      "call #{sym}(#{args.join(', ')})"
    end

    # The type of a call argument, or nil for an address.
    def arg_type(a)
      case a
      when String then @types[a]
      when Array
        case head(a)
        when "addr", "null" then nil
        when "const" then a[1]
        else Qbe.expr_type(a)
        end
      end
    end

    # A _Float16 pattern (w) as the SSE value of the C convention: `s TEMP`, the pattern in the low 16 bits.
    def f16_to_sse(v)
      t = fresh
      @lines << "  #{t} =s cast #{v}"
      "s #{t}"
    end

    # dst (w) := the _Float16 pattern in the low 16 bits of the SSE value src; the upper bits are not defined (a gcc callee
    # or caller leaves what it likes there).
    def f16_from_sse(dst, src)
      raw = fresh
      @lines << "  #{raw} =w cast #{src}"
      @lines << "  #{dst} =w and #{raw}, 65535"
    end

    # A call of the helper NAME of the 16-bit type t on the given typed operands (`w X`, `l X`, `d X`); the result is a w.
    def f16_call(dst, t, name, args)
      @lines << "  #{dst} =w call #{Qbe.f16_helper(t, name)}(#{args.join(', ')})"
    end

    def arg_cls(a)
      case a
      when Ref then Qbe.kp
      when String then Qbe.cls(@types.fetch(a) { raise QbeUnsupported, "argument #{a} has no declared type" })
      when Array
        case head(a)
        when "addr", "null" then Qbe.kp
        when "const" then Qbe.cls(a[1])
        else Qbe.cls(Qbe.expr_type(a))
        end
      else raise QbeUnsupported, "argument #{sx(a)}"
      end
    end

    def float_type?(t) = Qbe.float?(t)

    # The type of an operand, without its qualifiers (a parameter may be a `const float`): a literal's own type, or the type of a
    # register or an expression.
    def source_type(x)
      return unqual(x[1]) if x.is_a?(Array) && head(x) == "const"
      return unqual(switch_operand_type(x)) if expression?(x) || x.is_a?(Array)

      unqual(@types.fetch(x) { raise QbeUnsupported, "untyped operand #{sx(x)}" })
    end

    # An integer to a float: the IEEE conversion of the integer, rounded once to the target (as the interpreter's
    # conversion of an integer up to 2**53 is). The conversion follows the signedness of the source type.
    def int_to_float_lines(dst, t, x)
      src = source_type(x)
      if Qbe.f16?(t)
        # Rounded once from the exact integer (from_s64 and from_u64 of be/nfcxx_ldrt.c): a narrow one is widened first.
        signed = Qbe.signed?(src)
        v = op(x)
        if Qbe.cls(src) == "w"
          wide = fresh
          @lines << "  #{wide} =l #{signed ? 'extsw' : 'extuw'} #{v}"
          v = wide
        end
        f16_call(dst, t, signed ? "from_s64" : "from_u64", ["l #{v}"])
        return
      end
      raise QbeUnsupported, "integer to float of a float" if float_type?(src)

      name = { ["w", true] => "swtof", ["w", false] => "uwtof", ["l", true] => "sltof", ["l", false] => "ultof" }
             .fetch([Qbe.cls(src), Qbe.signed?(src)]) { raise QbeUnsupported, "integer to float of #{sx(src)}" }
      @lines << "  #{dst} =#{Qbe.cls(t)} #{name} #{op(x)}"
    end

    # A float to a float of another precision: a rounding to single (truncd) or an exact widening (exts).
    def float_conv_lines(dst, t, x)
      src = source_type(x)
      t = unqual(t)
      raise QbeUnsupported, "float conversion of an integer" unless float_type?(src) || Qbe.f16?(src)

      if Qbe.f16?(t) || Qbe.f16?(src)
        v = op(x)
        if src == t
          @lines << "  #{dst} =w copy #{v}"
        elsif Qbe.f16?(src) && Qbe.f16?(t) # (_Float16 and std::bfloat16_t: exact in double)
          d = fresh
          @lines << "  #{d} =d call #{Qbe.f16_helper(src, "to_f64")}(w #{v})"
          f16_call(dst, t, "from_f64", ["d #{d}"])
        elsif Qbe.f16?(src) # exact in double, then to the target
          if t == "float"
            d = fresh
            @lines << "  #{d} =d call #{Qbe.f16_helper(src, "to_f64")}(w #{v})"
            @lines << "  #{dst} =s truncd #{d}"
          else
            @lines << "  #{dst} =d call #{Qbe.f16_helper(src, "to_f64")}(w #{v})"
          end
        else # to half from double (a float is widened first: exact)
          if src == "float"
            d = fresh
            @lines << "  #{d} =d exts #{v}"
            v = d
          end
          f16_call(dst, t, "from_f64", ["d #{v}"])
        end
        return
      end
      if t == src
        @lines << "  #{dst} =#{Qbe.cls(t)} copy #{op(x)}"
      elsif t == "float"
        @lines << "  #{dst} =s truncd #{op(x)}"
      else
        @lines << "  #{dst} =d exts #{op(x)}"
      end
    end

    # A float to an integer, truncating toward zero. The interpreter traps on NaN, an infinity, or a value outside the
    # target type. The check is an exact range test: the truncated value is in [lo, hi] exactly when x is in
    # (lo - 1, hi + 1), and a float source is first widened to double so that the bounds are exact. The check is a
    # call `pathb_check(cond, 4)` before the conversion, like the integer checks: the runtime does not return when the
    # operand is bad, so no block is split.
    def float_to_int_lines(dst, t, x)
      src = source_type(x)
      raise QbeUnsupported, "float to integer of #{sx(src)}" unless float_type?(src) || Qbe.f16?(src)
      raise QbeUnsupported, "float to bool" if t == "bool"

      w, signed = int_info(t)
      xv = op(x)
      if Qbe.f16?(src)
        # Exact in double: the checks and the conversion are those of a double.
        d = fresh
        @lines << "  #{d} =d call #{Qbe.f16_helper(src, "to_f64")}(w #{xv})"
        xv = d
        src = "double"
      end
      # A single precision FPU converts a float itself. (The range checks are none on the 32-bit targets: see check_call.)
      if src == "float" && Qbe.hardfp && w <= 32
        @lines << "  #{dst} =#{Qbe.cls(t)} #{signed ? 'stosi' : 'stoui'} #{xv}"
        return
      end
      if src == "float"
        widened = fresh
        @lines << "  #{widened} =d exts #{xv}"
        xv = widened
      end
      lower = if signed && w == 64 then ["cged", -(2**63)]
              elsif signed then ["cgtd", -(2**(w - 1)) - 1]
              else ["cgtd", -1]
              end
      upper = ["cltd", signed ? 2**(w - 1) : 2**w]
      tests = [lower, upper].map do |cmp, bound|
        tmp = fresh
        @lines << "  #{tmp} =w #{cmp} #{xv}, #{Qbe.float_lit('double', bound.to_f.to_s)}"
        tmp
      end
      ok = fresh
      @lines << "  #{ok} =w and #{tests[0]}, #{tests[1]}"
      bad = fresh
      @lines << "  #{bad} =w ceqw #{ok}, 0"
      check_call(bad, 4)
      @lines << "  #{dst} =#{Qbe.cls(t)} #{signed ? 'dtosi' : 'dtoui'} #{xv}"
    end
  end

  AbiInfo = Struct.new(:tn, :size, :align, :shape, :why, :ints)   # ints: the integer argument registers it takes (AArch64), or nil
  LEAF_BYTES = { "b" => 1, "h" => 2, "w" => 4, "l" => 8, "s" => 4, "d" => 8 }.freeze

  def name_of(x) = x.is_a?(Ref) ? x.raw : x.to_s

  # The QBE type declarations of the module's abi-type forms, and the AbiInfo of each by name. The shapes are those of
  # scripts/pathb-qbe-emit.rb (declare_abi_type): the leaves of a struct, a memory class, an empty one, or an unsupported
  # one (its reason is kept; a use of it is refused).
  # The padding from FROM to TO of a class passed as System V does, the second half of an eightbyte that has a float in the first: it is
  # declared as a float, because bytes there would make the eightbyte INTEGER, not SSE.
  def sse_pad?(leaves, from, to)
    from % 8 == 4 && to == from + 4 && leaves.none? { |off, k| off / 8 == from / 8 && k != "s" && k != "d" }
  end

  def abi_types(forms)
    sysv = !ptr32 && !aarch64 && !win64
    abi = {}
    decls = []
    texts = {}
    forms.each do |f|
      next unless head(f) == "abi-type"

      name = name_of(f[1])
      # A name has one shape: a second, other one would give the values of the first type the wrong registers.
      text = f.flatten.map { |x| name_of(x) }.join(" ")
      raise QbeUnsupported, "abi-type #{name}: two shapes" if texts.key?(name) && texts[name] != text
      next if texts.key?(name)

      texts[name] = text
      size = int_lit(f[2])
      align = int_lit(f[3])
      tn = ":ty#{abi.size}"
      tn = ":__nfcxx_i128" if win64 && f[1].raw.delete('"') == "__nfcxx_i128"   # QBE returns it in %xmm0, as gcc does (its amd64/winabi.c)
      spec = f[4]
      # QBE has no type alignment past 16. A memory-class value (CUDA's long4_32a: 32 bytes, align 32; crossbeam's
      # CachePadded in mrustc's C: align 128) is passed as a pointer to the caller's copy, and this route only loads and
      # stores through it (no aligned vector access), so 16 is enough for it. The limit: a by-value parameter's address in
      # the callee is 16-aligned only (gcc realigns its copy); locals keep their alignment. Any other alignment past 16 is
      # refused for the module, as before.
      memory_big = [32, 64, 128].include?(align) && head(spec) == "memory"
      raise QbeUnsupported, "abi-type #{name}: alignment #{align}" unless [1, 2, 4, 8, 16].include?(align) || memory_big
      case head(spec)
      when "memory"
        decls << "type #{tn} = align #{[align, 16].min} { #{size} }"
        abi[name] = AbiInfo.new(tn, size, align, "memory", nil, 1)   # passed as a pointer to a copy: one integer register
      when "empty"
        abi[name] = AbiInfo.new(tn, size, align, "empty", nil, 0)
      when "unsupported"
        abi[name] = AbiInfo.new(tn, size, align, "unsupported", name_of(spec[1]).delete('"'))
      when "leaf"
        parts = []
        cur = 0
        leaves = []
        f.drop(4).each do |lf|
          raise QbeUnsupported, "abi-type #{name}: bad leaf" unless head(lf) == "leaf" && lf.length == 3

          if ptr32 && %w[l d s].include?(lf[2])
            # C's i386 layout puts a long long or a double on 4: it is spelled with words, low first (docs/il/i386.txt).
            leaves << [int_lit(lf[1]), "w"]
            leaves << [int_lit(lf[1]) + 4, "w"] unless lf[2] == "s"
          else
            leaves << [int_lit(lf[1]), lf[2]]
          end
        end
        leaves.each do |off, k|
          raise QbeUnsupported, "abi-type #{name}: leaf kind" unless k.is_a?(String) && LEAF_BYTES.key?(k)

          ks = LEAF_BYTES[k]
          raise QbeUnsupported, "abi-type #{name}: leaf at #{off} out of order" if off < cur
          raise QbeUnsupported, "abi-type #{name}: member at #{off} is not aligned" if off % ks != 0

          parts << (sysv && sse_pad?(leaves, cur, off) ? "s" : "b #{off - cur}") if off > cur
          parts << k
          cur = off + ks
        end
        # (a tail of half floats has a leaf with two bytes more: be/nfcxx_ir.c, ir_leaves_half)
        raise QbeUnsupported, "abi-type #{name}: leaves exceed the size" if cur > size && (cur > size + 2 || !%w[s d].include?(leaves.last[1]))

        talign = align
        if sysv && size == 16 && cur <= 8
          talign = 8 # the second eightbyte is padding: it has no class, and takes no register
        elsif size > cur
          parts << (sysv && sse_pad?(leaves, cur, size) ? "s" : "b #{size - cur}")
        end
        decls << "type #{tn} = align #{talign} { #{parts.join(", ")} }"
        # AArch64 (QBE's arm64 ABI): a homogeneous float aggregate of up to four members takes FP registers; any other that fits
        # in 16 bytes takes size/8 integer registers. A size that is not a multiple of 8 has no count (nil: a hidden-result use refuses it).
        floats = f.drop(4).all? { |lf| %w[s d].include?(lf[2]) } && f.length - 4 <= 4
        ints = floats ? 0 : (size % 8 == 0 ? size / 8 : nil)
        abi[name] = AbiInfo.new(tn, size, align, "leaves", nil, ints)
      else raise QbeUnsupported, "abi-type #{name}: unknown shape"
      end
    end
    [abi, decls]
  end

  # The data of the module's globals, then the functions. A global the emitter cannot model is left out, and a
  # reference to it raises QbeUnsupported where it is used.
  # The file names of the checks' reports: one NUL-terminated byte array for each (pathb-qbe-emit.rb's data).
  def ubfile_data(link)
    (link[:ubfiles] || {}).map do |file, i|
      "data $__nfcxx_ubf#{i} = { #{(file.bytes + [0]).map { |c| "b #{c}" }.join(", ")} }"
    end
  end

  # ---- general x86 inline assembly (be/nfcxx_ir.c's asm-block) ----------------------------------------------------------
  # The registers: each 64-bit name with its 32-, 16- and 8-bit names. r11 is the base of the operand block and rbp the
  # frame of the helper, so neither is an operand's register; the helper saves every callee-saved register it uses.
  ASM_REGS = {
    "rax" => %w[rax eax ax al], "rbx" => %w[rbx ebx bx bl], "rcx" => %w[rcx ecx cx cl], "rdx" => %w[rdx edx dx dl],
    "rsi" => %w[rsi esi si sil], "rdi" => %w[rdi edi di dil], "r8" => %w[r8 r8d r8w r8b], "r9" => %w[r9 r9d r9w r9b],
    "r10" => %w[r10 r10d r10w r10b], "r12" => %w[r12 r12d r12w r12b], "r13" => %w[r13 r13d r13w r13b],
    "r14" => %w[r14 r14d r14w r14b], "r15" => %w[r15 r15d r15w r15b]
  }.freeze
  ASM_FIXED = { "a" => "rax", "b" => "rbx", "c" => "rcx", "d" => "rdx", "S" => "rsi", "D" => "rdi" }.freeze
  ASM_POOL = %w[rax rcx rdx rsi rdi r8 r9 r10 r12 r13 r14 r15 rbx].freeze
  ASM_SAVED = %w[rbx r12 r13 r14 r15].freeze
  ASM_XMM = %w[xmm0 xmm1 xmm2 xmm3 xmm4 xmm5 xmm6 xmm7].freeze # caller-saved on SysV: the helper saves none

  # The helper for one general template: it reads each operand from the operand block (rdi, eight bytes an operand),
  # runs the template with the operands' registers, and writes the outputs back. ops are {kind:, code:, size:, arg:} in
  # gcc's order (kind: in, out, inout or mem; code: a register letter, a digit for a tied operand, or m). Returns
  # [symbol, assembly text]. Raises QbeUnsupported for a template or an operand outside this helper.
  # A tied operand's code: a single digit (/\A\d\z/).
  def self.tied_code?(code) = code.size == 1 && DIGITS.include?(code)

  ASM_FLAG_CONDS = %w[a ae b be c e z g ge l le o p s na nae nb nbe nc ne ng nge nl nle no np ns nz pe po].freeze
  ASM_NOREG = %w[imm sym msym].freeze
  ASM_UNIQUE = "\x01" # `%=` in a helper's text until the helper has its name
  ASM_HIGH = { "rax" => "ah", "rbx" => "bh", "rcx" => "ch", "rdx" => "dh" }.freeze # the names of the second byte (%h)

  # An x86 template with the text of the AT&T dialect: `{att|intel}` is its first alternative, as gcc has it without -masm=intel.
  # `%{`, `%|` and `%}` are the characters themselves.
  def self.asm_dialect(tpl)
    return tpl unless tpl.include?("{") || tpl.include?("|") || tpl.include?("}")

    out = +""
    alternative = nil # the number of the alternative inside braces
    i = 0
    while i < tpl.size
      c = tpl[i]
      if c == "%" && i + 1 < tpl.size
        out << (["{", "|", "}"].include?(tpl[i + 1]) ? tpl[i + 1] : tpl[i, 2]) if alternative.nil? || alternative.zero?
        i += 2
        next
      end
      if c == "{" && alternative.nil?
        alternative = 0
      elsif c == "|" && alternative
        alternative += 1
      elsif c == "}" && alternative
        alternative = nil
      elsif alternative.nil? || alternative.zero?
        out << c
      end
      i += 1
    end
    raise QbeUnsupported, "asm: an unterminated {" if alternative

    out
  end

  # An operand's text in the template: letter is the modifier (b w k q c P n a, or empty).
  def self.asm_operand_text(o, reg, letter)
    case o[:kind]
    when "imm"
      raise QbeUnsupported, "asm: modifier %#{letter} on an immediate" if letter == "a"

      return (letter == "c" || letter == "P" ? o[:imm].to_s : letter == "n" ? (-o[:imm]).to_s : "$#{o[:imm]}")
    when "sym"
      txt = o[:off].zero? ? o[:sym] : "#{o[:sym]}#{o[:off] > 0 ? "+" : ""}#{o[:off]}"
      return "#{txt}(%rip)" if letter == "a"
      return txt if letter == "c" || letter == "P"

      return "$#{txt}"
    when "msym"
      raise QbeUnsupported, "asm: modifier %#{letter} on a memory operand" if letter == "c" || letter == "P" || letter == "n"

      return "#{o[:sym]}(%rip)"
    when "flag"
      raise QbeUnsupported, "asm: a flag output named in the template"
    end
    return "(%#{reg})" if o[:code] == "m" || letter == "a"
    # (x and t: the 16- and 32-byte names)
    return letter == "t" || (letter.empty? && o[:size] == 32) ? "%y#{reg[1..]}" : "%#{reg}" if o[:code] == "x"
    raise QbeUnsupported, "asm: modifier %#{letter} on a general register" if letter == "x" || letter == "t"
    return "%#{ASM_HIGH.fetch(reg) { raise QbeUnsupported, "asm: no second byte of #{reg}" }}" if letter == "h"
    raise QbeUnsupported, "asm: modifier %#{letter} on a register" if letter == "c" || letter == "P" || letter == "n"

    size = { "b" => 1, "w" => 2, "k" => 4, "q" => 8 }.fetch(letter) { o[:size] }
    slot = { 8 => 0, 4 => 1, 2 => 2, 1 => 3 }.fetch(size) { raise QbeUnsupported, "asm: operand size #{size}" }
    "%#{ASM_REGS.fetch(reg)[slot]}"
  end

  # ---- the 32-bit (i386) helper of an asm template: the same contract as asm_block, with the 32-bit registers ----------------
  # The operand block is a pointer in %eax (regparm: Qbe.regparm3, the first argument) or at 4(%esp) (cdecl); each operand is a
  # 4-byte cell. %ebp holds the block while the template runs (so a template that names %ebp is refused), and the helper saves
  # %ebx, %esi, %edi and %ebp. The register of an operand is one of eax ecx edx ebx esi edi; an operand of one byte takes
  # one of the first four, which have a byte register.
  I386_REGS = {
    "eax" => %w[eax ax al], "ebx" => %w[ebx bx bl], "ecx" => %w[ecx cx cl], "edx" => %w[edx dx dl],
    "esi" => %w[esi si], "edi" => %w[edi di]
  }.freeze
  I386_FIXED = { "a" => "eax", "b" => "ebx", "c" => "ecx", "d" => "edx", "S" => "esi", "D" => "edi" }.freeze
  I386_POOL = %w[eax ecx edx ebx esi edi].freeze
  I386_BYTE_POOL = %w[eax ecx edx ebx].freeze
  I386_SAVED = %w[ebp ebx esi edi].freeze

  def self.asm_operand_text32(o, reg, letter)
    case o[:kind]
    when "imm"
      raise QbeUnsupported, "asm: modifier %#{letter} on an immediate" if letter == "a"

      return (letter == "c" || letter == "P" ? o[:imm].to_s : letter == "n" ? (-o[:imm]).to_s : "$#{o[:imm]}")
    when "sym"
      txt = o[:off].zero? ? o[:sym] : "#{o[:sym]}#{o[:off] > 0 ? "+" : ""}#{o[:off]}"
      return txt if letter == "c" || letter == "P" || letter == "a"

      return "$#{txt}"
    when "flag"
      raise QbeUnsupported, "asm: a flag output named in the template"
    end
    return "(%#{reg})" if o[:code] == "m" || letter == "a"
    raise QbeUnsupported, "asm: modifier %#{letter} on a register" if letter == "c" || letter == "P" || letter == "n"

    size = { "b" => 1, "w" => 2, "k" => 4 }.fetch(letter) { o[:size] }
    slot = { 4 => 0, 2 => 1, 1 => 2 }.fetch(size) { raise QbeUnsupported, "asm: operand size #{size}" }
    names = I386_REGS.fetch(reg)
    raise QbeUnsupported, "asm: no #{size * 8}-bit register #{reg}" if names[slot].nil?

    "%#{names[slot]}"
  end

  def self.asm_block32(hex, ops, clobbers = [], labels = [])
    tpl = asm_dialect([hex].pack("H*"))
    raise QbeUnsupported, "asm: a template that names %ebp" if tpl.include?("%ebp") || tpl.include?("%bp")
    regs = Array.new(ops.size)
    used = {}
    clob = {}
    clobbers.each do |c|
      r = { "ax" => "eax", "bx" => "ebx", "cx" => "ecx", "dx" => "edx", "si" => "esi", "di" => "edi" }.fetch(c, c)
      raise QbeUnsupported, "asm: clobber of #{c}" unless I386_REGS.key?(r)

      clob[r] = true
    end
    ops.each_with_index do |o, i|
      next unless (r = I386_FIXED[o[:code]])

      regs[i] = r
      used[r] = true
    end
    ops.each_with_index do |o, i|
      raise QbeUnsupported, "asm: an SSE operand on a 32-bit target" if o[:code] == "x"
      next if regs[i] || tied_code?(o[:code]) || ASM_NOREG.include?(o[:kind])

      byte = o[:size] == 1 || o[:kind] == "flag"
      free = (byte ? I386_BYTE_POOL : I386_POOL).reject { |r| used[r] || clob[r] }
      raise QbeUnsupported, "asm: more operands than registers" if free.empty?

      regs[i] = o[:kind] == "flag" ? free.last : free.first
      used[regs[i]] = true
    end
    ops.each_with_index do |o, i|
      next unless tied_code?(o[:code])

      src = o[:code].to_i
      raise QbeUnsupported, "asm: a tied operand names operand #{src}" if src >= ops.size || src == i
      raise QbeUnsupported, "asm: a tied operand names an operand with no register" if regs[src].nil?

      regs[i] = regs[src]
    end
    ops.each do |o|
      raise QbeUnsupported, "asm: flag condition #{o[:code]}" if o[:kind] == "flag" && !ASM_FLAG_CONDS.include?(o[:code])
    end
    nreal = ops.count { |o| o[:kind] != "gsel" }
    parts = []
    body = +""
    i = 0
    while i < tpl.size
      if tpl[i] != "%"
        body << tpl[i]
        i += 1
        next
      end
      if tpl[i + 1] == "%"
        body << "%"
        i += 2
        next
      end
      if tpl[i + 1] == "="
        body << ASM_UNIQUE
        i += 2
        next
      end
      j = i + 1
      letter = %w[b w k c P n a l].include?(tpl[j]) ? tpl[j] : ""
      j += letter.size
      j += 1 if letter == "c" && tpl[j] == "c"   # %cc0: a symbol without relocation text, as %c is here
      idx = nil
      if tpl[j] == "["
        close = j + 1
        close += 1 while close < tpl.size && tpl[close] != "]"
        raise QbeUnsupported, "asm template: an unterminated %[name]" if close >= tpl.size

        nm = tpl[j + 1...close]
        if letter == "l"
          idx = labels.index(nm)
          raise QbeUnsupported, "asm template: no label named #{nm}" if idx.nil? || nm.empty?

          idx += nreal
        else
          idx = ops.index { |o| o[:name] == nm }
          raise QbeUnsupported, "asm template: no operand named #{nm}" if idx.nil? || nm.empty?
        end

        k = close + 1
      else
        k = j
        k += 1 while k < tpl.size && DIGITS.include?(tpl[k])
        raise QbeUnsupported, "asm template: a % that is not an operand (#{tpl[i, 3].inspect})" if k == j

        idx = tpl[j...k].to_i
      end
      if letter == "l"
        raise QbeUnsupported, "asm template: label #{idx - nreal} of #{labels.size}" if idx < nreal || idx - nreal >= labels.size

        parts << body << [idx - nreal + 1]
        body = +""
        i = k
        next
      end
      raise QbeUnsupported, "asm template: operand #{idx} of #{nreal}" if idx >= nreal

      body << asm_operand_text32(ops[idx], regs[idx], letter)
      i = k
    end
    parts << body
    # %esp in the template is the caller's: the helper has saved four registers and has the return address (and in cdecl the block
    # argument is the caller's), 20 bytes on. An address (%esp) or N(%esp) is moved by that much; any other use of %esp is refused.
    parts = parts.map do |x|
      next x if x.is_a?(Array) || !x.include?("%esp")

      raise QbeUnsupported, "asm: %esp other than as an address base" if x.split("(%esp)").join.include?("%esp")

      adj = 4 * I386_SAVED.size + 4
      out = +""
      k = 0
      while k < x.size
        if x[k, 6] == "(%esp)"
          prev = out[-1]
          glue = !prev.nil? && (DIGITS.include?(prev) || prev == ")" || prev == "_" || prev == "." || (prev >= "a" && prev <= "z") || (prev >= "A" && prev <= "Z"))
          out << (glue ? "+" : "") << "#{adj}(%esp)"
          k += 6
        else
          out << x[k]
          k += 1
        end
      end
      out
    end
    flat = parts.map { |x| x.is_a?(Array) ? "<L#{x[0]}>" : x }.join
    digest = sha1_hex("32|#{regparm3}|#{hex}|#{ops.map { |o| [o[:kind], o[:code], o[:size]].join(",") }.join(";")}|#{clobbers.join(",")}|#{labels.join(",")}|#{flat}")[0, 12]
    sym = "__pathb_asm_#{digest}"
    body = parts.map { |x| x.is_a?(Array) ? ".L#{sym}_#{x[0]}" : x }.join
    lines = [".section .text.#{sym},\"axG\",@progbits,#{sym},comdat", ".weak #{sym}", ".type #{sym}, @function", "#{sym}:"]
    I386_SAVED.each { |r| lines << "\tpushl %#{r}" }
    # the block: in %eax with -mregparm=3, else the first argument, above the return address and the four saved registers
    lines << (regparm3 ? "\tmovl %eax, %ebp" : "\tmovl #{4 * I386_SAVED.size + 4}(%esp), %ebp")
    ops.each_with_index do |o, i|
      lines << "\tmovl #{4 * i}(%ebp), %#{regs[i]}" if %w[in inout mem].include?(o[:kind])
    end
    ops.each_with_index do |o, i|
      lines << "\tmovl $0, %#{regs[i]}" if o[:kind] == "gsel"
    end
    lines << body.chomp
    ops.each_with_index do |o, i|
      next unless o[:kind] == "flag"

      lines << "\tset#{o[:code]} %#{I386_REGS.fetch(regs[i])[2]}" << "\tmovzbl %#{I386_REGS.fetch(regs[i])[2]}, %#{regs[i]}"
    end
    lines << ".L#{sym}_exit:" unless labels.empty?
    ops.each_with_index do |o, i|
      next unless %w[out inout flag gsel].include?(o[:kind])

      lines << "\tmovl %#{regs[i]}, #{4 * i}(%ebp)"
    end
    lines.concat(I386_SAVED.reverse.map { |r| "\tpopl %#{r}" })
    lines << "\tret"
    gi = ops.index { |o| o[:kind] == "gsel" }
    labels.each_with_index do |_, li|
      lines << ".L#{sym}_#{li + 1}:" << "\tmovl $#{li + 1}, %#{regs[gi]}" << "\tjmp .L#{sym}_exit"
    end
    lines << ".size #{sym}, .-#{sym}"
    [sym, lines.join("\n") + "\n"]
  end

  # The csky form of asm_block32: a helper that takes the operand block in r0. Operands get r1-r3, r12, r13, then the
  # callee-saved r4-r11, which the helper keeps, as it keeps r15; the block pointer waits on the stack, so a template
  # may name r0.
  CSKY_ASM_POOL = %w[r1 r2 r3 r12 r13 r4 r5 r6 r7 r8 r9 r10 r11].freeze
  def self.asm_block_csky(hex, ops, clobbers = [], labels = [])
    tpl = [hex].pack("H*")
    clob = {}
    clobbers.each do |c|
      r = { "sp" => "r14", "lr" => "r15" }.fetch(c, c)
      raise QbeUnsupported, "asm: clobber of #{c}" unless r =~ /\Ar\d+\z/ && r != "r14"

      clob[r] = true
    end
    regs = Array.new(ops.size)
    used = {}
    # the operands with the fewest registers to choose from first
    ops.each_with_index.sort_by { |o, i| [{ "b" => 0, "a" => 1 }.fetch(o[:code], 2), i] }.each do |o, i|
      raise QbeUnsupported, "asm: a flag output on csky" if o[:kind] == "flag"
      next if tied_code?(o[:code]) || ASM_NOREG.include?(o[:kind])
      # (gsel: the label an asm goto took, which the helper returns as a number)
      # "a" is the low registers r0 to r7 (r0 holds the block), "b" is r1
      raise QbeUnsupported, "asm: constraint #{o[:code]} on csky" unless %w[mem gsel].include?(o[:kind]) || %w[r a b].include?(o[:code])

      pool = case o[:code]
             when "a" then CSKY_ASM_POOL.select { |r| r[1..].to_i < 8 }
             when "b" then ["r1"]
             else CSKY_ASM_POOL
             end
      regs[i] = pool.find { |r| !used[r] && !clob[r] }
      raise QbeUnsupported, "asm: more operands than registers" if regs[i].nil?

      used[regs[i]] = true
    end
    ops.each_with_index do |o, i|
      next unless tied_code?(o[:code])

      src = o[:code].to_i
      raise QbeUnsupported, "asm: a tied operand names an operand with no register" if src >= ops.size || regs[src].nil?

      regs[i] = regs[src]
    end
    nreal = ops.count { |o| o[:kind] != "gsel" }
    parts = []
    body = +""
    i = 0
    while i < tpl.size
      if tpl[i] != "%"
        body << tpl[i]
        i += 1
        next
      end
      if tpl[i + 1] == "%" || tpl[i + 1] == "="
        body << (tpl[i + 1] == "%" ? "%" : "0")
        i += 2
        next
      end
      label = tpl[i + 1] == "l"
      j = label ? i + 2 : i + 1
      if tpl[j] == "["
        close = tpl.index("]", j + 1)
        raise QbeUnsupported, "asm template: an unterminated %[name]" if close.nil?

        name = tpl[(j + 1)...close]
        idx = label ? labels.index(name)&.+(nreal) : ops.index { |o| o[:name] == name }
        k = close + 1
      else
        k = j
        k += 1 while k < tpl.size && DIGITS.include?(tpl[k])
        idx = k > j ? tpl[j...k].to_i : nil
      end
      if label
        raise QbeUnsupported, "asm template: a %l that names no label" if idx.nil? || idx < nreal || idx - nreal >= labels.size

        parts << body << (idx - nreal + 1)
        body = +""
        i = k
        next
      end
      raise QbeUnsupported, "asm template: a % that is not an operand (#{tpl[i, 3].inspect})" if idx.nil? || idx >= ops.size

      o = ops[idx]
      body << case o[:kind]
              when "imm" then o[:imm].to_s
              when "sym", "msym" then o[:off] && o[:off] != 0 ? "#{o[:sym]}+#{o[:off]}" : o[:sym].to_s
              when "mem" then "(#{regs[idx]}, 0)"
              else regs[idx]
              end
      i = k
    end
    parts << body
    saved = CSKY_ASM_POOL.select { |r| (used[r] || clob[r]) && r[1..].to_i.between?(4, 11) }
    saved += clob.keys.select { |r| r[1..].to_i.between?(4, 11) && !saved.include?(r) }
    saved << "r15"
    frame = 4 * (saved.size + 1)
    digest = sha1_hex("csky|#{hex}|#{ops.map { |o| [o[:kind], o[:code], o[:size], o[:sym], o[:off], o[:imm]].join(",") }.join(";")}|#{clobbers.join(",")}|#{labels.join(",")}")[0, 12]
    sym = "__pathb_asm_#{digest}"
    body = parts.map { |x| x.is_a?(Integer) ? ".L#{sym}_#{x}" : x }.join
    lines = [".section .text.#{sym},\"axG\",@progbits,#{sym},comdat", ".weak #{sym}", ".type #{sym}, @function", "#{sym}:",
             "\tsubi sp, sp, #{frame}"]
    saved.each_with_index { |r, n| lines << "\tst.w #{r}, (sp, #{4 * n})" }
    lines << "\tst.w r0, (sp, #{4 * saved.size})"
    ops.each_with_index do |o, n|
      lines << "\tld.w #{regs[n]}, (r0, #{4 * n})" if %w[in inout mem].include?(o[:kind])
    end
    gi = ops.index { |o| o[:kind] == "gsel" }
    lines << "\tmovi #{regs[gi]}, 0" if gi
    lines << body.chomp
    lines << ".L#{sym}_exit:" unless labels.empty?
    lines << "\tld.w r0, (sp, #{4 * saved.size})"
    ops.each_with_index do |o, n|
      lines << "\tst.w #{regs[n]}, (r0, #{4 * n})" if %w[out inout gsel].include?(o[:kind])
    end
    saved.each_with_index { |r, n| lines << "\tld.w #{r}, (sp, #{4 * n})" }
    lines << "\taddi sp, sp, #{frame}" << "\trts"
    labels.each_with_index do |_, n|
      lines << ".L#{sym}_#{n + 1}:" << "\tmovi #{regs[gi]}, #{n + 1}" << "\tjbr .L#{sym}_exit"
    end
    lines << ".size #{sym}, .-#{sym}"
    [sym, lines.join("\n") + "\n"]
  end

  RV32_ABI = %w[zero ra sp gp tp t0 t1 t2 s0 s1 a0 a1 a2 a3 a4 a5 a6 a7 s2 s3 s4 s5 s6 s7 s8 s9 s10 s11 t3 t4 t5 t6].freeze
  RV32_ASM_POOL = %w[t0 t1 t2 t3 t4 t5 t6 a1 a2 a3 a4 a5 a6 a7 a0 s1 s2 s3 s4 s5 s6 s7 s8 s9 s10 s11 s0].freeze
  RV32_SAVED = %w[s0 s1 s2 s3 s4 s5 s6 s7 s8 s9 s10 s11].freeze

  # The rv32 helper of an asm block: a0 has the operand block (a word each). The block's address is kept on the stack, so that
  # every register but ra, sp, gp and tp can hold an operand; after the template ra reads it back. An "x10"-style code is a
  # register variable's register (be/nfcxx_ir.c), "m" (and "A") an address in a register.
  def self.asm_block_rv32(hex, ops, clobbers = [], labels = [])
    tpl = [hex].pack("H*")
    abi = ->(c) { c =~ /\Ax(\d+)\z/ ? RV32_ABI[$1.to_i] : c }
    clob = {}
    clobbers.each do |c|
      r = abi.call(c)
      raise QbeUnsupported, "asm: clobber of #{r}" if %w[sp gp tp].include?(r)

      clob[r] = true unless r == "zero" || r == "ra" # (the helper saves ra itself)
    end
    regs = Array.new(ops.size)
    used = {}
    fixed = ops.map { |o| o[:code] =~ /\Ax\d+\z/ ? abi.call(o[:code]) : nil }
    fixed.each_with_index do |r, i|
      next if r.nil?
      raise QbeUnsupported, "asm: an operand in #{r}" if %w[zero ra sp gp tp].include?(r)

      regs[i] = r
      used[r] = true
    end
    ops.each_with_index do |o, i|
      raise QbeUnsupported, "asm: a flag output on rv32" if o[:kind] == "flag"
      next if regs[i] || tied_code?(o[:code]) || ASM_NOREG.include?(o[:kind])
      raise QbeUnsupported, "asm: constraint #{o[:code]} on rv32" unless %w[mem gsel].include?(o[:kind]) || o[:code] == "r"

      regs[i] = RV32_ASM_POOL.find { |r| !used[r] && !clob[r] }
      raise QbeUnsupported, "asm: more operands than registers" if regs[i].nil?

      used[regs[i]] = true
    end
    ops.each_with_index do |o, i|
      next unless tied_code?(o[:code])

      src = o[:code].to_i
      raise QbeUnsupported, "asm: a tied operand names an operand with no register" if src >= ops.size || regs[src].nil?

      regs[i] = regs[src]
    end
    nreal = ops.count { |o| o[:kind] != "gsel" }
    parts = []
    body = +""
    i = 0
    while i < tpl.size
      if tpl[i] != "%"
        body << tpl[i]
        i += 1
        next
      end
      if tpl[i + 1] == "%" || tpl[i + 1] == "="
        body << (tpl[i + 1] == "%" ? "%" : ASM_UNIQUE)
        i += 2
        next
      end
      mod = %w[l z i c n].include?(tpl[i + 1]) ? tpl[i + 1] : nil
      j = mod ? i + 2 : i + 1
      if tpl[j] == "["
        close = tpl.index("]", j + 1)
        raise QbeUnsupported, "asm template: an unterminated %[name]" if close.nil?

        name = tpl[(j + 1)...close]
        idx = mod == "l" ? labels.index(name)&.+(nreal) : ops.index { |o| o[:name] == name }
        k = close + 1
      else
        k = j
        k += 1 while k < tpl.size && DIGITS.include?(tpl[k])
        idx = k > j ? tpl[j...k].to_i : nil
      end
      if mod == "l"
        raise QbeUnsupported, "asm template: a %l that names no label" if idx.nil? || idx < nreal || idx - nreal >= labels.size

        parts << body << (idx - nreal + 1)
        body = +""
        i = k
        next
      end
      raise QbeUnsupported, "asm template: a % that is not an operand (#{tpl[i, 3].inspect})" if idx.nil? || idx >= ops.size

      o = ops[idx]
      imm = o[:kind] == "imm"
      body << case mod
              when "i" then imm ? "i" : ""
              when "c", "n"
                raise QbeUnsupported, "asm template: %#{mod} of an operand that is not an immediate" unless imm

                (mod == "n" ? -o[:imm] : o[:imm]).to_s
              else
                case o[:kind]
                when "imm" then mod == "z" && o[:imm] == 0 ? "zero" : o[:imm].to_s
                when "sym", "msym" then o[:off] && o[:off] != 0 ? "#{o[:sym]}+#{o[:off]}" : o[:sym].to_s
                when "mem" then "0(#{regs[idx]})"
                else regs[idx]
                end
              end
      i = k
    end
    parts << body
    saved = ["ra"] + RV32_SAVED.select { |r| used[r] || clob[r] }
    slot = 4 * saved.size # the operand block's address
    frame = (slot + 4 + 15) / 16 * 16
    digest = sha1_hex("rv32|#{hex}|#{ops.map { |o| [o[:kind], o[:code], o[:size], o[:sym], o[:off], o[:imm]].join(",") }.join(";")}|#{clobbers.join(",")}|#{labels.join(",")}")[0, 12]
    sym = "__pathb_asm_#{digest}"
    body = parts.map { |x| x.is_a?(Integer) ? ".L#{sym}_#{x}" : x }.join
    lines = [".section .text.#{sym},\"axG\",@progbits,#{sym},comdat", ".weak #{sym}", ".type #{sym}, @function", "#{sym}:",
             "\taddi sp, sp, -#{frame}"]
    saved.each_with_index { |r, n| lines << "\tsw #{r}, #{4 * n}(sp)" }
    lines << "\tsw a0, #{slot}(sp)"
    loads = ops.each_index.select { |n| %w[in inout mem].include?(ops[n][:kind]) }
    # (a0 last: it is the base of the others)
    loads.sort_by { |n| regs[n] == "a0" ? 1 : 0 }.each { |n| lines << "\tlw #{regs[n]}, #{4 * n}(a0)" }
    gi = ops.index { |o| o[:kind] == "gsel" }
    lines << "\tli #{regs[gi]}, 0" if gi
    lines << body.chomp
    lines << ".L#{sym}_exit:" unless labels.empty?
    lines << "\tlw ra, #{slot}(sp)"
    ops.each_with_index do |o, n|
      lines << "\tsw #{regs[n]}, #{4 * n}(ra)" if %w[out inout gsel].include?(o[:kind])
    end
    saved.each_with_index { |r, n| lines << "\tlw #{r}, #{4 * n}(sp)" }
    lines << "\taddi sp, sp, #{frame}" << "\tret"
    labels.each_with_index do |_, n|
      lines << ".L#{sym}_#{n + 1}:" << "\tli #{regs[gi]}, #{n + 1}" << "\tj .L#{sym}_exit"
    end
    lines << ".size #{sym}, .-#{sym}"
    [sym, lines.join("\n") + "\n"]
  end

  # A code may also be a register's own name (r8, xmm3, ymm3: Rust's operands name them), or Q, one of the four registers
  # that have a name for their second byte. An operand of 16 or 32 bytes is a vector, in a register of code x, and the block
  # has its address.
  def self.asm_block(hex, ops, clobbers = [], labels = [], section = nil)
    tpl = asm_dialect([hex].pack("H*"))
    codes = ops.map { |o| o[:code] }
    regs = Array.new(ops.size)
    used = {}
    clob = {}
    clobbers.each do |c|
      r = c == "ax" ? "rax" : c == "bx" ? "rbx" : c == "cx" ? "rcx" : c == "dx" ? "rdx" : c == "si" ? "rsi" : c == "di" ? "rdi" : c
      raise QbeUnsupported, "asm: clobber of #{c}" unless r == "r11" || ASM_REGS.key?(r)

      clob[r] = true
    end
    ops.each_with_index do |o, i|
      if o[:code].start_with?("xmm", "ymm")
        regs[i] = "x#{o[:code][1..]}"
        o[:code] = "x"
      end
      raise QbeUnsupported, "asm: an operand of #{o[:size]} bytes in a register of code #{o[:code]}" if o[:size] > 8 && (o[:code] != "x" || ![16, 32].include?(o[:size]))
      next unless (r = ASM_FIXED[o[:code]] || (ASM_REGS.key?(o[:code]) ? o[:code] : nil))

      regs[i] = r
      used[r] = true
    end
    xfree = ASM_XMM.reject { |x| regs.include?(x) }
    ops.each_with_index do |o, i|
      next unless o[:code] == "x" && regs[i].nil?

      raise QbeUnsupported, "asm: more SSE operands than registers" if xfree.empty?

      regs[i] = xfree.shift
    end
    free = ASM_POOL.reject { |r| used[r] || clob[r] }
    ops.each_with_index do |o, i|
      next unless o[:code] == "Q"

      regs[i] = free.find { |r| ASM_HIGH.key?(r) }
      raise QbeUnsupported, "asm: more operands than registers" if regs[i].nil?

      free.delete(regs[i])
    end
    ops.each_with_index do |o, i|
      next if regs[i] || tied_code?(o[:code]) || ASM_NOREG.include?(o[:kind])
      raise QbeUnsupported, "asm: more operands than registers" if free.empty?

      regs[i] = o[:kind] == "flag" ? free.pop : free.shift
    end
    ops.each_with_index do |o, i|
      next unless tied_code?(o[:code])

      src = o[:code].to_i
      raise QbeUnsupported, "asm: a tied operand names operand #{src}" if src >= ops.size || src == i
      raise QbeUnsupported, "asm: a tied operand names an operand with no register" if regs[src].nil?

      regs[i] = regs[src]
    end
    ops.each do |o|
      raise QbeUnsupported, "asm: flag condition #{o[:code]}" if o[:kind] == "flag" && !ASM_FLAG_CONDS.include?(o[:code])
    end
    # asm goto: the last operand (gsel) is the cell for the number of the label left by; it is not numbered in the template.
    nreal = ops.count { |o| o[:kind] != "gsel" }
    parts = []
    body = +""
    i = 0
    while i < tpl.size
      if tpl[i] != "%"
        body << tpl[i]
        i += 1
        next
      end
      if tpl[i + 1] == "%"
        body << "%"
        i += 2
        next
      end
      if tpl[i + 1] == "="
        body << ASM_UNIQUE
        i += 2
        next
      end
      # %[MODIFIER](DIGITS | [NAME]) at i
      j = i + 1
      letter = %w[b h w k q c P n a l x t].include?(tpl[j]) ? tpl[j] : ""
      j += letter.size
      j += 1 if letter == "c" && tpl[j] == "c"
      idx = nil
      if tpl[j] == "["
        close = j + 1
        close += 1 while close < tpl.size && tpl[close] != "]"
        raise QbeUnsupported, "asm template: an unterminated %[name]" if close >= tpl.size

        nm = tpl[j + 1...close]
        if letter == "l"
          idx = labels.index(nm)
          raise QbeUnsupported, "asm template: no label named #{nm}" if idx.nil? || nm.empty?

          idx += nreal
        else
          idx = ops.index { |o| o[:name] == nm }
          raise QbeUnsupported, "asm template: no operand named #{nm}" if idx.nil? || nm.empty?
        end

        k = close + 1
      else
        k = j
        k += 1 while k < tpl.size && DIGITS.include?(tpl[k])
        raise QbeUnsupported, "asm template: a % that is not an operand (#{tpl[i, 3].inspect})" if k == j

        idx = tpl[j...k].to_i
      end
      if letter == "l"
        raise QbeUnsupported, "asm template: label #{idx - nreal} of #{labels.size}" if idx < nreal || idx - nreal >= labels.size

        parts << body << [idx - nreal + 1]
        body = +""
        i = k
        next
      end
      raise QbeUnsupported, "asm template: operand #{idx} of #{nreal}" if idx >= nreal

      body << asm_operand_text(ops[idx], regs[idx], letter)
      i = k
    end
    parts << body
    flat = parts.map { |x| x.is_a?(Array) ? "<L#{x[0]}>" : x }.join
    digest = sha1_hex("#{hex}|#{ops.each_with_index.map { |o, k| [o[:kind], codes[k], o[:size]].join(",") }.join(";")}|#{clobbers.join(",")}|#{labels.join(",")}|#{flat}|#{section}")[0, 12]
    sym = "__pathb_asm_#{digest}"
    body = parts.map { |x| x.is_a?(Array) ? ".L#{sym}_#{x[0]}" : x }.join
    # Windows x64 (PE): a COMDAT section, no symbol type or size; the block is in %rcx, %rsi and %rdi are the caller's too, and a
    # call in the template has its 32 bytes of shadow space. (%xmm6-%xmm15 are: QBE saves them in the function that calls this one.)
    win = Qbe.win64
    saved = win ? ASM_SAVED + %w[rsi rdi] : ASM_SAVED
    slot = "-#{8 * saved.size + 8}(%rbp)"
    lines = if win
              [".section #{section || ".text"}$#{sym},\"xr\"", ".linkonce discard", ".globl #{sym}", "#{sym}:"]
            else
              [section ? ".section #{section},\"ax\",@progbits" : ".text", ".weak #{sym}", ".type #{sym}, @function", "#{sym}:"]
            end
    lines << "\tpushq %rbp" << "\tmovq %rsp, %rbp"
    saved.each { |r| lines << "\tpushq %#{r}" }
    # 6 pushes (8 on Windows) and the return address leave %rsp 8 mod 16: 24 more bytes make it 16-aligned for a call in the template.
    lines << "\tsubq $#{win ? 56 : 24}, %rsp" << "\tmovq #{win ? "%rcx" : "%rdi"}, #{slot}" << "\tmovq #{slot}, %r11"
    # A vector is read and written through its address, for which %r11 leaves the block and comes back.
    vector = lambda do |i, store|
      name = ops[i][:size] == 32 ? "%y#{regs[i][1..]}" : "%#{regs[i]}"
      move = ops[i][:size] == 32 ? "vmovups" : "movups"
      ["\tmovq #{8 * i}(%r11), %r11", store ? "\t#{move} #{name}, (%r11)" : "\t#{move} (%r11), #{name}", "\tmovq #{slot}, %r11"]
    end
    ops.each_with_index do |o, i|
      if o[:size] > 8 && %w[in inout].include?(o[:kind])
        lines.concat(vector.call(i, false))
      elsif o[:size] > 8 && o[:kind] == "out"
        next
      elsif %w[in inout mem].include?(o[:kind])
        lines << (o[:code] == "x" ? "\t#{o[:size] == 4 ? "movss" : "movsd"} #{8 * i}(%r11), %#{regs[i]}" : "\tmovq #{8 * i}(%r11), %#{regs[i]}")
      end
    end
    ops.each_with_index do |o, i|
      lines << "\tmovl $0, %#{ASM_REGS.fetch(regs[i])[1]}" if o[:kind] == "gsel"
    end
    lines << body.chomp
    ops.each_with_index do |o, i|
      next unless o[:kind] == "flag"

      lines << "\tset#{o[:code]} %#{ASM_REGS.fetch(regs[i])[3]}" << "\tmovzbl %#{ASM_REGS.fetch(regs[i])[3]}, %#{ASM_REGS.fetch(regs[i])[1]}"
    end
    lines << ".L#{sym}_exit:" unless labels.empty?
    lines << "\tmovq #{slot}, %r11"
    ops.each_with_index do |o, i|
      next unless %w[out inout flag gsel].include?(o[:kind])

      next lines.concat(vector.call(i, true)) if o[:size] > 8

      lines << (o[:code] == "x" ? "\t#{o[:size] == 4 ? "movss" : "movsd"} %#{regs[i]}, #{8 * i}(%r11)" : "\tmovq %#{regs[i]}, #{8 * i}(%r11)")
    end
    lines << "\tleaq -#{8 * saved.size}(%rbp), %rsp"
    lines.concat(saved.reverse.map { |r| "\tpopq %#{r}" })
    lines << "\tpopq %rbp" << "\tret"
    gi = ops.index { |o| o[:kind] == "gsel" }
    labels.each_with_index do |_, li|
      lines << ".L#{sym}_#{li + 1}:" << "\tmovl $#{li + 1}, %#{ASM_REGS.fetch(regs[gi])[1]}" << "\tjmp .L#{sym}_exit"
    end
    lines << ".size #{sym}, .-#{sym}" unless win
    [sym, lines.join("\n") + "\n"]
  end

  # The helpers of a module, as marker lines the driver turns into assembly (scripts/pathb-ssa-build's marker_asm).
  def self.asm_text_markers(link)
    (link[:asm_texts] || {}).values.map { |text| "# pathb-text #{[text].pack("m0")}" }.join("\n")
  end

  def module_il(forms)
    ctx = module_context(forms)
    Qbe.hidden_thunks = {}
    emitted = forms.select { |f| head(f) == "ssa-function" }.map { |f| Fn.new(f, ctx[:refs], ctx[:abi], ctx[:link], ctx[:facts][f[1].raw]).emit }
    helpers = emitted.flat_map(&:asm_helpers).uniq.map { |h| "# pathb-asm #{h}" }
    # the thunks of the hidden-result calls (AArch64), assembled by scripts/pathb-ssa-build
    hidden_thunk_lines = (Qbe.hidden_thunks || {}).keys.map do |kind, sym, n|
      kind == "direct" ? "# pathb-hidden-thunk #{sym} #{n}" : "# pathb-hidden-ind #{n}"
    end
    (ctx[:data] + helpers + emitted.map { |fn| (fn.dbg_file ? "dbgfile #{fn.dbg_file.inspect}\n\n" : "") + fn.lines.join("\n") } + ubfile_data(ctx[:link]) + hidden_thunk_lines + [Qbe.asm_text_markers(ctx[:link])]).join("\n\n") + "\n"
  end

  # The part of a module that every function shares: the data of its globals and the references a function may make
  # to them. Built once, so a driver that emits function by function does not redo the globals for each function.
  # A volatile load is one of tools/pathb-cg's volatile loads, which no pass merges, moves or removes. A
  # volatile store is a call of a helper, one function per store operation (a call is kept in order and not removed), and so
  # is a volatile load of more than a word on a 32-bit target, where QBE takes the two halves apart.
  VOLATILE_LOADS = {
    "loadub" => "vloadub", "loadsb" => "vloadsb", "loadsh" => "vloadsh", "loaduh" => "vloaduh", "loadw" => "vloadsw",
    "loadsw" => "vloadsw", "loaduw" => "vloaduw", "loadl" => "vload", "loads" => "vload", "loadd" => "vload"
  }.freeze
  VOLATILE_STORES = %w[storeb storeh storew storel stores stored].freeze

  def volatile_load_call?(op_name) = ptr32 && VOLATILE_LOADS[op_name] == "vload"

  # The type without its const and volatile qualifiers: they are access properties, not part of the value's class.
  # _Float32x (ISO/IEC TS 18661-3) is an IEEE binary64 type: on x86-64 it is double, so it is emitted as one.
  def unqual(t)
    t = t[1] while head(t) == "const"
    return unqual(t[1]) if head(t) == "volatile"
    base = t.is_a?(Array) && t.length == 1 ? t[0] : t
    base == "_Float32x" ? "double" : t
  end

  def volatile_name(kind, op_name) = "__pathb_v#{kind}_#{op_name}"

  # The class of the value a store writes, for its volatile helper.
  def store_class(op_name)
    { "storel" => "l", "stores" => "s", "stored" => "d" }.fetch(op_name, "w")
  end

  # The helpers' text, emitted once in a module that has a volatile access: those of the operations the module uses.
  # (All of them would put SSE loads of float and double into every unit, which -mno-sse refuses.)
  def volatile_helpers(used)
    loads = VOLATILE_LOADS.keys.select { |op_name| used.key?("ld " + op_name) && (csky || rv32 || op_name == "loadl") }.flat_map do |op_name|
      cls = { "loads" => "s", "loadd" => "d" }.fetch(op_name, "l")
      ["function #{cls} $#{volatile_name("ld", op_name)}(#{kp} %p) {", "@start", "\t%v =#{cls} #{op_name} %p",
       "\tret %v", "}", ""]
    end
    stores = VOLATILE_STORES.select { |op_name| used.key?("st " + op_name) && !(ptr32 && !csky && !rv32 && %w[stores stored].include?(op_name)) }.flat_map do |op_name|
      cls = store_class(op_name)
      ["function $#{volatile_name("st", op_name)}(#{kp} %p, #{cls} %v) {", "@start", "\t#{op_name} %v, %p", "\tret", "}", ""]
    end
    (loads + stores).join("\n")
  end

  # What the emitter and the nothrow analysis ask of a whole function, from one walk of its form (scan_form): callees: the
  # quoted names its direct calls name; indirect: it calls through a pointer; asm_operands: the operands of its largest asm-block;
  # exception_tables: a form that writes one; lifetimes: a (life-start); thread_locals: the module has a thread-local object.
  FnFacts = Struct.new(:callees, :indirect, :asm_operands, :exception_tables, :lifetimes, :thread_locals)

  # What a module's functions share that depends on their forms: the operations of its volatile accesses, as "ld loadl" /
  # "st storew" (those that call helpers), whether it has one (or a volatile type), the functions it takes the address of and the
  # pointer constants that need a cell (module_context). funcs: the functions that need none.
  ModuleFacts = Struct.new(:volatile_ops, :volatile, :cells, :wides, :funcs)

  # The heads that scan_form looks at, numbered.
  SCAN_HEAD = { "call" => 1, "const" => 2, "i2p" => 3, "load.v" => 4, "store.v" => 5, "volatile" => 6, "asm-block" => 7,
                "life-start" => 8, "eh-unwind" => 9, "eh-noexcept" => 9, "eh-spec" => 9, "eh-spec-pad" => 9, "eh-types" => 9 }.freeze

  # Adds what the form x says to fn (nil: not a function) and mod (nil: one function alone).
  def scan_form(x, fn, mod)
    direct = false
    kind = x[0].is_a?(String) ? SCAN_HEAD[x[0]] : nil
    if kind
      case kind
      when 1
        f = x[2]
        direct = f.is_a?(Ref) && f.sigil == "&"
        if fn
          direct ? fn.callees[f.raw] = true : fn.indirect = true
        end
      when 2
        # (a `(const (ptr T))` with no value is a qualified type, not a constant)
        if mod&.wides && head(x[1]) == "ptr" && x[2].is_a?(String)
          wide_pointer(x[2], x[1], mod.wides)
          scan_form(x[1], nil, mod) if x[1].is_a?(Array)   # (its type may be a volatile one)
          return
        end
      when 3
        if mod&.wides && head(x[2]) == "const" && x[2][2].is_a?(String)
          wide_pointer(x[2][2], x[1], mod.wides)
          scan_form(x[1], nil, mod) if x[1].is_a?(Array)   # (its type may be a volatile one)
          return
        end
      when 4, 5
        if mod
          mod.volatile = true
          begin
            op_name = kind == 4 ? load_op(x[1]) : store_op(x[1])
            mod.volatile_ops[kind == 4 ? "ld " + op_name : "st " + op_name] = true if kind == 5 || volatile_load_call?(op_name)
          rescue QbeUnsupported
            nil # the function that has it is refused when it is emitted
          end
        end
      when 6 then mod.volatile = true if mod
      when 7 then fn.asm_operands = [x[2..].count { |o| head(o) == "opnd" }, 1, fn.asm_operands].max if fn
      when 8 then fn.lifetimes = true if fn
      when 9 then fn.exception_tables = true if fn
      end
    end
    k = 0
    n = x.size
    while k < n
      y = x[k]
      if y.is_a?(Array)
        scan_form(y, fn, mod)
      elsif y.is_a?(Ref) && y.sigil == "&" && mod&.cells && !(direct && k == 2)
        # a function's address as a value (not a direct call, which goes through the PLT)
        sym = symbol(y.raw)
        mod.cells[sym] = true unless no_pie || mod.funcs.key?(sym)
      end
      k += 1
    end
  end

  # A pointer constant that does not fit in a 32-bit displacement: QBE propagates it through copies and phis into the
  # displacement of the access that uses it, unchecked (Fn#wide_pointer_cell). It is loaded from a cell instead.
  def wide_pointer(text, t, wides)
    k = wrap_lit(int_lit(text), t)
    wides[k] = "pathb_wide#{wides.size}" unless ptr32 || (k >= -2**31 && k < 2**31) || wides.key?(k)
  end

  # The facts of each function of the module (by its quoted name), and the module's.
  def scan_functions(forms)
    # The functions this module defines, and the external functions it takes the address of as a value: each of those gets one
    # pointer cell, defined once by module_context.
    funcs = {}   # a Hash (symbol => true): every & reference looks it up, and a list was searched linearly
    # With -fPIC only a static function (local to the object file) is addressed by its symbol: any other function is exported, so a
    # PC-relative reference to it is one to a preemptible symbol, which a shared object does not allow. Its address is read from a cell.
    forms.each do |f|
      next unless head(f) == "ssa-function"
      next if pic && f.none? { |x| x.is_a?(Array) && head(x) == "static" && x.length == 1 }

      funcs[symbol(f[1].raw)] = true
    end
    mod = ModuleFacts.new({}, false, {}, {}, funcs)
    other = ModuleFacts.new(mod.volatile_ops, false, nil, nil, nil)
    facts = {}
    forms.each do |f|
      if head(f) == "ssa-function"
        scan_form(f, facts[f[1].raw] = FnFacts.new({}, false, 0, false, false, false), mod)
      elsif f.is_a?(Array)
        scan_form(f, nil, other)
      end
    end
    mod.volatile = true if other.volatile
    [facts, mod]
  end

  # A global on its own, for the driver: raises QbeUnsupported when the emitter refuses it.
  def check_global(g)
    self.sp_objects = []
    self.asan_objects = []
    line = global_data(g, { g[1].raw => g }, {})
    # The data of a global that names no other one is the same in the module: module_context need not make it again.
    return unless line.is_a?(String) && !asan && !safe

    init = g.find { |x| head(x) == "init" }
    (@checked_data ||= {})[g[1].raw] = [g, line] if init.none? { |x| head(x) == "addr" || head(x) == "bytes" }
  end

  # --safe: the signature hash of a function or of a call through a pointer (pathb-qbe-emit.rb's sp_sig): the return class
  # and the parameter classes up to a "...", with an aggregate's ABI type replaced by its size and alignment, then FNV-1a.
  def sp_sig(abi, rcls, classes)
    canon = lambda do |c|
      next "w" if %w[sb ub sh uh].include?(c)   # (param_cls)
      next c unless c.start_with?(":")

      a = abi.values.find { |t| t.tn == c }
      a.nil? ? c : "a#{a.size}.#{a.align}"
    end
    text = canon.call(rcls) + "("
    classes.each do |c|
      text += canon.call(c) + ","
      break if c == "..."
    end
    h = 0x811c9dc5
    text.each_byte { |b| h = ((h ^ b) * 0x01000193) & 0xffffffff }
    h
  end

  # --safe: the return class and the parameter classes of a defined function (the header's rules, without emitting it).
  def sp_entry_sig(form, abi)
    ret = form.find { |x| head(x) == "ret" }
    params = form.find { |x| head(x) == "params" }.drop(1)
    sret = params.find { |p| head(p) == "sret" }
    classes = []
    params.each do |p|
      case head(p)
      when "param"
        if head(p[3]) == "byval"
          info = abi[name_of(p[3][1][1])]
          raise QbeUnsupported, "by-value aggregate has no abi-type" if info.nil?

          classes << info.tn unless info.shape == "empty"
        else
          classes << cls(p[3])
        end
      when "ellipsis" then classes << "..."
      end
    end
    rcls = if sret
             info = abi[name_of(sret[2][1])]
             raise QbeUnsupported, "returned aggregate has no abi-type" if info.nil?

             info.shape == "empty" ? "" : info.tn
           elsif ret[1] == "void"
             ""
           else
             cls(ret[1])
           end
    [rcls, classes]
  end

  # The exception tables' nothrow analysis (as gcc's): the callees whose calls need no call site entry (QBE's
  # ehnothrow). A function the module defines lets no exception out when it is noexcept (an exception that would leave it
  # calls std::terminate), or when the definition is the one every call reaches (static, an inline or template instance,
  # or an exported function outside a shared object: not __attribute__((weak)), not preemptible with -fPIC), has no
  # dynamic exception specification, and makes only direct calls of such functions or of PathbNothrow::EXTERN (libc's
  # nothrow routines). Computed as the least set of the functions that can throw, through their callers.
  def nothrow_callees(forms, facts)
    defs = {}
    direct = {}   # its callees (FnFacts)
    forms.each do |f|
      next unless head(f) == "ssa-function"

      name = f[1].raw.delete('"')
      defs[name] = f
      direct[name] = facts[f[1].raw]
    end
    callers = Hash.new { |h, k| h[k] = [] }
    bad = {}
    work = []
    defs.each do |name, f|
      attrs = f.drop(2).select { |p| p.is_a?(Array) }
      next if attrs.any? { |p| head(p) == "eh-noexcept" }

      fixed = attrs.any? { |p| head(p) == "static" } || attrs.any? { |p| head(p) == "weak" && p.length == 1 } ||
              !(pic || attrs.any? { |p| head(p) == "weak" })
      risky = !fixed || attrs.any? { |p| head(p) == "eh-spec" }
      callees = {}
      unless risky
        risky = direct[name].indirect
        direct[name].callees.each_key { |raw| callees[raw.delete('"')] = true }
      end
      callees.each_key do |c|
        if defs.key?(c)
          callers[c] << name
        elsif !PathbNothrow.extern?(c) && !extern_nothrow.key?(c)
          risky = true
        end
      end
      next unless risky

      bad[name] = true
      work << name
    end
    until work.empty?
      callers[work.pop].each do |name|
        next if bad[name]

        bad[name] = true
        work << name
      end
    end
    out = {}
    defs.each_key { |n| out[symbol(n)] = true unless bad[n] }
    PathbNothrow::EXTERN.each { |n| out[n] = true }
    extern_nothrow.each_key { |n| out[symbol(n)] = true unless defs.key?(n) }
    out
  end

  # What nothrow_callees reads of each function the module defines, for the analysis of a module that is compiled in parts
  # (scripts/pathb-lto.rb, nothrow_exchange): [name, risky, callees]. risky: an exception may leave it whatever it calls
  # (not the definition every call reaches, a dynamic exception specification, an indirect call). A noexcept function has
  # no callees here: nothing leaves it.
  def nothrow_facts(forms)
    out = []
    forms.each do |f|
      next unless head(f) == "ssa-function"

      name = f[1].raw.delete('"')
      attrs = f.drop(2).select { |p| p.is_a?(Array) }
      if attrs.any? { |p| head(p) == "eh-noexcept" }
        out << [name, false, []]
        next
      end
      fixed = attrs.any? { |p| head(p) == "static" } || attrs.any? { |p| head(p) == "weak" && p.length == 1 } ||
              !(pic || attrs.any? { |p| head(p) == "weak" })
      risky = !fixed || attrs.any? { |p| head(p) == "eh-spec" }
      callees = {}
      unless risky
        walk = lambda do |x|
          next unless x.is_a?(Array)
          if head(x) == "call"
            if x[2].is_a?(Ref) && x[2].sigil == "&"
              callees[x[2].raw.delete('"')] = true
            else
              risky = true
            end
          end
          x.each { |y| walk.call(y) }
        end
        walk.call(f)
      end
      out << [name, risky, risky ? [] : callees.keys]
    end
    out
  end

  # scan: scan_functions of forms, when the caller has it already
  def module_context(forms, scan = nil)
    facts, mod = scan || scan_functions(forms)
    self.nothrow = nothrow_callees(forms, facts)
    gs = forms.select { |g| head(g) == "global" }
    self.module_has_data = forms.any? { |f| %w[global data].include?(head(f)) }
    self.sp_objects = []
    self.asan_objects = []
    by_name = gs.to_h { |g| [g[1].raw, g] }
    state = {}
    abi, type_decls = abi_types(forms)
    # --safe: every defined function, with its signature, for the checks of calls through pointers (pathb-qbe-emit.rb's
    # mod.sp_funcs; a long double function's name starts with __nfcxx_ldr_ and is not registered).
    self.sp_funcs = !safe ? [] : forms.select { |f| head(f) == "ssa-function" && !f[1].raw.delete('"').start_with?("__nfcxx_ldr_") }
                                      .filter_map do |f|
                                        # A function the emitter refuses is not emitted, so it needs no table row.
                                        [symbol(f[1].raw), sp_sig(abi, *sp_entry_sig(f, abi))]
                                      rescue QbeUnsupported
                                        nil
                                      end
    # The bytes of string literals: a top-level (data NAME TYPE (string ...)) form, copied into an array by a
    # (bytes OFF N @"NAME") initializer item. A string the emitter cannot express is left out, so a reference to it
    # is refused where it is used.
    strs = forms.select { |f| head(f) == "data" }
    string_decls = strs.filter_map do |d|
      by_name[d[1].raw] = d
      bytes, decl = string_data(d)
      state[[:bytes, d[1].raw]] = bytes
      state[d[1].raw] = decl
      decl
    rescue QbeUnsupported
      nil
    end
    global_decls = gs.filter_map do |g|
      d = global_data(g, by_name, state)
      d if d.is_a?(String)
    end
    data = type_decls + string_decls + global_decls
    data << volatile_helpers(mod.volatile_ops) if mod.volatile
    data.concat(sp_constructor) if Qbe.safe && !(Qbe.sp_objects.empty? && Qbe.sp_funcs.empty?)
    data.concat(asan_constructor) if Qbe.asan && !Qbe.asan_objects.empty?
    # What a function may reference: an emitted global, or an extern one (its symbol is linked in).
    flags = gs.to_h { |g| [g[1].raw, global_flags(g)] }
    refs = {} # (a loop: Hash#to_h in the script world's mruby ignores its block)
    flags.each do |name, f|
      next unless state[name].is_a?(String) || state[name] == :extern

      refs[name] = { thread: f.include?("thread"), weak: f.include?("weak"), extern: f.include?("extern"), static: f.include?("static") }
    end
    strs.each do |d|
      name = d[1].raw
      refs[name] = { thread: false, weak: false, extern: false, static: true } if state[name].is_a?(String)
    end
    thread_locals = refs.any? { |_, info| info[:thread] }
    facts.each_value { |f| f.thread_locals = thread_locals }
    unless ptr32   # 32-bit: no cells, a direct reference
      mod.cells.each_key { |sym| data << "data $pathb_got.#{sym} = align 8 { l $#{sym} }" }
    end
    mod.wides.each { |k, name| data << "data $#{name} = align 8 { l #{k} }" }
    { data: data, refs: refs, abi: abi, facts: facts, link: { funcs: mod.funcs, cells: mod.cells.keys, wides: mod.wides, ubfiles: {} } }
  end

  # --safe: the table of the module's globals and strings, and the constructor that registers them (pathb-qbe-emit.rb's
  # sp_globals_ctor, at priority 101 as the emitter does). The module's function table is slice 4.
  def sp_constructor
    out = []
    unless Qbe.sp_objects.empty?
      rows = Qbe.sp_objects.map { |q, n| "l $#{q}, l #{n}" }.join(", ")
      out << "data $__nfcxx_sp_gtab = align 8 { #{rows} }"
    end
    unless Qbe.sp_funcs.empty?
      rows = Qbe.sp_funcs.map { |q, n| "l $#{q}, l #{n}" }.join(", ")
      out << "data $__nfcxx_sp_ftab = align 8 { #{rows} }"
    end
    calls = []
    calls << "\tcall $__nfcxx_sp_globals(l $__nfcxx_sp_gtab, l #{Qbe.sp_objects.length})" unless Qbe.sp_objects.empty?
    calls << "\tcall $__nfcxx_sp_funcs(l $__nfcxx_sp_ftab, l #{Qbe.sp_funcs.length})" unless Qbe.sp_funcs.empty?
    out << "function $__nfcxx_sp_gctor() {\n@start\n#{calls.join("\n")}\n\tret\n}"
    out << "# pathb-startup .init_array 101 __nfcxx_sp_gctor"
  end

  # --asan: the constructor that poisons the redzone after each global and string of the module (milestone 3 of
  # docs/notes/asan-plan.md; at priority 101 as the safe-pointers one is, after libasan's own start in the preinit array).
  def asan_constructor
    calls = Qbe.asan_objects.each_with_index.flat_map do |(sym, osz), i|
      ["\t%g#{i} =l add $#{sym}, #{osz}", "\tcall $__asan_poison_memory_region(l %g#{i}, l #{Qbe::ASAN_RZ})"]
    end
    ["function $__nfcxx_asan_gctor() {\n@start\n#{calls.join("\n")}\n\tret\n}",
     "# pathb-startup .init_array 101 __nfcxx_asan_gctor"]
  end

  # The bytes of a string literal and its data line: its bytes, then zeros up to the array's size (as the existing
  # emitter writes them, pathb-qbe-emit.rb's emit_string). Only a char array is emitted.
  BYTE_ITEM = []   # a byte => its item in a data line

  def string_data(d)
    name = d[1].raw
    ty = d[2]
    raise QbeUnsupported, "string #{name} is not a char array" unless head(unqual(ty)) == "array"
    # A wide string (an array of 2- or 4-byte elements) carries its encoding in the bytes: the same rule, aligned to its element.
    elem = size(unqual(ty)[2])
    raise QbeUnsupported, "string #{name} has elements of #{elem} bytes" unless [1, 2, 4].include?(elem)

    text = d[3]
    raise QbeUnsupported, "string #{name} has no string data" unless head(text) == "string"

    total = size(ty)
    raw = string_bytes(text[1].raw)
    raise QbeUnsupported, "string #{name} is longer than its array" if raw.size > total

    bytes = raw + [0] * (total - raw.size)
    parts = bytes.map { |b| BYTE_ITEM[b] ||= "b #{b}" }
    if Qbe.asan
      # --asan: a redzone after the string, as after a global (see build_data).
      elem = 8 if elem < 8
      osz = (total + 7) & ~7
      parts << "z #{osz - total + Qbe::ASAN_RZ}"
      Qbe.asan_objects << [symbol(name), osz]
    end
    if Qbe.safe
      parts << "z 1"   # padding; the string is registered with the safe-pointers constructor
      Qbe.sp_objects << [symbol(name), total]
    end
    body = parts.empty? ? "z 0" : parts.join(", ")
    # csky: a narrow string with its terminator alone goes where the linker keeps one copy of equal ones (as gcc's
    # -fmerge-all-constants; QBE writes "aMS" for the name), in a section of its own so that --gc-sections drops it
    merge = Qbe.csky && elem == 1 && !Qbe.safe && bytes.size > 1 && bytes[-1] == 0 && bytes[0...-1].none?(0)
    [bytes, "#{merge ? "section \".rodata.str1.1.#{symbol(name).delete('"')}\" " : ""}data $#{symbol(name)} = align #{elem} { #{body} }"]
  end

  # The bytes a quoted SSA string denotes: the escapes \\, \", \n, \t and \ooo (one to three octal digits).
  # Anything else is refused.
  STRING_ESCAPE = { 92 => 92, 34 => 34, 110 => 10, 116 => 9 }.freeze   # \\ \" \n \t

  def string_bytes(quoted)
    out = []
    i = 1
    n = quoted.bytesize - 1
    while i < n
      c = quoted.getbyte(i)
      i += 1
      if c != 92   # a backslash
        out << c
        next
      end
      c = i < n ? quoted.getbyte(i) : nil
      i += 1
      if c && c >= 48 && c <= 55
        v = c - 48
        k = 1
        while k < 3 && i < n && (c = quoted.getbyte(i)) >= 48 && c <= 55
          v = v * 8 + c - 48
          i += 1
          k += 1
        end
        out << v
      else
        out << (STRING_ESCAPE[c] || raise(QbeUnsupported, "string escape #{c && c.chr.inspect || "nil"}"))
      end
    end
    out
  end

  # One function's text (its helper comments, then its body), against a context from module_context.
  def function_text(ctx, fn_form)
    fn = Fn.new(fn_form, ctx[:refs], ctx[:abi], ctx[:link], ctx[:facts][fn_form[1].raw]).emit
    helpers = fn.asm_helpers.map { |h| "# pathb-asm #{h}" }
    dbg = fn.dbg_file ? ["dbgfile #{fn.dbg_file.inspect}"] : []   # --asan: the function's source file (see Fn#asan_dbgloc)
    (helpers + fn.asan_data + dbg + [fn.lines.join("\n")]).join("\n\n")
  end
end

def main(argv)
  file = argv.first
  unless file
    $stderr.write "usage: pathb-ssa-qbe.rb FILE.ssa\n"
    return 1
  end
  print Qbe.module_il(read_forms(File.read(file)))
  0
rescue SystemCallError => e
  $stderr.write "pathb-ssa-qbe: #{e.message}\n"
  1
end

# pathb-ssa-build requires this file for its emitter, so the command line runs only as the program.
if $0 == __FILE__
  rc = main(ARGV)
  exit(rc) if rc != 0
end
