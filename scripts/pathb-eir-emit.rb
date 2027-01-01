# Path B: emit ELVM's EIR (shinh/elvm, ELVM.md) from the nfcxx mid-level IR (docs/notes/pathb-stage2.md), so that a
# C or C++ program reaches every back end of ELVM (Brainfuck, Whitespace, Befunge, sed, TeX, ... through ELVM's elc).
#
# Usage: scripts/mrb.rb scripts/pathb-eir-emit.rb [--print-exit] [--stack-top N] A.ir [B.ir ...] > prog.eir
#
# The IR files are one program: they are linked here (the runtime, lib/elvm/elvm_rt.c lowered to IR, is one of them
# in tests/elvm/run.sh). Only what main, the constructors and the destructors reach is emitted, so a header's unused
# inline functions are never looked at.
#   --print-exit    the program prints "exit N" after main returns or exit(N) is called (ELVM has no exit status)
#   --stack-top N   the first stack address, aligned down to 16 (default 16777200, near the top of a 24-bit memory)
#
# Exit status:
#   0  the EIR was written to stdout
#   3  refused: a node, type or call this emitter does not handle; the reason is on stderr
#   1  error: malformed IR text
#
# Machine model (docs/notes/elvm.md). EIR has six word registers (A B C D SP BP), words of at least 24 bits, word
# addressed memory, add and sub, comparisons, putc and getc, and nothing else: no multiply, divide, shift or bitwise op.
# This emitter keeps the IR's LP64 layout by giving every byte of the C++ program one memory cell, which holds a value
# 0..255. A pointer is the 8-byte little-endian value of a cell address (addresses fit in 3 bytes). An integer of N
# bytes is N cells. A register of the IR (%N) is a cell group in the function's frame. Arithmetic is done by helper
# routines (rt_*) on cell groups, byte by byte with carries, so every integer width of the IR is exact; the price is
# speed (a 64-bit division is a few thousand EIR steps).
#
# Fixed cells: 0 is never an object (null). 1..4 and 12..14 are the helpers' parameters (destination, operands, width,
# extra), 5..11 and 15 their temporaries, 16..23 the return value of a call, 24..63 five 8-cell scratch values that
# hold an operand for the length of one IR statement, 64..103 the helpers' own 8-cell arrays, 104..111 eight zeros.
# Static data starts at 128: the globals and string data, then the function table, then the constants. The heap
# (lib/elvm/elvm_rt.c's malloc) starts after the data (__elvm_heap_base), the stack grows down from --stack-top.
#
# Frames. A call reserves 8 cells per argument below SP (argument i at SP + 8i; aggregates are passed by address as
# the IR says), rounded up to 16, pushes its return pc and jumps. The callee pushes BP, sets BP = SP and reserves its
# frame below: the return pc is at BP + 1, argument i at BP + 2 + 8i (a parameter register lives there), slots and
# registers below BP. SP is 16-aligned at each call, so BP is 14 modulo 16, and each slot is placed at its alignment.
# A function returns through the cells 16..23. A function value is the address of its cell in the function table
# (which holds its pc), so a call through a pointer is a load and a jump, and the value is an ordinary data address.
#
# Traps print "trap: KIND" and exit: div0 (division by zero), overflow (INT_MIN / -1), shift (count out of range),
# bounds, null, unreachable and trap (__builtin_trap).
#
# Exceptions do not unwind: the landing pads (eh-pad) are neither emitted nor followed, and the runtime's __cxa_throw
# prints "trap: exception" and stops.
#
# Refused (the next steps, not silent drops): floating point arithmetic, conversions and registers, the checked
# overflow forms (NFCXX_IR_OVERFLOW=trap), rdtsc, ifunc aliases, and calls of functions or uses of objects that no
# input defines. Floating constants in static data are written as their IEEE bytes.

# The single nearest to the double v, as a double. The front end prints FLT_MAX as 3.4028235E38, a double just above it, which rounds to
# FLT_MAX (to an infinity only from 2**128 - 2**103); CRuby's pack("e") makes an infinity of any double above FLT_MAX.
def to_float32(v)
  return v if v.nan? || v.abs <= 3.4028234663852886e+38 || v.abs >= 3.4028235677973366e+38
  v < 0 ? -3.4028234663852886e+38 : 3.4028234663852886e+38
end

class Refused < StandardError; end   # a node this emitter does not handle (exit status 3)
class BadIR < StandardError; end     # malformed IR text (exit status 1)

# ------------------------------------------------------------------ reading the IR text (as pathb-wasm-emit.rb)

class IRStr
  attr_reader :bytes

  def initialize(bytes)
    @bytes = bytes
  end

  def to_s
    s = "".b
    @bytes.each { |c| s << (c & 255).chr }
    s
  end
end

# A sigil and a quoted name: $"x" (slot), @"x" (static object), &"f" (function).
class IRSym
  attr_reader :sig
  attr_accessor :name

  def initialize(sig, name)
    @sig = sig
    @name = name
  end
end

def space_byte?(c)
  (c >= 9 && c <= 13) || (c >= 28 && c <= 32) || c == 0x85 || c == 0xa0
end

def octal?(c)
  c >= 48 && c <= 55
end

def read_string(text, i)
  out = []
  i += 1
  n = text.bytesize
  while true
    raise BadIR, "unterminated string in IR" if i >= n
    c = text.getbyte(i)
    return [out, i + 1] if c == 34
    if c == 92
      i += 1
      raise BadIR, "bad escape at end of IR" if i >= n
      e = text.getbyte(i)
      if e == 110
        out << 10
        i += 1
      elsif e == 34 || e == 92
        out << e
        i += 1
      elsif e >= 48 && e <= 55 && i + 2 < n && octal?(text.getbyte(i + 1)) && octal?(text.getbyte(i + 2))
        out << ((e - 48) * 64 + (text.getbyte(i + 1) - 48) * 8 + (text.getbyte(i + 2) - 48))
        i += 3
      else
        raise BadIR, "unknown escape \\#{e.chr} in IR string"
      end
    else
      out << c
      i += 1
    end
  end
end

def tokenize(text)
  toks = []
  i = 0
  n = text.bytesize
  while i < n
    c = text.getbyte(i)
    if space_byte?(c)
      i += 1
    elsif c == 40 || c == 41
      toks << c.chr
      i += 1
    elsif c == 34
      s, i = read_string(text, i)
      toks << IRStr.new(s)
    elsif (c == 36 || c == 64 || c == 38) && i + 1 < n && text.getbyte(i + 1) == 34
      s, i = read_string(text, i + 1)
      toks << IRSym.new(c.chr, IRStr.new(s).to_s)
    else
      j = i
      while j < n
        d = text.getbyte(j)
        break if space_byte?(d) || d == 40 || d == 41 || d == 34
        j += 1
      end
      toks << text.byteslice(i, j - i)
      i = j
    end
  end
  toks
end

def parse_forms(toks)
  stack = [[]]
  toks.each do |t|
    if t.is_a?(String) && t == "("
      stack << []
    elsif t.is_a?(String) && t == ")"
      raise BadIR, "unbalanced ')' in IR" if stack.length == 1
      done = stack.pop
      stack[-1] << done
    else
      stack[-1] << t
    end
  end
  raise BadIR, "unbalanced '(' in IR" if stack.length != 1
  stack[0]
end

def head_of(x)
  x.is_a?(Array) && !x.empty? && x[0].is_a?(String) ? x[0] : nil
end

def form_text(x)
  if x.is_a?(Array)
    "(" + x.map { |y| form_text(y) }.join(" ") + ")"
  elsif x.is_a?(IRSym)
    x.sig + "\"" + x.name + "\""
  elsif x.is_a?(IRStr)
    "\"" + x.to_s + "\""
  else
    x.to_s
  end
end

def as_int(x)
  raise BadIR, "expected an integer, got #{form_text(x)}" unless x.is_a?(String) && x.length > 0
  neg = false
  s = x
  if s[0] == "-"
    neg = true
    s = s[1..-1]
  end
  hex = s.length > 2 && s[0] == "0" && (s[1] == "x" || s[1] == "X")
  s = s[2..-1] if hex
  raise BadIR, "expected an integer, got #{x}" if s.length == 0
  base = hex ? 16 : 10
  v = 0
  s.each_char do |c|
    d = if c >= "0" && c <= "9" then c.ord - 48
        elsif hex && c >= "a" && c <= "f" then c.ord - 87
        elsif hex && c >= "A" && c <= "F" then c.ord - 55
        else raise BadIR, "expected an integer, got #{x}"
        end
    v = v * base + d
  end
  neg ? -v : v
end

# The n little-endian bytes of the integer v (two's complement).
def le_bytes(v, n)
  out = []
  n.times do
    out << (v & 255)
    v >>= 8
  end
  out
end

# ------------------------------------------------------------------ types: [kind, size, signed]
# kind :int (bool is [:int, 1, false, :bool]), :ptr, :float, :void, :agg (only its size, from the form that declares it)

INT_TYPES = {
  "bool" => [:int, 1, false, :bool],
  "char" => [:int, 1, true], "signed_char" => [:int, 1, true], "unsigned_char" => [:int, 1, false],
  "char8_t" => [:int, 1, false], "char16_t" => [:int, 2, false], "char32_t" => [:int, 4, false],
  "wchar_t" => [:int, 4, true],
  "short" => [:int, 2, true], "unsigned_short" => [:int, 2, false],
  "int" => [:int, 4, true], "unsigned_int" => [:int, 4, false],
  "long" => [:int, 8, true], "unsigned_long" => [:int, 8, false],
  "long_long" => [:int, 8, true], "unsigned_long_long" => [:int, 8, false],
  "float" => [:float, 4, true], "double" => [:float, 8, true],
}
VOID_T = [:void, 0, false]
PTR_T = [:ptr, 8, false]

def parse_type(x)
  if x.is_a?(String)
    return VOID_T if x == "void"
    return INT_TYPES[x] if INT_TYPES.key?(x)
    raise Refused, "type #{x}"
  end
  raise BadIR, "bad type form #{form_text(x)}" if !x.is_a?(Array) || x.empty?
  case x[0]
  when "ptr", "fn" then PTR_T
  when "const", "volatile" then parse_type(x[1])
  when "array"
    raise Refused, "variable-length array type" if x[1] == "?"
    e = parse_type(x[2])
    [:agg, as_int(x[1]) * e[1], false]
  when "struct", "class", "union" then [:agg, nil, false]
  else raise Refused, "type form (#{x[0]} ...)"
  end
end

def int_type?(t)
  t[0] == :int || t[0] == :ptr
end

# ------------------------------------------------------------------ the fixed cells

R_D = 1; R_X = 2; R_Y = 3; R_W = 4      # helper parameters: destination, operands (cell addresses), width in bytes
P_W2 = 12; P_SGN = 13; P_CNT = 14       # more parameters: a second width, a signedness flag, a count
RV = 16                                  # a call's result, 8 cells
SCRATCH = [24, 32, 40, 48, 56]           # T1..T5: operands materialized for one statement
HA = 64; HB = 72; HQ = 80; HR = 88; HN = 96   # the helpers' arrays
ZERO8 = 104                              # eight zero cells
DATA_BASE = 128

TRAP_KINDS = %w[div0 overflow shift bounds null unreachable trap]

# ------------------------------------------------------------------ the helper routines (hand-written EIR)

RET = ["load D, SP", "add SP, 1", "jmp D"]

def helpers
  h = []
  # rt_copy: R_W cells from [R_X] to [R_D]
  h += ["rt_copy:", "load B, #{R_X}", "load C, #{R_D}", "load D, #{R_W}",
        "rt_copy_l:", "jeq rt_copy_e, D, 0", "load A, B", "store A, C", "add B, 1", "add C, 1", "sub D, 1",
        "jmp rt_copy_l", "rt_copy_e:"] + RET
  # rt_zero: R_W zero cells at [R_D]
  h += ["rt_zero:", "load C, #{R_D}", "load D, #{R_W}", "mov A, 0",
        "rt_zero_l:", "jeq rt_zero_e, D, 0", "store A, C", "add C, 1", "sub D, 1", "jmp rt_zero_l", "rt_zero_e:"] + RET
  # rt_add / rt_sub: [R_D] = [R_X] +/- [R_Y], R_W bytes, wrapping. Cells 5 (destination pointer), 6 (count), 7 (carry).
  [["add", false], ["sub", true]].each do |name, sub|
    n = "rt_#{name}"
    h += ["#{n}:", "load B, #{R_X}", "load C, #{R_Y}", "load A, #{R_D}", "store A, 5", "load A, #{R_W}", "store A, 6",
          "mov A, 0", "store A, 7",
          "#{n}_l:", "load A, 6", "jeq #{n}_e, A, 0", "sub A, 1", "store A, 6", "load A, B", "load D, C"]
    if sub
      # A = x + 256 - y - borrow; no borrow out when A >= 256
      h += ["add A, 256", "sub A, D", "load D, 7", "sub A, D", "mov D, 1", "jlt #{n}_nc, A, 256", "sub A, 256", "mov D, 0"]
    else
      h += ["add A, D", "load D, 7", "add A, D", "mov D, 0", "jlt #{n}_nc, A, 256", "sub A, 256", "mov D, 1"]
    end
    h += ["#{n}_nc:", "store D, 7", "load D, 5", "store A, D", "add D, 1", "store D, 5", "add B, 1", "add C, 1",
          "jmp #{n}_l", "#{n}_e:"] + RET
  end
  # rt_and / rt_or / rt_xor: bit by bit, 8 steps per byte. Cells 5 (destination), 6 (count), 9 (result byte),
  # 10 and 11 (operand pointers).
  [["and", "jne", 2], ["or", "jeq", 0], ["xor", "jne", 1]].each do |name, jop, val|
    n = "rt_#{name}"
    h += ["#{n}:", "load A, #{R_D}", "store A, 5", "load A, #{R_X}", "store A, 10", "load A, #{R_Y}", "store A, 11",
          "load A, #{R_W}", "store A, 6",
          "#{n}_l:", "load A, 6", "jeq #{n}_e, A, 0", "sub A, 1", "store A, 6",
          "load B, 11", "load B, B", "load A, 10", "load A, A", "mov C, 0", "store C, 9"]
    7.downto(0) do |bit|
      k = 1 << bit
      h += ["mov C, A", "ge C, #{k}", "jeq #{n}_a#{bit}, C, 0", "sub A, #{k}", "#{n}_a#{bit}:",
            "mov D, B", "ge D, #{k}", "jeq #{n}_b#{bit}, D, 0", "sub B, #{k}", "#{n}_b#{bit}:",
            "add C, D", "#{jop} #{n}_c#{bit}, C, #{val}", "load D, 9", "add D, #{k}", "store D, 9", "#{n}_c#{bit}:"]
    end
    h += ["load A, 9", "load D, 5", "store A, D", "add D, 1", "store D, 5",
          "load D, 10", "add D, 1", "store D, 10", "load D, 11", "add D, 1", "store D, 11", "jmp #{n}_l", "#{n}_e:"] + RET
  end
  # rt_not: [R_D] = ~[R_X]
  h += ["rt_not:", "load B, #{R_X}", "load C, #{R_D}", "load D, #{R_W}",
        "rt_not_l:", "jeq rt_not_e, D, 0", "load A, B", "store D, 5", "mov D, 255", "sub D, A", "store D, C",
        "load D, 5", "add B, 1", "add C, 1", "sub D, 1", "jmp rt_not_l", "rt_not_e:"] + RET
  # rt_cmpu: A = 0, 1 or 2 when [R_X] <, ==, > [R_Y] (unsigned, R_W bytes). Cell 5 is the count.
  h += ["rt_cmpu:", "load B, #{R_X}", "load C, #{R_Y}", "load D, #{R_W}", "add B, D", "add C, D",
        "rt_cmpu_l:", "jeq rt_cmpu_eq, D, 0", "sub D, 1", "sub B, 1", "sub C, 1", "store D, 5", "load A, B", "load D, C",
        "jlt rt_cmpu_lt, A, D", "jgt rt_cmpu_gt, A, D", "load D, 5", "jmp rt_cmpu_l",
        "rt_cmpu_lt:", "mov A, 0"] + RET + ["rt_cmpu_gt:", "mov A, 2"] + RET + ["rt_cmpu_eq:", "mov A, 1"] + RET
  # rt_cmps: the same, signed: operands of different signs are ordered by sign, else as unsigned
  h += ["rt_cmps:", "load D, #{R_W}", "load B, #{R_X}", "add B, D", "sub B, 1", "load A, B",
        "load C, #{R_Y}", "add C, D", "sub C, 1", "load B, C",
        "mov C, A", "ge C, 128", "mov D, B", "ge D, 128", "jeq rt_cmpu, C, D", "jeq rt_cmps_gt, C, 0", "mov A, 0"] + RET +
       ["rt_cmps_gt:", "mov A, 2"] + RET
  # rt_isnz: A = 1 when any of the R_W cells at [R_X] is nonzero, else 0
  h += ["rt_isnz:", "load B, #{R_X}", "load C, #{R_W}", "mov A, 0",
        "rt_isnz_l:", "jeq rt_isnz_e, C, 0", "load D, B", "jne rt_isnz_y, D, 0", "add B, 1", "sub C, 1", "jmp rt_isnz_l",
        "rt_isnz_y:", "mov A, 1", "rt_isnz_e:"] + RET
  # rt_ext: [R_D] (P_W2 bytes) = [R_X] (R_W bytes), truncated, or extended with zeros, or with the sign when P_SGN
  h += ["rt_ext:", "load B, #{R_X}", "load C, #{R_D}", "load D, #{R_W}", "load A, #{P_W2}",
        "jge rt_ext_m, A, D", "mov D, A", "rt_ext_m:", "store D, 5", "sub A, D", "store A, 6",
        "rt_ext_cl:", "jeq rt_ext_f, D, 0", "load A, B", "store A, C", "add B, 1", "add C, 1", "sub D, 1", "jmp rt_ext_cl",
        "rt_ext_f:", "mov D, 0", "load A, #{P_SGN}", "jeq rt_ext_z, A, 0", "sub B, 1", "load A, B",
        "jlt rt_ext_z, A, 128", "mov D, 255",
        "rt_ext_z:", "load A, 6",
        "rt_ext_fl:", "jeq rt_ext_e, A, 0", "store D, C", "add C, 1", "sub A, 1", "jmp rt_ext_fl", "rt_ext_e:"] + RET
  # rt_b2w: A = the word of the 3 low bytes at [R_X]
  h += ["rt_b2w:", "load B, #{R_X}", "add B, 2", "load A, B"] + ["add A, A"] * 8 +
       ["sub B, 1", "load C, B", "add A, C"] + ["add A, A"] * 8 + ["sub B, 1", "load C, B", "add A, C"] + RET
  # rt_b2wc: the same, but 16777215 when a byte above the third (of R_W) is nonzero or the third is 128 or more
  h += ["rt_b2wc:", "load B, #{R_X}", "load C, #{R_W}",
        "jlt rt_b2wc_ok, C, 4", "add B, C", "sub C, 3",
        "rt_b2wc_l:", "jeq rt_b2wc_ok2, C, 0", "sub B, 1", "load A, B", "jne rt_b2wc_big, A, 0", "sub C, 1", "jmp rt_b2wc_l",
        "rt_b2wc_ok2:", "load B, #{R_X}", "add B, 2", "load A, B", "jge rt_b2wc_big, A, 128",
        "rt_b2wc_ok:", "load C, #{R_W}", "mov A, 0", "load B, #{R_X}",
        "jlt rt_b2wc_1, C, 3", "add B, 2", "load A, B", "sub B, 2", "rt_b2wc_1:"] + ["add A, A"] * 8 +
       ["jlt rt_b2wc_2, C, 2", "add B, 1", "load D, B", "sub B, 1", "add A, D", "rt_b2wc_2:"] + ["add A, A"] * 8 +
       ["load D, B", "add A, D"] + RET + ["rt_b2wc_big:", "mov A, 16777215"] + RET
  # rt_w2b: the 8 bytes at [R_D] = the word in A (below 2**24)
  w2b = ["rt_w2b:", "load C, #{R_D}", "mov B, 0"]
  7.downto(0) do |bit|
    w2b += ["jlt rt_w2b_h#{bit}, A, #{65536 << bit}", "sub A, #{65536 << bit}", "add B, #{1 << bit}", "rt_w2b_h#{bit}:"]
  end
  w2b += ["add C, 2", "store B, C", "mov B, 0"]
  7.downto(0) do |bit|
    w2b += ["jlt rt_w2b_m#{bit}, A, #{256 << bit}", "sub A, #{256 << bit}", "add B, #{1 << bit}", "rt_w2b_m#{bit}:"]
  end
  w2b += ["sub C, 1", "store B, C", "sub C, 1", "store A, C", "add C, 3", "mov B, 0"]
  5.times { w2b += ["store B, C", "add C, 1"] }
  h += w2b + RET
  # rt_mul: [R_D] = [R_X] * [R_Y] mod 2**(8 R_W), by columns of byte products, into HQ, then copied.
  # Cells 5 (i), 6 (j), 7 (the column sum, then the carry), 8 (width).
  mul = ["rt_mul:", "load A, #{R_W}", "store A, 8", "mov A, 0", "store A, 5", "store A, 7",
         "rt_mul_i:", "load A, 5", "load B, 8", "jeq rt_mul_done, A, B", "mov A, 0", "store A, 6",
         "rt_mul_j:", "load A, 6", "load B, 5", "jgt rt_mul_jd, A, B",
         "load C, #{R_X}", "add C, A", "load A, C", "load C, 6", "sub B, C", "load C, #{R_Y}", "add C, B", "load B, C",
         "mov C, 0"]
  7.downto(0) do |bit|
    k = 1 << bit
    mul += ["add C, C", "mov D, B", "ge D, #{k}", "jeq rt_mul_s#{bit}, D, 0", "sub B, #{k}", "add C, A", "rt_mul_s#{bit}:"]
  end
  mul += ["load D, 7", "add D, C", "store D, 7", "load A, 6", "add A, 1", "store A, 6", "jmp rt_mul_j",
          "rt_mul_jd:", "load A, 7", "mov B, 0"]
  19.downto(8) do |bit|
    mul += ["jlt rt_mul_q#{bit}, A, #{1 << bit}", "sub A, #{1 << bit}", "add B, #{1 << (bit - 8)}", "rt_mul_q#{bit}:"]
  end
  mul += ["load C, 5", "add C, #{HQ}", "store A, C", "store B, 7", "load A, 5", "add A, 1", "store A, 5", "jmp rt_mul_i",
          "rt_mul_done:", "mov A, #{HQ}", "store A, #{R_X}", "jmp rt_copy"]
  h += mul
  # rt_shl1: shift the cell 8 bytes at [cell 10] left by one, cell 11 the carry in, then the carry out
  h += ["rt_shl1:", "load C, 10", "load B, 8",
        "rt_shl1_l:", "jeq rt_shl1_e, B, 0", "load A, C", "add A, A", "load D, 11", "add A, D", "mov D, 0",
        "jlt rt_shl1_n, A, 256", "sub A, 256", "mov D, 1", "rt_shl1_n:", "store D, 11", "store A, C", "add C, 1",
        "sub B, 1", "jmp rt_shl1_l", "rt_shl1_e:"] + RET
  # rt_shr1: shift the cell 8 bytes at [cell 10] right by one, cell 11 the bit shifted in at the top (0 or 1)
  shr1 = ["rt_shr1:", "load C, 10", "load B, 8", "add C, B",
          "rt_shr1_l:", "jeq rt_shr1_e, B, 0", "sub C, 1", "load A, C", "mov D, 0"]
  7.downto(1) do |bit|
    k = 1 << bit
    shr1 += ["jlt rt_shr1_s#{bit}, A, #{k}", "sub A, #{k}", "add D, #{k >> 1}", "rt_shr1_s#{bit}:"]
  end
  # A is the bit shifted out, D the shifted byte
  shr1 += ["store A, 9", "load A, 11", "jeq rt_shr1_z, A, 0", "add D, 128", "rt_shr1_z:", "store D, C", "load A, 9",
           "store A, 11", "sub B, 1", "jmp rt_shr1_l", "rt_shr1_e:"]
  h += shr1 + RET
  # rt_negi: negate the cell 8 bytes at [cell 10] in place (two's complement)
  h += ["rt_negi:", "load C, 10", "load B, 8", "mov D, 1",
        "rt_negi_l:", "jeq rt_negi_e, B, 0", "load A, C", "store D, 9", "mov D, 255", "sub D, A", "load A, 9", "add D, A",
        "mov A, 0", "jlt rt_negi_n, D, 256", "sub D, 256", "mov A, 1", "rt_negi_n:", "store D, C", "mov D, A", "add C, 1",
        "sub B, 1", "jmp rt_negi_l", "rt_negi_e:"] + RET
  # rt_shl / rt_shr: [R_D] = [R_X] shifted by P_CNT (already below 8 R_W), P_SGN: arithmetic right shift
  sh = ["rt_shl:", "mov A, 0", "store A, 15", "jmp rt_sh", "rt_shr:", "mov A, 1", "store A, 15",
        "rt_sh:", "load A, #{R_W}", "store A, 8", "load B, #{R_X}", "mov C, #{HQ}", "mov D, A",
        "rt_sh_c:", "jeq rt_sh_cd, D, 0", "load A, B", "store A, C", "add B, 1", "add C, 1", "sub D, 1", "jmp rt_sh_c",
        "rt_sh_cd:", "mov A, #{HQ}", "store A, 10",
        "rt_sh_l:", "load A, #{P_CNT}", "jeq rt_sh_done, A, 0", "sub A, 1", "store A, #{P_CNT}", "mov A, 0", "store A, 11",
        "load A, 15", "jeq rt_sh_left, A, 0",
        "load A, #{P_SGN}", "jeq rt_sh_r, A, 0", "load A, 8", "add A, #{HQ - 1}", "load A, A", "ge A, 128", "store A, 11",
        "rt_sh_r:"] + call_lines("rt_shr1", "rt_sh_rr") + ["jmp rt_sh_l",
        "rt_sh_left:"] + call_lines("rt_shl1", "rt_sh_lr") + ["jmp rt_sh_l",
        "rt_sh_done:", "mov A, #{HQ}", "store A, #{R_X}", "jmp rt_copy"]
  h += sh
  # rt_udiv / rt_sdiv: HQ = [R_X] / [R_Y], HR = [R_X] % [R_Y] (R_W bytes), truncating; traps on a zero divisor, and
  # rt_sdiv on the most negative value divided by -1. Cells 8 (width), 9 is used by the steps, 12 and 13 the signs,
  # 15 the bit counter.
  dv = ["rt_udiv:", "mov A, 0", "store A, #{P_W2}", "store A, #{P_SGN}", "jmp rt_div",
        "rt_sdiv:",
        # the signs of the operands, and the overflow check
        "load D, #{R_W}", "load B, #{R_X}", "add B, D", "sub B, 1", "load A, B", "ge A, 128", "store A, #{P_W2}",
        "load B, #{R_Y}", "add B, D", "sub B, 1", "load A, B", "ge A, 128", "store A, #{P_SGN}",
        "jeq rt_div, A, 0",
        # divisor negative: is it -1, and the dividend the most negative value?
        "load B, #{R_Y}", "load C, #{R_W}",
        "rt_sdiv_m1:", "jeq rt_sdiv_m1y, C, 0", "load A, B", "jne rt_div, A, 255", "add B, 1", "sub C, 1", "jmp rt_sdiv_m1",
        "rt_sdiv_m1y:", "load B, #{R_X}", "load C, #{R_W}", "sub C, 1",
        "rt_sdiv_mn:", "jeq rt_sdiv_mnt, C, 0", "load A, B", "jne rt_div, A, 0", "add B, 1", "sub C, 1", "jmp rt_sdiv_mn",
        "rt_sdiv_mnt:", "load A, B", "jeq rt_trap_overflow, A, 128",
        "rt_div:", "load A, #{R_W}", "store A, 8",
        # HN = dividend, HB = divisor, HQ = HR = 0
        "load B, #{R_X}", "mov C, #{HN}", "load D, #{R_W}",
        "rt_div_c1:", "jeq rt_div_c1e, D, 0", "load A, B", "store A, C", "add B, 1", "add C, 1", "sub D, 1", "jmp rt_div_c1",
        "rt_div_c1e:", "load B, #{R_Y}", "mov C, #{HB}", "load D, #{R_W}",
        "rt_div_c2:", "jeq rt_div_c2e, D, 0", "load A, B", "store A, C", "add B, 1", "add C, 1", "sub D, 1", "jmp rt_div_c2",
        "rt_div_c2e:", "mov A, 0", "mov C, #{HQ}", "load D, #{R_W}",
        "rt_div_z:", "jeq rt_div_ze, D, 0", "store A, C", "add C, 8", "store A, C", "sub C, 7", "sub D, 1", "jmp rt_div_z",
        "rt_div_ze:",
        # a zero divisor traps
        "mov A, #{HB}", "store A, #{R_X}"] + call_lines("rt_isnz", "rt_div_nz") + ["jeq rt_trap_div0, A, 0",
        # the absolute values
        "load A, #{P_W2}", "jeq rt_div_ax, A, 0", "mov A, #{HN}", "store A, 10"] + call_lines("rt_negi", "rt_div_n1") +
       ["rt_div_ax:", "load A, #{P_SGN}", "jeq rt_div_ay, A, 0", "mov A, #{HB}", "store A, 10"] + call_lines("rt_negi", "rt_div_n2") +
       ["rt_div_ay:", "load A, 8", "add A, A", "add A, A", "add A, A", "store A, 15",
        "rt_div_l:", "load A, 15", "jeq rt_div_fix, A, 0", "sub A, 1", "store A, 15",
        "mov A, #{HN}", "store A, 10", "mov A, 0", "store A, 11"] + call_lines("rt_shl1", "rt_div_s1") +
       ["mov A, #{HR}", "store A, 10"] + call_lines("rt_shl1", "rt_div_s2") +
       ["mov A, #{HQ}", "store A, 10", "mov A, 0", "store A, 11"] + call_lines("rt_shl1", "rt_div_s3") +
       ["mov A, #{HR}", "store A, #{R_X}", "mov A, #{HB}", "store A, #{R_Y}"] + call_lines("rt_cmpu", "rt_div_cp") +
       ["jeq rt_div_l, A, 0",
        "mov A, #{HR}", "store A, #{R_D}", "store A, #{R_X}", "mov A, #{HB}", "store A, #{R_Y}"] + call_lines("rt_sub", "rt_div_sb") +
       ["load A, #{HQ}", "add A, 1", "store A, #{HQ}", "jmp rt_div_l",
        # the signs of the results: the quotient is negative when the operands' signs differ, the remainder has the
        # dividend's sign
        "rt_div_fix:", "load A, #{P_W2}", "load B, #{P_SGN}", "jeq rt_div_fq, A, B", "mov A, #{HQ}", "store A, 10"] +
       call_lines("rt_negi", "rt_div_n3") +
       ["rt_div_fq:", "load A, #{P_W2}", "jeq rt_div_e, A, 0", "mov A, #{HR}", "store A, 10"] + call_lines("rt_negi", "rt_div_n4") +
       ["rt_div_e:"] + RET
  h += dv
  # rt_align16: A rounded down to a multiple of 16
  al = ["rt_align16:", "mov B, 0"]
  23.downto(4) { |bit| al += ["jlt rt_align16_#{bit}, A, #{1 << bit}", "sub A, #{1 << bit}", "add B, #{1 << bit}", "rt_align16_#{bit}:"] }
  h += al + ["mov A, B"] + RET
  # the traps
  TRAP_KINDS.each do |k|
    h << "rt_trap_#{k}:"
    "trap: #{k}\n".each_byte { |b| h << "putc #{b}" }
    h << "exit"
  end
  h
end

# A call of a helper from inside the helpers: the return label is lbl.
def call_lines(target, lbl)
  ["mov D, #{lbl}", "sub SP, 1", "store D, SP", "jmp #{target}", "#{lbl}:"]
end

# ------------------------------------------------------------------ the program

class FnDef
  attr_accessor :name, :ret, :params, :markers, :slots, :body, :label, :variadic, :ctor, :dtor, :weak, :mod

  def initialize
    @params = []
    @slots = []
    @body = []
    @markers = []
  end
end

class GlobalDef
  attr_accessor :name, :size, :init, :weak, :data_bytes, :addr, :extern, :align
end

INTRINSICS = %w[__elvm_putc __elvm_getc __elvm_exit __elvm_heap_base __elvm_print_exit __elvm_dtors]

class Program
  def initialize(print_exit, stack_top)
    @print_exit = print_exit
    @stack_top = stack_top
    @fns = {}
    @globals = {}
    @aliases = {}
    @weak_decls = {}
    @null_fns = {}
    @out = []
    @nlabel = 0
    @pool = {}
    @pool_order = []
  end

  # ---------------------------------------------------------------- loading and linking

  def rename_syms(x, local)
    if x.is_a?(Array)
      x.each { |y| rename_syms(y, local) }
    elsif x.is_a?(IRSym) && x.sig != "$"
      x.name = local[x.name] if local.key?(x.name)
    end
  end

  def load_module(text, idx)
    forms = parse_forms(tokenize(text))
    raise BadIR, "not an IR module" unless head_of(forms[0]) == "ir-module"
    layout = forms[0][2]
    if head_of(layout) == "layout"
      layout[1..-1].each do |l|
        if l[0] == "pointer" && as_int(l[1]) != 8
          raise Refused, "layout with #{l[1]}-byte pointers (the emitter keeps LP64)"
        end
      end
    end
    prod = forms.find { |f| head_of(f) == "producer" }
    # the names of this module's internal objects, made unique across the modules
    local = {}
    forms.each do |f|
      case head_of(f)
      when "function", "global"
        nm = f[1].to_s
        local[nm] = "#{idx}:#{nm}" if f.any? { |y| y.is_a?(Array) && y == ["static"] }
      when "data"
        local[f[1].to_s] = "#{idx}:#{f[1]}"
      end
    end
    # an alias of an internal object is internal too
    forms.each do |f|
      next unless head_of(f) == "alias"
      nm = f[1].to_s
      local[nm] = "#{idx}:#{nm}" if local.key?(f[2].to_s)
    end
    rename_syms(forms, local)
    forms[1..-1].each do |f|
      case head_of(f)
      when "function" then add_fn(f, local, idx)
      when "global" then add_global(f, local)
      when "data" then add_data(f, local)
      when "alias"
        nm = f[1].to_s
        tg = f[2].to_s
        raise Refused, "ifunc #{nm}" if f[3] == "ifunc"
        @aliases[local[nm] || nm] = local[tg] || tg
      when "declare"
        @weak_decls[f[1].to_s] = true if f[2] == ["weak"]
      when "abi-type", "x87-thunk", "producer", nil
      else
        raise Refused, "top-level form (#{head_of(f)} ...)"
      end
    end
    prod
  end

  def add_fn(f, local, idx)
    d = FnDef.new
    nm = f[1].to_s
    d.name = local[nm] || nm
    d.mod = idx
    i = 2
    while i < f.length
      x = f[i]
      case head_of(x)
      when "ret" then d.ret = x[1] == "void" ? VOID_T : parse_type_lazy(x[1])
      when "params"
        x[1..-1].each do |p|
          case head_of(p)
          when "param" then d.params << p[1]
          when "sret" then d.params << p[1]
          when "ellipsis" then d.variadic = true
          else raise BadIR, "bad parameter #{form_text(p)}"
          end
        end
        d.markers = x # the parameter forms, for the types
      when "static", "inline", "noreturn", "noinline", "always_inline", "used", "cold", "hot", "pure", "const"
      when "weak" then d.weak = true
      when "constructor" then d.ctor = x[1] ? as_int(x[1]) : 65536
      when "destructor" then d.dtor = x[1] ? as_int(x[1]) : 65536
      when "slot" then d.slots << x
      when "eh-types", "eh-noexcept", "eh-spec", "eh-pad"
        # no exception unwinds on ELVM (lib/elvm/elvm_rt.c's __cxa_throw stops the program): the landing pads are
        # never reached, so they are neither emitted nor followed for reachability
      else
        d.body << x
      end
      i += 1
    end
    old = @fns[d.name]
    if old
      return if d.weak
      raise BadIR, "function #{d.name} defined twice" unless old.weak
    end
    @fns[d.name] = d
  end

  # a type kept as its form, parsed when the function is emitted (an unreachable function's types are never checked)
  def parse_type_lazy(x)
    x
  end

  def add_global(f, local)
    g = GlobalDef.new
    nm = f[1].to_s
    g.name = local[nm] || nm
    g.size = as_int(f[3])
    g.align = [as_int(f[4]), 1].max
    g.init = f[-1]
    g.weak = f[5..-2].any? { |m| head_of(m) == "weak" }
    g.extern = head_of(g.init) == "extern"
    old = @globals[g.name]
    if old
      return if g.extern || (g.weak && !old.extern)
      raise BadIR, "object #{g.name} defined twice" unless old.extern || old.weak
    end
    @globals[g.name] = g
  end

  def add_data(f, local)
    g = GlobalDef.new
    g.name = local[f[1].to_s]
    c = f[3]
    raise Refused, "data form #{form_text(c)}" unless head_of(c) == "string"
    g.data_bytes = c[1].bytes
    g.size = g.data_bytes.length
    @globals[g.name] = g
  end

  def resolve(name)
    seen = 0
    while @aliases.key?(name)
      name = @aliases[name]
      seen += 1
      raise BadIR, "alias loop at #{name}" if seen > 100
    end
    name
  end

  # ---------------------------------------------------------------- reachability

  def walk_refs(x, fns, objs)
    if x.is_a?(Array)
      x.each { |y| walk_refs(y, fns, objs) }
    elsif x.is_a?(IRSym)
      if x.sig == "&"
        fns << resolve(x.name)
      elsif x.sig == "@"
        objs << resolve(x.name)
      end
    end
  end

  def reach
    raise Refused, "no main function" unless @fns.key?("main")
    roots = ["main"]
    @fns.each_value { |f| roots << f.name if f.ctor || f.dtor }
    roots << "__elvm_finish" if @fns.key?("__elvm_finish")
    @reach_fns = {}
    @reach_objs = {}
    work = roots.dup
    owork = []
    until work.empty? && owork.empty?
      until work.empty?
        n = work.pop
        next if @reach_fns.key?(n) || INTRINSICS.include?(n)
        f = @fns[n]
        if !f && @weak_decls[n]
          @null_fns[n] = true
          next
        end
        raise Refused, "call of #{n}, which no input defines" unless f
        @reach_fns[n] = f
        fl = []
        walk_refs(f.body, fl, owork)
        work.concat(fl)
      end
      until owork.empty?
        n = owork.pop
        next if @reach_objs.key?(n)
        g = @globals[n]
        next if g && g.extern && g.weak   # a weak reference to an absent object: its address is 0
        raise Refused, "object #{n}, which no input defines" if g.nil? || g.extern
        @reach_objs[n] = g
        fl = []
        walk_refs(g.init, fl, owork) unless g.data_bytes
        work.concat(fl)
      end
    end
  end

  # ---------------------------------------------------------------- static data

  def layout_data
    addr = DATA_BASE
    @reach_objs.each_value do |g|
      a = g.align || 1
      addr += (a - addr % a) % a
      g.addr = addr
      addr += [g.size, 1].max
    end
    @fntab = {}
    @reach_fns.each_key do |n|
      @fntab[n] = addr
      addr += 1
    end
    @fntab_end = addr
    @data_end = addr
  end

  # the static address an @"x" or &"f" operand names
  def sym_addr(s)
    n = resolve(s.name)
    if s.sig == "@"
      g = @reach_objs[n]
      return 0 if !g && @globals[n] && @globals[n].extern && @globals[n].weak
      raise BadIR, "unknown object #{n}" unless g
      g.addr
    elsif s.sig == "&"
      raise Refused, "the address of #{n}, a built-in of the runtime" if INTRINSICS.include?(n)
      return 0 if @null_fns[n]
      a = @fntab[n]
      raise BadIR, "unknown function #{n}" unless a
      a
    else
      raise BadIR, "#{form_text(s)} where a static address is needed"
    end
  end

  def const_bytes(c, size)
    t = parse_type(c[1])
    v = c[2]
    if t[0] == :float
      f = v.to_s.to_f
      f = Float(v.to_s) rescue f
      return (t[1] == 4 ? [to_float32(f)].pack("e") : [f].pack("E")).bytes
    end
    le_bytes(as_int(v), size)
  end

  def object_bytes(g)
    return g.data_bytes + [0] * (g.size - g.data_bytes.length) if g.data_bytes
    bytes = [0] * g.size
    init = g.init
    return bytes unless head_of(init) == "init"
    init[1..-1].each do |it|
      off = as_int(it[1])
      case head_of(it)
      when "scalar"
        t = parse_type(it[2])
        sz = t[1]
        v = it[3]
        b = head_of(v) == "null" ? [0] * sz : const_bytes(v, sz)
        b.each_with_index { |x, i| bytes[off + i] = x }
      when "addr"
        a = sym_addr(it[3]) + as_int(it[4])
        le_bytes(a, 8).each_with_index { |x, i| bytes[off + i] = x }
      when "bytes"
        n = as_int(it[2])
        src = @reach_objs[resolve(it[3].name)]
        raise BadIR, "bytes from unknown data" unless src
        sb = object_bytes(src)
        n.times { |i| bytes[off + i] = sb[i] || 0 }
      when "zero"
      when "bitfield"
        unit = as_int(it[2]); boff = as_int(it[3]); width = as_int(it[4])
        v = as_int(it[6][2]) & ((1 << width) - 1)
        cur = 0
        unit.times { |i| cur |= bytes[off + i] << (8 * i) }
        cur |= v << boff
        le_bytes(cur, unit).each_with_index { |x, i| bytes[off + i] = x }
      else
        raise Refused, "initializer item (#{head_of(it)} ...)"
      end
    end
    bytes
  end

  # the address of a constant's bytes in the pool
  def pool(bytes)
    a = @pool[bytes]
    return a if a
    a = @data_end
    @pool[bytes] = a
    @pool_order << bytes
    @data_end += bytes.length
    a
  end

  # ---------------------------------------------------------------- emission helpers

  def e(s)
    @out << s
  end

  def new_label
    @nlabel += 1
    "L#{@nlabel}"
  end

  # the address that spec names, into register r. spec: [:bp, delta] (BP + delta) or [:abs, n]
  def addr_to(r, spec)
    if spec[0] == :bp
      e "mov #{r}, BP"
      d = spec[1]
      e "add #{r}, #{d}" if d > 0
      e "sub #{r}, #{-d}" if d < 0
    else
      e "mov #{r}, #{spec[1]}"
    end
  end

  def set_cell(cell, spec)
    addr_to("A", spec)
    e "store A, #{cell}"
  end

  def set_imm(cell, v)
    e "mov A, #{v}"
    e "store A, #{cell}"
  end

  def call_rt(name)
    l = new_label
    e "mov D, #{l}"
    e "sub SP, 1"
    e "store D, SP"
    e "jmp #{name}"
    e "#{l}:"
  end

  # copy w cells from src to dst (specs)
  def copy(dst, src, w)
    return if w == 0
    if src[0] == :abs && dst[0] == :abs
      w.times { |i| e "load A, #{src[1] + i}"; e "store A, #{dst[1] + i}" }
      return
    end
    addr_to("B", src)
    addr_to("C", dst)
    copy_bc(w)
  end

  # copy w cells from [B] to [C]
  def copy_bc(w)
    w.times do |i|
      e "load A, B"
      e "store A, C"
      if i < w - 1
        e "add B, 1"
        e "add C, 1"
      end
    end
  end

  # ---------------------------------------------------------------- operands

  def reg_of(x)
    n = x[1..-1].to_i
    r = @regs[n]
    raise BadIR, "register %#{n} used before its declaration in #{@fn.name}" unless r
    r
  end

  def reg?(x)
    x.is_a?(String) && x.start_with?("%")
  end

  # the type of an operand
  def op_type(x)
    return reg_of(x)[1] if reg?(x)
    return parse_type(x[1]) if head_of(x) == "const"
    return PTR_T if head_of(x) == "null" || x.is_a?(IRSym)
    raise BadIR, "operand #{form_text(x)}"
  end

  # [spec, width] of the operand's value cells; a slot address is materialized into the scratch cells sc
  def operand(x, sc = SCRATCH[0])
    if reg?(x)
      r = reg_of(x)
      return [r[0], r[1][1]]
    end
    case head_of(x)
    when "const"
      t = parse_type(x[1])
      raise Refused, "floating point operand" if t[0] == :float
      return [[:abs, pool(le_bytes(as_int(x[2]), t[1]))], t[1]]
    when "null"
      return [[:abs, ZERO8], 8]
    end
    raise BadIR, "operand #{form_text(x)}" unless x.is_a?(IRSym)
    if x.sig == "$"
      word_of(x)
      e "mov B, #{sc}"
      e "store B, #{R_D}"
      call_rt("rt_w2b")
      return [[:abs, sc], 8]
    end
    [[:abs, pool(le_bytes(sym_addr(x), 8))], 8]
  end

  def slot_spec(s)
    sp = @slots[s.name]
    raise BadIR, "unknown slot #{s.name} in #{@fn.name}" unless sp
    sp
  end

  # the address that a pointer operand holds, as a word in A
  def word_of(x)
    if x.is_a?(IRSym)
      if x.sig == "$"
        addr_to("A", slot_spec(x))
      else
        e "mov A, #{sym_addr(x)}"
      end
      return
    end
    if head_of(x) == "const"
      e "mov A, #{as_int(x[2]) & 0xffffff}"
      return
    end
    if head_of(x) == "null"
      e "mov A, 0"
      return
    end
    spec, = operand(x)
    set_cell(R_X, spec)
    call_rt("rt_b2w")
  end

  # the address of an object named by a pointer operand: a spec when it is static or a slot, else nil (the address
  # is then computed into A by word_of)
  def direct_spec(x)
    return slot_spec(x) if x.is_a?(IRSym) && x.sig == "$"
    return [:abs, sym_addr(x)] if x.is_a?(IRSym)
    nil
  end

  # ---------------------------------------------------------------- functions

  def emit_fn(f)
    @fn = f
    @regs = {}
    @slots = {}
    @labels = {}
    off = 0
    # BP is 14 modulo 16 (see "Frames"), so a slot at BP - off is aligned to a when off is 14 modulo a
    f.slots.each do |s|
      n = as_int(s[3])
      a = s[4] ? [as_int(s[4]), 1].max : 1
      off += [n, 1].max
      off += (14 - off) % a
      @slots[s[1].to_s] = [:bp, -off]
    end
    f.markers[1..-1].each_with_index do |p, i|
      case head_of(p)
      when "param"
        ty = p[3]
        t = head_of(ty) == "byval" ? PTR_T : parse_type(ty)
        @regs[p[1][1..-1].to_i] = [[:bp, 2 + 8 * i], t]
      when "sret"
        @regs[p[1][1..-1].to_i] = [[:bp, 2 + 8 * i], PTR_T]
      end
    end
    @nparams = f.params.length
    collect_regs(f.body) { |n, t| off += t[1]; @regs[n] = [[:bp, -off], t] }
    off += (14 - off) % 16   # SP = BP - off is 16-aligned for the calls this function makes
    @ret = f.ret.is_a?(Array) && f.ret[0].is_a?(Symbol) ? f.ret : (f.ret ? parse_type(f.ret) : VOID_T)
    @epilogue = new_label
    @loops = []
    e "# #{f.name}"
    e "#{f.label}:"
    e "sub SP, 1"
    e "store BP, SP"
    e "mov BP, SP"
    e "sub SP, #{off}" if off > 0
    f.body.each { |s| stmt(s) }
    e "#{@epilogue}:"
    e "mov SP, BP"
    e "load BP, SP"
    e "add SP, 1"
    e "load D, SP"
    e "add SP, 1"
    e "jmp D"
  end

  def collect_regs(x, &blk)
    return unless x.is_a?(Array)
    if head_of(x) == "let"
      t = parse_type(x[2])
      raise Refused, "register of type #{form_text(x[2])}" unless t[0] == :int || t[0] == :ptr || t[0] == :float
      raise Refused, "floating point register" if t[0] == :float
      blk.call(x[1][1..-1].to_i, t)
    end
    x.each { |y| collect_regs(y, &blk) }
  end

  def label_of(name)
    @labels[name] ||= new_label
  end

  # ---------------------------------------------------------------- statements

  def stmt(s)
    h = head_of(s)
    case h
    when "let"
      r = @regs[s[1][1..-1].to_i]
      rvalue(s[3], r[0], r[1])
    when "set"
      r = reg_of(s[1])
      rvalue(s[2], r[0], r[1])
    when "store", "store.v"
      t = parse_type(s[1])
      raise Refused, "floating point store" if t[0] == :float && !reg?(s[3])
      vspec, = operand(s[3], SCRATCH[1])
      d = direct_spec(s[2])
      if d
        copy(d, vspec, t[1])
      else
        word_of(s[2])
        e "mov C, A"
        addr_to("B", vspec)
        copy_bc(t[1])
      end
    when "copy", "zero-fill"
      dst = h == "copy" ? s[2] : s[2]
      n = s[1]
      if n.is_a?(String) && !reg?(n)
        set_imm(R_W, as_int(n))
      else
        word_of(n)
        e "store A, #{R_W}"
      end
      # word_of may call rt_b2w, which takes R_X: the source address waits in cell 15
      if h == "copy"
        src = s[3]
        d = direct_spec(src)
        if d then addr_to("A", d) else word_of(src) end
        e "store A, 15"
      end
      d = direct_spec(dst)
      if d then set_cell(R_D, d) else word_of(dst); e "store A, #{R_D}" end
      if h == "copy"
        e "load A, 15"
        e "store A, #{R_X}"
      end
      call_rt(h == "copy" ? "rt_copy" : "rt_zero")
    when "eval"
      x = s[1]
      if head_of(x) == "call"
        call(x, nil, nil)
      else
        rvalue(x, [:abs, SCRATCH[4]], [:int, 8, false]) unless x.is_a?(String) || x.is_a?(IRSym)
      end
    when "if"
      cond(s[1])
      lelse = new_label
      lend = new_label
      e "jeq #{lelse}, A, 0"
      thn = s.find { |y| head_of(y) == "then" }
      els = s.find { |y| head_of(y) == "else" }
      (thn || [])[1..-1].to_a.each { |y| stmt(y) }
      e "jmp #{lend}" if els
      e "#{lelse}:"
      (els[1..-1].each { |y| stmt(y) }) if els
      e "#{lend}:"
    when "loop"
      body = s.find { |y| head_of(y) == "body" }
      step = s.find { |y| head_of(y) == "step" }
      lhead = new_label; lcont = new_label; lbrk = new_label
      @loops << [:loop, lbrk, lcont]
      e "#{lhead}:"
      body[1..-1].each { |y| stmt(y) } if body
      e "#{lcont}:"
      step[1..-1].each { |y| stmt(y) } if step
      e "jmp #{lhead}"
      e "#{lbrk}:"
      @loops.pop
    when "switch"
      switch_stmt(s)
    when "case", "default"
      l = @case_labels && @case_labels[s.object_id]
      raise BadIR, "case outside a switch" unless l
      e "#{l}:"
    when "break"
      raise BadIR, "break outside a loop or switch" if @loops.empty?
      e "jmp #{@loops[-1][1]}"
    when "continue"
      l = @loops.reverse.find { |x| x[0] == :loop }
      raise BadIR, "continue outside a loop" unless l
      e "jmp #{l[2]}"
    when "goto"
      e "jmp #{label_of(s[1].to_s)}"
    when "label"
      e "#{label_of(s[1].to_s)}:"
    when "return"
      if s[1]
        spec, w = operand(s[1])
        copy([:abs, RV], spec, [w, @ret[1]].min)
      end
      e "jmp #{@epilogue}"
    when "block"
      s[1..-1].each { |y| stmt(y) }
    when "unreachable"
      e "jmp rt_trap_unreachable"
    when "trap"
      e "jmp rt_trap_trap"
    when "nonnull"
      spec, = operand(s[1])
      set_cell(R_X, spec)
      set_imm(R_W, 8)
      call_rt("rt_isnz")
      e "jeq rt_trap_null, A, 0"
    when "bounds"
      bounds_stmt(s)
    when "vastart"
      raise Refused, "va_start in a function without variable arguments" unless @fn.variadic
      d = direct_spec(s[1])
      if d then addr_to("A", d) else word_of(s[1]) end
      e "store A, #{R_D}"
      addr_to("A", [:bp, 2 + 8 * @nparams])
      call_rt("rt_w2b")
    when "vaend", "barrier", "fence", "loc", "likely", "unlikely", "own", "dead", "decl", "scope-end", "eh-state", "eh-state-outer",
         "eh-inline-begin", "eh-inline-end"
    when "vlaalloc"
      dyn_alloc(s[2])
      e "mov B, A"
      d = slot_spec(s[1])
      e "store B, #{R_X}"
      addr_to("A", d)
      e "store A, #{R_D}"
      e "load A, #{R_X}"
      call_rt("rt_w2b")
    when "bfstore", "bfstore.v"
      bfstore(s)
    when "unsupported"
      raise Refused, form_text(s)
    else
      raise Refused, "statement (#{h} ...)"
    end
  end

  # SP lowered by the size operand's bytes and aligned down to 16; the new SP in A
  def dyn_alloc(size)
    word_of(size)
    e "mov B, SP"
    e "sub B, A"
    e "mov A, B"
    call_rt("rt_align16")
    e "mov SP, A"
  end

  # the bool operand of an if into A (0 or 1)
  def cond(x)
    if head_of(x) == "const"
      e "mov A, #{as_int(x[2]) == 0 ? 0 : 1}"
      return
    end
    spec, w = operand(x)
    if w == 1
      addr_to("B", spec)
      e "load A, B"
      e "ne A, 0"
    else
      set_cell(R_X, spec)
      set_imm(R_W, w)
      call_rt("rt_isnz")
    end
  end

  def bounds_stmt(s)
    spec, w = operand(s[1], SCRATCH[0])
    nspec = if s[2].is_a?(String) && !reg?(s[2])
              [:abs, pool(le_bytes(as_int(s[2]), w))]
            else
              operand(s[2], SCRATCH[1])[0]
            end
    # a negative index (its top bit) is out of bounds, else compare unsigned
    addr_to("B", spec)
    e "add B, #{w - 1}"
    e "load A, B"
    e "jge rt_trap_bounds, A, 128"
    set_cell(R_X, spec)
    set_cell(R_Y, nspec)
    set_imm(R_W, w)
    call_rt("rt_cmpu")
    e "jne rt_trap_bounds, A, 0"
  end

  # the case and default markers of a switch body, not those of a nested switch
  def case_markers(x, acc)
    return acc unless x.is_a?(Array)
    h = head_of(x)
    if h == "case" || h == "default"
      acc << x
      return acc
    end
    return acc if h == "switch"
    x.each { |y| case_markers(y, acc) }
    acc
  end

  def switch_stmt(s)
    spec, w = operand(s[1], SCRATCH[3])
    body = s.find { |y| head_of(y) == "body" }
    marks = case_markers(body[1..-1], [])
    @case_labels ||= {}
    lbrk = new_label
    dflt = nil
    marks.each do |m|
      l = new_label
      @case_labels[m.object_id] = l
      if head_of(m) == "default"
        dflt = l
        next
      end
      c = m[1]
      v = head_of(c) == "const" ? as_int(c[2]) : as_int(c)
      bytes = le_bytes(v, w)
      nxt = new_label
      addr_to("B", spec)
      bytes.each_with_index do |b, i|
        e "load A, B"
        e "jne #{nxt}, A, #{b}"
        e "add B, 1" if i < w - 1
      end
      e "jmp #{l}"
      e "#{nxt}:"
    end
    e "jmp #{dflt || lbrk}"
    @loops << [:switch, lbrk]
    body[1..-1].each { |y| stmt(y) }
    @loops.pop
    e "#{lbrk}:"
  end

  # ---------------------------------------------------------------- rvalues

  BIN = { "wadd" => "rt_add", "nadd" => "rt_add", "wsub" => "rt_sub", "nsub" => "rt_sub", "wmul" => "rt_mul",
          "nmul" => "rt_mul", "and" => "rt_and", "or" => "rt_or", "xor" => "rt_xor" }

  def binop(helper, dst, a, b, w)
    sa, = operand(a, SCRATCH[0])
    sb, = operand(b, SCRATCH[1])
    set_cell(R_D, dst)
    set_cell(R_X, sa)
    set_cell(R_Y, sb)
    set_imm(R_W, w)
    call_rt(helper)
  end

  def ext(dst, wd, src, ws, signed)
    set_cell(R_D, dst)
    set_cell(R_X, src)
    set_imm(R_W, ws)
    set_imm(P_W2, wd)
    set_imm(P_SGN, signed ? 1 : 0)
    call_rt("rt_ext")
  end

  def store_word_a(dst)
    # the word in A, as 8 bytes at dst
    e "mov B, A"
    e "store B, 15"
    set_cell(R_D, dst)
    e "load A, 15"
    call_rt("rt_w2b")
  end

  def rvalue(x, dst, t)
    w = t[1]
    if reg?(x) || x.is_a?(IRSym) || head_of(x) == "const" || head_of(x) == "null"
      spec, sw = operand(x)
      if sw < w
        ext(dst, w, spec, sw, false)
      else
        copy(dst, spec, w)
      end
      return
    end
    h = head_of(x)
    case h
    when "load", "load.v"
      lt = parse_type(x[1])
      d = direct_spec(x[2])
      if d
        copy(dst, d, lt[1])
      else
        word_of(x[2])
        e "mov B, A"
        addr_to("C", dst)
        copy_bc(lt[1])
      end
    when *BIN.keys
      binop(BIN[h], dst, x[2], x[3], parse_type(x[1])[1])
    when "wneg"
      binop("rt_sub", dst, ["null", "x"], x[2], parse_type(x[1])[1])
    when "not"
      ot = parse_type(x[1])
      spec, = operand(x[2])
      if ot[3] == :bool
        addr_to("B", spec)
        e "load A, B"
        e "eq A, 0"
        addr_to("C", dst)
        e "store A, C"
      else
        set_cell(R_D, dst)
        set_cell(R_X, spec)
        set_imm(R_W, ot[1])
        call_rt("rt_not")
      end
    when "eq", "ne", "lt.s", "lt.u", "le.s", "le.u"
      ot = parse_type(x[1])
      raise Refused, "floating point comparison" if ot[0] == :float
      sa, = operand(x[2], SCRATCH[0])
      sb, = operand(x[3], SCRATCH[1])
      set_cell(R_X, sa)
      set_cell(R_Y, sb)
      set_imm(R_W, ot[1])
      call_rt(h.end_with?(".s") ? "rt_cmps" : "rt_cmpu")
      e({ "eq" => "eq A, 1", "ne" => "ne A, 1", "lt.s" => "eq A, 0", "lt.u" => "eq A, 0",
          "le.s" => "ne A, 2", "le.u" => "ne A, 2" }[h])
      addr_to("C", dst)
      e "store A, C"
      (1...w).each { |i| e "mov A, 0"; e "add C, 1"; e "store A, C" }
    when "cdiv", "crem"
      ot = parse_type(x[1])
      sa, = operand(x[2], SCRATCH[0])
      sb, = operand(x[3], SCRATCH[1])
      set_cell(R_X, sa)
      set_cell(R_Y, sb)
      set_imm(R_W, ot[1])
      call_rt(ot[2] ? "rt_sdiv" : "rt_udiv")
      copy(dst, [:abs, h == "cdiv" ? HQ : HR], ot[1])
    when "cshl", "cshr"
      ot = parse_type(x[1])
      cs, cw = operand(x[3], SCRATCH[1])
      set_cell(R_X, cs)
      set_imm(R_W, cw)
      call_rt("rt_b2wc")
      e "jge rt_trap_shift, A, #{8 * ot[1]}"
      e "store A, #{P_CNT}"
      sa, = operand(x[2], SCRATCH[0])
      set_cell(R_D, dst)
      set_cell(R_X, sa)
      set_imm(R_W, ot[1])
      set_imm(P_SGN, ot[2] ? 1 : 0)
      call_rt(h == "cshl" ? "rt_shl" : "rt_shr")
    when "iconv", "i2p", "p2i", "bitcast"
      to = parse_type(x[1])
      ft = op_type(x[2])
      raise Refused, "floating point conversion" if to[0] == :float || ft[0] == :float
      spec, sw = operand(x[2])
      if to[3] == :bool && ft[3] != :bool
        set_cell(R_X, spec)
        set_imm(R_W, sw)
        call_rt("rt_isnz")
        addr_to("C", dst)
        e "store A, C"
      else
        ext(dst, to[1], spec, sw, ft[0] == :int && ft[2])
      end
    when "offset"
      binop("rt_add", dst, x[1], ["const", "long", x[2]], 8)
    when "index"
      size = x[3]
      ispec, iw = operand(x[2], SCRATCH[1])
      ext([:abs, SCRATCH[2]], 8, ispec, iw, true)
      unless size.is_a?(String) && !reg?(size) && as_int(size) == 1
        sspec = size.is_a?(String) && !reg?(size) ? [:abs, pool(le_bytes(as_int(size), 8))] : operand(size, SCRATCH[3])[0]
        set_cell(R_D, [:abs, SCRATCH[2]])
        set_cell(R_X, [:abs, SCRATCH[2]])
        set_cell(R_Y, sspec)
        set_imm(R_W, 8)
        call_rt("rt_mul")
      end
      bspec, = operand(x[1], SCRATCH[0])
      set_cell(R_D, dst)
      set_cell(R_X, bspec)
      set_cell(R_Y, [:abs, SCRATCH[2]])
      set_imm(R_W, 8)
      call_rt("rt_add")
    when "pdiff"
      binop("rt_sub", [:abs, SCRATCH[2]], x[1], x[2], 8)
      size = x[3]
      if size.is_a?(String) && !reg?(size) && as_int(size) == 1
        copy(dst, [:abs, SCRATCH[2]], 8)
      else
        sspec = size.is_a?(String) && !reg?(size) ? [:abs, pool(le_bytes(as_int(size), 8))] : operand(size, SCRATCH[3])[0]
        set_cell(R_X, [:abs, SCRATCH[2]])
        set_cell(R_Y, sspec)
        set_imm(R_W, 8)
        call_rt("rt_sdiv")
        copy(dst, [:abs, HQ], 8)
      end
    when "call"
      call(x, dst, t)
    when "alloca"
      dyn_alloc(x[1])
      store_word_a(dst)
    when "vaarg"
      vt = parse_type(x[1])
      raise Refused, "va_arg of a floating point value" if vt[0] == :float
      # the va_list holds the address of the next argument cell group
      d = direct_spec(x[2])
      if d then addr_to("A", d) else word_of(x[2]) end
      e "store A, 15"
      e "store A, #{R_X}"
      call_rt("rt_b2w")
      e "mov B, A"
      e "store A, 14"
      addr_to("C", dst)
      copy_bc(vt[1])
      e "load A, 15"
      e "store A, #{R_D}"
      e "load A, 14"
      e "add A, 8"
      call_rt("rt_w2b")
    when "cadd", "csub", "cmul", "cneg"
      raise Refused, "checked arithmetic (#{h}); build the IR without NFCXX_IR_OVERFLOW=trap"
    when "fadd", "fsub", "fmul", "fdiv", "fneg", "cf2i", "i2f", "u2f", "fconv", "lt.f", "le.f"
      raise Refused, "floating point (#{h})"
    when "bfload", "bfload.v"
      bfload(x, dst, t)
    when "rdtsc"
      raise Refused, "rdtsc"
    when "unsupported"
      raise Refused, form_text(x)
    else
      raise Refused, "rvalue (#{h} ...)"
    end
  end

  # [dst] = [src] shifted by the constant n (below 8 w)
  def shift_const(dst, src, w, n, left, arith)
    set_cell(R_D, dst)
    set_cell(R_X, src)
    set_imm(R_W, w)
    set_imm(P_CNT, n)
    set_imm(P_SGN, arith ? 1 : 0)
    call_rt(left ? "rt_shl" : "rt_shr")
  end

  # the UNIT bytes of a bit-field's storage unit into the scratch cells at sc; the unit's address word stays in the
  # cell SCRATCH[4] (for bfstore)
  def bf_unit(addr, unit, sc)
    d = direct_spec(addr)
    if d then addr_to("A", d) else word_of(addr) end
    e "store A, #{SCRATCH[4]}"
    e "mov B, A"
    e "mov C, #{sc}"
    copy_bc(unit)
  end

  # (bfload T UNIT ADDR BOFF WIDTH): the field's bits moved to the top of the unit, then down, with the sign of T
  def bfload(x, dst, t)
    ft = parse_type(x[1])
    unit = as_int(x[2]); boff = as_int(x[4]); width = as_int(x[5])
    sc = SCRATCH[2]
    bf_unit(x[3], unit, sc)
    signed = ft[2] && ft[3] != :bool
    shift_const([:abs, sc], [:abs, sc], unit, 8 * unit - boff - width, true, false)
    shift_const([:abs, sc], [:abs, sc], unit, 8 * unit - width, false, signed)
    ext(dst, t[1], [:abs, sc], unit, signed)
  end

  # (bfstore T UNIT ADDR BOFF WIDTH VALUE): unit = (unit & ~mask) | ((value << BOFF) & mask)
  def bfstore(s)
    unit = as_int(s[2]); boff = as_int(s[4]); width = as_int(s[5])
    vspec, vw = operand(s[6], SCRATCH[1])
    v = SCRATCH[3]
    ext([:abs, v], unit, vspec, vw, false)
    shift_const([:abs, v], [:abs, v], unit, boff, true, false)
    mask = ((1 << width) - 1) << boff
    set_cell(R_D, [:abs, v]); set_cell(R_X, [:abs, v])
    set_cell(R_Y, [:abs, pool(le_bytes(mask, unit))]); set_imm(R_W, unit)
    call_rt("rt_and")
    sc = SCRATCH[2]
    bf_unit(s[3], unit, sc)
    set_cell(R_D, [:abs, sc]); set_cell(R_X, [:abs, sc])
    set_cell(R_Y, [:abs, pool(le_bytes(~mask, unit))]); set_imm(R_W, unit)
    call_rt("rt_and")
    set_cell(R_D, [:abs, sc]); set_cell(R_X, [:abs, sc]); set_cell(R_Y, [:abs, v]); set_imm(R_W, unit)
    call_rt("rt_or")
    e "load C, #{SCRATCH[4]}"
    e "mov B, #{sc}"
    copy_bc(unit)
  end

  # (call TYPE CALLEE [(variadic N)] ARG*); dst nil discards the result
  def call(x, dst, t)
    callee = x[2]
    # an aggregate argument is (byval TYPE ADDR): the caller's copy, passed by its address
    args = x[3..-1].reject { |a| head_of(a) == "variadic" }.map { |a| %w[byval sret].include?(head_of(a)) ? a[2] : a }
    if callee.is_a?(IRSym) && callee.sig == "&" && INTRINSICS.include?(resolve(callee.name))
      return intrinsic(resolve(callee.name), args, dst, t)
    end
    n = args.length
    area = (8 * n + 15) / 16 * 16   # the argument area keeps SP 16-aligned
    e "sub SP, #{area}" if n > 0
    args.each_with_index do |a, i|
      spec, w = operand(a, SCRATCH[0])
      addr_to("B", spec)
      e "mov C, SP"
      e "add C, #{8 * i}" if i > 0
      copy_bc(w)
    end
    l = new_label
    if callee.is_a?(IRSym) && callee.sig == "&" && @null_fns[resolve(callee.name)]
      # a weak reference to an absent function: the call is a call through null
      e "jmp rt_trap_null"
    elsif callee.is_a?(IRSym) && callee.sig == "&"
      f = @reach_fns[resolve(callee.name)]
      raise BadIR, "call of unknown #{callee.name}" unless f
      e "mov D, #{l}"
      e "sub SP, 1"
      e "store D, SP"
      e "jmp #{f.label}"
    else
      word_of(callee)
      e "load A, A"
      e "mov D, #{l}"
      e "sub SP, 1"
      e "store D, SP"
      e "jmp A"
    end
    e "#{l}:"
    e "add SP, #{area}" if n > 0
    copy(dst, [:abs, RV], t[1]) if dst && t && t[1] > 0
  end

  def intrinsic(name, args, dst, t)
    case name
    when "__elvm_putc"
      spec, = operand(args[0])
      addr_to("B", spec)
      e "load A, B"
      e "putc A"
    when "__elvm_getc"
      e "getc A"
      if dst
        addr_to("C", dst)
        e "store A, C"
        e "mov A, 0"
        (t[1] - 1).times { e "add C, 1"; e "store A, C" }
      end
    when "__elvm_exit"
      e "exit"
    when "__elvm_heap_base"
      if dst
        e "mov A, _heap"
        store_word_a(dst)
      end
    when "__elvm_print_exit"
      copy(dst, [:abs, pool(le_bytes(@print_exit ? 1 : 0, t[1]))], t[1]) if dst
    when "__elvm_dtors"
      @reach_fns.values.select(&:dtor).sort_by(&:dtor).reverse.each do |f|
        call(["call", "void", IRSym.new("&", f.name)], nil, nil)
      end
    end
  end

  # ---------------------------------------------------------------- the whole program

  def emit
    reach
    layout_data
    @reach_fns.values.each_with_index { |f, i| f.label = "F#{i}" }
    text = []
    # the entry: stack, constructors, main, then __elvm_finish (the runtime: atexit, destructors, exit) or exit
    e "main:"
    e "mov SP, #{@stack_top / 16 * 16}"
    e "mov BP, SP"
    @fn = FnDef.new
    @fn.name = "(entry)"
    @regs = {}
    @slots = {}
    @reach_fns.values.select(&:ctor).sort_by(&:ctor).each do |f|
      call(["call", "void", IRSym.new("&", f.name)], nil, nil)
    end
    main = @fns["main"]
    margs = main.params.length
    # main(argc, argv): argc 1, argv {"elvm", NULL}
    if margs > 0
      name = pool("elvm".bytes + [0])
      argv = pool(le_bytes(name, 8) + [0] * 8)
      vals = [le_bytes(1, 8), le_bytes(argv, 8)] + [[0] * 8] * [margs - 2, 0].max
      e "sub SP, #{(8 * margs + 15) / 16 * 16}"
      e "mov C, SP"
      vals.flatten.first(8 * margs).each { |b| e "mov A, #{b}"; e "store A, C"; e "add C, 1" }
    end
    l = new_label
    e "mov D, #{l}"
    e "sub SP, 1"
    e "store D, SP"
    e "jmp #{main.label}"
    e "#{l}:"
    e "add SP, #{(8 * margs + 15) / 16 * 16}" if margs > 0
    if @fns.key?("__elvm_finish")
      # the result of main (an int) is already in the return cells; pass it on
      e "sub SP, 8"
      e "mov C, SP"
      8.times { |i| e "load A, #{RV + i}"; e "store A, C"; e "add C, 1" }
      l = new_label
      e "mov D, #{l}"
      e "sub SP, 1"
      e "store D, SP"
      e "jmp #{@fns["__elvm_finish"].label}"
      e "#{l}:"
    end
    e "exit"
    @reach_fns.each_value { |f| emit_fn(f) }
    text = @out
    @out = []
    # the data: the fixed cells, the objects, the function table, the pool
    data = [".data"]
    DATA_BASE.times { data << ".long 0" }
    at = DATA_BASE
    @reach_objs.each_value do |g|
      while at < g.addr
        data << ".long 0"
        at += 1
      end
      data << "# #{g.name}"
      b = object_bytes(g)
      b = [0] if b.empty?
      b.each { |x| data << ".long #{x}" }
      at += b.length
    end
    raise BadIR, "data layout mismatch" unless at + @fntab.length == @fntab_end
    @reach_fns.each_value { |f| data << ".long #{f.label}" }
    @pool_order.each { |b| b.each { |x| data << ".long #{x}" } }
    data << "_heap:"
    data << ".long 0"
    [".text"] + text + helpers + data
  end
end

def main(argv)
  print_exit = false
  stack_top = 16777200
  files = []
  i = 0
  while i < argv.length
    a = argv[i]
    if a == "--print-exit"
      print_exit = true
    elsif a == "--stack-top"
      i += 1
      stack_top = argv[i].to_i
    else
      files << a
    end
    i += 1
  end
  if files.empty?
    $stderr.puts "usage: pathb-eir-emit.rb [--print-exit] [--stack-top N] A.ir [B.ir ...]"
    return 1
  end
  prog = Program.new(print_exit, stack_top)
  begin
    files.each_with_index do |f, idx|
      text = f == "-" ? $stdin.read : File.open(f, "rb") { |io| io.read }
      prog.load_module(text, idx)
    end
    lines = prog.emit
  rescue Refused => ex
    $stderr.puts "pathb-eir-emit: refused: #{ex.message}"
    return 3
  rescue BadIR => ex
    $stderr.puts "pathb-eir-emit: bad IR: #{ex.message}"
    return 1
  end
  $stdout.write(lines.join("\n") + "\n")
  0
end

exit(main(ARGV))
