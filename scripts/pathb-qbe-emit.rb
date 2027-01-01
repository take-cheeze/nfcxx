# Path B stage 3: emit QBE IL from the nfcxx mid-level IR text (docs/notes/pathb-stage2.md, sections 6 and 7).
#
# Usage: scripts/mrb.rb scripts/pathb-qbe-emit.rb [--safe] [FILE.ir | -]   QBE IL on stdout (reads stdin for '-' or no argument)
#          --safe: the checks of -fsafe-pointers (docs/notes/safe-pointers.md)
#          --string-data (before --extern-data-got and the flags after it): string data as `b "..."` items
#          --dispatch-tables (after --string-data): mrbbc's two dispatchers as tables of functions (emit_dispatch_table)
#        scripts/mrb.rb scripts/pathb-qbe-emit.rb --append-weak IL.ssa ASM.s [TARGET]
#                                                              append `.weak` lines for the IR (weak) definitions
#
# Exit status:
#   0  the module was emitted
#   3  refused: the IR has a node, type or marker this emitter does not handle; the reason is on stderr
#   1  error: malformed IR text, or an IR format older than this emitter (rebuild the harness)
#
# The emitter never guesses. Anything it does not know is a refusal, never silently dropped. Checked IR operations
# (cdiv, crem, cshl, cshr, wshl, cf2i, cadd, csub, cmul, cneg, bounds, nonnull, unreachable) become a compare and a branch
# to one shared abort block that calls abort(). Registers are stack slots; QBE's own promotion turns them back into
# SSA temporaries. Scalar sizes assume LP64 (int 4, long 8, pointers 8), which is what the x86-64 Linux target uses.
#
# This is a line-by-line port of the Python original (tests/mruby/oracle/pathb-qbe-emit.py, deleted; the oracle port is tests/mruby/oracle/pathb-qbe-emit.rb) to mruby; the output,
# the messages on stderr and the exit status are identical (tests/mruby/run.sh compares them). Notes on the port:
#   - mruby has no Regexp: the three patterns of the original are character checks (as_int, reg?, qname?).
#   - Integer constants go up to 2**64 - 1, so an mruby that runs it needs mruby-bigint (scripts/mruby-tool-config.rb).
#   - Python's repr(float) (the shortest digits that read back the same double) is rebuilt in py_float_repr with
#     exact bigint arithmetic, because mruby's own float formatting prints at most 15 significant digits.
#   - A Python tuple prints as (a, b) in messages, so types (Arrays here) print with tyrepr.
#   - Strings are byte strings. The Python original reads the IR as latin-1 and writes stderr as UTF-8, which
#     u8() reproduces for the messages.

class Refused < StandardError; end   # a node this emitter does not handle (exit status 3)
class BadIR < StandardError; end     # malformed IR text or an unknown IR format (exit status 1)

# ------------------------------------------------------------------ Python formatting helpers

# repr() of a str (single quotes unless the text has ' and no ").
def py_str_repr(s)
  q = (s.index("'") && !s.index('"')) ? '"' : "'"
  out = q.dup
  s.each_byte do |c|
    ch = c.chr
    if ch == q || ch == "\\"
      out << "\\" << ch
    elsif c == 10
      out << "\\n"
    elsif c == 13
      out << "\\r"
    elsif c == 9
      out << "\\t"
    elsif c < 32 || (c >= 127 && c <= 160) || c == 173
      out << "\\x" << (c < 16 ? "0" : "") << c.to_s(16)
    else
      out << ch
    end
  end
  out << q
  out
end

# repr() of a form (list, atom, IRStr, IRSym) as Python prints it.
def pyrepr(x)
  if x.is_a?(Array)
    "[" + x.map { |y| pyrepr(y) }.join(", ") + "]"
  elsif x.is_a?(IRSym)
    "(" + py_str_repr(x.sig) + ", " + py_str_repr(x.name) + ")"
  elsif x.is_a?(IRStr)
    py_str_repr(x.to_s)
  elsif x.is_a?(String)
    py_str_repr(x)
  else
    x.to_s
  end
end

# repr() of a type, which is a Python tuple of strings, ints, bools, None and nested types.
def tyrepr(t)
  if t.nil?
    "None"
  elsif t == true
    "True"
  elsif t == false
    "False"
  elsif t.is_a?(Array)
    "(" + t.map { |y| tyrepr(y) }.join(", ") + (t.length == 1 ? "," : "") + ")"
  elsif t.is_a?(String)
    py_str_repr(t)
  else
    t.to_s
  end
end

# str((ty,)): a one-element tuple holding a type.
def ty1(t)
  "(" + tyrepr(t) + ",)"
end

# Latin-1 text to UTF-8, for stderr (the original's sys.stderr is UTF-8).
def u8(s)
  return s unless s.bytes.any? { |c| c >= 128 }
  out = "".b
  s.each_byte do |c|
    if c < 128
      out << c.chr
    else
      out << (0xc0 | (c >> 6)).chr << (0x80 | (c & 0x3f)).chr
    end
  end
  out
end

# ---- float repr
#
# Python's repr(float): the shortest decimal that reads back as the same double (the closest one if several).
# Built from exact integer arithmetic: for 1..17 digits, round the exact value to that many digits and check
# that it parses back to the same double.

def float_bits(v)
  bits = 0
  [v].pack("E").unpack("C*").reverse.each { |b| bits = bits * 256 + b }
  bits
end

# [digits, k] with v = d.ddd * 10**k, for a finite v > 0.
def shortest_digits(v)
  bits = float_bits(v)
  ex = (bits >> 52) & 0x7ff
  frac = bits & ((1 << 52) - 1)
  if ex == 0
    m = frac
    e2 = -1074
  else
    m = frac | (1 << 52)
    e2 = ex - 1075
  end
  n = m
  d = 1
  if e2 >= 0
    n = m << e2
  else
    d = 1 << (-e2)
  end
  k = ((m.to_s(2).length + e2 - 1) * 0.30102999566398).floor
  while (k >= 0 ? n >= d * (10**(k + 1)) : n * (10**(-(k + 1))) >= d)
    k += 1
  end
  while (k >= 0 ? n < d * (10**k) : n * (10**(-k)) < d)
    k -= 1
  end
  p = 1
  while p <= 17
    s = p - 1 - k
    num = n
    den = d
    if s >= 0
      num = n * (10**s)
    else
      den = d * (10**(-s))
    end
    q, r = num.divmod(den)
    q += 1 if 2 * r > den || (2 * r == den && q.odd?)
    cands = [q]
    if !(parse_float_digits(q, k - (p - 1)) == v)
      cands = [q + 1, q - 1].sort_by { |c| (c * den - num).abs }
    end
    cands.each do |c|
      next if c <= 0
      if parse_float_digits(c, k - (p - 1)) == v
        digs = c.to_s
        exp10 = k + (digs.length - p)
        digs = digs[0, digs.length - 1] while digs.length > 1 && digs.getbyte(digs.length - 1) == 48
        return [digs, exp10]
      end
    end
    p += 1
  end
  raise "float repr: no 17-digit decimal reads back"
end

def parse_float_digits(c, e)
  dec_to_double(c, e)
end

def py_float_repr(v)
  return "nan" if v.nan?
  return (v > 0 ? "inf" : "-inf") unless v.finite?
  neg = v < 0 || (v == 0 && 1.0 / v < 0)
  v = -v if neg
  return (neg ? "-0.0" : "0.0") if v == 0
  digs, k = shortest_digits(v)
  if k + 1 <= -4 || k + 1 > 16
    body = digs[0, 1] + (digs.length > 1 ? "." + digs[1, digs.length - 1] : "")
    e = k.abs
    body += "e" + (k < 0 ? "-" : "+") + (e < 10 ? "0" : "") + e.to_s
  elsif k >= 0
    if digs.length <= k + 1
      body = digs + "0" * (k + 1 - digs.length) + ".0"
    else
      body = digs[0, k + 1] + "." + digs[k + 1, digs.length - k - 1]
    end
  else
    body = "0." + "0" * (-k - 1) + digs
  end
  neg ? "-" + body : body
end

# The double nearest to m * 10**e (m >= 0 an Integer), rounded half to even like Python's float(). mruby's own
# String#to_f is not correctly rounded for 17-digit input, so the conversion is done in exact integer arithmetic.
def dec_to_double(m, e)
  return 0.0 if m == 0
  digs = m.to_s.length
  return Float::INFINITY if e + digs > 310
  return 0.0 if e + digs < -330
  n = m
  d = 1
  if e >= 0
    n = m * (10**e)
  else
    d = 10**(-e)
  end
  e2 = n.to_s(2).length - d.to_s(2).length  # floor(log2(n / d)) or one more
  ge = e2 >= 0 ? n >= (d << e2) : (n << (-e2)) >= d
  e2 -= 1 unless ge
  e2 = -1022 if e2 < -1022                   # subnormals share the exponent of the smallest normal
  sh = 52 - e2
  num = n
  den = d
  if sh >= 0
    num = n << sh
  else
    den = d << (-sh)
  end
  q, r = num.divmod(den)
  q += 1 if 2 * r > den || (2 * r == den && q.odd?)
  if q >= (1 << 53)
    q >>= 1
    e2 += 1
  end
  return Float::INFINITY if e2 > 1023
  bits = q < (1 << 52) ? q : ((e2 + 1023) << 52) | (q - (1 << 52))
  bytes = []
  8.times do
    bytes << (bits & 255)
    bits >>= 8
  end
  bytes.pack("C*").unpack("E")[0]
end

# float(str) for the text of a floating constant. Python's grammar: [sign] (digits[.digits][e[sign]digits] |
# inf | infinity | nan); anything else is an error (the original dies with a traceback and status 1).
def py_float(s)
  t = s.strip
  low = t.downcase
  neg = false
  body = low
  if body.start_with?("-")
    neg = true
    body = body[1, body.length - 1]
  elsif body.start_with?("+")
    body = body[1, body.length - 1]
  end
  if body == "inf" || body == "infinity"
    return neg ? -Float::INFINITY : Float::INFINITY
  end
  return 0.0 / 0.0 if body == "nan"
  i = 0
  n = body.length
  digits = ""
  while i < n && body[i] >= "0" && body[i] <= "9"
    digits << body[i]
    i += 1
  end
  fraclen = 0
  if i < n && body[i] == "."
    i += 1
    while i < n && body[i] >= "0" && body[i] <= "9"
      digits << body[i]
      fraclen += 1
      i += 1
    end
  end
  ok = digits.length > 0
  ex = 0
  if ok && i < n && body[i] == "e"
    i += 1
    eneg = false
    if i < n && (body[i] == "+" || body[i] == "-")
      eneg = body[i] == "-"
      i += 1
    end
    edigits = ""
    while i < n && body[i] >= "0" && body[i] <= "9"
      edigits << body[i]
      i += 1
    end
    ok = edigits.length > 0
    ex = edigits.to_i
    ex = -ex if eneg
  end
  raise "ValueError: could not convert string to float: #{py_str_repr(s)}" unless ok && i == n
  v = dec_to_double(digits.to_i, ex - fraclen)
  neg ? v * -1.0 : v   # (-v would lose the sign of a zero)
end

# ------------------------------------------------------------------ reading the IR text

# A double-quoted string. codes holds one integer per character (latin-1, or more for a large octal escape).
class IRStr
  attr_reader :codes

  def initialize(codes)
    @codes = codes
  end

  def to_s
    s = "".b
    @codes.each { |c| s << (c & 255).chr }
    s
  end
end

# A sigil and a quoted name: $"x" (slot), @"x" (static object), &"f" (function).
class IRSym
  attr_reader :sig, :name

  def initialize(sig, name)
    @sig = sig
    @name = name
  end
end

# str.isspace() for a latin-1 character
def space_byte?(c)
  (c >= 9 && c <= 13) || (c >= 28 && c <= 32) || c == 0x85 || c == 0xa0
end

def read_string(text, i)
  out = []
  i += 1
  n = text.bytesize
  while true
    raise BadIR, "unterminated string in IR" if i >= n
    c = text.getbyte(i)
    if c == 34
      return [out, i + 1]
    end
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

def octal?(c)
  c >= 48 && c <= 55
end

# Grammar delimiters are immutable and never appear in the parsed forms.
# Share them between tokens and comparisons instead of allocating per use.
IR_OPEN_PAREN = "(".freeze
IR_CLOSE_PAREN = ")".freeze

def tokenize(text)
  toks = []
  i = 0
  n = text.bytesize
  while i < n
    c = text.getbyte(i)
    if space_byte?(c)
      i += 1
    elsif c == 40 || c == 41
      toks << (c == 40 ? IR_OPEN_PAREN : IR_CLOSE_PAREN)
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

# The list of top-level forms. A form is an Array, or an atom (String, IRStr, IRSym).
def parse_forms(toks)
  stack = [[]]
  toks.each do |t|
    if t.is_a?(String) && t == IR_OPEN_PAREN
      stack << []
    elsif t.is_a?(String) && t == IR_CLOSE_PAREN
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

# Semantic layouts are checker contracts, not ABI classification. Keep this
# validator in sync in the standalone checker, QBE emitter, and emitter oracle.
class BorrowLayouts
  PRIMITIVES = {'bool'=>1, 'char'=>1, 'signed_char'=>1, 'unsigned_char'=>1,
                'short'=>2, 'unsigned_short'=>2, 'int'=>4, 'unsigned_int'=>4,
                'long'=>8, 'unsigned_long'=>8, 'long_long'=>8, 'unsigned_long_long'=>8,
                'float'=>4, 'double'=>8}

  def initialize(forms, bad, refused)
    @bad = bad
    @refused = refused
    @raw = {}
    @resolved = {}
    forms.each do |f|
      next unless head(f) == 'borrow-layout'
      raise @bad, 'borrow-layout form' unless f.length >= 4
      raise @refused, 'semantic layouts currently require struct types' unless head(f[1]) == 'struct'
      k = key(f[1])
      raise @bad, "duplicate semantic layout #{k[1]}" if @raw.key?(k)
      @raw[k] = f
    end
    @raw.each_key { |k| resolve(k, []) }
  end

  def head(x)
    x.is_a?(Array) ? x[0] : nil
  end

  def key(ty)
    return nil unless head(ty) == 'struct'
    raise @bad, 'semantic layout type form' unless ty.length == 2 && ty[1].is_a?(IRStr) && !ty[1].to_s.empty?
    ['struct', ty[1].to_s]
  end

  def number(x)
    unless x.is_a?(String) && !x.empty? && x.bytes.all? { |c| c >= 48 && c <= 57 }
      raise @bad, 'semantic layout requires nonnegative integer constants'
    end
    x.to_i
  end

  def lookup(ty)
    k = key(ty)
    k ? @resolved[k] : nil
  end

  # The pointer members of a value of TY that a loaded source may name, at any depth, as {offset => pointee type}: its
  # pointer fields and reference members, and the pointer members of its unions (union-of fields and union objects),
  # whose bytes a scalar member may hold instead. Not elements of arrays.
  def loaded_pointers(ty)
    desc = begin
      field_type(ty, [])
    rescue @bad, @refused
      nil
    end
    return {} unless desc
    found = {}
    pointee = ->(t) { head(t) == 'const' && t.length == 2 ? t[1] : t }
    desc[:objects].each do |o, k|
      next unless @raw[k]
      @raw[k].drop(4).each do |field|
        at = o + number(field[2])
        t = field[3]
        if head(t) == 'ptr' && t.length == 2
          found[at] ||= pointee.call(t[1])
        elsif head(t) == 'union-of'
          t.drop(3).each { |alt| found[at] ||= pointee.call(alt[1]) if head(alt) == 'ptr' && alt.length == 2 }
        end
      end
    end
    found.select { |at, _| at % 8 == 0 && at + 8 <= desc[:size] }
  end

  # The pointee type of the pointer member at byte OFF of a value of TY that a loaded source may name, or nil.
  def pointer_type(ty, off)
    loaded_pointers(ty)[off]
  end

  def out_pointer_type(ty, off)
    if head(ty) == 'ptr' && ty.length == 2
      return nil unless off == 0
      return head(ty[1]) == 'const' && ty[1].length == 2 ? ty[1][1] : ty[1]
    end
    pointer_type(ty, off)
  end

  def field_type(ty, visiting)
    if ty.is_a?(String) && PRIMITIVES.key?(ty)
      n = PRIMITIVES[ty]
      return {size: n, align: n, used: (0...n).to_a, objects: [], pointers: []}
    end
    if head(ty) == 'ptr'
      raise @bad, 'semantic pointer field type' unless ty.length == 2
      return {size: 8, align: 8, used: (0...8).to_a, objects: [], pointers: [0]}
    end
    if head(ty) == 'array'
      raise @bad, 'semantic array field type' unless ty.length == 3
      count = number(ty[1])
      elem = field_type(ty[2], visiting)
      n = elem[:size]
      raise @refused, 'semantic arrays need 1 to 4096 bytes' unless count > 0 && count * n <= 4096
      return {size: count * n, align: elem[:align],
              used: (0...count).flat_map { |i| elem[:used].map { |b| i * n + b } },
              objects: (0...count).flat_map { |i| elem[:objects].map { |o, t| [i * n + o, t] } },
              pointers: (0...count).flat_map { |i| elem[:pointers].map { |o| i * n + o } }}
    end
    if head(ty) == 'union-of'
      # (union-of SIZE ALIGN ALT...): zero or more alternatives overlapping at offset 0. No byte is required (the active member
      # is not known statically, so the bytes are padding to a whole-object borrow, except as below), but each alternative's
      # subobjects may be borrowed, and such a borrow requires that alternative's own fields.
      raise @bad, 'semantic union field type' unless ty.length >= 3
      size = number(ty[1])
      align = number(ty[2])
      unless size > 0 && size <= 4096 && align > 0 && align <= 4096 && (align & (align - 1)) == 0 && size % align == 0
        raise @bad, 'invalid semantic union size/alignment'
      end
      objects = []
      scalar = ty.length > 3
      ty.drop(3).each do |alt|
        desc = field_type(alt, visiting)
        raise @bad, 'semantic union member exceeds its union' if desc[:size] > size
        raise @refused, 'unaligned semantic fields are unsupported' if align < desc[:align]
        objects.concat(desc[:objects])
        scalar &&= (alt.is_a?(String) || head(alt) == 'ptr') && desc[:size] == size
      end
      # When every alternative is a scalar that fills the union (an int64_t, a double and a pointer), whichever member is
      # active holds every byte, so the bytes are required as a scalar field's are.
      return {size: size, align: align, used: scalar ? (0...size).to_a : [], objects: objects, pointers: []}
    end
    k = key(ty)
    raise @refused, 'unsupported semantic field type' unless k
    resolve(k, visiting)
  end

  def resolve(k, visiting)
    raise @bad, "cyclic semantic layout #{k[1]}" if visiting.include?(k)
    return @resolved[k] if @resolved.key?(k)
    raise @bad, "unknown semantic layout #{k[1]}" unless @raw.key?(k)
    f = @raw[k]
    size = number(f[2])
    align = number(f[3])
    unless size > 0 && size <= 4096 && align > 0 && align <= 4096 && (align & (align - 1)) == 0 && size % align == 0
      raise @bad, "invalid semantic size/alignment for #{k[1]}"
    end
    names = {}
    ranges = []
    bits = {} # byte => the mask of its bits that are a bit-field's
    ends = 0 # where the last field ends: the least data size of the struct as a base
    used = []
    pointers = []
    objects = [[0, k]]
    f.drop(4).each do |field|
      unless head(field) == 'field' && (field.length == 4 || field.length == 5) && field[1].is_a?(IRStr) && !field[1].to_s.empty?
        raise @bad, 'semantic field form'
      end
      name = field[1].to_s
      raise @bad, "duplicate semantic field #{name}" if names[name]
      names[name] = true
      off = number(field[2])
      if head(field[3]) == 'bits'
        # (bits BIT WIDTH): a bit-field, WIDTH bits from bit BIT (0 to 7, the least significant first) of the byte at the field's
        # offset. Bit-fields may share a byte but no bit; no other field lies in a byte that holds a bit of one.
        raise @bad, 'semantic bit-field type' unless field[3].length == 3 && field.length == 4
        bit = number(field[3][1])
        width = number(field[3][2])
        raise @bad, "invalid semantic bit-field #{name}" unless bit < 8 && width > 0 && width <= 64
        n = (bit + width + 7) / 8
        raise @bad, "semantic field #{name} exceeds its object" if off + n > size
        if ranges.any? { |o, len| off < o + len && o < off + n }
          raise @refused, 'overlapping semantic fields are unsupported'
        end
        (0...n).each do |i|
          lo = i == 0 ? bit : 0
          hi = bit + width - 8 * i
          hi = 8 if hi > 8
          mask = ((1 << hi) - 1) & ~((1 << lo) - 1)
          have = bits[off + i] || 0
          raise @refused, 'overlapping semantic fields are unsupported' if have & mask != 0
          used << off + i if have == 0
          bits[off + i] = have | mask
        end
        ends = off + n if off + n > ends
        next
      end
      desc = field_type(field[3], visiting + [k])
      n = desc[:size]
      raise @bad, "semantic field #{name} exceeds its object" if off + n > size
      raise @refused, 'unaligned semantic fields are unsupported' if off % desc[:align] != 0 || align < desc[:align]
      # The least size of this struct as a base whose tail padding is reused: where its last value ends, a struct field
      # counting as far as its own values go.
      last = key(field[3]) ? desc[:data] : n
      if field.length == 5
        # (field "<base0>" OFF (struct "B") DATA): a base class whose tail padding a later field reuses (the Itanium ABI
        # does so for a non-POD base). The object holds the first DATA bytes of a B only: every value of B ends within
        # them, so what is cut off is padding of B, and the bytes after them are the later fields'.
        data = number(field[4])
        unless key(field[3]) && data > 0 && data < n && data >= desc[:data]
          raise @bad, "semantic field #{name} has a data size that is not its type's"
        end
        n = data
        last = data
        desc[:objects].each do |o, kk|
          next unless o + @resolved[kk][:size] > n
          # An object of T that lies wholly in what is cut off holds nothing (an empty class), and is not described.
          raise @refused, 'overlapping semantic fields are unsupported' if o >= n
        end
      end
      ends = off + last if off + last > ends
      if ranges.any? { |o, len| off < o + len && o < off + n } || (off...off + n).any? { |i| bits.key?(i) }
        raise @refused, 'overlapping semantic fields are unsupported'
      end
      ranges << [off, n]
      used.concat(desc[:used].map { |i| off + i })
      pointers.concat(desc[:pointers].map { |i| off + i })
      objects.concat(desc[:objects].map { |o, ty| [off + o, ty] })
    end
    @resolved[k] = {size: size, align: align, used: used.sort, objects: objects, pointers: pointers.sort, data: ends}
  end
end

# Closed summaries are trusted contracts, not a verification of callee bodies.
# Keep this validator synchronized across the three standalone IR tools.
class BorrowCallEffects
  def initialize(forms, layouts, bad, refused)
    @entries = {}
    forms.each do |f|
      next unless f.is_a?(Array) && f[0] == 'call-effects'
      unless f.length == 7 && f[1].is_a?(IRStr) && !f[1].to_s.empty? &&
             f[2].is_a?(Array) && f[2][0] == 'returns' && f[2].length >= 2 &&
             f[6].is_a?(Array) && f[6][0] == 'args'
        raise bad, 'call-effects form'
      end
      name = f[1].to_s
      raise bad, "duplicate call effects #{name}" if @entries.key?(name)
      unless %w[nothrow may-throw].include?(f[3].is_a?(Array) ? f[3][0] : nil) && (f[3].length == 1 || (f[3].length == 2 && f[3][1] == 'noreturn')) && f[4] == ['noescape'] && [['closed'], ['open']].include?(f[5])
        raise refused, 'call contracts require nothrow or may-throw, noescape, and closed or open effects'
      end
      result = f[2][1]
      # One (from-arg ...) per source the returned pointer may borrow from.
      alias_forms = f[2].drop(2)
      # (into K OFF SOURCE) forms say where a pointer an argument holds after the call points (see below).
      into_forms = alias_forms.select { |g| g.is_a?(Array) && g[0] == 'into' }
      uses_forms = alias_forms.select { |g| g.is_a?(Array) && g[0] == 'uses' }
      held_forms = alias_forms.select { |g| g.is_a?(Array) && g[0] == 'held' }
      # (success zero), (success arg K), (success nonzero): the call succeeded when its integer result is 0, or equals argument K
      # (an int value argument), or its integer or bool result is nonzero: its init and counted-init effects hold only then (stat, fread; see apply_call).
      success_forms = alias_forms.select { |g| g.is_a?(Array) && g[0] == 'success' }
      alias_forms -= into_forms + uses_forms + held_forms + success_forms
      raise bad, 'success contract form' unless success_forms.length <= 1 &&
        success_forms.all? { |g| g == ['success', 'zero'] || g == ['success', 'nonzero'] || (g.length == 3 && g[1] == 'arg' && g[2].is_a?(String)) }
      # (external) alone: the result points into memory that no local storage reaches, a fresh allocation (operator new).
      external_result = alias_forms == [['external']]
      if external_result
        raise bad, 'external result contract form' unless result.is_a?(Array) && result[0] == 'ptr' && result.length == 2
        alias_forms = []
      end
      # (unknown) alone: a pointer the checker does not name (memcpy's copy of its destination).
      unknown_result = alias_forms == [['unknown']]
      if unknown_result
        raise bad, 'unknown result contract form' unless result.is_a?(Array) && result[0] == 'ptr' && result.length == 2
        alias_forms = []
      end
      alias_result = alias_forms[0]
      unless alias_result || external_result || unknown_result || result == 'void' || (result.is_a?(String) && BorrowLayouts::PRIMITIVES.key?(result))
        raise refused, 'call effects support only void or scalar results'
      end
      args = f[6].drop(1)
      # (variadic) last: the tail after the named arguments (scripts/pathb-borrowck.rb, BorrowCallEffects).
      variadic = args.last.is_a?(Array) && args.last.length == 1 && (args.last[0] == 'variadic')
      args = args[0...-1] if variadic
      raise refused, 'variadic calls cannot return aliases' if variadic && f[2].length > 2
      # (init-opt T) is an init argument that may also be null; (keep (ptr T)) is a read of a pointer the callee keeps; (transient void) takes only SQLITE_TRANSIENT (see the checker).
      args = args.each_with_index.map do |arg, i|
        next ['read', arg[1]] if arg.is_a?(Array) && arg[0] == 'position-ref' && arg.length == 2 && arg[1].is_a?(Array) && arg[1][0] == 'struct'
        # (header T): a read of the object's header only (the checker's meaning, scripts/pathb-borrowck.rb); here a read.
        next ['read', arg[1]] if arg.is_a?(Array) && arg[0] == 'header' && arg.length == 2 && arg[1].is_a?(Array) && arg[1][0] == 'struct'
        next ['byval', arg[1]] if arg.is_a?(Array) && arg[0] == 'position' && arg.length == 2 && arg[1].is_a?(Array) && arg[1][0] == 'struct'
        next ['read', arg[1]] if arg.is_a?(Array) && arg[0] == 'keep' && arg.length == 2 && arg[1].is_a?(Array) && arg[1][0] == 'ptr'
        next ['addr', 'void'] if arg.is_a?(Array) && (arg == ['transient', 'void'] || arg == ['manipulator', 'void'])
        next arg unless arg.is_a?(Array) && arg[0] == 'init-opt' && arg.length == 2
        ['init', arg[1]]
      end
      args.each do |arg|
        unless arg.is_a?(Array) && %w[value addr read write advance init consume byval byval-deep cstr span counted counted-init counted-write counted-write-str external].include?(arg[0]) &&
               (%w[counted counted-init counted-write counted-write-str].include?(arg[0]) ? [3, 4] : [2]).include?(arg.length)
          raise bad, 'call argument effect form'
        end
        raise bad, 'call argument effect form' if arg[0] == 'counted-write-str' && arg.length != 3
        ty = arg[1]
        if arg[0] == 'value'
          unless ty.is_a?(String) && BorrowLayouts::PRIMITIVES.key?(ty)
            raise refused, 'value effects require nonpointer scalar arguments'
          end
        elsif %w[cstr counted counted-init counted-write counted-write-str].include?(arg[0])
          # A string or counted access is through a pointer to a one-byte character type; its extent is not in the type.
          raise refused, 'string effects require a character argument' unless %w[char signed_char unsigned_char].include?(ty)
        elsif arg[0] == 'span'
          raise refused, 'span effects require a scalar argument' unless ty.is_a?(String) && BorrowLayouts::PRIMITIVES.key?(ty)
        elsif arg[0] == 'external'
          unless ty == 'void' || (ty.is_a?(String) && BorrowLayouts::PRIMITIVES.key?(ty)) || (ty.is_a?(Array) && ty[0] == 'struct')
            raise refused, 'external effects require scalar, struct or void pointees'
          end
        elsif ty == 'void'
          # A void pointee has no bytes to describe: the callee may only take its address, or reach external memory.
          raise refused, 'void effects require an addr or external argument' unless arg[0] == 'addr'
        elsif ty.is_a?(Array) && ty[0] == 'struct' && !layouts.lookup(ty)
          raise refused, 'call aggregate effects require semantic layouts'
        else
          layouts.field_type(ty, [])
        end
      end
      # A counted argument names the value argument that holds its element count, which must be an integer value.
      args = args.each_with_index.map do |arg, i|
        next arg unless %w[counted counted-init counted-write counted-write-str].include?(arg[0])
        indices = arg.drop(2).map { |k| layouts.number(k) }
        indices.each do |index|
          count = args[index]
          unless count && index != i && count[0] == 'value' &&
                 %w[int unsigned_int long unsigned_long long_long unsigned_long_long].include?(count[1])
            raise refused, 'counted effects require an integer value argument for the count'
          end
        end
        [arg[0], arg[1], *indices]
      end
      # A source of a returned pointer, or of a pointer an argument holds after the call (into, below): (from-arg K OFF
      # KIND) is a range of argument K; (owned K KIND) is memory argument K owns (see below), and its KIND may be addr, a
      # loan that grants no access; (loaded K OFF) is the object that the pointer stored at byte OFF of argument K points
      # into (the element an iterator holds a pointer to). A loaded source takes no loan: the pointer keeps its own.
      # (loaded K OFF exact): the pointer itself, not moved within its object (a single object's pointer).
      loaded_source = lambda do |form|
        raise bad, 'loaded source form' unless form.length == 3 || (form.length == 4 && form[3] == 'exact')
        index = layouts.number(form[1])
        offset = layouts.number(form[2])
        source = args[index]
        unless source && %w[read write advance byval].include?(source[0]) && source[1] != 'void' &&
               (layouts.field_type(source[1], [])[:pointers].include?(offset) || layouts.pointer_type(source[1], offset))
          raise refused, 'loaded sources require a pointer held by a read, write or advance argument'
        end
        {arg: index, offset: offset, width: 0, loaded: true, exact: form.length == 4}
      end
      if alias_result
        alias_result = alias_forms.map do |form|
          owned = form.is_a?(Array) && form[0] == 'owned'
          if form.is_a?(Array) && form[0] == 'loaded' && [3, 4].include?(form.length) && result.is_a?(Array) && result[0] == 'ptr' && result.length == 2
            raise refused, 'a loaded result has no other source' unless alias_forms.length == 1
            next loaded_source.call(form)
          end
          # (owned K KIND (index N)) and (owned K KIND (elem N)): the element of memory argument K owns that the value
          # argument N selects, or element N itself (front()); trusted at calls, see "Disjoint element references".
          pick = owned && form.length == 4 ? form[3] : nil
          unless result.is_a?(Array) && result[0] == 'ptr' && result.length == 2 && form.is_a?(Array) &&
                 (owned ? (form.length == 3 || (form.length == 4 && pick.is_a?(Array) && pick.length == 2 && %w[index elem].include?(pick[0]) && form[2] != 'addr')) :
                          form.length == 4 && form[0] == 'from-arg') &&
                 (%w[shared exclusive].include?(owned ? form[2] : form[-1]) || (owned && form[2] == 'addr'))
            raise bad, 'returned alias contract form'
          end
          kind = owned ? form[2] : form[-1]
          index = layouts.number(form[1])
          offset = owned ? 0 : layouts.number(form[2])
          source = args[index]
          unless source && %w[addr read write advance].include?(source[0])
            raise refused, 'returned aliases require an addr, read or write source argument'
          end
          # An address-only source grants what the caller's place grants: the callee does not access it.
          if kind == 'exclusive' && !%w[addr write advance].include?(source[0])
            raise refused, 'exclusive returned aliases require an addr or write source argument'
          end
          # A pointer to const grants no writes, so its alias is shared.
          pointee = result[1]
          pointee = pointee[1] while pointee.is_a?(Array) && pointee[0] == 'const' && pointee.length == 2
          if !pointee.equal?(result[1]) && !%w[shared addr].include?(kind)
            raise refused, 'returned aliases of const pointees must be shared'
          end
          # An owned result needs no layout of its pointee (a lambda's closure type has none): the alias is the whole argument.
          # An owned source is memory that argument K owns, such as a string's buffer (inline or on the heap). The
          # result keeps the whole argument borrowed, and accesses through it are not tracked, as for external memory.
          # An address-only void source (an opaque object: a union, raw node storage) has no extent to check the range against.
          width = if owned
            source[1] == 'void' ? 0 : layouts.field_type(source[1], [])[:size]
          elsif source == ['addr', 'void']
            0
          else
            pointee == 'void' ? 0 : layouts.field_type(pointee, [])[:size]
          end
          if offset + width > (source[1] == 'void' ? 0 : layouts.field_type(source[1], [])[:size])
            raise refused, 'returned alias range escapes its source argument'
          end
          picked = {}
          if pick
            pointee_size = pointee == 'void' ? 0 : layouts.field_type(pointee, [])[:size]
            raise refused, 'element sources require a sized pointee' unless pointee_size > 0
            at = layouts.number(pick[1])
            if pick[0] == 'index'
              raise refused, 'element sources take a value argument for the index' unless at != index && args[at] && args[at][0] == 'value'
            end
            picked = pick[0] == 'index' ? {index: at, elem_size: pointee_size} : {elem: at, elem_size: pointee_size}
          end
          {arg: index, offset: offset, kind: kind, width: width, owned: owned}.merge(picked)
        end
      elsif result.is_a?(Array) && !external_result && !unknown_result
        raise refused, 'call effects support only void or scalar results'
      end
      # (into K OFF SOURCE): after the call, the pointer at byte OFF of argument K (an init, write or advance argument
      # whose type holds a pointer there) points into SOURCE, an owned or loaded source: vector::begin() initializes an
      # iterator whose element pointer points into the elements the vector owns.
      raise refused, 'into effects describe a void or scalar call' unless into_forms.empty? || !(alias_result || external_result || unknown_result)
      into = into_forms.map do |form|
        raise bad, 'into contract form' unless form.length == 4 && form[3].is_a?(Array) && [1, 3, 4].include?(form[3].length)
        dest = layouts.number(form[1])
        offset = layouts.number(form[2])
        target = args[dest]
        unless target && %w[init write advance].include?(target[0]) && target[1] != 'void' &&
               layouts.field_type(target[1], [])[:pointers].include?(offset)
          raise refused, 'into effects require a pointer held by an init, write or advance argument'
        end
        src = form[3]
        if src == ['external']
          raise refused, 'into effects require a pointer held by an init, write or advance argument' unless layouts.out_pointer_type(target[1], offset)
          source = {arg: nil, offset: 0, kind: 'shared', width: 0, owned: false, external: true}
        elsif src[0] == 'loaded'
          source = loaded_source.call(src)
        elsif src[0] == 'from-arg'
          # (from-arg J OFF2 KIND): the address of byte OFF2 of argument J itself (a constructor binding a reference member
          # to its argument), the object the member points to; the caller lends that place for as long as the pointer lives.
          raise bad, 'into contract form' unless src.length == 4 && %w[shared exclusive].include?(src[3])
          index = layouts.number(src[1])
          at = layouts.number(src[2])
          arg = args[index]
          raise refused, 'returned aliases require an addr, read or write source argument' unless arg && %w[addr read write cstr].include?(arg[0])
          raise refused, 'exclusive returned aliases require an addr or write source argument' if src[3] == 'exclusive' && %w[read cstr].include?(arg[0])
          pointee = layouts.out_pointer_type(target[1], offset)
          raise refused, 'into effects require a pointer held by an init, write or advance argument' unless pointee
          width = pointee == 'void' ? 0 : layouts.field_type(pointee, [])[:size]
          if arg[1] == 'void' || at + width > layouts.field_type(arg[1], [])[:size]
            raise refused, 'returned alias range escapes its source argument'
          end
          source = {arg: index, offset: at, kind: src[3], width: width, owned: false, pointee: pointee}
        else
          raise bad, 'into contract form' unless src[0] == 'owned' && %w[shared exclusive addr].include?(src[2])
          index = layouts.number(src[1])
          arg = args[index]
          raise refused, 'returned aliases require an addr, read or write source argument' unless arg && %w[addr read write].include?(arg[0])
          raise refused, 'exclusive returned aliases require an addr or write source argument' if src[2] == 'exclusive' && arg[0] == 'read'
          source = {arg: index, offset: 0, kind: src[2], width: (arg[1] == 'void' ? 0 : layouts.field_type(arg[1], [])[:size]), owned: true}
        end
        raise refused, 'into effects take their source from another argument' if source[:arg] == dest
        {arg: dest, offset: offset, source: source}
      end
      # (uses K OFF): the callee uses the pointer held at byte OFF of argument K, a read, write or advance argument (an
      # iterator comparison compares it), so it must not point into ended storage or through an ended loan.
      uses = uses_forms.map do |form|
        raise bad, 'uses contract form' unless form.length == 3
        loaded_source.call(form)
      end
      # (held K OFF MODE): the object a reference member of argument K refers to is read or written. The checker
      # matches OFF against the member marks of its layouts; here the form and its argument are validated.
      raise refused, 'variadic calls cannot reach reference members' if variadic && !held_forms.empty?
      held_forms.each do |form|
        raise bad, 'held contract form' unless form.length == 4 && %w[read write span].include?(form[3]) # (span: the pointer is also moved, checker only)
        layouts.number(form[2])
        arg = args[layouts.number(form[1])]
        raise refused, 'held effects require a read or write argument (or a by-value one)' unless arg && %w[read write byval].include?(arg[0])
      end
      # Sources in one argument must be disjoint ranges: a call takes a loan of each.
      taken = (alias_result || []) + into.map { |t| t[:source] }
      taken.each_with_index do |s, i|
        taken.drop(i + 1).each do |t|
          if s[:arg] == t[:arg] && s[:offset] < t[:offset] + t[:width] && t[:offset] < s[:offset] + s[:width]
            raise refused, 'returned alias sources overlap'
          end
        end
      end
      @entries[name] = {result: result, args: args, alias: alias_result}
    end
  end

  def lookup(name)
    @entries[name]
  end
end

# ------------------------------------------------------------------ types
# A type is an Array standing for the Python tuple: ["int", size, signed, bool], ["float", size], ["ptr", pointee|nil],
# ["array", n, elem], ["agg", head, name], ["fn"], ["void"].

VOID = ["void"]
SCALARS = {
  "bool" => ["int", 1, false, true],
  "char" => ["int", 1, true, false],
  "signed_char" => ["int", 1, true, false],
  "unsigned_char" => ["int", 1, false, false],
  "short" => ["int", 2, true, false],
  "unsigned_short" => ["int", 2, false, false],
  "int" => ["int", 4, true, false],
  "unsigned_int" => ["int", 4, false, false],
  "long" => ["int", 8, true, false],
  "unsigned_long" => ["int", 8, false, false],
  "long_long" => ["int", 8, true, false],
  "unsigned_long_long" => ["int", 8, false, false],
  "float" => ["float", 4],
  "double" => ["float", 8],
  "_Float32x" => ["float", 8],
}

def parse_type(x)
  if x.is_a?(String)
    return VOID if x == "void"
    return SCALARS[x] if SCALARS.key?(x)
    raise Refused, "type long_double (no QBE type; cproc refuses it too)" if x == "long_double"
    raise Refused, "type #{x}"
  end
  raise BadIR, "bad type form #{pyrepr(x)}" if !x.is_a?(Array) || x.empty?
  head = x[0]
  if head == "ptr"
    return ["ptr", x.length == 2 ? parse_type(x[1]) : nil]
  end
  return parse_type(x[1]) if head == "const" || head == "volatile"
  if head == "array"
    return ["array", nil, parse_type(x[2])] if x[1] == "?"   # variable-length: no count
    return ["array", x[1].to_i, parse_type(x[2])]
  end
  return ["agg", head, pstr(x[1])] if head == "struct" || head == "class" || head == "union"
  return ["fn"] if head == "fn"
  raise Refused, "type form (#{pstr(head)} ...)"
end

def is_agg(ty)
  ty[0] == "agg" || ty[0] == "array"
end

def is_int(ty)
  ty[0] == "int"
end

def is_bool(ty)
  ty[0] == "int" && ty[3]
end

def ty_size(ty)
  return ty[1] if ty[0] == "int"
  return ty[1] if ty[0] == "float"
  return 8 if ty[0] == "ptr" || ty[0] == "fn"
  raise Refused, "scalar size of aggregate type in value position"
end

# QBE class of a value of IR type ty.
def qcls(ty)
  if ty[0] == "int"
    return ty[1] <= 4 ? "w" : "l"
  end
  return (ty[1] == 4 ? "s" : "d") if ty[0] == "float"
  return "l" if ty[0] == "ptr" || ty[0] == "fn"
  return nil if ty[0] == "void"
  raise Refused, "aggregate value of type #{tyrepr(ty)} (aggregates are addresses in the IR)"
end

def int_is_signed(ty)
  ty[0] == "int" && ty[2]
end

def int_range(ty)
  bits = ty[1] * 8
  if int_is_signed(ty)
    return [-(1 << (bits - 1)), (1 << (bits - 1)) - 1]
  end
  [0, (1 << bits) - 1]
end

def wrap_int(v, cls)
  bits = cls == "w" ? 32 : 64
  v = v % (1 << bits)
  # (not `v >= 1 << (bits - 1)`: mruby compares a fixnum with a bigint through a double, so 2^63 - 1 >= 2^63 is true)
  v -= (1 << bits) if (v >> (bits - 1)) != 0
  v
end

# float(v) rounded to single precision, as struct.pack("f") does (it refuses a value that overflows)
def to_single(v)
  # A double above FLT_MAX and nearer to it than to 2^128 (the front end's "3.4028235E38") is FLT_MAX: CRuby's pack makes it infinite
  return v < 0 ? -3.4028234663852886e+38 : 3.4028234663852886e+38 if v.abs > 3.4028234663852886e+38 && v.abs < 3.4028235677973366e+38
  r = [v].pack("e").unpack("e")[0]
  raise "OverflowError: float too large to pack with f format" unless r.finite?
  r
end

# Infinities and NaN are spelled d_inf / d_-inf / d_nan (QBE reads the text with strtod; the NaN is the positive quiet
# NaN, whose sign and payload the IR does not carry).
def float_lit(v, size)
  if size == 4
    v = to_single(v) if v.finite?
    return "s_" + py_float_repr(v)
  end
  "d_" + py_float_repr(v)
end

def data_float(v, size)
  if size == 4
    v = to_single(v) if v.finite?
    return ["s", "s_" + py_float_repr(v)]
  end
  ["d", "d_" + py_float_repr(v)]
end

# ------------------------------------------------------------------ helpers over forms

def head_of(x)
  return x[0] if x.is_a?(Array) && !x.empty? && x[0].is_a?(String)
  nil
end

# str(x)
def pstr(x)
  return x if x.is_a?(String)
  return x.to_s if x.is_a?(IRStr)
  pyrepr(x)
end

def form_text(x)
  if x.is_a?(Array)
    "(" + x.map { |y| form_text(y) }.join(" ") + ")"
  elsif x.is_a?(IRSym)
    "#{x.sig}\"#{x.name}\""
  elsif x.is_a?(IRStr)
    "\"#{x}\""
  else
    x.to_s
  end
end

def digit_byte?(c)
  c >= 48 && c <= 57
end

# An integer atom. The IR prints unsigned constants in hexadecimal (0x...) as well as in decimal.
def as_int(x)
  if x.is_a?(String)
    s = x
    neg = false
    if s.start_with?("-")
      neg = true
      s = s.byteslice(1, s.bytesize - 1)
    end
    if s.bytesize > 2 && s.getbyte(0) == 48 && s.getbyte(1) == 120
      h = s.byteslice(2, s.bytesize - 2)
      if h.bytes.all? { |c| digit_byte?(c) || (c >= 97 && c <= 102) || (c >= 65 && c <= 70) }
        v = h.to_i(16)
        return neg ? -v : v
      end
    elsif s.bytesize > 0 && s.bytes.all? { |c| digit_byte?(c) }
      v = s.to_i
      return neg ? -v : v
    end
  end
  raise BadIR, "expected an integer, got #{form_text(x)}"
end

# re.match(r"%(\d+)$", op)
def reg?(op)
  return false unless op.is_a?(String)
  n = op.bytesize
  return false if n < 2 || op.getbyte(0) != 37
  i = 1
  i += 1 while i < n && digit_byte?(op.getbyte(i))
  i == n || (i == n - 1 && op.getbyte(i) == 10)   # `$` also matches before a final newline
end

# re.match(r"[A-Za-z_][A-Za-z0-9_.]*$", name)
def qname?(name)
  n = name.bytesize
  n -= 1 if n > 0 && name.getbyte(n - 1) == 10
  return false if n == 0
  c = name.getbyte(0)
  return false unless c == 95 || (c >= 65 && c <= 90) || (c >= 97 && c <= 122)
  i = 1
  while i < n
    c = name.getbyte(i)
    return false unless c == 95 || c == 46 || (c >= 65 && c <= 90) || (c >= 97 && c <= 122) || (c >= 48 && c <= 57)
    i += 1
  end
  true
end

def qsym(name)
  raise Refused, "symbol name #{py_str_repr(name)} needs quoting in QBE" unless qname?(name)
  name
end

# ------------------------------------------------------------------ values

class Val
  attr_reader :t, :cls, :ty

  def initialize(t, cls, ty)
    @t = t
    @cls = cls
    @ty = ty
  end
end

MEM_LOAD = { "w" => "loadw", "l" => "loadl", "s" => "loads", "d" => "loadd" }
MEM_STORE = { "w" => "storew", "l" => "storel", "s" => "stores", "d" => "stored" }
CMP_INT = { "lt.s" => "cslt", "le.s" => "csle", "lt.u" => "cult", "le.u" => "cule" }
CMP_FLT = { "lt.f" => "clt", "le.f" => "cle" }

class Module_
  attr_accessor :globals, :strings, :out, :need_sink, :thread, :vhelpers, :weakrefs, :weakdata, :startup, :funcs, :got, :abi, :asmhelpers, :ubfiles,
                :gsizes, :sp_globals, :sp_funcs

  def initialize
    @globals = {}       # IR name -> type
    @strings = {}       # data name -> array of character codes
    @out = []
    @need_sink = false  # a function that returns twice stores slot addresses into SINK
    @thread = {}        # IR name -> "def" or "ext": thread-local globals ((thread) marker; ext = declaration only)
    @vhelpers = {}      # volatile access helpers used so far: QBE function name -> its text lines
    @weakrefs = {}      # undefined functions that are weak references ((declare NAME (weak)), see weak_refs)
    @weakdata = {}      # extern globals declared (weak): their address is loaded from the GOT, a missing one is null
    @startup = []       # [".init_array" or ".fini_array", priority (0: none), QBE symbol] of (constructor)/(destructor)
    @funcs = {}         # IR name -> true for every function defined in this module
    @got = {}           # IR name of an external function whose address is taken -> its pointer cell (see opnd_)
    @abi = {}           # struct name -> AbiType: the C calling convention shape of aggregates by value
    @asmhelpers = {}    # machine-level helpers ("fence", "rdtsc") that append_asm_helpers writes into the assembly
    @ubfiles = {}       # source file name -> index, for the failure reports of the checks (see Fn#abort_label)
    @gsizes = {}        # IR name -> size in bytes of each global defined here (safe pointers: static offsets)
    @sp_globals = []    # [QBE symbol, size] of the objects the safe-pointers constructor registers
    @sp_funcs = []      # [QBE symbol, signature hash] of the functions it registers
  end
end

# (abi-type "NAME" SIZE ALIGN SHAPE): how a struct or class is passed and returned by value. shape is "leaves" (the
# scalars to classify), "memory" (more than 16 bytes), "empty" (no data: not passed) or "unsupported" (why: the reason).
# QBE classifies the eightbytes of its own aggregate type declarations like the System V x86-64 psABI.
class AbiType
  attr_reader :tn, :size, :align, :shape, :why, :ints, :text

  # text: the form it is read from
  # ints: the integer argument registers the aggregate takes (AArch64), or nil when that is not known
  def initialize(tn, size, align, shape, why, ints = nil, text = nil)
    @tn = tn
    @size = size
    @align = align
    @shape = shape
    @why = why
    @ints = ints
    @text = text
  end
end

# --arm64-abi (set by tests/pathb-qbe/run.sh on arm64): an aggregate with 16-byte alignment that is passed in integer registers
# starts at an even one (AAPCS64 C.8). QBE's arm64 ABI skips the register but leaves it live through the call (spill.c's
# assertion), so the emitter takes the skipped register itself: a zero integer argument before the aggregate, and an unused
# integer parameter before it in the definition (the same as pathb-ssa-qbe.rb's even_pad?). Darwin's convention skips none.
$arm64_abi = false
$arm64_apple = false
def even_pad?(info, ints)
  $arm64_abi && !$arm64_apple && info.shape == "leaves" && info.align == 16 && info.ints.to_i > 0 && ints.odd? && ints + info.ints <= 8
end

LEAF_SIZE = { "b" => 1, "h" => 2, "w" => 4, "l" => 8, "s" => 4, "d" => 8 }

# The padding from FROM to TO of the class F, the second half of an eightbyte that has a float in the first, on x86-64: it is declared as
# a float, because bytes there would make the eightbyte INTEGER, not SSE (System V).
def sse_pad?(f, from, to)
  !$arm64_abi && from % 8 == 4 && to == from + 4 &&
    f.drop(4).none? { |lf| as_int(lf[1]) / 8 == from / 8 && lf[2] != "s" && lf[2] != "d" }
end

# Read an (abi-type ...) form, add it to the module and write the QBE type declaration.
def declare_abi_type(mod, f)
  raise BadIR, "abi-type form" if f.length < 5
  name = pstr(f[1])
  size = as_int(f[2])
  align = as_int(f[3])
  raise Refused, "abi-type #{name}: alignment #{align} (a class with an AVX vector)" if [32, 64].include?(align)
  raise BadIR, "abi-type #{name}: alignment #{align}" unless [1, 2, 4, 8, 16].include?(align)
  spec = f[4]
  # A name has one shape: a second, other one would give the values of the first type the wrong registers.
  if mod.abi.key?(name)
    raise BadIR, "abi-type #{name}: two shapes" if mod.abi[name].text != form_text(f)
    return
  end
  tn = ":ty#{mod.abi.length}"
  shape = head_of(spec)
  why = nil
  fields = nil
  ints = nil
  talign = align
  case shape
  when "memory"
    fields = "#{size}"
  when "empty"
    fields = ""
  when "unsupported"
    why = pstr(spec[1])
  when "leaf"
    parts = []
    cur = 0
    f.drop(4).each do |lf|
      raise BadIR, "abi-type #{name}: bad leaf #{form_text(lf)}" if head_of(lf) != "leaf" || lf.length != 3
      off = as_int(lf[1])
      k = lf[2]
      raise BadIR, "abi-type #{name}: leaf kind #{form_text(lf)}" unless k.is_a?(String) && LEAF_SIZE.key?(k)
      ks = LEAF_SIZE[k]
      raise BadIR, "abi-type #{name}: leaf at #{off} out of order or overlapping" if off < cur
      raise Refused, "abi-type #{name}: member at offset #{off} is not naturally aligned" if off % ks != 0
      parts << (sse_pad?(f, cur, off) ? "s" : "b #{off - cur}") if off > cur
      parts << k
      cur = off + ks
    end
    # (a tail of half floats has a leaf with two bytes more: be/nfcxx_ir.c, ir_leaves_half)
    raise BadIR, "abi-type #{name}: leaves exceed the size" if cur > size && (cur > size + 2 || !%w[s d].include?(f[-1][2]))
    if !$arm64_abi && size == 16 && cur <= 8
      talign = 8 # the second eightbyte is padding: it has no class, and takes no register
    elsif size > cur
      parts << (sse_pad?(f, cur, size) ? "s" : "b #{size - cur}")
    end
    fields = parts.join(", ")
    shape = "leaves"
    # AArch64: a homogeneous float aggregate of up to four members takes FP registers, any other up to 16 bytes size/8 integer ones
    kinds = f.drop(4).map { |lf| lf[2] }
    floats = kinds.all? { |k| k == "s" || k == "d" } && kinds.length <= 4
    ints = floats ? 0 : (size % 8 == 0 ? size / 8 : nil)
  else
    raise BadIR, "abi-type #{name}: unknown shape #{form_text(spec)}"
  end
  mod.abi[name] = AbiType.new(tn, size, align, shape, why, ints, form_text(f))
  mod.out << "type #{tn} = align #{talign} { #{fields} }" unless fields.nil?
end

# The AbiType of an aggregate type form, or nil (an IR without (abi-type ...) keeps the pointer convention).
def abi_of(mod, tyform)
  ty = parse_type(tyform)
  return nil if ty[0] != "agg"
  mod.abi[ty[2]]
end

# Functions that return twice. QBE does not know that, and it promotes a stack slot to an SSA temporary when only
# loads and stores use its address. After longjmp the promoted value would be the one from the setjmp call, not the
# last one assigned. A function that calls one of these keeps every slot in memory (see escape_slots).
SINK = "pathb_escape"
RETURNS_TWICE = ["setjmp", "_setjmp", "sigsetjmp", "__sigsetjmp", "savectx", "vfork", "getcontext"]

# Store the address of every slot into a module-level sink. An address that escapes to memory is neither
# promoted to a temporary nor forwarded across calls by QBE's load optimisation, so each slot's value stays in
# memory, where longjmp finds the last assignment. (The sink has to be a global: a stack slot used for this would
# itself be promoted, and the stores would vanish before QBE looks at escapes.)
def escape_slots(allocs)
  allocs.map { |line| "\tstorel #{line.split[0]}, $#{SINK}" }
end

# The failures a check reports (lib: be/nfcxx_ldrt.c, __nfcxx_ubsan_report; the numbers are shared with it).
UB_KIND = { trap: 0, overflow: 1, divzero: 2, shift: 3, bounds: 4, null: 5, unreachable: 6, missing_return: 7,
            float_cast: 8, div_overflow: 9 }

# One function body. Statements are emitted into body; registers and slots into allocs.
class Fn
  attr_reader :fl_run
  attr_accessor :mod, :name, :ret_ty, :body, :allocs, :inits, :returns_twice, :dead, :regs, :slots, :nslot,
                :breaks, :conts, :case_labels, :abort_used, :nvla, :sret_buf, :loc, :escaped, :slot_sizes,
                :sp_safe, :cur_let, :sp_extra, :all_forms

  def initialize(mod, name, ret_ty)
    @mod = mod
    @name = name
    @ret_ty = ret_ty
    @body = []
    @allocs = []
    @inits = []             # instructions that run first in @start, after the allocs
    @nvla = 0               # vlaalloc statements so far (each has a capacity slot)
    @returns_twice = false  # calls setjmp or another function that returns twice
    @ntmp = 0
    @nlab = 0
    @dead = false
    @regs = {}              # N -> [type, cls]
    @slots = {}             # IR name -> [qname, type]
    @nslot = 0
    @labels = {}            # IR label name -> @name
    @breaks = []            # exit labels of enclosing loops and switches
    @conts = []             # step labels of enclosing loops, for (continue)
    @case_labels = {}       # object_id(marker) -> @label, for the switch being emitted
    @abort_used = false
    @loc = nil              # [file, line] of the last (loc ...) statement: set only when the checks report themselves
    @ubsites = {}           # [kind, file, line] -> label of the block that reports that failure
    @sret_buf = nil         # a function returning an aggregate in the C convention: the buffer it returns the address of
    @escaped = {}           # safe pointers: slots whose address is used other than as the address of a load or store
    @slot_sizes = {}        # IR slot name -> size in bytes
    @sp_safe = {}           # safe pointers: registers that are in-bounds offsets of a slot, used only for accesses in it
    @cur_let = nil          # the register the (let ...) being emitted assigns
    # Range facts of doubles (r_cf2i): in a run of statements without a label, a loop or a (set ...) (@fl_run counts the
    # runs), the registers that are a constant double, the bool registers that compare a double register with one, and the
    # tests that hold in the then-arms being emitted.
    @fl_run = 0
    @fl_next = 0            # the last run's number (a run that an else-arm's goto ends gives way to the one before it)
    @fl_const = {}          # register -> [run, Float]
    @fl_cmp = {}            # bool register -> [run, double register, :gt or :lt, Float]
    @fl_facts = []          # [run, double register, :gt or :lt, Float]
    @sp_extra = []          # [QBE temporary, size]: frame storage that is not a slot (by-value parameters, the C sret buffer)
    @no_escape = false
  end

  # ---- output
  def put(s)
    @body << ("\t" + s)
  end

  def tmp
    @ntmp += 1
    "%t#{@ntmp}"
  end

  # (unlikely) as a statement of its own starts a block that tools/pathb-cg takes for cold (the IL's `rare`)
  def rare_blocks? = true

  def newlab
    @nlab += 1
    "@b#{@nlab}"
  end

  def start_block(lab)
    unless @dead
      eh_edge(lab)
      put("jmp #{lab}")
    end
    @body << lab
    @dead = false
    eh_begin(lab)
  end

  def ensure_live
    if @dead
      lab = newlab
      @body << lab
      @dead = false
      eh_begin(lab)
    end
  end

  def emit(s)
    ensure_live
    put(s)
  end

  def jmp(lab)
    ensure_live
    eh_edge(lab)
    put("jmp #{lab}")
    @dead = true
  end

  def jnz(c, yes, no)
    ensure_live
    eh_edge(yes)
    eh_edge(no)
    put("jnz #{c}, #{yes}, #{no}")
    @dead = true
  end

  # ---- zero-cost exception tables (docs/notes/pathb-zero-cost-eh.md), as the SSA route's builder (scripts/pathb-ssa.rb)
  # A QBE block has one unwind target, its ehunwind line: the landing pad of the state N of (eh-state N) (@ehpN), none for
  # state 0 (the exception passes through; std::terminate in an ehnoexcept function) and std::terminate (ehunwind 0) for
  # the pads' own code (:term). A block begins in the state of the first reached block that jumps to it, or, reached by no
  # jump yet, in the state the text is in. A state change after an instruction begins a block.
  def eh_init
    @eh_on = true
    @eh_cur = 0
    @eh_text = 0
    @eh_reached = true
    @eh_lab = {}        # QBE label -> the state of the first reached block that jumps to it
    @eh_reach = {}      # QBE label -> a reached block jumps to it
    @eh_inline = {}     # inlined copy K (eh-inline-begin K) -> the state it was entered in
    @eh_deferred = []   # [body index, K, exception operand] of each (eh-resume-outer K EXC)
    @eh_line = @body.length
    @body << nil
  end

  def eh_on?
    @eh_on == true
  end

  def eh_pad_label(n)
    "@ehp#{n}"
  end

  def eh_unwind_line(st)
    return "\tehunwind 0" if st == :term
    return nil if st == 0

    "\tehunwind #{eh_pad_label(st)}"
  end

  def eh_edge(lab)
    return unless eh_on? && @eh_reached

    @eh_lab[lab] = @eh_cur unless @eh_lab.key?(lab)
    @eh_reach[lab] = true
  end

  def eh_begin(lab)
    return unless eh_on?

    @eh_cur = @eh_lab.key?(lab) ? @eh_lab[lab] : @eh_text
    @eh_text = @eh_cur
    @eh_reached = @eh_reach[lab] == true
    @eh_line = @body.length
    @body << eh_unwind_line(@eh_cur)
  end

  # (eh-state N), and the states an inlined copy's markers name
  def eh_set(st)
    @eh_text = st
    return if @dead || @eh_cur == st

    if @body.length == @eh_line + 1   # nothing in the block yet: it begins in the new state
      @eh_cur = st
      @body[@eh_line] = eh_unwind_line(st)
      return
    end
    lab = newlab
    put("jmp #{lab}")
    @body << lab
    @eh_cur = st
    @eh_line = @body.length
    @body << eh_unwind_line(st)
  end

  def eh_state_of_text
    @dead ? @eh_text : @eh_cur
  end

  def eh_inline_begin(k)
    @eh_inline[k] = eh_state_of_text
  end

  def eh_outer(k)
    @eh_inline.key?(k) ? @eh_inline[k] : 0
  end

  # (eh-resume EXC): _Unwind_Resume in a block of the default state (its call site passes the exception on).
  def eh_resume(v)
    lab = newlab
    jmp(lab)
    @body << lab
    @dead = false
    @eh_cur = 0
    @eh_text = 0
    @eh_line = @body.length
    @body << nil
    put("call $_Unwind_Resume(l #{v})")
    put("hlt")
    @dead = true
  end

  # (eh-resume-outer K EXC): resolved after the pads, when every copy's entry state is known
  def eh_resume_outer(k, v, sel = nil)
    ensure_live
    @eh_deferred << [@body.length, k, v, sel]
    @body << nil
    @dead = true
  end

  # The function's landing pads, after the body: (eh-pad N CLEANUP (TID...) [(eh-outer K)] STMT...). Each pad's code runs in
  # the std::terminate state; its first block is the pad (no jump reaches it, QBE's ehpad).
  def eh_pads(pads)
    forms = {}
    pads.each { |p| forms[pstr(p[1])] = p }
    pad_lines = {}
    pads.each do |p|
      id = pstr(p[1])
      @body << eh_pad_label(id)
      @dead = false
      pad_lines[id] = @body.length
      @body << nil   # the ehpad line, written below (an inlined copy's pad adds its outer pad's action chain)
      @eh_cur = :term
      @eh_text = :term
      @eh_reached = true
      @eh_line = @body.length
      @body << eh_unwind_line(:term)
      code = head_of(p[4]) == "eh-outer" ? p.drop(5) : p.drop(4)
      stmts(code.map { |s| eh_tids(s) })
      jmp(abort_label(:unreachable)) unless @dead
    end
    @eh_deferred.each do |idx, k, v, sel|
      o = eh_outer(k)
      @body[idx] = if o == :term
                     ["\tcall $_ZSt9terminatev()", "\thlt"]
                   elsif o.is_a?(Integer) && o > 0
                     # into that pad's chain as its stub goes there: the exception and the selector in its stub's slots
                     eh_stub_stores(forms, o.to_s, v, sel) + ["\tjmp #{lab_for(eh_chain_label(forms, o.to_s))}"]
                   else
                     lab = newlab
                     ["\tjmp #{lab}", lab, "\tcall $_Unwind_Resume(l #{v})", "\thlt"]
                   end
    end
    pad_lines.each do |id, idx|
      cl, types = eh_actions(forms, id, {})
      @body[idx] = "\tehpad #{cl}#{types.map { |t| " #{pstr(t)}" }.join}"
    end
    @body = @body.flatten.compact
  end

  # pad id's cleanup flag and action chain; an inlined callee's pad continues with the pad of the state its copy was
  # entered in (or std::terminate, which makes it a cleanup)
  def eh_actions(forms, id, seen)
    p = forms[id]
    raise BadIR, "no landing pad #{id}" if p.nil?
    cl = pstr(p[2])
    types = p[3].dup
    if head_of(p[4]) == "eh-outer" && !seen[id]
      seen[id] = true
      o = eh_outer(pstr(p[4][1]))
      if o == :term
        cl = "1"
      elsif o.is_a?(Integer) && o > 0
        ocl, otypes = eh_actions(forms, o.to_s, seen)
        types += otypes
        cl = "1" if ocl == "1"
      end
    end
    [cl, types]
  end

  # the stores of pad id's stub (the exception's, then the selector's), with the values v and sel, as QBE lines
  def eh_stub_stores(forms, id, v, sel)
    p = forms[id]
    raise BadIR, "no landing pad #{id}" if p.nil?
    stub = p.drop(head_of(p[4]) == "eh-outer" ? 5 : 4).take_while { |x| head_of(x) != "goto" }
    lines = []
    stub.select { |x| head_of(x) == "store" }.first(2).each_with_index do |st, i|
      val = i == 0 ? v : sel
      next if val.nil?
      slot = @slots[st[2].name]
      raise BadIR, "landing pad #{id}: a stub store to #{form_text(st[2])}" if !st[2].is_a?(IRSym) || slot.nil?
      lines << "\tstorel #{val}, #{slot[0]}"
    end
    lines
  end

  # the first jump of pad id's code: its chain's node, past the stub that keeps the exception and the selector
  def eh_chain_label(forms, id)
    p = forms[id]
    raise BadIR, "no landing pad #{id}" if p.nil?
    g = p.find { |x| head_of(x) == "goto" }
    raise BadIR, "landing pad #{id} has no chain" if g.nil?
    pstr(g[1])
  end

  # (eh-tid N) in a pad's code: the type id N as a long constant
  def eh_tids(x)
    return x unless x.is_a?(Array)
    return ["const", "long", x[1]] if head_of(x) == "eh-tid"

    x.map { |y| eh_tids(y) }
  end

  def ret(v = nil)
    ensure_live
    put(SP_LEAVE) if $safe   # replaced by the frame's __nfcxx_sp_leave call, or dropped (emit_function)
    put(v.nil? ? (@sret_buf.nil? ? "ret" : "ret #{@sret_buf}") : "ret #{v}")
    @dead = true
  end

  # Terminate the block with QBE's hlt (ud2 on x86-64: SIGILL).
  def hlt
    ensure_live
    put("hlt")
    @dead = true
  end

  def label(lab)
    start_block(lab)
  end

  # The block a failed check jumps to. Without a (loc ...) statement it is the one shared block that calls abort(). With
  # one (-fsanitize, docs/notes/ubsan.md) each (kind, file, line) has a block of its own that calls the report function
  # of the runtime library with the kind, the file name and the line, and does not return.
  def abort_label(kind = :trap)
    if @loc.nil?
      @abort_used = true
      return "@abort"
    end
    key = [kind, @loc[0], @loc[1]]
    @ubsites[key] ||= "@ub#{@ubsites.length}"
  end

  # The report blocks, after the function body. They are cold: nothing falls into them.
  def ub_blocks
    @ubsites.each do |key, lab|
      kind, file, line = key
      idx = (@mod.ubfiles[file] ||= @mod.ubfiles.length)
      @body << lab
      put("call $__nfcxx_ubsan_report(w #{UB_KIND.fetch(kind)}, l $__nfcxx_ubf#{idx}, w #{line})")
      put("hlt")
    end
  end

  # Abort when the w value c is nonzero. The failing branch is the first successor, so QBE puts its block out of line and
  # the checked operation follows the test directly.
  def trap_if(c, kind = :trap)
    ok = newlab
    jnz(c, abort_label(kind), ok)
    label(ok)
  end

  # Abort when the w value c is zero. Inverted to trap_if's form for the same reason.
  def trap_unless(c, kind = :trap)
    ok = newlab
    nc = tmp
    emit("#{nc} =w ceqw #{c}, 0")
    jnz(nc, abort_label(kind), ok)
    label(ok)
  end

  def lab_for(name)
    @labels[name] = "@L#{@labels.length}" unless @labels.key?(name)
    @labels[name]
  end

  # ---- registers and slots
  def declare_reg(n, ty)
    raise BadIR, "register %#{n} declared twice in #{@name}" if @regs.key?(n)
    cls = qcls(ty)
    raise Refused, "register %#{n} of type void" if cls.nil?
    @regs[n] = [ty, cls]
    size = cls == "w" ? 4 : cls == "l" ? 8 : ty_size(ty)
    @allocs << "\t%r#{n} =l alloc#{size} #{size}"
    cls
  end

  def reg_val(n)
    raise BadIR, "register %#{n} used before its declaration in #{@name}" unless @regs.key?(n)
    ty, cls = @regs[n]
    t = tmp
    emit("#{t} =#{cls} #{MEM_LOAD[cls]} %r#{n}")
    Val.new(t, cls, ty)
  end

  # Range facts of doubles: see @fl_run. A (let ...) of an exact constant double:
  def fl_const_let(f)
    @fl_const["%#{@cur_let}"] = [@fl_run, f] unless @cur_let.nil?
  end

  # a (let ...) of `a < b` on doubles, one of them such a constant of this run and the other a register
  def fl_cmp_let(a, b)
    return if @cur_let.nil? || !reg?(a) || !reg?(b)
    ca = @fl_const[a]
    cb = @fl_const[b]
    if !ca.nil? && ca[0] == @fl_run
      @fl_cmp["%#{@cur_let}"] = [@fl_run, b, :gt, ca[1]]
    elsif !cb.nil? && cb[0] == @fl_run
      @fl_cmp["%#{@cur_let}"] = [@fl_run, a, :lt, cb[1]]
    end
  end

  # the then-arm of a test of such a register begins (the fact, or nil) and ends
  def fl_then(c)
    f = reg?(c) ? @fl_cmp[c] : nil
    return nil if f.nil? || f[0] != @fl_run
    @fl_facts << f
    f
  end

  def fl_end(f)
    return if f.nil?
    i = @fl_facts.rindex { |g| g.equal?(f) }
    @fl_facts.delete_at(i) unless i.nil?
  end

  def fl_new_run
    @fl_next += 1
    @fl_run = @fl_next
  end

  def fl_keep(run, f)
    @fl_run = run
    @fl_facts << f
  end

  # whether the double register d is above -2^63 and below 2^63 here, by the tests of this run that hold
  def fl_in_long?(d)
    return false unless reg?(d)
    lo = false
    hi = false
    @fl_facts.each do |f|
      next if f[0] != @fl_run || f[1] != d
      lo = true if f[2] == :gt && f[3] >= -9223372036854775808.0
      hi = true if f[2] == :lt && f[3] <= 9223372036854775808.0
    end
    lo && hi
  end

  def set_reg(n, v)
    raise BadIR, "assignment to undeclared register %#{n} in #{@name}" unless @regs.key?(n)
    ty, cls = @regs[n]
    raise Refused, "register %#{n} of class #{cls} assigned a value of class #{v.cls}" if v.cls != cls
    emit("#{MEM_STORE[cls]} #{v.t}, %r#{n}")
  end

  def slot_val(name)
    raise BadIR, "slot $\"#{name}\" not declared in #{@name}" unless @slots.key?(name)
    q, ty = @slots[name]
    @escaped[name] = true unless @no_escape
    Val.new(q, "l", ["ptr", ty])
  end

  # The address operand of a load or store. A slot used only this way does not escape (safe pointers).
  def addr_opnd(op)
    @no_escape = true
    begin
      v = opnd(op, "l")
    ensure
      @no_escape = false
    end
    v
  end

  # ---- operands
  def const(c)
    raise BadIR, "bad constant #{form_text(c)}" if c.length != 3
    ty = parse_type(c[1])
    v = c[2]
    raise Refused, "constant #{form_text(c)}" if v.is_a?(Array) || v.is_a?(IRStr)
    if ty[0] == "float"
      fv = py_float(pstr(v))
      return Val.new(float_lit(fv, ty[1]), qcls(ty), ty)
    end
    if ty[0] == "int" || ty[0] == "ptr"
      cls = qcls(ty)
      return Val.new(wrap_int(as_int(v), cls).to_s, cls, ty)
    end
    raise Refused, "constant of type #{tyrepr(ty)}"
  end

  # Value of an operand. want is the expected QBE class (checked).
  def opnd(op, want = nil)
    v = opnd_(op)
    if !want.nil? && v.cls != want
      raise Refused, "operand class #{v.cls} where #{want} is expected: #{form_text(op)}"
    end
    v
  end

  def opnd_(op)
    if op.is_a?(String)
      return reg_val(op.byteslice(1, op.bytesize - 1).to_i) if reg?(op)
      raise BadIR, "unknown operand #{op}"
    end
    if op.is_a?(IRSym)
      sig = op.sig
      name = op.name
      return slot_val(name) if sig == "$"
      if sig == "@"
        if @mod.thread.key?(name)
          # Thread-local object: its address is the thread pointer plus the object's TLS offset. Every access uses the
          # initial-exec model (`extern thread $x`, the offset comes from the GOT), also for an object defined in this
          # module: that is valid in an executable (the linker relaxes it to local-exec for a symbol it defines) and in
          # a shared library (QBE has no general-dynamic form), and the object may live in another object file.
          # The address goes through a temporary so that it is a plain `l` value wherever it is used.
          t = tmp
          emit("#{t} =l copy extern thread $#{qsym(name)}")
          return Val.new(t, "l", ["ptr", @mod.globals[name]])
        end
        if @mod.weakdata.key?(name) || ($extern_got && !@mod.globals.key?(name) && !@mod.strings.key?(name))
          # A weak undefined object: the address comes from the GOT, so an absent definition reads as null in a PIE too.
          # With --extern-data-got so does a data name the module does not declare (the host's, as mrbbc's mrbbc_rt_*).
          t = tmp
          emit("#{t} =l copy extern $#{qsym(name)}")
          return Val.new(t, "l", ["ptr", @mod.globals[name]])
        end
        return Val.new("$" + qsym(name), "l", ["ptr", @mod.globals[name]])
      end
      if sig == "&"
        # A weak reference goes through the GOT (`extern`), so that an absent definition reads as null in a PIE too.
        return Val.new("extern $" + qsym(name), "l", ["ptr", ["fn"]]) if @mod.weakrefs.key?(name)
        return Val.new("$" + qsym(name), "l", ["ptr", ["fn"]]) if @mod.funcs.key?(name)
        # The address of a function defined elsewhere (a libstdc++ operator delete passed to __cxa_vec_delete, for
        # example). `leaq f(%rip)` is a PC-relative reference that a PIE link rejects for a symbol of a shared
        # library, so the address is loaded from a local pointer cell, which takes a dynamic relocation instead.
        cell = "pathb_got." + qsym(name)
        @mod.got[name] = cell
        t = tmp
        emit("#{t} =l loadl $#{cell}")
        return Val.new(t, "l", ["ptr", ["fn"]])
      end
    end
    return const(op) if head_of(op) == "const"
    return r_offset(self, op) if head_of(op) == "offset"
    if head_of(op) == "null"
      ty = parse_type(op[1])
      return Val.new("0", "l", ty)
    end
    raise Refused, form_text(op) if head_of(op) == "unsupported"
    raise BadIR, "bad operand #{form_text(op)}"
  end

  # ---- conversions
  # Normalize a w value to a 1- or 2-byte integer type (QBE has no narrow temporaries).
  def narrow(v, ty)
    if ty[0] == "int" && (ty[1] == 1 || ty[1] == 2) && !ty[3]
      op = if ty[1] == 1
             ty[2] ? "extsb" : "extub"
           else
             ty[2] ? "extsh" : "extuh"
           end
      t = tmp
      emit("#{t} =w #{op} #{v.t}")
      return Val.new(t, "w", ty)
    end
    Val.new(v.t, v.cls, ty)
  end

  # Integer or pointer conversion from the value v of type src to type dst (both integer or pointer).
  def int_conv(v, src, dst)
    if dst[0] == "int" && dst[3]  # bool: nonzero is true
      t = tmp
      emit("#{t} =w cne#{v.cls} #{v.t}, 0")
      return Val.new(t, "w", dst)
    end
    dcls = qcls(dst)
    if dcls == "w"
      if v.cls == "l"
        t = tmp
        emit("#{t} =w copy #{v.t}")
        v = Val.new(t, "w", src)
      end
      return narrow(Val.new(v.t, "w", dst), dst)
    end
    # 8-byte destination
    if v.cls == "w"
      if src[0] == "int" && int_is_signed(src) && !src[3]
        op = "extsw"
      else
        op = "extuw"
      end
      t = tmp
      emit("#{t} =l #{op} #{v.t}")
      return Val.new(t, "l", dst)
    end
    Val.new(v.t, "l", dst)
  end

  # ---- checked-operation helpers
  # A w value as an l value, sign-extended (the operands of checked operations are signed).
  def ext64(v)
    return v.t if v.cls == "l"
    t = tmp
    emit("#{t} =l extsw #{v.t}")
    t
  end

  # Trap unless the 64-bit value r is representable in the integer type ty; return it as a value of ty.
  def fits(r, ty)
    t32 = tmp
    emit("#{t32} =w copy #{r}")
    tn = tmp
    op = { 1 => "extsb", 2 => "extsh", 4 => nil }[ty[1]]
    if op.nil?
      tn = t32
    else
      emit("#{tn} =w #{op} #{t32}")
    end
    back = tmp
    emit("#{back} =l extsw #{tn}")
    c = tmp
    emit("#{c} =w ceql #{back}, #{r}")
    trap_unless(c, :overflow)
    Val.new(tn, "w", ty)
  end

  # ---- rvalues: returns a Val
  def rval(x, declared = nil)
    h = head_of(x)
    return opnd(x) if h.nil? || h == "const" || h == "null" || h == "unsupported"
    fn = RVAL[h]
    raise Refused, "rvalue (#{h} ...)" if fn.nil?
    fn.call(self, x)
  end

  def stmt(x)
    raise BadIR, "statement expected, got #{form_text(x)}" unless x.is_a?(Array)
    h = head_of(x)
    fn = STMT[h]
    raise Refused, form_text(x) if h == "unsupported" # the lowering says why: (unsupported stmt asm-operands)
    raise Refused, "statement (#{h || "None"} ...)" if fn.nil?
    fn.call(self, x)
  end

  def stmts(xs)
    i = 0
    while i < xs.length
      n = dispatch_arm?(xs, i).nil? ? 0 : dispatch_run(xs, i)
      if n.zero?
        stmt(xs[i])
        i += 1
      else
        i += n
      end
    end
  end

  # A dispatch on a number: a run of `(let %n bool (eq T V (const T K))) (if %n (then BODY... (return ...)))`, or halves of
  # one behind `(let %n bool (lt.s T V (const T P))) (if %n (then LOW...) (else HIGH...))` (mrbbc_lower's dispatchers of
  # methods and blocks by their numbers, a tree of comparisons). Where the numbers are dense it is a jump table (the IL's
  # jtab): the index V - lowest below the span jumps to the arm, any other value goes on behind the run, as a number no
  # arm has does. Each test's register is read by its `if` alone (reg_counts), each arm leaves the function, the low
  # half's numbers are below P and the high half's are not, and no number is there twice.
  DISPATCH_MIN = 8

  # [kind, type, operand, constant] where xs[i], xs[i + 1] are a test of the forms above and its `if`
  def dispatch_arm?(xs, i)
    l = xs[i]
    return nil unless l.is_a?(Array) && l.length == 4 && l[0] == "let" && l[2] == "bool" && l[1].is_a?(String)
    t = l[3]
    return nil unless t.is_a?(Array) && t.length == 4 && (t[0] == "eq" || t[0] == "lt.s") && (t[1] == "int" || t[1] == "long")
    return nil unless t[2].is_a?(String) && reg?(t[2]) && t[3].is_a?(Array) && t[3].length == 3 && t[3][0] == "const" && t[3][1] == t[1]
    k = as_int(t[3][2])
    b = xs[i + 1]
    return nil if k.nil? || !b.is_a?(Array) || b[0] != "if" || b[1] != l[1] || head_of(b[2]) != "then"
    if t[0] == "eq"
      return nil unless b.length == 3 && b[2].length >= 2 && head_of(b[2][-1]) == "return"
    else
      return nil unless b.length == 4 && head_of(b[3]) == "else"
    end
    [t[0], t[1], t[2], k]
  end

  # The arms of the run at xs[i] onward as [number, body], or nil where a statement is no part of one; with tests, the
  # registers of the tests. lo..hi: the numbers the tests before allow (nil: any).
  def dispatch_arms(xs, ty, v, lo, hi, arms, tests)
    i = 0
    while i < xs.length
      a = dispatch_arm?(xs, i)
      return false if a.nil? || a[1] != ty || a[2] != v
      tests << xs[i][1]
      b = xs[i + 1]
      k = a[3]
      if a[0] == "eq"
        return false if (!lo.nil? && k < lo) || (!hi.nil? && k > hi)
        arms << [k, b[2].drop(1)]
      else
        return false if (!lo.nil? && k <= lo) || (!hi.nil? && k > hi)
        return false unless dispatch_arms(b[2].drop(1), ty, v, lo, k - 1, arms, tests)
        return false unless dispatch_arms(b[3].drop(1), ty, v, k, hi, arms, tests)
      end
      i += 2
    end
    true
  end

  # How often each register is named in the function (once where it is made).
  def reg_counts
    return @reg_counts unless @reg_counts.nil?
    counts = Hash.new(0)
    work = [@all_forms]
    until work.empty?
      x = work.pop
      if x.is_a?(Array)
        x.each { |y| work << y if y.is_a?(Array) || y.is_a?(String) }
      elsif reg?(x)
        counts[x] += 1
      end
    end
    @reg_counts = counts
  end

  # The statements of xs from i that are one dispatch, written as a jump table; 0 where they are none.
  def dispatch_run(xs, i)
    return 0 if @all_forms.nil?
    first = dispatch_arm?(xs, i)
    n = 0
    n += 2 while (a = dispatch_arm?(xs, i + n)) && a[1] == first[1] && a[2] == first[2]
    arms = []
    tests = []
    return 0 unless dispatch_arms(xs[i, n], first[1], first[2], nil, nil, arms, tests)
    return 0 if arms.length < DISPATCH_MIN
    keys = arms.map { |k, _| k }
    lo = keys.min
    span = keys.max - lo + 1
    bits = first[1] == "int" ? 31 : 63
    return 0 if keys.uniq.length != keys.length || span > 4 * arms.length || span > 16384 || lo < -(1 << bits) || keys.max >= (1 << bits)
    counts = reg_counts
    return 0 unless tests.all? { |r| counts[r] == 2 }
    val = opnd(first[2])
    return 0 if val.cls != "w" && val.cls != "l"
    miss = newlab
    idx = tmp
    if val.cls == "l"
      # (the range test in 64 bits, unsigned: a value below the lowest is out of range too; then 32 bits index the table)
      wide = tmp
      inside = tmp
      tab = newlab
      emit("#{wide} =l sub #{val.t}, #{lo}")
      emit("#{inside} =w cultl #{wide}, #{span}")
      jnz(inside, tab, miss)
      label(tab)
      emit("#{idx} =w copy #{wide}")
    else
      emit("#{idx} =w sub #{val.t}, #{lo}")
    end
    slots = Array.new(span) { newlab }
    eh_edge(miss)
    slots.each { |lab| eh_edge(lab) }
    put("jtab #{idx}, #{miss}, #{slots.join(", ")}")
    @dead = true
    by_key = {}
    arms.each { |k, body| by_key[k - lo] = body }
    slots.each_with_index do |lab, k|
      label(lab)
      body = by_key[k]
      stmts(body) unless body.nil?
      jmp(miss) unless @dead
    end
    label(miss)
    n
  end
end

# -------- rvalue handlers (x is the form, x[0] the head)

def arith_cls(ty, x)
  raise Refused, "#{x[0]} on non-integer type #{ty1(ty)}" unless is_int(ty)
  qcls(ty)
end

def r_wbin(op)
  lambda do |fn, x|
    ty = parse_type(x[1])
    cls = arith_cls(ty, x)
    a = fn.opnd(x[2], cls)
    b = fn.opnd(x[3], cls)
    t = fn.tmp
    fn.emit("#{t} =#{cls} #{op} #{a.t}, #{b.t}")
    fn.narrow(Val.new(t, cls, ty), ty)
  end
end

def r_wneg(fn, x)
  ty = parse_type(x[1])
  cls = arith_cls(ty, x)
  a = fn.opnd(x[2], cls)
  t = fn.tmp
  fn.emit("#{t} =#{cls} sub 0, #{a.t}")
  fn.narrow(Val.new(t, cls, ty), ty)
end

def check_signed(ty, x)
  unless int_is_signed(ty)
    raise Refused, "#{x[0]} on unsigned type #{ty1(ty)} (the IR only emits checked forms for signed types)"
  end
end

# Checked signed add, sub or mul. The operation runs in 64 bits and the result must fit the type; a 64-bit
# add or sub is checked with the sign-bit identities. A 64-bit multiply is refused.
def r_cadd_like(op)
  lambda do |fn, x|
    ty = parse_type(x[1])
    check_signed(ty, x)
    cls = arith_cls(ty, x)
    a = fn.opnd(x[2], cls)
    b = fn.opnd(x[3], cls)
    if ty_size(ty) == 8 && op == "mul"
      # No 128-bit product in QBE: the runtime library says whether the product overflows (be/nfcxx_ldrt.c).
      c = fn.tmp
      fn.emit("#{c} =w call $__nfcxx_smul64_ovf(l #{fn.ext64(a)}, l #{fn.ext64(b)})")
      fn.trap_if(c, :overflow)
      r = fn.tmp
      fn.emit("#{r} =l mul #{fn.ext64(a)}, #{fn.ext64(b)}")
      next Val.new(r, "l", ty)
    end
    if ty_size(ty) == 8
      r = fn.tmp
      fn.emit("#{r} =l #{op == "add" ? "add" : "sub"} #{fn.ext64(a)}, #{fn.ext64(b)}")
      if op == "add"
        x1 = fn.tmp
        x2 = fn.tmp
        x3 = fn.tmp
        fn.emit("#{x1} =l xor #{fn.ext64(a)}, #{r}")
        fn.emit("#{x2} =l xor #{fn.ext64(b)}, #{r}")
        fn.emit("#{x3} =l and #{x1}, #{x2}")
      else
        x1 = fn.tmp
        x2 = fn.tmp
        x3 = fn.tmp
        fn.emit("#{x1} =l xor #{fn.ext64(a)}, #{fn.ext64(b)}")
        fn.emit("#{x2} =l xor #{fn.ext64(a)}, #{r}")
        fn.emit("#{x3} =l and #{x1}, #{x2}")
      end
      c = fn.tmp
      fn.emit("#{c} =w csltl #{x3}, 0")
      fn.trap_if(c, :overflow)
      next Val.new(r, "l", ty)
    end
    # 1-, 2- and 4-byte types: 64-bit result, then it must survive truncation to the type
    r = fn.tmp
    fn.emit("#{r} =l #{op} #{fn.ext64(a)}, #{fn.ext64(b)}")
    fn.fits(r, ty)
  end
end

def r_divrem(op)
  lambda do |fn, x|
    ty = parse_type(x[1])
    cls = arith_cls(ty, x)
    a = fn.opnd(x[2], cls)
    b = fn.opnd(x[3], cls)
    if int_is_signed(ty)
      # One compare on the way through: b + 1 is above 1 (unsigned) exactly when b is neither 0 nor -1, the only two
      # divisors a signed division checks more for.
      rare = fn.newlab
      ok = fn.newlab
      n = fn.tmp
      c = fn.tmp
      fn.emit("#{n} =#{cls} add #{b.t}, 1")
      fn.emit("#{c} =w cule#{cls} #{n}, 1")
      fn.jnz(c, rare, ok)
      fn.label(rare)
      z = fn.tmp
      fn.emit("#{z} =w ceq#{cls} #{b.t}, 0")
      fn.trap_if(z, :divzero)
      o = fn.tmp
      fn.emit("#{o} =w ceq#{cls} #{a.t}, #{int_range(ty)[0]}")
      fn.trap_if(o, :div_overflow) # b is -1 here
      fn.jmp(ok)
      fn.label(ok)
      qop = op == "div" ? "div" : "rem"
    else
      c = fn.tmp
      fn.emit("#{c} =w ceq#{cls} #{b.t}, 0")
      fn.trap_if(c, :divzero)
      qop = op == "div" ? "udiv" : "urem"
    end
    t = fn.tmp
    fn.emit("#{t} =#{cls} #{qop} #{a.t}, #{b.t}")
    fn.narrow(Val.new(t, cls, ty), ty)
  end
end

def r_shift(left)
  lambda do |fn, x|
    ty = parse_type(x[1])
    cls = arith_cls(ty, x)
    a = fn.opnd(x[2], cls)
    b = fn.opnd(x[3])
    width = ty[1] * 8
    bcls = b.cls
    # Trap unless 0 <= count < width. An unsigned compare also rejects negative counts.
    c = fn.tmp
    fn.emit("#{c} =w cult#{bcls} #{b.t}, #{width}")
    fn.trap_unless(c, :shift)
    if left
      op = "shl"
    else
      op = int_is_signed(ty) ? "sar" : "shr"
    end
    t = fn.tmp
    fn.emit("#{t} =#{cls} #{op} #{a.t}, #{b.t}")
    left ? fn.narrow(Val.new(t, cls, ty), ty) : Val.new(t, cls, ty)
  end
end

def r_cneg(fn, x)
  ty = parse_type(x[1])
  check_signed(ty, x)
  cls = arith_cls(ty, x)
  a = fn.opnd(x[2], cls)
  lo = int_range(ty)[0]
  c = fn.tmp
  fn.emit("#{c} =w ceq#{cls} #{a.t}, #{lo}")
  fn.trap_if(c, :overflow)
  t = fn.tmp
  fn.emit("#{t} =#{cls} sub 0, #{a.t}")
  fn.narrow(Val.new(t, cls, ty), ty)
end

def r_fbin(op)
  lambda do |fn, x|
    ty = parse_type(x[1])
    raise Refused, "#{x[0]} on non-float type" if ty[0] != "float"
    cls = qcls(ty)
    a = fn.opnd(x[2], cls)
    b = fn.opnd(x[3], cls)
    t = fn.tmp
    fn.emit("#{t} =#{cls} #{op} #{a.t}, #{b.t}")
    Val.new(t, cls, ty)
  end
end

def r_fneg(fn, x)
  ty = parse_type(x[1])
  raise Refused, "fneg on non-float type" if ty[0] != "float"
  cls = qcls(ty)
  a = fn.opnd(x[2], cls)
  t = fn.tmp
  fn.emit("#{t} =#{cls} neg #{a.t}")
  Val.new(t, cls, ty)
end

def r_bitop(op)
  lambda do |fn, x|
    ty = parse_type(x[1])
    raise Refused, "#{x[0]} on type #{ty1(ty)}" unless is_int(ty) || is_bool(ty)
    cls = qcls(ty)
    a = fn.opnd(x[2], cls)
    b = fn.opnd(x[3], cls)
    t = fn.tmp
    fn.emit("#{t} =#{cls} #{op} #{a.t}, #{b.t}")
    fn.narrow(Val.new(t, cls, ty), ty)
  end
end

def r_not(fn, x)
  ty = parse_type(x[1])
  cls = qcls(ty)
  a = fn.opnd(x[2], cls)
  t = fn.tmp
  if is_bool(ty)
    fn.emit("#{t} =w xor #{a.t}, 1")
    return Val.new(t, "w", ty)
  end
  raise Refused, "not on type #{tyrepr(ty)}" unless is_int(ty)
  fn.emit("#{t} =#{cls} xor #{a.t}, -1")
  fn.narrow(Val.new(t, cls, ty), ty)
end

def r_eqne(op)
  lambda do |fn, x|
    ty = parse_type(x[1])
    cls = qcls(ty)
    a = fn.opnd(x[2], cls)
    b = fn.opnd(x[3], cls)
    t = fn.tmp
    fn.emit("#{t} =w c#{op}#{cls} #{a.t}, #{b.t}")
    Val.new(t, "w", SCALARS["bool"])
  end
end

def r_cmp(op)
  lambda do |fn, x|
    ty = parse_type(x[1])
    cls = qcls(ty)
    a = fn.opnd(x[2], cls)
    b = fn.opnd(x[3], cls)
    fn.fl_cmp_let(x[2], x[3]) if op == "lt.f" && cls == "d"
    if CMP_INT.key?(op)
      raise Refused, "#{op} on non-integer type" if ty[0] != "int" && ty[0] != "ptr"
      name = CMP_INT[op] + cls
    else
      raise Refused, "#{op} on non-float type" if ty[0] != "float"
      name = CMP_FLT[op] + cls
    end
    t = fn.tmp
    fn.emit("#{t} =w #{name} #{a.t}, #{b.t}")
    Val.new(t, "w", SCALARS["bool"])
  end
end

def r_iconv(fn, x)
  dst = parse_type(x[1])
  v = fn.opnd(x[2])
  src = v.ty.nil? ? ["int", 8, false, false] : v.ty
  if (dst[0] != "int" && dst[0] != "ptr") || (src[0] != "int" && src[0] != "ptr")
    raise Refused, "iconv between #{tyrepr(src)} and #{tyrepr(dst)}"
  end
  fn.int_conv(v, src, dst)
end

def r_p2i(fn, x)
  dst = parse_type(x[1])
  v = fn.opnd(x[2], "l")
  fn.int_conv(v, ["ptr", nil], dst)
end

def r_i2p(fn, x)
  dst = parse_type(x[1])
  v = fn.opnd(x[2])
  src = v.ty
  raise Refused, "i2p from #{tyrepr(src)}" if src.nil? || src[0] != "int"
  fn.int_conv(v, src, ["ptr", nil])
end

# Explicit loans affect checking only; their runtime value is the original address.
# Move/copy policy is checked before codegen; both transfer the stored value.
def r_value_transfer(fn, x)
  place = x[2]
  place = place[1] while head_of(place) == "offset" && place.length == 3
  raise BadIR, "#{x[0]} form" unless x.length == 3 && place.is_a?(IRSym) && place.sig == "$"
  r_load(fn, ["load", x[1], x[2]])
end

def r_borrow(fn, x)
  raise BadIR, "borrow form" unless x.length == 5 && x[2].is_a?(IRStr) && ["shared", "exclusive", "two-phase"].include?(x[3])
  pt = parse_type(x[1])
  raise BadIR, "borrow requires pointer type" unless pt[0] == "ptr"
  v = fn.opnd(x[4], "l")
  raise BadIR, "borrow requires pointer operand" unless v.ty && v.ty[0] == "ptr"
  Val.new(v.t, "l", pt)
end

def r_reborrow(fn, x)
  raise BadIR, "reborrow form" unless x.length == 6 && x[2].is_a?(IRStr) && x[4].is_a?(IRStr) && ["shared", "exclusive"].include?(x[3])
  pt = parse_type(x[1])
  raise BadIR, "reborrow requires pointer type" unless pt[0] == "ptr"
  v = fn.opnd(x[5], "l")
  raise BadIR, "reborrow requires pointer operand" unless v.ty && v.ty[0] == "ptr"
  Val.new(v.t, "l", pt)
end

def r_bitcast(fn, x)
  pt = parse_type(x[1])
  if pt[0] == "float" || pt[0] == "int"
    # the bits of an integer as a float of the same size, or back (QBE cast)
    v = fn.opnd(x[2])
    cls = qcls(pt)
    return Val.new(v.t, cls, pt) if v.cls == cls
    ok = { "l" => "d", "d" => "l", "w" => "s", "s" => "w" }[v.cls] == cls
    raise Refused, "bitcast between #{v.cls} and #{cls}" unless ok
    t = fn.tmp
    fn.emit("#{t} =#{cls} cast #{v.t}")
    return Val.new(t, cls, pt)
  end
  v = $safe && fn.sp_safe[fn.cur_let] ? fn.addr_opnd(x[2]) : fn.opnd(x[2], "l")
  Val.new(v.t, "l", pt)
end

def r_i2f(fn, x)
  dst = parse_type(x[1])
  raise Refused, "i2f to non-float" if dst[0] != "float"
  v = fn.opnd(x[2])
  src = v.ty
  raise Refused, "i2f from #{tyrepr(src)}" if src.nil? || src[0] != "int"
  signed = int_is_signed(src) && !src[3]
  # (a small constant is the float it converts to, with no conversion at run time)
  if v.t.is_a?(String) && v.t.match?(/\A-?\d{1,9}\z/) && (signed || !v.t.start_with?("-"))
    t = fn.tmp
    fn.emit("#{t} =#{qcls(dst)} copy #{qcls(dst)}_#{v.t}")
    fn.fl_const_let(v.t.to_i.to_f) if dst[1] == 8
    return Val.new(t, qcls(dst), dst)
  end
  # (and so is a larger signed one that a double holds exactly: the bounds of a range test)
  if v.t.is_a?(String) && v.t.match?(/\A-?\d{10,19}\z/) && signed && dst[1] == 8 && v.cls == "l" &&
     v.t.to_i.abs < (1 << 63) && v.t.to_i.to_f.to_i == v.t.to_i
    t = fn.tmp
    fn.emit("#{t} =d copy d_#{py_float_repr(v.t.to_i.to_f)}")
    fn.fl_const_let(v.t.to_i.to_f)
    return Val.new(t, "d", dst)
  end
  op = { ["w", true] => "swtof", ["l", true] => "sltof", ["w", false] => "uwtof", ["l", false] => "ultof" }[[v.cls, signed]]
  t = fn.tmp
  fn.emit("#{t} =#{qcls(dst)} #{op} #{v.t}")
  Val.new(t, qcls(dst), dst)
end

def r_fconv(fn, x)
  dst = parse_type(x[1])
  v = fn.opnd(x[2])
  raise Refused, "fconv between non-float types" if dst[0] != "float" || v.ty.nil? || v.ty[0] != "float"
  return Val.new(v.t, v.cls, dst) if qcls(dst) == v.cls
  t = fn.tmp
  if v.cls == "s"
    fn.emit("#{t} =d exts #{v.t}")
  else
    fn.emit("#{t} =s truncd #{v.t}")
  end
  Val.new(t, qcls(dst), dst)
end

# Float to integer with the trap of section 4: NaN or a value that does not fit the type. The test is done
# in double, where the bounds of each integer range are exact, so a float source is widened first.
def r_cf2i(fn, x)
  dst = parse_type(x[1])
  raise Refused, "cf2i to #{tyrepr(dst)}" if !is_int(dst) || is_bool(dst)
  v = fn.opnd(x[2])
  raise Refused, "cf2i from non-float" if v.ty.nil? || v.ty[0] != "float"
  d = v.t
  if v.cls == "s"
    d = fn.tmp
    fn.emit("#{d} =d exts #{v.t}")
  end
  # the tests around this conversion already keep the double inside a long (fl_in_long?): no trap to test for
  if v.cls == "d" && dst[1] == 8 && int_is_signed(dst) && fn.fl_in_long?(x[2])
    t = fn.tmp
    fn.emit("#{t} =l dtosi #{d}")
    return fn.narrow(Val.new(t, "l", dst), dst)
  end
  lo, hi = cf2i_bounds(dst)
  c1 = fn.tmp
  c2 = fn.tmp
  c3 = fn.tmp
  fn.emit("#{c1} =w #{lo[0]} #{d}, #{lo[1]}")
  fn.emit("#{c2} =w #{hi[0]} #{d}, #{hi[1]}")
  fn.emit("#{c3} =w and #{c1}, #{c2}")
  fn.trap_unless(c3, :float_cast)
  conv = int_is_signed(dst) ? "dtosi" : "dtoui"
  cls = dst[1] == 8 ? "l" : "w"
  t = fn.tmp
  fn.emit("#{t} =#{cls} #{conv} #{d}")
  fn.narrow(Val.new(t, cls, dst), dst)
end

# Comparisons that a double d must satisfy to truncate into ty: (op, literal) for the lower and the upper bound.
# Lower: d > MIN-1 (32-bit and smaller), or d >= MIN for 64-bit (no double lies strictly between -2^63-1 and -2^63).
# Upper: d < MAX+1.
def cf2i_bounds(ty)
  signed = int_is_signed(ty)
  bits = ty[1] * 8
  if signed
    if bits == 64
      lo = ["cged", py_float_repr((-(1 << 63)).to_f)]
    else
      lo = ["cgtd", py_float_repr((-(1 << (bits - 1)) - 1).to_f)]
    end
    hi = ["cltd", py_float_repr((1 << (bits - 1)).to_f)]
  else
    lo = ["cgtd", "-1.0"]
    hi = ["cltd", py_float_repr((bits == 64 ? 1 << 64 : 1 << bits).to_f)]
  end
  [[lo[0], "d_" + lo[1]], [hi[0], "d_" + hi[1]]]
end

def r_offset(fn, x)
  raise BadIR, "offset form" unless x.length == 3
  safe = $safe && fn.sp_safe[fn.cur_let]   # an access-only pointer into a slot (sp_safe_regs)
  a = safe ? fn.addr_opnd(x[1]) : fn.opnd(x[1], "l")
  if reg?(x[2])
    # a byte count in an integer register (signed): the address plus it
    k = fn.opnd(x[2])
    kl = k.t
    if k.cls != "l"
      kl = fn.tmp
      fn.emit("#{kl} =l #{!k.ty.nil? && k.ty[0] == "int" && k.ty[2] && !k.ty[3] ? "extsw" : "extuw"} #{k.t}")
    end
    t = fn.tmp
    fn.emit("#{t} =l add #{a.t}, #{kl}")
    t = sp_derive(fn, a.t, t) if $safe && !safe
    return Val.new(t, "l", ["ptr", nil])
  end
  n = as_int(x[2])
  t = fn.tmp
  fn.emit("#{t} =l add #{a.t}, #{n}")
  if $safe && !safe
    sz = sp_static_size(fn, x[1])
    t = sp_derive(fn, a.t, t) unless !sz.nil? && n >= 0 && n <= sz   # a member of a named object is in it
  end
  Val.new(t, "l", ["ptr", nil])
end

# The SIZE of index and pdiff: a number, or a register (a VLA element type) as an l-class QBE operand.
def size_text(fn, s)
  if s.is_a?(String) && reg?(s)
    v = fn.opnd(s)
    return v.t if v.cls == "l"
    t = fn.tmp
    fn.emit("#{t} =l extuw #{v.t}")
    return t
  end
  as_int(s).to_s
end

def r_index(fn, x)
  base = fn.opnd(x[1], "l")
  idx = fn.opnd(x[2])
  size = size_text(fn, x[3])
  if idx.cls == "l"
    i64 = idx.t
  elsif !idx.ty.nil? && idx.ty[0] == "int" && idx.ty[2] && !idx.ty[3]
    i64 = fn.tmp
    fn.emit("#{i64} =l extsw #{idx.t}")
  else
    i64 = fn.tmp
    fn.emit("#{i64} =l extuw #{idx.t}")
  end
  m = fn.tmp
  fn.emit("#{m} =l mul #{i64}, #{size}")
  t = fn.tmp
  fn.emit("#{t} =l add #{base.t}, #{m}")
  t = sp_derive(fn, base.t, t) if $safe
  Val.new(t, "l", ["ptr", nil])
end

def r_pdiff(fn, x)
  a = fn.opnd(x[1], "l")
  b = fn.opnd(x[2], "l")
  size = size_text(fn, x[3])
  raise Refused, "pdiff with element size 0" if size == "0"
  d = fn.tmp
  fn.emit("#{d} =l sub #{a.t}, #{b.t}")
  t = fn.tmp
  fn.emit("#{t} =l div #{d}, #{size}")
  Val.new(t, "l", ["int", 8, true, false])
end

# -fsafe-pointers (docs/notes/safe-pointers.md, the runtime is lib/safeptr/nfcxx_safeptr.c): every load and store
# through a computed address is preceded by __nfcxx_sp_check(addr, size, file, line), and the result of pointer arithmetic
# (offset, index) goes through __nfcxx_sp_derive(base, result, file, line), which fails when it leaves base's object.
# Slots whose address escapes are registered with the runtime at function entry (__nfcxx_sp_frame) and released at each
# return (__nfcxx_sp_leave), the defined globals and strings by a constructor of the module (__nfcxx_sp_globals). Each
# registered object gets one byte of padding, so the address one past its end is never another object's start.
$safe = false
$inline_copies = false
$string_data = false
$dispatch_tables = false
SP_LEAVE = "#sp-leave"

# A load or store at a slot or a global needs no check: the address is the object's own, the type its own.
def sp_static_addr?(op)
  op.is_a?(IRSym) && (op.sig == "$" || op.sig == "@")
end

# The size of the object a static address names, or nil.
def sp_static_size(fn, op)
  return nil unless op.is_a?(IRSym)
  return fn.slot_sizes[op.name] if op.sig == "$"
  return nil if op.sig != "@" || fn.mod.thread.key?(op.name)
  return fn.mod.gsizes[op.name] if fn.mod.gsizes.key?(op.name)
  fn.mod.strings.key?(op.name) ? fn.mod.strings[op.name].length : nil
end

# The signature of a function or of a call through a pointer, as the hash the runtime compares (32-bit FNV-1a): the
# QBE class of the result and of each parameter up to "...", an aggregate by value as its size and alignment (the QBE
# type names are per module). Both sides are made from the QBE classes the emitter gives them, so a call that matches
# its callee's ABI matches its hash; the C++ types themselves (int* against long*) are not compared.
def sp_sig(mod, rcls, parts)
  canon = lambda do |c|
    next c unless c.start_with?(":")
    a = mod.abi.values.find { |t| t.tn == c }
    a.nil? ? c : "a#{a.size}.#{a.align}"
  end
  text = canon.call(rcls) + "("
  parts.each do |p|
    c = p.split(" ")[0]
    text += canon.call(c) + ","
    break if c == "..."
  end
  h = 0x811c9dc5
  text.each_byte { |b| h = ((h ^ b) * 0x01000193) & 0xffffffff }
  h
end

# The file and line arguments of a check: the last (loc ...), or none (the report says "?").
def sp_where(fn)
  return "l 0, w 0" if fn.loc.nil?
  idx = (fn.mod.ubfiles[fn.loc[0]] ||= fn.mod.ubfiles.length)
  "l $__nfcxx_ubf#{idx}, w #{fn.loc[1]}"
end

# The check of an access of n bytes at addr. The runtime's per-thread cache of the last two objects checks found
# (struct sp_tcache, lib/safeptr/nfcxx_safeptr.c: lo0 hi0 lo1 hi1 gen, eight bytes each) is tested inline: the access is
# good when it lies in one of them and the cache's generation is the runtime's (__nfcxx_sp_gen); only a miss calls
# __nfcxx_sp_check, which also fills the cache. The miss branch is the first successor, so QBE puts the call out of line.
def sp_check(fn, addr, n)
  fn.emit("call $__nfcxx_sp_check(l #{addr}, l #{n}, #{sp_where(fn)})")
end

def sp_derive(fn, base, res)
  r = fn.tmp
  fn.emit("#{r} =l call $__nfcxx_sp_derive(l #{base}, l #{res}, #{sp_where(fn)})")
  r
end

# The address of an access: a static one is not checked, any other gets a check of n bytes (n: a size, or a scalar type,
# whose size is taken after the operand, so that an error in either is reported in the order of the unchecked emitter).
def sp_access(fn, op, n)
  return fn.opnd(op, "l") unless $safe
  return fn.addr_opnd(op) if sp_static_addr?(op)
  return fn.opnd(op, "l") if reg?(op) && fn.sp_safe[op.byteslice(1, op.bytesize - 1).to_i]
  v = fn.opnd(op, "l")
  sp_check(fn, v.t, n.is_a?(Array) ? ty_size(n) : n)
  v
end

# Volatile accesses. QBE has no volatile: its load optimisation forwards a store to a later load of the same
# address, merges equal loads, and drops a load whose result is unused. So a volatile access is never written as a
# QBE load or store. It is a call of a small helper function (defined in the module, so a call QBE cannot look into
# or inline) that does the one real access. A call is neither merged nor removed, calls keep their order, and the
# address operand of the call makes a stack slot escape, so a volatile local stays in memory (QBE promotes a slot
# only when loads and stores are its sole uses). Cost: one call per access.
def vhelper(mod, op, cls)
  kind = op.start_with?("load") ? "ld" : "st"
  suffix = op.byteslice(kind == "ld" ? 4 : 5, op.bytesize)
  name = "__pathb_v#{kind}_#{suffix}"
  unless mod.vhelpers.key?(name)
    if kind == "ld"
      mod.vhelpers[name] = ["function #{cls} $#{name}(l %p) {", "@start", "\t%v =#{cls} #{op} %p", "\tret %v", "}", ""]
    else
      mod.vhelpers[name] = ["function $#{name}(l %p, #{cls} %v) {", "@start", "\t#{op} %v, %p", "\tret", "}", ""]
    end
  end
  name
end

def r_load(fn, x)
  raise BadIR, "load form" if x.length != 3
  vol = x[0] == "load.v"
  ty = parse_type(x[1])
  raise Refused, "load of an aggregate (aggregates are addresses)" if is_agg(ty)
  addr = sp_access(fn, x[2], ty)
  op, cls = load_op(ty)
  t = fn.tmp
  if vol
    fn.emit("#{t} =#{cls} call $#{vhelper(fn.mod, op, cls)}(l #{addr.t})")
  else
    fn.emit("#{t} =#{cls} #{op} #{addr.t}")
  end
  if ty[0] == "int" && ty[3]
    # A bool object may hold bytes other than 0 and 1 (memcpy, a union, a char alias). The IR and the rest of the
    # emitter assume a bool operand is 0 or 1 (! is xor 1, == compares bits), so a load normalises: nonzero is true.
    t0 = t
    t = fn.tmp
    fn.emit("#{t} =w cnew #{t0}, 0")
  end
  Val.new(t, cls, ty)
end

LOAD_INT = {
  [1, true] => "loadsb", [1, false] => "loadub", [2, true] => "loadsh", [2, false] => "loaduh",
  [4, true] => "loadw", [4, false] => "loadw", [8, true] => "loadl", [8, false] => "loadl",
}

def load_op(ty)
  return ["loadl", "l"] if ty[0] == "ptr" || ty[0] == "fn"
  return (ty[1] == 4 ? ["loads", "s"] : ["loadd", "d"]) if ty[0] == "float"
  if ty[0] == "int"
    size = ty[1]
    signed = ty[2]
    isbool = ty[3]
    return ["loadub", "w"] if isbool
    return [LOAD_INT[[size, signed]], size <= 4 ? "w" : "l"]
  end
  raise Refused, "load of type #{tyrepr(ty)}"
end

def r_call(fn, x)
  # (call TYPE CALLEE [(variadic N)] ARG*): with (variadic N) the first N arguments match named parameters
  # and the QBE call gets "..." after them, so the callee's register-save prologue is set up (%al).
  ret = parse_type(x[1])
  # A direct call of a function symbol needs no cell: the linker routes it through the PLT.
  callee = x[2].is_a?(IRSym) && x[2].sig == "&" ? Val.new("$" + qsym(x[2].name), "l", ["ptr", ["fn"]]) : fn.opnd(x[2])
  fn.returns_twice = true if x[2].is_a?(IRSym) && RETURNS_TWICE.include?(x[2].name)
  rest = x.drop(3)
  nfixed = nil
  if !rest.empty? && head_of(rest[0]) == "variadic"
    nfixed = as_int(rest[0][1])
    rest = rest.drop(1)
    raise BadIR, "call: (variadic #{nfixed}) with only #{rest.length} arguments" if nfixed > rest.length
  end
  # An aggregate argument is (byval TYPE ADDR), an aggregate result (sret TYPE ADDR) first. With an (abi-type ...) for
  # the type they are passed the way the C calling convention says (QBE classifies its aggregate types); without one
  # (older IR) they are plain addresses.
  sret = nil
  args = []
  cints = 0   # integer argument registers used so far (even_pad?)
  rest.each_with_index do |a, i|
    h = head_of(a)
    # (hidden-dest T DEST): a class result on AArch64 is passed in x8 by the SSA route (scripts/pathb-ssa-qbe.rb); this emitter has
    # no such convention, so the unit is refused (exit status 3), not miscompiled.
    raise Refused, "call with a hidden result (AArch64 x8 convention: SSA route only)" if h == "hidden-dest"
    if h == "sret" || h == "byval"
      raise BadIR, "call: bad #{form_text(a)}" if a.length != 3
      info = abi_of(fn.mod, a[1])
      if info.nil?
        args << [fn.opnd(a[2], "l"), nil]
        cints += 1
      else
        raise Refused, "aggregate #{pstr(parse_type(a[1])[2])} by value: #{info.why}" if info.shape == "unsupported"
        if h == "sret"
          raise BadIR, "call: sret is not the first argument" if i != 0
          sret = [info, fn.opnd(a[2], "l")]
          args << nil
        else
          if even_pad?(info, cints)
            # the register AAPCS64 skips (even_pad?). A pad before the "..." boundary is a named argument, so the boundary moves
            nfixed += 1 if nfixed && args.size < nfixed
            args << [Val.new("0", "l", nil), nil]
            cints += 1
          end
          args << [fn.opnd(a[2], "l"), info]
          cints += info.ints.to_i unless info.shape == "empty"
        end
      end
    else
      v = fn.opnd(a)
      args << [v, nil]
      cints += 1 unless v.cls == "s" || v.cls == "d"
    end
  end
  parts = []
  args.each_with_index do |a, i|
    parts << "..." if i == nfixed
    next if a.nil?
    v, info = a
    raise Refused, "call argument without a class" if v.cls.nil?
    if info.nil?
      parts << "#{v.cls} #{v.t}"
    elsif info.shape != "empty"
      parts << "#{info.tn} #{v.t}"
    end
  end
  parts << "..." if !nfixed.nil? && nfixed == args.length
  if $safe && x[2].is_a?(IRSym) && x[2].sig == "&" && SP_MEMFN.key?(x[2].name) && args.length == 3 && !args.include?(nil)
    # the library's block functions: both ranges are checked here, since the library itself is not
    n = args[2][0]
    SP_MEMFN[x[2].name].each { |i| sp_check(fn, args[i][0].t, n.t) } if n.cls == "l"
  end
  target = callee.t
  if $safe && !(x[2].is_a?(IRSym) && x[2].sig == "&")
    # a call through a pointer: the callee must be a function with this signature (see sp_sig)
    rcls = !sret.nil? ? (sret[0].shape == "empty" ? "" : sret[0].tn) : ret == VOID ? "" : qcls(ret)
    fn.emit("call $__nfcxx_sp_call(l #{target}, l #{sp_sig(fn.mod, rcls, parts)}, #{sp_where(fn)})")
  end
  if !sret.nil?
    info, dest = sret
    if info.shape == "empty"
      fn.emit("call #{target}(#{parts.join(", ")})")
    else
      t = fn.tmp
      fn.emit("#{t} =#{info.tn} call #{target}(#{parts.join(", ")})")
      fn.emit("call $memmove(l #{dest.t}, l #{t}, l #{info.size})")
    end
    return nil
  end
  if ret == VOID
    fn.emit("call #{target}(#{parts.join(", ")})")
    return nil
  end
  cls = qcls(ret)
  t = fn.tmp
  fn.emit("#{t} =#{cls} call #{target}(#{parts.join(", ")})")
  Val.new(t, cls, ret)
end

# Library functions whose pointer arguments (by index) span the length in argument 2.
SP_MEMFN = { "memcpy" => [0, 1], "memmove" => [0, 1], "memset" => [0], "memcmp" => [0, 1], "bcmp" => [0, 1] }

# (vaarg TYPE ADDR): the next variadic argument of the va_list at ADDR. QBE's vaarg takes w, l, s and d.
def r_vaarg(fn, x)
  raise BadIR, "vaarg form" if x.length != 3
  ty = parse_type(x[1])
  raise Refused, "vaarg of type #{tyrepr(ty)}" if is_agg(ty) || ty[0] == "fn"
  cls = qcls(ty)
  ap = fn.opnd(x[2], "l")
  t = fn.tmp
  fn.emit("#{t} =#{cls} vaarg #{ap.t}")
  Val.new(t, cls, ty)
end

# (alloca SIZE): __builtin_alloca. SIZE bytes of dynamic stack, 16-byte aligned, that live until the function returns
# (QBE alloc16 in the middle of a function: the stack pointer moves down and the epilogue restores it). Executed again
# in a loop it allocates again, as alloca does; nothing is released earlier, there is no block scope.
def r_alloca(fn, x)
  raise BadIR, "alloca form" if x.length != 2
  sz = fn.opnd(x[1])
  raise Refused, "alloca size of type #{tyrepr(sz.ty)}" if sz.ty.nil? || sz.ty[0] != "int"
  size = sz.t
  if sz.cls != "l"
    size = fn.tmp
    fn.emit("#{size} =l extuw #{sz.t}")
  end
  t = fn.tmp
  fn.emit("#{t} =l alloc16 #{size}")
  Val.new(t, "l", ["ptr", nil])
end

RVAL = {
  "alloca" => ->(fn, x) { r_alloca(fn, x) },
  "vaarg" => ->(fn, x) { r_vaarg(fn, x) },
  "load" => ->(fn, x) { r_load(fn, x) },
  "load.v" => ->(fn, x) { r_load(fn, x) },
  "wadd" => r_wbin("add"), "wsub" => r_wbin("sub"), "wmul" => r_wbin("mul"),
  "wneg" => ->(fn, x) { r_wneg(fn, x) },
  "cadd" => r_cadd_like("add"), "csub" => r_cadd_like("sub"), "cmul" => r_cadd_like("mul"),
  "cneg" => ->(fn, x) { r_cneg(fn, x) },
  "cdiv" => r_divrem("div"), "crem" => r_divrem("rem"),
  "cshl" => r_shift(true), "cshr" => r_shift(false), "wshl" => r_shift(true),
  "fadd" => r_fbin("add"), "fsub" => r_fbin("sub"), "fmul" => r_fbin("mul"), "fdiv" => r_fbin("div"),
  "fneg" => ->(fn, x) { r_fneg(fn, x) },
  "and" => r_bitop("and"), "or" => r_bitop("or"), "xor" => r_bitop("xor"),
  "not" => ->(fn, x) { r_not(fn, x) },
  "eq" => r_eqne("eq"), "ne" => r_eqne("ne"),
  "lt.s" => r_cmp("lt.s"), "le.s" => r_cmp("le.s"), "lt.u" => r_cmp("lt.u"), "le.u" => r_cmp("le.u"),
  "lt.f" => r_cmp("lt.f"), "le.f" => r_cmp("le.f"),
  "iconv" => ->(fn, x) { r_iconv(fn, x) }, "p2i" => ->(fn, x) { r_p2i(fn, x) },
  "i2p" => ->(fn, x) { r_i2p(fn, x) }, "bitcast" => ->(fn, x) { r_bitcast(fn, x) },
  "borrow" => ->(fn, x) { r_borrow(fn, x) },
  "move-value" => ->(fn, x) { r_value_transfer(fn, x) },
  "copy-value" => ->(fn, x) { r_value_transfer(fn, x) },
  "reborrow" => ->(fn, x) { r_reborrow(fn, x) },
  "i2f" => ->(fn, x) { r_i2f(fn, x) }, "u2f" => ->(fn, x) { r_i2f(fn, x) },
  "fconv" => ->(fn, x) { r_fconv(fn, x) }, "cf2i" => ->(fn, x) { r_cf2i(fn, x) },
  "offset" => ->(fn, x) { r_offset(fn, x) }, "index" => ->(fn, x) { r_index(fn, x) },
  "pdiff" => ->(fn, x) { r_pdiff(fn, x) },
  "bfload" => ->(fn, x) { r_bfload(fn, x) }, "bfload.v" => ->(fn, x) { r_bfload(fn, x) },
  "call-borrow" => ->(fn, x) {
    unless x.length >= 5 && head_of(x[1]) == 'ptr' && x[2].is_a?(IRStr) &&
           (x[3] == 'root' || (head_of(x[3]) == 'parent' && x[3].length == 2 && x[3][1].is_a?(IRStr))) &&
           x[4].is_a?(IRSym) && x[4].sig == '&'
      raise BadIR, 'call-borrow form'
    end
    r_call(fn, ['call', x[1], x[4]] + x.drop(5))
  },
  "call" => ->(fn, x) { r_call(fn, x) }, "rdtsc" => ->(fn, x) { r_rdtsc(fn, x) },
  "eh-exc" => ->(fn, x) { r_eh_reg(fn, x) }, "eh-sel" => ->(fn, x) { r_eh_reg(fn, x) },
}

# -------- statement handlers

def s_block(fn, x)
  fn.stmts(x.drop(1))
end

def s_let(fn, x)
  raise BadIR, "let form" if x.length != 4
  raise BadIR, "let without a register" unless reg?(x[1])
  n = x[1].byteslice(1, x[1].bytesize - 1).to_i
  ty = parse_type(x[2])
  raise Refused, "register of aggregate type" if is_agg(ty)
  fn.declare_reg(n, ty)
  fn.cur_let = n
  v = fn.rval(x[3], ty)
  fn.cur_let = nil
  raise BadIR, "void value assigned to a register" if v.nil?
  if v.cls != fn.regs[n][1]
    raise Refused, "let %#{n}: value class #{v.cls}, register class #{fn.regs[n][1]}"
  end
  fn.set_reg(n, v)
end

def s_set(fn, x)
  fn.fl_new_run
  n = x[1].byteslice(1, x[1].bytesize - 1).to_i
  v = fn.opnd(x[2])
  fn.set_reg(n, v)
end

def s_store(fn, x)
  vol = x[0] == "store.v"
  ty = parse_type(x[1])
  raise Refused, "store of an aggregate type" if is_agg(ty)
  addr = sp_access(fn, x[2], ty)
  # EDG's exception runtime (libC.a, not instrumented) links the frames' EH stack entries through this global; publishing
  # a slot there is not an escape to instrumented code (safe pointers: the slot needs no registration).
  eh = $safe && x[2].is_a?(IRSym) && x[2].sig == "@" && x[2].name == SP_EH_ENTRY && sp_static_addr?(x[3])
  val = eh ? fn.addr_opnd(x[3]) : fn.opnd(x[3])
  if ty[0] == "ptr" || ty[0] == "fn" || (ty[0] == "int" && ty[1] == 8)
    op = "storel"
    cls = "l"
  elsif ty[0] == "float"
    op, cls = ty[1] == 4 ? ["stores", "s"] : ["stored", "d"]
  elsif ty[0] == "int"
    op = { 1 => "storeb", 2 => "storeh", 4 => "storew" }[ty[1]]
    cls = "w"
  else
    raise Refused, "store of type #{tyrepr(ty)}"
  end
  raise Refused, "store class mismatch: value #{val.cls}, store #{cls}" if val.cls != cls
  if vol
    fn.emit("call $#{vhelper(fn.mod, op, cls)}(l #{addr.t}, #{cls} #{val.t})")
  else
    fn.emit("#{op} #{val.t}, #{addr.t}")
  end
end

# ---- bit-fields. (bfload T UNIT ADDR BOFF WIDTH) reads the UNIT-byte storage unit at ADDR and extracts WIDTH bits from
# bit BOFF (little-endian bit numbering); the result has type T (sign-extended when T is signed, else zero-extended).
# (bfstore T UNIT ADDR BOFF WIDTH VALUE) replaces those bits of the unit with the low WIDTH bits of VALUE and leaves
# the others alone. The unit is accessed whole (a read-modify-write for the store).
BF_LOAD = { 1 => "loadub", 2 => "loaduh", 4 => "loadw", 8 => "loadl" }
BF_STORE = { 1 => "storeb", 2 => "storeh", 4 => "storew", 8 => "storel" }

def bf_args(x, nargs)
  raise BadIR, "#{x[0]} form" if x.length != nargs
  unit = as_int(x[2])
  boff = as_int(x[4])
  width = as_int(x[5])
  raise BadIR, "#{x[0]}: unit #{unit}" unless BF_LOAD.key?(unit)
  raise BadIR, "#{x[0]}: bits #{boff}+#{width} outside a #{unit}-byte unit" if width < 1 || boff < 0 || boff + width > unit * 8
  [unit, boff, width]
end

def bf_mask(width, cls)
  wrap_int((1 << width) - 1, cls)
end

def r_bfload(fn, x)
  vol = x[0] == "bfload.v"
  unit, boff, width = bf_args(x, 6)
  ty = parse_type(x[1])
  raise Refused, "bit-field of type #{tyrepr(ty)}" if ty[0] != "int"
  addr = sp_access(fn, x[3], unit)
  ucls = unit == 8 ? "l" : "w"
  ubits = unit == 8 ? 64 : 32
  t = fn.tmp
  if vol
    # a volatile bit-field: the whole unit is read once, through the volatile helper (see vhelper)
    fn.emit("#{t} =#{ucls} call $#{vhelper(fn.mod, BF_LOAD[unit], ucls)}(l #{addr.t})")
  else
    fn.emit("#{t} =#{ucls} #{BF_LOAD[unit]} #{addr.t}")
  end
  # Extraction is a shift pair (to the top of the register, then back down), never an `and` with a low mask: QBE's
  # width analysis (copy.c, "redundant and mask") drops such an `and` wrongly when the value comes round a loop through
  # memory (a phi it has visited and failed on is taken as narrow), which a do { } while (0) in a macro is enough
  # to produce. Shifts are never removed that way.
  if ubits - boff - width > 0
    t2 = fn.tmp
    fn.emit("#{t2} =#{ucls} shl #{t}, #{ubits - boff - width}")
    t = t2
  end
  if ubits - width > 0
    t2 = fn.tmp
    fn.emit("#{t2} =#{ucls} #{int_is_signed(ty) && !ty[3] ? "sar" : "shr"} #{t}, #{ubits - width}")
    t = t2
  end
  tcls = qcls(ty)
  if tcls != ucls
    t2 = fn.tmp
    if tcls == "l"
      fn.emit("#{t2} =l #{int_is_signed(ty) && !ty[3] ? "extsw" : "extuw"} #{t}")
    else
      fn.emit("#{t2} =w copy #{t}")
    end
    t = t2
  end
  Val.new(t, tcls, ty)
end

def s_bfstore(fn, x)
  vol = x[0] == "bfstore.v"
  unit, boff, width = bf_args(x, 7)
  ty = parse_type(x[1])
  raise Refused, "bit-field of type #{tyrepr(ty)}" if ty[0] != "int"
  addr = sp_access(fn, x[3], unit)
  val = fn.opnd(x[6])
  ucls = unit == 8 ? "l" : "w"
  ubits = unit == 8 ? 64 : 32
  raise Refused, "bit-field store of a value of class #{val.cls}" if val.cls != qcls(ty)
  v = val.t
  if val.cls != ucls
    t2 = fn.tmp
    fn.emit(ucls == "l" ? "#{t2} =l extuw #{v}" : "#{t2} =w copy #{v}")
    v = t2
  end
  old = fn.tmp
  if vol
    fn.emit("#{old} =#{ucls} call $#{vhelper(fn.mod, BF_LOAD[unit], ucls)}(l #{addr.t})")
  else
    fn.emit("#{old} =#{ucls} #{BF_LOAD[unit]} #{addr.t}")
  end
  # The value's low WIDTH bits, moved to bit BOFF: a shift pair again (see r_bfload), no `and` with a low mask.
  if width < ubits
    t2 = fn.tmp
    fn.emit("#{t2} =#{ucls} shl #{v}, #{ubits - width}")
    v = t2
    if ubits - width - boff > 0
      t2 = fn.tmp
      fn.emit("#{t2} =#{ucls} shr #{v}, #{ubits - width - boff}")
      v = t2
    end
  end
  # (no ~ here: mruby's bigint gets the complement of a negative number wrong)
  clear = ((1 << ubits) - 1) ^ (((1 << width) - 1) << boff)
  nw = v
  if clear != 0
    keep = fn.tmp
    if boff + width == ubits
      # the field is the top of the unit, so the bits to keep are a low mask: shifts again
      fn.emit("#{keep} =#{ucls} shl #{old}, #{ubits - boff}")
      k2 = fn.tmp
      fn.emit("#{k2} =#{ucls} shr #{keep}, #{ubits - boff}")
      keep = k2
    else
      fn.emit("#{keep} =#{ucls} and #{old}, #{wrap_int(clear, ucls)}")
    end
    nw = fn.tmp
    fn.emit("#{nw} =#{ucls} or #{keep}, #{v}")
  end
  if vol
    fn.emit("call $#{vhelper(fn.mod, BF_STORE[unit], ucls)}(l #{addr.t}, #{ucls} #{nw})")
  else
    fn.emit("#{BF_STORE[unit]} #{nw}, #{addr.t}")
  end
end

# (vlaalloc $"slot" SIZE): the storage of a variable-length array. The slot receives the address of SIZE bytes of
# dynamic stack (QBE: alloc16 outside @start, released when the function returns). QBE cannot give the space back
# at the end of a block, so each statement keeps its capacity in a hidden slot (zero at function entry): the
# storage is allocated again only when SIZE exceeds it, and then for max(SIZE, 2 * capacity) bytes. Executing the
# statement again (a loop body, a backward goto) ends the previous array's lifetime, so its storage is reused, and
# the stack a function uses stays within a constant factor of its largest array.
def s_vlaalloc(fn, x)
  raise BadIR, "vlaalloc form" if x.length != 3
  slot = fn.opnd(x[1], "l")
  sz = fn.opnd(x[2])
  raise Refused, "vlaalloc size of type #{tyrepr(sz.ty)}" if sz.ty.nil? || sz.ty[0] != "int"
  size = sz.t
  if sz.cls != "l"
    size = fn.tmp
    fn.emit("#{size} =l extuw #{sz.t}")
  end
  capq = "%vc#{fn.nvla}"
  fn.nvla += 1
  fn.allocs << "\t#{capq} =l alloc8 8"
  fn.inits << "\tstorel 0, #{capq}"
  cap = fn.tmp
  fn.emit("#{cap} =l loadl #{capq}")
  need = fn.tmp
  fn.emit("#{need} =w cultl #{cap}, #{size}")
  grow = fn.newlab
  fix = fn.newlab
  alloc = fn.newlab
  done = fn.newlab
  fn.jnz(need, grow, done)
  fn.label(grow)
  dbl = fn.tmp
  fn.emit("#{dbl} =l add #{cap}, #{cap}")
  fn.emit("storel #{dbl}, #{capq}")
  lt = fn.tmp
  fn.emit("#{lt} =w cultl #{dbl}, #{size}")
  fn.jnz(lt, fix, alloc)
  fn.label(fix)
  fn.emit("storel #{size}, #{capq}")
  fn.label(alloc)
  n = fn.tmp
  fn.emit("#{n} =l loadl #{capq}")
  p = fn.tmp
  fn.emit("#{p} =l alloc16 #{n}")
  fn.emit("storel #{p}, #{slot.t}")
  fn.label(done)
end

def s_copy(fn, x)
  # BYTES is a constant, or a register of type unsigned_long (a run-time length, from llvm-to-pathb.rb)
  n = x[1].is_a?(String) && x[1][0] == "%" ? fn.opnd(x[1], "l").t : as_int(x[1])
  dst = fn.opnd(x[2], "l")
  src = fn.opnd(x[3], "l")
  return if n == 0
  if $safe
    sp_check(fn, dst.t, n)
    sp_check(fn, src.t, n)
  end
  if $inline_copies && n.is_a?(Integer) && n <= 32 && n % 8 == 0
    # A short constant copy (an LO is 24 bytes) is word loads then word stores: no libc call. Every
    # word is loaded before the first store, so an overlapping source and destination copy like memmove.
    words = (0...(n / 8)).map do |i|
      addr = src.t
      if i > 0
        addr = fn.tmp
        fn.emit("#{addr} =l add #{src.t}, #{8 * i}")
      end
      v = fn.tmp
      fn.emit("#{v} =l loadl #{addr}")
      v
    end
    words.each_with_index do |v, i|
      addr = dst.t
      if i > 0
        addr = fn.tmp
        fn.emit("#{addr} =l add #{dst.t}, #{8 * i}")
      end
      fn.emit("storel #{v}, #{addr}")
    end
    return
  end
  fn.emit("call $memmove(l #{dst.t}, l #{src.t}, l #{n})")
end

# (zero-fill BYTES DST): clear an aggregate object (the part of a constant initializer that names no element).
def s_zero_fill(fn, x)
  n = x[1].is_a?(String) && x[1][0] == "%" ? fn.opnd(x[1], "l").t : as_int(x[1])
  dst = fn.opnd(x[2], "l")
  return if n == 0
  sp_check(fn, dst.t, n) if $safe
  fn.emit("call $memset(l #{dst.t}, w 0, l #{n})")
end

# (vastart ADDR): start the va_list at ADDR (the enclosing function must have an (ellipsis) parameter).
def s_vastart(fn, x)
  raise BadIR, "vastart form" if x.length != 2
  ap = fn.opnd(x[1], "l")
  fn.emit("vastart #{ap.t}")
end

def s_eval(fn, x)
  e = x[1]
  if head_of(e) == "call"
    r_call(fn, e)
    return
  end
  fn.rval(e)
end

def s_bounds(fn, x)
  # (bounds IDX N): N is a number, or a register holding the run-time length of a variable-length array; a register
  # bound and its index are both 64-bit (the lowering converts).
  idx = fn.opnd(x[1])
  n = reg?(x[2]) ? nil : as_int(x[2])
  raise Refused, "bounds on a non-integer index" if idx.ty.nil? || idx.ty[0] != "int"
  cls = idx.cls
  c = fn.tmp
  if n.nil?
    nv = fn.opnd(x[2], "l")
    raise BadIR, "bounds: a register bound needs a 64-bit index" if cls != "l"
    fn.emit("#{c} =w cultl #{idx.t}, #{nv.t}")
  else
    fn.emit("#{c} =w cult#{cls} #{idx.t}, #{wrap_int(n, cls)}")
  end
  fn.trap_unless(c, :bounds)
end

# (trap): the instruction gcc's __builtin_trap and asm("ud2") are, QBE's hlt (ud2 on x86-64): SIGILL, not the SIGABRT of
# the checked operations. It ends the block like (unreachable).
def s_trap(fn, x)
  raise BadIR, "trap form" if x.length != 1
  fn.hlt
end

# (fence): a full memory fence for asm("mfence") and friends, a call of the helper __pathb_fence that
# append_asm_helpers writes into the assembly (QBE has no fence). An opaque call, so also a compiler barrier.
def s_fence(fn, x)
  raise BadIR, "fence form" if x.length != 1
  fn.mod.asmhelpers["fence"] = true
  fn.emit("call $__pathb_fence()")
end

# Borrow facts (NFCXX_PATHB_BORROW=1, docs/notes/borrowck-plan.md 1.3): where a local is declared (decl OP ref|val|param),
# where it ends (scope-end OP), and the rvalue-reference argument of the call that follows (rref-arg OP). They describe
# the code and do not change it, so they are accepted as no-ops; only the shape is checked.
# Drop-state records describe checking policy only. Cleanup code must already
# exist in the producer's IR; these forms do not call or synthesize a destructor. The type `object` is a C++ object
# with a destructor, which takes its whole slot.
def s_drop_obligation(fn, x)
  place = x[3]
  place = place[1] while head_of(place) == "offset" && place.length == 3
  unless x.length == 4 && x[1].is_a?(IRStr) && !x[1].to_s.empty? && place.is_a?(IRSym) && place.sig == "$"
    raise BadIR, "drop-obligation form"
  end
  parse_type(x[2]) unless x[2] == "object"
end

def s_drop_event(fn, x)
  raise BadIR, "drop event form" unless x.length == 2 && x[1].is_a?(IRStr) && !x[1].to_s.empty?
end

def s_loan_end(fn, x)
  raise BadIR, "loan-end form" unless x.length == 2 && x[1].is_a?(IRStr)
end

def s_decl(fn, x)
  raise BadIR, "decl form" if x.length != 3
end

def s_scope_end(fn, x)
  raise BadIR, "scope-end form" if x.length != 2
end

def s_rref_arg(fn, x)
  raise BadIR, "rref-arg form" if x.length != 2
end

# (rdtsc): the 64-bit time stamp counter, edx:eax of the instruction, from the helper __pathb_rdtsc.
# (eh-exc), (eh-sel): in a landing pad, the exception and the selector the personality installed (QBE's ehptr and
# ehsel, the unwinder's registers; docs/notes/pathb-zero-cost-eh.md)
def r_eh_reg(fn, x)
  raise BadIR, "#{x[0]} form" if x.length != 1
  t = fn.tmp
  fn.emit("#{t} =l #{x[0] == "eh-exc" ? "ehptr" : "ehsel"}")
  Val.new(t, "l", parse_type(x[0] == "eh-exc" ? ["ptr", "void"] : "long"))
end

def r_rdtsc(fn, x)
  raise BadIR, "rdtsc form" if x.length != 1
  fn.mod.asmhelpers["rdtsc"] = true
  t = fn.tmp
  fn.emit("#{t} =l call $__pathb_rdtsc()")
  Val.new(t, "l", parse_type("unsigned_long"))
end

def s_nonnull(fn, x)
  p = fn.opnd(x[1], "l")
  return if p.t.start_with?("$")  # the address of an object or a function
  if p.t == "0"
    fn.jmp(fn.abort_label(:null))
    return
  end
  c = fn.tmp
  fn.emit("#{c} =w cnel #{p.t}, 0")
  fn.trap_unless(c, :null)
end

def s_if(fn, x)
  c = fn.opnd(x[1], "w")
  then_ = nil
  els = nil
  x.drop(2).each do |part|
    h = head_of(part)
    if h == "then"
      then_ = part.drop(1)
    elsif h == "else"
      els = part.drop(1)
    else
      raise BadIR, "if arm expected, got #{form_text(part)}"
    end
  end
  raise BadIR, "if without then" if then_.nil?
  lt = fn.newlab
  le = els.nil? ? nil : fn.newlab
  lend = fn.newlab
  # QBE lays out the second successor of a jnz right after it and the first one later (cfg.c, porec), so the arm that is
  # likely to run is made the second one: the test is inverted for a likely then-arm or an unlikely else-arm.
  other = le.nil? ? lend : le
  hint = ->(arm, name) { !arm.nil? && head_of(arm[0]) == name }
  then_likely = hint.(then_, "likely") || hint.(els, "unlikely")
  then_unlikely = hint.(then_, "unlikely") || hint.(els, "likely")
  if then_likely && !then_unlikely
    nc = fn.tmp
    fn.emit("#{nc} =w ceqw #{c.t}, 0")
    fn.jnz(nc, other, lt)
  else
    fn.jnz(c.t, lt, other)
  end
  fn.label(lt)
  fact = fn.fl_then(x[1])
  fn.stmts(hint.(then_, "likely") || hint.(then_, "unlikely") ? then_.drop(1) : then_)
  fn.fl_end(fact)
  fn.jmp(lend)
  unless els.nil?
    run = fn.fl_run
    fn.label(le)
    fn.stmts(hint.(els, "likely") || hint.(els, "unlikely") ? els.drop(1) : els)
    fn.jmp(lend)
    # `(if c (then) (else ... (goto L)))`: what follows runs only when c holds, in the run the test is in
    fn.fl_keep(run, fact) if then_.empty? && !fact.nil? && head_of(els[-1]) == "goto"
  end
  fn.label(lend)
end

def s_loop(fn, x)
  body = nil
  step = nil
  x.drop(1).each do |part|
    h = head_of(part)
    if h == "body"
      body = part.drop(1)
    elsif h == "step"
      step = part.drop(1)
    else
      raise BadIR, "loop part expected, got #{form_text(part)}"
    end
  end
  raise BadIR, "loop without body or step" if body.nil? || step.nil?
  head = fn.newlab
  lstep = fn.newlab
  lexit = fn.newlab
  fn.fl_new_run
  fn.label(head)
  fn.breaks << lexit  # a do-while test in step may break too, so the target covers body and step
  fn.conts << lstep
  fn.stmts(body)
  fn.conts.pop  # (continue) is not allowed in step
  fn.label(lstep)
  fn.stmts(step)
  fn.breaks.pop
  fn.jmp(head)
  fn.label(lexit)
end

# Case and default markers in the switch body, in order. Markers may sit in nested blocks only.
def switch_markers(xs, out)
  xs.each do |s|
    h = head_of(s)
    if h == "block"
      switch_markers(s.drop(1), out)
    elsif h == "case" || h == "default"
      out << s
    end
  end
  out
end

SWITCH_LINEAR_MAX = 6

def switch_linear(fn, v, cases)
  cases.each do |cv, lab|
    c = fn.tmp
    fn.emit("#{c} =w ceq#{v.cls} #{v.t}, #{cv.t}")
    nxt = fn.newlab
    fn.jnz(c, lab, nxt)
    fn.label(nxt)
  end
end

# keyed: [signed key, constant, label], sorted by key. Splits at the middle key: below it, the left half; else the
# right half (which starts with it).
def switch_search(fn, v, keyed, miss)
  if keyed.length <= SWITCH_LINEAR_MAX
    switch_linear(fn, v, keyed.map { |_, cv, lab| [cv, lab] })
    fn.jmp(miss)
    return
  end
  mid = keyed.length / 2
  c = fn.tmp
  fn.emit("#{c} =w cslt#{v.cls} #{v.t}, #{keyed[mid][1].t}")
  lleft = fn.newlab
  lright = fn.newlab
  fn.jnz(c, lleft, lright)
  fn.label(lleft)
  switch_search(fn, v, keyed[0...mid], miss)
  fn.label(lright)
  switch_search(fn, v, keyed[mid..], miss)
end

def s_switch(fn, x)
  v = fn.opnd(x[1])
  raise Refused, "switch on a non-integer value" if v.cls != "w" && v.cls != "l"
  raise BadIR, "switch form" if x.length != 3 || head_of(x[2]) != "body"
  markers = switch_markers(x[2].drop(1), [])
  lexit = fn.newlab
  ldefault = nil
  cases = []
  seen = {}
  markers.each do |m|
    lab = fn.newlab
    fn.case_labels[m.object_id] = lab
    if head_of(m) == "default"
      raise BadIR, "two default labels" unless ldefault.nil?
      ldefault = lab
    else
      cv = fn.const(m[1])
      key = cv.t.to_i
      raise BadIR, "duplicate case value #{key}" if seen.key?(key)
      seen[key] = true
      cases << [cv, lab]
    end
  end
  # Dispatch: up to SWITCH_LINEAR_MAX cases, one compare per case in order; more, a binary search on the case values
  # (signed, at the scrutinee's width) down to runs of that size. Then the default (or the exit).
  miss = ldefault.nil? ? lexit : ldefault
  if cases.length <= SWITCH_LINEAR_MAX
    switch_linear(fn, v, cases)
    fn.jmp(miss)
  else
    bits = v.cls == "w" ? 32 : 64
    keyed = cases.map do |cv, lab|
      k = cv.t.to_i & ((1 << bits) - 1)
      k -= 1 << bits if k >= 1 << (bits - 1)
      [k, cv, lab]
    end
    switch_search(fn, v, keyed.sort_by(&:first), miss)
  end
  fn.breaks << lexit
  fn.stmts(x[2].drop(1))
  fn.breaks.pop
  fn.label(lexit)
end

def s_case(fn, x)
  lab = fn.case_labels[x.object_id]
  raise Refused, "case marker outside a switch body" if lab.nil?
  fn.label(lab)
end

def s_default(fn, x)
  lab = fn.case_labels[x.object_id]
  raise Refused, "default marker outside a switch body" if lab.nil?
  fn.label(lab)
end

def s_break(fn, x)
  raise BadIR, "break outside a loop or switch" if fn.breaks.empty?
  fn.jmp(fn.breaks[-1])
end

def s_continue(fn, x)
  raise BadIR, "continue outside a loop body" if fn.conts.empty?
  fn.jmp(fn.conts[-1])
end

def s_goto(fn, x)
  fn.jmp(fn.lab_for(pstr(x[1])))
end

def s_label(fn, x)
  fn.fl_new_run
  fn.label(fn.lab_for(pstr(x[1])))
end

# Zero-cost exception tables (docs/notes/pathb-zero-cost-eh.md, Fn#eh_init). (eh-state N): the calls after it unwind to
# landing pad N (0: none).
def s_eh_state(fn, x)
  raise BadIR, "eh-state form" if x.length != 2 || as_int(x[1]).nil?
  n = as_int(x[1])
  return if n == 0 && !fn.eh_on?   # a function without pads: every state is 0
  raise BadIR, "(eh-state #{n}) in a function without landing pads" unless fn.eh_on?
  fn.eh_set(n)
end

# (eh-resume EXC): the end of a pad's chain, the unwind goes on (_Unwind_Resume)
def s_eh_resume(fn, x)
  raise BadIR, "eh-resume form" if x.length != 2 || !fn.eh_on?
  fn.ensure_live
  fn.eh_resume(fn.opnd(x[1], "l").t)
end

# An inlined callee with exception tables (scripts/pathb-ir-opt.rb): (eh-inline-begin K) records the state its copy K is
# entered in; its state 0 (eh-state-outer K) and its end (eh-inline-end K) are that state again.
def s_eh_inline(fn, x)
  raise BadIR, "#{x[0]} form" if x.length != 2 || !fn.eh_on?
  k = pstr(x[1])
  if x[0] == "eh-inline-begin"
    fn.eh_inline_begin(k)
  else
    fn.eh_set(fn.eh_outer(k))
  end
end

# (eh-resume-outer K EXC): a copy's pad goes on to the pad of the state the copy was entered in
def s_eh_resume_outer(fn, x)
  raise BadIR, "eh-resume-outer form" if (x.length != 3 && x.length != 4) || !fn.eh_on?
  fn.ensure_live
  exc = fn.opnd(x[2], "l").t
  sel = x.length == 4 ? fn.opnd(x[3], "l").t : nil
  fn.eh_resume_outer(pstr(x[1]), exc, sel)
end

def s_return(fn, x)
  if fn.ret_ty == VOID
    raise BadIR, "return with a value in a void function" if x.length != 1
    fn.ret
    return
  end
  raise Refused, "return without a value in a non-void function" if x.length != 2
  v = fn.opnd(x[1], qcls(fn.ret_ty))
  fn.ret(v.t)
end

# (unreachable) or (unreachable missing-return): the second form is a function left without a value, which a report
# names differently.
def s_unreachable(fn, x)
  raise BadIR, "unreachable form" if x.length > 2 || (x.length == 2 && x[1] != "missing-return")
  fn.jmp(fn.abort_label(x.length == 2 ? :missing_return : :unreachable))
end

# (loc "FILE" LINE): the source position of the statements that follow, up to the next (loc ...). It generates no code;
# the checks that fail after it report it (Fn#abort_label).
def s_loc(fn, x)
  raise BadIR, "loc form" if x.length != 3 || as_int(x[2]).nil?
  fn.loc = [pstr(x[1]), as_int(x[2])]
end

# (likely) and (unlikely): the first statement of an if arm says which way the branch goes (s_if reads it). Elsewhere,
# and for the other consumers of the IR, it is a note.
def s_hint(fn, x)
  raise BadIR, "branch hint form" if x.length != 1
  return unless x[0] == "unlikely" && fn.rare_blocks?
  fn.label(fn.newlab)
  fn.emit("rare")
end

# (own "SLOT"): the slot's memory is read and written, between two calls, only through addresses made from the slot in this
# function (what a callee does with an address it was given is the call's). tools/pathb-cg lets the stores to it wait for
# what may read them (the IL's `own`).
def s_own(fn, x)
  raise BadIR, "own form" if x.length != 2
  q, = fn.slots[pstr(x[1])]
  raise BadIR, "own of #{pstr(x[1])}, which is no slot" if q.nil?
  fn.emit("own #{q}") if fn.rare_blocks?
end

# (dead ADDR BYTES VALUE): the BYTES (1, 2, 4 or 8) at ADDR are read by nothing until they are stored again, and may hold the
# integer VALUE or anything that was stored there before (the IL's `dead`).
def s_dead(fn, x)
  raise BadIR, "dead form" if x.length != 4 || ![1, 2, 4, 8].include?(as_int(x[2]))
  addr = fn.opnd(x[1])
  fn.emit("dead #{addr.t}, #{as_int(x[2])}, #{as_int(x[3])}") if fn.rare_blocks?
end

# (barrier): a compiler barrier, from an empty asm statement with a "memory" clobber. A call of an empty function
# defined in the module (QBE cannot look into a call, and keeps calls in order, see vhelper): accesses of escaped
# memory do not move across it. It has no operands, so it does not make any stack slot escape.
def s_barrier(fn, x)
  raise BadIR, "barrier form" if x.length != 1
  fn.mod.vhelpers["__pathb_barrier"] ||= ["function $__pathb_barrier() {", "@start", "\tret", "}", ""]
  fn.emit("call $__pathb_barrier()")
end

STMT = {
  "block" => ->(fn, x) { s_block(fn, x) }, "let" => ->(fn, x) { s_let(fn, x) },
  "set" => ->(fn, x) { s_set(fn, x) },
  "store" => ->(fn, x) { s_store(fn, x) }, "store.v" => ->(fn, x) { s_store(fn, x) },
  "bfstore" => ->(fn, x) { s_bfstore(fn, x) }, "bfstore.v" => ->(fn, x) { s_bfstore(fn, x) },
  "vlaalloc" => ->(fn, x) { s_vlaalloc(fn, x) },
  "copy" => ->(fn, x) { s_copy(fn, x) }, "zero-fill" => ->(fn, x) { s_zero_fill(fn, x) }, "vastart" => ->(fn, x) { s_vastart(fn, x) }, "eval" => ->(fn, x) { s_eval(fn, x) },
  "bounds" => ->(fn, x) { s_bounds(fn, x) }, "nonnull" => ->(fn, x) { s_nonnull(fn, x) },
  "if" => ->(fn, x) { s_if(fn, x) }, "loop" => ->(fn, x) { s_loop(fn, x) },
  "switch" => ->(fn, x) { s_switch(fn, x) },
  "case" => ->(fn, x) { s_case(fn, x) }, "default" => ->(fn, x) { s_default(fn, x) },
  "break" => ->(fn, x) { s_break(fn, x) }, "continue" => ->(fn, x) { s_continue(fn, x) },
  "goto" => ->(fn, x) { s_goto(fn, x) }, "label" => ->(fn, x) { s_label(fn, x) },
  "eh-state" => ->(fn, x) { s_eh_state(fn, x) }, "eh-resume" => ->(fn, x) { s_eh_resume(fn, x) },
  "eh-inline-begin" => ->(fn, x) { s_eh_inline(fn, x) }, "eh-inline-end" => ->(fn, x) { s_eh_inline(fn, x) },
  "eh-state-outer" => ->(fn, x) { s_eh_inline(fn, x) }, "eh-resume-outer" => ->(fn, x) { s_eh_resume_outer(fn, x) },
  "return" => ->(fn, x) { s_return(fn, x) }, "unreachable" => ->(fn, x) { s_unreachable(fn, x) },
  "loc" => ->(fn, x) { s_loc(fn, x) }, "likely" => ->(fn, x) { s_hint(fn, x) }, "unlikely" => ->(fn, x) { s_hint(fn, x) },
  "own" => ->(fn, x) { s_own(fn, x) }, "dead" => ->(fn, x) { s_dead(fn, x) },
  "barrier" => ->(fn, x) { s_barrier(fn, x) }, "trap" => ->(fn, x) { s_trap(fn, x) }, "fence" => ->(fn, x) { s_fence(fn, x) },
  "decl" => ->(fn, x) { s_decl(fn, x) }, "scope-end" => ->(fn, x) { s_scope_end(fn, x) },
  "rref-arg" => ->(fn, x) { s_rref_arg(fn, x) },
  "loan-end" => ->(fn, x) { s_loan_end(fn, x) },
  "drop-obligation" => ->(fn, x) { s_drop_obligation(fn, x) },
  "drop-live" => ->(fn, x) { s_drop_event(fn, x) },
  "drop-state" => ->(fn, x) { s_drop_event(fn, x) },
  "drop-state-if-live" => ->(fn, x) { s_drop_event(fn, x) },
}

# ------------------------------------------------------------------ module and functions

# Items of a static initializer, as QBE data items; gaps are zero bytes. items: [offset, bytes, text, seq] rows.
def emit_data_items(mod, name, size, items)
  pieces = []
  pos = 0
  # sorted by offset; the sequence number keeps the order of equal offsets (Python's sort is stable)
  (0...items.length).to_a.sort_by { |i| [items[i][0], i] }.each do |i|
    it = items[i]
    off = it[0]
    nbytes = it[1]
    text = it[2]
    raise BadIR, "initializer items overlap at offset #{off} in #{name}" if off < pos
    pieces << "z #{off - pos}" if off > pos
    pieces << text
    pos = off + nbytes
  end
  raise BadIR, "initializer of #{name} runs past its size" if pos > size
  pieces << "z #{size - pos}" if size > pos
  pieces.empty? ? ["z 0"] : pieces
end

# A scalar item of IR type ty with the value text val_text. Returns [bytes, QBE data item].
def item_scalar(val_text, ty)
  if ty[0] == "float"
    cls, lit = data_float(py_float(pstr(val_text)), ty[1])
    return [ty[1], "#{cls} #{lit}"]
  end
  if ty[0] == "int" || ty[0] == "ptr" || ty[0] == "fn"
    size = ty_size(ty)
    v = wrap_int(as_int(val_text), size <= 4 ? "w" : "l")
    letter = { 1 => "b", 2 => "h", 4 => "w", 8 => "l" }[size]
    return [size, "#{letter} #{v}"]
  end
  raise Refused, "scalar item of type #{tyrepr(ty)}"
end

# Translate (init ITEM*) into [offset, bytes, text] triples.
def global_items(mod, name, items_form)
  out = []
  bits = {}   # byte offset -> value: the bits that (bitfield OFF UNIT BOFF WIDTH TYPE (const TYPE V)) items put in that byte
  items_form.drop(1).each do |it|
    h = head_of(it)
    if h == "bitfield"
      raise BadIR, "bitfield item form" if it.length != 7
      off = as_int(it[1])
      unit = as_int(it[2])
      boff = as_int(it[3])
      width = as_int(it[4])
      val = it[6]
      raise BadIR, "bitfield item: unit #{unit}" unless BF_LOAD.key?(unit)
      raise BadIR, "bitfield item: bits #{boff}+#{width} outside a #{unit}-byte unit" if width < 1 || boff < 0 || boff + width > unit * 8
      raise Refused, "bitfield item operand #{form_text(val)}" if head_of(val) != "const"
      # Fields are placed by absolute bit position; storage units of different fields may overlap, so the bits are
      # collected per byte (a bit-field never shares a byte with another kind of member).
      v = as_int(val[2]) & ((1 << width) - 1)
      width.times do |i|
        pos = off * 8 + boff + i
        bits[pos / 8] = (bits[pos / 8] || 0) | (((v >> i) & 1) << (pos % 8))
      end
    elsif h == "scalar"
      off = as_int(it[1])
      ty = parse_type(it[2])
      val = it[3]
      if head_of(val) == "null"
        size = ty_size(ty)
        out << [off, size, "#{{ 8 => "l", 4 => "w", 2 => "h", 1 => "b" }[size]} 0"]
        next
      end
      raise Refused, "scalar item operand #{form_text(val)}" if head_of(val) != "const"
      size, text = item_scalar(val[2], ty)
      out << [off, size, text]
    elsif h == "addr"
      off = as_int(it[1])
      target = it[3]
      add = as_int(it[4])
      raise Refused, "address item target #{form_text(target)}" unless target.is_a?(IRSym)
      raise Refused, "address of the thread-local object #{target.name} in a static initializer" if target.sig == "@" && mod.thread.key?(target.name)
      sym = "$" + qsym(target.name)
      if add == 0
        text = "l #{sym}"
      elsif add > 0
        text = "l #{sym} + #{add}"
      else
        text = "l #{sym} - #{-add}"
      end
      out << [off, 8, text]
    elsif h == "bytes"
      off = as_int(it[1])
      n = as_int(it[2])
      src = it[3]
      if !src.is_a?(IRSym) || src.sig != "@" || !mod.strings.key?(src.name)
        raise Refused, "bytes item from #{form_text(src)}"
      end
      data = mod.strings[src.name]
      raise BadIR, "bytes item of #{n} bytes from a #{data.length}-byte string" if data.length != n
      data.each_with_index { |ch, i| out << [off + i, 1, "b #{ch}"] }
    elsif h == "zero"
      off = as_int(it[1])
      n = as_int(it[2])
      out << [off, n, "z #{n}"] if n != 0
    elsif h == "unsupported"
      raise Refused, form_text(it)
    else
      raise BadIR, "unknown initializer item #{form_text(it)}"
    end
  end
  bits.keys.sort.each { |off| out << [off, 1, "b #{bits[off]}"] }
  out
end

# QBE has no weak linkage. A COMDAT definition (IR marker (weak)) is exported, and a comment line in the IL names it;
# `pathb-qbe-emit.rb --append-weak IL ASM` turns those comments into `.weak` directives at the end of the assembly
# that QBE produced (the same trick as scripts/weak-symbols.rb, but driven by the IR instead of EDG's __weak__ text).
WEAK_MARK = "# pathb-weak "

def read_text(path)
  text = File.open(path, "rb") { |f| f.read }
  universal_newlines(text)
end

# Python's text mode: \r\n and a lone \r read as \n.
def universal_newlines(text)
  return text unless text.index("\r")
  text.split("\r\n", -1).join("\n").split("\r", -1).join("\n")
end

# ---- long double: the x87 thunks (docs/notes/pathb-longdouble.md)
#
# A function returning long double returns it in st(0), which QBE cannot touch. Path B defines such a function F as
# __nfcxx_ldr_F with a trailing pointer parameter for the result (an ordinary void function). Two thunks in assembly
# connect that to the C convention. They are described by the IR forms
#   (x87-thunk entry "F" LINKAGE INTS STACK)   F itself: calls __nfcxx_ldr_F with a stack buffer, loads st(0)
#   (x87-thunk call "F" INTS STACK)            __nfcxx_x87c_F(args..., dst): calls F, stores st(0) at dst
# and entryc / callc for a _Complex long double result (COMPLEX_X87: real part in st(0), imaginary part in st(1); the
# 32-byte object holds the real part at offset 0 and the imaginary part at 16).
# where INTS is the number of integer registers the parameters of F use and STACK the bytes of its stack arguments.
# The emitter leaves one marker comment per live thunk in the QBE IL; append_weak turns them into assembly (QBE has no
# way to write it). The extra pointer is the next integer register after the parameters, or the stack word after the
# stack arguments when all six are used; the thunk copies the stack arguments to its own frame, which keeps the
# 16-byte alignment of long doubles passed in memory, and uses only r11 and the register of the extra pointer.
X87_MARK = "# pathb-x87 "
X87_REGS = ["rdi", "rsi", "rdx", "rcx", "r8", "r9"]

def x87_copy_args(stack, frame)
  out = []
  i = 0
  while i < stack
    out << "\tmovq #{frame + 8 + i}(%rsp), %r11"
    out << "\tmovq %r11, #{i}(%rsp)"
    i += 8
  end
  out
end

# vsse: the call of a variadic F (the "callv" thunk, __nfcxx_x87cv_F_I<ints>S<stack>V<vsse>): %al = the number of vector
# registers the arguments use, which a variadic callee reads. The call site knows all its arguments, so INTS and STACK
# count the variadic ones too.
def x87_call_thunk(name, ints, stack, complex = false, vsse = nil)
  r = (stack + 15) / 16 * 16
  frame = r + 24
  sym = vsse.nil? ? "__nfcxx_x87c_" + name : "__nfcxx_x87cv_" + name + "_I" + ints.to_s + "S" + stack.to_s + "V" + vsse.to_s
  out = [".text", ".weak #{sym}", ".hidden #{sym}", ".type #{sym}, @function", sym + ":", "\tsubq $#{frame}, %rsp"]
  if ints < 6
    out << "\tmovq %#{X87_REGS[ints]}, #{r}(%rsp)"
  else
    out << "\tmovq #{frame + 8 + stack}(%rsp), %r11"
    out << "\tmovq %r11, #{r}(%rsp)"
  end
  out.concat(x87_copy_args(stack, frame))
  out << "\tmovl $#{vsse}, %eax" unless vsse.nil?
  out << "\tcall #{name}@PLT"
  out << "\tmovq #{r}(%rsp), %rdi"
  out << "\tfstpt (%rdi)"
  out << "\tmovw $0, 10(%rdi)"
  out << "\tmovl $0, 12(%rdi)"
  if complex
    out << "\tfstpt 16(%rdi)"
    out << "\tmovw $0, 26(%rdi)"
    out << "\tmovl $0, 28(%rdi)"
  end
  out << "\taddq $#{frame}, %rsp"
  out << "\tret"
  out << ".size #{sym}, .-#{sym}"
  out.join("\n") + "\n"
end

def x87_icall_thunk(key, ints, stack, complex = false)
  r = (stack + 15) / 16 * 16
  frame = r + 24
  sym = (complex ? "__nfcxx_x87ic_" : "__nfcxx_x87i_") + key
  out = [".text", ".weak #{sym}", ".hidden #{sym}", ".type #{sym}, @function", sym + ":", "\tsubq $#{frame}, %rsp"]
  # the result pointer: the integer register after the parameters, or the stack word after the stack arguments
  if ints < 6
    out << "\tmovq %#{X87_REGS[ints]}, #{r}(%rsp)"
  else
    out << "\tmovq #{frame + 8 + stack}(%rsp), %r11"
    out << "\tmovq %r11, #{r}(%rsp)"
  end
  # the callee: the register after the result pointer, or the stack word after the result pointer
  if ints < 5
    out << "\tmovq %#{X87_REGS[ints + 1]}, #{r + 8}(%rsp)"
  else
    word = ints == 5 ? stack : stack + 8
    out << "\tmovq #{frame + 8 + word}(%rsp), %r11"
    out << "\tmovq %r11, #{r + 8}(%rsp)"
  end
  out.concat(x87_copy_args(stack, frame))
  out << "\tmovq #{r + 8}(%rsp), %r11"
  out << "\tcall *%r11"
  out << "\tmovq #{r}(%rsp), %rdi"
  out << "\tfstpt (%rdi)"
  out << "\tmovw $0, 10(%rdi)"
  out << "\tmovl $0, 12(%rdi)"
  if complex
    out << "\tfstpt 16(%rdi)"
    out << "\tmovw $0, 26(%rdi)"
    out << "\tmovl $0, 28(%rdi)"
  end
  out << "\taddq $#{frame}, %rsp"
  out << "\tret"
  out << ".size #{sym}, .-#{sym}"
  out.join("\n") + "\n"
end

def x87_entry_thunk(name, linkage, ints, stack, complex = false)
  m = stack + (ints == 6 ? 8 : 0)
  mr = (m + 15) / 16 * 16
  frame = mr + (complex ? 40 : 24)
  global = linkage == "local" ? [] : [(linkage == "weak" ? ".weak #{name}" : ".globl #{name}")]
  # Aligned as QBE aligns functions: the entry is the function's address, and the Itanium pointer-to-member ABI reads
  # an odd one as a virtual function's vtable offset.
  out = [".text", ".balign 16", *global, ".type #{name}, @function", name + ":",
         "\tsubq $#{frame}, %rsp"]
  out.concat(x87_copy_args(stack, frame))
  if ints < 6
    out << "\tleaq #{mr}(%rsp), %#{X87_REGS[ints]}"
  else
    out << "\tleaq #{mr}(%rsp), %r11"
    out << "\tmovq %r11, #{stack}(%rsp)"
  end
  out << "\tcall __nfcxx_ldr_#{name}@PLT"
  out << "\tfldt #{mr + 16}(%rsp)" if complex
  out << "\tfldt #{mr}(%rsp)"
  out << "\taddq $#{frame}, %rsp"
  out << "\tret"
  out << ".size #{name}, .-#{name}"
  out.join("\n") + "\n"
end

# Machine-level helpers for operations QBE cannot express. The emitter notes the use in the IL ("# pathb-asm NAME") and
# this appends the helper, as a weak function, to the assembly: __pathb_fence executes mfence, __pathb_rdtsc rdtsc
# (edx:eax combined into rax). x86-64 only, like the asm statements they come from.
ASM_MARK = "# pathb-asm "
ASM_HELPERS = {
  "fence" => ["\t.text", "\t.weak __pathb_fence", "\t.type __pathb_fence, @function", "__pathb_fence:", "\tmfence", "\tret",
              "\t.size __pathb_fence, .-__pathb_fence"],
  "rdtsc" => ["\t.text", "\t.weak __pathb_rdtsc", "\t.type __pathb_rdtsc, @function", "__pathb_rdtsc:", "\trdtsc", "\tshlq $32, %rdx",
              "\torq %rdx, %rax", "\tret", "\t.size __pathb_rdtsc, .-__pathb_rdtsc"],
}
# The arm64 versions (QBE's arm64 and arm64_apple targets), with the same semantics: mfence is a full barrier (dmb ish), and
# rdtsc reads the generic timer's virtual count (cntvct_el0; arm64 has no time stamp counter).
ARM64_HELPER_BODY = {
  "fence" => ["dmb ish", "ret"],
  "rdtsc" => ["mrs x0, cntvct_el0", "ret"],
}

# The target is the QBE target the IL is assembled for (the host's default, or -t). Apple's assembler has no .weak, .type
# or .size: a weak symbol there is .globl with .weak_definition, and the name has the underscore QBE puts on every symbol.
# Only the arm64 targets take these forms here; the x86-64 output is unchanged.
def arm64_target?(target)
  target.start_with?("arm64")
end

def arm64_apple?(target)
  arm64_target?(target) && target.end_with?("_apple")
end

# The directives that make the symbol SYM (as the IL names it) a weak definition, or (defined false, the unit does not
# define it) a weak reference: on Apple, .weak_reference, which ld64 resolves to null in an executable only with dynamic
# lookup (tests/pathb-qbe/run.sh links with it when the assembly has one).
def weak_lines(sym, target, defined = true)
  return [".weak #{sym}"] unless arm64_apple?(target)
  return ["\t.weak_reference _#{sym}"] unless defined
  ["\t.globl _#{sym}", "\t.weak_definition _#{sym}"]
end

# The assembly lines of the machine-level helper NAME for TARGET (nil when there is none).
def asm_helper(name, target)
  return ASM_HELPERS[name] unless arm64_target?(target)
  body = ARM64_HELPER_BODY[name]
  return nil if body.nil?
  sym = "__pathb_#{name}"
  lines = body.map { |l| "\t#{l}" }
  if arm64_apple?(target)
    s = "_" + sym
    ["\t.text", "\t.globl #{s}", "\t.weak_definition #{s}", "#{s}:"] + lines
  else
    ["\t.text", "\t.weak #{sym}", "\t.type #{sym}, %function", "#{sym}:"] + lines + ["\t.size #{sym}, .-#{sym}"]
  end
end

# GNU alias attributes. QBE has no aliases: the IR form (alias NAME TARGET function|object [weak]) becomes a comment
# line "# pathb-alias KIND NAME TARGET [weak]" in the IL and a .set (with .globl or .weak and the symbol type) here.
ALIAS_MARK = "# pathb-alias "
# `# pathb-raw-asm HEX`: a file-scope asm block (an (asm-decl HEX) form), written to the assembly as it is.
RAW_ASM_MARK = "# pathb-raw-asm "

def append_weak(il_path, asm_path, target)
  names = []
  extra = []
  il_lines = read_text(il_path).split("\n")
  apple = arm64_apple?(target)
  # Apple: a weak name the unit defines (a label of the assembly, or an alias) is .weak_definition, else .weak_reference.
  defined = {}
  refused = nil
  if apple
    read_text(asm_path).split("\n").each { |l| defined[l[0...-1]] = true if l.end_with?(":") && !l.start_with?("\t") }
    il_lines.each do |line|
      next unless line.start_with?(ALIAS_MARK)
      p = line.byteslice(ALIAS_MARK.bytesize, line.bytesize - ALIAS_MARK.bytesize).split
      defined["_" + p[1]] = true if p.length >= 3
    end
  end
  il_lines.each do |line|
    if line.start_with?(WEAK_MARK)
      names << line.byteslice(WEAK_MARK.bytesize, line.bytesize - WEAK_MARK.bytesize).strip
    elsif line.start_with?(RAW_ASM_MARK)
      # A file-scope asm block is ELF text (its sections and directives are the ELF ones): Apple's assembler has no form for it.
      refused ||= "file-scope asm has ELF directives, no Mach-O form (refused)" if apple
      next if apple
      text = [line.byteslice(RAW_ASM_MARK.bytesize, line.bytesize - RAW_ASM_MARK.bytesize).strip].pack("H*")
      extra << (text.end_with?("\n") ? text : text + "\n")
    elsif line.start_with?(ASM_MARK)
      lines = asm_helper(line.byteslice(ASM_MARK.bytesize, line.bytesize - ASM_MARK.bytesize).strip, target)
      extra << lines.join("\n") + "\n" unless lines.nil?
    elsif line.start_with?(X87_MARK)
      w = line.byteslice(X87_MARK.bytesize, line.bytesize - X87_MARK.bytesize).split(" ")
      if w[0] == "call" || w[0] == "callc"
        extra << x87_call_thunk(w[1], w[2].to_i, w[3].to_i, w[0] == "callc")
      elsif w[0] == "callv" || w[0] == "callvc"
        extra << x87_call_thunk(w[1], w[2].to_i, w[3].to_i, w[0] == "callvc", w[4].to_i)
      elsif w[0] == "icall" || w[0] == "icallc"
        extra << x87_icall_thunk(w[1], w[2].to_i, w[3].to_i, w[0] == "icallc")
      else
        extra << x87_entry_thunk(w[1], w[2], w[3].to_i, w[4].to_i, w[0] == "entryc")
      end
    elsif line.start_with?(ALIAS_MARK)
      p = line.byteslice(ALIAS_MARK.bytesize, line.bytesize - ALIAS_MARK.bytesize).split
      next if p.length < 3
      if apple
        # Apple: the same .set on the underscore names; no .type (Apple's assembler has none), and no ifunc form.
        refused ||= "ifunc #{p[1]}: Mach-O has no indirect function symbol (refused)" if p[0] == "ifunc"
        next if p[0] == "ifunc"
        extra << (["\t.globl _#{p[1]}", "\t.set _#{p[1]}, _#{p[2]}"] +
                  (p.length > 3 && p[3] == "weak" ? ["\t.weak_definition _#{p[1]}"] : [])).join("\n") + "\n"
        next
      end
      extra << ["\t#{p.length > 3 && p[3] == "weak" ? ".weak" : ".globl"} #{p[1]}",
                "\t.type #{p[1]}, #{p[0] == "function" ? "@function" : p[0] == "ifunc" ? "@gnu_indirect_function" : "@object"}",
                "\t.set #{p[1]}, #{p[2]}"].join("\n") + "\n"
    end
  end
  # A refused unit writes nothing: the caller reports status 3 and the driver builds it with gcc, as for other refusals.
  return die("pathb-qbe-emit: #{refused}\n", 3) if refused
  unless names.empty? && extra.empty?
    File.open(asm_path, "a") do |f|
      f.write("\n" + names.map { |n| weak_lines(n, target, defined.key?("_" + n) || !apple).map { |l| l + "\n" }.join }.join + extra.join)
    end
  end
  0
end

def emit_global(mod, g)
  # (global "NAME" TYPE BYTES ALIGN [(static)] INIT)
  raise BadIR, "global form too short: #{form_text(g)}" if g.length < 6
  name = pstr(g[1])
  size = as_int(g[3])
  align = as_int(g[4])
  rest = g.drop(5)
  static = false
  weak = false
  if !rest.empty? && head_of(rest[0]) == "static"
    static = true
    rest = rest.drop(1)
  elsif !rest.empty? && head_of(rest[0]) == "weak"
    weak = true
    rest = rest.drop(1)
  end
  thread = false
  if !rest.empty? && head_of(rest[0]) == "thread"
    thread = true
    rest = rest.drop(1)
  end
  # (section "S" [ro]) from __attribute__((section("S"))), and (used): the data goes into that section, allocated and
  # writable unless const (as scripts/pathb-ssa-qbe.rb); `used` needs nothing more here (no --gc-sections).
  sec = nil
  while !rest.empty? && (head_of(rest[0]) == "section" || head_of(rest[0]) == "used")
    sec = rest[0] if head_of(rest[0]) == "section"
    rest = rest.drop(1)
  end
  raise Refused, "section attribute on a thread-local global #{name}" if sec && thread
  raise BadIR, "global #{name}: expected one INIT" if rest.length != 1
  init = rest[0]
  h = head_of(init)
  if h == "extern"
    mod.out << (WEAK_MARK + qsym(name)) if weak # a weak undefined object: .weak, see append_weak
    return
  end
  raise Refused, "global #{name}: #{form_text(init)}" if h == "unsupported"
  raise BadIR, "global #{name}: unknown INIT #{form_text(init)}" if h != "init"
  # QBE data accepts a power-of-two `align N` up to 64 (its parser rejects more than CHAR_MAX); above that the
  # global is refused. A non-power-of-two alignment is a bad IR.
  raise BadIR, "global #{name}: alignment #{align}" unless align >= 1 && (align & (align - 1)) == 0
  raise Refused, "global #{name}: alignment #{align} (QBE data aligns to at most 64)" if align > 64
  items = global_items(mod, name, init)
  pieces = emit_data_items(mod, name, size, items)
  if $safe && !thread
    pieces << "z 1"   # padding: see the safe-pointers section
    mod.sp_globals << [qsym(name), size]
  end
  linkage = (thread ? "thread " : "") + (static ? "" : "export ")
  if sec
    sec_flags = pstr(sec[2]) == "ro" ? "a" : "aw"
    linkage += "section \"#{pstr(sec[1]).delete('"')}\" \"#{sec_flags}\" "
  end
  mod.out << (WEAK_MARK + qsym(name)) if weak
  mod.out << "#{linkage}data $#{qsym(name)} = align #{align} { #{pieces.join(", ")} }"
end

# --string-data: BYTES as QBE string items, b "...", escaped for the assembler's .ascii (\" \\ and three-digit octal).
def string_items(bytes)
  s = "".b
  bytes.each do |c|
    if c == 34 || c == 92
      s << 92 << c
    elsif c >= 32 && c < 127
      s << c
    else
      s << 92 << (48 + (c >> 6)) << (48 + ((c >> 3) & 7)) << (48 + (c & 7))
    end
  end
  bytes.empty? ? [] : ["b \"#{s}\""]
end

def emit_string(mod, d)
  # (data "NAME" TYPE (string "..."))
  name = pstr(d[1])
  ty = parse_type(d[2])
  raise BadIR, "data #{name} is not an array" if ty[0] != "array"
  text = d[3]
  raise Refused, "data #{name}: #{form_text(text)}" if head_of(text) != "string"
  raw = text[1].is_a?(IRStr) ? text[1].codes : pstr(text[1]).bytes
  # The string is bytes; a wide string (wchar_t, char16_t, char32_t) is an array of 2 or 4 byte integers.
  total = ty[1] * (ty[2][0] == "int" ? ty[2][1] : 1)
  raise BadIR, "string data #{name} longer than its array" if raw.length > total
  raw = raw + [0] * (total - raw.length)
  mod.strings[name] = raw
  parts = $string_data && raw.all? { |c| c < 256 } ? string_items(raw) : raw.map { |c| "b #{c}" }
  if $safe
    parts << "z 1"
    mod.sp_globals << [qsym(name), raw.length]
  end
  if parts.empty?
    mod.out << "data $#{qsym(name)} = { z 0 }"
  else
    mod.out << "data $#{qsym(name)} = { #{parts.join(", ")} }"
  end
end

# Safe pointers: the registers of a function body that need no checks. A register qualifies when it is assigned once, by
# (offset SLOT N), (offset R N) or (bitcast T R|SLOT) of a slot or of another such register, inside the slot, and every
# use of it is the address of a load or store (or bit-field access) that fits in the slot from that offset. Such an
# access is in bounds by construction, and the pointer goes nowhere else, so it does not make the slot escape either.
# A register used in any other way (stored, passed, compared, assigned by set) disqualifies itself and the registers it
# was derived from. The other root is a load of @"__curr_eh_stack_entry": the current frame's EH stack entry, a
# structure of EDG's exception lowering that only compiler-generated code and the runtime touch (no bound is applied).
SP_EH_ENTRY = "__curr_eh_stack_entry"

def sp_safe_regs(fn, forms)
  cand = {}     # register -> [offset, size of the object it points into]
  parent = {}   # register -> the register it was derived from
  bad = {}
  acc = []      # [register, bytes] of each access through a candidate
  regn = ->(op) { op.byteslice(1, op.bytesize - 1).to_i }
  scan = nil
  addr_use = lambda do |op, bytes|
    if op.is_a?(String) && reg?(op)
      acc << [regn.call(op), bytes]
    else
      scan.call(op)
    end
  end
  derive = lambda do |n, base, off|
    if base.is_a?(IRSym) && base.sig == "$" && fn.slot_sizes.key?(base.name)
      cand[n] = [off, fn.slot_sizes[base.name]] if off >= 0 && off <= fn.slot_sizes[base.name]
    elsif base.is_a?(String) && reg?(base) && cand.key?(regn.call(base))
      b = regn.call(base)
      o, size = cand[b]
      if off >= 0 && o + off <= size
        cand[n] = [o + off, size]
        parent[n] = b
      else
        bad[b] = true
      end
    else
      scan.call(base)
    end
  end
  scan = lambda do |x|
    if x.is_a?(String)
      bad[regn.call(x)] = true if reg?(x)
      return
    end
    return unless x.is_a?(Array)
    h = head_of(x)
    if h == "let" && x.length == 4 && reg?(x[1])
      n = regn.call(x[1])
      bad[n] = true if cand.key?(n) || parent.key?(n)   # assigned twice
      rv = x[3]
      rh = head_of(rv)
      if rh == "offset" && rv.length == 3 && !as_int(rv[2]).nil?
        derive.call(n, rv[1], as_int(rv[2]))
      elsif rh == "bitcast" && rv.length == 3
        derive.call(n, rv[2], 0)
      elsif rh == "load" && rv.length == 3 && rv[2].is_a?(IRSym) && rv[2].sig == "@" && rv[2].name == SP_EH_ENTRY
        cand[n] = [0, 1 << 40]
      elsif (rh == "load" || rh == "load.v") && rv.length == 3
        addr_use.call(rv[2], ty_size(parse_type(rv[1]))) rescue scan.call(rv)
      elsif (rh == "bfload" || rh == "bfload.v") && rv.length == 6
        addr_use.call(rv[3], as_int(rv[2]))
      else
        scan.call(rv)
      end
    elsif (h == "store" || h == "store.v") && x.length == 4
      bytes = (ty_size(parse_type(x[1])) rescue nil)
      bytes.nil? ? scan.call(x[2]) : addr_use.call(x[2], bytes)
      scan.call(x[3])
    elsif (h == "bfstore" || h == "bfstore.v") && x.length == 7
      addr_use.call(x[3], as_int(x[2]))
      scan.call(x[6])
    elsif h == "set"
      bad[regn.call(x[1])] = true if x[1].is_a?(String) && reg?(x[1])
      scan.call(x[2])
    else
      x.each { |y| scan.call(y) }
    end
  end
  forms.each { |f| scan.call(f) }
  acc.each do |n, bytes|
    next unless cand.key?(n)
    o, size = cand[n]
    bad[n] = true if bytes.nil? || o + bytes > size
  end
  changed = true
  while changed   # a disqualified register's pointer escapes, and with it the one it came from
    changed = false
    parent.each { |n, b| (bad[b] = true; changed = true) if bad[n] && !bad[b] }
  end
  safe = {}
  cand.each_key { |n| safe[n] = true unless bad[n] }
  safe
end

# Safe pointers: register the escaping slots at entry, release them at each return (the SP_LEAVE lines of Fn#ret).
# The storage QBE makes for a by-value aggregate parameter and the C sret buffer are not slots, but the function reaches
# them through pointers (a by-value iterator's this), so they are registered with the slots. QBE lays them out with no
# padding byte after them: their size goes with the top bit set (SP_NOPAD), and the runtime does not take the address
# one past their end for theirs, since it may be the next object's start.
SP_NOPAD = -(1 << 63)
def sp_frame(fn, slot_pad)
  esc = fn.slots.keys.select { |s| fn.escaped[s] }
  objs = esc.map { |s| [fn.slots[s][0], fn.slot_sizes[s]] } + fn.sp_extra
  leave = objs.empty? ? nil : "\tcall $__nfcxx_sp_leave(l #{objs[0][0]})"
  fn.body = fn.body.map { |l| l == "\t" + SP_LEAVE ? leave : l }.compact
  return if objs.empty?
  esc.each { |s| i, padded = slot_pad[s]; fn.allocs[i] = padded }
  fn.inits << "\tcall $__nfcxx_sp_frame(w #{objs.length}, ..., #{objs.map { |q, n| "l #{q}, l #{n}" }.join(", ")})"
end

def emit_function(mod, f)
  # (function "NAME" (ret TYPE|void) (params PARAM*) [(static)] SLOT* STMT*)
  name = pstr(f[1])
  ret_form = f[2]
  raise BadIR, "function #{name}: no (ret ...)" if head_of(ret_form) != "ret"
  ret = parse_type(ret_form[1])
  raise BadIR, "function #{name} returns an aggregate; it must use sret" if is_agg(ret)
  params_form = f[3]
  raise BadIR, "function #{name}: no (params ...)" if head_of(params_form) != "params"
  fn = Fn.new(mod, name, ret)
  static = false
  weak = false
  startup = []
  slot_pad = {}
  qparams = []
  param_stores = []
  body_forms = []
  eh_header = []   # zero-cost exception tables: the function's ehtype, ehnoexcept and ehspec lines
  eh_pads = []
  f.drop(4).each do |part|
    h = head_of(part)
    if h == "eh-types"
      # (eh-types SYM|0 ...): the catch clauses' typeinfo symbols, type ids from 1 (0: catch (...))
      part.drop(1).each_with_index do |t, i|
        eh_header << "\tehtype #{i + 1} #{t.is_a?(IRSym) ? "$#{qsym(t.name)}" : "0"}"
      end
    elsif h == "eh-noexcept"
      eh_header << "\tehnoexcept"
    elsif h == "eh-spec"
      eh_header << "\tehspec #{part.drop(1).map { |t| pstr(t) }.join(" ")}"
    elsif h == "eh-spec-pad"
      # (eh-spec-pad PAD ID...): a landing pad's own specification, an inlined copy's (scripts/pathb-ir-opt.rb); this emitter
      # writes one ehspec list per function, so such a function is refused
      raise Refused, "a landing pad's own dynamic exception specification (in #{name})"
    elsif h == "eh-pad"
      eh_pads << part
    elsif h == "static"
      static = true
    elsif h == "weak"
      weak = true
    elsif h == "unchecked"
      # (unchecked): [[nfcxx::unchecked]], an opt-out of the borrow checker; no code
    elsif h == "system" || h == "user-system"
      # (system): declared in a system header, which the borrow checker reads; no code. (user-system): one outside the compiler's directories
    elsif h == "always-inline"
      # (always-inline): a hint for the inliner of the SSA route; nothing here
    elsif h == "section"
      # (section "S"): __attribute__((section)) on a function; this emitter leaves the function in .text
    elsif h == "used"
      # (used): __attribute__((used)); the function is emitted whether or not anything refers to it, as every function is here
    elsif h == "constructor" || h == "destructor"
      # (constructor [PRIO]) / (destructor [PRIO]): the function runs before main / at exit (an array entry)
      raise BadIR, "function #{name}: bad #{form_text(part)}" if part.length > 2
      prio = part.length == 2 ? as_int(part[1]) : 0
      raise BadIR, "function #{name}: bad priority in #{form_text(part)}" if prio < 0 || prio > 65535
      startup << [h == "constructor" ? ".init_array" : ".fini_array", prio, qsym(name)]
    elsif h == "slot"
      # (slot "NAME" TYPE BYTES ALIGN)
      if part.length != 5
        raise BadIR, "slot form in #{name} is not (slot NAME TYPE BYTES ALIGN); rebuild the harness"
      end
      sname = pstr(part[1])
      sty = parse_type(part[2])
      raise Refused, "variable-length array type" if sty[0] == "array" && sty[1].nil?
      ssize = as_int(part[3])
      salign = as_int(part[4])
      q = "%s#{fn.nslot}"
      fn.nslot += 1
      fn.slot_sizes[sname] = ssize
      # safe pointers: the alloc line of the slot and the same line with one byte of padding, for an escaping slot
      slot_pad[sname] = [fn.allocs.length, salign > 16 ? "\t#{q}r =l alloc16 #{ssize + salign}" :
                         "\t#{q} =l alloc#{salign >= 16 ? 16 : salign >= 8 ? 8 : 4} #{ssize + 1}"]
      if salign > 16
        # QBE stack slots are at most 16-aligned: over-allocate and round the address up. The extra lines
        # are address arithmetic on the start block's alloc, so the slot is a plain pointer for the rest.
        raise Refused, "slot #{sname}: alignment #{salign}" if salign > 4096 || (salign & (salign - 1)) != 0
        fn.allocs << "\t#{q}r =l alloc16 #{[ssize, 1].max + salign - 1}"
        fn.allocs << "\t#{q}a =l add #{q}r, #{salign - 1}"
        fn.allocs << "\t#{q} =l and #{q}a, #{-salign}"
      else
        a = salign >= 16 ? 16 : salign >= 8 ? 8 : 4
        fn.allocs << "\t#{q} =l alloc#{a} #{[ssize, 1].max}"
      end
      fn.slots[sname] = [q, sty]
    else
      body_forms << part
    end
  end
  # Parameters: each arrives in a QBE temporary %pI and is copied into its register slot.
  pi = 0
  pints = 0   # integer argument registers used by the parameters so far (even_pad?)
  sret_tn = nil
  params_form.drop(1).each do |p|
    h = head_of(p)
    if h == "sret"
      n = p[1].byteslice(1, p[1].bytesize - 1).to_i
      info = p.length > 2 ? abi_of(mod, p[2]) : nil
      fn.declare_reg(n, ["ptr", nil])
      if info.nil?
        qparams << "l %p#{pi}"
        param_stores << ["l", pi, n]
      else
        raise Refused, "aggregate #{pstr(parse_type(p[2])[2])} returned by value: #{info.why}" if info.shape == "unsupported"
        # The C convention: no hidden parameter; the function fills a buffer of its own and returns its address.
        fn.allocs << "\t%sretbuf =l alloc#{info.align >= 16 ? 16 : 8} #{[info.size, 1].max}"
        fn.sp_extra << ["%sretbuf", info.size + SP_NOPAD] if $safe && info.size > 0
        fn.inits << "\tstorel %sretbuf, %r#{n}"
        if info.shape != "empty"
          fn.sret_buf = "%sretbuf"
          sret_tn = info.tn
        end
      end
    elsif h == "param"
      n = p[1].byteslice(1, p[1].bytesize - 1).to_i
      pty = p[3]
      if head_of(pty) == "byval"
        info = abi_of(mod, pty[1])
        fn.declare_reg(n, ["ptr", nil])
        if info.nil?
          qparams << "l %p#{pi}"
          param_stores << ["l", pi, n]
          pints += 1
        else
          raise Refused, "aggregate #{pstr(parse_type(pty[1])[2])} passed by value: #{info.why}" if info.shape == "unsupported"
          if info.shape == "empty"
            fn.allocs << "\t%ebuf#{pi} =l alloc8 8"
            fn.inits << "\tstorel %ebuf#{pi}, %r#{n}"
            fn.sp_extra << ["%ebuf#{pi}", 8 + SP_NOPAD] if $safe   # an empty class's this (8: the whole buffer)
          else
            if even_pad?(info, pints)
              qparams << "l %p#{pi}"   # the register AAPCS64 skips (even_pad?): not stored, the body does not read it
              pi += 1
            end
            qparams << "#{info.tn} %p#{pi}"
            param_stores << ["l", pi, n]
            fn.sp_extra << ["%p#{pi}", info.size + SP_NOPAD] if $safe
            pints += info.ints.to_i
          end
        end
      else
        ty = parse_type(pty)
        cls = qcls(ty)
        fn.declare_reg(n, ty)
        qparams << "#{cls} %p#{pi}"
        param_stores << [cls, pi, n]
        pints += 1 unless cls == "s" || cls == "d"
      end
    elsif h == "ellipsis"
      qparams << "..."
    else
      raise Refused, "parameter form #{form_text(p)}"
    end
    pi += 1
  end
  # Parameter copies into their register slots, at the top of the start block.
  param_stores.each do |cls, idx, n|
    fn.put("#{MEM_STORE[cls]} %p#{idx}, %r#{n}")
  end
  fn.sp_safe = sp_safe_regs(fn, body_forms) if $safe
  fn.eh_init unless eh_header.empty? && eh_pads.empty?
  fn.all_forms = body_forms
  fn.stmts(body_forms)
  unless fn.dead
    if ret == VOID
      fn.ret
    else
      fn.jmp(fn.abort_label(:missing_return))
    end
  end
  fn.eh_pads(eh_pads) if fn.eh_on?
  sp_frame(fn, slot_pad) if $safe
  fn.ub_blocks
  if fn.abort_used
    fn.body << "@abort"
    fn.put("call $abort()")
    fn.put("hlt")
  end
  rc = ret == VOID ? "" : qcls(ret) + " "
  rc = sret_tn + " " unless sret_tn.nil?
  # safe pointers: the function and its signature, for the checks of calls through pointers (sp_sig). A long double
  # function's address is its x87 entry thunk, not this definition, so it is not registered.
  mod.sp_funcs << [qsym(name), sp_sig(mod, rc.strip, qparams)] if $safe && !name.start_with?("__nfcxx_ldr_")
  linkage = static ? "" : "export "
  mod.out << (WEAK_MARK + qsym(name)) if weak
  mod.out << "#{linkage}function #{rc}$#{qsym(name)}(#{qparams.join(", ")}) {"
  mod.out << "@start"
  mod.out.concat(eh_header)
  mod.out.concat(fn.allocs)
  mod.out.concat(fn.inits)
  if fn.returns_twice
    mod.out.concat(escape_slots(fn.allocs))
    mod.need_sink = true
  end
  mod.out.concat(fn.body)
  mod.out << "}"
  mod.out << ""
  startup.each { |s| mod.startup << s }
end

# The start-up and exit tables. A (constructor [PRIO]) function gets a pointer in .init_array, a (destructor [PRIO])
# one in .fini_array (the dynamic loader runs .fini_array backwards). A priority P goes to the section
# .init_array.PPPPP (five digits, as GCC names it): the linker sorts those by name, before the plain section. Every
# entry is its own object, in the order of the functions in the IR.
def emit_startup_tables(mod)
  mod.startup.each_with_index do |(sect, prio, sym), i|
    sect += format(".%05d", prio) if prio != 0
    mod.out << "section \"#{sect}\" \"aw\""
    mod.out << "data $pathb_startup#{i} = align 8 { l $#{sym} }"
  end
end

LP64 = { "short" => 2, "int" => 4, "long" => 8, "long_long" => 8, "pointer" => 8, "float" => 4, "double" => 8, "long_double" => 16 }

# The emitter's scalar sizes are LP64's. The module header carries the target's: (layout (int 4) ...).
# A target with other sizes is refused, not emitted with wrong sizes. An IR without (layout ...) is older
# than this check and is taken as LP64.
def check_layout(header)
  header.drop(2).each do |part|
    next if head_of(part) != "layout"
    part.drop(1).each do |item|
      name = pstr(item[0])
      size = as_int(item[1])
      next if name == "long_double" && size == 8 # an arm64 Mac: the IR names it double
      if LP64.key?(name) && LP64[name] != size
        raise Refused, "layout: #{name} is #{size} bytes, the emitter assumes LP64 (#{LP64[name]})"
      end
    end
  end
end

# Collect the names of the global symbols (@"name" and &"name") that the form x refers to.
def symbols(x, out)
  if x.is_a?(IRSym)
    out[x.name] = true if x.sig == "@" || x.sig == "&"
  elsif x.is_a?(Array)
    x.each { |y| symbols(y, out) }
  end
end

# A function or global that other translation units can see: not (static), not (weak), and a definition.
# (weak attr) is a definition the source declared __attribute__((weak)): an interface symbol, unlike a COMDAT (weak).
def is_linked(f)
  f.drop(2).each do |part|
    h = head_of(part)
    return false if h == "static" || (h == "weak" && part.length == 1) || h == "extern"
  end
  true
end

# A function that runs without being called: (constructor) or (destructor). It stays whatever refers to it.
def startup_function?(f)
  head_of(f) == "function" && f.drop(2).any? { |p| h = head_of(p); h == "constructor" || h == "destructor" }
end

def global_extern?(f)
  head_of(f) == "global" && f.drop(2).any? { |p| head_of(p) == "extern" }
end

# (alias "NAME" "TARGET" function|object [weak]): from __attribute__((alias("TARGET"))) on a function or an object that
# the translation unit defines. Returns [name, target, kind, weak].
def alias_parts(f)
  raise BadIR, "alias form: #{form_text(f)}" if f.length < 4 || f.length > 5
  kind = f[3]
  raise BadIR, "alias form: #{form_text(f)}" unless kind == "function" || kind == "object" || kind == "ifunc"
  weak = f.length == 5
  raise BadIR, "alias form: #{form_text(f)}" if weak && f[4] != "weak"
  [pstr(f[1]), pstr(f[2]), kind, weak]
end

# Reachability. The IR carries every routine EDG marks as needed, including inline and template code that
# nothing reaches. Keep the external definitions (they are the translation unit's interface) and what they refer
# to, transitively. A (weak) or (static) definition that nothing reaches is dropped: another translation unit that
# needs a weak definition has its own copy. A declaration ((extern) global) that nothing reaches is dropped too (a
# hosted program's headers declare many objects of types this emitter refuses). String data always stays.
def prune(forms)
  defs = {}
  forms.drop(1).each do |f|
    h = head_of(f)
    defs[pstr(f[1])] = f if h == "function" || h == "global"
  end
  live = {}
  work = []
  defs.each do |name, f|
    next if head_of(f) == "global" && f.drop(2).any? { |p| head_of(p) == "extern" }  # a declaration emits nothing
    if is_linked(f) || startup_function?(f)
      live[name] = true
      work << name
    end
  end
  forms.drop(1).each do |f|   # the target of an alias is kept whatever its linkage
    next if head_of(f) != "alias"
    t = alias_parts(f)[1]
    if defs.key?(t) && !live.key?(t)
      live[t] = true
      work << t
    end
  end
  until work.empty?
    refs = {}
    symbols(defs[work.pop], refs)
    refs.each_key do |r|
      # The C-convention entry of a long double function (its own name, an x87 thunk) is what its address is: a reference
      # to that name keeps the __nfcxx_ldr_ function the entry calls (a static one is otherwise dropped).
      r = "__nfcxx_ldr_" + r if !defs.key?(r) && defs.key?("__nfcxx_ldr_" + r)
      if defs.key?(r) && !live.key?(r)
        live[r] = true
        work << r
      end
    end
  end
  forms.drop(1).select do |f|
    h = head_of(f)
    (h != "function" && h != "global") || live.key?(pstr(f[1]))
  end
end

# Weak references. (declare "NAME" (weak)) is a function declared __attribute__((weak)) that the module refers to
# and does not define: the symbol may be absent at link time. The address of such a function goes through the GOT and
# the symbol is marked .weak (WEAK_MARK). The thread_local initialization function `_ZTH<name>` of an
# `extern thread_local` variable (Itanium C++ ABI: the wrapper `_ZTW<name>` calls it only when it exists) is such a
# declaration: EDG marks it weak and the lowering prints it. There is no special case for the name any more.
def weak_refs(forms)
  defined = {}
  forms.drop(1).each { |f| defined[pstr(f[1])] = true if head_of(f) == "function" }
  out = {}
  forms.drop(1).each do |f|
    next if head_of(f) != "declare"
    raise BadIR, "declare form: #{form_text(f)}" if f.length != 3 || head_of(f[2]) != "weak" || f[2].length != 1
    out[pstr(f[1])] = true unless defined.key?(pstr(f[1]))
  end
  out
end

# Does the form mention the type long_double (a bare atom, not a string constant)?
def mentions_long_double?(x)
  return x.any? { |y| mentions_long_double?(y) } if x.is_a?(Array)
  x.is_a?(String) && x == "long_double"
end

# --long-double=trap: QBE has no 80-bit type, so a function that mentions long double cannot be emitted. Instead of
# refusing the module, such a function becomes a stub that aborts when it runs (its linkage and start-up markers
# stay), and a global of that type is dropped. A program whose long double code never runs (doctest's
# toString(long double), the ostream insertion operator the header defines inline) still works, and one that does
# reach it dies loudly (SIGABRT) instead of computing with a wrong type.
def stub_long_double(forms)
  out = [forms[0]]
  forms.drop(1).each do |f|
    h = head_of(f)
    if h == "function" && mentions_long_double?(f)
      keep = f.drop(2).select { |p| %w[static weak constructor destructor].include?(head_of(p)) }
      out << (["function", f[1], ["ret", "void"], ["params"]] + keep + [["unreachable"]])
    elsif h == "global" && mentions_long_double?(f)
      next
    else
      out << f
    end
  end
  out
end

# The x87 thunks are x86-64 assembly (fstpt, fldt, the SysV argument registers). The target is --x87-target=NAME (pathb-cc passes
# PATHB_X87_TARGET, or the host's `uname -m`), x86_64 when the option is absent; on arm64 a module that needs a thunk is refused
# (status 3), and the driver builds it with gcc (docs/notes/pathb-longdouble.md). A long double program that needs no thunk is
# emitted as before. The script reads no environment and runs no command: it is compiled as a closed world (bc2cpp), which has
# neither ENV nor backticks.
def x87_target
  $x87_target.nil? ? "x86_64" : $x87_target
end

def x87_check!(what)
  return if %w[x86_64 amd64].include?(x87_target)
  raise Refused, "long double #{what}: the x87 ABI thunks are x86-64 assembly (target #{x87_target}); built with gcc instead"
end

# Marker comments for the x87 thunks (append_weak writes the assembly) that live code needs: a call thunk when some kept
# function or global refers to __nfcxx_x87c_F, an entry thunk when __nfcxx_ldr_F was kept.
def emit_x87_thunks(mod, forms)
  refs = {}
  kept = {}
  forms.drop(1).each do |f|
    h = head_of(f)
    next if h != "function" && h != "global"
    symbols(f, refs)
    kept[pstr(f[1])] = true if h == "function"
  end
  forms.drop(1).each do |f|
    next if head_of(f) != "x87-thunk"
    raise BadIR, "x87-thunk form: #{form_text(f)}" if f.length < 5
    kind = f[1]
    name = pstr(f[2])
    if kind == "call" || kind == "callc"
      raise BadIR, "x87-thunk #{kind} form: #{form_text(f)}" if f.length != 5
      next unless refs.key?("__nfcxx_x87c_" + name)
      x87_check!("call of #{name}")
      mod.out << "#{X87_MARK}#{kind} #{qsym(name)} #{as_int(f[3])} #{as_int(f[4])}"
    elsif kind == "callv" || kind == "callvc"
      raise BadIR, "x87-thunk #{kind} form: #{form_text(f)}" if f.length != 6
      next unless refs.key?("__nfcxx_x87cv_" + name + "_I" + as_int(f[3]).to_s + "S" + as_int(f[4]).to_s + "V" + as_int(f[5]).to_s)
      x87_check!("call of #{name}")
      mod.out << "#{X87_MARK}#{kind} #{qsym(name)} #{as_int(f[3])} #{as_int(f[4])} #{as_int(f[5])}"
    elsif kind == "icall" || kind == "icallc"
      raise BadIR, "x87-thunk #{kind} form: #{form_text(f)}" if f.length != 5
      sym = (kind == "icallc" ? "__nfcxx_x87ic_" : "__nfcxx_x87i_") + name
      next unless refs.key?(sym)
      x87_check!("indirect call through #{name}")
      mod.out << "#{X87_MARK}#{kind} #{qsym(name)} #{as_int(f[3])} #{as_int(f[4])}"
    elsif kind == "entry" || kind == "entryc"
      raise BadIR, "x87-thunk #{kind} form: #{form_text(f)}" if f.length != 6 || !(f[3] == "weak" || f[3] == "global" || f[3] == "local")
      next unless kept.key?("__nfcxx_ldr_" + name)
      x87_check!("function #{name}")
      mod.out << "#{X87_MARK}#{kind} #{qsym(name)} #{f[3]} #{as_int(f[4])} #{as_int(f[5])}"
    else
      raise BadIR, "x87-thunk kind #{form_text(f)}"
    end
  end
end

# Safe pointers: a constructor that registers the module's globals, strings and functions before other constructors run.
def sp_globals_ctor(mod)
  return if mod.sp_globals.empty? && mod.sp_funcs.empty?
  [["gtab", mod.sp_globals], ["ftab", mod.sp_funcs]].each do |tab, rows|
    next if rows.empty?
    mod.out << "data $__nfcxx_sp_#{tab} = align 8 { #{rows.map { |q, n| "l $#{q}, l #{n}" }.join(", ")} }"
  end
  mod.out << "function $__nfcxx_sp_gctor() {"
  mod.out << "@start"
  mod.out << "\tcall $__nfcxx_sp_globals(l $__nfcxx_sp_gtab, l #{mod.sp_globals.length})" unless mod.sp_globals.empty?
  mod.out << "\tcall $__nfcxx_sp_funcs(l $__nfcxx_sp_ftab, l #{mod.sp_funcs.length})" unless mod.sp_funcs.empty?
  mod.out << "\tret"
  mod.out << "}"
  mod.out << ""
  mod.startup << [".init_array", 101, "__nfcxx_sp_gctor"]
end

def emit_module(text, do_prune = true, ld_trap = false)
  forms = parse_forms(tokenize(text))
  raise BadIR, "the input is not an (ir-module ...) IR text" if forms.empty? || head_of(forms[0]) != "ir-module"
  check_layout(forms[0])
  semantic_layouts = BorrowLayouts.new(forms, BadIR, Refused)
  BorrowCallEffects.new(forms, semantic_layouts, BadIR, Refused)
  forms = stub_long_double(forms) if ld_trap
  mod = Module_.new
  all_forms = forms
  forms = [forms[0]] + prune(forms) if do_prune
  mod.weakrefs = weak_refs(forms)
  forms.drop(1).each { |f| declare_abi_type(mod, f) if head_of(f) == "abi-type" }
  all_forms.drop(1).each { |f| mod.funcs[pstr(f[1])] = true if head_of(f) == "function" }
  emit_module_head(mod, forms)
  forms.drop(1).each { |f| emit_top_form(mod, f) }
  emit_module_tail(mod, forms)
  QBE_HEADER + mod.out.join("\n") + "\n"
end

QBE_HEADER = "# QBE IL generated from the nfcxx Path B IR by scripts/pathb-qbe-emit.py\n"

# The globals of FORMS, declared, and their data items.
def emit_module_head(mod, forms)
  forms.drop(1).each do |f|   # the globals that stay: a dropped one (unreferenced) may have a type this emitter refuses
    next if head_of(f) != "global"
    mod.globals[pstr(f[1])] = parse_type(f[2])
    mod.gsizes[pstr(f[1])] = as_int(f[3])
    if f.drop(5).any? { |p| head_of(p) == "weak" } && f.drop(5).any? { |p| head_of(p) == "extern" } &&
       !f.drop(5).any? { |p| head_of(p) == "thread" }
      mod.weakdata[pstr(f[1])] = true
    end
    if $extern_got && f.drop(5).any? { |p| head_of(p) == "extern" } && !f.drop(5).any? { |p| head_of(p) == "thread" }
      mod.weakdata[pstr(f[1])] = true   # the GOT route: the same form as a weak extern
    end
    if f.drop(5).any? { |p| head_of(p) == "thread" }
      mod.thread[pstr(f[1])] = f.drop(5).any? { |p| head_of(p) == "extern" } ? "ext" : "def"
    end
  end
  # Strings first: a string data item may be referenced from a global initializer.
  forms.drop(1).each { |f| emit_string(mod, f) if head_of(f) == "data" }
  forms.drop(1).each { |f| emit_global(mod, f) if head_of(f) == "global" }
end

# --dispatch-tables: mrbbc's two dispatchers (tools/mrbbc: mrbbc_user_call_kw takes a method's number, mrbbc_user_yield a
# block's) as a table of the functions and one indirect call, as scripts/pathb-c-emit.rb writes them. The lowering tests the
# number in halves and then one by one, a compare and a branch per level, which a code generator without jump tables keeps:
# seventeen levels for a hundred thousand methods. Opt-in, as --inline-copies. A dispatcher of another shape is emitted as it is.

# A dispatcher's branches as one run (pathb-c-emit.rb's flat_branches): `(let %n bool (lt.s TY REG ...)) (if %n (then LOW)
# (else HIGH))` is LOW's and then HIGH's.
def dispatch_flat(stmts, ty, reg)
  out = []
  i = 0
  while i < stmts.length
    l = stmts[i]
    b = i + 1 < stmts.length ? stmts[i + 1] : nil
    if head_of(l) == "let" && l.length == 4 && l[2] == "bool" && head_of(l[3]) == "lt.s" && l[3].length == 4 && l[3][1] == ty &&
       l[3][2] == reg && head_of(b) == "if" && b.length == 4 && b[1] == l[1] && head_of(b[2]) == "then" && head_of(b[3]) == "else"
      out.concat(dispatch_flat(b[2].drop(1), ty, reg))
      out.concat(dispatch_flat(b[3].drop(1), ty, reg))
      i += 2
    else
      out << l
      i += 1
    end
  end
  out
end

# The function that a branch's statement `(eval (call void &"F" ARGS))` calls with exactly the registers args, or nil.
def dispatch_callee(stmt, args)
  return nil unless head_of(stmt) == "eval" && stmt.length == 2
  call = stmt[1]
  return nil unless head_of(call) == "call" && call.length == 3 + args.length && call[2].is_a?(IRSym) && call[2].sig == "&"
  return nil unless call.drop(3) == args
  call[2].name
end

# Is s `(let %N TY (call TY &"NAME" %1))`, a block's field?
def dispatch_field?(s, reg, name)
  head_of(s) == "let" && s.length == 4 && s[1] == reg && head_of(s[3]) == "call" && s[3].length == 4 && s[3][2].is_a?(IRSym) &&
    s[3][2].sig == "&" && s[3][2].name == name && s[3][3] == "%1"
end

# The parameters of f are the registers %0, %1, ... of these kinds ("int", "long", "ptr").
def dispatch_params?(f, kinds)
  return false if head_of(f[3]) != "params" || f[3].length != kinds.length + 1
  kinds.each_with_index do |kind, i|
    p = f[3][i + 1]
    return false unless head_of(p) == "param" && p.length == 4 && p[1] == "%#{i}"
    return false unless kind == "ptr" ? head_of(p[3]) == "ptr" : p[3] == kind
  end
  true
end

def dispatch_table_data(mod, name, fns)
  mod.out << "data $#{name} = align 8 { #{fns.map { |fn| fn.nil? ? "l 0" : "l $#{qsym(fn)}" }.join(", ")} }"
end

# mrbbc_user_call_kw(id, ret, argv, blk, argc, kw): branch k is `(let %n bool (eq int %0 (const int k))) (if %n (then (eval
# (call void &"mrb_mK" ...)) (return)))`. A branch that calls with the dispatcher's own arguments is a table entry; the others
# (a body that --prune-uncalled left out) and a number past the table go to NAME__rest, the function without those branches.
def emit_call_dispatch(mod, f)
  return false unless dispatch_params?(f, %w[int ptr ptr ptr long long])
  stmts = f.drop(4)
  packed = stmts.length >= 2 && stmts[0] == ["let", "%6", "long", ["wshl", "long", "%4", ["const", "int", "2"]]] &&
           stmts[1] == ["let", "%7", "long", ["or", "long", "%6", "%5"]]
  pk = packed ? 2 : 0
  flat = dispatch_flat(stmts.drop(pk), "int", "%0")
  return false if flat.length < 2 || (flat.length - 2).odd? || flat[flat.length - 1] != ["return"]
  n = (flat.length - 2) / 2
  want = packed ? %w[%1 %2 %3 %7] : %w[%1 %2 %3 %4 %5]
  fns = []
  rest = []
  n.times do |k|
    l = flat[2 * k]
    b = flat[2 * k + 1]
    return false unless head_of(l) == "let" && l.length == 4 && l[3] == ["eq", "int", "%0", ["const", "int", k.to_s]]
    return false unless head_of(b) == "if" && b.length == 3 && b[1] == l[1] && head_of(b[2]) == "then" && b[2].length == 3 &&
                        b[2][2] == ["return"] && head_of(b[2][1]) == "eval" && head_of(b[2][1][1]) == "call"
    fn = dispatch_callee(b[2][1], want)
    fns << fn
    rest << l << b if fn.nil?
  end
  return false if fns.all?(&:nil?)
  q = qsym(pstr(f[1]))
  args = "w %p0, l %p1, l %p2, l %p3, l %p4, l %p5"
  mod.out << "#{f.drop(4).any? { |s| head_of(s) == "static" } ? "" : "export "}function $#{q}(#{args}) {"
  mod.out << "@start"
  mod.out << "\t%dtin =w cultw %p0, #{n}"
  mod.out << "\tjnz %dtin, @dttbl, @dtrest"
  mod.out << "@dttbl"
  mod.out << "\t%dti =l extuw %p0"
  mod.out << "\t%dto =l shl %dti, 3"
  mod.out << "\t%dta =l add $#{q}__tbl, %dto"
  mod.out << "\t%dtf =l loadl %dta"
  unless rest.empty?
    mod.out << "\tjnz %dtf, @dtgo, @dtrest"
    mod.out << "@dtgo"
  end
  if packed
    mod.out << "\t%dtk =l shl %p4, 2"
    mod.out << "\t%dtw =l or %dtk, %p5"
    mod.out << "\tcall %dtf(l %p1, l %p2, l %p3, l %dtw)"
  else
    mod.out << "\tcall %dtf(l %p1, l %p2, l %p3, l %p4, l %p5)"
  end
  mod.out << "\tret"
  mod.out << "@dtrest"
  mod.out << "\tcall $#{q}__rest(#{args})"
  mod.out << "\tret"
  mod.out << "}"
  dispatch_table_data(mod, "#{q}__tbl", fns)
  emit_function(mod, [f[0], "#{pstr(f[1])}__rest", f[2], f[3], ["static"], *stmts[0, pk], *rest, flat[2 * n], flat[2 * n + 1]])
  true
end

# mrbbc_user_yield(ret, blk, argv, argc): the block's number and three more of its fields, then branch k, `(let %n bool (eq
# long %4 (const long k))) (if %n (then [(eval (call void &"mrbbc_blk_enter" %1))] (eval (call void &"mrb_bK" %0 %2 %3 %5 %6
# %7)) [(return)]))`. Every branch is a table entry, and a bit says which of them enter the block first.
def emit_yield_dispatch(mod, f)
  return false unless dispatch_params?(f, %w[ptr ptr ptr long])
  stmts = f.drop(4)
  return false if stmts.length < 5
  return false unless dispatch_field?(stmts[0], "%4", "mrbbc_blk_id") && dispatch_field?(stmts[1], "%5", "mrbbc_blk_frame") &&
                      dispatch_field?(stmts[2], "%6", "mrbbc_blk_home") && dispatch_field?(stmts[3], "%7", "mrbbc_blk_disp")
  flat = dispatch_flat(stmts.drop(4), "long", "%4")
  return false if flat.empty? || (flat.length - 1).odd? || flat[flat.length - 1] != ["return"]
  n = (flat.length - 1) / 2
  return false if n == 0
  want = %w[%0 %2 %3 %5 %6 %7]
  fns = []
  heap = []
  n.times do |k|
    l = flat[2 * k]
    b = flat[2 * k + 1]
    return false unless head_of(l) == "let" && l.length == 4 && l[3] == ["eq", "long", "%4", ["const", "long", k.to_s]]
    return false unless head_of(b) == "if" && b.length == 3 && b[1] == l[1] && head_of(b[2]) == "then"
    body = b[2].drop(1)
    body = body[0, body.length - 1] if !body.empty? && body[body.length - 1] == ["return"]
    if body.length == 2 && dispatch_callee(body[0], %w[%1]) == "mrbbc_blk_enter"
      heap << k
      body = body.drop(1)
    end
    return false unless body.length == 1
    fn = dispatch_callee(body[0], want)
    return false if fn.nil?
    fns << fn
  end
  q = qsym(pstr(f[1]))
  mod.out << "#{f.drop(4).any? { |s| head_of(s) == "static" } ? "" : "export "}function $#{q}(l %p0, l %p1, l %p2, l %p3) {"
  mod.out << "@start"
  mod.out << "\t%dtid =l call $mrbbc_blk_id(l %p1)"
  mod.out << "\t%dtfr =l call $mrbbc_blk_frame(l %p1)"
  mod.out << "\t%dtho =l call $mrbbc_blk_home(l %p1)"
  mod.out << "\t%dtdi =l call $mrbbc_blk_disp(l %p1)"
  mod.out << "\t%dtin =w cultl %dtid, #{n}"
  mod.out << "\tjnz %dtin, @dttbl, @dtrest"
  mod.out << "@dttbl"
  mod.out << "\t%dto =l shl %dtid, 3"
  mod.out << "\t%dta =l add $#{q}__tbl, %dto"
  mod.out << "\t%dtf =l loadl %dta"
  unless heap.empty?
    mod.out << "\t%dthb =l shr %dtid, 3"
    mod.out << "\t%dtha =l add $#{q}__heap, %dthb"
    mod.out << "\t%dthv =l loadub %dtha"
    mod.out << "\t%dthm =l and %dtid, 7"
    mod.out << "\t%dths =l shr %dthv, %dthm"
    mod.out << "\t%dth1 =l and %dths, 1"
    mod.out << "\t%dthw =w cnel %dth1, 0"
    mod.out << "\tjnz %dthw, @dtenter, @dtcall"
    mod.out << "@dtenter"
    mod.out << "\tcall $mrbbc_blk_enter(l %p1)"
    mod.out << "@dtcall"
  end
  mod.out << "\tcall %dtf(l %p0, l %p2, l %p3, l %dtfr, l %dtho, l %dtdi)"
  mod.out << "\tret"
  mod.out << "@dtrest"
  mod.out << "\tret"
  mod.out << "}"
  dispatch_table_data(mod, "#{q}__tbl", fns)
  unless heap.empty?
    bits = Array.new((n + 7) / 8, 0)
    heap.each { |k| bits[k >> 3] |= 1 << (k & 7) }
    mod.out << "data $#{q}__heap = { #{bits.map { |b| "b #{b}" }.join(", ")} }"
  end
  true
end

# Was f, one of the two dispatchers, emitted as a table?
def emit_dispatch_table(mod, f)
  return false unless f.length > 4 && head_of(f[2]) == "ret" && f[2][1] == "void"
  return false unless f.drop(4).all? { |s| %w[let if eval return].include?(head_of(s)) }
  name = pstr(f[1])
  return emit_call_dispatch(mod, f) if name == "mrbbc_user_call_kw"
  return emit_yield_dispatch(mod, f) if name == "mrbbc_user_yield"
  false
end

# A top-level form's code: a function's, an asm-decl's or an alias's.
def emit_top_form(mod, f)
    h = head_of(f)
    if h == "function"
      begin
        emit_function(mod, f) unless $dispatch_tables && emit_dispatch_table(mod, f)
      rescue Refused => e
        raise Refused, "#{e.message} [in #{pstr(f[1])}]"   # which function holds the unsupported node
      end
    elsif h == "asm-decl"
      mod.out << "#{RAW_ASM_MARK}#{f[1].to_s}"
    elsif h == "alias"
      name, target, kind, weak = alias_parts(f)
      mod.out << "#{ALIAS_MARK}#{kind} #{qsym(name)} #{qsym(target)}#{weak ? " weak" : ""}"
    elsif h != "global" && h != "data" && h != "abi-type" && h != "declare" && h != "x87-thunk" && h != "borrow-layout" && h != "borrow-external" && h != "borrow-held" && h != "call-effects" &&
          h != "producer" &&   # which front end made the IR (docs/notes/pathb-stage2.md, section 1); no code
          h != "sycl-kernel-attr"   # a SYCL kernel's attributes, for the SPIR-V emitter
      raise Refused, "top-level form (#{h || "None"} ...)"
    end
end

def emit_module_tail(mod, forms)
  emit_x87_thunks(mod, forms)
  sp_globals_ctor(mod) if $safe
  emit_startup_tables(mod)
  mod.got.each { |name, cell| mod.out << "data $#{cell} = align 8 { l $#{qsym(name)} }" }
  mod.out << "data $#{SINK} = align 8 { z 8 }" if mod.need_sink
  mod.vhelpers.each_value { |lines| mod.out.concat(lines) }
  mod.ubfiles.each do |file, i|
    mod.out << "data $__nfcxx_ubf#{i} = { #{(file.bytes + [0]).map { |c| "b #{c}" }.join(", ")} }"
  end
  mod.weakrefs.each_key { |n| mod.out << (WEAK_MARK + qsym(n)) }
  mod.asmhelpers.each_key { |n| mod.out << (ASM_MARK + n) }
end

# --stream: the same module from a file too large to hold as forms (a closed world's IR is gigabytes). A top-level form starts
# at a line that begins "(". The first pass keeps every form but the functions, of which it keeps the name; the second parses
# and emits one function at a time and writes its lines. As --no-prune, and refused with x87 thunks.
def each_top_text(path)
  chunk = []
  File.open(path, "rb") do |file|
    file.each_line do |line|
      if line.start_with?("(") && !chunk.empty?
        yield chunk.join
        chunk = []
      end
      chunk << line
    end
  end
  yield chunk.join unless chunk.empty?
end

def stream_form(text)
  parse_forms(tokenize(universal_newlines(text)))
end

def stream_flush(mod, out)
  return if mod.out.empty?
  out.write(mod.out.join("\n") + "\n")
  mod.out.clear
end

def emit_stream(path, out)
  forms = []
  defined = {}
  each_top_text(path) do |text|
    if text.start_with?("(function ")
      name_at = text.index("\"")
      raise BadIR, "function form without a name" unless name_at
      name, = read_string(text, name_at)
      defined[IRStr.new(name).to_s] = true
    else
      stream_form(text).each { |f| forms << f }
    end
  end
  raise BadIR, "the input is not an (ir-module ...) IR text" if forms.empty? || head_of(forms[0]) != "ir-module"
  check_layout(forms[0])
  semantic_layouts = BorrowLayouts.new(forms, BadIR, Refused)
  BorrowCallEffects.new(forms, semantic_layouts, BadIR, Refused)
  raise Refused, "--stream with x87 thunks" if forms.any? { |f| head_of(f) == "x87-thunk" }
  mod = Module_.new
  weak = weak_refs(forms)
  defined.each_key { |n| weak.delete(n) }
  mod.weakrefs = weak
  forms.drop(1).each { |f| declare_abi_type(mod, f) if head_of(f) == "abi-type" }
  defined.each_key { |n| mod.funcs[n] = true }
  emit_module_head(mod, forms)
  out.write(QBE_HEADER)
  stream_flush(mod, out)
  first = true
  each_top_text(path) do |text|
    stream_form(text).each do |f|
      emit_top_form(mod, f) unless first
      first = false
    end
    stream_flush(mod, out)
  end
  emit_module_tail(mod, forms)
  stream_flush(mod, out)
end

def die(msg, code)
  $stderr.write(u8(msg))
  code
end

def main(argv)
  args = argv.dup
  if !args.empty? && args[0] == "--append-weak"
    return die("usage: pathb-qbe-emit.py --append-weak IL.ssa ASM.s [TARGET]\n", 1) unless args.length == 3 || args.length == 4
    # TARGET: the QBE target the assembly was made for (arm64_apple, arm64, amd64_sysv, ...); amd64_sysv when absent.
    return append_weak(args[1], args[2], args.length == 4 ? args[3] : "amd64_sysv")
  end
  do_prune = true
  ld_trap = false
  if !args.empty? && args[0] == "--no-prune"
    do_prune = false
    args = args.drop(1)
  end
  stream = false
  if !args.empty? && args[0] == "--stream"
    stream = true
    args = args.drop(1)
  end
  if !args.empty? && args[0] == "--long-double=trap"
    ld_trap = true
    args = args.drop(1)
  end
  if !args.empty? && args[0] == "--inline-copies"
    # Constant 8-to-32-byte copies as word loads and stores (see s_copy). Opt-in: the default output of every
    # other back end stays byte-identical (tests/mruby/oracle keeps the frozen emitter for that comparison).
    $inline_copies = true
    args = args.drop(1)
  end
  if !args.empty? && args[0] == "--string-data"
    # String data as QBE string items, `b "..."` (the assembler's .ascii), not a `b N` item per byte (a .byte line
    # each): the same bytes, a fraction of the IL and assembly. Opt-in, as --inline-copies: the PHP front end's
    # build (scripts/php-build.sh) passes it; the default output stays byte-identical to the oracle's.
    $string_data = true
    args = args.drop(1)
  end
  if !args.empty? && args[0] == "--dispatch-tables"
    # mrbbc's dispatchers as tables (emit_dispatch_table). Opt-in, as --inline-copies.
    $dispatch_tables = true
    args = args.drop(1)
  end
  if !args.empty? && args[0] == "--extern-data-got"
    # Darwin (pathb-cc): an extern data object (not thread-local) is read through the GOT, `copy extern $x`, as clang does.
    # An adrp/add pair to its @page is a relocation ld64 cannot resolve for a symbol in a dylib (libc++'s vtables). A
    # shared object takes the same route to its host's data (nfcast-rb's compiled tier: a PC-relative reference to a
    # symbol the object does not define is no relocation a shared object can have), as for an undeclared data name.
    $extern_got = true
    args = args.drop(1)
  end
  if !args.empty? && args[0] == "--arm64-abi"
    # AArch64 targets: the 16-byte aligned aggregates start at an even integer register (even_pad?). --arm64-abi-apple: Darwin,
    # where they start at any.
    $arm64_abi = true
    args = args.drop(1)
    if !args.empty? && args[0] == "--arm64-abi-apple"
      $arm64_apple = true
      args = args.drop(1)
    end
  end
  if !args.empty? && args[0].start_with?("--x87-target=")
    # The target of the x87 thunks (x86_64 or arm64), after --extern-data-got and before --safe: arm64 refuses a module that
    # needs one (x87_check!).
    $x87_target = args[0][13, args[0].length - 13]
    args = args.drop(1)
  end
  if !args.empty? && args[0] == "--safe"
    $safe = true
    args = args.drop(1)
  end
  if args.length > 1
    return die("usage: pathb-qbe-emit.py [--no-prune] [--long-double=trap] [FILE.ir | -]  |  --append-weak IL.ssa ASM.s\n", 1)
  end
  if stream
    return die("usage: --stream FILE.ir\n", 1) if args.length != 1 || args[0] == "-" || ld_trap
    begin
      emit_stream(args[0], $stdout)
    rescue Refused => e
      return die("refused: #{e.message}\n", 3)
    rescue BadIR => e
      return die("error: #{e.message}\n", 1)
    end
    return 0
  end
  if args.empty? || args[0] == "-"
    src = universal_newlines($stdin.read)
  else
    src = read_text(args[0])
  end
  begin
    out = emit_module(src, do_prune, ld_trap)
  rescue Refused => e
    return die("refused: #{e.message}\n", 3)
  rescue BadIR => e
    return die("error: #{e.message}\n", 1)
  end
  $stdout.write(out)
  0
end

rc = main(ARGV)
exit(rc) if rc != 0
