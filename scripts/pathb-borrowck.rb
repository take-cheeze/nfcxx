# frozen_string_literal: true
# Local lifetime analysis for annotated Path B IR. Run with scripts/mrb.
# --infer-loan-ends enables conservative last-use inference; default uses explicit ends.
# --effects FILE adds trusted call-effects forms for functions the module does not describe.
# --emitted-only checks only the functions the QBE emitter keeps (emitted_functions).
# --cache DIR keeps what was found of each function there (BorrowCache), and with --cache-heap the walks of HeapUse too; --jobs N uses N processes for a large module (BorrowWorkers).
# --lenient-init reports a read of a C++ local only where it is uninitialized on every path, not where it may be.
# Exit 0: supported local checks passed; 1: lifetime error; 2: malformed IR;
# 3: unsupported analysis. This is not full Rust or C++ borrow checking.
require 'digest'
require 'tmpdir'

class BadIR < StandardError; end
class BorrowRefused < StandardError; end

# Reader follows pathb-qbe-emit.rb, including quoted sigils and octal escapes.
class IRStr
  # STR: the bytes as a String.
  def initialize(str)
    @str = str
    freeze
  end

  def to_s
    @str
  end

  def codes
    @str.bytes
  end
end

# A sigil and a quoted name: $"x" (slot), @"x" (static object), &"f" (function).
class IRSym
  attr_reader :sig, :name

  def initialize(sig, name)
    @sig = sig
    @name = name
    freeze
  end
end

SIGIL_DOLLAR = '$'.freeze
SIGIL_AT = '@'.freeze
SIGIL_AMP = '&'.freeze
STRUCT_HEAD = 'struct'.freeze
SPACE_BYTE = Array.new(256, false).tap do |a|
  (9..13).each { |c| a[c] = true }
  (28..32).each { |c| a[c] = true }
  a[0x85] = true
  a[0xa0] = true
end.freeze

# str.isspace() for a latin-1 character
def space_byte?(c)
  SPACE_BYTE[c]
end

# The string at I (its opening quote) as a binary String, and the index after it.
def read_string(text, i)
  i += 1
  n = text.bytesize
  # Fast path: most IR strings have no escapes; never scan past the closing quote.
  q = text.index('"', i)
  if q
    slice = text.byteslice(i, q - i)
    return [slice.b, q + 1] unless slice.include?('\\')
  end
  out = []
  while true
    raise BadIR, "unterminated string in IR" if i >= n
    c = text.getbyte(i)
    if c == 34
      return [out.pack('C*'), i + 1]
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

# Whether a byte ends an atom: a space, a parenthesis or a quote.
ATOM_END_BYTE = SPACE_BYTE.dup.tap do |a|
  a[34] = true
  a[40] = true
  a[41] = true
end.freeze

# Whether a byte starts an atom whatever follows it: any but a space, a parenthesis, a quote and a sigil.
ATOM_START_BYTE = ATOM_END_BYTE.map { |x| !x }.tap do |a|
  a[36] = false
  a[38] = false
  a[64] = false
end.freeze

# The list of top-level forms of TEXT. A form is an Array, or an atom (String, IRStr, IRSym). Equal atoms and equal names are one
# String: a module says the names of its functions and types, hundreds of bytes each, over and over. A (struct "N"), and a (ptr T) or a
# (const T) of a type, is one Array wherever it is said (nearly a third of the forms are types, and few differ), so no code may
# change a type in place, or tell two places by it.
# The names of the union objects that TEXT has a record of: (borrow-layout (union "N") SIZE ALIGN (field "<union0>" 0 (union-of ...))),
# as the C++ front end prints it for a union that a slot holds or points to. NAME, as the text has it => true; nil for none.
UNION_RECORD = '(borrow-layout (union "'.freeze
UNION_OBJECT = {} # the names of the modules read so far (the lookup of a template's `addr` argument)
UNION_FIELD = ' (field "<union0>" 0 (union-of '.freeze
def union_objects(text)
  out = nil
  at = text.index(UNION_RECORD)
  while at
    from = at + UNION_RECORD.length
    q = text.index('"', from)
    break unless q
    # (after the name: `) SIZE ALIGN`, then the one field)
    f = text.index(' (', q)
    (out ||= {})[text.byteslice(from, q - from)] = true if f && text.byteslice(f, UNION_FIELD.length) == UNION_FIELD && !text.byteslice(q, f - q).include?("\n")
    at = text.index(UNION_RECORD, q)
  end
  out
end

def parse_forms(text)
  unions = union_objects(text)
  unions.each_key { |k| UNION_OBJECT[k] = true } if unions
  # The items of the forms that are open, one after the other, and where each form starts. A form is made when it ends, of the size
  # that it has: one that grew item by item would keep room for eight.
  cur = []
  open = []
  known = {}
  # The bytes between two quotes, as TEXT has them and without an escape => the String of them in KNOWN. (Nearly every string of a
  # module was said before: one found here costs its slice, not a binary copy and a pair from read_string as well.)
  quoted = {}
  structs = {} # NAME, as TEXT has it => (struct "NAME")
  pointers = {} # the object_id of a T => (ptr T)
  consts = {}
  i = 0
  n = text.bytesize
  pad = text + ' ' # (an atom ends in it, so the scan for its end needs no bound)
  sp = SPACE_BYTE
  ends = ATOM_END_BYTE
  plain = ATOM_START_BYTE
  short = {} # 256 ** L + the bytes of an atom of L < 7 bytes, as the digits of a number => the atom
  while i < n
    c = text.getbyte(i)
    if plain[c]
      # An atom. One of a few bytes is found by them as a number, without a String of it.
      j = i + 1
      k = 256 + c
      stop = i + 6
      while j < stop && !ends[d = pad.getbyte(j)]
        k = k * 256 + d
        j += 1
      end
      if ends[d = pad.getbyte(j)]
        cur << (short[k] ||= (s = text.byteslice(i, j - i); known[s] ||= s.freeze))
      else
        j += 1
        j += 1 until ends[d = pad.getbyte(j)]
        s = text.byteslice(i, j - i)
        cur << (known[s] ||= s.freeze)
      end
      i = d == 32 ? j + 1 : j
    elsif c == 32
      i += 1
    elsif c == 10
      i += 1
      i += 1 while text.getbyte(i) == 32
    elsif c == 41
      raise BadIR, "unbalanced ')' in IR" if open.empty?
      # (Not pop(n): CRuby's result shares CUR's buffer, so the next item would copy all of it, for each form of a module.)
      start = open.pop
      done = cur.slice!(start, cur.length - start).freeze
      if done.length == 2 && (done[1].is_a?(Array) || done[1].is_a?(String))
        if done[0] == 'ptr'
          done = pointers[done[1].object_id] ||= done
        elsif done[0] == 'const'
          done = consts[done[1].object_id] ||= done
        end
      end
      cur << done
      i += 1
    elsif c == 40
      # (struct "N") with no escape in N
      if text.getbyte(i + 1) == 115 && text.getbyte(i + 8) == 34 && text.getbyte(i + 6) == 116 && text.getbyte(i + 2) == 116 &&
         text.getbyte(i + 3) == 114 && text.getbyte(i + 4) == 117 && text.getbyte(i + 5) == 99 && text.getbyte(i + 7) == 32 &&
         (j = text.index('"', i + 9)) && text.getbyte(j + 1) == 41 &&
         (done = structs[raw = text.byteslice(i + 9, j - i - 9)] || new_struct_form(raw, structs, known))
        cur << done
        i = j + 2
      elsif unions && text.getbyte(i + 1) == 117 && text.getbyte(i + 7) == 34 && text.getbyte(i + 6) == 32 && text.getbyte(i + 2) == 110 &&
            text.getbyte(i + 3) == 105 && text.getbyte(i + 4) == 111 && text.getbyte(i + 5) == 110 &&
            (j = text.index('"', i + 8)) && text.getbyte(j + 1) == 41 && unions[raw = text.byteslice(i + 8, j - i - 8)] &&
            (done = structs[raw] || new_struct_form(raw, structs, known))
        # (union "N") of a union object that has a record (union_objects) is read as (struct "N"): a struct whose one field is the
        # (union-of ...) of the members ("Union objects" in the note). Any other (union "N") stays what it was.
        cur << done
        i = j + 2
      else
        open << cur.length
        i += 1
      end
    elsif c == 34
      q = text.index('"', i + 1)
      if q && (s = quoted[raw = text.byteslice(i + 1, q - i - 1)])
        i = q + 1
      else
        s, i = read_string(text, i)
        s = known[s] ||= s.freeze
        quoted[raw] = s if q && i == q + 1 && !raw.include?('\\')
      end
      cur << IRStr.new(s)
    elsif sp[c]
      i += 1
    elsif i + 1 < n && text.getbyte(i + 1) == 34 # (a sigil, as no other byte is left)
      q = text.index('"', i + 2)
      if q && (s = quoted[raw = text.byteslice(i + 2, q - i - 2)])
        i = q + 1
      else
        s, i = read_string(text, i + 1)
        s = known[s] ||= s.freeze
        quoted[raw] = s if q && i == q + 1 && !raw.include?('\\')
      end
      cur << IRSym.new(c == 36 ? SIGIL_DOLLAR : (c == 64 ? SIGIL_AT : SIGIL_AMP), s)
    else
      # an atom that starts with a sigil
      j = i + 1
      j += 1 until ends[pad.getbyte(j)]
      s = text.byteslice(i, j - i)
      cur << (known[s] ||= s.freeze)
      i = j
    end
  end
  raise BadIR, "unbalanced '(' in IR" unless open.empty?
  cur
end

# The (struct "NAME") of the name that the text says as RAW, kept in STRUCTS, or nil for a name with an escape.
def new_struct_form(raw, structs, known)
  return nil if raw.include?('\\')
  s = raw.b
  structs[raw] = [STRUCT_HEAD, IRStr.new(known[s] ||= s.freeze)].freeze
end

# --emitted-only: the text without the library functions that nothing kept refers to, which are most of a module that includes a few
# headers. Every top-level form starts a line. A name is taken for a reference wherever it could be one, so what emitted_functions finds
# in the forms is always here.
def reached_text(text)
  chunks = []
  at = text.index('(')
  return text unless at
  while at
    stop = text.index("\n(", at)
    chunks << text.byteslice(at, (stop || text.bytesize) - at)
    at = stop && stop + 1
  end
  held = {} # NAME => the library functions of that name, until one is reached
  work = []
  keep = Array.new(chunks.length, true)
  chunks.each_with_index do |c, i|
    if c.start_with?('(function "') && c.include?("\n  (system)") && (c.include?("\n  (weak)") || c.include?("\n  (static)")) &&
       !c.include?("\n  (constructor") && !c.include?("\n  (destructor")
      (held[c.byteslice(11, c.index('"', 11) - 11)] ||= []) << i
      keep[i] = false
    else
      work << i
    end
  end
  until work.empty?
    c = chunks[work.pop]
    # (an alias names its target as a plain string)
    marks = c.start_with?('(function "', '(global "') ? ['&"', '@"'] : [' "', '&"', '@"']
    marks.each do |mark|
      i = c.index(mark)
      while i
        stop = c.index('"', i + 2)
        break unless stop
        name = c.byteslice(i + 2, stop - i - 2)
        [name, '__nfcxx_ldr_' + name].each do |n|
          found = held.delete(n)
          found&.each do |k|
            keep[k] = true
            work << k
          end
        end
        i = c.index(mark, i + 2)
      end
    end
  end
  out = []
  chunks.each_with_index { |c, i| out << c if keep[i] }
  out.join("\n")
end

# The forms of the file PATH. (Its text is done with here.)
def read_module(path, emitted_only)
  text = File.read(path)
  parse_forms(emitted_only ? reached_text(text) : text)
end

MAX_SLOT = 4096 # bytes of a local, whose states are kept one by one

# --assume-calls: the function F with each `volatile` local and each over MAX_SLOT bytes taken as memory that is not followed, as a global is, so that the
# rest of the function is checked. Neither the lifetime nor the initialization of such a local is.
def without_large_slots(f)
  large = {} # (or volatile)
  f.each { |x| large[bname(x[1])] = true if x.is_a?(Array) && x[0] == 'slot' && x.length == 5 && (x[3].to_i > MAX_SLOT || x[2][0] == 'volatile') }
  large.empty? ? f : without_slots(f, large)
end

def without_slots(x, large)
  return large.key?(x.name) && x.sig == '$' ? IRSym.new('@', x.name) : x if x.is_a?(IRSym)
  return x unless x.is_a?(Array)
  out = nil # (a form without such a local is X itself)
  i = -1
  while (i += 1) < x.length
    y = x[i]
    z = slot_statement?(y, large) ? nil : without_slots(y, large)
    out ||= x.take(i) unless z.equal?(y)
    out << z if out && z
  end
  out ? out.freeze : x
end

# Whether Y is a statement that is only about the storage of a local of LARGE.
def slot_statement?(y, large)
  return false unless y.is_a?(Array) && y.length > 1
  return true if y[0] == 'slot' && large.key?(bname(y[1]))
  y[1].is_a?(IRSym) && y[1].sig == '$' && large.key?(y[1].name) &&
    (y[0] == 'decl' || y[0] == 'scope-end' || (y[0].is_a?(String) && y[0].start_with?('drop-')))
end

# A type without its outer const qualifiers.
def unconst(ty)
  ty = ty[1] while bh(ty) == 'const' && ty.length == 2
  ty
end

def bh(x)
  x.is_a?(Array) ? x[0] : nil
end

BORROW_SCALARS = %w[bool char signed_char unsigned_char short unsigned_short int unsigned_int long unsigned_long long_long unsigned_long_long float double std::float16_t std::float32_t std::float64_t std::float128_t std::bfloat16_t _Float16 _Float32 _Float64 _Float128 _Float32x _Float64x _Float128x].to_h { |t| [t, true] }.freeze

def borrow_scalar_type!(ty)
  ty = unconst(ty)
  return if bh(ty) == 'ptr'
  raise BorrowRefused, 'aggregate/unsupported values need field-sensitive provenance' unless BORROW_SCALARS[ty]
end

def bname(x)
  x.is_a?(IRStr) ? x.to_s : x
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
    @extent = {}
    forms.each do |f|
      next unless head(f) == 'borrow-layout'
      raise @bad, 'borrow-layout form' unless f.length >= 4
      raise @refused, 'semantic layouts currently require struct types' unless head(f[1]) == 'struct'
      k = key(f[1])
      raise @bad, "duplicate semantic layout #{k[1]}" if @raw.key?(k)
      @raw[k] = f
    end
    @raw.each_key { |k| resolve(k, []) }
    # What the methods below found of a struct type, by its name: a record of many members is asked about each of them.
    @held_types = {}
    @plain_types = {}
    @held_at = {}
    @external_at = {}
    @loaded = {}
  end

  # The name of the struct type TY, or nil for another type.
  def struct_name(ty)
    ty.is_a?(Array) && ty[0] == 'struct' && ty.length == 2 && ty[1].is_a?(IRStr) ? ty[1].to_s : nil
  end

  def head(x)
    x.is_a?(Array) ? x[0] : nil
  end

  STRUCT_KEYS = {}

  def key(ty)
    return nil unless head(ty) == 'struct'
    raise @bad, 'semantic layout type form' unless ty.length == 2 && ty[1].is_a?(IRStr) && !ty[1].to_s.empty?
    name = ty[1].to_s
    STRUCT_KEYS[name] ||= ['struct', name.freeze].freeze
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

  # The bytes of an object of the struct type TY (which has a record) that a pointer to it reaches. They are all of them, but
  # for a class that is a base whose tail padding a derived class of this module reuses (the five-element field of
  # resolve): there the bytes after the data size may be the derived object's members, so a T is its first bytes only
  # wherever it is reached by its type (a parameter's region, a typed borrow or copy, an argument of a call). A slot of
  # the type still has its whole size, the rest being padding that no typed access reaches.
  def extent(ty)
    k = key(ty)
    @extent[k] || @resolved[k][:size]
  end

  # Whether a base of some record is cut to its data size: only then do extents differ from sizes.
  def cut?
    !@extent.empty?
  end

  # The extent of the object of N bytes at byte OFF of a value of TY, when it is less than N, and whether the bytes after
  # it hold nothing of the value: then it is a whole object of such a class, whose last bytes are padding; if not, a base
  # whose tail padding the value reuses. Or nil.
  def cut_at(ty, off, n)
    return nil if @extent.empty?
    desc = lookup(ty)
    return nil unless desc && !desc[:opaque]
    e = nil
    desc[:objects].each do |o, k|
      next unless o == off && @extent[k] && @resolved[k][:size] == n
      e = @extent[k] if e.nil? || @extent[k] > e
    end
    return nil unless e
    rest = (off + e...off + n).to_a
    [e, (rest & desc[:used]).empty? && (rest & desc[:unions]).empty?]
  end

  # That extent for a whole object (see cut_at), or nil.
  def cut_object(ty, off, n)
    c = cut_at(ty, off, n)
    c && c[1] ? c[0] : nil
  end

  # The same for any described type: a scalar, a pointer or an array has its size.
  def reach(ty)
    k = key(ty)
    k && @extent[k] && @resolved[k] ? @extent[k] : field_type(ty, [])[:size]
  end

  # The bytes of an array of records that hold a value (not padding), or nil for another type.
  def array_bytes(ty)
    return nil unless head(ty) == 'array' && ty.length == 3
    elem = lookup(ty[2])
    return nil unless elem
    (0...number(ty[1])).flat_map { |i| elem[:used].map { |b| i * elem[:size] + b } }
  end

  # The struct keys of (interior-mutable (struct "N")) forms: Rust's UnsafeCell<T>. Only the checker reads
  # them (LocalLifetime#interior_write?); they are not part of the descriptors the emitters validate. A hash, struct key =>
  # nil, or for an opaque record (whose fields are not named) the [offset, size] of each cell in it ((bytes OFF SIZE)).
  attr_writer :interior
  attr_reader :rust
  attr_accessor :lenient_init # see LocalLifetime#unset?
  attr_reader :any_bits # whether a record has a bit-field
  attr_accessor :assume_calls # see LocalLifetime#step
  attr_accessor :apart_calls # the same option, for the bodies that are checked against a summary: see LocalLifetime#apart_call?

  # Rust's references may refer to references and arrays (held_pointee?)
  def rust=(rust)
    @plain_types = {} unless rust == @rust
    @rust = rust
  end

  def interior
    @interior || {}
  end

  # Field marks the C++ frontend prints beside a record (docs/notes/pathb-borrowck.md, "External fields" and
  # "Reference members"), only the checker reads them:
  #   (borrow-external (struct "N") OFF)  a pointer field marked [[nfcxx::external]] (a member of a union field too):
  #                                       every pointer it holds is external memory
  #   (borrow-held (struct "N") OFF)      a reference member: bound when the object is made, never rebound
  def marks!(forms)
    @external_marks = {}
    @held_marks = {}
    @held_at = {}
    @external_at = {}
    forms.each do |f|
      next unless %w[borrow-external borrow-held].include?(head(f))
      raise @bad, "#{f[0]} form" unless f.length == 3 && head(f[1]) == 'struct'
      k = key(f[1])
      desc = @resolved[k]
      raise @bad, "#{f[0]} struct needs a semantic layout" unless desc
      off = number(f[2])
      if f[0] == 'borrow-held'
        raise @bad, 'borrow-held names a pointer field' unless desc[:pointers].include?(off)
        (@held_marks[k] ||= []) << off
      else
        # A pointer field, or a pointer member of a union field: eight aligned bytes, where no other pointer starts.
        ok = off % 8 == 0 && off + 8 <= desc[:size] && desc[:pointers].none? { |p| p != off && overlaps?(p, off) }
        raise @bad, 'borrow-external names a pointer field' unless ok
        (@external_marks[k] ||= []) << off
      end
    end
  end

  def overlaps?(p, off)
    p < off + 8 && off < p + 8
  end

  # The byte offsets of a value of TY that hold an external field's pointer, at any depth.
  def external_offsets(ty)
    name = struct_name(ty)
    name ? @external_at[name] ||= marked_offsets(ty, @external_marks).freeze : marked_offsets(ty, @external_marks)
  end

  # The byte offsets of a value of TY that hold the captured this of a lambda (the field "<this>" of a closure layout).
  def this_offsets(ty)
    return [] if @held_marks.nil? || @held_marks.empty?
    desc = begin
      field_type(ty, [])
    rescue @bad, @refused
      nil
    end
    return [] unless desc
    desc[:objects].flat_map do |o, k|
      next [] unless @raw[k] && @held_marks[k]
      @raw[k].drop(4).select { |fl| head(fl) == 'field' && fl[1].to_s == '<this>' }.map { |fl| o + number(fl[2]) }
    end.uniq.sort
  end

  # The byte offsets of a value of TY that hold a reference member, at any depth.
  def held_offsets(ty)
    name = struct_name(ty)
    name ? @held_at[name] ||= marked_offsets(ty, @held_marks).freeze : marked_offsets(ty, @held_marks)
  end

  def marked_offsets(ty, marks)
    return [] if marks.nil? || marks.empty?
    desc = begin
      field_type(ty, [])
    rescue @bad, @refused
      nil
    end
    return [] unless desc
    desc[:objects].flat_map { |o, k| (marks[k] || []).map { |e| o + e } }.uniq.sort
  end

  # The pointee type of the reference member at byte OFF of a value of TY and whether it is const, or nil.
  def held_type(ty, off)
    return nil if @held_marks.nil? || @held_marks.empty?
    name = struct_name(ty)
    return held_types(ty)[off] unless name
    (@held_types[name] ||= held_types(ty))[off]
  end

  # held_type of each offset that has one.
  def held_types(ty)
    desc = begin
      field_type(ty, [])
    rescue @bad, @refused
      nil
    end
    found = {}
    return found unless desc
    desc[:objects].each do |o, k|
      marks = @held_marks[k]
      next unless marks
      @raw[k].drop(4).each do |field|
        at = number(field[2])
        next if found.key?(o + at) || !marks.include?(at)
        t = field[3][1]
        found[o + at] = head(t) == 'const' && t.length == 2 ? [t[1], true] : [t, false]
      end
    end
    found
  end

  # The pointee type of the plain pointer member at byte OFF of a value of TY and whether it is const, as [type, const], or nil
  # (see "Pointer members" in docs/notes/pathb-borrowck.md, `(held K OFF MODE)` on a pointer member): a field of pointer type
  # at any depth of the struct (not of a union, not an element of an array), neither a reference member nor an external field
  # (they have their own rules), whose pointee is a scalar or a struct with a semantic layout. Not a pointer to a pointer, to void,
  # to a function or to an incomplete type: no region can name them.
  def plain_pointer_type(ty, off)
    if head(ty) == 'ptr' && ty.length == 2 && off == 0
      # The pointee of a `&mut &mut T` is a pointer itself.
      pt = ty[1]
      c = head(pt) == 'const' && pt.length == 2
      pt = pt[1] if c
      return held_pointee?(pt) ? [pt, c] : nil
    end
    return nil if head(ty) != 'struct'
    name = struct_name(ty)
    return member_pointer_type(ty, off) unless name
    known = (@plain_types[name] ||= {})
    known[off] = member_pointer_type(ty, off) unless known.key?(off)
    known[off]
  end

  def member_pointer_type(ty, off)
    return nil if held_offsets(ty).include?(off) || external_offsets(ty).include?(off)
    desc = begin
      field_type(ty, [])
    rescue @bad, @refused
      nil
    end
    return nil unless desc && desc[:pointers].include?(off)
    desc[:objects].each do |o, k|
      next unless @raw[k]
      @raw[k].drop(4).each do |field|
        next unless o + number(field[2]) == off
        t = field[3]
        next unless head(t) == 'ptr' && t.length == 2
        pt = t[1]
        c = head(pt) == 'const' && pt.length == 2
        pt = pt[1] if c
        return nil unless held_pointee?(pt)
        return [pt, c]
      end
    end
    nil
  end

  # Whether the object a plain pointer member points to is one a contract can describe.
  def held_pointee?(pt)
    return true if (pt.is_a?(String) && PRIMITIVES.key?(pt)) || (head(pt) == 'struct' && lookup(pt))
    @rust && ((head(pt) == 'ptr' && pt.length == 2) || (head(pt) == 'array' && held_pointee?(pt[2]))) ? true : false
  end

  # The byte offsets of the plain pointer members of a value of TY (plain_pointer_type), sorted.
  # The same for a Rust argument, whose pointee may be a pointer (`&mut &mut T`).
  def rust_pointer_offsets(ty)
    return plain_pointer_type(ty, 0) ? [0] : [] if head(ty) == 'ptr'
    plain_pointer_offsets(ty)
  end

  def plain_pointer_offsets(ty)
    return [] if head(ty) != 'struct'
    loaded_pointers(ty).keys.sort.select { |off| plain_pointer_type(ty, off) }
  end

  # The pointer members of a value of TY that a loaded source may name, at any depth, as {offset => pointee type}: its
  # pointer fields and reference members, and the pointer members of its unions (union-of fields and union objects),
  # whose bytes a scalar member may hold instead. Not elements of arrays.
  def loaded_pointers(ty)
    name = struct_name(ty)
    name ? @loaded[name] ||= find_loaded_pointers(ty).freeze : find_loaded_pointers(ty)
  end

  def find_loaded_pointers(ty)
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

  # The library's classes that own nothing: what a pointer in one of them points to is no part of it.
  PLAIN_LIBRARY = %w[_ZSt17basic_string_viewI _ZSt4pairI _ZSt5tupleI _ZSt11_Tuple_implI _ZSt10_Head_baseI _ZSt5arrayI _ZSt4spanI
                     _ZSt16initializer_listI].freeze

  # The byte offsets of the pointers of a value of TY that (outside K) speaks of: all but the reference members, the external fields and
  # what lies in an object of a library class that manages what it points to (a vector's begin).
  def outside_offsets(ty)
    return [0] if head(ty) == 'ptr' && ty.length == 2
    name = struct_name(ty)
    name ? (@outside_at ||= {})[name] ||= find_outside_offsets(ty).freeze : find_outside_offsets(ty)
  end

  def find_outside_offsets(ty)
    desc = begin
      field_type(ty, [])
    rescue @bad, @refused
      nil
    end
    return [] unless desc
    owners = desc[:objects].select { |_o, k| k[1].start_with?('_ZSt', '_ZNSt') && !k[1].start_with?(*PLAIN_LIBRARY) }
    offs = (desc[:pointers] | loaded_pointers(ty).keys) - held_offsets(ty) - external_offsets(ty)
    offs.reject { |p| owners.any? { |o, k| p >= o && p < o + (@resolved[k] ? @resolved[k][:size] : 1) } }.sort
  end

  # Whether a value of the struct type TY has a field of type T at byte OFF, at any depth.
  def typed_at?(ty, off, t)
    objects = field_type(ty, [])[:objects]
    t = key(t) if t.is_a?(Array) && t[0] == 'struct'
    return true if objects.any? { |o, k| o == off && k == t }
    objects.any? do |o, k|
      @raw[k] && @raw[k].drop(4).any? { |field| o + number(field[2]) == off && field[3] == t }
    end
  end

  # Whether byte OFF of a value of the struct type TY lies in a member that is an array, at any depth of the struct (not in an
  # element of an array of structs). A struct without a record has none that is known.
  def array_member_at?(ty, off)
    desc = begin
      field_type(ty, [])
    rescue @bad, @refused
      nil
    end
    return false unless desc
    desc[:objects].any? do |o, k|
      @raw[k] && @raw[k].drop(4).any? do |field|
        t = field[3]
        t = t[1] while head(t) == 'const' && t.length == 2
        at = o + number(field[2])
        next false unless head(t) == 'array' && off >= at
        member = begin
          field_type(t, [])
        rescue @bad, @refused
          nil
        end
        !member.nil? && off < at + member[:size]
      end
    end
  end

  # The pointee type of the pointer member at byte OFF of a value of TY that a loaded source may name, or nil.
  def pointer_type(ty, off)
    loaded_pointers(ty)[off]
  end

  # The same for an argument effect's type, which may be a pointer itself (an out parameter: strtol's end pointer, whose
  # one pointer is at byte 0). Only contracts name such a type: summary inference never tries into effects for one.
  def out_pointer_type(ty, off)
    if head(ty) == 'ptr' && ty.length == 2
      return nil unless off == 0
      return head(ty[1]) == 'const' && ty[1].length == 2 ? ty[1][1] : ty[1]
    end
    pointer_type(ty, off)
  end

  # The byte offsets of a value of TY that lie in an interior-mutable object, at any depth.
  def interior_bytes(ty)
    return [] if interior.empty?
    desc = begin
      field_type(ty, [])
    rescue @bad, @refused
      nil
    end
    return [] unless desc
    desc[:objects].flat_map do |off, k|
      next [] unless interior.key?(k)
      (interior[k] || [[0, @resolved[k][:size]]]).flat_map { |o, n| (off + o...off + o + n).to_a }
    end.uniq
  end

  # The layout of a scalar of N bytes and that of a pointer, frozen: nothing changes a layout once it is made.
  SCALAR_LAYOUTS = []
  NONE = [].freeze
  POINTER_LAYOUT = {size: 8, align: 8, used: (0...8).to_a.freeze, objects: NONE, pointers: [0].freeze, unions: NONE}.freeze

  def scalar_layout(n)
    SCALAR_LAYOUTS[n] ||= {size: n, align: n, used: (0...n).to_a.freeze, objects: NONE, pointers: NONE, unions: NONE}.freeze
  end

  def field_type(ty, visiting)
    # A const-qualified element or member (the `const char` of a string literal's `const char [4]`) has the layout of its type.
    return field_type(ty[1], visiting) if head(ty) == 'const' && ty.length == 2
    if ty.is_a?(String) && PRIMITIVES.key?(ty)
      n = PRIMITIVES[ty]
      return scalar_layout(n)
    end
    if head(ty) == 'ptr'
      raise @bad, 'semantic pointer field type' unless ty.length == 2
      return POINTER_LAYOUT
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
              pointers: (0...count).flat_map { |i| elem[:pointers].map { |o| i * n + o } },
              unions: elem[:unions].empty? ? [] : (0...count).flat_map { |i| elem[:unions].map { |o| i * n + o } },
              bits: elem[:bits] ? array_bits(elem[:bits], count, n) : nil}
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
      return {size: size, align: align, used: scalar ? (0...size).to_a : [], objects: objects, pointers: [], unions: scalar ? [] : (0...size).to_a}
    end
    k = key(ty)
    raise @refused, 'unsupported semantic field type' unless k
    resolve(k, visiting)
  end

  def array_bits(bits, count, n)
    out = {}
    (0...count).each { |i| bits.each { |o, m| out[i * n + o] = m } }
    out
  end

  # The bits of a value of TY that are a bit-field's, at any depth but in a union, as {byte offset => mask of the byte}; nil for a
  # type that has no layout.
  NO_BITS = {}.freeze

  def bit_masks(ty)
    desc = begin
      field_type(ty, [])
    rescue @bad, @refused
      nil
    end
    desc ? desc[:bits] || NO_BITS : nil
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
    unions = [] # the bytes of unions, set or not by which member is active
    objects = [[0, k]]
    bases = [] # the base classes at offset 0, at any depth: the keys of their types (SummaryInference#base_views)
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
        @any_bits = true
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
          # Whatever of T reaches past the data size (T itself, and a base of it that ends there) is an object of fewer
          # bytes wherever the module speaks of its type: see extent.
          @extent[kk] = n - o if (@extent[kk] || @resolved[kk][:size]) > n - o
        end
      end
      ends = off + last if off + last > ends
      if ranges.any? { |o, len| off < o + len && o < off + n } || (off...off + n).any? { |i| bits.key?(i) }
        raise @refused, 'overlapping semantic fields are unsupported'
      end
      ranges << [off, n]
      desc[:bits].each { |i, m| bits[off + i] = m } if desc[:bits]
      used.concat(desc[:used].map { |i| off + i })
      pointers.concat(desc[:pointers].map { |i| off + i })
      unions.concat(desc[:unions].map { |i| off + i })
      objects.concat(desc[:objects].map { |o, ty| [off + o, ty] })
      if off == 0 && name.start_with?('<base') && key(field[3])
        bases << key(field[3])
        bases.concat(desc[:bases]) if desc[:bases]
      end
    end
    # An opaque record, one field <bytes> of unsigned_char over the whole object (be/nfcxx_ir.c ir_layout_opaque: a
    # library class with a virtual base, std::ostream): its size is known, its bytes untyped, as for a root without a
    # record (semantic_bytes), so a base class at its offset 0 may be borrowed as its own type.
    fields = f.drop(4)
    opaque = fields.length == 1 && fields[0][1].to_s == '<bytes>' && fields[0][2] == '0' && fields[0][3] == ['array', size.to_s, 'unsigned_char']
    @resolved[k] = {size: size, align: align, used: used.sort, objects: objects, pointers: pointers.sort, unions: unions, opaque: opaque, bits: bits.empty? ? nil : bits, data: ends, bases: bases}
  end
end

# Closed summaries are trusted at calls. A body defined in the same module is
# checked against its summary (LocalLifetime#contract_regions).
# Keep this validator synchronized across the three standalone IR tools.
class BorrowCallEffects
  attr_reader :entries
  # The element types of a cstr or counted argument (its pointee is one byte), and the integer types of a count.
  STRING_CHARACTERS = %w[char signed_char unsigned_char].freeze
  STRING_COUNTS = %w[int unsigned_int long unsigned_long long_long unsigned_long_long].freeze
  # (counted T K) reads K elements; (counted-init T K) writes exactly K, (counted-write T K) at most K (fread), and
  # (counted-write-str T K) writes a NUL-terminated string within the first K (snprintf, for K > 0).
  COUNTED_MODES = %w[counted counted-init counted-write counted-write-str].freeze
  def initialize(forms, layouts, bad, refused)
    @entries = {}
    @layouts = layouts
    @bad = bad
    @refused = refused
    @rust = forms.any? { |f| f.is_a?(Array) && f[0] == 'function' && f.any? { |x| x.is_a?(Array) && x[0] == 'infer-intact' } }
    layouts.rust = @rust
    forms.each do |f|
      next unless f.is_a?(Array) && f[0] == 'call-effects'
      begin
        name, entry = parse(f)
      rescue StandardError => e
        # A contract that names a struct the front end described no layout for (a std::optional<std::string> member's
        # struct) cannot be formed: the callee has no contract, so a call to it is refused where it is made, not the
        # whole program rejected as malformed.
        raise e unless e.is_a?(bad) && e.message.start_with?('unknown semantic layout ')
        next
      end
      raise bad, "duplicate call effects #{name}" if @entries.key?(name)
      # A declared contract, not a candidate of summary inference (see owned_field).
      entry[:declared] = true
      @entries[name] = entry
    end
  end

  # A copy whose entry for NAME is replaced by FORM, or removed when FORM is nil. It shares the other entries (there is a copy for
  # each candidate of a search, and a module has tens of thousands of them), so it is of use until this one is changed (add).
  def with(name, form)
    entry = form ? parse(form)[1] : nil
    copy = dup
    copy.log = nil
    copy.reset_virtual
    copy.replace(name, entry)
    copy
  end

  # Only this one entry of a copy is its own.
  def replace(name, entry)
    raise BadIR, 'a copy of a copy of the call effects' if @other
    @other = name
    @other_entry = entry
  end

  # The entry of NAME is FORM from now on.
  def add(name, form)
    @entries[name] = parse(form)[1]
    reset_virtual
  end

  # The entry of NAME as it was stated, or nil.
  def stated(name)
    @other && name == @other ? @other_entry : @entries[name]
  end

  def parse(f)
    layouts = @layouts
    bad = @bad
    refused = @refused
    unless f.length == 7 && f[1].is_a?(IRStr) && !f[1].to_s.empty? &&
           f[2].is_a?(Array) && f[2][0] == 'returns' && f[2].length >= 2 &&
           f[6].is_a?(Array) && f[6][0] == 'args'
      raise bad, 'call-effects form'
    end
    name = f[1].to_s
    # (closed): the callee touches no memory but its arguments'. (open): it may also touch external memory (globals, the
    # heap objects external pointers reach), which holds no local address (the escape rule), so a caller's locals stay
    # out of reach either way; only a summary says which (docs/notes/pathb-borrowck.md, "Open summaries").
    unless %w[nothrow may-throw].include?(bh(f[3])) && (f[3].length == 1 || (f[3].length == 2 && f[3][1] == 'noreturn')) && f[4] == ['noescape'] && [['closed'], ['open']].include?(f[5])
      raise refused, 'call contracts require nothrow or may-throw, noescape, and closed or open effects'
    end
    result = f[2][1]
    # One (from-arg ...) per source the returned pointer may borrow from.
    alias_forms = f[2].drop(2)
    # (into K OFF SOURCE) forms say where a pointer an argument holds after the call points (see below).
    into_forms = alias_forms.select { |g| g.is_a?(Array) && g[0] == 'into' }
    # (derefs K OFF): as (uses K OFF), and the callee reads or writes through the pointer, so a pointer of unknown provenance is refused (checker only).
    uses_forms = alias_forms.select { |g| g.is_a?(Array) && (g[0] == 'uses' || g[0] == 'derefs') }
    # (held K OFF MODE): the callee reaches the object a reference member of argument K refers to (see below).
    held_forms = alias_forms.select { |g| g.is_a?(Array) && g[0] == 'held' }
    # (intact K OFF): the callee leaves the pointer at OFF of argument K as it was (see below).
    intact_forms = alias_forms.select { |g| g.is_a?(Array) && g[0] == 'intact' }
    # (success zero), (success arg K), (success nonzero): the call succeeded when its integer result is 0, or equals argument K
    # (an int value argument), or its integer or bool result is nonzero: its init and counted-init effects hold only then (stat, fread; see apply_call).
    success_forms = alias_forms.select { |g| g.is_a?(Array) && g[0] == 'success' }
    # (calls K): the callee may call the closure a std::function object K holds (the reference members its model pointers name are
    # read at byte 0 and written at byte 8, see apply_lcf_calls); (carry D S): the std::function D is a copy of S (D takes S's pointers).
    calls_forms = alias_forms.select { |g| g.is_a?(Array) && g[0] == 'calls' }
    carry_forms = alias_forms.select { |g| g.is_a?(Array) && g[0] == 'carry' }
    # (outside K): the pointers that argument K holds (BorrowLayouts#outside_offsets) are external memory before the call, or null.
    outside_forms = alias_forms.select { |g| g.is_a?(Array) && g[0] == 'outside' }
    # (passed K shared|exclusive): the callee only passes its external argument K on, to callees that do not keep the pointer (a
    # variadic callee's format, operator delete: exclusive). Summary inference states it (SummaryInference#tell_passed); without it
    # an inferred external argument is one that the callee may keep (apply_call_effects).
    passed_forms = alias_forms.select { |g| g.is_a?(Array) && g[0] == 'passed' }
    alias_forms -= into_forms + uses_forms + held_forms + intact_forms + success_forms + calls_forms + carry_forms + outside_forms + passed_forms
    raise bad, 'success contract form' unless success_forms.length <= 1 &&
      success_forms.all? { |g| g == ['success', 'zero'] || g == ['success', 'nonzero'] || (g.length == 3 && g[1] == 'arg' && g[2].is_a?(String)) }
    # (external) alone: the result points into memory that no local storage reaches, a fresh allocation (operator new).
    external_result = alias_forms == [['external']]
    if external_result
      raise bad, 'external result contract form' unless result.is_a?(Array) && result[0] == 'ptr' && result.length == 2
      alias_forms = []
    end
    # (unknown) alone: a pointer the checker does not name (memcpy's copy of its destination): unknown provenance.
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
    # (variadic) last: the calls' arguments after the named ones take the tail rule (BorrowCallEffects, apply_call).
    variadic = args.last.is_a?(Array) && args.last.length == 1 && bh(args.last) == 'variadic'
    args = args[0...-1] if variadic
    raise refused, 'variadic calls cannot return aliases' if variadic && (alias_result || !into_forms.empty? || !uses_forms.empty?)
    # (init-opt T) is an init argument that may also be a null pointer, which the callee then does not write (strtol's end
    # pointer): checked as init, and a null pointer is no place (apply_call).
    optional = []
    transient = []
    manipulator = []
    kept = []
    rends = []
    positions = []
    headers = []
    args = args.each_with_index.map do |arg, i|
      # (position T): a struct passed by value that names a position in a container (an iterator): the callee reads no
      # pointer through it, and the call is no use of the loan the pointer it holds keeps (apply_call_effects).
      if arg.is_a?(Array) && arg[0] == 'position' && arg.length == 2 && arg[1].is_a?(Array) && arg[1][0] == 'struct'
        positions << i
        next ['byval', arg[1]]
      end
      # (position-ref T): the same for one the ABI passes by address (a read of the caller's copy).
      if arg.is_a?(Array) && arg[0] == 'position-ref' && arg.length == 2 && arg[1].is_a?(Array) && arg[1][0] == 'struct'
        positions << i
        next ['read', arg[1]]
      end
      # (header T): a read of the header of a container (a vector's, string's or deque's begin, end and capacity pointers or
      # size fields), not of the element storage the header points to: it conflicts with a write or a mutable loan of the
      # container's own bytes, but not with a live reference to an element (docs/notes/pathb-borrowck.md, "Header reads").
      # Trusted at calls: a defined function's body is not checked against it. Otherwise a read.
      if arg.is_a?(Array) && arg[0] == 'header' && arg.length == 2 && arg[1].is_a?(Array) && arg[1][0] == 'struct'
        headers << i
        next ['read', arg[1]]
      end
      # (keep T): a read of a pointer the callee keeps a copy of (a pushed element of pointer type): the pointer it
      # holds must be external or null (apply_call_effects).
      if arg.is_a?(Array) && arg[0] == 'keep' && arg.length == 2 && arg[1].is_a?(Array) && arg[1][0] == 'ptr'
        kept << i
        next ['read', arg[1]]
      end
      if arg.is_a?(Array) && arg[0] == 'transient' && arg == ['transient', 'void']
        transient << i
        next ['addr', 'void']
      end
      # (manipulator void): the function pointer of an iostream manipulator (operator<<(ostream& (*)(ostream&))), which must
      # be the address of a library function named in the call (apply_call).
      if arg.is_a?(Array) && arg[0] == 'manipulator' && arg == ['manipulator', 'void']
        manipulator << i
        next ['addr', 'void']
      end
      # (rend T K): the end of the range whose first element argument K points to (a template mode of the library contracts): an
      # address only, and at a call it must name the same local object as argument K, at or after it (apply_call_effects).
      if arg.is_a?(Array) && arg[0] == 'rend' && arg.length == 3 && arg[2].is_a?(String) && arg[2].to_i < i
        rends << [i, arg[2].to_i]
        next ['addr', arg[1]]
      end
      next arg unless arg.is_a?(Array) && arg[0] == 'init-opt' && arg.length == 2
      optional << i
      ['init', arg[1]]
    end
    args.each do |arg|
      unless arg.is_a?(Array) && %w[value addr read write advance init consume byval byval-deep cstr span counted counted-init counted-write counted-write-str external].include?(arg[0]) &&
             (COUNTED_MODES.include?(arg[0]) ? [3, 4] : [2]).include?(arg.length)
        raise bad, 'call argument effect form'
      end
      raise bad, 'call argument effect form' if arg[0] == 'counted-write-str' && arg.length != 3
      ty = arg[1]
      if arg[0] == 'value'
        unless ty.is_a?(String) && BorrowLayouts::PRIMITIVES.key?(ty)
          raise refused, 'value effects require nonpointer scalar arguments'
        end
      elsif arg[0] == 'cstr' || COUNTED_MODES.include?(arg[0])
        # A string or counted access is through a pointer to a one-byte character type; its extent is not in the type.
        raise refused, 'string effects require a character argument' unless STRING_CHARACTERS.include?(ty)
      elsif arg[0] == 'span'
        # A read of a scalar array of unknown extent (a hash or checksum loop over a pointer and a length): any element of the
        # rest of the object from the pointer. Unlike cstr, no terminator ends it, so a string window does not bound it.
        raise refused, 'span effects require a scalar argument' unless ty.is_a?(String) && BorrowLayouts::PRIMITIVES.key?(ty)
      elsif arg[0] == 'external'
        # The pointer's extent is not described, and its bytes are not tracked: the pointee is named by type only.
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
    # A counted argument names the value argument that holds its element count, which must be an integer value, or
    # two whose product is the count ((counted T K M): fread's and fwrite's size and number of items).
    args = args.each_with_index.map do |arg, i|
      next arg unless COUNTED_MODES.include?(arg[0])
      indices = arg.drop(2).map { |k| layouts.number(k) }
      indices.each do |index|
        count = args[index]
        unless count && index != i && count[0] == 'value' && STRING_COUNTS.include?(count[1])
          raise refused, 'counted effects require an integer value argument for the count'
        end
      end
      [arg[0], arg[1], *indices]
    end
    # A source of a returned pointer, or of a pointer an argument holds after the call (into, below): (from-arg K OFF
    # KIND) is a range of argument K; (owned K KIND) is memory argument K owns (see below), and its KIND may be addr, a
    # loan that grants no access; (loaded K OFF) is the object that the pointer stored at byte OFF of argument K points
    # into (the element an iterator holds a pointer to). A loaded source takes no loan: the pointer keeps its own.
    # (loaded K OFF exact): the pointer itself, not moved within its object (a single object's pointer), and (loaded K OFF exact+D):
    # one to its byte D, a field of the object.
    loaded_source = lambda do |form|
      exact = form[-1].start_with?('exact') ? (form[-1] == 'exact' ? true : layouts.number(form[-1][6..-1])) : nil
      # (loaded K OFF INNER): the pointer at INNER of the object that one refers to (Rust's `q.w.r`), which the summary holds.
      inner = form.length > 3 && !form[3].start_with?('exact') ? layouts.number(form[3]) : nil
      raise bad, 'loaded source form' unless form.length == (inner ? 4 : 3) || (form.length == (inner ? 5 : 4) && exact)
      index = layouts.number(form[1])
      offset = layouts.number(form[2])
      source = args[index]
      unless source && %w[read write advance byval byval-deep].include?(source[0]) && source[1] != 'void' &&
             (layouts.field_type(source[1], [])[:pointers].include?(offset) || layouts.pointer_type(source[1], offset))
        raise refused, 'loaded sources require a pointer held by a read, write or advance argument'
      end
      {arg: index, offset: offset, width: 0, loaded: true, exact: exact, inner: inner}
    end
    if alias_result
      alias_result = alias_forms.map do |form|
        owned = form.is_a?(Array) && form[0] == 'owned'
        if form.is_a?(Array) && form[0] == 'loaded' && [3, 4, 5].include?(form.length) && result.is_a?(Array) && result[0] == 'ptr' && result.length == 2
          raise refused, 'a loaded result has no other source' unless alias_forms.length == 1 || @rust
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
          source[1] == 'void' ? 0 : layouts.reach(source[1])
        elsif source == ['addr', 'void']
          0
        else
          pointee == 'void' ? 0 : layouts.reach(pointee)
        end
        if offset + width > (source[1] == 'void' ? 0 : layouts.reach(source[1]))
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
    raise refused, 'into effects describe a void or scalar call' unless into_forms.empty? || !(alias_result || external_result || unknown_result) ||
                                                                                 # mem::replace of a reference; `return *this;` of an assignment
                                                                                 (alias_result || []).all? { |a| a[:loaded] || (a[:offset] == 0 && !a[:owned]) } && !external_result && !unknown_result ||
                                                                                 (!unknown_result && into_forms.all? { |g| g[-1] == ['external'] })
    into = into_forms.map do |form|
      if form.length == 5
        # (into K OFF INNER SOURCE): the same for a member of a held object that is written. Its sources are those of a Rust body.
        inner = layouts.number(form[3])
        form = form[0, 3] + [form[4]]
        raise bad, 'into contract form' unless form[3].is_a?(Array) && %w[null loaded from-arg].include?(form[3][0])
      else
        inner = nil
      end
      raise bad, 'into contract form' unless form.length == 4 && form[3].is_a?(Array) && [1, 3, 4, 5].include?(form[3].length)
      dest = layouts.number(form[1])
      offset = layouts.number(form[2])
      target = args[dest]
      if inner
        outer = target && target[1] != 'void' && layouts.plain_pointer_type(target[1], offset)
        raise refused, 'into effects name a pointer member of a written held object' unless outer && !outer[1] && layouts.plain_pointer_type(outer[0], inner)
        target = ['write', outer[0]]
      end
      at_member = inner || offset
      unless target && %w[init write advance].include?(target[0]) && target[1] != 'void' &&
             (layouts.field_type(target[1], [])[:pointers].include?(at_member) || (!@rust && layouts.loaded_pointers(target[1]).key?(at_member))) # (a union's: a std::optional<T *>)
        raise refused, 'into effects require a pointer held by an init, write or advance argument'
      end
      src = form[3]
      if src == ['external']
        # (into K OFF (external)): the callee leaves a pointer to memory no local storage reaches (sqlite3_open_v2's
        # handle, strtol-style results that name library memory). Trusted at calls only.
        raise refused, 'into effects require a pointer held by an init, write or advance argument' unless layouts.out_pointer_type(target[1], at_member)
        source = {arg: nil, offset: 0, kind: 'shared', width: 0, owned: false, external: true}
      elsif src == ['null']
        # (into K OFF (null)): the callee leaves a null pointer (Option::take leaves None), which borrows nothing.
        source = {arg: nil, offset: 0, kind: 'shared', width: 0, owned: false, external: true, null: true}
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
        pointee = layouts.out_pointer_type(target[1], at_member)
        raise refused, 'into effects require a pointer held by an init, write or advance argument' unless pointee
        width = pointee == 'void' ? 0 : layouts.reach(pointee)
        if arg[1] == 'void' || at + width > layouts.reach(arg[1])
          raise refused, 'returned alias range escapes its source argument'
        end
        source = {arg: index, offset: at, kind: src[3], width: width, owned: false, pointee: pointee}
      else
        raise bad, 'into contract form' unless src[0] == 'owned' && %w[shared exclusive addr].include?(src[2])
        index = layouts.number(src[1])
        arg = args[index]
        raise refused, 'returned aliases require an addr, read or write source argument' unless arg && %w[addr read write].include?(arg[0])
        raise refused, 'exclusive returned aliases require an addr or write source argument' if src[2] == 'exclusive' && arg[0] == 'read'
        source = {arg: index, offset: 0, kind: src[2], width: (arg[1] == 'void' ? 0 : layouts.reach(arg[1])), owned: true}
      end
      # (a Rust function may swap two references of one argument: loaded sources are read before the call's effects)
      raise refused, 'into effects take their source from another argument' if source[:arg] == dest && !(@rust && source[:loaded])
      {arg: dest, offset: offset, source: source, inner: inner}
    end
    # (uses K OFF): the callee uses the pointer held at byte OFF of argument K, a read, write or advance argument (an
    # iterator comparison compares it), so it must not point into ended storage or through an ended loan.
    uses = uses_forms.map do |form|
      raise bad, 'uses contract form' unless form.length == 3
      form[0] == 'derefs' ? loaded_source.call(form).merge(strict: true) : loaded_source.call(form)
    end
    # (held K OFF MODE): the callee reads (or writes) the object that the reference member at byte OFF of argument K
    # refers to, a read or write argument (a method reaches what its object's reference members refer to). The caller
    # checks that access at the call, through the pointer the member holds there (docs/notes/pathb-borrowck.md,
    # "Reference members"). A const member's object is only read.
    raise refused, 'variadic calls cannot reach reference members' if variadic && !held_forms.empty?
    # (held K OFF INNER MODE): the object that the pointer at INNER of the object at OFF refers to (a Rust `q.w.r`, where q.w is a
    # reference itself). The first object must be held too.
    nested_forms = held_forms.select { |form| form.length == 5 }
    held_forms -= nested_forms
    held = held_forms.map do |form|
      raise bad, 'held contract form' unless form.length == 4 && %w[read write span].include?(form[3])
      # (held K OFF span): a plain pointer member whose pointer the callee also moves (`p[i]`): it reads the rest of the object the
      # pointer points into, as a (span T) argument's callee does (docs/notes/pathb-borrowck.md, "Pointer members that a method indexes").
      spanned = form[3] == 'span'
      held_mode = spanned ? 'read' : form[3]
      k = layouts.number(form[1])
      off = layouts.number(form[2])
      arg = args[k]
      raise refused, 'held effects require a read or write argument (or a by-value one)' unless arg && %w[read write byval byval-deep].include?(arg[0])
      t = layouts.held_type(arg[1], off)
      # A plain pointer member (not a reference member): the callee reads (or writes) what it points to, and does not rebind
      # it. The caller must know the pointer, so null, unknown and dangling ones are refused where the call is made.
      plain = false
      if t.nil?
        t = layouts.plain_pointer_type(arg[1], off)
        plain = !t.nil?
      end
      raise refused, 'held effects name a reference or pointer member of the argument' unless t
      raise refused, 'the object a const reference member refers to is only read' if t[1] && form[3] == 'write'
      raise refused, 'held span effects name a pointer member with a scalar pointee' if spanned && !(plain && t[0].is_a?(String) && BorrowLayouts::PRIMITIVES.key?(t[0]))
      h = plain ? {arg: k, offset: off, mode: held_mode, type: t[0], plain: true} : {arg: k, offset: off, mode: held_mode, type: t[0]}
      h[:span] = true if spanned
      h
    end
    held += nested_forms.map do |form|
      raise bad, 'held contract form' unless %w[read write].include?(form[4])
      k = layouts.number(form[1])
      off = layouts.number(form[2])
      inner = layouts.number(form[3])
      outer = held.find { |h| h[:arg] == k && h[:offset] == off && h[:plain] }
      t = outer && layouts.plain_pointer_type(outer[:type], inner)
      raise refused, 'nested held effects name a pointer member of a held object' unless t
      raise refused, 'the object a const reference member refers to is only read' if t[1] && form[4] == 'write'
      {arg: k, offset: off, inner: inner, mode: form[4], type: t[0], plain: true}
    end
    # (intact K OFF): the callee, which writes argument K, does not rebind the plain pointer member at OFF, so the caller knows
    # afterwards what it knew before the call. It says nothing about what the member points to.
    intact = intact_forms.map do |form|
      raise bad, 'intact contract form' unless form.length == 3 || form.length == 4
      k = layouts.number(form[1])
      off = layouts.number(form[2])
      if form.length == 4
        # (intact K OFF INNER): the same for a member of a held object that is written.
        inner = layouts.number(form[3])
        outer = held.find { |h| h[:arg] == k && h[:offset] == off && h[:inner].nil? && h[:mode] == 'write' }
        raise refused, 'intact effects name a pointer member of a written held object' unless outer && layouts.plain_pointer_type(outer[:type], inner)
        next {arg: k, offset: off, inner: inner}
      end
      raise refused, 'intact effects name a pointer member of a write argument' unless args[k] && args[k][0] == 'write' && layouts.plain_pointer_type(args[k][1], off)
      {arg: k, offset: off}
    end
    # What a nested form reaches through is held (and written, where the form sets a member of it).
    ((alias_result || []) + into.map { |t| t[:source] }).each do |a|
      next unless a[:inner]
      outer = held.find { |h| h[:arg] == a[:arg] && h[:offset] == a[:offset] && h[:inner].nil? && h[:plain] }
      raise refused, 'a nested loaded source names a pointer member of a held object' unless outer && layouts.plain_pointer_type(outer[:type], a[:inner])
    end
    into.each do |t|
      next unless t[:inner]
      raise refused, 'into effects name a pointer member of a written held object' unless held.any? { |h| h[:arg] == t[:arg] && h[:offset] == t[:offset] && h[:inner].nil? && h[:mode] == 'write' }
    end
    outside = outside_forms.map do |form|
      raise bad, 'outside contract form' unless form.length == 2
      k = layouts.number(form[1])
      raise refused, 'outside effects name a read, write or by-value argument' unless args[k] && %w[read write byval].include?(args[k][0])
      k
    end
    passed = {}
    passed_forms.each do |form|
      raise bad, 'passed contract form' unless form.length == 3 && %w[shared exclusive].include?(form[2])
      k = layouts.number(form[1])
      raise refused, 'passed effects name an external argument' unless args[k] && args[k][0] == 'external'
      passed[k] = form[2]
    end
    calls = calls_forms.map do |form|
      raise bad, 'calls contract form' unless form.length == 2
      k = layouts.number(form[1])
      raise refused, 'calls effects name a read argument' unless args[k] && args[k][0] == 'read' && bh(args[k][1]) == 'struct'
      k
    end
    carry = carry_forms.map do |form|
      raise bad, 'carry contract form' unless form.length == 3
      d = layouts.number(form[1])
      c = layouts.number(form[2])
      raise refused, 'carry effects name an init or write destination and a read or write source' unless args[d] && %w[init write].include?(args[d][0]) && args[c] && %w[read write].include?(args[c][0]) && d != c
      [d, c]
    end
    # Sources in one argument must be disjoint ranges: a call takes a loan of each.
    taken = (alias_result || []) + into.map { |t| t[:source] }
    taken.each_with_index do |s, i|
      taken.drop(i + 1).each do |t|
        # The same shared range named twice (std::minmax's two members are each either argument): two shared loans of one range coexist.
        # Other overlaps stay refused (a result that may point at offset 0 or at offset 4 of one object).
        next if s[:kind] == 'shared' && t[:kind] == 'shared' && !s[:owned] && !t[:owned] && s[:arg] == t[:arg] && s[:offset] == t[:offset] && s[:width] == t[:width]
        # A Rust result or member may be either of several arguments, so two of them may name one.
        next if @rust && s[:arg] == t[:arg] && s[:offset] == t[:offset] && s[:width] == t[:width]
        if s[:arg] == t[:arg] && s[:offset] < t[:offset] + t[:width] && t[:offset] < s[:offset] + s[:width]
          raise refused, 'returned alias sources overlap'
        end
      end
    end
    success = success_forms[0] && (success_forms[0][1] == 'arg' ? {kind: 'arg', arg: layouts.number(success_forms[0][2])} : {kind: success_forms[0][1]})
    if success
      raise refused, 'success contracts require an integer result' unless STRING_COUNTS.include?(result) || (success[:kind] == 'nonzero' && result == 'bool')
      raise refused, 'a string write holds unconditionally' if args.any? { |a| a[0] == 'counted-write-str' }
      k = success[:arg]
      raise refused, 'success contracts compare with an integer value argument' if k && !(args[k] && args[k][0] == 'value' && STRING_COUNTS.include?(args[k][1]))
    end
    [name, {result: result, args: args, alias: alias_result, into: into, uses: uses, held: held, intact: intact, calls: calls, carry: carry, outside: outside, passed: passed, open: f[5] == ['open'], external: external_result, unknown: unknown_result, success: success,
            throws: bh(f[3]) == 'may-throw', noreturn: f[3].length == 2, variadic: variadic, optional: optional, transient: transient, kept: kept, positions: positions, headers: headers, manipulator: manipulator, rends: rends}]
  end

  # What lookup gave for each name asked for, while it is set (SummaryInference#clean?).
  attr_accessor :log

  def lookup(name)
    return find_entry(name) unless @log
    @log[name] = find_entry(name)
  end

  def find_entry(name)
    entry = stated(name)
    return callable_entry(name, entry) if entry && entry[:declared] && (SYSTEM_CALLABLE.key?(name) || SYSTEM_LFUNCTOR.key?(name))
    return entry if entry
    return nil unless name.is_a?(String) && name.start_with?(VIRTUAL_PREFIX)
    virtual_entry(name)
  end

  # The summary of a resolved virtual call (see Devirtualizer): the join of the summaries of every function the call may
  # reach, or nil (the call is refused) when one has none or they differ in more than the join can state.
  def virtual_entry(name)
    @virtual ||= {}
    @virtual[name] = join_entries(VIRTUAL_CALLS[name]) unless @virtual.key?(name)
    @virtual[name]
  end

  def reset_virtual
    @virtual = {}
    @callable = {}
  end

  # The summary of a library call that calls a by-value closure argument during the call (`callable`): the declared summary
  # plus the held effects of the closure's call operators, as the call of a user template that calls its closure parameter has
  # them. The operators' summaries are the module's (inferred, verified bodies); nil (the call is refused) unless every
  # operator of the closure type has one that the library can honour: closed, no result that aliases, no argument that
  # the library could not supply (an element reference is read or written, a value is a scalar), and no reference member
  # reached other than through the closure itself. A closure's reference member is bound to a place of the caller that
  # outlives the call, so the library's calls of it reach exactly what the operators' held effects name.
  def callable_entry(name, entry)
    @callable ||= {}
    return @callable[name] || nil if @callable.key?(name)
    @callable[name] = SYSTEM_LFUNCTOR.key?(name) ? derive_lfunctor(name, entry) : derive_callable(name, entry)
    @callable[name] || nil
  end

  # The held effects of a closure type's call operators, offset => {mode, type} (write when any operator writes), or nil when the
  # library cannot be said to call them soundly (see callable_entry).
  def closure_held(struct_type)
    ops = CLOSURE_OPS[struct_type[1].to_s]
    return nil if ops.nil? || ops.empty?
    merged = {}
    ops.each do |op|
      e = stated(op)
      return nil unless e && !e[:open] && !e[:variadic] && e[:alias].nil? && e[:into].all? { |t| t[:source][:external] } && e[:outside].empty? && e[:uses].empty? && !e[:external] && !e[:unknown] &&
                        e[:success].nil? && e[:kept].empty? && e[:optional].empty? && e[:transient].empty? && e[:manipulator].empty? &&
                        (e[:calls] || []).empty? && (e[:carry] || []).empty?
      return nil unless e[:result] == 'void' || (e[:result].is_a?(String) && BorrowLayouts::PRIMITIVES.key?(e[:result]))
      return nil if e[:args].empty? || !%w[addr read write].include?(e[:args][0][0]) || !same_system_type?(e[:args][0][1], struct_type)
      e[:args].drop(1).each do |a|
        return nil unless %w[value addr read write].include?(a[0])
      end
      e[:held].each do |h|
        return nil unless h[:arg] == 0
        return nil if h[:plain] # a pointer member may be rebound: the library's calls of the closure are not described by it
        m = merged[h[:offset]]
        merged[h[:offset]] = {mode: (m && m[:mode] == 'write') || h[:mode] == 'write' ? 'write' : 'read', type: h[:type]}
      end
    end
    merged
  end

  def derive_callable(name, entry)
    held = entry[:held].dup
    SYSTEM_CALLABLE[name].each do |k|
      arg = entry[:args][k]
      return false unless arg && arg[0] == 'byval' && bh(arg[1]) == 'struct' && arg[1][1].is_a?(IRStr)
      merged = closure_held(arg[1])
      return false unless merged
      merged.keys.sort.each { |o| held << {arg: k, offset: o, mode: merged[o][:mode], type: merged[o][:type]} }
    end
    entry.merge(held: held)
  end

  # A std::function built or assigned from a closure whose reference members refer to places of the caller (`functor` mode with a
  # closure that is not plain): the object keeps a copy of the closure, so it holds the addresses the members hold. They are the
  # std::function's model pointers (apply_lcf), the places that its closure's call operators read at byte 0 and write at byte 8.
  def derive_lfunctor(name, entry)
    k = SYSTEM_LFUNCTOR[name]
    arg = entry[:args][k]
    return false unless arg && arg[0] == 'read' && bh(arg[1]) == 'struct' && arg[1][1].is_a?(IRStr)
    merged = closure_held(arg[1])
    return false unless merged
    entry.merge(lcf: {dest: 0, closure: k, read: merged.keys.sort.select { |o| merged[o][:mode] == 'read' }, write: merged.keys.sort.select { |o| merged[o][:mode] == 'write' }})
  end

  # (external: no caller may pass a local, whatever the others do with it)
  VIRTUAL_JOIN_RANK = {'addr' => 0, 'read' => 1, 'write' => 2, 'external' => 3}.freeze

  # Equal as data (IRStr and IRSym compare by content here).
  def canon(x)
    if x.is_a?(Hash)
      '{' + x.keys.map { |k| k.to_s + '=' + canon(x[k]) }.join(',') + '}'
    elsif x.is_a?(Array)
      '[' + x.map { |y| canon(y) }.join(',') + ']'
    elsif x.is_a?(IRStr)
      '"' + x.to_s + '"'
    elsif x.is_a?(IRSym)
      x.sig + x.name
    elsif x.nil?
      'nil'
    else
      x.to_s
    end
  end

  def struct_size(ty)
    @layouts.reach(ty)
  rescue BorrowRefused, BadIR
    nil
  end

  # The join of the summaries of the functions a virtual call may reach. Each must have a summary, and the summaries must
  # state the same effects except that the receiver (argument 0) is a struct of its own class, and that an argument may be
  # addressed, read or written (the strongest wins: a write of the largest receiver covers the others, which all start at
  # the same address: a closed hierarchy of single inheritance). Any other difference is not joined.
  def join_entries(names)
    return nil unless names && !names.empty?
    entries = []
    names.each do |n|
      e = stated(n)
      return nil unless e
      entries << e
    end
    return entries[0] if entries.length == 1
    entries = entries.map { |e| outside_receiver(e) } if entries.any? { |e| e[:outside].include?(0) || (e[:args][0] && e[:args][0][0] == 'external') }
    n = entries[0][:args].length
    return nil if n < 1
    entries.each { |e| return nil unless e[:args].length == n }
    rep = nil
    rep_size = -1
    entries.each do |e|
      ty = e[:args][0][1]
      return nil unless bh(ty) == 'struct'
      size = struct_size(ty)
      return nil unless size
      if size > rep_size
        rep = e
        rep_size = size
      end
    end
    args = []
    opened = false # one reads or writes, as its argument, what the call may only pass as external memory
    n.times do |i|
      modes = entries.map { |e| e[:args][i][0] }
      mode = modes[0]
      unless modes.all? { |m| m == mode }
        return nil unless modes.all? { |m| VIRTUAL_JOIN_RANK.key?(m) }
        modes.each { |m| mode = m if VIRTUAL_JOIN_RANK[m] > VIRTUAL_JOIN_RANK[mode] }
        opened = true if mode == 'external'
      end
      arg = rep[:args][i].dup
      arg[0] = mode
      if i > 0
        entries.each { |e| return nil unless canon(e[:args][i].drop(1)) == canon(rep[:args][i].drop(1)) }
      else
        entries.each { |e| return nil unless canon(e[:args][0].drop(2)) == canon(rep[:args][0].drop(2)) }
      end
      args << arg
    end
    keys = {}
    entries.each { |e| e.each_key { |k| keys[k] = true } }
    shape = entries.map do |e|
      c = {}
      keys.each_key { |k| c[k] = e[k] unless k == :args || k == :throws || k == :noreturn || k == :open || k == :outside || k == :passed }
      # (what a pointer is known to be after the call, where all say it)
      c[:into] = e[:into].reject { |t| t[:source][:external] && !t[:source][:null] }
      canon(c)
    end
    shape.each { |t| return nil unless t == shape[0] }
    joined = rep.dup
    joined[:args] = args
    joined[:throws] = entries.any? { |e| e[:throws] }
    joined[:noreturn] = entries.all? { |e| e[:noreturn] }
    joined[:open] = opened || entries.any? { |e| e[:open] }
    joined[:into] = rep[:into].select do |t|
      !t[:source][:external] || t[:source][:null] || entries.all? { |e| e[:into].any? { |u| canon(u) == canon(t) } }
    end
    joined[:outside] = entries.flat_map { |e| e[:outside] }.uniq.select { |k| args[k][0] != 'external' }
    # (an argument that one of them may keep is kept; one that one of them frees is freed)
    joined[:passed] = {}
    (rep[:passed] || {}).each_key do |k|
      next unless entries.all? { |e| e[:args][k][0] == 'external' && (e[:passed] || {})[k] }
      joined[:passed][k] = entries.any? { |e| e[:passed][k] == 'exclusive' } ? 'exclusive' : 'shared'
    end
    joined
  end

  # The summary E with its receiver external memory, which holds external pointers only: weaker, where E is of one class of several.
  def outside_receiver(e)
    return e if e[:args].empty? || !VIRTUAL_JOIN_RANK.key?(e[:args][0][0]) || (e[:alias] || []).any? { |a| a[:arg] == 0 } || e[:into].any? { |t| t[:source][:arg] == 0 }
    out = e.dup
    out[:args] = [['external'] + e[:args][0].drop(1)] + e[:args].drop(1)
    out[:open] = true
    out[:outside] = e[:outside] - [0]
    %i[into held intact uses].each { |k| out[k] = (e[k] || []).reject { |t| t[:arg] == 0 } }
    out
  end
end

# Argument effects that only read through the pointer (a string or counted read is a read of a prefix of its extent).
READ_MODES = %w[read cstr span counted].freeze
# The names of the module's (system) functions, set by main: a manipulator argument names one of them.
SYSTEM_FUNCTIONS = {}
# The resolved virtual calls of the module (Devirtualizer): the callee symbol that stands for one, VIRTUAL_PREFIX plus the
# class and the slot, to the names of the functions the call may reach.
VIRTUAL_CALLS = {}
VIRTUAL_PREFIX = '__vcall:'.freeze
# The trusted functions whose contract forwards a callable or constructor arguments to code of the program (`functor` and `forward`
# modes of system_effects_instance): the functions of the program that only they reach (a lambda's operator(), a constructor of
# the object make_shared builds) are checked, since the contract does not describe what that code does.
SYSTEM_ENTER = {}
# The functions whose by-value closure arguments the callee only calls during the call (`callable` mode of system_effects_instance):
# name => the indices of those arguments. The call's reference-member effects are the held effects of the closure's call operators
# (BorrowCallEffects#callable_entry).
SYSTEM_CALLABLE = {}
# The std::function constructors and assignments from a closure that holds references (`functor` mode): name => the index of the
# closure argument. The object then keeps the addresses of the places the closure's reference members hold (apply_lcf).
SYSTEM_LFUNCTOR = {}
# The call operators of the module's closure types (lambdas, functors): struct name => the names of the functions whose first
# parameter points to it and whose name has `cl` after the closure's own name. Set by main.
CLOSURE_OPS = {}
# The (field NAME OFFSET TYPE) lists of the module's borrow layouts: struct name => [[offset, type]...]. Set by main.
SYSTEM_FIELD_OFFSETS = {}
# The reference members the front end marks, (borrow-held (struct "N") OFF): struct name => offsets. Set by main.
SYSTEM_HELD_OFFSETS = {}
# The functions whose range arguments (`sbyval` modes of system_effects_instance) must be tied to one object: name => the indices of
# the by-value iterators. At the call each iterator's pointer must be an owned pointer under a loan of the same local or argument
# object, else the call is refused (`range is not tied to one object`): begin() and end() of two vectors, or an end that is a pointer
# of unknown provenance, name no range.
SYSTEM_TIED = {}
# The functions with an `ownpos` argument (system_effects_instance): name => the argument index of a position that must be exactly
# begin() or end() of the call's own object (check_own_position).
SYSTEM_OWNPOS = {}
# name => the argument indices that must be string literals (a character array a container builds an element from: no NUL is checked, so only constant data qualifies)
SYSTEM_LITERAL = {}
# name => the argument indices (two iterators) whose pointers must be owned pointers under loans of one object (std::vector<bool>'s iterator comparison and difference)
SYSTEM_SAME = {}
# name => the argument indices of a std::initializer_list of pointers whose elements the callee copies into storage it keeps (`ilist`
# mode of system_effects_instance, a vector of pointers built from a list): each pointer of the list's array must be external or null
# at the call (check_kept_list), as a pushed pointer must (`keep`).
SYSTEM_KEPTLIST = {}
# The pointer an init call stored in an object, as the state keeps it (see apply_call_output): external memory for a
# transfer, unknown for a load. Never a register's value.
INIT_POINTER = 'unknown:init'.freeze
# The refusals of a call whose callee takes external memory only, or an argument that holds pointers to such only.
NOT_EXTERNAL = 'external-only call argument may name local storage'.freeze
# The refusal of memory a place owns (a vector's elements, a string's characters) for an external argument that the callee may keep.
OWNED_NOT_EXTERNAL = 'external-only call argument that the callee may keep names memory a place owns'.freeze
HOLDS_NOT_EXTERNAL = 'the argument holds a pointer that may name local storage'.freeze
# Argument effects that write bytes through the pointer without reading them, over a counted extent (memcpy's destination).
COUNTED_WRITES = %w[counted-init counted-write counted-write-str].freeze
# Library functions whose `(unknown)` result is their first argument: the result has the provenance of that pointer.
RETURNS_DESTINATION = %w[memcpy memmove memset].freeze

# The module's constant data, (data "NAME" (const TYPE) ...): string literals and other immutable objects, filled by
# the driver. Reading one is not a hidden effect, so a closed summary may read it through a call argument that names it.
BORROW_RODATA = {}

# Which functions may free or destroy an object, for the frames that hold a closure over this (LocalLifetime#this_closure_frame?): a callee
# could delete the object the closure refers to, which no loan states. A call of such a frame is refused unless it is provably free-free.
#
# A first-party function may free when its body calls `free`, `operator delete`, a deleting destructor or `realloc`, makes an indirect call,
# or calls a function that may (propagated over the call graph of the module, so go -> mid -> die is found). A call of a library function
# (a (system) function, or a declaration without a body) is DENIED BY DEFAULT and allowed only when
#   - its mangled name parses and every type it spells is plain (MayFree.plain_name?, const members included): builtin scalars (not void as
#     an argument or pointee), and the standard containers, strings, pair, tuple, unique_ptr<T, default_delete<T>>, iterators and functors
#     of the TYPE_OK list over plain types, judged by the std/__gnu_cxx nesting prefix and never by a bare identifier; no program class
#     (a base class included), no function type, shared_ptr, weak_ptr, function, optional, variant, any or bind, or
#   - it constructs a std::function out of library names only, or is a C function (not freeing).
# A closure type in the call's name or arguments is replaced by its call operators, which join the call graph: the call frees when an
# operator may (an algorithm's lambda that deletes), and a closure whose operators are not found refuses the call. A std::function call
# may reach any closure type that the module makes a std::function of, or an unknown callable (a function pointer, bind); a std::function
# copy, assignment, reset or destructor destroys such a closure, so it may free when the destructor of one may.
module MayFree
  # The identifiers that a library instantiation may spell (as a class, a template or a nested name, always inside std or __gnu_cxx: see
  # plain_name?). Not on it: function, shared_ptr, weak_ptr, optional, variant, any, bind, reference_wrapper, and everything the program names.
  TYPE_OK = %w[vector basic_string char_traits allocator allocator_traits map set multimap multiset unordered_map unordered_set
               unordered_multimap unordered_multiset list deque forward_list stack queue priority_queue pair tuple array less greater
               equal_to not_equal_to less_equal greater_equal hash plus minus multiplies divides modulus negate logical_and logical_or
               logical_not default_delete unique_ptr reverse_iterator move_iterator basic_string_view
               iterator_traits integral_constant remove_reference enable_if _MakeUniq __detail __single_object
               __cxx11              
                           _Vector_base _Rb_tree
               _Rb_tree_iterator _Rb_tree_const_iterator _List_iterator _List_const_iterator _Deque_iterator _Hashtable
               difference_type value_type iterator const_iterator size_type reference const_reference pointer const_pointer type
               key_type mapped_type].freeze
  # The identifiers of __gnu_cxx that standard calls spell (a program may declare its own `__gnu_cxx::hash`: only these are the library's).
  GNU_OK = %w[__normal_iterator __ops _Iter_less_iter _Val_less_iter _Iter_less_val _Iter_equal_to_iter _Iter_equal_to_val _Iter_comp_iter _Iter_comp_val _Val_comp_iter _Iter_pred _Iter_negate __aligned_membuf __alloc_traits new_allocator __numeric_traits_integer __numeric_traits].each_with_object({}) { |t, h| h[t] = true }.freeze
  TYPE_OK_SET = TYPE_OK.each_with_object({}) { |t, h| h[t] = true }.freeze
  # Names allowed in an enable_if condition (an expression in a template argument).
  EXPR_OK = (%w[std is_array is_same is_arithmetic is_integral is_constructible is_convertible is_copy_constructible is_move_constructible
                is_nothrow_move_constructible is_trivially_copyable is_enum is_pointer value __and_ __or_ __not_ remove_cv decay
                _Require __is_swappable __is_nothrow_swappable is_move_assignable is_nothrow_move_assignable] + TYPE_OK).each_with_object({}) { |t, h| h[t] = true }.freeze
  HANDLER_OK = %w[_Function_handler _Base_manager _Function_base _Any_data _Manager_operation function integral_constant].each_with_object({}) { |t, h| h[t] = true }.freeze
  C_OK = (%w[memcpy memmove memset memcmp memchr strlen strcmp strncmp strcpy strncpy strcat strncat strchr strrchr strstr strspn strcspn
              strpbrk abs labs llabs isalnum isalpha isdigit isspace isupper islower isxdigit ispunct isprint toupper tolower
              __errno_location sin cos tan asin acos atan atan2 sinh cosh tanh exp exp2 log log2 log10 pow sqrt cbrt fabs floor ceil
              round trunc fmod hypot] +
           %w[sin cos tan asin acos atan atan2 exp exp2 log log2 log10 pow sqrt cbrt fabs floor ceil round trunc fmod hypot].map { |f| f + 'f' })
          .each_with_object({}) { |t, h| h[t] = true }.freeze
  # What a standard call may do without calling operator new or delete (the program may replace them) or program code. It is a property of the
  # function, its class and the types it spells, never of the name alone: `operator[]` inserts into a map, `fill` over strings reallocates,
  # `default_delete::operator()` deletes.
  SEQ_CLASSES = %w[vector array basic_string basic_string_view deque].each_with_object({}) { |t, h| h[t] = true }.freeze
  # Members that only read or return a reference, on any plain class.
  ACCESS_ANY = %w[size empty begin end cbegin cend rbegin rend crbegin crend front back data c_str find count contains length
                  capacity max_size lower_bound upper_bound equal_range key_comp value_comp get].each_with_object({}) { |t, h| h[t] = true }.freeze
  CMP_OPS = %w[eq ne lt gt le ge].each_with_object({}) { |t, h| h[t] = true }.freeze
  # Free algorithms that only read (they call the comparison or predicate, which is a plain operator or a closure of the call graph).
  READER_ALGOS = %w[find find_if find_if_not count count_if for_each any_of all_of none_of min_element max_element max min equal mismatch
                    lexicographical_compare adjacent_find find_first_of binary_search lower_bound upper_bound is_sorted terminate].each_with_object({}) { |t, h| h[t] = true }.freeze
  # Free algorithms that copy or move elements: allowed only over trivially copyable scalars (a string element reallocates on assignment).
  MUTATOR_ALGOS = %w[sort reverse fill fill_n copy copy_n iota accumulate swap_ranges clamp].each_with_object({}) { |t, h| h[t] = true }.freeze
  SCALAR_OK = %w[__gnu_cxx __normal_iterator vector allocator reverse_iterator move_iterator array pair less greater equal_to __ops
                 _Iter_less_iter _Val_less_iter _Iter_less_val _Iter_comp_iter _Iter_comp_val _Val_comp_iter iterator_traits difference_type
                 value_type type enable_if remove_reference].each_with_object({}) { |t, h| h[t] = true }.freeze
  # Classes whose every member is non-allocating: the iterators, and the comparison and hash functors.
  ARITH_CLASSES = %w[plus minus multiplies divides modulus negate logical_and logical_or logical_not].each_with_object({}) { |t, h| h[t] = true }.freeze
  ITER_CLASSES = %w[__normal_iterator reverse_iterator move_iterator _Rb_tree_iterator _Rb_tree_const_iterator _List_iterator
                    _List_const_iterator _Deque_iterator].each_with_object({}) { |t, h| h[t] = true }.freeze
  FUNCTOR_CLASSES = %w[less greater equal_to not_equal_to less_equal greater_equal hash _Iter_less_iter _Val_less_iter _Iter_less_val
                       _Iter_equal_to_iter _Iter_equal_to_val _Iter_comp_iter _Iter_comp_val _Val_comp_iter _Iter_pred _Iter_negate
                       ].each_with_object({}) { |t, h| h[t] = true }.freeze
  EH_NAMES = %w[__cxa_allocate_exception __cxa_throw __cxa_rethrow __cxa_begin_catch __cxa_end_catch __cxa_free_exception __throw __rethrow
                __throw_setup __throw_setup_dtor __throw_setup_ptr __destroy_exception_object __exception_caught _setjmp __cxa_call_unexpected
                __cxa_get_exception_ptr __cxa_current_exception_type].each_with_object({}) { |t, h| h[t] = true }.freeze
  # The standard templates that hold elements: a vector, string or any named class inside one of them (or a back-reference, which may name
  # one) is not a scalar element.
  OWNER_SET = %w[vector array pair tuple allocator].each_with_object({}) { |t, h| h[t] = true }.freeze
  ELEM_OK = %w[pair array allocator].each_with_object({}) { |t, h| h[t] = true }.freeze
  FUNCTOR_IDS = %w[less greater equal_to not_equal_to less_equal greater_equal hash plus minus multiplies divides modulus negate logical_and logical_or logical_not].each_with_object({}) { |t, h| h[t] = true }.freeze
  KEYED = %w[map set multimap multiset unordered_map unordered_set unordered_multimap unordered_multiset].each_with_object({}) { |t, h| h[t] = true }.freeze
  BUILTIN = 'bcahstijlmxynofdegw'
  OPS = %w[nw na dl da ps ng ad de co pl mi ml dv rm an or eo aS pL mI mL dV rM aN oR eO ls rs lS rS eq ne lt gt le ge ss nt aa oo pp mm cm pm pt cl ix qu].freeze

  class NameDeny < StandardError; end

  @may = {}
  @known = {}
  @closure_names = {}
  @lib_closures = {}
  @functor_ok = {}
  @closure_plain = {}
  @closure_refs = {}
  @closure_layout = {}
  @weak_attr = {}

  # The identifiers of a mangled name (the length-prefixed names); substitutions, literals and constructor/destructor markers are skipped.
  def self.tokens(name)
    out = []
    i = 0
    while i < name.length
      if (m = name[i..].match(/\A(?:[ST][0-9A-Z]*_|L[a-z]n?[0-9]+E|[CD][0-5](?=[EI]))/))
        i += m[0].length
      elsif name[i] =~ /[1-9]/
        j = i
        j += 1 while j < name.length && name[j] =~ /[0-9]/
        n = name[i...j].to_i
        t = name[j, n]
        out << t if t && t.length >= 1 && t =~ /\A[A-Za-z_]\w*\z/
        i = j + n
      else
        i += 1
      end
    end
    out
  end

  def self.name_frees?(n)
    n == 'free' || n == 'realloc' || n =~ /\A_Zd[la]Pv/ ? true : false
  end

  def self.deny
    raise NameDeny, 'name'
  end

  def self.pk(k = 0)
    @s[@i + k]
  end

  def self.read_id
    id = read_id_raw
    @ids << id
    @nonscalar = true if @owners.length > 0 && OWNER_SET[@owners.last] && !ELEM_OK[id]
    id
  end

  # The arguments of the template ID: its owner is ID while they are parsed.
  def self.parse_args_of(id, allow_v = false)
    @owners.push(id)
    r = parse_args(allow_v)
    inner = @arg0[@owners.length]
    @owners.pop
    # A comparison or hash functor over a class is refused: over a type other than the container's key its calls build temporaries (less<std::string> over
    # const char* keys) through operator new, outside the call graph, and the real mangled spelling of the container's own string key (back-references
    # into a substitution table this parser does not keep) cannot be compared safely.
    if FUNCTOR_IDS[id]
      enc = @owners.last
      key = KEYED[enc] ? @arg0[@owners.length] : nil
      ok = inner.nil? || inner =~ /\A[PKrV]*[bcahstijlmxynofdegwv]\z/
      @bad_functor = true unless ok
    end
    r
  end

  def self.read_id_raw
    deny unless pk && pk =~ /[1-9]/
    j = @i
    j += 1 while @s[j] && @s[j] =~ /[0-9]/
    n = @s[@i...j].to_i
    id = @s[j, n]
    deny unless id && id.length == n && id =~ /\A[A-Za-z_][A-Za-z0-9_]*\z/
    @i = j + n
    id
  end

  # A substitution at the cursor: [:back, :std or :abbr], consumed; nil when it is not one.
  def self.read_subst
    return nil unless pk == 'S'
    c = pk(1)
    if c == 't'
      @i += 2
      return :std
    end
    if c && 'abs'.include?(c) # allocator, basic_string, string: not the stream abbreviations (Si, So, Sd)
      @i += 2
      return :abbr
    end
    j = @i + 1
    j += 1 while @s[j] && @s[j] =~ /[0-9A-Z]/
    if @s[j] == '_'
      @i = j + 1
      return :back
    end
    nil
  end

  def self.parse_literal
    deny unless pk == 'L'
    @i += 1
    deny unless pk && BUILTIN.include?(pk)
    @i += 1
    @i += 1 if pk == 'n'
    deny unless pk && pk =~ /[0-9]/
    @i += 1 while pk && pk =~ /[0-9]/
    deny unless pk == 'E'
    @i += 1
  end

  def self.parse_template_param
    deny unless pk == 'T'
    j = @i + 1
    j += 1 while @s[j] && @s[j] =~ /[0-9]/
    deny unless @s[j] == '_'
    @i = j + 1
  end

  def self.parse_expr
    loop do
      c = pk
      deny unless c
      if c == 'E'
        @i += 1
        return
      elsif c =~ /[1-9]/
        deny unless EXPR_OK[read_id]
      elsif c == 'N'
        @i += 1
        parse_expr
      elsif c == 'I'
        parse_args
      elsif c == 'L'
        parse_literal
      elsif c == 'T'
        parse_template_param
      elsif c == 'S'
        deny unless read_subst
      elsif c =~ /[a-z]/ && pk(1) && pk(1) =~ /[a-zA-Z]/
        @i += 2
      else
        deny
      end
    end
  end

  # ALLOW_V: a void argument (the SFINAE parameter of a function template) is allowed; the result says whether there was one.
  def self.parse_args(allow_v = false)
    deny unless pk == 'I'
    @i += 1
    saw = false
    idx = 0
    depth = @owners.length
    loop do
      c = pk
      deny unless c
      if c == 'E'
        @i += 1
        return saw
      elsif c == 'v' && allow_v
        saw = true
        @i += 1
      elsif c == 'L'
        parse_literal
      elsif c == 'X'
        @i += 1
        parse_expr
      elsif c == 'J'
        @i += 1
        loop do
          deny unless pk
          if pk == 'E'
            @i += 1
            break
          end
          parse_type(false)
        end
      else
        t0 = @i
        parse_type(false)
        @arg0[depth] = @s[t0...@i] if idx == 0
      end
      idx += 1
    end
  end

  # A (possibly nested) name. FN: the function's own name, whose last component is not a type, so it is not on the list.
  def self.parse_name(fn)
    c = pk
    @fname = @fclass = nil if fn
    if c == 'N'
      @i += 1
      @i += 1 while pk && 'rVK'.include?(pk)
      @i += 1 if pk && 'RO'.include?(pk)
      first = true
      std = false
      gnu = false
      via_back = false
      loop do
        c = pk
        deny unless c
        if c == 'E'
          @i += 1
          return
        elsif c == 'I'
          deny if first
          deny if parse_args(fn) && !(fn && pk == 'E')
        elsif c == 'S'
          k = read_subst
          deny unless k
          std = true
          via_back = true if k == :back && first
        elsif c =~ /[1-9]/
          id = read_id
          if !std
            deny unless first && id == '__gnu_cxx'
            std = true
            gnu = true
            @saw_gnu = true
          else
            nxt = pk
            sawv = false
            if nxt == 'I'
              sawv = parse_args_of(id, fn)
              nxt = pk
            end
            deny if sawv && !(fn && nxt == 'E')
            # Inside __gnu_cxx only the identifiers the library defines there (a program class in that namespace is not library code).
            deny unless (fn && nxt == 'E') || ((gnu || (via_back && @saw_gnu)) ? GNU_OK[id] : TYPE_OK_SET[id])
            if fn
              if nxt == 'E'
                @fname = id
              else
                @fclass = id
              end
            end
          end
        elsif (c == 'C' || c == 'D') && pk(1) && pk(1) =~ /[0-5]/
          deny unless std
          @fname = 'ctor/dtor' if fn
          @i += 2
        elsif OPS.include?(@s[@i, 2])
          deny unless std
          @fname = @s[@i, 2] if fn
          @i += 2
        else
          deny
        end
        first = false
      end
    elsif c == 'S'
      k = read_subst
      deny unless k
      @nonscalar = true if @owners.length > 0 && OWNER_SET[@owners.last] && (k == :back || (k == :abbr && @s[@i - 1] != 'a'))
      if k == :std
        if pk =~ /[1-9]/
          id = read_id
          deny unless fn || TYPE_OK_SET[id]
          @fname = id if fn
          if pk == 'I'
            parse_args_of(id)
            return
          end
        elsif OPS.include?(@s[@i, 2])
          @fname = @s[@i, 2] if fn
          @i += 2
        else
          deny
        end
      end
      parse_args_of(k == :abbr && @s[@i - 1] == 'a' ? 'allocator' : 'vector') if pk == 'I'
    else
      deny
    end
  end

  def self.parse_type(top)
    ptr = false
    while pk && 'rVKPRO'.include?(pk)
      ptr = true if 'PRO'.include?(pk)
      @i += 1
    end
    c = pk
    deny unless c
    if BUILTIN.include?(c)
      @i += 1
    elsif c == 'v'
      deny if !top || ptr
      @i += 1
    elsif c == 'T'
      parse_template_param
      parse_args if pk == 'I'
    elsif c == 'D'
      deny unless pk(1) == 'p'
      @i += 2
      parse_type(false)
    elsif c == 'S' || c == 'N'
      parse_name(false)
    else
      deny
    end
  end

  # Whether every type that a library instantiation spells is plain: a builtin scalar (not void as an argument or pointee), a standard
  # container, string, pair, tuple, unique_ptr<T, default_delete<T>>, iterator or functor on TYPE_OK of plain types, and nothing else. The
  # identifiers are judged by where they live (the std or __gnu_cxx nesting prefix), never by their bare spelling, so a program's class
  # named like a library one is refused; function types, shared_ptr, weak_ptr, function, optional, variant, any, bind and every name
  # that is not on the list are refused, and so is a name that does not parse. A back-reference (S_, S0_) names what was spelled earlier
  # in the same name, which was checked there.
  def self.plain_name?(name)
    @s = name
    @i = 0
    @ids = []
    @owners = []
    @arg0 = {}
    @saw_gnu = false
    @bad_functor = false
    @nonscalar = false
    @fname = @fclass = nil
    deny unless name.start_with?('_Z')
    @i = 2
    parse_name(true)
    parse_type(true) while @i < @s.length
    return false if @bad_functor
    nonalloc?
  rescue NameDeny
    false
  end

  # The function itself neither allocates nor frees: a listed member or algorithm, an operator that only reads or moves an iterator, or a
  # member of an iterator or functor class.
  def self.nonalloc?
    c = @fclass
    f = @fname
    return true if c && ITER_CLASSES[c]
    return true if c && FUNCTOR_CLASSES[c] && (f == 'cl' || f == 'ctor/dtor' || CMP_OPS[f])
    return true if c && ARITH_CLASSES[c] && (f == 'cl' || f == 'ctor/dtor') && scalar_only?(f) # plus<string> returns a new string
    return false if f.nil?
    return true if CMP_OPS[f]
    if c.nil?
      return true if READER_ALGOS[f]
      return MUTATOR_ALGOS[f] && scalar_only?(f) ? true : false
    end
    return true if f == 'ix' && SEQ_CLASSES[c]
    return true if (f == 'de' || f == 'pt') && c == 'unique_ptr'
    ACCESS_ANY[f] ? true : false
  end

  # Every type that the name spells besides the function's own is a scalar, or a vector, array, pair or iterator of scalars (one vector at most:
  # a vector of vectors copies by allocating).
  def self.scalar_only?(fname)
    ids = @ids.reject { |t| t == fname }
    !@nonscalar && ids.all? { |t| SCALAR_OK[t] }
  end

  # Whether every identifier of a std::function instantiation (its handler, manager or constructor, after the closure types were cut out)
  # is a library one: no functor class of the program.
  def self.function_ids_ok?(rest)
    tokens(rest).all? { |t| TYPE_OK_SET[t] || HANDLER_OK[t] || (@functor_ok && @functor_ok[t]) || t.start_with?('_M_') || t.start_with?('_S_') }
  end

  # [deny, [call operators and pseudo functions the call reaches]] for a call of a function the module has no body of (or a library one).
  def self.library(n, args = nil)
    return [true, []] if name_frees?(n)
    unless n.start_with?('_Z')
      # A C function: only the callback-free ones (no stdio on a FILE that may be a fopencookie stream, no signal, atexit, qsort, longjmp).
      return [!C_OK[n], []]
    end
    return [true, []] if n =~ /\A_Zn[wa]/ # operator new: the program may replace it
    # The casts run no code. The three-argument std::move(first, last, out) is an algorithm (it move-assigns elements): only the cast signature matches.
    return [false, []] if (n =~ /\A_ZSt4moveI.*EONSt16remove_reference/ && n !~ /ET0_T_/) || n =~ /\A_ZSt7forwardI.*EOT_R/ || n =~ /\A_ZSt9addressofI.*EPT_R/
    deps = []
    used = []
    s = n
    @closure_names.each do |c, ops|
      t = c[2..]
      next unless s.include?(t)
      s = s.gsub(t, '')
      deps.concat(ops)
      used << c
    end
    ((args ? closures_in(args) : []) + (@lib_closures[n] || [])).uniq.each do |c|
      deps.concat(@closure_names[c] || [])
      used << c
    end
    if s.include?('Ul')
      # A closure type written with substitutions that differ from its own name: it is the closure of an argument (closures_in), and its
      # text is cut out (Z <encoding> E Ul <parameters> E [number] _).
      bad = false
      cut = s.gsub(/(?<=[IE])Z[A-Za-z0-9_]*?Ul[A-Za-z0-9_]*?E[0-9]*_/) do |m|
        bad = true if m[1..].include?('Z') || m.scan('Ul').length != 1 # a local class or a nested closure inside the cut
        ''
      end
      return [true, deps] if bad || cut.include?('Ul') || deps.empty?
      s = cut
    end
    if s =~ /\A_ZNK?St8functionI|\A_ZNSt14_Function_base|\A_ZNSt17_Function_handler/
      if s =~ /\A_ZNSt8functionI.*EC[12]/ && function_ids_ok?(s) # a new std::function
        deps << '<stdfn-ctor>'
        return [false, deps]
      end
      return [false, deps] if s =~ /\A_ZNKSt8functionI.*EcvbEv\z/ # operator bool
      # A call, copy, assignment or destructor of a std::function: its callable may be one that this module never sees (set in another unit), so it is
      # may-free here; a frame that makes the std::function itself from a visible closure is judged by LocalLifetime#stdfn_frame_guard.
      return [true, deps]
    end
    # The library copies the closure and calls it with elements by value: a closure that holds a non-scalar (a string capture) or takes or
    # returns one by value allocates in the library, where the program may have replaced operator new.
    return [true, deps] unless used.uniq.all? { |c| @closure_plain[c] }
    # A parameter that is a reference to a class is the call's own element type, spelled as a pointee in the name (the iterator), not a type the
    # element converts to.
    return [true, deps] unless used.uniq.all? { |c| (@closure_refs[c] || []).all? { |t| s.include?('P' + t) || s.include?('PK' + t) } }
    # A closure with two class parameters (a two-range algorithm's comparison) is accepted only when both are the same class and the call spells at most one
    # iterator type: otherwise the second parameter may be matched by the first range's element while the second range converts.
    return [true, deps] unless used.uniq.all? { |c| r = @closure_refs[c] || []; r.length < 2 || (r.uniq.length == 1 && toplevel_arg_count(s) <= 1) }
    lib = s.start_with?('_ZSt') || s.start_with?('_ZNSt') || s.start_with?('_ZNKSt') || s.start_with?('_ZN9__gnu_cxx') || s.start_with?('_ZNK9__gnu_cxx')
    return [false, deps] if lib && plain_name?(s)
    [true, deps]
  end

  # The parameters of a closure type (its name `...Ul<parameters>E[n]_`) are scalars, pointers or references: a bare class type is a by-value
  # parameter that the caller copies (the IR shows only a pointer to the copy).
  def self.closure_params_plain?(c)
    r = closure_param_texts(c)
    !r.nil?
  end

  # The class types that a closure takes by reference (their mangled text), or nil when a parameter is a class by value. A reference to a class is
  # plain only when the library call spells the same class as its element (library()): when the types differ the wrapper builds a temporary, which
  # may allocate or run a converting constructor.
  def self.closure_param_texts(c)
    m = c.match(/Ul(.*)E[0-9]*_\z/)
    return nil unless m
    str = m[1]
    @pi = 0
    texts = []
    while @pi < str.length
      @pi += 1 while str[@pi] && 'KVr'.include?(str[@pi])
      if str[@pi] == 'R' || str[@pi] == 'O'
        @pi += 1
        @pi += 1 while str[@pi] && 'KVr'.include?(str[@pi])
        t0 = @pi
        return nil unless loose_type(str, true)
        texts << str[t0...@pi] unless @pi - t0 == 1 && (BUILTIN.include?(str[t0]) || str[t0] == 'v')
      else
        return nil unless loose_type(str, false)
      end
    end
    texts
  end

  # The number of top-level template arguments of a free library function's name (the closure types already cut out): 1 for a single-range algorithm
  # (sort(first, last, comp)), more for two ranges or a value type (equal, mismatch, lower_bound with a value), where a back-reference may hide that the iterator types
  # differ. A name that is not that shape counts as many.
  def self.toplevel_arg_count(s)
    m = s.match(/\A_ZSt([0-9]+)/)
    return 99 unless m
    i = m[0].length + m[1].to_i
    return 99 unless s[i] == 'I'
    str = s[(i + 1)..]
    @pi = 0
    n = 0
    while str[@pi] && str[@pi] != 'E'
      loose_type(str, true)
      n += 1
      return 99 if n > 8
    end
    n
  end

  # Skips one type of a parameter list; false when it is a class type by value.
  def self.loose_type(str, under)
    @pi += 1 while str[@pi] && 'KVr'.include?(str[@pi])
    c = str[@pi]
    return false unless c
    if 'PRO'.include?(c)
      @pi += 1
      return loose_type(str, true)
    elsif BUILTIN.include?(c) || c == 'v'
      @pi += 1
      return true
    end
    depth = 0
    start = @pi
    loop do
      c = str[@pi]
      return false unless c
      if c =~ /[1-9]/
        j = @pi
        j += 1 while str[j] =~ /[0-9]/
        @pi = j + str[@pi...j].to_i
      elsif c == 'S' && str[@pi + 1] == 't'
        @pi += 2
      elsif c == 'S'
        j = @pi + 1
        j += 1 while str[j] && str[j] =~ /[0-9A-Z]/
        @pi = j + 1
      elsif c == 'N' || c == 'I'
        depth += 1
        @pi += 1
      elsif c == 'E'
        depth -= 1
        @pi += 1
      else
        @pi += 1
      end
      break if depth <= 0 && !(str[@pi] == 'I')
    end
    under
  end

  def self.closures_in(x, out = [])
    return out unless x.is_a?(Array)
    out << x[1].to_s if x[0] == 'struct' && x[1].is_a?(IRStr) && @closure_names.key?(x[1].to_s)
    x.each { |y| closures_in(y, out) }
    out
  end

  def self.walk(x, calls)
    return unless x.is_a?(Array)
    if x[0] == 'call'
      if x.length >= 3 && x[2].is_a?(IRSym) && x[2].sig == '&'
        calls << [x[2].name, closures_in(x.drop(3))]
      elsif x.length >= 3
        calls << :indirect
      end
    elsif x[0] == 'call-borrow' && x.length >= 5 && x[4].is_a?(IRSym)
      calls << [x[4].name, closures_in(x.drop(5))]
    end
    x.each { |y| walk(y, calls) }
  end

  def self.build(forms, system_names)
    @may = {}
    @known = {}
    @closure_names = {}
    @lib_closures = {}
    @closure_plain = {}
    @closure_refs = {}
    @weak_attr = {}
    @closure_layout = {}
    forms.each { |f| @closure_layout[f[1][1].to_s] = [f[2].to_i, f[3].to_i] if f.is_a?(Array) && f[0] == 'borrow-layout' && f[1].is_a?(Array) && f[1][1].is_a?(IRStr) && f[2].is_a?(String) && f[3].is_a?(String) }
    fn_forms = {}
    CLOSURE_OPS.each { |c, ops| @closure_names[c] = ops }
    graph = {}
    handler_closures = []
    handler_unknown = false
    functors = []
    forms.each do |f|
      next unless f.is_a?(Array) && f[0] == 'function' && f[1].is_a?(IRStr)
      n = bname(f[1])
      if system_names[n]
        @lib_closures[n] = closures_in(f.drop(2).select { |y| y.is_a?(Array) && y[0] == 'params' })
        if n =~ /_Function_handler|_Base_manager/ && n !~ /_Function_handlerIvvE/
          found = @closure_names.keys.select { |c| n.include?(c[2..]) }
          handler_closures.concat(found)
          rest = found.empty? ? n : n.gsub(/#{found.map { |c| Regexp.escape(c[2..]) }.join('|')}/, '')
          handler_unknown = true if rest.include?('Ul') || rest =~ /PF|_Bind|Mem_fn|MF|MK/
          # A functor class of the program: its call operators and destructors are the callable's.
          tokens(rest).each do |t|
            next if TYPE_OK_SET[t] || HANDLER_OK[t] || t.start_with?('_M_') || t.start_with?('_S_')
            functors << t
          end
        end
      else
        fn_forms[n] = f
        @known[n] = true
        # An explicit __attribute__((weak)) definition (the marker (weak attr); a COMDAT of an inline or template function is (weak)) is replaced at link time by
        # a strong definition of another unit, which may free the object: it is may-free whatever its body says.
        @weak_attr[n] = true if f.any? { |y| y.is_a?(Array) && y.length == 2 && y[0] == 'weak' && y[1] == 'attr' }
        calls = []
        walk(f, calls)
        graph[n] = calls.uniq
      end
    end
    handler_closures.uniq!
    @closure_names.each do |c, ops|
      fields = SYSTEM_FIELD_OFFSETS[c] || []
      ok = fields.all? { |_o, ty| (ty.is_a?(String) && BorrowLayouts::PRIMITIVES.key?(ty)) || bh(ty) == 'ptr' }
      ops.each do |o|
        f = fn_forms[o]
        ok = false unless f && f[2].is_a?(Array) && f[2][0] == 'ret' && f[3].is_a?(Array) && f[3][0] == 'params'
        next unless ok
        t = f[2][1]
        ok = false unless t == 'void' || (t.is_a?(String) && BorrowLayouts::PRIMITIVES.key?(t)) || bh(t) == 'ptr'
        ok = false if f[3].any? { |pa| pa.is_a?(Array) && pa[0] == 'sret' }
      end
      texts = closure_param_texts(c)
      ok = false if texts.nil?
      @closure_plain[c] = ok
      @closure_refs[c] = texts || []
    end
    # The call operators and destructors of the functor classes that a std::function is made of (found by name in the module).
    functor_ops = []
    functor_drops = []
    functor_ctors = []
    @functor_ok = {}
    functors.uniq.each do |t|
      key = "#{t.length}#{t}"
      ops = @known.keys.select { |g| g.include?(key + 'clE') }
      handler_unknown = true if ops.empty?
      functor_ops.concat(ops)
      @functor_ok[t] = true unless ops.empty?
      functor_ctors.concat(@known.keys.select { |g| g.include?(key) && g =~ /C[1-5]E/ })
      functor_drops.concat(@known.keys.select { |g| g.include?(key) && g =~ /D[012]Ev\z/ })
    end
    graph['<stdfn-call>'] = handler_closures.flat_map { |c| @closure_names[c].map { |o| [o, []] } } + functor_ops.map { |o| [o, []] }
    graph['<stdfn-call>'] << :indirect if handler_unknown
    drops = []
    graph.each_key { |g| handler_closures.each { |c| drops << g if g.start_with?(c) && g =~ /D[012]Ev\z/ } }
    graph['<stdfn-drop>'] = (drops + functor_drops).map { |d| [d, []] }
    graph['<stdfn-drop>'] << :indirect if handler_unknown && false
    handler_closures.each { |c| functor_ctors.concat(@known.keys.select { |g| g.start_with?(c) && g =~ /C[1-5]E/ }) }
    graph['<stdfn-ctor>'] = functor_ctors.map { |o| [o, []] }
    @known['<stdfn-call>'] = @known['<stdfn-drop>'] = @known['<stdfn-ctor>'] = true
    callers = Hash.new { |h, k| h[k] = [] }
    work = []
    graph.each do |n, calls|
      hit = @weak_attr[n] ? true : false
      calls.each do |c|
        if c == :indirect
          hit = true
          next
        end
        name, closures = c
        closures.each { |cl| (@closure_names[cl] || []).each { |o| graph.key?(o) ? callers[o] << n : (hit = true) } }
        if graph.key?(name)
          callers[name] << n
          hit = true if name =~ /D0Ev\z/
        else
          deny, deps = library(name)
          hit = true if deny
          deps.each { |d| graph.key?(d) ? callers[d] << n : (hit = true) }
        end
      end
      if hit
        @may[n] = true
        work << n
      end
    end
    until work.empty?
      c = work.pop
      callers[c].each do |p|
        next if @may[p]
        @may[p] = true
        work << p
      end
    end
  end

  # Whether a call of N (with the argument forms ARGS) from a frame may free or destroy an object.
  # Whether the std::function constructor NAME stores its callable in the std::function's own buffer (libstdc++'s _Any_data: at most 16 bytes, alignment
  # at most 8, trivially copyable): otherwise it allocates with operator new (and the destructor deletes), which the program may have replaced. Every callable of
  # the name must be a plain closure of this module (a functor class of the program may have a copy constructor or destructor: refused).
  def self.stdfn_local_storage?(name)
    @asked = true
    s = name
    found = []
    @closure_names.each_key do |c|
      t = c[2..]
      next unless s.include?(t)
      s = s.gsub(t, '')
      found << c
    end
    return false if found.empty? || s.include?('Ul')
    return false unless tokens(s).all? { |t| TYPE_OK_SET[t] || HANDLER_OK[t] || t.start_with?('_M_') || t.start_with?('_S_') }
    # std::function<R(Args...)>::_M_invoke converts the arguments to the closure's parameter types, and the result to R, inside the library: a class in either
    # (a temporary string, a converting constructor, a destructor that runs after the call) is program code or an allocation the call graph never sees.
    return false unless stdfn_sig_plain?(name)
    found.all? do |c|
      lay = @closure_layout[c]
      @closure_plain[c] && lay && lay[0] <= 16 && lay[1] <= 8 && (@closure_refs[c] || []).empty?
    end
  end

  # The signature of the std::function named (the F...E of its template argument) has only scalar, pointer and builtin-reference types, result included.
  def self.stdfn_sig_plain?(name)
    i = name.index('St8functionIF')
    return false unless i
    str = name[(i + 'St8functionIF'.length)..]
    @pi = 0
    while str[@pi] && str[@pi] != 'E'
      @pi += 1 while str[@pi] && 'KVr'.include?(str[@pi])
      if str[@pi] == 'R' || str[@pi] == 'O'
        @pi += 1
        @pi += 1 while str[@pi] && 'KVr'.include?(str[@pi])
        t0 = @pi
        return false unless loose_type(str, true)
        return false unless @pi - t0 == 1 && (BUILTIN.include?(str[t0]) || str[t0] == 'v')
      else
        return false unless loose_type(str, false)
      end
    end
    !str[@pi].nil?
  end

  # Whether anything was asked of the call graph since the last call of this: an answer rests on the whole module, so what was
  # found with one is not kept for another (BorrowCache).
  def self.asked!
    was = @asked
    @asked = false
    was
  end

  # Whether the pseudo callee of the std::function calls (or destructors) the module makes may free.
  def self.pseudo_may?(n)
    @asked = true
    @may[n] || false
  end

  def self.call?(n, args = nil)
    @asked = true
    # A destructor of a program class run at the end of a scope, or on unwinding, may use the closure or this.
    return true if @known[n] && n =~ /D[12]Ev\z/ && !n.include?('Ul')
    return @may[n] || false if @known[n]
    deny, deps = library(n, args)
    deny || deps.any? { |d| @may[d] || !@known[d] }
  end
end

# The functions that move the elements of a container that an argument is, or has as a member, into another container: a pointer to an
# element stays good, and dies with the new owner. (`k = std::move(v)`, `v.swap(k)`, `std::vector<T> take() { return std::move(v); }`.)
# std::string is none of them, as a short one has its characters in itself, and neither is a container with a std::pmr allocator.
module TakesBuffer
  CONTAINERS = /\A_ZNSt(6vector|5deque|4list|3map|3set|8multimap|8multiset|13unordered_map|13unordered_set)I/.freeze
  NONE = {}.freeze
  MAX_REACHED = 3000
  # A std::optional of a container holds the one object it was given by its constructor, emplace or assignment, so it is the new
  # owner of what that took. (A container of containers moves its elements about, which their own elements do not feel.)
  HOLDERS = /\A_ZNSt8optionalI(St6vector|St5deque|NSt7__cxx114list|St3map|St3set|St8multimap|St8multiset|St13unordered_)\w*?E(C[12]I|7emplaceI|aSI)/.freeze

  def self.holder?(name)
    name.match?(HOLDERS)
  end

  # A std::vector of containers that a container is pushed into keeps the elements too, until it is cleared or ends; where it
  # grows it moves the containers and their elements stay. So it is followed only where the function does nothing with the
  # outer vector that hands out one of them (NEST_USES), so that none can have been moved out again.
  NEST_PUSH = /\A_ZNSt6vectorI(S_I|St5dequeI|NSt7__cxx114listI|St3mapI|St3setI)\w*?E9push_backEO/.freeze
  NEST_USES = /\A_ZNK?St6vectorI\w*?E(9push_backE|5clearEv|4sizeEv|5emptyEv|7reserveE|8capacityEv|C[12]Ev|D[12]Ev)/.freeze

  def self.build(forms)
    @bodies = {}
    @known = {}
    @calls = {}
    @settled = {}
    forms.each { |f| @bodies[f[1].to_s] = f if bh(f) == 'function' && f[1].is_a?(IRStr) }
  end

  def self.body?(name)
    @bodies.key?(name)
  end

  # 'take' (the move constructor), 'assign' (the move assignment), 'swap', or nil.
  def self.kind(name)
    return nil unless name.start_with?('_ZNSt', '_ZSt4swapI') && !name.include?('polymorphic_allocator')
    if name.start_with?('_ZSt4swapI')
      return name.match?(/EvRSt(6vector|5deque|4list|3map|3set|13unordered_map|13unordered_set)I/) ? 'swap' : nil
    end
    return nil unless name.match?(CONTAINERS)
    return 'swap' if name.include?('E4swapERS')
    return 'assign' if name.include?('EaSEOS')
    name.match?(/EC[12]EOS[0-9A-Z]*_\z/) ? 'take' : nil
  end

  # The type of the container that is argument I of the member NAME, nil where the module has no body of it.
  def self.object_type(name, i)
    param = @bodies && @bodies[name] && @bodies[name][3][i + 1]
    ty = param && bh(param) == 'param' ? unconst(param[3]) : nil
    bh(ty) == 'ptr' && bh(unconst(ty[1])) == 'struct' ? unconst(ty[1]) : nil
  end

  # The arguments of NAME, by position, whose containers' elements it may give away: {INDEX => true}.
  def self.of(name)
    return @known[name] if @known.key?(name)
    k = kind(name)
    return @known[name] = k == 'swap' ? { 0 => true, 1 => true } : { 1 => true } if k
    return @known[name] = NONE unless @bodies && @bodies.key?(name)
    reached = { name => true }
    work = [name]
    until work.empty?
      calls(work.pop).each do |callee, _args|
        next if reached[callee] || @known.key?(callee)
        if (k = kind(callee))
          @known[callee] = k == 'swap' ? { 0 => true, 1 => true } : { 1 => true }
        elsif @bodies.key?(callee)
          reached[callee] = true
          work << callee
        end
      end
      return @known[name] = NONE if reached.length > MAX_REACHED
    end
    found = {}
    reached.each_key { |n| found[n] = {} }
    changed = true
    while changed
      changed = false
      reached.each_key do |n|
        # (a container that gets a longer array moves its elements' members, but a pointer to the elements themselves is dead)
        own = n.match?(CONTAINERS)
        calls(n).each do |callee, args|
          (@known[callee] || found[callee] || NONE).each_key do |i|
            (args[i] || []).each do |p|
              next if found[n][p] || (own && p == 0)
              found[n][p] = true
              changed = true
            end
          end
        end
      end
    end
    found.each { |n, at| @known[n] = at }
    @known[name]
  end

  # What `of` gives for NAME whatever it was asked before, as a text ('' for nothing), for BorrowCache: the answer is a fact of the
  # bodies that NAME reaches, which no summary states. nil where NAME reaches more than MAX_REACHED bodies: there `of` gives up or
  # not by what it already knows, so its answer is not one of the module alone. (Kept apart from @known, which this must not fill:
  # that would change where `of` gives up.)
  def self.settled(name)
    @settled ||= {}
    return @settled[name] if @settled.key?(name)
    k = kind(name)
    return @settled[name] = k == 'swap' ? '0,1' : '1' if k
    return @settled[name] = '' unless @bodies && @bodies.key?(name)
    reached = { name => true }
    work = [name]
    until work.empty?
      calls(work.pop).each do |callee, _args|
        next if reached[callee] || kind(callee) || !@bodies.key?(callee)
        if @settled.key?(callee)
          return @settled[name] = nil if @settled[callee].nil?
          next
        end
        reached[callee] = true
        work << callee
      end
      return @settled[name] = nil if reached.length > MAX_REACHED
    end
    at = lambda do |n|
      k = kind(n)
      s = k ? (k == 'swap' ? '0,1' : '1') : @settled[n]
      s ? s.split(',').map { |i| i.to_i } : []
    end
    found = {}
    reached.each_key { |n| found[n] = {} }
    changed = true
    while changed
      changed = false
      reached.each_key do |n|
        own = n.match?(CONTAINERS)
        calls(n).each do |callee, args|
          (found[callee] ? found[callee].keys : at.call(callee)).each do |i|
            (args[i] || []).each do |p|
              next if found[n][p] || (own && p == 0)
              found[n][p] = true
              changed = true
            end
          end
        end
      end
    end
    found.each { |n, f| @settled[n] = f.keys.sort.join(',') }
    @settled[name]
  end

  # The calls in the body of NAME, [callee, for each argument the parameters that it may be reached from].
  def self.calls(name)
    @calls[name] ||= begin
      f = @bodies[name]
      params = {}
      f[3].drop(1).each_with_index { |p, i| params[p[1]] = i }
      defs = {}
      stores = {}
      found = []
      work = [f.drop(4)]
      until work.empty?
        x = work.pop
        case x[0]
        when 'let', 'set' then (defs[x[1]] ||= []) << x[-1]
        when 'store' then (stores[x[2].name] ||= []) << x[3] if x[2].is_a?(IRSym) && x[2].sig == '$'
        when 'call' then found << x if x[2].is_a?(IRSym) && x[2].sig == '&'
        end
        x.each { |y| work << y if y.is_a?(Array) }
      end
      found.map do |x|
        args = x.drop(3).reject { |a| bh(a) == 'variadic' }
        [x[2].name, args.map { |a| from(%w[sret byval].include?(bh(a)) ? a[2] : a, params, defs, stores, {}) }]
      end
    end
  end

  # The parameters that the pointer E may come from, or be loaded through.
  def self.from(e, params, defs, stores, seen)
    out = []
    work = [e]
    until work.empty?
      e = work.pop
      if e.is_a?(String)
        next if !e.start_with?('%') || seen[e]
        seen[e] = true
        out << params[e] if params[e]
        work.concat(defs[e] || [])
      elsif e.is_a?(Array)
        case e[0]
        when 'load'
          if e[2].is_a?(IRSym)
            next if e[2].sig != '$' || seen['$' + e[2].name]
            seen['$' + e[2].name] = true
            work.concat(stores[e[2].name] || [])
          else
            work << e[2]
          end
        when 'call' then work.concat(e.drop(3))
        when 'const', 'null' then nil
        else e.drop(1).each { |y| work << y if y.is_a?(String) || y.is_a?(Array) }
        end
      end
    end
    out.uniq
  end
end

# The parameters of a function of the program whose containers it may give a new array, or clear: it calls a member of
# LocalLifetime::MOVES_ELEMENTS on one, itself or in what it calls (`void grow(std::vector<int> &v) { v.push_back(0); }`). A pointer to
# an element that the caller holds is dead after the call, as after the member itself (LocalLifetime#moves_elements?, --lenient-init).
# The bodies of the standard containers are not read: their members are judged by name, as in the caller.
module ElementMoves
  NONE = {}.freeze
  LEAF = /\A_ZNK?(St6vectorI|St7__cxx1112basic_stringI|Ss)/.freeze

  def self.build
    @known = {}
  end

  # {INDEX => true}, or nil where NAME reaches more bodies than TakesBuffer::MAX_REACHED (no answer: the caller is not told, and
  # nothing of it is kept by BorrowCache).
  def self.of(name)
    return @known[name] if @known.key?(name)
    return @known[name] = NONE unless TakesBuffer.body?(name) && !name.match?(LEAF)
    reached = { name => true }
    work = [name]
    until work.empty?
      TakesBuffer.calls(work.pop).each do |callee, _args|
        next if reached[callee] || !TakesBuffer.body?(callee) || callee.match?(LEAF)
        if @known.key?(callee)
          return @known[name] = nil if @known[callee].nil?
          next
        end
        reached[callee] = true
        work << callee
      end
      return @known[name] = nil if reached.length > TakesBuffer::MAX_REACHED
    end
    found = {}
    reached.each_key { |n| found[n] = {} }
    changed = true
    while changed
      changed = false
      reached.each_key do |n|
        calls = TakesBuffer.calls(n)
        # (a function that calls reserve or pop_back may push without a move, as in LocalLifetime#moves_elements?)
        room = calls.count { |callee, _args| callee.match?(LocalLifetime::KEEPS_ROOM) }
        calls.each do |callee, args|
          at = found[callee] || @known[callee]
          if !at && callee.match?(LocalLifetime::MOVES_ELEMENTS)
            at = { 0 => true } if room == 0 || (room == 1 && callee.include?('7reserve'))
          end
          (at || NONE).each_key do |i|
            (args[i] || []).each do |p|
              next if found[n][p]
              found[n][p] = true
              changed = true
            end
          end
        end
      end
    end
    found.each { |n, at| @known[n] = at }
    @known[name]
  end
end

# The keys of a function's states, each with the bucket that holds it (BorrowState). The entries of a slot of one kind (byte:SLOT:,
# pointer:SLOT:, strz:SLOT:, sval:SLOT:) are a bucket, as are the guard entries of a flag and all linger: entries (whose order is the
# order of the diagnostics about them). A flag: or drop: entry is a bucket too, as a join looks at the guard flags that
# differ. The rest (value:, loan:, ...) fill buckets of 16 as they are first named, so those that a stretch of code uses are
# together.
# The functions of the module that write nothing, so that a second call with the same arguments gives what the first gave
# (PathFacts). :value reads no memory but its own locals, :memory reads memory too and gives the same only until something is
# written. A body counts where every statement and expression of it is one of those listed here, its stores are to its own locals
# by name, and what it calls counts too. Anything else (a volatile access, a copy of an aggregate, a handler) does not.
module PureReads
  BLOCKS = %w[block then else loop body step likely unlikely].to_h { |k| [k, true] }.freeze
  SIMPLE = %w[decl scope-end nonnull label goto break continue unreachable return].to_h { |k| [k, true] }.freeze
  HEADS = %w[ret params static system weak eh-noexcept noreturn slot loc].to_h { |k| [k, true] }.freeze
  OPS = %w[const null bitcast offset index iconv eq ne lt.s lt.u le.s le.u gt.s gt.u ge.s ge.u wadd wsub wmul wneg cadd csub cmul
           cdiv crem cshl cshr and or xor not pdiff].to_h { |k| [k, true] }.freeze
  # The read-only members of the standard sequences, which by [res.on.data.races] write nothing; the elements' own code is not run.
  LIBRARY = /\A_ZNKSt(6vector|5array|5deque|7__cxx1112basic_string|17basic_string_view)I\w*E(E(4size|6length|5empty|8capacity|4data|5front|4back)Ev|E(ix|2at)E[mj])\z/.freeze

  def self.build(forms)
    @bodies = {}
    @kinds = {}
    forms.each { |f| @bodies[f[1].to_s] = f if bh(f) == 'function' && f[1].is_a?(IRStr) }
  end

  # :value, :memory or nil. A function that reaches itself is nil.
  def self.kind(name)
    return :memory if name.match?(LIBRARY)
    return nil unless @bodies
    return @kinds[name] if @kinds.key?(name)
    @kinds[name] = nil
    f = @bodies[name]
    @kinds[name] = f && body_kind(f)
  end

  def self.body_kind(f)
    seen = [:value]
    f.drop(2).all? { |x| x.is_a?(Array) && (HEADS.key?(bh(x)) || statement(x, seen)) } ? seen[0] : nil
  end

  def self.statement(x, seen)
    return true unless x.is_a?(Array) # (a label, or the register that is tested)
    head = bh(x)
    return true if SIMPLE.key?(head)
    return x.drop(1).all? { |y| statement(y, seen) } if head.nil? || BLOCKS.key?(head)
    case head
    when 'if' then x.drop(1).all? { |y| statement(y, seen) }
    when 'let', 'set' then expression(x[-1], seen)
    when 'eval' then expression(x[1], seen)
    when 'store' then x[2].is_a?(IRSym) && x[2].sig == '$' && expression(x[3], seen)
    else false
    end
  end

  def self.expression(e, seen)
    return true unless e.is_a?(Array)
    case bh(e)
    when 'load'
      seen[0] = :memory unless e[2].is_a?(IRSym) && e[2].sig == '$'
      true
    when 'call'
      callee = e[2].is_a?(IRSym) && e[2].sig == '&' ? kind(e[2].name) : nil
      seen[0] = :memory if callee == :memory
      !callee.nil?
    else
      OPS.key?(bh(e))
    end
  end
end

class BorrowKeys
  attr_reader :ids, :seen, :fresh

  SLOT_KINDS = %w[byte pointer strz sval].freeze
  POINTER_KINDS = %w[value pointer guard linger].freeze
  SINGLE_KINDS = %w[flag drop].freeze
  CHUNK = 16

  # SPLIT: see SlotKeys#names
  def initialize(split)
    @split = split
    @ids = {}     # key => bucket
    @names = {}   # bucket name => bucket
    @kinds = {}   # kind => [bucket ...]
    @chunks = {}  # kind => the keys counted so far
    @count = 0
    @seen = []    # bucket of pointer values => { value a state has held in it => true }, or true before the first; false for one of loan: entries
    @guards = {}  # the buckets of guard entries
    @fresh = []   # [bucket, value] of those not yet asked for (LocalLifetime#buckets_holding)
  end

  CHUNK_NAMES = {}

  def add(key)
    known = @split[key]
    return @ids[key] = @names[known[0]] || bucket(known[0], known[1]) if known
    c1 = key.index(':')
    raise "state key #{key}" unless c1
    kind = key[0...c1]
    if SLOT_KINDS.include?(kind)
      name = key[0..key.index(':', c1 + 1)]
      @split[key] = [name, kind]
    elsif kind == 'guard0' || kind == 'guard1'
      # "guardV:FLAG" or "guardV:FLAG:OBJ"; FLAG may start with "succ:" (contains a colon).
      start = key[7, 5] == 'succ:' ? 12 : 7
      c2 = key.index(':', start)
      kind = 'guard'
      name = 'guard:' + (c2 ? key[7...c2] : key[7..-1])
    elsif kind == 'linger'
      name = 'linger:'
    else
      n = @chunks[kind] || 0
      @chunks[kind] = n + (SINGLE_KINDS.include?(kind) ? CHUNK : 1)
      number = n / CHUNK
      name = (CHUNK_NAMES[kind] ||= [])[number] ||= (kind + '/' + number.to_s).freeze
    end
    @ids[key] = bucket(name, kind)
  end

  # The bucket named NAME: "pointer:SLOT:" holds the keys with that prefix, "guard:FLAG" those of a flag.
  def bucket(name, kind = nil)
    id = @names[name]
    return id if id
    id = @count
    @count += 1
    @names[name] = id
    kind ||= name[0...name.index(':')]
    (@kinds[kind] ||= []) << id
    @guards[id] = true if kind == 'guard'
    @seen[id] = kind == 'loan' ? false : POINTER_KINDS.include?(kind) ? true : nil
    id
  end

  # Records that a state holds VALUES in the bucket ID.
  def note(id, values)
    seen = @seen[id]
    return unless seen
    seen = @seen[id] = {} if seen.equal?(true)
    values.each do |v|
      next if seen[v]
      seen[v] = true
      @fresh << [id, v]
    end
  end

  def guard?(id)
    @guards[id]
  end

  def of_kind(kind)
    @kinds[kind] || []
  end
end

# A state of the analysis: a map from keys ("byte:3:0", "loan:l1") to lists of values, kept in buckets (BorrowKeys) that copies
# share until one of them writes to one. The buckets are in pages of 64, and the pages in books of 64, shared the same way: a state
# of its own costs a list of its books, whatever the size of the function (one of 100,000 slots has some 400,000 buckets, and a
# state at each of its thousands of blocks). What two states have in common is found by comparing books, pages and buckets for identity, so neither a statement nor a join costs the size of the whole state.
class BorrowState
  attr_reader :books, :touched

  def initialize(keys, books = [], loans_set = [])
    @keys = keys
    @ids = keys.ids
    @seen = keys.seen
    @books = books
    @own = {}      # bucket => its hash, for those no other state shares
    @own_pages = {} # page number => the page, likewise
    @own_books = {}
    @touched = nil # the buckets written since mark
    @loans_set = loans_set # the loan: entries changed since the last expire_dead_loans
  end

  def dup
    share
    BorrowState.new(@keys, @books.dup, @loans_set.empty? ? [] : @loans_set.dup)
  end

  # From here on a write makes a copy of a bucket: others may hold those of now.
  def share
    return if @own_pages.empty? # (put_bucket may leave a page of its own with no bucket of its own)
    @own = {}
    @own_pages = {}
    @own_books = {}
  end

  def take_loans_set
    set = @loans_set
    @loans_set = [] unless set.empty?
    set
  end

  # Starts a record of the buckets written, as TOUCHED. Called just after a dup, which leaves no bucket its own.
  def mark
    @touched = {}
  end

  # The entries of the bucket ID, or nil.
  def bucket(id)
    book = @books[id >> 12]
    page = book ? book[(id >> 6) & 63] : nil
    page ? page[id & 63] : nil
  end

  def [](key)
    id = @ids[key] || @keys.add(key)
    book = @books[id >> 12]
    page = book ? book[(id >> 6) & 63] : nil
    b = page ? page[id & 63] : nil
    b ? b[key] : nil
  end

  def []=(key, values)
    id = @ids[key] || @keys.add(key)
    b = @own[id]
    unless b
      b = bucket(id)
      return values if b && b[key] == values # still the shared bucket
      b = own(id)
    end
    seen = @seen[id]
    if seen
      @keys.note(id, values)
    elsif seen == false
      @loans_set << key
    end
    b[key] = values
  end

  # The bucket ID, not shared from here on.
  def own(id)
    b = @own[id]
    return b if b
    page = own_page(id >> 6)
    b = page[id & 63]
    b = b ? b.dup : {}
    page[id & 63] = b
    @own[id] = b
    @touched[id] = true if @touched
    b
  end

  # The page PG, not shared from here on.
  def own_page(pg)
    page = @own_pages[pg]
    return page if page
    bk = pg >> 6
    book = @books[bk]
    unless @own_books[bk]
      book = book ? book.dup : []
      @books[bk] = book
      @own_books[bk] = true
    end
    page = book[pg & 63]
    page = page ? page.dup : []
    book[pg & 63] = page
    @own_pages[pg] = page
  end

  def key?(key)
    b = bucket(@ids[key] || @keys.add(key))
    b ? b.key?(key) : false
  end

  def delete(key)
    id = @ids[key] || @keys.add(key)
    b = bucket(id)
    return nil unless b && b.key?(key)
    own(id).delete(key)
  end

  # The entries of the bucket that KEY is in, only to read, or nil.
  def entries(key)
    bucket(@ids[key] || @keys.add(key))
  end

  # The entries whose keys start with PREFIX, "KIND:SLOT:".
  def each_in(prefix, &block)
    b = bucket(@keys.bucket(prefix))
    b.each(&block) if b
  end

  NO_KEYS = [].freeze

  def keys_in(prefix)
    b = bucket(@keys.bucket(prefix))
    b ? b.keys : NO_KEYS
  end

  # Those of a kind: "pointer", "value".
  def each_of(kind, &block)
    @keys.of_kind(kind).each do |id|
      b = bucket(id)
      b.each(&block) if b
    end
  end

  def keys_of(kind)
    out = []
    @keys.of_kind(kind).each do |id|
      b = bucket(id)
      out.concat(b.keys) if b
    end
    out
  end

  def drop_bucket(name)
    id = @keys.bucket(name)
    b = bucket(id)
    own(id).clear if b && !b.empty?
  end

  # Gives the state the bucket ENTRIES as its ID, shared.
  def put_bucket(id, entries)
    own_page(id >> 6)[id & 63] = entries
    @own.delete(id)
    @touched[id] = true if @touched
    entries.each_key { |k| @loans_set << k } if @seen[id] == false
  end

  # Gives the bucket of KEY the ENTRIES, which no one changes from now on.
  def set_bucket(key, entries)
    id = @ids[key] || @keys.add(key)
    mine = bucket(id)
    # (two frozen ones are records of a slot, which SlotKeys keeps once each: no need to compare them)
    put_bucket(id, entries) unless mine.equal?(entries) || (!(mine.frozen? && entries.frozen?) && mine == entries)
  end

  # Gives the bucket NAME the ENTRIES. If those are what the state OTHER holds there, it shares OTHER's bucket.
  def replace_bucket(name, entries, other)
    id = @keys.bucket(name)
    theirs = other.bucket(id)
    theirs = nil if theirs && theirs.empty?
    mine = bucket(id)
    if theirs && entries == theirs
      return if mine.equal?(theirs)
      put_bucket(id, theirs)
    elsif (mine || LocalLifetime::NOTHING_AT) != entries
      own(id).clear
      entries.each { |k, v| self[k] = v }
    end
  end

  # The buckets that this state and OTHER may hold different entries in.
  def differing(other)
    out = []
    each_unlike(@books, other.books) do |a, b, bk|
      each_unlike(a || NO_BUCKETS, b || NO_BUCKETS) do |c, d, pg|
        c ||= NO_BUCKETS
        d ||= NO_BUCKETS
        base = (bk << 12) + (pg << 6)
        m = c.length > d.length ? c.length : d.length
        i = 0
        while i < m
          out << base + i unless c[i].equal?(d[i])
          i += 1
        end
      end
    end
    out
  end

  # Yields the items of A and B that are not one object, with their place.
  def each_unlike(a, b)
    n = a.length > b.length ? a.length : b.length
    i = 0
    while i < n
      x = a[i]
      y = b[i]
      yield x, y, i unless x.equal?(y)
      i += 1
    end
  end

  NO_BUCKETS = [].freeze

  def same?(other)
    return true if equal?(other)
    differing(other).all? do |id|
      a = bucket(id)
      b = other.bucket(id)
      if a.nil? || a.empty?
        b.nil? || b.empty?
      else
        !b.nil? && a == b
      end
    end
  end
end

# The state keys of a function's slots, by the number of the slot, and the records of their bytes. They say nothing of a summary, so all
# the candidates that are tried on a function share them (LAST_FACTS): making them for each was a sixth of the time.
class SlotKeys
  # a key => [the name of its bucket, its kind] (BorrowKeys#add)
  attr_reader :names

  # The strings of the byte and pointer keys and of the pointer prefixes, by slot: they depend on nothing but the numbers in them,
  # so every function's table shares one set.
  BYTES = []
  POINTERS = []
  PREFIXES = []

  def pointer_prefix(slot)
    PREFIXES[slot] ||= "pointer:#{slot}:".freeze
  end

  def initialize
    @bytes = BYTES
    @pointers = POINTERS
    @initialized = []
    @uninitialized = []
    @dead = []
    @storage = {'initialized' => @initialized, 'uninitialized' => @uninitialized, 'dead' => @dead}
    @names = {}
  end

  INITIALIZED = ['initialized'].freeze
  UNINITIALIZED = ['uninitialized'].freeze
  DEAD = ['dead'].freeze

  def byte(slot, off)
    return "byte:#{slot}:#{off}" if off < 0 || off >= MAX_SLOT
    (@bytes[slot] ||= [])[off] ||= "byte:#{slot}:#{off}".freeze
  end

  def pointer(slot, off, width)
    (@pointers[slot] ||= {})[(off << 16) | width] ||= "pointer:#{slot}:#{off}:#{width}".freeze
  end

  # The bytes of a slot of SIZE bytes that all have the state STATUS. A state copies it before it changes a byte (BorrowState#own).
  def storage(status, slot, size)
    list = @storage[status] ||= []
    r = list[slot]
    return r if r && r.length == size
    # (a table takes the shared record the first time it is asked for a slot's only: one it makes anew stays an object of its own)
    shared = r.nil? && size <= MAX_SLOT ? ((STORAGE[status] ||= [])[slot] ||= {}) : nil
    kept = shared && shared[size]
    return list[slot] = kept if kept
    value = LocalLifetime::STORAGE_STATUS[status]
    r = {}
    size.times { |i| r[byte(slot, i)] = value }
    r.freeze
    shared[size] = r if shared
    list[slot] = r
  end

  # The records that storage makes, by status, slot and size: they depend on nothing but those (their keys are BYTES', their value
  # the status's one list), and making them for each function was 2% of the time.
  STORAGE = {}

  # The state of all the bytes of the slot, where their record ENTRIES is one that storage gave, or nil.
  def whole(slot, entries)
    return INITIALIZED if entries.equal?(@initialized[slot])
    return UNINITIALIZED if entries.equal?(@uninitialized[slot])
    entries.equal?(@dead[slot]) ? DEAD : nil
  end

  # The bytes of a slot of SIZE bytes, REQUIRED initialized and the others not.
  def partial(slot, size, required)
    list = @partial ||= []
    kept = list[slot]
    return kept[1] if kept && kept[1].length == size && kept[0] == required
    r = storage('uninitialized', slot, size).dup
    required.each { |i| r[byte(slot, i)] = LocalLifetime::STORAGE_STATUS['initialized'] }
    list[slot] = [required, r.freeze]
    r
  end

  # The records and the changes of them that are kept for a slot, and those of one change.
  RECORDS = 12
  CHANGES = 8

  # The kept record that is equal to ENTRIES, a record of the slot of SIZE bytes, which is a copy of it if there was none.
  def record(slot, size, entries)
    return entries if entries.frozen?
    list = (@records ||= [])[slot] ||= %w[initialized uninitialized dead].map { |s| storage(s, slot, size) }
    list.each { |r| return r if r == entries }
    list.delete_at(3) if list.length >= RECORDS
    kept = entries.dup.freeze
    list << kept
    kept
  end

  # What the change STEP for the bytes OFFS made of the record FROM the last time, or nil.
  def changed(slot, step, offs, from)
    kept = (@changes ||= [])[slot]
    list = kept && kept[step]
    return nil unless list
    list.each { |was, at, to| return to if was.equal?(from) && (at.equal?(offs) || at == offs) }
    nil
  end

  def keep_change(slot, step, offs, from, to)
    list = ((@changes ||= [])[slot] ||= {})[step] ||= []
    list.shift if list.length >= CHANGES
    list << [from, offs, to]
  end
end

class LocalLifetime
  attr_reader :errors, :vague
  # The last function looked at, its facts (text_facts) and its SlotKeys.
  LAST_FACTS = [nil, nil, nil, nil, nil]

  # The summaries of other functions may have changed: what was made with them is not of use any more.
  def self.forget_callees
    LAST_FACTS[2] = LAST_FACTS[4] = nil
  end

  # The facts of F (text_facts), when it is the last function looked at: they say what its text says and nothing else, so they may be
  # given back (recall_facts) when the function is looked at again after others, in place of reading its text again.
  def self.facts_of(f)
    LAST_FACTS[0].equal?(f) ? LAST_FACTS[1] : nil
  end

  # F is the last function looked at from now on, with FACTS that facts_of gave for it: all is as after text_facts.
  def self.recall_facts(f, facts)
    return if LAST_FACTS[0].equal?(f)
    LAST_FACTS[0] = f
    LAST_FACTS[1] = facts
    LAST_FACTS[2] = LAST_FACTS[4] = nil
    LAST_FACTS[3] = SlotKeys.new
  end
  # The callee without a contract that a call was refused for, or nil.
  attr_reader :no_contract
  # What the first statement that the check of this function took as opaque was (assume_statement), or nil.
  attr_reader :assumed
  # Set on the check of a function the gate reports (not a candidate summary's verification: a refusal there would end the search).
  attr_accessor :gate

  # A call argument that names the module's constant data directly (see BORROW_RODATA).
  def rodata?(x)
    x.is_a?(IRSym) && x.sig == '@' && BORROW_RODATA.key?(x.name)
  end

  # true when the body calls a callee that may throw (other than the function itself)
  attr_reader :throws, :returned

  # [argument index, offset] of the argument pointers the body returns, checked against its summary's sources
  attr_reader :returned_sources

  # The slots and argument regions whose bytes the body accessed (summary inference makes the others addr)
  attr_reader :touched
  # The held regions (see contract_regions) that the body reaches, and those it writes: summary inference keeps
  # only those, with the modes they need.
  attr_reader :probe
  attr_reader :left_outside
  # Whether the body returns external memory, and whether it returns any other pointer.
  attr_reader :ret_external, :ret_source
  # The argument whose reference member a store was refused for: only a constructor binds one, whose object is an init argument.
  attr_reader :bound_region

  # The argument regions that a copy took unset bytes out of (copy_memory).
  def uninit_copied
    @uninit_copied || {}
  end
  attr_reader :escapes, :loaded_at, :held_used, :held_written, :into_mismatch, :span_hint, :rebound, :into_used, :unset
  attr_reader :member_span_hint, :moved_unknown, :ext_kept, :ext_passed

  def initialize(f, infer_loan_ends = false, semantic_layouts = nil, call_effects = nil, abi_sizes = {}, probe = false)
    @probe = probe
    @infer_loan_ends = infer_loan_ends
    @fn_form = f
    @creating_loan = false
    @returned_sources = []
    @elem_demoted = {} # loan ID => true: a pointer of the element loan was moved past its element somewhere (elem_move)
    @elem_new = nil # the element descriptor of the element call being applied (see elem_disjoint?)
    @track_syms = false # the function has an element call with a dynamic index: integer values are tracked (sym_value)
    @tok_seen = {}
    @touched = {}
    @addr_regions = {}
    @layouts = semantic_layouts || BorrowLayouts.new([], BadIR, BorrowRefused)
    @call_effects = call_effects || BorrowCallEffects.new([], @layouts, BadIR, BorrowRefused)
    raise BadIR, 'function header' unless f.length >= 4 && bh(f[2]) == 'ret' && bh(f[3]) == 'params'
    @name = bname(f[1])
    @ret = f[2][1]
    @slots = {}
    @slot_info = {}
    @views = []
    @view_ids = {}
    @params = []
    @sret_region = nil # the region of the result's buffer (*%0), see cut_copy
    @nodes = []
    @labels = {}
    @errors = []
    @report = false
    @declared = {}
    @loans = {}
    @drops = {}
    @implicit_loans = {}
    @moved_to = {} # a call that moves a container's elements => {the argument that has them after it => the loan of that}
    @moved_count = 0
    @owned_src_loans = {} # implicit loans of an owned source: they grant the memory the container owns, not its header
    @nested_loans = {} # those of the containers a vector of containers was given, which only its clear() and end release
    @byval = {}
    @byval_regs = {} # the by-value parameters' registers, known before the scan (see cast_place)
    f[3].drop(1).each { |p| @byval_regs[p[1]] = '*' + p[1] if bh(p) == 'param' && p.length == 4 && p[1].is_a?(String) && bh(p[3]) == 'byval' }
    # What the text of the function says: the same for every candidate summary that is tried on it (text_facts).
    text_facts unless LAST_FACTS[0].equal?(f)
    facts = LAST_FACTS[1]
    @slot_keys = LAST_FACTS[3]
    @register_defs, @slot_stores, @slot_other, @slot_writers, @reg_mentions, @symbols, @register_types, @temps, @has_facts, @locs = facts
    @declared = facts[10].dup
    @label_scopes = facts[12]
    @deep_borrows = f.any? { |x| bh(x) == 'infer-intact' } # a Rust function, see deep_borrow
    @reborrow_holds = {}
    @reborrow_keeps = {} # ID => the loans that stay needed while a loan of it is, see make_reborrow_children
    @multi_reborrows = {} # ID => [kind, parents, offset, type, any], see reborrow_children
    facts[11].each do |x| # each borrow, call-borrow, call and reborrow, in the order of the text
      if bh(x) == 'borrow'
        raise BadIR, 'borrow form' unless x.length == 5 && bh(x[1]) == 'ptr' && x[2].is_a?(IRStr) && %w[shared exclusive two-phase].include?(x[3])
        id = bname(x[2])
        raise BadIR, "duplicate loan #{id}" if @loans.key?(id)
        place = direct_place(x[4])
        raise BorrowRefused, 'borrow requires a direct local place or constant field offset; use reborrow with an explicit parent' unless place
        @loans[id] = [place[0], x[3], nil, place[1], unconst(x[1][1]), unconst(x[1][1])]
      end
      if bh(x) == 'call-borrow'
        unless x.length >= 5 && bh(x[1]) == 'ptr' && x[2].is_a?(IRStr) &&
               x[4].is_a?(IRSym) && x[4].sig == '&'
          raise BadIR, 'call-borrow form'
        end
        summary = @call_effects.lookup(x[4].name)
        raise BorrowRefused, 'call-borrow requires a returned alias contract' unless summary && summary[:alias]
        raise BadIR, 'call return type disagrees with its effect contract' unless same_type?(x[1], summary[:result])
        raise BorrowRefused, 'call-borrow requires a returned alias with one source' unless summary[:alias].length == 1
        a = summary[:alias][0]
        raise BorrowRefused, 'call-borrow of an owned returned alias' if a[:owned]
        raise BorrowRefused, 'call-borrow of a loaded returned alias' if a[:loaded]
        raise BorrowRefused, 'call-borrow of a call with into effects' unless summary[:into].empty?
        source = x[5 + a[:arg]]
        raise BadIR, 'call arity disagrees with its effect contract' unless x.length - 5 == summary[:args].length
        id = bname(x[2])
        raise BadIR, "duplicate loan #{id}" if @loans.key?(id)
        if x[3] == 'root'
          place = direct_place(source)
          raise BorrowRefused, 'root returned aliases require a direct local place' unless place
          @loans[id] = [place[0], a[:kind], nil, place[1] + a[:offset], unconst(x[1][1]), unconst(x[1][1])]
        elsif bh(x[3]) == 'parent' && x[3].length == 2 && x[3][1].is_a?(IRStr)
          @loans[id] = [nil, a[:kind], bname(x[3][1]), expression_offset(source) + a[:offset], unconst(x[1][1]), unconst(x[1][1])]
        else
          raise BadIR, 'call-borrow parent form'
        end
      end
      # A plain call to a returned-alias contract whose source is a direct place
      # gets an implicit root loan for this call site, so lowered C++ needs no
      # call-borrow form. Its end must come from last-use inference. A summary with several sources gets one loan
      # per source that is such a place, named &CALLEE#N.K for the K-th source. The owned sources of into effects
      # (vector::begin()'s iterator) are sources too, after the result's; a loaded source takes no loan.
      if bh(x) == 'call' && x.length >= 3 && x[2].is_a?(IRSym) && x[2].sig == '&'
        summary = @call_effects.lookup(x[2].name)
        sources = []
        if summary && x.length - 3 == summary[:args].length
          # (It tells two elements of a container apart, which is no question for C++ code: loan_conflict.)
          @track_syms = true if !(@layouts.lenient_init && !@layouts.rust) && (summary[:alias] || []).any? { |a| a[:index] }
          (summary[:alias] || []).each_with_index { |a, j| sources << [j, a] } if bh(x[1]) == 'ptr'
          summary[:into].each_with_index { |t, k| sources << ['into' + k.to_s, t[:source]] }
          sources = sources.reject { |_j, a| a[:loaded] || a[:external] }
        end
        unless sources.empty?
          site = {}
          sources.each_with_index do |(j, a), n|
            # A void source has no bytes to borrow: the result is the argument pointer itself (placement new).
            next if summary[:args][a[:arg]][1] == 'void'
            place = cast_place(x[3 + a[:arg]])
            place ||= ref_place(x[3 + a[:arg]]) if a[:owned]
            next unless place
            id = '&' + x[2].name + '#' + (@implicit_loans.length + 1).to_s
            id += '.' + (n + 1).to_s if sources.length > 1
            raise BadIR, "duplicate loan #{id}" if @loans.key?(id)
            ty = a[:owned] ? unconst(summary[:args][a[:arg]][1]) : (a[:pointee] ? unconst(a[:pointee]) : unconst(x[1][1]))
            @loans[id] = [place[0], a[:kind], nil, place[1] + a[:offset], ty, ty]
            @owned_src_loans[id] = true if a[:owned]
            site[j] = id
          end
          @implicit_loans[x.object_id] = site unless site.empty?
        end
      end
      if bh(x) == 'call' && x.length == 5 && @infer_loan_ends && @layouts.lenient_init && !@layouts.rust && x[2].is_a?(IRSym) && x[2].sig == '&' &&
         ((kind = TakesBuffer.kind(x[2].name)) || TakesBuffer.holder?(x[2].name) || nest_push?(x))
        # What had pointers into the source's elements has them into the new owner's: a loan of that, for take_buffers.
        [0, 1].each do |i|
          next if i == 1 && kind != 'swap'
          place = cast_place(x[3 + i]) || ref_place(x[3 + i])
          ty = place && TakesBuffer.object_type(x[2].name, i)
          next unless ty
          @moved_count += 1
          id = '&' + x[2].name + '@' + @moved_count.to_s
          @loans[id] = [place[0], 'exclusive', nil, place[1], ty, ty]
          @owned_src_loans[id] = true
          @nested_loans[id] = true if !kind && TakesBuffer::NEST_PUSH.match?(x[2].name)
          (@moved_to[x.object_id] ||= {})[i] = id
        end
      end
      if bh(x) == 'reborrow'
        several = bh(x[4]) == 'parents' && x[4].length > 1 && x[4].drop(1).all? { |p| p.is_a?(IRStr) || p == 'any' }
        keeps = several && x.length == 7 && bh(x[6]) == 'keeps' && x[6].drop(1).all? { |p| p.is_a?(IRStr) || %w[at behind].include?(bh(p)) }
        raise BadIR, 'reborrow form' unless (x.length == 6 || keeps) && bh(x[1]) == 'ptr' && x[2].is_a?(IRStr) && (x[4].is_a?(IRStr) || several) && %w[shared exclusive two-phase].include?(x[3])
        id = bname(x[2])
        raise BadIR, "duplicate loan #{id}" if @loans.key?(id) || @multi_reborrows.key?(id)
        if several
          @multi_reborrows[id] = [x[3], x[4].drop(1).select { |p| p.is_a?(IRStr) }.map { |p| bname(p) }, expression_offset(x[5]), unconst(x[1][1]), x[4].include?('any')]
          @reborrow_keeps[id] = x[6].drop(1).select { |p| p.is_a?(IRStr) }.map { |p| bname(p) } if keeps
          @reborrow_holds[id] = x[6].drop(1).reject { |p| p.is_a?(IRStr) } if keeps # (as the sources of a may-hold)
        end
        @loans[id] = [nil, x[3], bname(x[4]), expression_offset(x[5]), unconst(x[1][1]), unconst(x[1][1])] unless several
      end
    end
    # IR printed without the flag has no facts. A function with no slot and no
    # parameter has nothing to declare either way. The exception-handling slots
    # (eh.exc, eh.sel, eh.thrown) are the front end's per-function slots, which the
    # checker treats as declared (@declared, EH_SLOTS), so they need no facts.
    needs_facts = f.drop(4).any? { |part| bh(part) == 'slot' && !EH_SLOTS.include?(bname(part[1])) } || f[3].length > 1
    raise BorrowRefused, 'no local declaration facts; use NFCXX_PATHB_BORROW=1' if needs_facts && !@has_facts
    if !@implicit_loans.empty? && !@infer_loan_ends
      raise BorrowRefused, 'returned aliases from plain calls need call-borrow or --infer-loan-ends'
    end
    f.drop(4).each do |x|
      if bh(x) == 'slot'
        raise BadIR, 'slot form' unless x.length == 5
        # A const-qualified aggregate is still an aggregate: strip the qualifiers before the exclusion.
        borrow_scalar_type!(x[2]) unless %w[struct union array].include?(bh(unconst(x[2])))
        size = constant_offset(x[3])
        raise BorrowRefused, 'local byte-range analysis requires slot sizes from 1 to 4096' unless size > 0 && size <= MAX_SLOT
        name = bname(x[1])
        raise BadIR, "duplicate local slot #{name}" if @slots[name]
        align = constant_offset(x[4])
        desc = @layouts.lookup(x[2])
        if desc && (size != desc[:size] || align < desc[:align] || align % desc[:align] != 0)
          raise BadIR, "slot #{name} disagrees with semantic layout"
        end
        @slot_info[name] = [@slots.length, size, x[2], align]
        @slots[name] = true
      end
    end
    f[3].drop(1).each do |p|
      if bh(p) == 'sret'
        # The caller's buffer for an aggregate result: a pointer the callee must initialize (summary mode init).
        raise BadIR, 'sret form' unless p.length == 3 && p[1].is_a?(String)
        @params << [p[1], nil, true, ['ptr', p[2]]]
        @sret_region = '*' + p[1]
        next
      end
      if bh(p) == 'ellipsis'
        next if @layouts.assume_calls && !@summary # (va_arg's values are unknown)
        raise BorrowRefused, 'variadic functions are unsupported'
      end
      raise BadIR, 'param form' unless bh(p) == 'param' && p.length == 4
      @params << [p[1], bname(p[2]), bh(unconst(p[3])) == 'ptr', unconst(p[3])]
      if bh(p[3]) == 'byval'
        # The register is the address of the callee's own initialized copy: a
        # synthetic local that lives for the whole call.
        ty = p[3][1]
        desc = @layouts.lookup(ty)
        size = desc ? desc[:size] : (bh(ty) == 'struct' && ty[1].is_a?(IRStr) ? abi_sizes[ty[1].to_s] : nil)
        raise BorrowRefused, 'by-value parameter of unknown size' unless size && size > 0
        name = '*' + p[1]
        raise BadIR, "by-value parameter slot #{name} collides with another name" if @slots[name] || @symbols[name]
        @slot_info[name] = [@slots.length, size, ty, desc ? desc[:align] : 1]
        @slots[name] = true
        @declared[name] = true
        @byval[p[1]] = name
      end
    end
    # exception tables: the pads' slots for the exception and the selector live for the whole call (the pads write
    # them; a handler reads the exception, which its edge from the throw point makes initialized: eh_tables_edges)
    EH_SLOTS.each { |s| @declared[s] = true if @slots[s] }
    @slots.each_key do |name|
      unless @declared[name] || @params.any? { |p| p[1] == name }
        raise BorrowRefused, "missing declaration facts for slot #{name}"
      end
    end
    @summary = @call_effects.lookup(@name)
    @assume = @layouts.assume_calls && !@summary && !@deep_borrows
    @assumed = nil
    @regions = {}
    @held_regions = {} # [argument region, offset] => the held region of the reference member there
    @pheld = {} # [argument region, offset] => true where that member is a plain pointer (a body may not rebind it)
    @intact = {} # [argument region, offset] => true for the summary's (intact K OFF) members
    @escapes = [] # [region, offset, pointer] of the stores into argument memory that no effect of the summary explains
    @into_used = [] # [region, offset, source region] of the into effects a return was seen to need
    @rebound = [] # those a return may find changed
    @pheld_regions = {} # the held regions of those members: the pointee's extent is its type's, no more
    @loaded_regions = {} # the region of a loaded result source => [argument region, offset]
    @into_external = [] # [argument region, offset] of the pointers that every return leaves external
    @left_outside = {} # [argument region, offset] => whether every return seen left external memory there
    @ext_kept = {} # the argument regions whose pointer the body stores into an external field, or passes to a callee that may keep it
    @ext_passed = {} # those it passes on to a callee that does not keep it => 'shared', or 'exclusive' where one frees it
    @into_loaded = [] # [argument region, offset, loaded region]: what an (into ...) effect puts there
    @into_mismatch = [] # [region, offset] of into effects whose destination held another pointer at a return
    @unset = [] # those where that is no pointer that this function put there, whatever the summary says it is: none, or one of a callee's making
    @held_used = {}
    @held_written = {}
    @byval_external = [] # [by-value slot, offset] of the pointers it holds on entry, external memory in a body checked without a summary
    @byval_held = {} # the address-only regions of the pointers a by-value parameter's copy holds on entry (byval_held_regions)
    contract_regions if @summary
    @list_elements = {} # those of them that are the array of an initializer_list, which the caller has checked (read_through)
    byval_held_regions
    # A reborrow through a pointer parameter names the parameter's region loan, *%N, as its parent. Where the function
    # has no such region (no summary, or an external argument), the reborrow is the plain address it would otherwise
    # be: the pointer keeps the provenance it has, and no loan is made. So are the reborrows through it.
    @plain_reborrows = {}
    # A reborrow whose one parent has several alternatives has several itself.
    loop do
      more = @loans.select { |_id, loan| loan[2] && @multi_reborrows.key?(loan[2]) }.keys
      break if more.empty?
      more.each do |id|
        loan = @loans.delete(id)
        @multi_reborrows[id] = [loan[1], [loan[2]], loan[3], loan[4], false]
      end
    end
    loop do
      plain = @loans.select { |id, loan| loan[2] && !@loans.key?(loan[2]) && (loan[2].start_with?('*%') || @plain_reborrows[loan[2]]) }.keys
      break if plain.empty?
      plain.each do |id|
        @plain_reborrows[id] = true
        @loans.delete(id)
      end
    end
    @ancestors = {}
    @loans.each_key { |id| resolve_loan(id, []) }
    @found_keeps = {} # reborrow with (keeps ...) => the loans held in the memory that those it keeps borrow
    @found_parents = {} # reborrow with `any` parent => the loans its pointer was seen to hold that it does not list
    make_reborrow_children
    @loans.each_value do |loan|
      raise BadIR, "loan refers to unknown slot #{loan[0]}" unless @slots[loan[0]]
    end
    drops_of = {} # slot => the obligations in it
    @owned_seen = false # an owned pointer given through a loan the call did not take exists (expire_owned)
    f.drop(4).each do |part|
      next unless bh(part) == 'drop-obligation'
      # After the place: `deep`, and (variant "GROUP" K) for each enum the value is inside a variant of (see variant_alternatives?).
      extras = part.drop(4)
      variants = extras.select { |e| bh(e) == 'variant' }
      unless part.length >= 4 && part[1].is_a?(IRStr) && !part[1].to_s.empty? && (extras - variants - ['deep']).empty? &&
             extras.select { |e| e == 'deep' }.length <= 1 && variants.all? { |v| v.length == 3 && v[1].is_a?(IRStr) && v[2].is_a?(String) && v[2] =~ /\A[0-9]+\z/ }
        raise BadIR, 'drop-obligation form'
      end
      variants = variants.map { |v| [v[1].to_s, v[2].to_i] }
      id = part[1].to_s
      raise BadIR, "duplicate drop obligation #{id}" if @drops.key?(id)
      place = direct_place(part[3])
      raise BorrowRefused, 'drop obligations require direct local slots or constant field offsets' unless place
      root, off = place
      raise BadIR, "drop obligation refers to unknown slot #{root}" unless @slots[root]
      ty = part[2]
      if ty == 'object'
        # A C++ object with a destructor: the whole slot, live from its registration to its destructor call,
        # whatever its bytes hold (see "C++ destructors" in docs/notes/pathb-borrowck.md).
        raise BadIR, 'object drop obligations name a whole local slot' unless off == 0 && part[3].is_a?(IRSym)
        if drops_of[root]
          raise BorrowRefused, 'overlapping drop obligations require hierarchical cleanup contracts'
        end
        @drops[id] = {root: root, off: 0, width: @slot_info[root][1], type: ty, required: [], object: true}
        drops_of[root] = [@drops[id]]
        next
      end
      desc = @layouts.lookup(ty)
      if %w[struct union array].include?(bh(ty)) && !desc
        raise BorrowRefused, 'aggregate drop obligations require semantic layouts'
      end
      width = type_width(ty, root, off)
      check_range(root, off, width)
      required = semantic_bytes(root, off, ty) || (0...width).to_a
      if (drops_of[root] || NO_LOANS).any? { |d| overlaps(off, width, d[:off], d[:width]) && !variant_alternatives?(variants, d[:variants]) }
        raise BorrowRefused, 'overlapping drop obligations require hierarchical cleanup contracts'
      end
      @drops[id] = {root: root, off: off, width: width, type: ty, required: required, deep: extras.include?('deep')}
      @drops[id][:variants] = variants unless variants.empty?
      (drops_of[root] ||= []) << @drops[id]
    end
    @regions.each_value do |r|
      next unless r[:mode] == 'consume'
      raise BadIR, "drop obligation #{r[:name]} collides with a contract argument" if @drops.key?(r[:name])
      @drops[r[:name]] = {root: r[:name], off: 0, width: r[:width], type: r[:type], required: r[:required]}
    end
    # These two ask of a callee whether it throws and has a success condition. While candidates for one function are tried, only what
    # a call of itself gives can change (LAST_FACTS).
    own = [@summary && @summary[:throws], @summary && @summary[:success]]
    kept = LAST_FACTS[2]
    if kept && kept[0] == own
      @eh_pad_handlers, @eh_state_of, @eh_scope_of, @eh_label_scope, @eh_pending, @eh_pointer_catch = kept[1]
      @eh_pending = [] if @eh_pending
      @guard_flags, @guard_units, @success_calls, @lets = kept[2]
      @success_keys = {}
    else
      body = graph_body(f)
      eh_tables_setup(f.drop(4).select { |x| bh(x) == 'eh-pad' }, body, f.drop(4).find { |x| bh(x) == 'eh-types' })
      guard_flags_setup(f)
      LAST_FACTS[2] = [own, [@eh_pad_handlers, @eh_state_of, @eh_scope_of, @eh_label_scope, @eh_pending, @eh_pointer_catch], [@guard_flags, @guard_units, @success_calls, @lets]]
    end
    # So is the graph of the function's statements, which nothing writes to once it is made, and the orders of its nodes (@orders).
    key = [own, @summary.nil?, @assume]
    if LAST_FACTS[4] && LAST_FACTS[4][0] == key
      _key, @nodes, @labels, @exc, @entry, @switches, @orders = LAST_FACTS[4]
    else
      @try_stack = []
      @switch_stack = []
      @switches = {} # the condition of a switch => [[the value of a case, or nil for the rest, where it goes] ...]
      @exc = {}
      @orders = {}
      @entry = sequence(graph_body(f).reject { |x| bh(x) == 'eh-pad' }, node(['function-exit'], []), nil, nil)
      eh_tables_edges
      @nodes.each do |n|
        n[1].map! do |edge|
          if edge.is_a?(String)
            raise BadIR, "unknown label #{edge}" unless @labels.key?(edge)
            @labels[edge]
          else
            edge
          end
        end
      end
      LAST_FACTS[4] = [key, @nodes, @labels, @exc, @entry, @switches, @orders]
    end
    @statements = @nodes.length
  end

  # The statements of F, and its landing pads.
  def graph_body(f)
    f.drop(4).reject { |x| ['slot', 'static', 'weak', 'drop-obligation', 'constructor', 'destructor', 'system'].include?(bh(x)) || CODEGEN_MARKS.include?(bh(x)) || EH_TABLE_HEADER.include?(bh(x)) }
  end

  # Tells the paths of the function apart (PathFacts). False where there are too many.
  def split_paths
    return false if @entry.nil? || @statements > 20_000
    paths = PathFacts.new(@nodes, @exc, @entry, @slot_info, @switches, @call_effects)
    paths.parameters(@params.map { |p| p[0] })
    found = paths.split(24) || paths.split(4)
    return false unless found
    @nodes, @exc, @entry = found
    @orders = {}
    true
  end

  # (lists that the walks over every form test against, built once)
  W_REGISTER_DEFS = %w[param let set].freeze
  W_SLOT_WRITES = %w[store copy move zero-fill].freeze
  W_STORAGE_FACTS = %w[decl scope-end].freeze

  # The facts that the text of the function gives, whatever its summary and its callees'. The search for a summary tries many
  # candidates on one function, so those of the last function are kept (LAST_FACTS); nothing changes them later.
  def text_facts
    f = @fn_form
    @symbols = {}
    @register_types = {}
    @declared = {}
    @temps = {}
    @has_facts = false
    @register_defs = {}
    @slot_stores = {}
    defs = lambda do |x|
      next unless x.is_a?(Array)
      if W_REGISTER_DEFS.include?(bh(x)) && x.length >= 3 && x[1].is_a?(String)
        (@register_defs[x[1]] ||= []) << x
      end
      # The values stored into each slot (ref_place); any other write of the slot counts as an unknown store.
      if W_SLOT_WRITES.include?(bh(x)) && x.length >= 4
        dest = x[2]
        dest = dest[1] while bh(dest) == 'offset' && dest.length == 3
        if dest.is_a?(IRSym) && dest.sig == '$'
          (@slot_stores[dest.name] ||= []) << (bh(x) == 'store' && x[2].equal?(dest) ? x[3] : nil)
        end
      end
      x.each { |y| defs.call(y) }
    end
    f.each { |x| defs.call(x) }
    # The slots an iterator argument can be a temporary of: how often each slot is named in the function, and the callee of the call whose
    # (sret T SLOT) argument writes it (exact_iterator_owner).
    @slot_other = {}
    @slot_writers = {}
    slot_sym = lambda { |y| y.is_a?(IRSym) && y.sig == '$' ? y.name : nil }
    @reg_slot = {}
    @reg_mentions = {}
    mentions = lambda do |x|
      if x.is_a?(IRSym)
        @slot_other[x.name] = (@slot_other[x.name] || 0) + 1 if x.sig == '$'
      elsif x.is_a?(Array)
        h = bh(x)
        x.each { |y| @reg_mentions[y] = (@reg_mentions[y] || 0) + 1 if y.is_a?(String) && y.start_with?('%') }
        # (let %R T (bitcast T2 $slot)): the slot's address in a register, which only the converting constructor of an iterator may use
        # (std::vector's iterator to const_iterator): see the writer below.
        if h == 'let' && x.length == 4 && bh(x[3]) == 'bitcast' && x[3].length == 3 && slot_sym.call(x[3][2]) && x[1].is_a?(String)
          @reg_slot[x[1]] = slot_sym.call(x[3][2])
          next
        end
        if h == 'call' && x.length == 5 && x[2].is_a?(IRSym) && x[2].sig == '&' && x[2].name.start_with?('_ZN9__gnu_cxx17__normal_iteratorI') &&
           x[2].name.include?('EC1I') && slot_sym.call(x[3]) && x[4].is_a?(String) && @reg_slot[x[4]]
          (@slot_writers[slot_sym.call(x[3])] ||= []) << ['conv', @reg_slot[x[4]], x[4]]
          next
        end
        if (h == 'decl' || h == 'scope-end') && x.length >= 2 && slot_sym.call(x[1])
          x.drop(2).each { |y| mentions.call(y) }
          next
        end
        if h == 'copy' && x.length == 5 && slot_sym.call(x[2]) && slot_sym.call(x[3])
          (@slot_writers[slot_sym.call(x[2])] ||= []) << ['copy', slot_sym.call(x[3])]
          next
        end
        if h == 'byval' && x.length == 3 && slot_sym.call(x[2])
          next
        end
        if h == 'sret' && x.length == 3 && slot_sym.call(x[2])
          next
        end
        if h == 'call' && x.length >= 3 && x[2].is_a?(IRSym) && x[2].sig == '&'
          x.drop(3).each do |arg|
            next unless bh(arg) == 'sret' && arg.length == 3 && slot_sym.call(arg[2])
            (@slot_writers[slot_sym.call(arg[2])] ||= []) << ['call', x[2].name]
          end
        end
        x.each { |y| mentions.call(y) }
      end
    end
    f.each { |x| mentions.call(x) }
    ops = []
    jumps = false
    located = false
    scan = lambda do |x|
      @symbols[x.name] = true if x.is_a?(IRSym) && x.sig == '$'
      next unless x.is_a?(Array)
      case bh(x)
      when 'loc'
        located = true
      when 'param', 'let', 'set'
        if x.length == 4 && x[1].is_a?(String)
          ty = bh(x) == 'param' ? x[3] : x[2]
          list = (@register_types[x[1]] ||= [])
          list << ty unless list.any? { |old| same_type?(old, ty) }
        end
      when 'decl'
        @has_facts = true
        @declared[x[1].name] = true if x[1].is_a?(IRSym) && x[1].sig == '$'
        @temps[x[1].name] = true if x[1].is_a?(IRSym) && x[1].sig == '$' && x[2] == 'temp'
      when 'borrow', 'call-borrow', 'call', 'reborrow'
        ops << x
      when 'case', 'default', 'label'
        jumps = true
      end
      x.each { |y| scan.call(y) }
    end
    scan.call(f)
    # (loc "FILE" LINE) statements (NFCXX_IR_LOC=1) give the place of the statements after them, in text order.
    # Diagnostics name that place; without loc forms the messages are unchanged.
    @locs = {}
    cur = nil
    where = lambda do |x|
      next unless x.is_a?(Array)
      if bh(x) == 'loc' && x.length == 3 && x[1].is_a?(IRStr)
        cur = [x[1].to_s, x[2].to_s]
      end
      @locs[x.object_id] = cur if cur
      x.each { |y| where.call(y) }
    end
    where.call(f) if located
    @label_scopes = {}
    label_scopes(f.drop(4)) if jumps && !f.any? { |x| bh(x) == 'infer-intact' }
    LAST_FACTS[0] = f
    LAST_FACTS[2] = LAST_FACTS[4] = nil
    LAST_FACTS[3] = SlotKeys.new
    LAST_FACTS[1] = [@register_defs, @slot_stores, @slot_other, @slot_writers, @reg_mentions, @symbols, @register_types, @temps, @has_facts, @locs, @declared, ops, @label_scopes]
  end

  # The statements that have no other statement in them.
  LEAF_STATEMENTS = %w[let set store eval loc goto return decl scope-end copy move condition].to_h { |h| [h, true] }.freeze

  # The labels and cases that a jump can reach from outside the scope of a variable declared before them (C++ lets a jump pass the
  # declaration of an `int x;`): @label_scopes, a label's name or a case form's object id => the slots. In XS, the statements of a
  # block, the scope of a slot is from its (decl ...) to the last statement with a (scope-end ...) of it: one before a `break` or a
  # `return` is that path's only, and the code after it is in the scope still.
  def label_scopes(xs)
    labels = nil # [index in XS, label] of each label in XS
    ends = {} # slot => the index of the last statement with a scope-end of it
    decls = {} # slot => the indexes of its declarations
    xs.each_with_index do |x, i|
      next unless x.is_a?(Array)
      if bh(x) == 'decl' && x[2] == 'val' && x[1].is_a?(IRSym) && x[1].sig == '$'
        name = x[1].name
        unless labels
          labels = []
          xs.each_with_index do |y, j|
            labels_and_ends(y, j, labels, ends)
            (decls[y[1].name] ||= []) << j if bh(y) == 'decl' && y[1].is_a?(IRSym)
          end
        end
        next if labels.empty?
        last = ends[name]
        last = xs.length - 1 unless last && last > i
        again = decls[name].find { |j| j > i }
        last = again - 1 if again && again <= last
        labels.each do |j, key|
          next if j <= i
          break if j > last
          (@label_scopes[key] ||= []) << name unless (@label_scopes[key] || []).include?(name)
        end
      elsif !LEAF_STATEMENTS.key?(bh(x))
        label_scopes(x)
      end
    end
  end

  def labels_and_ends(x, j, labels, ends)
    return unless x.is_a?(Array)
    case bh(x)
    when 'label' then labels << [j, bname(x[1])]
    when 'case', 'default'
      labels << [j, x.object_id]
      x.each { |y| ends_in(y, j, ends) }
    when 'scope-end' then ends[x[1].name] = j if x[1].is_a?(IRSym)
    else x.each { |y| labels_and_ends(y, j, labels, ends) }
    end
  end

  def ends_in(x, j, ends)
    return unless x.is_a?(Array)
    return (ends[x[1].name] = j if x[1].is_a?(IRSym)) if bh(x) == 'scope-end'
    x.each { |y| ends_in(y, j, ends) }
  end

  # A defined function with a call-effects summary is checked against it. Each
  # memory argument's pointee becomes a region named *%N. Read, write, and init
  # arguments are reached through a loan of that name lasting the whole call;
  # consume arguments are owned places with a live obligation of that name.
  # For a run that only looks at what the body stores (SummaryInference#observed_intos): each pointer that a read or write argument
  # holds on entry, as a loaded source would name it.
  def probed_sources
    out = []
    @summary[:args].each_with_index do |(mode, ty), i|
      next unless %w[read write].include?(mode) && bh(ty) == 'struct' && @layouts.lookup(ty)
      (@layouts.loaded_pointers(ty).keys - @layouts.held_offsets(ty) - @layouts.external_offsets(ty)).sort.first(SummaryInference::LOADED_CANDIDATES).each do |off|
        out << {arg: i, offset: off}
      end
    end
    out
  end

  def contract_regions
    # A variadic contract describes an external callee (printf): a body cannot be checked against it, since it reads a
    # va_list. An external argument is external memory in the body (see below), and an external result is checked at
    # each return (check_contract_return).
    if @summary[:variadic]
      raise BorrowRefused, 'variadic contracts describe external callees only'
    end
    # An unknown result promises nothing about the pointer, so there is nothing to check a body's returns against; it
    # describes external callees (memcpy) only, as a string or counted argument does.
    raise BorrowRefused, 'unknown result contracts describe external callees only' if @summary[:unknown]
    # An iterator's contract (into an owned source, address-only sources, advance arguments) is trusted at calls only: a
    # body's pointer is not known to stay in its object, nor an iterator's in the elements of its vector. A loaded
    # source, of the result or of an into effect, and an into effect from an argument are checked (see below).
    if @summary[:into].any? { |t| t[:source][:owned] } || !@summary[:uses].empty? || @summary[:args].any? { |m| m[0] == 'advance' } ||
       (@summary[:alias] || []).any? { |a| a[:kind] == 'addr' }
      raise BorrowRefused, 'iterator contracts are not checked against a defined function'
    end
    unless same_type?(@ret, @summary[:result])
      raise BadIR, 'function return type disagrees with its effect contract'
    end
    unless @params.length == @summary[:args].length
      raise BadIR, 'function arity disagrees with its effect contract'
    end
    @params.each_with_index do |(reg, _name, pointer, pty), i|
      mode, ty = @summary[:args][i]
      # A string or counted contract is trusted at calls only: a body's pointer is not known to read a prefix of
      # its object, so the module's own body cannot be checked against it.
      raise BorrowRefused, 'string or counted contracts are not checked against a defined function' if mode == 'cstr' || BorrowCallEffects::COUNTED_MODES.include?(mode)
      raise BorrowRefused, 'header contracts are not checked against a defined function' if (@summary[:headers] || []).include?(i)
      # (span T): a read of the rest of the object from the pointer, of any extent. The body is checked as for a read
      # argument whose pointer may also be moved by a dynamic index (see span_view?); what it reads there is the
      # caller's, who checked the whole rest at the call, so no byte needs a bound here.
      span = mode == 'span'
      mode = 'read' if span
      if mode == 'byval' || mode == 'byval-deep'
        # The parameter is the callee's own copy (the synthetic slot *%N).
        unless bh(pty) == 'byval' && same_type?(pty[1], ty)
          raise BadIR, 'function parameter disagrees with its effect contract'
        end
        next
      end
      if mode == 'value'
        unless !pointer && scalar_abi_class(pty) == scalar_abi_class(ty)
          raise BadIR, 'function parameter disagrees with its effect contract'
        end
        next
      end
      raise BadIR, 'function parameter disagrees with its effect contract' unless pointer
      # An external argument is external memory to the body, as any pointer parameter is without a region: its value
      # is external, and an access through it is contract-not-closed. The caller passes only external memory.
      next if mode == 'external'
      name = '*' + reg
      if @slots[name] || @symbols[name] || @loans.key?(name)
        raise BadIR, "contract argument #{name} collides with a local name"
      end
      desc = @layouts.lookup(ty)
      width = type_width(ty)
      @slot_info[name] = [@slots.length, width, ty, desc ? desc[:align] : width]
      @slots[name] = true
      required = semantic_bytes(name, 0, ty) || (0...width).to_a
      @regions[reg] = {name: name, mode: mode, type: ty, width: width, required: required, span: span}
      @addr_regions[name] = true if mode == 'addr'
      @loans[name] = [name, mode == 'read' ? 'shared' : 'exclusive', nil, 0, ty, ty] unless mode == 'consume'
    end
    # (held K OFF MODE): the object that the reference member at OFF of argument K refers to is a region too, named
    # *%N@OFF: the caller's memory, reached through a loan lasting the whole call, which the caller checked at the call
    # as it checks an argument of that mode. A pointer loaded from the member is that loan. A member of an argument
    # that is not read or written (a constructor's object, whose members it binds) gets no region.
    (@summary[:intact] || []).each do |t|
      base = '*' + @params[t[:arg]][0]
      @intact[t[:inner] ? [base + '@' + t[:offset].to_s, t[:inner]] : [base, t[:offset]]] = true
    end
    (@summary[:held] || []).each do |h|
      reg = @params[h[:arg]] && @params[h[:arg]][0]
      r = reg && @regions[reg]
      # A by-value argument (a lambda's closure) is the callee's own copy, the synthetic slot *%N: its reference
      # members are the caller's copy's, bound to places that outlive the call, so they are held regions as an
      # argument's are.
      r = {name: @byval[reg], mode: 'read'} if r.nil? && reg && @byval[reg]
      r = @regions[r[:name] + '@' + h[:offset].to_s] if r && h[:inner]
      next unless r && %w[read write].include?(r[:mode])
      ty = h[:type]
      at = h[:inner] || h[:offset]
      name = r[:name] + '@' + at.to_s
      raise BadIR, "contract argument #{name} collides with a local name" if @slots[name] || @symbols[name] || @loans.key?(name)
      desc = @layouts.lookup(ty)
      width = type_width(ty)
      @slot_info[name] = [@slots.length, width, ty, desc ? desc[:align] : width]
      @slots[name] = true
      required = semantic_bytes(name, 0, ty) || (0...width).to_a
      @regions[name] = {name: name, mode: h[:mode], type: ty, width: width, required: required, held: true, span: h[:span]}
      @loans[name] = [name, h[:mode] == 'read' ? 'shared' : 'exclusive', nil, 0, ty, ty]
      @held_regions[[r[:name], at]] = name
      if h[:plain]
        @pheld[[r[:name], at]] = true
        @pheld_regions[name] = true
      end
    end
    # (loaded K OFF), a result source: the object the pointer stored at byte OFF of argument K points into, on entry, is
    # a region too, named *%N@OFF (a reference member's, when the summary also reaches it as held). The body may not
    # access it, as the summary grants no access there: it is address-only. The pointer stored there on entry is its
    # loan (initial_state), which a store or a call that writes the bytes replaces, so a returned pointer that still
    # carries the loan is the stored pointer, moved within its object (C++ pointer arithmetic stays there).
    loaded = ((@summary[:alias] || []) + @summary[:into].map { |t| t[:source] }).select { |a| a[:loaded] }
    # A member that is left as it was or set to a source needs a name for what it was.
    loaded += (@summary[:intact] || []).select { |i| @summary[:into].any? { |t| t[:arg] == i[:arg] && t[:offset] == i[:offset] && t[:inner] == i[:inner] } }
    loaded += probed_sources if @probe
    loaded.each do |a|
      reg = @params[a[:arg]] && @params[a[:arg]][0]
      r = reg && @regions[reg]
      # A by-value argument is the callee's own copy, the synthetic slot *%N, which holds the caller's pointers on entry.
      r = {name: @byval[reg], mode: 'read', type: @slot_info[@byval[reg]][2]} if r.nil? && reg && @byval[reg]
      raise BorrowRefused, 'loaded sources require a read or write argument' unless r && %w[read write].include?(r[:mode])
      at = a[:offset]
      if a[:inner]
        r = @regions[r[:name] + '@' + at.to_s]
        raise BorrowRefused, 'nested loaded sources require a held object' unless r && %w[read write].include?(r[:mode])
        at = a[:inner]
      end
      name = r[:name] + '@' + at.to_s
      next @loaded_regions[name] = [r[:name], at] if @regions.key?(name)
      raise BadIR, "contract argument #{name} collides with a local name" if @slots[name] || @symbols[name] || @loans.key?(name)
      ty = @layouts.pointer_type(r[:type], at)
      ty = 'void' unless ty && ty != 'void' && (@layouts.lookup(ty) || BorrowLayouts::PRIMITIVES.key?(ty))
      width = type_width(ty)
      @slot_info[name] = [@slots.length, width, ty, ty == 'void' ? 1 : (@layouts.lookup(ty) ? @layouts.lookup(ty)[:align] : width)]
      @slots[name] = true
      @regions[name] = {name: name, mode: 'addr', type: ty, width: width, required: [], loaded: true}
      @addr_regions[name] = true
      @loans[name] = [name, 'shared', nil, 0, ty, ty]
      @loaded_regions[name] = [r[:name], at]
    end
    # (into K OFF (loaded J OFF2)), (into K OFF (from-arg J OFF2 KIND)): the pointer the body leaves at OFF of argument K
    # (an init or write argument), into the loaded region, or the address OFF2 of argument J itself.
    @summary[:into].each do |t|
      at = t[:inner] || t[:offset]
      dest = @params[t[:arg]] && @regions[@params[t[:arg]][0]]
      dest = @regions[(dest ? dest[:name] : @byval[@params[t[:arg]][0]].to_s) + '@' + t[:offset].to_s] if t[:inner]
      if t[:source][:null] && @deep_borrows
        raise BorrowRefused, 'into effects require an init or write argument' unless dest && %w[init write].include?(dest[:mode])
        next @into_loaded << [dest[:name], at, 'null', nil, nil]
      end
      if t[:source][:external] && !t[:source][:null]
        # (That of an effects file says of the library's own body what this check cannot see, such as an exception that the runtime keeps.)
        raise BorrowRefused, 'an external into effect is trusted at calls only' if @summary[:declared]
        raise BorrowRefused, 'into effects require an init or write argument' unless dest && %w[init write].include?(dest[:mode])
        next @into_external << [dest[:name], at]
      end
      src = @regions[@params[t[:source][:arg]][0]]
      # A by-value source argument is its copy, which holds the caller's pointers on entry (a loaded source only).
      src = {name: @byval[@params[t[:source][:arg]][0]]} if src.nil? && t[:source][:loaded] && @byval[@params[t[:source][:arg]][0]]
      raise BorrowRefused, 'into effects require an init or write argument' unless dest && %w[init write].include?(dest[:mode])
      raise BorrowRefused, 'into effects require a source argument region' unless src
      if t[:source][:loaded]
        @into_loaded << [dest[:name], at, src[:name] + '@' + t[:source][:offset].to_s + (t[:source][:inner] ? '@' + t[:source][:inner].to_s : ''), nil, t[:source][:exact]]
      else
        @into_loaded << [dest[:name], at, src[:name], t[:source][:offset]]
      end
    end
  end

  # The pointers a by-value parameter's copy holds on entry are the caller's: they point into memory that outlives the call
  # (or into nothing the caller tracks), which this body does not know. Each is the loan of an address-only region
  # *%N@OFF, as a loaded source's is: it may be compared, moved, passed to an `addr` argument (the callee takes the address
  # only) and, under a (loaded K OFF) summary, returned, but any access through it is refused (not an error: the
  # function is only not checked). Reference members and external fields have their own rules (held regions, external
  # memory) and are left to them.
  def byval_held_regions
    @byval.each do |reg, slot|
      ty = @slot_info[slot][2]
      next unless bh(ty) == 'struct' && @layouts.lookup(ty)
      skip = @layouts.held_offsets(ty) + @layouts.external_offsets(ty)
      skip += @layouts.outside_offsets(ty) if @summary && @summary[:outside].any? { |k| @params[k][0] == reg }
      @layouts.loaded_pointers(ty).each do |off, pointee|
        next if skip.include?(off)
        if @summary.nil?
          # A function checked on its own (no summary) has no caller to describe the pointers: they are external memory,
          # as its pointer parameters are, and any access through them is untracked.
          @byval_external << [slot, off]
          next
        end
        name = slot + '@' + off.to_s
        next if @regions.key?(name) || @loans.key?(name) || @slots[name] || @symbols[name]
        ty2 = pointee
        ty2 = 'void' unless ty2 && ty2 != 'void' && (@layouts.lookup(ty2) || BorrowLayouts::PRIMITIVES.key?(ty2))
        width = type_width(ty2)
        @slot_info[name] = [@slots.length, width, ty2, ty2 == 'void' ? 1 : (@layouts.lookup(ty2) ? @layouts.lookup(ty2)[:align] : width)]
        @slots[name] = true
        @regions[name] = {name: name, mode: 'addr', type: ty2, width: width, required: [], loaded: true, byval_held: true}
        @addr_regions[name] = true
        @byval_held[name] = true
        @list_elements[name] = true if initializer_list?(ty)
        @loans[name] = [name, 'shared', nil, 0, ty2, ty2]
        @loaded_regions[name] = [slot, off]
      end
    end
  end

  def initializer_list?(ty)
    bh(ty) == 'struct' && ty[1].is_a?(IRStr) && ty[1].to_s.start_with?('_ZSt16initializer_listI')
  end

  # An access through an address-only region: an error where a summary declared it so (a loaded source), a refusal
  # where only this checker made the region (a pointer a by-value parameter holds).
  def address_only(name, label = name)
    raise BorrowRefused, 'access through a pointer that a by-value argument holds' if @byval_held[name]
    diagnostic('contract-address-only', label)
  end

  # True when byte OFF of ROOT holds an external field's pointer ([[nfcxx::external]]): by the slot's own type, so a
  # cast of other storage to the marked type does not make its bytes external.
  def external_field?(root, off)
    @layouts.external_offsets(@slot_info[root][2]).include?(off)
  end

  # True when bytes OFF..OFF+WIDTH of ROOT overlap a reference member, or an external field (EXTERNAL).
  def marked_overlap?(root, off, width, external = false)
    offs = external ? @layouts.external_offsets(@slot_info[root][2]) : @layouts.held_offsets(@slot_info[root][2])
    return true if offs.any? { |o| overlaps(off, width, o, 8) }
    # A plain pointer member the summary reaches is never rebound by the body either: its pointee is the loan the caller checked.
    !external && !@pheld.empty? && @pheld.any? { |(r, o), _| r == root && overlaps(off, width, o, 8) }
  end

  def region?(root)
    @regions.values.any? { |r| r[:name] == root }
  end

  # An argument region whose reference members are bound already: any but an init argument (the object a constructor
  # makes binds them, each to what an into effect of its summary names, see escape_ok?).
  def bound_region?(root)
    @regions.values.any? { |r| r[:name] == root && r[:mode] != 'init' }
  end

  # The pointer the reference member at byte OFF of ROOT holds: the one stored there, or, for an argument region, the
  # loan of its held region (nil without one).
  def held_values(root, off, state, raw = false)
    v = state[pointer_key(root, off, 8)]
    return raw ? v : pointer_loaded(v) if v
    name = @held_regions[[root, off]]
    return nil unless name
    @held_used[name] = true
    ['loan:' + name]
  end

  # Write and init promise defined fields on every normal return; consume
  # obligations are checked with the other pending drops.
  # A summary with a success condition ((success zero|nonzero), verified as inferred summaries are) needs its init
  # arguments written only where the function returns a success value: at a `return` VALUE (REACHED: the value is the
  # operand, which may be nil for a void return), success_exit_state. Falling off the end reaches no value, so it needs
  # them as an unconditional summary does.
  def check_contract_exit(state, reached = false, value = nil)
    succ_state = @summary[:success] && reached ? success_exit_state(value, state) : state
    # A plain pointer member the summary reaches is not rebound: a store over it is refused, and so is a call that may have written it
    # (it leaves an entry, which the member has only when something set it).
    unless state.nil? || @pheld.empty?
      @pheld.each_key do |k|
        next if @deep_borrows && @into_loaded.any? { |dest, off, *_rest| dest == k[0] && off == k[1] }
        now = state[pointer_key(k[0], k[1], 8)]
        next if @deep_borrows && now == ['loan:' + k[0] + '@' + k[1].to_s]
        raise BorrowRefused, 'a pointer member the summary reaches may have been rebound' if now
      end
    end
    # As for those, an entry says that something was stored there.
    unless state.nil?
      @intact.each_key do |k|
        now = state[pointer_key(k[0], k[1], 8)]
        next if @into_loaded.any? { |dest, off, *_rest| dest == k[0] && off == k[1] } # one of these or as it was: below
        next if now.nil? || now == ['loan:' + k[0] + '@' + k[1].to_s] # a loaded source's entry is there from the start
        diagnostic('contract-rebound', k[0])
        @rebound << k if @report && !@rebound.include?(k)
      end
    end
    @regions.each_value do |r|
      next unless %w[write init].include?(r[:mode])
      st = r[:mode] == 'init' ? succ_state : state
      next if st.nil?
      ok = r[:required].all? { |i| st[byte_key(r[:name], i)] == ['initialized'] }
      diagnostic('contract-output-uninitialized', r[:name]) unless ok
    end
    note_left_outside(state) unless state.nil?
    # (into K OFF (loaded J OFF2)): on every return the pointer at OFF of argument K is the one argument J held at OFF2
    # on entry, anywhere in its object (see loaded regions in contract_regions).
    @into_loaded.each do |dest, off, name, at, exact|
      values = state[pointer_key(dest, off, 8)] || []
      record_loan_values(values) # the caller goes on using what is left in its memory
      if @deep_borrows
        # Several effects for one member say which places it may refer to, and (intact K OFF) that it may be unchanged.
        same = @into_loaded.select { |d, o, *_rest| d == dest && o == off }
        entry = @intact[[dest, off]] ? 'loan:' + dest + '@' + off.to_s : nil
        written = state.key?(pointer_key(dest, off, 8))
        @into_used << [dest, off, name, at] if @report && (name == 'null' ? written && values.empty? : values.any? { |p| into_value?(p, name, at, exact) })
        next if (!values.empty? || (entry && !written) || (written && same.any? { |_d, _o, n, *_r| n == 'null' })) && values.all? { |p| p == entry || same.any? { |_d, _o, n, a, e| into_value?(p, n, a, e) } }
      end
      next unless values.empty? || values.any? { |p| !into_value?(p, name, at, exact) }
      diagnostic('contract-into-mismatch', dest)
      @into_mismatch << [dest, off] if @report && !@into_mismatch.include?([dest, off])
      @unset << [dest, off] if @report && (values.empty? || values.include?(INIT_POINTER)) && !@unset.include?([dest, off])
    end
  end

  # (into K OFF (external)): on every return the pointer there is external memory, or null.
  def note_left_outside(state)
    @into_external.each do |dest, off|
      values = state[pointer_key(dest, off, 8)]
      diagnostic('contract-into-mismatch', dest) unless values && values.all? { |v| v == 'external' }
    end
    return unless @report && @layouts.apart_calls
    @regions.each_value do |r|
      next unless %w[write init].include?(r[:mode]) && !r[:held]
      @layouts.outside_offsets(r[:type]).each do |off|
        values = state[pointer_key(r[:name], off, 8)]
        k = [r[:name], off]
        @left_outside[k] = @left_outside[k] != false && !values.nil? && values.all? { |v| v == 'external' }
      end
    end
  end

  # A store of the pointers VALUES at byte OFF of argument region ROOT.
  def check_escape(root, off, values)
    bad = values.reject { |p| escape_ok?(root, off, p) }
    return if bad.empty?
    if @report
      bad.each do |p|
        entry = [root, off, pointer_source(p)]
        @escapes << entry unless @escapes.include?(entry)
      end
    end
    diagnostic('contract-escape', root)
  end

  # What a summary may call the pointer P: [region, offset], the offset nil for the pointer that an argument's member held on
  # entry; nil for any other pointer.
  def pointer_source(p)
    name = storage(p)
    return [name, nil] if @regions[name] && @regions[name][:loaded]
    return nil if ranged?(p)
    a = address(p)
    a && a[1] && @regions.values.any? { |r| r[:name] == a[0] && !r[:held] } ? [a[0], a[1]] : nil
  end

  # True when pointer P may be stored at byte OFF of argument region ROOT: external memory, or the pointer that an
  # (into ...) effect of the summary puts there.
  def escape_ok?(root, off, p)
    p == 'external' || (@intact[[root, off]] && p == 'loan:' + root + '@' + off.to_s) || @into_loaded.any? { |dest, o, name, at, exact| dest == root && o == off && into_value?(p, name, at, exact) }
  end

  # An into effect's pointer: anywhere in the loaded region NAME (AT nil), or exactly the address AT of argument region
  # NAME, through its own loan (the caller lends that place, see the implicit loans of a call). An exact loaded source
  # is the stored pointer itself: its loan, not a view of it that pointer arithmetic made.
  def into_value?(p, name, at, exact = false)
    return false if name == 'null'
    if at.nil?
      return storage(p) == name unless exact
      return false if !@deep_borrows && @moved_loaded && @moved_loaded[name]
      if @deep_borrows
        at_byte = address(p) if storage(p) == name && !ranged?(p)
        ((@loaded_at ||= {})[name] ||= {})[at_byte ? at_byte[1] : nil] = true
        return false if @moved_loaded && @moved_loaded[name]
      end
      # To a field of the object: through the pointer, or a reborrow made of it.
      return !at_byte.nil? && at_byte[1] == exact && !at_byte[2].nil? && (at_byte[2] == name || @ancestors[at_byte[2]].include?(name)) if exact.is_a?(Integer)
      # The stored pointer itself, or a reborrow of the whole of what it points to from its start.
      return true if p == 'loan:' + name
      child = p.start_with?('loan:') ? p[5..-1] : nil
      return !child.nil? && @loans.key?(child) && @ancestors[child].include?(name) && @loans[child][3] == 0
    end
    return false if ranged?(p)
    a = address(p)
    # (a reborrow of the place is as good: `w.r = t` stores `&mut *t`)
    a && a[0] == name && a[1] == at && !a[2].nil? && (a[2] == name || @ancestors[a[2]].include?(name))
  end

  # Every returned pointer must be one of the declared sources. A mismatch names the region of a source in the
  # same argument if there is one, else the first source's, so summary inference knows which argument to change.
  def check_contract_return(refs)
    if @summary[:external]
      # An external result: every returned pointer is external memory, which no caller's local reaches.
      refs.each do |p|
        next if base_origin(p).start_with?('expired:') || base_origin(p).start_with?('ended:')
        diagnostic('contract-return-mismatch', 'external memory') unless p == 'external'
      end
      return
    end
    sources = @summary[:alias]
    return unless sources
    regions = sources.map { |a| (@regions[@params[a[:arg]][0]] || {name: @byval[@params[a[:arg]][0]]})[:name] } # a by-value argument is its copy
    # A return with no provenance (a null pointer: `return nullptr` on the not-found path) aliases nothing, so it needs
    # no source; a pointer that does carry one is checked below. A summary's source is what a non-null result points into.
    if sources.length == 1 && sources[0][:loaded]
      # A loaded result: the pointer stored at the source on entry, anywhere in its object.
      name = regions[0] + '@' + sources[0][:offset].to_s + (sources[0][:inner] ? '@' + sources[0][:inner].to_s : '')
      # A pointer to external memory (a string literal on the not-found path: `return "";`) is no local's address and
      # never dangles; the caller still treats the result as a pointer into the source, which is the safe reading.
      # A function that returns external pointers only keeps its (external) result form (see run).
      refs.each do |p|
        next @ret_external = true if p == 'external'
        @ret_source = true
        returned_member(p) if @deep_borrows && @report
        next if into_value?(p, name, nil, sources[0][:exact])
        diagnostic('contract-return-mismatch', regions[0])
      end
      return
    end
    refs.each do |p|
      next if base_origin(p).start_with?('expired:') || base_origin(p).start_with?('ended:')
      next @ret_external = true if p == 'external'
      @ret_source = true
      if @deep_borrows
        # A Rust function's result may be what one of several members held (`if c { a.0 } else { a.1 }`), or a place.
        returned_member(p) if @report
        next if sources.each_with_index.any? do |a, j|
          a[:loaded] && into_value?(p, regions[j] + '@' + a[:offset].to_s + (a[:inner] ? '@' + a[:inner].to_s : ''), nil, a[:exact])
        end
      end
      if (owner = owned_loan(base_origin(p)))
        # Memory owned by an argument: it matches an owned source of that argument.
        root = @loans[owner][0]
        # Memory owned by the object a reference member of the argument refers to (a getter of `in.insts[i]`, held
        # region *%N@OFF) is the argument's: the summary reaches that member as (held K OFF MODE), and a caller keeps its
        # referent borrowed for as long as the result lives (see held_owned_values).
        root = held_parent(root) || root
        i = @params.index { |q| @regions[q[0]] && @regions[q[0]][:name] == root }
        @returned_sources << [i, 'owned'] if @report && i && !@returned_sources.include?([i, 'owned'])
        exact = sources.each_with_index.any? do |a, j|
          a[:owned] && root == regions[j] &&
            (a[:kind] == 'shared' || ([owner] + @ancestors[owner]).all? { |id| @loans[id][1] != 'shared' })
        end
        diagnostic('contract-return-mismatch', regions.include?(root) ? root : regions[0]) unless exact
        next
      end
      if ranged?(p) && base_origin(p).start_with?('loan:')
        # A pointer moved by a dynamic index names no one offset of a source (`while (*s == ' ') s++; return s;`).
        st = storage(p)
        diagnostic('contract-return-mismatch', regions.include?(st) ? st : regions[0])
        next
      end
      root, off, own = address(p)
      # The storage that follows the argument's object (`reinterpret_cast<char *>(this + 1)`: a header followed by its
      # characters in one allocation) is memory the argument owns, as a string's buffer is: the pointer lies one past
      # the region, which no from-arg offset names, and it matches an owned source of that argument. The object's own
      # region ends at its type's width, so the caller's loan of the whole argument is the one the result keeps.
      region = own && !ranged?(p) && @regions.values.find { |r| r[:name] == root }
      if region && region[:width] > 0 && off >= region[:width]
        i = @params.index { |q| @regions[q[0]] && @regions[q[0]][:name] == root }
        @returned_sources << [i, 'owned'] if @report && i && !@returned_sources.include?([i, 'owned'])
        exact = sources.each_with_index.any? do |a, j|
          a[:owned] && root == regions[j] &&
            (a[:kind] == 'shared' || ([own] + @ancestors[own]).all? { |id| @loans[id][1] != 'shared' })
        end
        diagnostic('contract-return-mismatch', regions.include?(root) ? root : regions[0]) unless exact
        next
      end
      # The (argument, offset) pairs returned under the candidate, which summary inference collects.
      if @report && own && !ranged?(p)
        i = @params.index { |q| @regions[q[0]] && @regions[q[0]][:name] == root }
        @returned_sources << [i, off] if i && !@returned_sources.include?([i, off])
      end
      exact = sources.each_with_index.any? do |a, j|
        !a[:owned] && !a[:loaded] && root == regions[j] && off == a[:offset] && own &&
          (a[:kind] == 'shared' || ([own] + @ancestors[own]).all? { |id| @loans[id][1] != 'shared' })
      end
      diagnostic('contract-return-mismatch', regions.include?(root) ? root : regions[0]) unless exact
    end
  end

  # Notes the argument members that held the returned pointer P on entry, which summary inference collects.
  def returned_member(p)
    named = @held_regions.map { |(r, at), name| [@params.index { |q| (@regions[q[0]] || {name: @byval[q[0]]})[:name] == r }, at, name] }
    (@summary[:alias] || []).each do |a|
      reg = @params[a[:arg]][0]
      named << [a[:arg], a[:offset], (@regions[reg] || {name: @byval[reg]})[:name] + '@' + a[:offset].to_s] if a[:loaded] && !a[:inner]
    end
    named.each do |i, at, name|
      @returned_sources << [i, ['loaded', at]] if i && at.is_a?(Integer) && !@returned_sources.include?([i, ['loaded', at]]) && into_value?(p, name, nil)
    end
  end

  # The argument region whose reference member the held region ROOT is (`*%0@8` of `*%0`), or nil.
  def held_parent(root)
    @held_regions.each { |(r, _o), name| return r if name == root }
    nil
  end

  # (reborrow T "ID" KIND (parents "A" "B" ...) ADDR): the pointer ADDR may hold any of the listed loans (a reference
  # assigned on several paths). Each gives the reborrow a loan of its own, ID<A and ID<B, a child of that parent, and
  # the one made at run of the analysis is that of the loan the pointer holds there. Returns the loans a reborrow through
  # ID has as parents: these children. A listed name that is no loan is left out (its borrow is a plain address), and so
  # is one the range does not fit. A reborrow that reaches itself (r = &mut *r in a loop), or has too many parents, makes
  # no loan: it is the plain address, and what is reborrowed through it has its parents.
  REBORROW_PARENTS = 16

  def make_reborrow_children
    @loans_at = @descendants = nil
    (@reborrow_children || {}).each_value do |made|
      made.each_value do |child|
        @loans.delete(child)
        @ancestors.delete(child)
      end
    end
    @reborrow_children = {} # reborrow with several parents => {parent loan => the child loan made of it}
    @multi_reborrows.each_key { |id| reborrow_children(id, []) }
    # (keeps "A" ...) after ADDR: the pointer is a call's result, and the callee's signature says it borrows from the
    # argument that holds A, which may not be the loan the pointer carries (a function that returns `&mut w.r.x` returns a
    # borrow of what w.r refers to, and *w stays borrowed as long).
    @kept_loans = {}
    @reborrow_keeps.each do |id, names|
      kept = names.flat_map { |n| reborrow_children(n, []) }.flat_map { |n| [n] + @ancestors[n] }.uniq
      (@reborrow_children[id] || {}).each_value { |child| @kept_loans[child] = kept - [child] }
    end
  end

  # (parents "A" ... any): the pointer comes from memory (a reference in a struct), and may hold loans that the form
  # does not list. The analysis finds them (several_reborrow), they join the list, and it runs again (run). Returns
  # whether there were any. A child loan of another reborrow is listed as that reborrow.
  def adopt_found_parents
    return false if @found_parents.empty? && @found_keeps.empty?
    of = {}
    @reborrow_children.each { |id, made| made.each_value { |child| of[child] = id } }
    added = false
    @found_parents.each do |id, loans|
      loans.each do |p|
        p = of[p] || p
        next if @multi_reborrows[id][1].include?(p)
        @multi_reborrows[id][1] << p
        added = true
      end
    end
    @found_parents = {}
    @found_keeps.each do |id, loans|
      loans.each do |p|
        p = of[p] || p
        next if p == id || @reborrow_keeps[id].include?(p)
        @reborrow_keeps[id] << p
        added = true
      end
    end
    @found_keeps = {}
    make_reborrow_children if added
    added
  end

  def reborrow_children(id, visiting)
    return @loans.key?(id) ? [id] : [] unless @multi_reborrows.key?(id)
    return @reborrow_children[id].values if @reborrow_children.key?(id)
    kind, parents, off, ty, _any = @multi_reborrows[id]
    found = []
    parents.each do |p|
      next if visiting.include?(p) || p == id
      reborrow_children(p, visiting + [id]).each { |q| found << q unless found.include?(q) }
    end
    return found if reborrow_cycle?(id) || found.length > REBORROW_PARENTS
    made = {}
    found.each do |p|
      child = id + '<' + p
      @loans[child] = [nil, kind, p, off, ty, ty]
      begin
        resolve_loan(child, [])
        made[p] = child
      rescue BorrowRefused, BadIR
        @loans.delete(child)
        @ancestors.delete(child)
      end
    end
    @reborrow_children[id] = made
    made.values
  end

  def reborrow_cycle?(id)
    seen = {}
    todo = @multi_reborrows[id][1].dup
    until todo.empty?
      p = todo.pop
      return true if p == id
      next if seen[p] || !@multi_reborrows.key?(p)
      seen[p] = true
      todo.concat(@multi_reborrows[p][1])
    end
    false
  end

  # Runs the block with the loans one pointer may hold (ORIGINS), and their ancestors, as alternatives: the pointer
  # holds one of them, so an access through one does not conflict with another (r = if c { &mut s.x } else { &mut s.x }).
  # Two that could be live on one path conflicted already where the second was made.
  def with_alternatives(origins)
    return yield if origins.length < 2
    old = @alternatives
    @alternatives = {}
    origins.each do |p|
      b = base_origin(p)
      next unless b.start_with?('loan:') && @loans.key?(b[5..-1])
      @alternatives[b[5..-1]] = true
      @ancestors[b[5..-1]].each { |a| @alternatives[a] = true }
      (@kept_loans[b[5..-1]] || []).each { |a| @alternatives[a] = true }
    end
    begin
      yield
    ensure
      @alternatives = old
    end
  end

  # The loans of a place of the slot NAME, id => loan, and the drop obligations in it, in their order.
  def loans_at(name)
    unless @loans_at
      @loans_at = {}
      @loans.each { |id, loan| (@loans_at[loan[0]] ||= {})[id] = loan }
    end
    @loans_at[name] || NOTHING_AT
  end

  # The loans that LOAN is an ancestor of, in their order.
  def descendants(loan)
    unless @descendants
      @descendants = {}
      @loans.each_key { |id| @ancestors[id].uniq.each { |a| (@descendants[a] ||= []) << id } }
    end
    @descendants[loan] || NO_LOANS
  end

  def drops_at(name)
    if @drops_at_length != @drops.length
      @drops_at_length = @drops.length
      @drops_at = {}
      @drops.each { |id, d| (@drops_at[d[:root]] ||= {})[id] = d }
    end
    @drops_at[name] || NOTHING_AT
  end

  NOTHING_AT = {}.freeze

  # Whether ID is a reborrow's loan: a child of another loan.
  def reborrow?(id)
    l = @loans[id]
    !l.nil? && !l[2].nil?
  end

  def resolve_loan(id, visiting)
    raise BadIR, "unknown parent loan #{id}" unless @loans.key?(id)
    raise BadIR, "cyclic parent loan #{id}" if visiting.include?(id)
    return if @ancestors.key?(id)
    loan = @loans[id]
    parent = loan[2]
    if parent
      resolve_loan(parent, visiting + [id])
      loan[0] = @loans[parent][0]
      loan[3] += @loans[parent][3]
      @ancestors[id] = [parent] + @ancestors[parent]
    else
      @ancestors[id] = []
    end
    raise BadIR, "loan refers to unknown slot #{loan[0]}" unless @slots[loan[0]]
    loan[4] = type_width(loan[4], loan[0], loan[3])
    check_range(loan[0], loan[3], loan[4])
    semantic_bytes(loan[0], loan[3], loan[5])
    if parent
      p = @loans[parent]
      raise BorrowRefused, 'reborrow range escapes its parent' unless loan[3] >= p[3] && loan[3] + loan[4] <= p[3] + p[4]
    end
  end

  def constant_offset(x)
    raise BadIR, 'constant byte offset required' unless x.is_a?(String)
    chars = x.start_with?('-') ? x[1..-1] : x
    raise BadIR, 'constant byte offset required' if chars.empty?
    i = chars.bytesize
    while (i -= 1) >= 0
      c = chars.getbyte(i)
      raise BadIR, 'constant byte offset required' if c < 48 || c > 57
    end
    x.to_i
  end

  def expression_offset(x)
    return 0 unless bh(x) == 'offset'
    raise BadIR, 'offset form' unless x.length == 3
    expression_offset(x[1]) + constant_offset(x[2])
  end

  # A direct place, or a register defined once as a pointer cast of one (the
  # qualification conversion C++ inserts for a pointer-to-const argument).
  def cast_place(x)
    place = direct_place(x)
    return place if place || !(x.is_a?(String) && x.start_with?('%'))
    # A by-value parameter's register is the address of the callee's own copy of it (a by-value initializer_list).
    return [@byval_regs[x], 0] if @byval_regs[x]
    d = @register_defs[x]
    return nil unless d && d.length == 1 && bh(d[0]) == 'let' && d[0].length == 4
    e = d[0][3]
    return nil unless bh(e) == 'bitcast' && e.length == 3 && bh(e[1]) == 'ptr'
    return [@byval_regs[e[2]], 0] if e[2].is_a?(String) && @byval_regs[e[2]]
    direct_place(e[2])
  end

  # A register loaded from a pointer slot that the function stores once, with a direct place: the reference
  # temporary of a range-based for (__range = &v). It is a guess, for an owned source's implicit loan only: the
  # call checks that the source is that place (returned_loan), and refuses the call otherwise.
  def ref_place(x)
    return nil unless x.is_a?(String) && x.start_with?('%')
    d = @register_defs[x]
    return nil unless d && d.length == 1 && bh(d[0]) == 'let' && d[0].length == 4
    e = d[0][3]
    # A pointer-to-const conversion of it (a const member called on the range: std::set's begin()).
    return ref_place(e[2]) if bh(e) == 'bitcast' && e.length == 3 && bh(e[1]) == 'ptr'
    return nil unless bh(e) == 'load' && e.length == 3 && bh(e[1]) == 'ptr' && e[2].is_a?(IRSym) && e[2].sig == '$'
    stores = @slot_stores[e[2].name]
    return nil unless stores && stores.length == 1
    direct_place(stores[0])
  end

  def direct_place(x)
    return [x.name, 0] if x.is_a?(IRSym) && x.sig == '$'
    return nil unless bh(x) == 'offset' && x.length == 3
    base = direct_place(x[1])
    base ? [base[0], base[1] + constant_offset(x[2])] : nil
  end

  def type_width(ty, root = nil, off = 0)
    return 0 if ty == 'void' # an addr or external argument's pointee: no bytes
    desc = @layouts.lookup(ty)
    return @layouts.extent(ty) if desc
    return 8 if bh(ty) == 'ptr'
    return @layouts.field_type(ty, [])[:size] if bh(ty) == 'array'
    widths = {'bool'=>1, 'char'=>1, 'signed_char'=>1, 'unsigned_char'=>1,
              'short'=>2, 'unsigned_short'=>2, 'int'=>4, 'unsigned_int'=>4,
              'long'=>8, 'unsigned_long'=>8, 'long_long'=>8, 'unsigned_long_long'=>8,
              'float'=>4, 'double'=>8}
    return widths[ty] if widths.key?(ty)
    if root && off == 0 && @slot_info[root] && bh(ty) == bh(@slot_info[root][2]) &&
       bname(ty[1]) == bname(@slot_info[root][2][1])
      return @slot_info[root][1]
    end
    raise BorrowRefused, 'unknown aggregate access width'
  end

  def semantic_bytes(root, off, ty)
    desc = @layouts.lookup(ty)
    # An array has its elements' padding. (A C++ array is accessed by its elements.)
    return @layouts.array_bytes(ty) if desc.nil? && @deep_borrows && bh(ty) == 'array'
    return nil unless desc
    root_type = @slot_info[root][2]
    root_desc = @layouts.lookup(root_type)
    root_desc = nil if root_desc && root_desc[:opaque]
    # A byte array of the struct's exact size holds the same value (the frontend types a long double or __int128
    # value as a byte array, and passes it to a struct parameter). Its whole object is the struct's, so the struct's
    # significant bytes are the ones required.
    if root_desc.nil? && off == 0 && bh(root_type) == 'array' && root_type.length == 3 && root_type[2] == 'unsigned_char' &&
       root_type[1].is_a?(String) && root_type[1].to_i == desc[:size] && desc[:size] == @slot_info[root][1]
      return desc[:used]
    end
    # A root without a layout of its own (a Rust enum, whose variants overlap) has only untyped bytes, so a
    # described value may lie at any offset inside it: a variant's payload.
    # An empty class (no fields: an allocator, a comparator) holds no state, so a borrow of it needs no byte and names
    # no subobject's state. EDG lays an empty base out at no offset of its own, and the record omits it.
    return [] if desc[:used].empty? && desc[:objects] == [[0, @layouts.key(ty)]]
    # A Rust enum's record describes one variant (MonomirStd.layout); a borrow of another's payload is of bytes that it leaves out.
    root_desc = nil if root_desc && @deep_borrows && !root_desc[:objects].include?([off, @layouts.key(ty)])
    if root_desc && !root_desc[:objects].include?([off, @layouts.key(ty)])
      raise BorrowRefused, 'semantic aggregate borrow does not match a declared subobject'
    end
    desc[:used]
  end

  def check_range(root, off, width)
    raise BadIR, "unknown local slot #{root}" unless @slot_info[root]
    raise BorrowRefused, 'local access is outside its storage range' unless off >= 0 && width >= 0 && off + width <= @slot_info[root][1]
  end

  def byte_key(root, off)
    @slot_keys.byte(@slot_info[root][0], off)
  end

  def pointer_key(root, off, width)
    @slot_keys.pointer(@slot_info[root][0], off, width)
  end

  def overlaps(a, n, b, m)
    n > 0 && m > 0 && a < b + m && b < a + n
  end

  # owned:ID is a pointer into memory that the place loan ID borrows owns (a string's buffer): see owned_loan.
  # An owned pointer given through a loan the call did not take (a reference parameter's) also names the owner's bytes
  # in that loan's slot, owned:ID @OFF+WIDTH, so that a mutation of other bytes through the loan leaves it (see
  # expire_owned); the loan is ID all the same.
  def owned_loan(origin)
    return nil unless origin.start_with?('owned:')
    i = origin.index(' @') || origin.index(' #')
    i ? origin[6...i] : origin[6..-1]
  end

  # Disjoint element references (docs/notes/pathb-borrowck.md, "Disjoint element references"). An owned pointer that
  # an element source ((owned K KIND (index N)) or (elem N)) gave carries ' #DESC@D' after its range: DESC names the
  # element of the owner's memory that the call selected, D is how far into that element the pointer has moved. DESC is
  # "c|INDEX|SIZE" for a constant index, "s|SYM|SIZE" for an index known as a symbolic value (see sym_value); SIZE is
  # the element size from the call's result type. A pointer without a tag may reach any element.
  def elem_tag(origin)
    i = origin.index(' #')
    return nil unless i
    desc, delta = origin[i + 2..-1].split('@')
    [desc, delta.to_i]
  end

  def elem_strip(origin)
    i = origin.index(' #')
    i ? origin[0...i] : origin
  end

  # An owned pointer moved by DELTA bytes (a field's address, an element address through a constant index). It stays
  # within its element only when the whole displacement does; any other movement (a dynamic index, a displacement past
  # the element or before it) may reach the other elements, so the pointer loses its tag and its loan may reach
  # them too (the loan's element is dropped for the whole function: elem_demoted).
  def elem_move(origin, delta)
    tag = elem_tag(origin)
    return origin unless tag
    size = tag[0].split('|')[2].to_i
    at = tag[1] + delta
    return elem_strip(origin) + ' #' + tag[0] + '@' + at.to_s if at >= 0 && at < size
    elem_lose(origin)
  end

  def elem_lose(origin)
    id = owned_loan(origin)
    @elem_demoted[id] = true if id
    elem_strip(origin)
  end

  # Whether the elements DESC1 and DESC2 (element descriptors) are provably different elements of one container, so
  # that their byte ranges of the owner's memory cannot overlap. Constants differ as indices of one element size;
  # symbolic indices are the same value plus different constants (see sym_value).
  def elem_disjoint?(desc1, desc2)
    return false unless desc1 && desc2
    a = desc1.split('|')
    b = desc2.split('|')
    return false unless a.length == 3 && b.length == 3 && a[0] == b[0] && a[2] == b[2] && a[2].to_i > 0
    if a[0] == 'c'
      size = a[2].to_i
      return !overlaps(a[1].to_i * size, size, b[1].to_i * size, size)
    end
    x = a[1].split(',')
    y = b[1].split(',')
    return false unless x.length == 5 && y.length == 5 && x[0] == y[0] && x[1] == y[1] && x[3] == y[3]
    # value = conv(token + K0) + K1: one of the two constants differs and the other is the same
    (x[2] != y[2]) != (x[4] != y[4])
  end

  # An element of one of the elements the loan ID's pointers reach is being selected by the call in progress
  # (@elem_new): the owned pointers and loans of the same container that provably select another element stay.
  def elem_apart?(desc)
    @elem_new && desc && elem_disjoint?(desc, @elem_new)
  end

  # A pointer that a body checked against a declared contract loads from the memory of an argument with an owned
  # source, and that the body did not store there: the contract says it points to memory that argument owns (a
  # string's buffer pointer). This is the part of an owned contract the checker trusts. Summary inference never
  # assumes it: a pointer member may well point elsewhere, into a local even.
  def owned_field(root)
    return nil unless @summary && @summary[:declared] && @summary[:alias]
    i = @params.index { |q| @regions[q[0]] && @regions[q[0]][:name] == root }
    return nil unless i && @summary[:alias].any? { |a| a[:owned] && a[:arg] == i }
    @owned_seen = true
    ['owned:' + root]
  end

  def base_origin(origin)
    origin.start_with?('view:') ? @views[origin[5..-1].to_i][0] : origin
  end

  def address(origin)
    delta = 0
    if origin.start_with?('view:')
      origin, delta = @views[origin[5..-1].to_i]
      # A ranged view of a loan has no one offset (a loan's range, or a span or loaded argument's region).
      return nil if delta.nil? && origin.start_with?('loan:')
    end
    return [ORIGIN_LOCALS[origin] ||= origin[6..-1].freeze, delta, nil] if origin.start_with?('local:')
    if origin.start_with?('loan:')
      id = origin[5..-1]
      return [@loans[id][0], @loans[id][3] + delta, id]
    end
    nil
  end

  # A ranged view points somewhere within the array its base names: the whole
  # array slot, or the range of a loan of one. Dynamic indices produce it, and
  # so does a join of different offsets from one base.
  def ranged?(origin)
    origin.start_with?('view:') && @views[origin[5..-1].to_i][1].nil?
  end

  # A pointer into the object a (loaded K OFF) source names, moved by a dynamic index (`strtab + off`): C++ pointer
  # arithmetic stays within the object the stored pointer pointed into, which is the loaded region. The view keeps the
  # region's loan, so the returned pointer still names the stored pointer's object; the region is address-only, so any
  # access through the view is contract-address-only (see access).
  def loaded_view?(base)
    return false unless base.start_with?('loan:')
    id = base[5..-1]
    loan = @loans[id]
    # (the loan's own root first: no region is asked for a loan of another's)
    return false unless loan && loan[0] == id
    @regions.each_value { |r| return true if r[:loaded] && r[:name] == id }
    false
  end

  # The pointer of a (span T) argument, moved by a dynamic index or past its declared element (`s[i]`, `s + 1`, `p++`
  # in a loop): the rest of the object it points into, where the caller's contract puts the read. Only the region's own
  # loan, which lasts the whole call: a pointer that went through another loan keeps its own bounds.
  def span_view?(base)
    return false unless base.start_with?('loan:')
    id = base[5..-1]
    loan = @loans[id]
    return false unless loan && id == loan[0]
    @regions.each_value { |r| return true if r[:span] && r[:name] == id }
    false
  end

  # A refusal for pointer arithmetic on a scalar argument's pointer: summary inference then tries (span T) for that
  # argument (the region name, in span_hint), whose pointer may be moved anywhere in the rest of its object.
  def note_span_hint(base)
    return unless base.start_with?('loan:') && @loans[base[5..-1]]
    note_span_region(@loans[base[5..-1]][0])
  end

  def note_span_region(root)
    r = @regions.values.find { |q| q[:name] == root }
    @span_hint = root if r && !r[:loaded] && !r[:held] && !r[:span] && r[:type].is_a?(String) && BorrowLayouts::PRIMITIVES.key?(r[:type])
    # The same for the object of a plain pointer member that the summary reaches (held K OFF MODE): inference then tries (held K OFF span).
    @member_span_hint = root if r && r[:held] && !r[:span] && @pheld_regions[root] && r[:type].is_a?(String) && BorrowLayouts::PRIMITIVES.key?(r[:type])
  end

  def region_view?(base)
    loaded_view?(base) || span_view?(base)
  end

  def array_range(base)
    if base.start_with?('local:')
      root = base[6..-1]
      lo, n, own = 0, @slot_info[root] && @slot_info[root][1], nil
    elsif base.start_with?('loan:')
      own = base[5..-1]
      root, lo, n = @loans[own][0], @loans[own][3], @loans[own][4]
    else
      return nil
    end
    # A const array (`const std::uint64_t parts[2]`, a range-for's range) is an array all the same.
    return nil unless @slot_info[root] && bh(unconst(@slot_info[root][2])) == 'array'
    return nil if !@regions.empty? && @regions.values.any? { |r| r[:name] == root }
    [root, lo, n, own]
  end

  # The pointers a load of width 8 through a ranged pointer into a local array of pointers may give: the one stored in
  # some element, so the union of every element's. Elements are aligned and each holds one pointer, so a pointer
  # of unknown provenance, or one the checker does not know (an element never stored as a pointer), makes the result
  # unknown, as it was. (A string table, `for (const char *s : {"a", "b"})`, then names its literals.)
  def ranged_pointer_values(origin, state)
    range = array_range(base_origin(origin))
    return ['unknown'] unless range
    root, lo, n, = range
    element = unconst(@slot_info[root][2])[2]
    return ['unknown'] unless bh(element) == 'ptr' && lo % 8 == 0 && n % 8 == 0 && n > 0
    values = []
    (lo / 8...(lo + n) / 8).each do |i|
      v = state[pointer_key(root, i * 8, 8)]
      return ['unknown'] if v.nil? || v.include?('unknown') || v.include?(INIT_POINTER)
      values.concat(v)
    end
    values.uniq
  end

  def ranged(origin)
    base = base_origin(origin)
    return base if base.start_with?('expired:') || base.start_with?('ended:')
    return base if base == 'external' # see project
    return elem_lose(base) if owned_loan(base)
    unless array_range(base) || region_view?(base)
      note_span_hint(base)
      # (a pointer loaded from argument memory, which no summary of this run names: SummaryInference#search_members offers the member)
      @moved_unknown = true if base == 'unknown'
      raise BorrowRefused, 'pointer arithmetic requires a local array object'
    end
    pair = [base, nil]
    unless @view_ids.key?(pair)
      @view_ids[pair] = 'view:' + @views.length.to_s
      @views << pair
    end
    @view_ids[pair]
  end

  # Merge the origins of one base at different offsets into its ranged view,
  # so that a pointer advanced in a loop converges.
  def widened_base?(base)
    return false unless base.start_with?('local:') || (base.start_with?('loan:') && @loans.key?(base[5..-1]))
    array_range(base) || region_view?(base) ? true : false
  end

  def widen(values)
    return values if values.length < 2 # a base needs two members to be widened
    i = 0
    i += 1 while i < values.length && !widened_base?(base_origin(values[i]))
    return values if i == values.length # most
    groups = {}
    values.each do |p|
      base = base_origin(p)
      next unless base.start_with?('local:') || base.start_with?('loan:')
      (groups[base] ||= []) << p
    end
    groups.each do |base, ps|
      next if ps.length < 2 || !widened_base?(base)
      values = (values - ps + [ranged(base)]).uniq.sort
    end
    values
  end

  def project(origin, offset)
    base = base_origin(origin)
    return base if base.start_with?('expired:') || base.start_with?('ended:')
    # A place inside external memory is external memory: pointer arithmetic stays within the object it
    # started in, which is not this frame's storage (no local address reaches external memory, see the
    # stores), and accesses to external memory are not tracked.
    return base if base == 'external'
    # So is a place inside the exception object (its accesses are not tracked either, and it ends with its handler).
    return base if base == 'eh'
    return elem_move(base, offset) if owned_loan(base)
    return origin if ranged?(origin)
    old = origin.start_with?('view:') ? @views[origin[5..-1].to_i][1] : 0
    # A span argument's pointer moved past its element is a view of the rest of the object (see span_view?).
    return ranged(origin) if span_view?(base) && (old + offset != 0 || (address(origin) && address(origin)[1] + offset != 0))
    raise BorrowRefused, 'projection requires known local pointer provenance' unless address(origin)
    a = address(origin)
    begin
      check_range(a[0], a[1] + offset, 0)
    rescue BorrowRefused
      note_span_hint(base)
      raise
    end
    # (A Rust pointer that a callee stored or gave back is moved by 0: the pointer it was.)
    return base if @deep_borrows && old + offset == 0 && base.start_with?('loan:')
    pair = [base, old + offset]
    unless @view_ids.key?(pair)
      @view_ids[pair] = 'view:' + @views.length.to_s
      @views << pair
    end
    @view_ids[pair]
  end

  # A virtual base of a library class (std::basic_ios of an ifstream, an istringstream) is found through the object's
  # vtable: the front end loads the base's offset from it and adds it to the object's address, an index the checker
  # cannot know. The object has an opaque record (one untyped byte array over the whole object, set up as a whole by
  # the class's constructor contract and touched only through contracts), so the base lies inside it and a borrow of it
  # is modeled at the object's first byte: whichever bytes it names are untyped, initialized together and exclusive
  # together. Only the start of a local object with an opaque record is such a base; any other dynamic index stays a
  # ranged view of an array (docs/notes/pathb-borrowck.md, "C++ input and file streams").
  def virtual_base_projection(origin)
    a = address(origin)
    return nil unless a && a[1] == 0 && @slot_info[a[0]] && !@regions.values.any? { |r| r[:name] == a[0] }
    return nil unless opaque_root?(a[0])
    project(origin, 0)
  end

  def opaque_root?(root)
    desc = @slot_info[root] && @layouts.lookup(@slot_info[root][2])
    desc && desc[:opaque]
  end

  # Rust gives all the references a local holds the lifetimes of its type, so what one of them referred to stays borrowed
  # while the local is used, even after the reference is assigned (`w.r = &mut t; s.x = 1; w.r.x = 2`), and any use of
  # the local, of whatever part, is a use of all of it. linger:SLOT holds the pointers that were overwritten in a slot; an
  # assignment of the whole local starts over.
  def linger_key(root)
    (@linger_keys ||= {})[root] ||= "linger:#{@slot_info[root][0]}".freeze
  end

  def slot_pointer_values(root, state)
    prefix = ((@ptr_prefixes ||= {})[root] ||= "pointer:#{@slot_info[root][0]}:".freeze)
    out = []
    state.each_in(prefix) { |_key, values| out.concat(values) }
    out.uniq
  end

  LET_GO = ['store', ['ptr', 'void']].freeze
  NULL_POINTER = ['null', ['ptr', 'void']].freeze

  def linger(root, values, state)
    return if @dropping
    kept = values.reject { |v| v == 'unknown' || v == 'external' || v == INIT_POINTER }
    state[linger_key(root)] = ((state[linger_key(root)] || []) + kept).uniq.sort unless kept.empty?
  end

  # A local that ends while a slot may still hold a reference to it (one a call may have left there, or one written over since):
  # an error for the caller's memory, and for a local's where that is used again (use_slot).
  def end_lingering(state, origins, ended)
    origins += origins.filter_map { |o| 'expired:' + o.split(':', 2)[1] if o.start_with?('loan:') }
    state.keys_of('linger').each do |key|
      next unless state[key].any? { |p| origins.include?(base_origin(p)) }
      gone = state[key].select { |p| origins.include?(base_origin(p)) }
      region = @regions.values.find { |r| linger_key(r[:name]) == key }
      gone.each { |p| diagnostic('loan-conflict', ended.split(':', 2)[1] + ' (' + base_origin(p).split(':', 2)[1] + ')') } if region
      state[key] = (state[key] - gone + [ended]).uniq.sort
    end
  end

  def use_slot(root, off, width, read, state)
    return if @dropping || @regions.values.any? { |r| r[:name] == root }
    whole = !read && off == 0 && width == @slot_info[root][1]
    # (a call that writes the whole local through a reference to it is a use of the reference's type, so of the local's)
    @slot_uses << root if @slot_uses && (!whole || @slot_call) && !@slot_uses.include?(root)
    return if whole
    held = slot_pointer_values(root, state) + (state[linger_key(root)] || [])
    record_loan_values(held)
    held.each do |p|
      id = p.start_with?('expired:') ? base_origin(p)[8..-1] : nil
      gone = p.start_with?('ended:') ? p.split(':', 2)[1] : id && state['loan:' + id] == ['ended'] && @loans[id] && state[byte_key(@loans[id][0], 0)] == ['dead'] ? @loans[id][0] : nil
      diagnostic('loan-conflict', gone + ' (' + root + ')') if gone
    end
  end

  def forget_pointer_values(root, off, width, state)
    if @deep_borrows
      if off == 0 && width == @slot_info[root][1]
        state.delete(linger_key(root))
      else
        prefix = ((@ptr_prefixes ||= {})[root] ||= "pointer:#{@slot_info[root][0]}:".freeze)
        old = []
        state.each_in(prefix) do |key, values|
          parts = key.split(':')
          old.concat(values) if overlaps(off, width, parts[2].to_i, parts[3].to_i)
        end
        linger(root, old, state)
      end
    end
    # Every caller is a write that may reach these bytes, which may end a string in them (see strz_key).
    drop_str_windows(root, off, width, state)
    prefix = ((@ptr_prefixes ||= {})[root] ||= "pointer:#{@slot_info[root][0]}:".freeze)
    state.keys_in(prefix).each do |key|
      parts = key.split(':')
      state[key] = UNKNOWN_VAL if overlaps(off, width, parts[2].to_i, parts[3].to_i)
    end
    # A plain pointer member the summary reaches has no entry while it holds the pointer on entry (its held region's loan): a write
    # that may reach it leaves it unknown, as one with an entry is.
    @pheld.each_key do |k|
      state[pointer_key(root, k[1], 8)] ||= UNKNOWN_VAL if k[0] == root && overlaps(off, width, k[1], 8)
    end
    @intact.each_key do |k|
      state[pointer_key(root, k[1], 8)] ||= UNKNOWN_VAL if k[0] == root && overlaps(off, width, k[1], 8)
    end
  end

  # A NUL-terminated string known to start at OFF of ROOT, within its first N bytes (counted-write-str): the entry
  # strz:SLOT:OFF holds N. It is a must fact. A join with a state that lacks it holds two values, which no check
  # accepts, and any write that may reach a byte of the window removes it.
  def strz_key(root, off)
    @has_strz = true
    'strz:' + @slot_info[root][0].to_s + ':' + off.to_s
  end

  def drop_str_windows(root, off, width, state)
    return unless @has_strz
    prefix = ((@strz_prefixes ||= {})[root] ||= "strz:#{@slot_info[root][0]}:".freeze)
    state.keys_in(prefix).each do |k|
      v = state[k]
      state.delete(k) if v.length != 1 || overlaps(off, width, k.split(':')[2].to_i, v[0].to_i)
    end
  end

  def drop_all_str_windows(root, state)
    drop_str_windows(root, 0, @slot_info[root][1], state)
  end

  # The window length of the string that starts at OFF of ROOT, or nil.
  def string_window(root, off, state)
    v = state[strz_key(root, off)]
    return nil unless v && v.length == 1
    n = v[0].to_i
    return nil unless n > 0 && off + n <= @slot_info[root][1]
    (0...n).each do |k|
      b = state[byte_key(root, off + k)]
      return nil unless b && !b.include?('dead') && !b.include?('moved') && !b.include?('dropped')
    end
    n
  end

  # Every byte of [OFF, OFF + WIDTH) of ROOT that may be uninitialized lies in a string window: a string write may
  # have initialized it (it wrote up to its terminator, which is not known), so a read of it is refused, not an error.
  def str_window_cover?(root, off, width, state)
    windows = []
    prefix = 'strz:' + @slot_info[root][0].to_s + ':'
    state.keys_in(prefix).each do |k|
      woff = k.split(':')[2].to_i
      n = string_window(root, woff, state)
      windows << [woff, n] if n
    end
    return false if windows.empty?
    (0...width).each do |i|
      next unless (state[byte_key(root, off + i)] || []).include?('uninitialized')
      return false unless windows.any? { |w, n| off + i >= w && off + i < w + n }
    end
    true
  end

  def write_memory(root, off, width, state, provenance = nil)
    drop_str_windows(root, off, width, state)
    forget_pointer_values(root, off, width, state)
    slot, size = @slot_info[root]
    entries = state.entries(@slot_keys.byte(slot, 0))
    whole = entries && off >= 0 && off + width <= size && @slot_keys.whole(slot, entries)
    if whole && whole[0] != 'dead' && (whole[0] == 'initialized' || (off == 0 && width == size))
      set_storage(root, 'initialized', state) unless whole[0] == 'initialized'
    else
      change_bytes(root, off, width, state, 'write') { |old| status_set(old, 'initialized') }
    end
    state[pointer_key(root, off, width)] = provenance if provenance
  end

  # A store through a pointer that may name several places writes one of them. Each must allow the write, which
  # the caller has checked, and each may keep its old contents: its bytes may become initialized, and a stored
  # pointer joins the provenance it may replace (nothing, if the bytes were never initialized).
  def weak_store(dest, width, provenance, state)
    dest.each do |p|
      raise BorrowRefused, 'store through an aliased destination' if ranged?(p)
      a = address(p)
      next unless a # ended storage or an expired loan, already diagnosed
      root, off = a
      check_marked_store(root, off, width, provenance)
      # (In Rust a value that owes a drop is not replaced through a pointer without it: a store through a `&mut` is to a part.)
      raise BorrowRefused, 'store through an aliased destination into drop-obligated storage' if !(@deep_borrows && base_origin(p).start_with?('loan:')) && drops_at(root).values.any? { |d| !d[:object] && d[:root] == root }
      if provenance && @regions.values.any? { |r| r[:name] == root }
        raise BorrowRefused, 'store of unknown pointer provenance into argument memory' if provenance.include?('unknown')
        check_escape(root, off, provenance)
      end
      drop_str_windows(root, off, width, state)
      key = pointer_key(root, off, width)
      old = state[key]
      unless old || !provenance
        set = (0...width).any? { |i| (state[byte_key(root, off + i)] || []).include?('initialized') }
        old = set ? ['unknown'] : []
      end
      prefix = 'pointer:' + @slot_info[root][0].to_s + ':'
      state.keys_in(prefix).each do |k|
        next if k == key
        parts = k.split(':')
        state[k] = ['unknown'] if overlaps(off, width, parts[2].to_i, parts[3].to_i)
      end
      if provenance
        state[key] = (old + provenance).uniq.sort
      elsif state[key]
        state[key] = ['unknown']
      end
      change_bytes(root, off, width, state, 'weak-write') { |old| old.flat_map { |s| s == 'dead' ? [s] : [s, 'initialized'] }.uniq.sort }
    end
    state
  end

  # A store of WIDTH bytes at OFF of ROOT, of pointer values V (nil for a scalar): a pointer stored into an external
  # field must be external memory (null is), and a reference member of an argument region is never rebound (its
  # object's members bind them when it is made; the caller keeps the pointer it knows).
  def check_marked_store(root, off, width, v)
    # (a member that the summary says the function may set: an into effect)
    return if @deep_borrows && width == 8 && @into_loaded.any? { |dest, o, *_rest| dest == root && o == off }
    if bound_region?(root) && marked_overlap?(root, off, width)
      @bound_region = root
      raise BorrowRefused, 'store into a reference member of argument memory'
    end
    return unless v && marked_overlap?(root, off, width, true)
    raise BorrowRefused, 'pointer store over part of an external field' unless width == 8 && external_field?(root, off)
    raise BorrowRefused, 'store of unknown pointer provenance into an external field' if v.include?('unknown')
    # A pointer into an argument region names that argument, so summary inference can make it external in turn (a
    # constructor of a tagged value stores its object pointer).
    v.each do |p|
      next if p == 'external'
      region = @summary && @regions.values.find { |r| r[:name] == storage(p) && !r[:held] && !r[:loaded] }
      if region
        @ext_kept[region[:name]] = true
        next diagnostic('external-argument', region[:name])
      end
      diagnostic('external-field', root + '[' + off.to_s + ']')
    end
  end

  # Marks of a function for the inliner, the linker and the pruning, which say nothing about what its body does.
  CODEGEN_MARKS = %w[noinline always-inline used section].freeze

  # The statuses OLD of a byte that TO takes the place of, but where the storage is dead.
  # The states that the bytes OFFS (all if nil) of the N bytes of ROOT at LO have, each once.
  def byte_statuses(root, lo, n, offs, state)
    slot, size = @slot_info[root]
    entries = state.entries(@slot_keys.byte(slot, 0))
    out = last = nil
    if offs
      offs.each do |i|
        v = (entries && entries[@slot_keys.byte(slot, lo + i)]) || STORAGE_STATUS['dead']
        next if v.equal?(last)
        out = with_statuses(out, v)
        last = v
      end
      return out || []
    end
    return [] unless n > 0
    whole = entries && lo >= 0 && lo + n <= size && @slot_keys.whole(slot, entries)
    return whole if whole
    i = 0
    while i < n
      v = (entries && entries[@slot_keys.byte(slot, lo + i)]) || STORAGE_STATUS['dead']
      unless v.equal?(last)
        out = with_statuses(out, v)
        last = v
      end
      i += 1
    end
    out
  end

  # OUT | V. Most often V is one status that OUT has: `|` would make a table to find that.
  def with_statuses(out, v)
    return v unless out
    v.length == 1 && out.include?(v[0]) ? out : out | v
  end

  def status_set(old, to)
    return STORAGE_STATUS[to] || [to] unless old.empty? || old.include?('dead')
    old.map { |s| s == 'dead' ? s : to }.uniq.sort
  end

  STORAGE_STATUS = {'dead' => SlotKeys::DEAD, 'uninitialized' => SlotKeys::UNINITIALIZED, 'initialized' => SlotKeys::INITIALIZED,
                    'dropped' => ['dropped'].freeze}.freeze

  # Gives each of the N bytes of ROOT at LO the states that the block makes of those it has: of OFFS among them only, or with REST of the
  # others only. The candidates that are tried on a function do the same to the same objects over and over, so what a change makes of a
  # record is kept with the slot's keys: STEP names the change, which must say all that the block's result depends on but the states it is given.
  def change_bytes(root, lo, n, state, step, offs = nil, rest = false)
    slot, size = @slot_info[root]
    entries = n > 8 && lo >= 0 && lo + n <= size ? state.entries(@slot_keys.byte(slot, 0)) : nil
    if entries.nil?
      at = rest ? (0...n).to_a - offs : offs || (0...n).to_a
      at.each do |i|
        k = byte_key(root, lo + i)
        old = state[k] || STORAGE_STATUS['dead']
        now = yield(old)
        state[k] = now unless now.equal?(old)
      end
      return
    end
    step = "#{step}:#{lo}:#{n}:#{rest}"
    from = @slot_keys.record(slot, size, entries)
    to = @slot_keys.changed(slot, step, offs, from)
    unless to
      at = rest ? (0...n).to_a - offs : offs || (0...n).to_a
      made = from.dup
      last = now = nil
      at.each do |i|
        k = @slot_keys.byte(slot, lo + i)
        old = made[k] || STORAGE_STATUS['dead']
        unless old.equal?(last)
          last = old
          now = yield(old)
        end
        made[k] = now unless now.equal?(old)
      end
      to = made == from ? from : @slot_keys.record(slot, size, made)
      @slot_keys.keep_change(slot, step, offs, from, to)
    end
    state.set_bucket(@slot_keys.byte(slot, 0), to) unless to.equal?(from)
  end

  def set_storage(root, status, state)
    slot, size = @slot_info[root]
    state.set_bucket(@slot_keys.byte(slot, 0), @slot_keys.storage(status, slot, size))
  end

  def reset_storage(root, state, status, clear_pointers = true)
    state.delete(linger_key(root)) if @deep_borrows
    state.delete(leak_key(root)) if @assume && status != 'dropped'
    drop_all_str_windows(root, state)
    forget_sym(root, 0, @slot_info[root][1], state) if @track_syms
    set_storage(root, status, state)
    state.keys_in(@slot_keys.pointer_prefix(@slot_info[root][0])).each { |key| state[key] = ['unknown'] } if clear_pointers
  end

  def same_type?(a, b)
    return a.is_a?(IRStr) && b.is_a?(IRStr) && a.to_s == b.to_s if a.is_a?(IRStr) || b.is_a?(IRStr)
    if a.is_a?(Array) || b.is_a?(Array)
      return false unless a.is_a?(Array) && b.is_a?(Array) && a.length == b.length
      return a.each_with_index.all? { |v, i| same_type?(v, b[i]) }
    end
    a == b
  end

  def drop_key(id)
    'drop:' + id
  end

  # Obligations inside different variants of one enum value: (variant "GROUP" K) names the enum (GROUP) and the variant
  # (K) of each enum around the value. Two that differ in the variant of a common enum are alternatives: at most one
  # of them holds a value, so they may share bytes. An obligation of a variant is live where that variant was built
  # (drop-live), `other:GROUP` where the enum GROUP holds another ((drop-vacant ID GROUP)), and either where the value came
  # from elsewhere (drop-maybe: a call's result, a move of the whole enum, a write through a reference). In the arm of a
  # switch on the tag, (variant-is GROUP K) says which: see variant_is. The drop of an `other` obligation does nothing.
  def variant_alternatives?(a, b)
    return false unless a && b
    a.any? { |g, k| b.any? { |g2, k2| g == g2 && k != k2 } }
  end

  # The drop flags of the obligation D, FLAGS, where the enum GROUP holds its variant K. An arm no path takes keeps no value
  # (a variant that was not built).
  def variant_flags(d, flags, group, k)
    v = d[:variants]&.find { |g, _| g == group }
    return flags unless v
    other = 'other:' + group
    return [other] if v[1] != k
    known = flags - [other]
    known.empty? ? flags : known
  end

  # (variant-is GROUP K), for the state and for what guard flags keep of it (guard_flags_setup).
  def variant_is(x, state)
    raise BadIR, 'variant-is form' unless x.length == 3 && x[1].is_a?(IRStr) && x[2].is_a?(String) && x[2] =~ /\A[0-9]+\z/
    group = x[1].to_s
    k = x[2].to_i
    @variant_drops ||= @drops.each_with_object({}) { |(id, d), of| (d[:variants] || []).each { |g, _| (of[g] ||= {})[id] = d } }
    (@variant_drops[group] || NOTHING_AT).each do |id, d|
      key = drop_key(id)
      state[key] = variant_flags(d, state[key], group, k)
      next if @guard_flags.empty?
      guard_flags_of([@state_keys.ids[key]]).each do |flag|
        %w[0 1].each do |v|
          kept = state["guard#{v}:#{flag}:#{key}"]
          state["guard#{v}:#{flag}:#{key}"] = variant_flags(d, kept, group, k) if kept
        end
      end
    end
    @shadow_fresh = true # all of them
    state
  end

  def other_variant(d)
    'other:' + d[:variants][0][0]
  end

  def reset_drop_flags(root, state, status)
    drops_at(root).each_key { |id| state[drop_key(id)] = [status] }
  end

  def check_pending_drops(state, root = nil)
    (root ? drops_at(root) : @drops).each_key do |id|
      flags = state[drop_key(id)]
      # (C++ code has no drop of its own to forget: with --assume-calls this says nothing of the source.)
      diagnostic('missing-drop', id) if flags.include?('live') && !@assume
      diagnostic('unarmed-drop-value', id) if flags.include?('building')
    end
  end

  # A C++ object (an object obligation) keeps its registration through writes: its constructor and its members'
  # assignments write it. A write to it once its destructor has run is refused (see access).
  def object_slot?(root)
    drops_at(root).values.any? { |d| d[:object] && d[:root] == root }
  end

  # TY, when given, is the type of a typed store: one that covers the whole obligation but is not of its
  # type writes a field of it (a struct of one field), which keeps the value. AT is the pointer written through: Rust's
  # `*r = v` drops the old value by a call of its drop glue on r, so the variable goes on owing one value.
  def track_drop_write(root, off, width, state, ty = nil, at = nil)
    return if @deep_borrows && at && base_origin(at).start_with?('loan:')
    drops_at(root).each do |id, d|
      next if d[:object]
      next unless overlaps(off, width, d[:off], d[:width])
      flags = state[drop_key(id)]
      full = off <= d[:off] && off + width >= d[:off] + d[:width] && (ty.nil? || same_type?(ty, d[:type]))
      if d[:variants]
        # The write may build another variant in these bytes: the events after it say which obligations hold a value.
        diagnostic('overwrite-live-drop', id) if full && (flags == ['live'] || (@deep_borrows && flags.include?('live')))
        next
      end
      diagnostic('overwrite-live-drop', id) if full && flags.include?('live')
      state[drop_key(id)] = flags.map { |f| ['dead', 'live'].include?(f) ? f : 'building' }.uniq.sort
    end
  end

  def track_drop_transfer(root, off, width, ty, moving, state)
    drops_at(root).each do |id, d|
      next unless overlaps(off, width, d[:off], d[:width])
      # A C++ move leaves the source a live object, which is still destroyed: never vacant.
      raise BorrowRefused, 'value transfers of C++ objects are not ownership moves' if d[:object] && moving
      next if d[:object]
      exact = off == d[:off] && width == d[:width] && same_type?(ty, d[:type])
      flags = state[drop_key(id)]
      if moving && !exact && d[:variants] && flags != ['live']
        # A value of another variant moves out of these bytes: this one held none there.
        state[drop_key(id)] = flags.map { |f| f == 'live' ? (@deep_borrows ? other_variant(d) : 'vacant') : f }.uniq.sort
        next
      end
      if moving && !exact
        raise BorrowRefused, 'partial or reinterpreted moves of drop-obligated values require cleanup contracts'
      end
      if !moving && exact && flags.include?('live')
        raise BorrowRefused, 'copy of a drop-obligated value requires a copy contract'
      end
      next unless moving
      diagnostic('move-unarmed-drop', id) if flags.include?('building')
      state[drop_key(id)] = flags.map { |f| f == 'live' ? 'vacant' : f }.uniq.sort
    end
  end

  # (move N ...) of ROOT[OFF, OFF + WIDTH): the value moves with every obligation inside it.
  def move_drop_obligations(root, off, width, state)
    drops_at(root).each do |id, d|
      next unless overlaps(off, width, d[:off], d[:width])
      flags = state[drop_key(id)]
      unless (off <= d[:off] && d[:off] + d[:width] <= off + width) || (d[:variants] && flags != ['live'])
        raise BorrowRefused, 'partial or reinterpreted moves of drop-obligated values require cleanup contracts'
      end
      diagnostic('move-unarmed-drop', id) if flags.include?('building')
      state[drop_key(id)] = flags.map { |f| f == 'live' ? 'vacant' : f }.uniq.sort
    end
  end

  def drop_event(x, state)
    unless (x.length == 2 || (bh(x) == 'drop-vacant' && x.length == 3 && x[2].is_a?(IRStr))) && x[1].is_a?(IRStr) && @drops.key?(x[1].to_s)
      raise BadIR, 'drop event requires a declared obligation ID'
    end
    id = x[1].to_s
    d = @drops[id]
    return object_event(x, id, d, state) if d[:object]
    flags = state[drop_key(id)]
    root, off, width = d[:root], d[:off], d[:width]
    place = project('local:' + root, off)
    if bh(x) == 'drop-vacant' || bh(x) == 'drop-maybe'
      raise BadIR, bh(x) + ' requires an obligation inside an enum variant' unless d[:variants]
      keep = flags & ['dead']
      raise BadIR, 'drop-vacant names an enum around the obligation' if x[2] && d[:variants].none? { |g, _| g == x[2].to_s }
      state[drop_key(id)] = if !keep.empty?
                              keep
                            elsif bh(x) == 'drop-maybe'
                              @deep_borrows ? (d[:variants].map { |g, _| 'other:' + g } + ['live']).sort : ['live', 'vacant']
                            else
                              [x[2] ? 'other:' + x[2].to_s : 'vacant']
                            end
      return state
    end
    if bh(x) == 'drop-live'
      diagnostic('drop-already-live', id) if flags.include?('live') && !d[:variants]
      access(place, state, true, nil, width, d[:type])
      live_storage = (0...width).all? { |i| !(state[byte_key(root, off + i)] || ['dead']).include?('dead') }
      complete = d[:required].all? { |i| state[byte_key(root, off + i)] == ['initialized'] }
      state[drop_key(id)] = ['live'] if live_storage && complete
      return state
    end
    # A guarded cleanup of a value inside an enum variant, where no path holds one, does nothing: mrustc drops the old
    # value of a local it assigns on several branches under a flag, before the local's storage has started on some.
    return state if bh(x) == 'drop-state-if-live' && d[:variants] && !flags.include?('live') && !flags.include?('building')
    diagnostic('drop-outside-storage', id) if flags.include?('dead')
    diagnostic('unarmed-drop-value', id) if flags.include?('building')
    if bh(x) == 'drop-state'
      diagnostic('drop-not-live', id) if flags.include?('vacant')
      diagnostic('double-drop', id) if flags.include?('dropped')
    end
    return state unless flags.include?('live')
    # Whole-value arming and moves maintain correlation between a live flag
    # and initialized required bytes. Guarded cleanup reads only live paths.
    guarded = state.dup
    d[:required].each do |i|
      key = byte_key(root, off + i)
      unless state[key].include?('initialized')
        # An alternative of the variant that was dropped or moved out of these bytes: it holds no value on any path.
        if d[:variants]
          state[drop_key(id)] = (flags - ['live'] + [@deep_borrows ? other_variant(d) : 'vacant']).uniq.sort
          return state
        end
        raise BorrowRefused, 'drop flag initialization invariant is not established'
      end
      guarded[key] = ['initialized']
    end
    @dropping = true # the drop glue of one field uses no other (its references may dangle)
    access(place, guarded, true, 'exclusive', width, d[:type])
    @dropping = false
    record_memory_loan_values(root, off, width, state, d[:variants] ? @layouts.lookup(d[:type]) : nil)
    # A deep obligation's cleanup (a Rust Drop impl) may use what the value's pointers reach.
    read_through(root, off, width, state, []) if d[:deep]
    drop_str_windows(root, off, width, state)
    if flags == ['live']
      change_bytes(root, off, width, state, 'drop') { |_old| DROPPED }
    else
      change_bytes(root, off, width, state, 'maybe-drop') { |old| (old.map { |s| s == 'initialized' ? 'dropped' : s } + ['dropped']).uniq.sort }
    end
    state[drop_key(id)] = flags.map { |f| f == 'live' ? 'dropped' : f }.uniq.sort
    state
  end

  # The lifetime of a C++ object, an object obligation. (drop-live ID) registers it where its construction starts.
  # Its storage may hold a destroyed object, which a temporary made again in a loop reuses: pointers to that one are
  # invalidated as at a scope end. (drop-state ID) follows its destructor call and ends it, as an exclusive access, so a
  # loan of it still live there conflicts. Its bytes then read as dropped until its storage ends, so a read through any
  # pointer to it is use-after-drop. A write to them is refused in access: only placement new could make a new object
  # there. Bytes are not required initialized: a C++ object may hold uninitialized members.
  def object_event(x, id, d, state)
    flags = state[drop_key(id)]
    root, width = d[:root], d[:width]
    drop_all_str_windows(root, state)
    if bh(x) == 'drop-live'
      diagnostic('drop-outside-storage', id) if flags.include?('dead')
      raise BorrowRefused, 'construction of a C++ object over a live one' if flags.include?('live') && !@assume
      if flags.include?('dropped')
        change_bytes(root, 0, width, state, 'object-again') { |old| old.map { |s| s == 'dropped' ? 'uninitialized' : s }.uniq.sort }
        origins = ['local:' + root]
        loans_at(root).each do |lid, loan|
          next unless loan[0] == root
          record_loan_definition(lid)
          diagnostic('loan-conflict', root + ' (' + lid + ')') if state['loan:' + lid].include?('active')
          origins << 'loan:' + lid
          state['loan:' + lid] = ['ended']
        end
        invalidate_pointers(state, origins, 'ended:' + root)
      end
      state[drop_key(id)] = flags.map { |f| f == 'dead' ? f : 'live' }.uniq.sort
      return state
    end
    diagnostic('drop-outside-storage', id) if flags.include?('dead')
    if bh(x) == 'drop-state'
      raise BorrowRefused, 'destructor of a C++ object not registered on every path' if flags.include?('vacant') && !@assume
      diagnostic('double-drop', id) if @assume ? flags == ['dropped'] : flags.include?('dropped')
    end
    return state unless flags.include?('live')
    guarded = state.dup
    change_bytes(root, 0, width, guarded, 'revive') { |old| old.map { |s| s == 'dropped' ? 'initialized' : s }.uniq.sort }
    access('local:' + root, guarded, false, nil, width)
    record_memory_loan_values(root, 0, width, state)
    if flags == ['live']
      change_bytes(root, 0, width, state, 'drop') { |_old| DROPPED }
    else
      change_bytes(root, 0, width, state, 'maybe-object-end') { |old| (old + ['dropped']).uniq.sort }
    end
    state[drop_key(id)] = flags.map { |f| f == 'live' ? 'dropped' : f }.uniq.sort
    state
  end

  # The lowering's guard of a conditional temporary (a C++ object made in one arm of ?:, or of && and ||, destroyed
  # after the full expression only if it was made): an int flag F stored 0 before the expression and 1 in the arm that
  # makes X, and (if (ne int (load int $F) 0) ...) around X's destruction. F is a guard flag when it is stored only with
  # the constants 0 and 1 and nothing else names it but loads (and its decl and scope-end): its value is tracked
  # (flag:F), and each arm of a test of it knows it. Its objects are the local slots the then arm of a test of it names
  # (a destructor's argument, a drop-state's object). A join of paths where F differs keeps, beside the objects' joined
  # entries, their join over the paths where
  # F is 0 and over those where F is 1 (guard_shadow_join); the arm of the test where F is v gets back those of v
  # (guard_assume), so the destructor there runs on an object made on every path where F is 1. Any change to the
  # objects' entries drops the kept ones (guard_shadow_keep). Which objects a flag keeps affects only precision: the
  # kept entries are those of the paths with that value whichever they are.
  def guard_flags_setup(f)
    @guard_flags = {} # F => [slot ...]; a success flag succ:%R has none (success_record)
    @guard_units = {} # a Rust drop flag F => the obligations it guards: its objects are those values, not their whole slots
    @success_calls = {} # %R => [the call, its contract's success condition]
    @success_keys = {}
    @lets = {}
    flags = {}
    bad = {}
    tests = [] # [condition register, [slot ...]]
    reassigned = {} # registers a (set ...) gives another value: a success call's result is no longer the call's
    walk = lambda do |xs|
      xs.each do |x|
        next unless x.is_a?(Array)
        case bh(x)
        when 'store'
          if x.length == 4 && x[2].is_a?(IRSym) && x[2].sig == '$'
            v = bh(x[3]) == 'const' && x[3].length == 3 && %w[int bool].include?(x[1]) && x[3][1] == x[1] ? x[3][2] : nil
            %w[0 1].include?(v) ? flags[x[2].name] = true : bad[x[2].name] = true
          end
        when 'set'
          reassigned[x[1]] = true
        when 'let'
          @lets[x[1]] = x[3] if x.length == 4 && x[1].is_a?(String)
          if x.length == 4 && x[1].is_a?(String) && bh(x[3]) == 'call' && x[3][2].is_a?(IRSym) && x[3][2].sig == '&' &&
             (c = @call_effects.lookup(x[3][2].name)) && c[:success]
            @success_calls[x[1]] = [x[3], c[:success]]
            @guard_flags['succ:' + x[1]] = []
          end
        when 'if'
          arm = x.find { |y| y.is_a?(Array) && bh(y) == 'then' }
          body = arm ? arm.drop(1) : []
          roots = []
          units = []
          names = lambda do |y|
            if y.is_a?(IRSym) && y.sig == '$'
              roots << y.name
            elsif y.is_a?(Array)
              if bh(y) == 'drop-state' && @drops[bname(y[1])]
                roots << @drops[bname(y[1])][:root]
                units << bname(y[1])
              end
              y.each { |z| names.call(z) }
            end
          end
          body.each { |y| names.call(y) }
          tests << [x[1], roots.uniq, units] unless roots.empty?
        end
        if bh(x) == 'block'
          walk.call(x.drop(1))
        else
          x.each { |y| walk.call(y.drop(1)) if y.is_a?(Array) && %w[then else body step].include?(bh(y)) }
        end
      end
    end
    walk.call(f)
    reassigned.each_key do |reg|
      @success_calls.delete(reg)
      @guard_flags.delete('succ:' + reg)
    end
    # Any other occurrence of $F (an address taken, a copy), but its decl and scope-end, disqualifies it.
    uses = Hash.new(0)
    count = lambda do |x|
      return unless x.is_a?(Array)
      ok = (bh(x) == 'store' && x.length == 4 && x[2].is_a?(IRSym)) ? x[2] : nil
      ok ||= (bh(x) == 'load' && x.length == 3 && %w[int bool].include?(x[1]) && x[2].is_a?(IRSym)) ? x[2] : nil
      ok ||= (W_STORAGE_FACTS.include?(bh(x)) && x[1].is_a?(IRSym)) ? x[1] : nil # its storage facts
      x.each do |y|
        if y.is_a?(IRSym) && y.sig == '$' && !y.equal?(ok)
          uses[y.name] += 1
        elsif y.is_a?(Array)
          count.call(y)
        end
      end
    end
    count.call(f)
    ok = flags.keys.select do |flag|
      !bad[flag] && uses[flag] == 0 && @slots[flag] && @slot_info[flag] && %w[int bool].include?(@slot_info[flag][2])
    end
    tests.each do |reg, xs, units|
      flag = guard_test(reg, ok)
      next unless flag
      xs = xs.select { |root| @slot_info[root] } - [flag]
      (@guard_flags[flag] ||= []).concat(xs - @guard_flags[flag].to_a)
      (@guard_units[flag] ||= []).concat(units) if @deep_borrows
    end
    # A flag copied to another under a test of it (a Rust drop flag) keeps the other's objects too.
    changed = @deep_borrows
    while changed
      changed = false
      @guard_flags.each_key do |flag|
        roots = @guard_flags[flag]
        copies = roots.select { |root| @guard_flags[root] }
        more = copies.flat_map { |root| @guard_flags[root] }.uniq - roots - [flag]
        units = copies.flat_map { |root| @guard_units[root] }.uniq - @guard_units[flag]
        next if more.empty? && units.empty?
        roots.concat(more)
        @guard_units[flag].concat(units)
        changed = true
      end
    end
  end

  # The guard flags whose shadows an entry of a bucket is about: the bucket's own flag, or those that keep its slot's or
  # its obligation's entries. A success flag's entries are found as calls record them, so those are always listed.
  def guard_flags_of(buckets)
    if @guard_deps_drops != @drops.length
      @guard_deps_drops = @drops.length
      @guard_deps = {}
      @guard_succ = @guard_flags.keys.select { |flag| flag.start_with?('succ:') }
      (@guard_flags.keys - @guard_succ).each do |flag|
        names = @guard_flags[flag].flat_map { |root| ['byte:', 'pointer:', 'strz:'].map { |k| k + @slot_info[root][0].to_s + ':' } }
        ids = names.map { |name| @state_keys.bucket(name) } << @state_keys.bucket('guard:' + flag)
        drops = @guard_units[flag] || @drops.select { |_, d| @guard_flags[flag].include?(d[:root]) }.keys
        (drops.map { |id| drop_key(id) } << ('flag:' + flag)).each { |k| ids << (@state_keys.ids[k] || @state_keys.add(k)) }
        ids.uniq.each { |id| (@guard_deps[id] ||= []) << flag }
      end
    end
    found = {}
    buckets.each { |id| (@guard_deps[id] || []).each { |flag| found[flag] = true } }
    found.keys + @guard_succ
  end

  # The entries of a guard flag's objects: their storage's bytes and pointers, and the drop flags of their slots.
  def guard_object_keys(flag, state)
    return @success_keys[flag] || [] if flag.start_with?('succ:')
    return guard_unit_keys(flag, state) if @guard_units[flag]
    roots = @guard_flags[flag]
    drops_entry = (@guard_flag_drops ||= {})[flag]
    if drops_entry.nil? || drops_entry[0] != @drops.length
      drops = @drops.select { |_, d| roots.include?(d[:root]) }.keys.map { |id| drop_key(id) }
      drops_entry = [@drops.length, drops]
      @guard_flag_drops[flag] = drops_entry
    end
    out = []
    roots.each do |root|
      sl = "#{@slot_info[root][0]}:"
      out.concat(state.keys_in('byte:' + sl)).concat(state.keys_in('pointer:' + sl)).concat(state.keys_in('strz:' + sl))
    end
    drops_entry[1].empty? ? out : (out | drops_entry[1])
  end

  # The same for the values of the obligations a Rust drop flag guards.
  def guard_unit_keys(flag, state)
    units = @guard_units[flag].uniq
    out = ((@guard_unit_bytes ||= {})[flag] ||= units.flat_map { |id| d = @drops[id]; (0...d[:width]).map { |i| byte_key(d[:root], d[:off] + i) } + [drop_key(id)] }.uniq).dup
    units.each do |id|
      d = @drops[id]
      pre = "pointer:#{@slot_info[d[:root]][0]}:"
      state.keys_in(pre).each do |k|
        parts = k.split(':')
        out << k if overlaps(d[:off], d[:width], parts[2].to_i, parts[3].to_i)
      end
    end
    out.uniq
  end

  # The snapshot of X's entries over a state's paths where F is v: nil when there are none, :top when unknown.
  def guard_snapshot(flag, v, state)
    f = state['flag:' + flag] || ['?']
    return nil unless f.include?(v) || f.include?('?')
    if f == [v]
      return guard_object_keys(flag, state).to_h { |k| [k, state[k] || UNKNOWN_VAL] }
    end
    flag_pre = "guard#{v}:#{flag}".freeze
    return :top unless state[flag_pre]
    pre = "#{flag_pre}:".freeze
    plen = pre.length
    h = {}
    state.each_in('guard:' + flag) { |k, a| h[k[plen..]] = a if k.start_with?(pre) }
    h
  end

  # Drops the shadows of F's objects.
  def guard_shadow_drop(flag, state)
    state.drop_bucket('guard:' + flag)
  end

  # Only the flags with an entry in the buckets DIFFERING: where the two sides share a flag's value, shadows and objects, so does
  # the join. (A flag with one value has no shadows.)
  def guard_shadow_join(old, edge, merged, differing)
    guard_flags_of(differing).each do |flag|
      shadows = %w[0 1].map { |v| [v, guard_snapshot(flag, v, old), guard_snapshot(flag, v, edge)] }
      joined = {}
      # one value: X's entries are those of its paths
      shadows = [] if [['0'], ['1']].include?(merged['flag:' + flag])
      shadows.each do |v, a, b|
        next if a == :top || b == :top || (a.nil? && b.nil?)
        a ||= b
        b ||= a
        pre = "guard#{v}:#{flag}".freeze
        pre_c = "#{pre}:".freeze
        joined[pre] = GUARD_ON
        (a.keys | b.keys).each { |k| joined[pre_c + k] = join_values(k, a[k] || UNKNOWN_VAL, b[k] || UNKNOWN_VAL) }
      end
      merged.replace_bucket('guard:' + flag, joined, old)
    end
  end

  GUARD_ON = ['on'].freeze

  # The arm of a test of F where F is v: X's entries are those of the paths where F is v.
  def guard_assume(flag, v, state)
    snap = guard_snapshot(flag, v, state)
    guard_shadow_drop(flag, state)
    state['flag:' + flag] = [v]
    snap.each { |k, a| state[k] = a } if snap.is_a?(Hash)
  end

  # The result register R of a success call (apply_call): its flag succ:R is unknown, and the states of the paths where
  # the call succeeded and failed are kept as the flag's two snapshots, for the arms of a test of R (success_test).
  def success_record(reg, state)
    flag = 'succ:' + reg
    keys = (@success_keys[flag] ||= [])
    @success_pending.each_key { |k| keys << k unless keys.include?(k) }
    guard_shadow_drop(flag, state)
    # (the call ran again: what a register implied of its earlier run says nothing of this one)
    %w[implies impliesz].each do |kind|
      stale = nil
      state.each_of(kind) { |k, a| (stale ||= []) << k if a.include?(flag) }
      stale&.each { |k| (a = state[k] - [flag]).empty? ? state.delete(k) : state[k] = a }
    end
    state['flag:' + flag] = ['?']
    state['guard0:' + flag] = ['on']
    state['guard1:' + flag] = ['on']
    keys.each do |k|
      state["guard0:#{flag}:#{k}"] = state[k] || ['unknown']
      state["guard1:#{flag}:#{k}"] = @success_pending[k] || state[k] || ['unknown']
    end
    (@shadow_fresh ||= []) << flag
  end

  # implies:%R, for a register a let or set gives a value: the success flags that are 1 wherever it is nonzero. A
  # constant 0 is never nonzero (#false); any other value implies the flags that are 1 where it is set. A join keeps
  # those both sides imply, a #false side giving way (join_states).
  # impliesz:%R likewise holds the flags that are 1 wherever it is zero, a nonzero constant being never zero.
  def success_implies(x, state)
    c = bh(x[-1]) == 'const' ? x[-1][2] : nil
    flags = @guard_flags.keys.select { |g| g.start_with?('succ:') && state['flag:' + g] == ['1'] }
    own = success_implies_own(x, state)
    { 'implies:' => c && constant_count(x[-1]) == 0, 'impliesz:' => c && c =~ /\A(0x)?0*[1-9a-f]/ }.each do |pre, never|
      key = pre + x[1]
      mine = own && own[pre]
      if never || mine == FALSE_IMPLIES
        state[key] = FALSE_IMPLIES
      else
        all = mine ? flags | mine : flags
        all.empty? ? state.delete(key) : state[key] = all
      end
    end
  end

  FALSE_IMPLIES = ['#false'].freeze
  FLAG_ZERO = ['0'].freeze
  FLAG_UNKNOWN = ['?'].freeze

  # What the value a let or set gives says by itself, {'implies:' => flags, 'impliesz:' => flags} or nil: a test of a success
  # call's result (`stat(b, &y) == 0`, set in an arm of an && before anything tested it) implies that call's flag where it
  # holds; the result of a (success nonzero) call is its own test; a register handed on keeps what it implied, and its
  # negation ((eq R 0), `!ok`) has the two sets the other way round. Only what the state holds of a register is used,
  # never a look at its let: success_record takes a flag out of every set when its call runs again.
  def success_implies_own(x, state)
    v = x[-1]
    if v.is_a?(String)
      return { 'implies:' => state['implies:' + v], 'impliesz:' => state['impliesz:' + v] }
    end
    return nil unless bh(x) == 'let'
    if @success_calls.key?(x[1])
      return nil unless bh(v) == 'call' && state['flag:succ:' + x[1]] == ['?']
      kind = @success_calls[x[1]][1][:kind]
      return kind == 'nonzero' ? { 'implies:' => ['succ:' + x[1]] } : kind == 'zero' ? { 'impliesz:' => ['succ:' + x[1]] } : nil
    end
    return nil unless %w[eq ne].include?(bh(v)) && v.length == 4
    if (t = success_test(x[1])) && state['flag:' + t[0]] == ['?']
      return { (t[1] ? 'implies:' : 'impliesz:') => [t[0]] }
    end
    r, o = v[2].is_a?(String) ? [v[2], v[3]] : [v[3], v[2]]
    return nil unless r.is_a?(String) && const_int(o) == 0
    a = state['implies:' + r]
    b = state['impliesz:' + r]
    bh(v) == 'ne' ? { 'implies:' => a, 'impliesz:' => b } : { 'implies:' => b, 'impliesz:' => a }
  end

  def join_implies(old, edge, merged)
    %w[implies impliesz].each do |kind|
      old.each_of(kind) do |k, a|
        b = edge[k]
        r = a == ['#false'] ? b : b == ['#false'] ? a : (a && b ? a & b : nil)
        r.nil? || r.empty? ? merged.delete(k) : merged[k] = r
      end
      edge.each_of(kind) do |k, b|
        next if old.key?(k)
        b.nil? || b.empty? ? merged.delete(k) : merged[k] = b
      end
    end
  end

  # A statement that changes X's entries makes the snapshots stale: drop them, or what they say of a pointer that it only forgets.
  def guard_shadow_keep(before, after, buckets = nil)
    return if @shadow_fresh == true
    guard_flags_of(buckets || before.differing(after)).each do |flag|
      next unless after['guard0:' + flag] || after['guard1:' + flag]
      next if @shadow_fresh && @shadow_fresh.include?(flag)
      keys = guard_object_keys(flag, before) | guard_object_keys(flag, after)
      changed = keys.select { |k| before[k] != after[k] }
      next if changed.empty?
      # (a pointer that is not known any more, whatever the flag: the snapshots lose it too, and keep the rest)
      if changed.all? { |k| k.start_with?('pointer:') && after[k] == UNKNOWN_VAL }
        %w[0 1].each do |v|
          changed.each { |k| after["guard#{v}:#{flag}:#{k}"] = UNKNOWN_VAL } if after["guard#{v}:#{flag}"]
        end
      else
        guard_shadow_drop(flag, after)
      end
    end
  end

  # A test of a success call's result (success_record): [its flag, whether the condition holds on success], or nil.
  # (eq|ne T %R C): C is 0 for (success zero); for (success arg K), the same constant or register as the call's
  # argument K. For (success nonzero) the register R itself is the test (`if (f(x, &u))`), and so are (ne R 0) and (eq R 0).
  def success_test(reg)
    return ['succ:' + reg, true] if reg.is_a?(String) && @success_calls.key?(reg) && @success_calls[reg][1][:kind] == 'nonzero'
    e = reg.is_a?(String) && @lets[reg]
    return nil unless e && %w[eq ne].include?(bh(e)) && e.length == 4
    r, o = @success_calls.key?(e[2]) ? [e[2], e[3]] : [e[3], e[2]]
    return nil unless r.is_a?(String) && @success_calls.key?(r)
    call, cond = @success_calls[r]
    holds = bh(e) == 'eq'
    ok = if cond[:kind] == 'zero'
           constant_count(o) == 0
         elsif cond[:kind] == 'nonzero'
           holds = !holds # R is nonzero where (ne R 0) holds
           const_int(o) == 0
         else
           arg = call.drop(3)[cond[:arg]]
           (constant_count(o) && constant_count(o) == constant_count(arg)) || (o.is_a?(String) && o == arg)
         end
    ok ? ['succ:' + r, holds] : nil
  end

  # The integer value of a (const T V) operand (decimal or 0x hexadecimal, optionally negative), or nil.
  def const_int(x)
    return nil unless bh(x) == 'const' && x.length == 3 && x[2].is_a?(String)
    t = x[2]
    neg = t.start_with?('-')
    t = t[1..-1] if neg
    hex = t.start_with?('0x')
    t = t[2..-1] if hex
    base = hex ? 16 : 10
    return nil if t.nil? || t.empty?
    v = 0
    i = 0
    while i < t.length
      d = '0123456789abcdef'.index(t[i].downcase)
      return nil if d.nil? || d >= base
      v = v * base + d
      i += 1
    end
    neg ? -v : v
  end

  # The state of the paths of a `return VALUE` where the result is a success value of the summary's (success KIND)
  # (zero: 0, nonzero: any other), or nil when it never is (a constant of the other kind). The states of the failure
  # paths promise nothing. A constant is decided by its value. A register that tests a success call's result, or
  # forwards it, or was set where such tests held (&& and ||: implies:%R, impliesz:%R), is true or zero only where the
  # flags it implies are 1 (the arms of an `if` on it get the same states, sequence). Any other value may be a success
  # value, so the state stands as it is.
  def success_exit_state(value, state)
    kind = @summary[:success][:kind]
    return state unless %w[zero nonzero].include?(kind) && value
    nonzero = kind == 'nonzero'
    if bh(value) == 'const'
      c = const_int(value)
      return state if c.nil?
      return (c != 0) == nonzero ? state : nil
    end
    return state unless value.is_a?(String)
    st = state.dup
    if @success_calls.key?(value)
      # A result forwarded from a call with the same condition.
      guard_assume('succ:' + value, '1', st) if @success_calls[value][1][:kind] == kind
    elsif (t = success_test(value))
      # value is nonzero where the test holds, so the flag is 1 where it holds on success (t[1]) and 0 where it does not.
      v = t[1] ? '1' : '0'
      v = v == '1' ? '0' : '1' unless nonzero
      guard_assume(t[0], v, st)
    else
      flags = state[(nonzero ? 'implies:' : 'impliesz:') + value]
      return nil if flags == ['#false']
      flags.each { |flag| guard_assume(flag, '1', st) } if flags
    end
    st
  end

  # The guard flag a condition register tests against zero, or nil: (ne int (load int $F) (const int 0)).
  def guard_test(reg, flags = @guard_flags.keys)
    e = reg.is_a?(String) && @lets[reg]
    # A bool flag is its own test: (if %R ...) with %R = (load bool $F), a Rust drop flag (mrustc's `DROP x IF dfN`).
    if e && bh(e) == 'load' && e.length == 3 && e[1] == 'bool' && e[2].is_a?(IRSym) && e[2].sig == '$' && flags.include?(e[2].name)
      return e[2].name
    end
    return nil unless e && bh(e) == 'ne' && e.length == 4 && e[1] == 'int' && bh(e[3]) == 'const' && e[3][2] == '0'
    l = e[2].is_a?(String) ? @lets[e[2]] : e[2]
    return nil unless l && bh(l) == 'load' && l[2].is_a?(IRSym) && l[2].sig == '$' && flags.include?(l[2].name)
    l[2].name
  end

  # The constant truth value of a condition register that compares two integer constants, as EDG lowers `while (true)`
  # and `for (;;)` ((ne int (const int 1) (const int 0))), else nil. The arm it does not take is no path.
  def constant_condition(reg)
    e = reg.is_a?(String) && @lets[reg]
    return nil unless e && %w[eq ne].include?(bh(e)) && e.length == 4 && e[1] == 'int'
    a = e[2]
    b = e[3]
    return nil unless a.is_a?(Array) && b.is_a?(Array) && bh(a) == 'const' && bh(b) == 'const' && a[1] == 'int' && b[1] == 'int'
    return nil unless a[2].is_a?(String) && b[2].is_a?(String) && a[2] =~ /\A-?[0-9]+\z/ && b[2] =~ /\A-?[0-9]+\z/
    same = a[2].to_i == b[2].to_i
    bh(e) == 'eq' ? same : !same
  end

  def node(x, edges)
    id = @nodes.length
    @nodes << [x, edges.compact]
    id
  end

  # Build one node per statement. Reverse construction preserves fallthrough,
  # while labels and loop targets make backward edges explicit.
  # The jump to a case or a label (X: its form, or a label's name), whose code is at FOLLOW, past declarations whose scope it is in.
  def enter_scopes(x, follow)
    names = @label_scopes[x.is_a?(String) ? x : x.object_id]
    names ? node(['enter-scopes'] + names, [follow]) : follow
  end

  # The variables that ARM, of an (if), declares itself and whose scope does not end in it.
  def left_open(arm)
    names = arm.select { |x| bh(x) == 'decl' && x[1].is_a?(IRSym) && x[1].sig == '$' }.map { |x| x[1].name }
    return names if names.empty?
    names - arm.select { |x| bh(x) == 'scope-end' && x[1].is_a?(IRSym) }.map { |x| x[1].name }
  end

  def sequence(xs, follow, brk, cont)
    xs.reverse_each do |x|
      h = bh(x)
      case h
      when 'block', 'then', 'else', 'body', 'step'
        follow = sequence(x.drop(1), follow, brk, cont)
      when 'if'
        raise BadIR, 'if form' unless bh(x[2]) == 'then' && (x[3].nil? || bh(x[3]) == 'else')
        frame = x[3] && try_frame(x[1])
        if frame
          # EDG's try block: if (_setjmp(frame.buffer) == 0) BODY else HANDLER. _setjmp returns 0 first, so the
          # handler is entered only from the throw points of the body, by the runtime's longjmp. Throws in the
          # handler go to the enclosing try blocks, so it is built outside this one.
          b = sequence(x[3].drop(1), follow, brk, cont)
          @try_stack.push([b, frame, declared_slots(x[2]), catch_all?(x[3].drop(1))])
          a = sequence(x[2].drop(1), follow, brk, cont)
          @try_stack.pop
          follow = node(['condition', x[1]], [a])
        elsif !x[3] && clause_test?(x[1])
          # The last typed clause of a handler's dispatch: the runtime longjmps only into a try whose catch table
          # matches, so __catch_clause_number names one of its clauses, and no match is not a path.
          follow = node(['condition', x[1]], [sequence(x[2].drop(1), follow, brk, cont)])
        else
          a = sequence(x[2].drop(1), follow, brk, cont)
          b = x[3] ? sequence(x[3].drop(1), follow, brk, cont) : follow
          if x[3] && @layouts.lenient_init && !@layouts.rust
            # `if (std::string s = c ? "" : f(); ...)`: the IR has the (decl) of s in the arm that names it first
            opened = [x[2], x[3]].map { |arm| left_open(arm) }
            a = node(['enter-scopes', *opened[1]], [a]) unless opened[1].empty?
            b = node(['enter-scopes', *opened[0]], [b]) unless opened[0].empty?
          end
          if (flag = guard_test(x[1]))
            # Each arm of a guard flag's test knows its value (guard_flags_setup).
            a = node(['assume-flag', flag, '1'], [a])
            b = node(['assume-flag', flag, '0'], [b])
          elsif (t = success_test(x[1]))
            # Each arm of a test of a success call's result knows whether the call succeeded.
            a = node(['assume-flag', t[0], t[1] ? '1' : '0'], [a])
            b = node(['assume-flag', t[0], t[1] ? '0' : '1'], [b])
          elsif !@success_calls.empty? && x[1].is_a?(String)
            # A register that is nonzero only where calls succeeded (&&: success_implies) tells its then arm so, and one
            # that is zero only where they succeeded (||) its else arm.
            a = node(['assume-implied', x[1]], [a])
            b = node(['assume-implied-zero', x[1]], [b])
          end
          nulls = null_arms(x)
          a = node(['assume-null', *nulls[0]], [a]) unless nulls[0].empty?
          b = node(['assume-null', *nulls[1]], [b]) unless nulls[1].empty?
          cc = constant_condition(x[1])
          follow = node(['condition', x[1]], cc.nil? ? [a, b] : [cc ? a : b])
        end
      when 'loop'
        raise BadIR, 'loop form' unless x.drop(1).all? { |p| ['body', 'step'].include?(bh(p)) }
        header = node(['join'], [])
        step = x.find { |p| bh(p) == 'step' }
        body = x.find { |p| bh(p) == 'body' }
        step_entry = sequence(step ? step.drop(1) : [], header, follow, header)
        fill = body && step ? counted_fill(xs, x, body, step) : nil
        if fill
          # The exit of the loop's own test, after its last round: the elements are stored (counted_fill). A break
          # anywhere else leaves at FOLLOW as before.
          filled = node(['array-filled', fill[0], fill[1]], [follow])
          entry = sequence(fill[3], step_entry, follow, step_entry)
          entry = sequence(fill[2], entry, filled, step_entry)
        else
          entry = sequence(body ? body.drop(1) : [], step_entry, follow, step_entry)
        end
        @nodes[header][1] = [entry]
        follow = header
      when 'switch'
        # (switch V (body ...)): the body's (case C) and (default) markers are its entries, at any depth of its blocks
        # (not in a nested switch's). The value selects one of them, or the statement after the switch when there is
        # no default. The checker does not follow which: every entry is a successor, as for the arms of an if.
        raise BadIR, 'switch form' unless x.length == 3 && bh(x[2]) == 'body'
        @switch_stack.push([])
        sequence(x[2].drop(1), follow, follow, cont) # code before the first marker is not reached
        cases = @switch_stack.pop
        targets = cases.map { |_, n| n }
        targets << follow unless cases.any? { |k, _| k == 'default' }
        arms = cases.map { |_, n, c| [c, n] }
        arms << [nil, follow] unless cases.any? { |k, _| k == 'default' }
        follow = node(['condition', x[1]], targets.uniq)
        @switches[follow] = arms
      when 'case', 'default'
        raise BadIR, "#{h} outside a switch" if @switch_stack.empty?
        raise BadIR, 'case form' unless (h == 'case' && x.length == 2) || (h == 'default' && x.length == 1)
        follow = node(['join'], [follow])
        @switch_stack.last << [h, enter_scopes(x, follow), x[1]]
      when 'break', 'continue'
        target = h == 'break' ? brk : cont
        raise BorrowRefused, "#{h} without a supported enclosing loop" if target.nil?
        follow = node(['join'], [target])
      when 'label'
        label = bname(x[1])
        raise BadIR, "duplicate label #{label}" if @labels.key?(label)
        follow = node(['join'], [follow])
        @labels[label] = follow
      when 'goto'
        follow = enter_scopes(bname(x[1]), node(['join'], [bname(x[1])]))
      when 'return', 'unreachable', 'trap'
        follow = node(x, [])
      else
        # __throw and __rethrow do not return; any other throwing call also continues normally.
        follow = node(x, eh_noreturn?(x) ? [] : [follow])
        # exception tables: a throw point in state N reaches the catch handlers pad N dispatches to (eh_tables_edges)
        if @eh_pad_handlers && throw_point?(x)
          st = @eh_state_of[x.object_id]
          @eh_pending << [follow, st, x.object_id] if st && st > 0
        end
        # A throw point reaches the handler of every enclosing try block of this function: which one catches
        # depends on the exception's type, which no summary states.
        if !@try_stack.empty? && throw_point?(x)
          targets = []
          @try_stack.reverse_each do |handler, frame, slots, all|
            targets << [handler, frame, slots]
            break if all # a catch (...) keeps the exception from the enclosing try blocks
          end
          @exc[follow] = targets
        end
      end
    end
    follow
  end

  FILL_INDEX_TYPES = %w[int unsigned_int long unsigned_long long_long unsigned_long_long].freeze
  FILL_ELEMENT_TYPES = %w[bool char signed_char unsigned_char short unsigned_short int unsigned_int long unsigned_long long_long
                          unsigned_long_long float double].freeze

  # A counted loop that stores one element of a local array in each round, `for (int i = 0; i < N; i++) a[i] = ...;`:
  # [the array's slot, the bytes of its first N elements, the loop's test (the first statements of the body), the rest
  # of the body], or nil. A store at a dynamic index is a weak update, so the loop alone leaves the array as it was;
  # where the loop's own test ends it, rounds 0 to N-1 have all run and each stored its element, so those bytes are
  # initialized there (the array-filled node that the loop's case of sequence puts on that exit only).
  # What makes that so, each checked on the text:
  # - `(store T $i 0)` is the statement before the loop, the test is `i < N` for a constant N with a break as its else
  #   arm, and the step is `i = i + 1`. Nothing else stores to i, and its address is taken nowhere in the function, so
  #   i counts the rounds.
  # - The store `(store E (index (bitcast (ptr E) $a) (load T $i) SIZE) V)` is a statement of the body itself (or of a
  #   block of it), nothing before it has a break, continue, goto or label, and the loop has no label or goto: every
  #   round that reaches the step has stored a[i]. A round that leaves another way (a return, a throw, a later break)
  #   does not take the test's exit.
  # - The loop names the array nowhere else, and the store's registers have no other use, so nothing in a round takes
  #   an element's value away again. The elements are scalars that are no pointers: they have no drop state.
  def counted_fill(xs, x, body, step)
    bs = body.drop(1).reject { |y| bh(y) == 'loc' }
    ss = step.drop(1).reject { |y| bh(y) == 'loc' }
    return nil unless bs.length >= 4 && ss.length == 3
    l0, l1, test = bs
    return nil unless bh(test) == 'if' && test.length == 4 && test[2] == ['then'] && test[3] == ['else', ['break']]
    return nil unless bh(l0) == 'let' && l0.length == 4 && bh(l1) == 'let' && l1.length == 4 && l1[1] == test[1]
    ld = l0[3]
    return nil unless bh(ld) == 'load' && ld.length == 3 && FILL_INDEX_TYPES.include?(ld[1]) && ld[2].is_a?(IRSym) && ld[2].sig == '$'
    ty = ld[1]
    iv = ld[2].name
    c = l1[3]
    return nil unless %w[lt.s lt.u].include?(bh(c)) && c.length == 4 && c[1] == ty && c[2] == l0[1] && bh(c[3]) == 'const' && c[3][1] == ty
    n = const_int(c[3])
    return nil unless n && n > 0
    s0, s1, s2 = ss
    return nil unless bh(s0) == 'let' && s0.length == 4 && fill_load?(s0[3], ty, iv) && bh(s1) == 'let' && s1.length == 4 &&
                      %w[wadd add].include?(bh(s1[3])) && s1[3].length == 4 && s1[3][1] == ty && s1[3][2] == s0[1] &&
                      bh(s1[3][3]) == 'const' && const_int(s1[3][3]) == 1 &&
                      bh(s2) == 'store' && s2.length == 4 && s2[1] == ty && s2[2].is_a?(IRSym) && s2[2].sig == '$' && s2[2].name == iv && s2[3] == s1[1]
    at = xs.index { |y| y.equal?(x) }
    init = nil
    while at && at > 0
      at -= 1
      next if bh(xs[at]) == 'loc'
      init = xs[at]
      break
    end
    return nil unless bh(init) == 'store' && init.length == 4 && init[1] == ty && init[2].is_a?(IRSym) && init[2].sig == '$' &&
                      init[2].name == iv && const_int(init[3]) == 0
    rest = body.drop(1).drop_while { |y| !y.equal?(test) }.drop(1)
    found = fill_store(rest, {}, iv)
    return nil unless found
    root, elem, size, regs = found
    info = @slot_info[root]
    aty = info && unconst(info[2])
    return nil unless bh(aty) == 'array' && aty.length == 3 && unconst(aty[2]) == elem && FILL_ELEMENT_TYPES.include?(elem)
    return nil unless size > 0 && aty[1].to_i * size == info[1] && n <= aty[1].to_i
    return nil if form_has?(x, %w[goto label]) || fill_breaks?(rest)
    return nil unless form_count(x, IRSym, root) == 1 && fill_counter?(iv, x)
    return nil unless regs.all? { |r| form_count(@fn_form, String, r) == 2 }
    [root, n * size, body.drop(1).take_while { |y| !y.equal?(test) } << test, rest]
  end

  # The store of counted_fill among the statements XS and those of their blocks: [slot, element type, element size, the
  # registers of the store's address], false where a statement before it may leave the round, nil where there is none.
  def fill_store(xs, lets, iv)
    xs.each do |y|
      case bh(y)
      when 'loc' then next
      when 'block'
        r = fill_store(y.drop(1), lets, iv)
        return r unless r.nil?
        next
      when 'let'
        lets[y[1]] = y[3] if y.length == 4
      when 'store'
        e = y.length == 4 && y[1].is_a?(String) && y[2].is_a?(String) && lets[y[2]]
        if e && bh(e) == 'index' && e.length == 4 && e[1].is_a?(String) && e[2].is_a?(String)
          b = lets[e[1]]
          j = lets[e[2]]
          if bh(b) == 'bitcast' && b.length == 3 && b[1] == ['ptr', y[1]] && b[2].is_a?(IRSym) && b[2].sig == '$' && j && fill_load?(j, j[1], iv)
            return [b[2].name, y[1], e[3].to_i, [y[2], e[1]]]
          end
        end
      end
      return false if form_has?(y, %w[break continue goto label])
    end
    nil
  end

  def fill_load?(e, ty, iv)
    bh(e) == 'load' && e.length == 3 && e[1] == ty && e[2].is_a?(IRSym) && e[2].sig == '$' && e[2].name == iv
  end

  def form_has?(x, heads)
    return false unless x.is_a?(Array)
    return true if heads.include?(bh(x))
    x.each { |y| return true if y.is_a?(Array) && form_has?(y, heads) }
    false
  end

  # A break in XS that is the enclosing loop's: one that no loop or switch inside takes.
  def fill_breaks?(xs)
    xs.each do |y|
      next unless y.is_a?(Array)
      h = bh(y)
      return true if h == 'break'
      next if h == 'loop' || h == 'switch'
      return true if fill_breaks?(h == 'let' || h == 'store' || h == 'eval' ? NO_FORMS : y)
    end
    false
  end

  NO_FORMS = [].freeze

  # How often the form X names the slot (KIND IRSym) or the register (KIND String) NAME.
  def form_count(x, kind, name)
    n = 0
    x.each do |y|
      if y.is_a?(Array)
        # (the end of the array's scope on a way out of the function: it leaves the bytes dead, which array-filled keeps)
        n += form_count(y, kind, name) unless kind == IRSym && bh(y) == 'scope-end'
      elsif kind == IRSym ? (y.is_a?(IRSym) && y.sig == '$' && y.name == name) : (y.is_a?(String) && y == name)
        n += 1
      end
    end
    n
  end

  # Whether the local IV is only loaded, and stored (once in LOOP, its step), anywhere in the function: no address of
  # it is taken, so only those statements change it.
  def fill_counter?(iv, loop)
    stores = 0
    plain = lambda do |y, inside|
      y.each_with_index do |z, k|
        if z.is_a?(IRSym)
          next unless z.sig == '$' && z.name == iv
          h = bh(y)
          ok = k == 2 && ((h == 'load' && y.length == 3) || (h == 'store' && y.length == 4)) || (k == 1 && %w[decl scope-end].include?(h))
          return false unless ok
          stores += 1 if inside && h == 'store'
        elsif z.is_a?(Array)
          return false unless plain.call(z, inside || z.equal?(loop))
        end
      end
      true
    end
    plain.call(@fn_form, false) && stores == 1
  end

  # What a test X, (if %R ...), says of pointers: those that are null in its then arm, and in its else arm, each a register or a
  # local that only plain loads and stores name (`if (!p)`, `while (n-- && !p)`). A null pointer names no place, so what else the
  # variable may hold on other paths does not count there. For C++ code (--lenient-init).
  NO_NULLS = [[].freeze, [].freeze].freeze
  LAST_NULLS = [nil, nil]

  def null_arms(x)
    return NO_NULLS unless @layouts.lenient_init && !@deep_borrows && x[1].is_a?(String)
    unless LAST_NULLS[0].equal?(@fn_form)
      LAST_NULLS[0] = @fn_form
      LAST_NULLS[1] = null_facts(@fn_form)
    end
    facts = LAST_NULLS[1]
    return NO_NULLS unless facts
    at = facts[:tests][x.object_id]
    [true, false].map { |arm| nulls_when(x[1], arm, facts, 0).select { |w, from| !w.is_a?(IRSym) || (facts[:stores][w.name] || []).none? { |s| s > from && s < at } }.map(&:first) }
  end

  # [[what is null, where it was read] ...] when the bool register REG is ARM.
  def nulls_when(reg, arm, facts, depth)
    return [] if depth > 8 || !reg.is_a?(String)
    e, = facts[:lets][reg]
    return [] unless e
    sets = facts[:sets][reg]
    if sets
      # A && B: (let %r (const 0)) (if %a (then ... (set %r %b))); A || B: (let %r (const 1)) (if %a (then) (else ... (set %r %b)))
      return [] unless sets.length == 1 && bh(e) == 'const' && e[2] == (arm ? '0' : '1')
      cond, side, value = sets[0]
      return [] unless side == arm
      return nulls_when(cond, arm, facts, depth + 1) + nulls_when(value, arm, facts, depth + 1)
    end
    case bh(e)
    when 'not'
      nulls_when(e[-1], !arm, facts, depth + 1)
    when 'eq', 'ne'
      return [] unless e.length == 4 && bh(e[1]) == 'ptr' && (bh(e[2]) == 'null' || bh(e[3]) == 'null') && (bh(e) == 'eq') == arm
      v = bh(e[2]) == 'null' ? e[3] : e[2]
      return [] unless v.is_a?(String) && facts[:lets][v] && !facts[:sets][v]
      d, at = facts[:lets][v]
      found = [[v, at]]
      found << [d[2], at] if bh(d) == 'load' && d[2].is_a?(IRSym) && d[2].sig == '$' && !facts[:named][d[2].name]
      found
    else
      []
    end
  end

  # The facts of the text of F that null_arms needs, or nil when it compares no pointer with null.
  def null_facts(f)
    lets = {}
    sets = {}
    stores = {}
    named = {} # the locals named other than by a load or a store of the whole
    tests = {}
    n = 0
    compares = false
    other = lambda do |x|
      if x.is_a?(IRSym)
        named[x.name] = true if x.sig == '$'
      elsif x.is_a?(Array)
        x.each { |y| other.call(y) }
      end
    end
    operand = lambda do |e|
      bh(e) == 'load' && e.length == 3 && e[2].is_a?(IRSym) ? nil : other.call(e)
    end
    walk = lambda do |xs, cond, side|
      xs.each do |x|
        next unless x.is_a?(Array)
        n += 1
        case bh(x)
        when 'let'
          lets[x[1]] = [x[-1], n]
          compares = true if %w[eq ne].include?(bh(x[-1])) && bh(x[-1][1]) == 'ptr' && x[-1].any? { |y| bh(y) == 'null' }
          operand.call(x[-1])
        when 'set'
          (sets[x[1]] ||= []) << [cond, side, x[-1]]
          operand.call(x[-1])
        when 'store'
          if x[2].is_a?(IRSym) && x[2].sig == '$'
            bh(x[1]) == 'ptr' ? (stores[x[2].name] ||= []) << n : named[x[2].name] = true
            other.call(x[3])
          else
            other.call(x)
          end
        when 'if'
          tests[x.object_id] = n
          x.drop(2).each { |arm| walk.call(arm.drop(1), x[1], bh(arm) == 'then') }
        when 'block', 'body', 'step', 'loop', 'switch'
          walk.call(x.drop(1), cond, side)
        when 'decl', 'scope-end', 'loc'
        else
          other.call(x)
        end
      end
    end
    walk.call(f.drop(4), nil, nil)
    compares ? { lets: lets, sets: sets, stores: stores, named: named, tests: tests } : nil
  end

  EH_THROWS = %w[__throw __rethrow __cxa_throw __cxa_rethrow].freeze
  EH_NORETURN = %w[_ZSt9terminatev __cxa_call_unexpected].freeze
  EH_TABLE_HEADER = %w[eh-types eh-noexcept eh-spec eh-spec-pad].freeze
  EH_SLOTS = %w[eh.exc eh.sel eh.thrown].freeze   # (eh.thrown: the exception object a throw builds)

  # Zero-cost exception tables (docs/notes/pathb-zero-cost-eh.md): (eh-state N) says the calls after it unwind to landing
  # pad N; the pads (eh-pad N ...) after the body run the cleanups and dispatch to the body's catch handlers by goto. The
  # checker does not run the pads' generated code: a throw point in state N gets an exceptional edge to each handler
  # label the pad can reach (through the shared nodes of the pads), as the frames model's edge into a try's handler.
  # On that edge the objects the pad's cleanups destroy on the way to the handler end (their storage too), as the frames
  # model ends a try body's locals.
  def eh_tables_setup(pads, body, types)
    @eh_pad_handlers = nil
    return if pads.empty?
    # the catch-all clauses' type ids (an (eh-types ...) entry 0): a test of one always matches, the chain stops there
    catch_all = {}
    (types || []).drop(1).each_with_index { |t, i| catch_all[i + 1] = true unless t.is_a?(IRSym) }
    defs = {}   # the pads' registers -> their expressions (for the selector tests)
    pads.each { |p| p.each { |x| defs[x[1]] = x[3] if bh(x) == 'let' && x[1].is_a?(String) } }
    matches_all = lambda do |cond|
      e = cond.is_a?(String) ? defs[cond] : nil
      bh(e) == 'eq' && bh(e[3]) == 'eh-tid' && catch_all[e[3][1].to_s.to_i]
    end
    pad_labels = {}
    code = {}   # a pad-internal label -> the statements after it
    pads.each do |p|
      stmts = p.drop(bh(p[4]) == 'eh-outer' ? 5 : 4)
      cur = nil
      stmts.each do |s|
        if bh(s) == 'label'
          cur = bname(s[1])
          pad_labels[cur] = true
          code[cur] = []
        elsif cur
          code[cur] << s
        end
      end
    end
    # the local slots a statement's calls are given (a cleanup's destructor call names its object)
    slot_args = lambda do |x, acc|
      if x.is_a?(IRSym)
        acc << x.name if x.sig == '$' && !EH_SLOTS.include?(x.name) && !acc.include?(x.name)
      elsif x.is_a?(Array)
        x.each { |y| slot_args.call(y, acc) }
      end
      acc
    end
    # the walk of a pad's chain, in the order of its code: [handler label, the slots its cleanups end on the way]
    walk_chain = nil
    walk_chain = lambda do |xs, acc, out, depth|
      raise BorrowRefused, 'landing pad chain too deep' if depth > 1000
      xs.each do |s|
        next unless s.is_a?(Array)
        case bh(s)
        when 'goto'
          l = bname(s[1])
          if pad_labels[l]
            walk_chain.call(code[l], acc.dup, out, depth + 1)
          else
            out << [l, acc.dup]
          end
          return out   # nothing after a jump runs
        when 'if'
          s.drop(2).each { |arm| walk_chain.call(arm.drop(1), acc.dup, out, depth + 1) if arm.is_a?(Array) }
          return out if matches_all.call(s[1])   # a catch (...): nothing after its test is reached
        when 'block'
          walk_chain.call(s.drop(1), acc, out, depth + 1)
        when 'eval', 'let'
          slot_args.call(s, acc) if s.flatten.any? { |y| y == 'call' }
        end
      end
      out
    end
    @eh_pad_handlers = {}
    pads.each do |p|
      stub = p.drop(bh(p[4]) == 'eh-outer' ? 5 : 4).take_while { |s| bh(s) != 'label' }
      @eh_pad_handlers[p[1].to_s.to_i] = walk_chain.call(stub, [], [], 0)
    end
    # each statement's state, in the order of the text (EDG states the enclosing state again at the end of a block), and
    # the locals in scope (decl ... scope-end) at each throw point and each label: the edge into a handler ends the ones
    # in scope at the throw and not at the handler (the try body's), as the frames model does. Only those edges ask for the
    # scopes, so they are kept for the throw points and the labels of one: a function may have thousands of locals in scope at
    # each of its thousands of calls. The places between two declarations share one list (LIST, that of SCOPE).
    @eh_state_of = {}
    @eh_scope_of = {}
    @eh_label_scope = {}
    entered = {} # the labels of the handlers
    @eh_pad_handlers.each_value { |to| to.each { |l, _| entered[l] = true } }
    cur = 0
    scope = {}
    mine = true # nothing else has SCOPE: it is written to, not copied
    list = nil
    walk = lambda do |xs|
      xs.each do |s|
        next unless s.is_a?(Array)
        case bh(s)
        when 'eh-state'
          cur = s[1].to_s.to_i
        when 'decl'
          if !entered.empty? && s[1].is_a?(IRSym) && s[1].sig == '$' && !scope.key?(s[1].name)
            scope = scope.dup unless mine
            mine = true
            list = nil
            scope[s[1].name] = true
          end
        when 'scope-end'
          if s[1].is_a?(IRSym) && scope.key?(s[1].name)
            scope = scope.dup unless mine
            mine = true
            list = nil
            scope.delete(s[1].name)
          end
        when 'label'
          @eh_label_scope[bname(s[1])] = (list ||= scope.keys) if entered.key?(bname(s[1]))
        else
          @eh_state_of[s.object_id] = cur
          to = @eh_pad_handlers[cur]
          @eh_scope_of[s.object_id] = (list ||= scope.keys) if to && !to.empty? && throw_point?(s)
          next if LEAF_STATEMENTS.key?(bh(s))
          # a nested statement's locals end with it, and the ends on its exit paths (before a return) are not this path's
          saved = scope
          saved_mine = mine
          saved_list = list
          mine = false
          walk.call(s.drop(1))
          scope = saved
          mine = saved_mine
          list = saved_list
        end
      end
    end
    walk.call(body)
    @eh_pending = []
    @eh_pointer_catch = pointer_catches(body, pads, (types || []).drop(1), defs)
  end

  # The __cxa_begin_catch calls of the handlers of pointers (catch (const char *)): those after a label that the pads go to only
  # under a test for the typeinfo of a pointer type. The call's object id => true.
  def pointer_catches(body, pads, types, defs)
    by_label = {}
    jumps = lambda do |x, pointer|
      next unless x.is_a?(Array)
      if bh(x) == 'goto'
        (by_label[bname(x[1])] ||= []) << pointer
      elsif bh(x) == 'if'
        e = x[1].is_a?(String) ? defs[x[1]] : nil
        ti = bh(e) == 'eq' && bh(e[3]) == 'eh-tid' ? types[e[3][1].to_s.to_i - 1] : nil
        jumps.call(x[2], ti.is_a?(IRSym) && ti.name.start_with?('_ZTIP'))
        jumps.call(x[3], false)
      else
        x.each { |y| jumps.call(y, pointer) }
      end
    end
    pads.each { |p| jumps.call(p, false) }
    found = {}
    label = nil
    walk = lambda do |x|
      next unless x.is_a?(Array)
      if bh(x) == 'label'
        label = bname(x[1])
      elsif direct_callee(x) == '__cxa_begin_catch'
        found[x.object_id] = true if label && by_label[label] && by_label[label].all?
        label = nil
      else
        x.each { |y| walk.call(y) }
      end
    end
    body.each { |x| walk.call(x) }
    found
  end

  def eh_tables_edges
    return unless @eh_pad_handlers
    made = {} # state => the identity of the list of the locals in scope => the edges
    @eh_pending.each do |id, st, x|
      scope = @eh_scope_of[x] || NO_LOANS
      edges = (made[st] ||= {})[scope.object_id] ||= (@eh_pad_handlers[st] || []).map do |l, slots|
        raise BadIR, "unknown label #{l}" unless @labels.key?(l)
        ended = slots + (scope - (@eh_label_scope[l] || [])).reject { |n| slots.include?(n) }
        # (a temporary that the cleanups destroyed and whose storage the handler still has: only its object ended)
        kept = slots.select { |n| @temps[n] && (@eh_label_scope[l] || []).include?(n) }
        [@labels[l], nil, ended, kept]
      end
      (@exc[id] ||= []).concat(edges) unless edges.empty?
    end
  end

  def direct_callee(x)
    return nil unless x.is_a?(Array)
    callee = bh(x) == 'call' ? x[2] : (bh(x) == 'call-borrow' ? x[4] : nil)
    callee.is_a?(IRSym) && callee.sig == '&' ? callee.name : nil
  end

  # A statement that calls __throw, __rethrow, or a callee whose summary may throw.
  def throw_point?(x)
    return false unless x.is_a?(Array)
    name = direct_callee(x)
    if name
      return true if EH_THROWS.include?(name)
      summary = @call_effects.lookup(name)
      return true if summary && summary[:throws]
      return true if @assume && summary.nil? && name.start_with?('_Z') # (a C function throws nothing)
      return true if @summary && @layouts.apart_calls && summary.nil? && (!name.start_with?('_') || name.start_with?('_Z', VIRTUAL_PREFIX))
    elsif bh(x) == 'call' && @layouts.apart_calls && (@summary || bh(x[3]) == 'sret')
      return true
    end
    x.any? { |y| throw_point?(y) }
  end

  # A call that never completes normally: the runtime's throw and terminate entries, or a callee whose summary says
  # (noreturn) (declared, or inferred from a body that no normal return reaches). The call's own effects, its unwinding
  # edges and the may-throw obligations still apply: only the normal edge to the next statement is gone. A function's own
  # name is not trusted by its own summary (a recursive call is not evidence).
  def eh_noreturn?(x)
    return false unless bh(x) == 'eval'
    name = direct_callee(x[1])
    return true if EH_THROWS.include?(name) || EH_NORETURN.include?(name)
    return false unless name && name != @name
    summary = @call_effects.lookup(name)
    summary ? summary[:noreturn] == true : false
  end

  # The frame slot of a try block, when cond is (eq int R (const int 0)) with R the result of _setjmp on a pointer
  # into a local slot.
  def try_frame(cond)
    d = cond.is_a?(String) ? @register_defs[cond] : nil
    return nil unless d && d.length == 1 && bh(d[0]) == 'let' && d[0].length == 4
    e = d[0][3]
    return nil unless bh(e) == 'eq' && e.length == 4 && e[3] == ['const', 'int', '0'] && e[2].is_a?(String)
    r = @register_defs[e[2]]
    return nil unless r && r.length == 1 && bh(r[0]) == 'let' && r[0].length == 4
    call = r[0][3]
    return nil unless direct_callee(call) == '_setjmp' && call.length == 4
    root_slot(call[3])
  end

  # The local slot a pointer is derived from by constant offsets and casts, or nil.
  def root_slot(x)
    return x.name if x.is_a?(IRSym) && x.sig == '$'
    return root_slot(x[1]) if bh(x) == 'offset' && x.length == 3
    return root_slot(x[2]) if bh(x) == 'bitcast' && x.length == 3
    return nil unless x.is_a?(String) && x.start_with?('%')
    d = @register_defs[x]
    return nil unless d && d.length == 1 && bh(d[0]) == 'let' && d[0].length == 4
    root_slot(d[0][3])
  end

  # A handler catches every exception when it has no clause dispatch (catch (...) alone), or when its dispatch on
  # __catch_clause_number ends in a final else (a last catch (...)). A dispatch without one lets the runtime pass
  # other types on: pass 1 of __throw longjmps only into a try whose catch table matches.
  def catch_all?(stmts)
    dispatch = stmts.find { |y| bh(y) == 'if' && clause_test?(y[1]) }
    return true unless dispatch
    return false unless dispatch[3]
    catch_all?(dispatch[3].drop(1))
  end

  def clause_test?(cond)
    d = cond.is_a?(String) ? @register_defs[cond] : nil
    return false unless d && d.length == 1 && bh(d[0]) == 'let' && d[0].length == 4 && bh(d[0][3]) == 'eq'
    r = @register_defs[d[0][3][2]]
    r && r.length == 1 && bh(r[0]) == 'let' && r[0].length == 4 && bh(r[0][3]) == 'load' && eh_global?(r[0][3][2], '__catch_clause_number')
  end

  # The slots a statement subtree declares.
  def declared_slots(x)
    return [] unless x.is_a?(Array)
    own = bh(x) == 'decl' && x[1].is_a?(IRSym) && x[1].sig == '$' ? [x[1].name] : []
    (own + x.flat_map { |y| declared_slots(y) }).uniq
  end

  # Whether a read of BYTES (from OFF) of NAME, one of which may be uninitialized, is an error. With --lenient-init it is for a local
  # only where a byte is uninitialized on every path: C++ code sets an array in a loop, or a variable under a condition that it
  # tests again before the read, which no state here can tell from a forgotten store. An argument's bytes are its summary's.
  def unset?(name, bytes, off, state)
    return false if @assume && leaked?(name, state)
    return true unless lenient_init?(name)
    bytes.any? { |i| state[byte_key(name, off + i)] == ['uninitialized'] }
  end

  # The same of a read of a struct, or of memory in one, whose BYTES are those: C++ code may pass a struct that it filled in part, and
  # a memcpy of one reads its padding.
  def unset_struct?(name, bytes, off, state)
    return unset?(name, bytes, off, state) unless %w[struct union].include?(bh(unconst(@slot_info[name][2]))) && lenient_init?(name)
    bytes.any? && bytes.all? { |i| state[byte_key(name, off + i)] == ['uninitialized'] } && !(@assume && leaked?(name, state))
  end

  # The same of a read at an unknown position of the N bytes of an array at LO: an error where nothing in them was ever set.
  def unset_array?(name, lo, n, state)
    return false if @assume && leaked?(name, state)
    return true unless lenient_init?(name)
    (0...n).all? { |i| state[byte_key(name, lo + i)] == ['uninitialized'] }
  end

  def lenient_init?(name)
    return false unless @layouts.lenient_init && !@layouts.rust
    if @region_count != @regions.length
      @region_names = {}
      @regions.each_value { |r| @region_names[r[:name]] = true }
      @region_count = @regions.length
    end
    !@region_names.key?(name)
  end

  MAYBE_SET = %w[initialized uninitialized].freeze
  DROPPED = ['dropped'].freeze

  # A write of some of the N bytes of ROOT at LO, not known which (a store at a dynamic index, fread): with --lenient-init each may be
  # set from here on. Without it the write initializes none.
  def maybe_set(root, lo, n, state)
    return unless lenient_init?(root)
    slot, size = @slot_info[root]
    entries = state.entries(@slot_keys.byte(slot, 0))
    whole = entries && lo >= 0 && lo + n <= size && @slot_keys.whole(slot, entries)
    return if whole && whole[0] != 'uninitialized'
    change_bytes(root, lo, n, state, 'maybe-set') { |old| old == STORAGE_STATUS['uninitialized'] ? MAYBE_SET : old }
  end

  # LOAN: the message is only that this loan is active where the statement starts. While loans do not end yet (infer_needed_loans), it
  # is kept in @while_active, to be judged when it is known where the loan is needed.
  def diagnostic(code, place, loan = nil)
    if loan && @while_active && !contract_loan?(loan)
      # (made again while a local still holds its previous instance, which a later use reads: only the second solution tells)
      @while_active << [@at, loan, code == 'loan-already-active' && !holders(loan, @remade_in).empty?]
      return
    end
    # (const is no rule of lifetimes in C++, and a contract's (write T) for a forwarded argument may stand for a const reference)
    # The check of a summary needs it: it tells a (read) argument from a (write) one.
    return if code == 'write-through-shared-loan' && !@summary && @layouts.lenient_init && !@layouts.rust
    raise BorrowRefused, 'constructor or destructor call on an object with uninitialized members' if @uninit_refuses && @gate && code == 'uninitialized'
    # A statement about a part of a recursive value, which stands for more than the program names (monomir-recursive.rb).
    @vague = true if @approximate && @report
    msg = "#{@name}: #{code}: #{place}"
    msg += " at #{@cur_loc[0]}:#{@cur_loc[1]}" if @cur_loc
    @errors << msg if @report && !@errors.include?(msg)
  end

  # The loan ID is needed by a use after this statement, but a loan is known by the place in the text that makes it: the use may be
  # of the loan that a later round of a loop makes, or of another pointer the variable holds by then. With --lenient-init it is an
  # error only where a pointer that holds it is there and is itself used again before it is set. And C++ has no rule against two
  # pointers to one object: what ends a pointer is a change of the object that owns the memory it points into (a push_back while an
  # iterator is held), not a read of that object, another pointer into it, or a write of an object that a reference names.
  def loan_conflict(label, id, state, changes)
    if @layouts.lenient_init && !@layouts.rust
      return unless changes && !@creating_loan && @owned_src_loans[id] && (@nested_loans[id] ? releases_all? : (moves_elements? || callee_moves_elements?(id, state)))
      return if @report && !loan_held?(id, state)
    end
    diagnostic('loan-conflict', label + ' (' + id + ')', id)
  end

  # Whether the statement is a call of a member of std::vector or std::string that ends the pointers into it, or a clear(). The other
  # containers keep an element where it is, and what a function of the program does to the elements is not in its summary; pop_back, erase and
  # resize end only some pointers. A function that calls reserve or pop_back may push without a move.
  MOVES_ELEMENTS = /\A_ZN(St6vectorI|St7__cxx1112basic_stringI|Ss).*E(9push_back|12emplace_back|6insert|7emplace|7reserve|13shrink_to_fit|6assign|6append|aS|pL)|\A_ZNSt.*E5clearEv\z/.freeze
  # A std::optional destroys what it holds, and with it the elements of a container.
  ENDS_HELD = /\A_ZNSt8optionalI.*E(5resetEv|aSESt9nullopt_t|7emplaceI)/.freeze
  KEEPS_ROOM = /\A_ZN(St6vectorI|St7__cxx1112basic_stringI|Ss).*E(7reserve|8pop_back)/.freeze

  # Whether the statement destroys every element of its container.
  def releases_all?
    f = @at && direct_callee(call_in(@nodes[@at][0]))
    f && f.start_with?('_ZN') && f.end_with?('D1Ev', 'D2Ev', 'E5clearEv')
  end

  # Whether the call X pushes a container into a local vector of them that the function only ever uses in the ways of NEST_USES.
  def nest_push?(x)
    return false unless TakesBuffer::NEST_PUSH.match?(x[2].name) && x[3].is_a?(IRSym) && x[3].sig == '$'
    (@nest_only ||= {}).fetch(x[3].name) do |n|
      # (an inlined constructor stores the empty vector through registers that are its members' addresses)
      members = {}
      work = [@fn_form]
      until work.empty?
        e = work.pop
        members[e[1]] = true if bh(e) == 'let' && bh(e[-1]) == 'offset' && e[-1][1].is_a?(IRSym) && e[-1][1].sig == '$' && e[-1][1].name == n
        e.each { |y| work << y if y.is_a?(Array) }
      end
      @nest_only[n] = nest_use?(@fn_form, n, members)
    end
  end

  def nest_use?(e, name, members)
    return !(e.sig == '$' && e.name == name) if e.is_a?(IRSym)
    return !members[e] if e.is_a?(String)
    return true unless e.is_a?(Array)
    case bh(e)
    when 'decl', 'scope-end', 'drop-obligation', 'drop-live', 'drop-state', 'drop-state-if-live', 'drop-vacant', 'drop-maybe' then return true
    when 'let' then return true if members[e[1]]
    when 'store'
      own = (e[2].is_a?(IRSym) && e[2].sig == '$' && e[2].name == name) || members[e[2]]
      return true if own && bh(e[3]) == 'null'
    when 'call'
      if e[2].is_a?(IRSym) && e[3].is_a?(IRSym) && e[3].sig == '$' && e[3].name == name
        return TakesBuffer::NEST_USES.match?(e[2].name) && e.drop(4).all? { |y| nest_use?(y, name, members) }
      end
    end
    e.all? { |y| nest_use?(y, name, members) }
  end

  def moves_elements?
    f = @at && direct_callee(call_in(@nodes[@at][0]))
    return false unless f
    # The end of the object that owns the memory, a temporary's too (`p = f().c_str();`), whatever its type.
    return true if f.start_with?('_ZN') && f.end_with?('D1Ev', 'D2Ev')
    return true if f.match?(ENDS_HELD)
    return false unless f.match?(MOVES_ELEMENTS)
    @keeps_room ||= @nodes.each_index.select { |i| (g = direct_callee(call_in(@nodes[i][0]))) && g.match?(KEEPS_ROOM) }
    # (the function's one reserve is itself what moves the elements)
    @keeps_room.empty? || (f.include?('7reserve') && @keeps_room.all? { |i| @nodes[i][0].equal?(@nodes[@at][0]) })
  end

  # Whether the statement calls a function of the program that may give the container of the loan ID a new array (ElementMoves): the
  # container is, or is in, the local that an argument of the call names at a parameter the callee does that to.
  def callee_moves_elements?(id, state)
    x = @at && call_in(@nodes[@at][0])
    f = direct_callee(x)
    return false unless f && bh(x) == 'call'
    at = ElementMoves.of(f)
    return false if at.nil? || at.empty?
    @keeps_room ||= @nodes.each_index.select { |i| (g = direct_callee(call_in(@nodes[i][0]))) && g.match?(KEEPS_ROOM) }
    return false unless @keeps_room.empty?
    args = x.drop(3).reject { |a| bh(a) == 'variadic' }
    at.each_key do |i|
      a = args[i]
      next unless a
      a = a[2] if %w[sret byval].include?(bh(a))
      return true if named_values(a, state).any? { |v| value_root(v) == @loans[id][0] }
    end
    false
  end

  def loan_held?(id, state)
    holds = lambda do |v|
      b = base_origin(v)
      l = b.start_with?('loan:') ? b[5..-1] : owned_loan(b)
      l && (l == id || (@ancestors[l] || []).include?(id))
    end
    @slot_info.each_key do |root|
      next if state[byte_key(root, 0)] == ['dead']
      return true if slot_pointer_values(root, state).any?(&holds) && used_again?(IRSym.new('$', root))
    end
    state.each_of('value') do |k, values|
      return true if values.any?(&holds) && used_again?(k[6..-1])
    end
    false
  end

  # Whether the register or local WHAT is used by the statement being reported or by one after it, before it is set.
  def used_again?(what)
    return true unless @at
    work = [@at]
    seen = {}
    until work.empty?
      id = work.pop
      next if seen[id]
      x = @nodes[id][0]
      case bh(x) == 'assume-null' ? nil : what.is_a?(String) ? set_or_use(x, what) : slot_set_or_use(x, what.name)
      when :use then return true
      when :set
        seen[id] = true
        next
      end
      seen[id] = true
      work.concat(@nodes[id][1])
      (@exc[id] || []).each { |e| work << e[0] }
    end
    false
  end

  def set_or_use(x, reg)
    if %w[let set].include?(bh(x))
      return :use if names_register?(x[-1], reg)
      return x[1] == reg ? :set : nil
    end
    names_register?(x, reg) ? :use : nil
  end

  def names_register?(x, reg)
    return x == reg if x.is_a?(String)
    x.is_a?(Array) && x.any? { |y| names_register?(y, reg) }
  end

  def slot_set_or_use(x, name)
    if bh(x) == 'store' && x[2].is_a?(IRSym) && x[2].sig == '$' && x[2].name == name
      return :use if names_slot?(x[3], name)
      return type_width(x[1]) == @slot_info[name][1] ? :set : nil
    end
    return names_slot?(x, name) ? :set : nil if %w[decl scope-end].include?(bh(x))
    names_slot?(x, name) ? :use : nil
  end

  def names_slot?(x, name)
    return x.sig == '$' && x.name == name if x.is_a?(IRSym)
    x.is_a?(Array) && x.any? { |y| names_slot?(y, name) }
  end

  def key(x)
    if x.is_a?(IRSym)
      return 'slot:' + x.name if x.sig == '$'
      return nil if x.sig == '@' || x.sig == '&'
    end
    return x if x.is_a?(String) && x.start_with?('%')
    raise BorrowRefused, 'unsupported place'
  end

  # Each storage state is a set: dead, uninitialized, initialized, moved. Pointer
  # provenance is a set of local storage identities, or external/unknown.
  # copying: a read that carries byte states instead of requiring them initialized.
  def access(place, state, read, borrowing = nil, width = nil, semantic_type = nil, copying = false)
    return if read && !@list_elements.empty? && @list_elements[storage(place)]
    base = base_origin(place)
    return if base == 'eh' # the exception object: runtime storage, not caller memory
    if base == 'external'
      diagnostic('contract-not-closed', 'external memory') if @summary && !@summary[:open]
      return
    end
    if (own = owned_loan(base))
      # An address-only loan (a vector's end()) grants no access: past the end there is no element, and before it the
      # loan does not exclude a writer of the elements (begin()'s), so a read through it could see their memory freed.
      raise BorrowRefused, 'access through an address-only owned pointer (an end iterator)' if @loans[own][1] == 'addr'
      # Memory the loan's place owns: the loan must be live, and it grants writes only if it is exclusive. The
      # bytes are not tracked (a heap buffer, or the place's own buffer, which the owner's code manages).
      ([own] + @ancestors[own]).each do |id|
        diagnostic('inactive-loan', id) unless state['loan:' + id].include?('active')
      end
      diagnostic('write-through-shared-loan', own) if !read && loan_kind(own, state) == 'shared'
      activate_loans([own] + @ancestors[own], state)
      @touched[@loans[own][0]] = true if @loans[own][0]
      @held_written[@loans[own][0]] = true if !read && @regions.key?(@loans[own][0].to_s)
      address_only(@loans[own][0]) if @addr_regions[@loans[own][0]]
      return
    end
    if base.start_with?('ended:')
      diagnostic('use-after-scope', base[6..-1])
      return
    end
    if base.start_with?('expired:')
      diagnostic('inactive-loan', base[8..-1])
      return
    end
    if ranged?(place)
      range = array_range(base_origin(place))
      unless range
        # A view of a loaded region (see loaded_view?): the summary grants no access to the object. One of a span
        # argument's region is read as far as the object goes, which the caller checked; it cannot be written.
        if span_view?(base)
          diagnostic('write-through-shared-loan', base[5..-1]) unless read
          diagnostic('inactive-loan', base[5..-1]) unless state['loan:' + base[5..-1]].include?('active')
          @touched[base[5..-1]] = true
        else
          address_only(@loans[base[5..-1]][0])
        end
        return
      end
      if range
        @touched[range[0]] = true
        @held_written[range[0]] = true if !read && @regions.key?(range[0])
        address_only(range[0]) if @addr_regions[range[0]]
      end
      return ranged_access(place, state, read, borrowing, width, semantic_type)
    end
    a = address(place)
    raise BorrowRefused, 'unknown pointer provenance' unless a
    name, off, own = a
    width ||= @slot_info[name][1]
    begin
      check_range(name, off, width)
    rescue BorrowRefused
      note_span_region(name)
      raise
    end
    if own
      loan = @loans[own]
      raise BorrowRefused, 'access escapes its loan range' unless off >= loan[3] && off + width <= loan[3] + loan[4]
      ([own] + @ancestors[own]).each do |id|
        diagnostic('inactive-loan', id) unless state['loan:' + id].include?('active')
      end
      diagnostic('write-through-shared-loan', own) if !read && loan[1] == 'shared'
      activate_loans([own] + @ancestors[own], state)
      # A mutation of the place through the loan (a vector's push_back through a reference to it) may free the memory
      # the place owns: the owned pointers given through this loan or an ancestor end here. Their loan conflicts
      # with no access through itself, so a later use of one is inactive-loan.
      expire_owned([own] + @ancestors[own], off, width, state) if (!read || borrowing == 'exclusive') && !@creating_loan
    end
    use_slot(name, off, width, read, state) if (@record_uses || @report) && @deep_borrows
    label = off == 0 && width == @slot_info[name][1] ? name : name + '[' + off.to_s + '..' + (off + width).to_s + ']'
    @touched[name] = true
    forget_sym(name, off, width, state) if @track_syms && (!read || borrowing == 'exclusive')
    # A held region the body writes (an exclusive borrow is a write: a write argument of a call) needs a write mode.
    @held_written[name] = true if (!read || borrowing == "exclusive") && @regions.key?(name)
    # An addr argument's callee takes its address only: an access to its bytes breaks the contract.
    address_only(name, label) if @addr_regions[name] && !@taking_address
    status = byte_statuses(name, off, width, nil, state)
    diagnostic('use-after-scope', label) if status.include?('dead')
    refuse_destroyed_write(name) if !read && status.include?('dropped')
    required = semantic_type ? semantic_bytes(name, off, semantic_type) : nil
    if required
      status = byte_statuses(name, off, width, required, state)
    end
    if read && !copying && !@bytes_unchecked && !@maybe_out && (status.include?('uninitialized') || (@layouts.any_bits && partial_bits?(status))) && unset_struct?(name, required || (0...width).to_a, off, state)
      raise BorrowRefused, 'read of bytes a string write may not have initialized' if str_window_cover?(name, off, width, state)
      diagnostic('uninitialized', label)
    end
    diagnostic('use-after-move', label) if read && status.include?('moved')
    diagnostic('use-after-drop', label) if read && status.include?('dropped')
    loans_at(name).each do |id, loan|
      next if id == own || (own && @ancestors[own].include?(id)) || loan[0] != name || !(state['loan:' + id] || []).include?('active')
      next unless overlaps(off, width, loan[3], loan[4])
      next if own && @alternatives && @alternatives[id] # see with_alternatives
      # An address-only loan grants no access, so taking a loan neither conflicts with one nor is one; a mutation of
      # its place still conflicts with it while it is live.
      next if @creating_loan && (borrowing == 'addr' || loan_kind(id, state) == 'addr')
      # The loan of an element, against the call that selects another element of the same container (@elem_new).
      next if @elem_new && !@elem_demoted[id] && state['elem:' + id] && state['elem:' + id].length == 1 && elem_apart?(state['elem:' + id][0])
      # A read of the container's header only (a (header T) argument): the loan an owned source took grants the element memory the
      # container owns, which the header read does not touch. Any other loan of the bytes (a reference to the container itself,
      # a returned alias of it) is a borrow of the header, and conflicts as before.
      next if @header_read && read && @owned_src_loans[id]
      next if read && borrowing != 'exclusive' && @own_range_loans && @own_range_loans[id]
      next if @copied_elems && @copied_elems[id]
      loan_conflict(label, id, state, !read || borrowing == 'exclusive') if loan_kind(id, state) == 'exclusive' || !read || borrowing == 'exclusive'
    end
    [name, off, width]
  end

  COPIES_ELEMENT = %w[E9push_backE E10push_frontE E12emplace_backI E13emplace_frontI].freeze

  # `v.push_back(v[i])`: the library must read the element before it moves the others, so the element's loan does not conflict with
  # the call's write of the container, and it ends there. The loans of the call's own arguments, by name, or nil.
  def copied_elements(name, resolved, args, state)
    return nil if @rust || !name.start_with?('_ZNSt6vectorI', '_ZNSt5dequeI') || COPIES_ELEMENT.none? { |m| name.include?(m) }
    roots = {}
    resolved[0][2].each { |pl| roots[pl[1]] = true }
    ids = {}
    args.each_with_index do |a, index|
      next if index == 0 || !a.is_a?(String)
      (state['value:' + a] || []).each do |v|
        id = owned_loan(base_origin(v))
        ids[id] = true if id && @owned_src_loans[id] && roots[@loans[id][0]]
      end
    end
    ids.empty? ? nil : ids
  end

  # The owned pointers given through one of the loans IDS become pointers through an ended loan, unless they name an
  # owner outside the mutated bytes [OFF, OFF + WIDTH) of the loans' slot.
  def expire_owned(ids, off, width, state)
    return unless @owned_seen
    hit = lambda do |p|
      id = owned_loan(p)
      next false unless id && ids.include?(id)
      # A call that selects another element of the same container leaves a pointer that provably selects a different one.
      tag = @elem_new ? elem_tag(p) : nil
      next false if tag && elem_apart?(tag[0])
      i = p.index(' @')
      next true unless i
      o, w = p[i + 2..-1].split('+')
      overlaps(off, width, o.to_i, w.to_i)
    end
    entries = buckets_holding(ids.map { |id| 'loan:' + id }).flat_map { |id| (state.bucket(id) || {}).keys }
    entries.each do |entry|
      next unless entry.start_with?('value:', 'pointer:') && state[entry].any? { |p| hit.call(p) }
      state[entry] = state[entry].map { |p| hit.call(p) ? 'expired:' + owned_loan(p) : p }.uniq.sort
    end
  end

  # A write into a C++ object after its destructor ran is undefined, unless placement new makes a new object there,
  # which the checker cannot tell from a store.
  def refuse_destroyed_write(name)
    raise BorrowRefused, 'write to a destroyed C++ object (placement new is unsupported)' if object_slot?(name)
  end

  # An access at an unknown position of an array: every byte of the range must
  # allow it, and a write initializes none (a weak update).
  def ranged_access(place, state, read, borrowing, width, semantic_type)
    raise BorrowRefused, 'borrow through a dynamic index' if borrowing || semantic_type
    name, lo, n, own = array_range(base_origin(place))
    raise BorrowRefused, 'access through a dynamic index requires a width' unless width
    raise BorrowRefused, 'access wider than its array' if width > n
    if own
      ([own] + @ancestors[own]).each do |id|
        diagnostic('inactive-loan', id) unless state['loan:' + id].include?('active')
      end
      diagnostic('write-through-shared-loan', own) if !read && @loans[own][1] == 'shared'
      activate_loans([own] + @ancestors[own], state)
      expire_owned([own] + @ancestors[own], lo, n, state) unless read # see access
    end
    label = lo == 0 && n == @slot_info[name][1] ? name : name + '[' + lo.to_s + '..' + (lo + n).to_s + ']'
    forget_sym(name, lo, n, state) if @track_syms && !read
    status = byte_statuses(name, lo, n, nil, state)
    diagnostic('use-after-scope', label) if status.include?('dead')
    refuse_destroyed_write(name) if !read && status.include?('dropped')
    if read && (status.include?('uninitialized') || (@layouts.any_bits && partial_bits?(status))) && unset_array?(name, lo, n, state)
      raise BorrowRefused, 'read of bytes a string write may not have initialized' if str_window_cover?(name, lo, n, state)
      diagnostic('uninitialized', label)
    end
    diagnostic('use-after-move', label) if read && status.include?('moved')
    diagnostic('use-after-drop', label) if read && status.include?('dropped')
    loans_at(name).each do |id, loan|
      next if id == own || (own && @ancestors[own].include?(id)) || loan[0] != name || !(state['loan:' + id] || []).include?('active')
      next unless overlaps(lo, n, loan[3], loan[4])
      loan_conflict(label, id, state, !read) if loan_kind(id, state) == 'exclusive' || !read
    end
    nil
  end

  # Rust's interior mutability: the bytes of an UnsafeCell<T> ((interior-mutable ...) objects) may be written
  # through a shared loan. Such a write, a store or a call's write argument at each of PLACES, is accepted only
  # when the block, which performs it on a copy of STATE, leaves that state unchanged: a scalar written over
  # initialized bytes that hold no pointer. What the checker concluded from the loan being shared then still
  # holds, and the caller checks the write as a read. Any other write through a shared loan is an error as before.
  def interior_write?(places, width, state)
    return false if @layouts.interior.empty? || places.empty?
    ok = places.all? do |p|
      a = !ranged?(p) && address(p)
      next false unless a && a[2] && @loans[a[2]][1] == 'shared'
      # (A Rust owner that holds more than the cell, an Rc<Cell<i32>>, keeps its own drop.)
      next false if drops_at(a[0]).values.any? do |d|
        d[:root] == a[0] && overlaps(a[1], width, d[:off], d[:width]) &&
          !(@deep_borrows && d[:off] <= a[1] && a[1] + width <= d[:off] + d[:width] && width < d[:width])
      end
      bytes = (@interior_bytes ||= {})[a[0]] ||= @layouts.interior_bytes(@slot_info[a[0]][2])
      (a[1]...a[1] + width).all? { |i| bytes.include?(i) }
    end
    return false unless ok
    trial = state.dup
    yield trial
    trial.same?(state)
  end

  # A two-phase loan (Rust's autoref `&mut` of a method receiver) is reserved when it is created and acts
  # as a shared loan until its first use, a deref or a call argument, which activates it: from then on it
  # is exclusive, and the loans of its place still live there conflict with it. On a path join that
  # activated it on one side it counts as exclusive.
  def loan_kind(id, state)
    kind = @loans[id][1]
    return kind unless kind == 'two-phase'
    (state['phase:' + id] || ['activated']).include?('activated') ? 'exclusive' : 'shared'
  end

  # Rust borrows deeply: a borrow of the whole of w also borrows what is reached through the `&mut` references in it, so
  # it conflicts with a live borrow made through one (`let a = &mut w.r.x; g(w); *a = 1`), whether or not the callee
  # goes there. ROOT[OFF, OFF + WIDTH) is borrowed, exclusively or not. A loan made through a pointer stored there is a
  # descendant of the loan the pointer holds. A call's result is left to the loans it keeps, which its signature names.
  def deep_borrow(root, off, width, exclusive, state, seen = [])
    return unless @deep_borrows && @slot_info[root]
    held = []
    prefix = 'pointer:' + @slot_info[root][0].to_s + ':'
    state.each_in(prefix) do |key, values|
      parts = key.split(':')
      held.concat(values) if overlaps(off, width, parts[2].to_i, parts[3].to_i)
    end
    @held_regions.each do |(r, o), name|
      held << 'loan:' + name if r == root && overlaps(off, width, o, 8) && !state[pointer_key(root, o, 8)]
    end
    held.uniq.each do |p|
      base = base_origin(p)
      parent = base.start_with?('loan:') ? base[5..-1] : nil
      next if parent.nil? || seen.include?(parent) || !@loans.key?(parent)
      seen << parent
      descendants(parent).each do |id|
        next unless (state['loan:' + id] || []).include?('active')
        next if @alternatives && @alternatives[id]
        next if ([id] + @ancestors[id].take_while { |a| a != parent }).any? { |a| @kept_loans.key?(a) }
        diagnostic('loan-conflict', parent + ' (' + id + ')') if exclusive || loan_kind(id, state) == 'exclusive'
      end
      deep_borrow(@loans[parent][0], @loans[parent][3], @loans[parent][4], exclusive, state, seen)
    end
  end

  def activate_loans(ids, state)
    ids.each do |id|
      next unless @loans[id][1] == 'two-phase' && (state['phase:' + id] || []).include?('reserved')
      loan = @loans[id]
      loans_at(loan[0]).each do |other, l|
        next if other == id || @ancestors[id].include?(other) || @ancestors[other].include?(id)
        next unless l[0] == loan[0] && (state['loan:' + other] || []).include?('active')
        next unless overlaps(loan[3], loan[4], l[3], l[4])
        next if l[1] == 'addr' # an address-only loan grants no access: see access
        next if @alternatives && @alternatives[other] # see with_alternatives
        label = loan[3] == 0 && loan[4] == @slot_info[loan[0]][1] ? loan[0] : loan[0] + '[' + loan[3].to_s + '..' + (loan[3] + loan[4]).to_s + ']'
        diagnostic('loan-conflict', label + ' (' + other + ')')
      end
      deep_borrow(loan[0], loan[3], loan[4], true, state)
      state['phase:' + id] = ['activated']
    end
  end

  # The two-phase loans of the pointers stored in a call argument's memory: the callee may use them.
  def activate_memory_loans(root, off, width, state)
    prefix = 'pointer:' + @slot_info[root][0].to_s + ':'
    state.each_in(prefix) do |key, values|
      parts = key.split(':')
      next unless overlaps(off, width, parts[2].to_i, parts[3].to_i)
      values.each do |v|
        b = base_origin(v)
        activate_loans([b[5..-1]] + @ancestors[b[5..-1]], state) if b.start_with?('loan:')
      end
    end
  end

  # EDG's lowered exception handling links frames, which are locals, from the
  # global @"__curr_eh_stack_entry". The runtime reads them only while unwinding,
  # and every call this checker accepts is nothrow, so the stack is a tracked
  # value: a function must leave it as it found it (the caller's frames).
  def eh_top?(x)
    x.is_a?(IRSym) && x.sig == '@' && x.name == '__curr_eh_stack_entry'
  end

  # The region counter (EDG's __eh_curr_region) says which frame objects are alive, for the runtime's unwinding. It is
  # scalar bookkeeping that the normal path updates around each object, not program memory.
  def eh_global?(x, name)
    x.is_a?(IRSym) && x.sig == '@' && x.name == name
  end

  def eh_region?(x)
    x.is_a?(IRSym) && x.sig == '@' && x.name == '__eh_curr_region'
  end

  def check_eh_stack(state)
    top = state['value:@eh'] || ['external']
    return if top == ['external']
    left = top.reject { |p| p == 'external' }.map { |p| b = base_origin(p); b.start_with?('ended:') ? b[6..-1] : (storage(p) || b) }
    diagnostic('eh-frame-not-popped', left.uniq.sort.join(','))
  end

  # (copy N DST SRC) moves byte states and the pointer values wholly inside the
  # range from SRC to DST. External memory reads as initialized bytes without
  # pointer provenance; a local address may not be copied into it.
  #
  # (move N DST SRC) is a copy that moves the value (a Rust move of an aggregate): SRC must be a local
  # place, the move conflicts with every live loan of it, as move-value does, and its initialized bytes
  # become moved. The drop obligations inside SRC become vacant; one that the range only partly
  # covers is refused. Those DST overlaps are written, so a live one is an overwrite, and they need a
  # new drop-live. (move N SRC) moves the value out to storage the function does not see, a by-value
  # call argument that the call has already read.
  def scalar_read_of_pointer(place, width, state)
    return if ranged?(place) || place == 'external' || place == 'eh'
    a = address(place)
    return unless a
    root, off = a
    return unless @slot_info[root]
    prefix = 'pointer:' + @slot_info[root][0].to_s + ':'
    state.each_in(prefix) do |key, v|
      parts = key.split(':')
      next unless overlaps(off, width, parts[2].to_i, parts[3].to_i)
      raise BorrowRefused, 'integer read of the bytes of a pointer' if pointer_transfer(v).any? { |q| q != 'external' }
    end
    if @regions.values.any? { |r| r[:name] == root } || @byval.values.include?(root)
      initialized_pointers(@slot_info[root][2]).each do |o|
        next unless overlaps(off, width, o, 8) && !state[pointer_key(root, o, 8)]
        raise BorrowRefused, 'integer read of the bytes of a pointer'
      end
    end
  end

  # The locals that every pointer of VALUES names, nil when one is something else (or is not known).
  def returned_locals(values)
    names = values.map do |p|
      base = base_origin(p)
      next nil if %w[external eh unknown].include?(base) || base.start_with?('expired:')
      next base[6..-1] if base.start_with?('ended:')
      own = owned_loan(p)
      next nil if own && @loans[own] && @byval_regs.values.include?(@loans[own][0].to_s)
      name = storage(p)
      next nil if name.nil? || !@slot_info.key?(name) || @regions.values.any? { |r| r[:name] == name } || @byval.values.include?(name)
      name
    end
    names.empty? || names.any?(&:nil?) ? nil : names
  end

  # Whether X copies into the function's result object as the last thing before the return: only ends of locals, and their
  # destructors, are between.
  def last_copy?(x)
    result = @fn_form[3].is_a?(Array) ? @fn_form[3].find { |p| bh(p) == 'sret' } : nil
    result && x[2] == result[1] ? last_before_return?(x) : false
  end

  # The same of any statement X, or of a call X that is a statement.
  def last_before_return?(x)
    found = false
    walk = lambda do |xs|
      last = nil
      xs.each do |s|
        next unless s.is_a?(Array)
        if s.equal?(x) || (bh(s) == 'eval' && s[1].equal?(x))
          last = s
        elsif bh(s) == 'return' || (last && only_returns?(s))
          found = true if last
          last = nil
        elsif ends_only?(s)
          next
        else
          last = nil
          walk.call(s)
        end
      end
    end
    walk.call(@fn_form.drop(4))
    found
  end

  def ends_only?(s)
    %w[scope-end loc eh-state drop-state].include?(bh(s)) || destructor_call?(s)
  end

  # A block of the ends of locals and a return.
  def only_returns?(s)
    bh(s) == 'block' && bh(s.last) == 'return' && s[1...-1].all? { |y| ends_only?(y) }
  end

  def destructor_call?(s)
    return false unless bh(s) == 'eval'
    name = direct_callee(s[1]).to_s
    name.start_with?('_ZN') && name.end_with?('D1Ev', 'D2Ev')
  end

  def copy_memory(x, state, moving = false)
    # (copy N DST SRC ALIGN): the alignment is the last item, not the source (the byte states do not depend on it)
    form = x
    x = x[0, 4] if x.length == 5
    n = constant_offset(x[1])
    raise BadIR, 'negative copy length' if n < 0
    src = value(x[-1], state)
    dst = x.length == 4 ? value(x[2], state) : nil
    if src.empty? || (dst && dst.empty?) || (src + (dst || [])).include?('unknown')
      raise BorrowRefused, 'copy with unknown pointer provenance'
    end
    raise BorrowRefused, 'copy through an aliased place' unless src.length == 1 && (dst.nil? || dst.length == 1)
    raise BorrowRefused, 'copy through a dynamic index' if ranged?(src[0]) || (dst && ranged?(dst[0]))
    bytes = Array.new(n) { ['initialized'] }
    pointers = []
    # A copy of a whole T out of, or into, a T that is its first bytes only (see cut_copy): NS bytes are read, ND written.
    ns = cut_copy(src[0], n, false)
    nd = dst ? cut_copy(dst[0], n, true) : n
    ns = nd if nd < ns
    if dst && ns == n && @layouts.cut? && (a = address(dst[0])) && @slot_info[a[0]] && a[1] + n <= @slot_info[a[0]][1]
      # `B t = d;`, a D sliced: what the copy puts after the B's own bytes is t's padding, and what it reads there (a
      # member of the D) is not read as a value. A reference to that member may be live.
      e = @layouts.cut_object(@slot_info[a[0]][2], a[1], n)
      ns = e if e
    end
    refuse_sliced_read(src[0], n, dst && dst[0], state) if ns == n && @layouts.cut?
    src_at = nil # the source's local place; nil for memory the checker does not track
    if %w[external eh].include?(base_origin(src[0])) || owned_loan(base_origin(src[0]))
      raise BorrowRefused, 'moves require a local source place' if moving
      access(src[0], state, true, nil, n)
    else
      raise BorrowRefused, 'moves require a local source place' if moving && address(src[0]) && address(src[0])[2]
      a = access(src[0], state, true, moving ? 'exclusive' : nil, ns, nil, true)
      return unless a
      root, off, = a
      # A C++ object is never moved as a Rust value is: its destructor still runs.
      raise BorrowRefused, 'move of a C++ object' if moving && drops_at(root).values.any? { |d| d[:object] && d[:root] == root && overlaps(off, ns, d[:off], d[:width]) }
      if moving
        move_drop_obligations(root, off, ns, state)
      elsif drops_at(root).values.any? { |d| !d[:object] && d[:root] == root && overlaps(off, ns, d[:off], d[:width]) && !(@deep_borrows && d[:variants]) }
        # (A copy out of an enum's variant takes no value that owes a drop: those of the other variants are not there.)
        raise BorrowRefused, 'copy of drop-obligated storage requires a copy contract'
      end
      record_memory_loan_values(root, off, ns, state)
      deep_borrow(root, off, ns, true, state) if moving
      src_at = [root, off]
      # A reference member of an argument region holds its held region's loan, which the copy keeps.
      @held_regions.each do |(r, o), name|
        next unless r == root && o >= off && o + 8 <= off + ns && !state[pointer_key(root, o, 8)]
        @held_used[name] = true
        pointers << [o - off, 8, ['loan:' + name]]
      end
      bytes = (0...ns).map { |i| (state[byte_key(root, off + i)] || ['dead']).map { |b| b == 'dead' ? 'uninitialized' : b }.uniq.sort }
      # What the copy reads after the T's own bytes is its padding, or a derived object's member: nothing that is known.
      bytes.concat(Array.new(n - ns) { ['uninitialized'] }) if ns < n
      # (code that is not checked may have set any byte of a leaked local)
      bytes = bytes.map { |b| b.map { |v| v == 'uninitialized' ? 'initialized' : v }.uniq } if @assume && leaked?(root, state)
      # A copy takes unset bytes without a diagnostic (the use of the copy has it, and names the copy): summary inference is told
      # that they came out of an argument's memory, which is then no init argument (SummaryInference#search_modes).
      (@uninit_copied ||= {})[root] = true if bytes.any? { |b| b.include?('uninitialized') } && @regions.values.any? { |r| r[:name] == root }
      prefix = 'pointer:' + @slot_info[root][0].to_s + ':'
      state.each_in(prefix) do |key, v|
        parts = key.split(':')
        o, w = parts[2].to_i, parts[3].to_i
        pointers << [o - off, w, v] if o >= off && o + w <= off + ns
      end
      # The pointers an argument's pointee (or a by-value parameter's copy) holds on entry are the caller's, and no state
      # names them unless a loaded source does: a copy out of it carries them, with a provenance the body does not know.
      # Without this a swap of two arguments' pointees moved a caller's pointer into another argument's memory unseen.
      if @regions.values.any? { |r| r[:name] == root } || @byval.values.include?(root)
        initialized_pointers(@slot_info[root][2]).each do |o|
          next unless o >= off && o + 8 <= off + ns && !pointers.any? { |po, pw, _v| po == o - off && pw == 8 }
          pointers << [o - off, 8, ['unknown']]
        end
      end
      if moving
        drop_str_windows(root, off, ns, state)
        change_bytes(root, off, ns, state, 'move') { |old| old.map { |s| s == 'initialized' ? 'moved' : s }.uniq.sort }
      end
    end
    return unless dst
    if %w[external eh].include?(base_origin(dst[0])) || owned_loan(base_origin(dst[0]))
      access(dst[0], state, false, nil, n)
      if pointers.any? { |_o, _w, v| pointer_transfer(v).any? { |p| p != 'external' } }
        # `return view;`: the caller gets a pointer to what ends here
        ended = pointers.filter_map { |_o, _w, v| returned_locals(pointer_transfer(v)) }
        return diagnostic('return-local-address', ended[0][0]) if !ended.empty? && last_copy?(form)
        raise BorrowRefused, 'copy into external storage may escape a local address'
      end
      return
    end
    a = access(dst[0], state, false, nil, nd)
    return unless a
    root, off, = a
    raise BorrowRefused, 'copy over a reference member of argument memory' if bound_region?(root) && marked_overlap?(root, off, nd)
    # An external field takes external memory only: a pointer the copy carries there must be one, and bytes without a
    # known pointer qualify when they come from memory the checker does not track (which holds no local address) or
    # from an external field of the source's own type.
    @layouts.external_offsets(@slot_info[root][2]).each do |e|
      next unless overlaps(off, nd, e, 8)
      raise BorrowRefused, 'copy over part of an external field' unless e >= off && e + 8 <= off + nd
      next if src_at && external_field?(src_at[0], src_at[1] + e - off)
      carried = pointers.find { |o, w, _v| o == e - off && w == 8 }
      if carried
        raise BorrowRefused, 'copy of unknown pointer provenance into an external field' if carried[2].include?('unknown')
        diagnostic('external-field', root + '[' + e.to_s + ']') if pointer_transfer(carried[2]).any? { |p| p != 'external' }
      elsif src_at
        raise BorrowRefused, 'copy into an external field from memory without one'
      end
    end
    raise BorrowRefused, 'move into a C++ object' if moving && drops_at(root).values.any? { |d| d[:object] && d[:root] == root && overlaps(off, nd, d[:off], d[:width]) }
    over = drops_at(root).values.select { |d| overlaps(off, nd, d[:off], d[:width]) && d[:root] == root } if @deep_borrows && !moving
    if moving || (over && over.all? { |d| d[:variants] })
      # (A copy into an enum builds a variant there, as a store does.)
      track_drop_write(root, off, nd, state, nil, dst[0])
    elsif drops_at(root).values.any? { |d| !d[:object] && d[:root] == root && overlaps(off, nd, d[:off], d[:width]) }
      raise BorrowRefused, 'copy into drop-obligated storage requires a copy contract'
    end
    if @regions.values.any? { |r| r[:name] == root }
      raise BorrowRefused, 'copy of unknown pointer provenance into argument memory' if pointers.any? { |_o, _w, v| v.include?('unknown') }
      pointers.each { |o, _w, v| check_escape(root, off + o, pointer_transfer(v)) }
    end
    forget_pointer_values(root, off, nd, state)
    drop_str_windows(root, off, nd, state)
    nd.times do |i|
      key = byte_key(root, off + i)
      state[key] = bytes[i] unless (state[key] || ['dead']).include?('dead')
    end
    if @deep_borrows && src_at
      # The bytes copied over are the source's now, whose pointers are listed: nothing stale is left there.
      prefix = "pointer:#{@slot_info[root][0]}:"
      state.keys_in(prefix).each do |key|
        parts = key.split(':')
        state.delete(key) if parts[2].to_i >= off && parts[2].to_i + parts[3].to_i <= off + nd && !@regions.values.any? { |x| x[:name] == root }
      end
    end
    pointers.each { |o, w, v| state[pointer_key(root, off + o, w)] = v }
    linger(root, state[linger_key(src_at[0])] || [], state) if @deep_borrows && src_at && src_at[0] != root && !pointers.empty?
  end

  # The bytes that (copy N ...) reads from PLACE, or writes there. A class T that is a base whose tail padding is reused is
  # its first bytes only behind a pointer (BorrowLayouts#extent), and so is a loan of it or an argument's region, but the
  # front end copies sizeof(T) bytes out of an lvalue of T (`T t = *p;`: what it reads after T's data it puts in t's
  # padding) and into the return slot (`return t;`, a complete object: apply_call_effects refuses a caller whose return
  # slot is not). Those two read and write the T's own bytes; any other copy past a loan or a region is refused as before.
  # (copy_memory also reads no more than it writes, nor more than the T's own bytes into a T whose tail is padding.)
  def cut_copy(place, n, writing)
    return n unless @layouts.cut?
    a = address(place)
    return n unless a && a[2]
    loan = @loans[a[2]]
    return n unless a[1] == loan[3] && loan[4].is_a?(Integer) && n > loan[4]
    desc = @layouts.lookup(loan[5])
    return n unless desc && desc[:size] == n && @layouts.extent(loan[5]) == loan[4]
    return n if writing && a[0] != @sret_region
    loan[4]
  end

  # (copy N DST SRC) of a D whose base B has D's member in its tail padding, where B is N bytes too: the whole D, or the
  # B sliced off it (`new B(d)`)? Into a described local the answer is known (copy_memory). Elsewhere it is not, and a
  # copy of the B reads that member's bytes without reading the member: with a live exclusive loan of nothing but those
  # bytes, the conflict that a read of them would be reported as may be false, so it is refused.
  def refuse_sliced_read(place, n, dst, state)
    a = address(place)
    return unless a && @slot_info[a[0]]
    root, off, own = a
    c = @layouts.cut_at(@slot_info[root][2], off, n)
    return unless c && !c[1]
    d = dst && address(dst)
    to = d && @slot_info[d[0]] && @layouts.lookup(@slot_info[d[0]][2])
    return if to && !to[:opaque]
    e = c[0]
    loans_at(root).each do |id, loan|
      next if id == own || (own && @ancestors[own].include?(id)) || loan[0] != root || !(state['loan:' + id] || []).include?('active')
      next unless overlaps(off + e, n - e, loan[3], loan[4]) && !overlaps(off, e, loan[3], loan[4])
      raise BorrowRefused, 'copy of a class or of its base, whose tail padding holds a borrowed member' if loan_kind(id, state) == 'exclusive'
    end
  end

  def invalidate_pointers(state, from, to)
    buckets_holding(from).each do |id|
      (state.bucket(id) || NOTHING_AT).keys.each do |entry|
        next if entry.start_with?('linger') || (entry.start_with?('guard') && !entry.include?(':pointer:'))
        state[entry] = state[entry].map do |p|
          b = base_origin(p)
          from.include?(b) || (owned_loan(b) && from.include?('loan:' + owned_loan(b))) ? to : p
        end.uniq
      end
    end
  end

  # The buckets of pointer values in which some state has held a pointer from one of the ORIGINS ("local:x", "loan:l"), or one into
  # memory that such a loan's place owns: no other entry of any state names them.
  def buckets_holding(origins)
    fresh = @state_keys.fresh
    @holding ||= {}
    until fresh.empty?
      id, v = fresh.pop
      base = base_origin(v)
      owned = owned_loan(base)
      [base, owned && 'loan:' + owned].each { |o| (@holding[o] ||= {})[id] = true if o }
    end
    found = {}
    origins.each { |o| @holding[o]&.each_key { |id| found[id] = true } }
    found.keys
  end

  def storage(place)
    return @loans[owned_loan(place)][0] if owned_loan(place)
    if ranged?(place)
      range = array_range(base_origin(place))
      return range ? range[0] : @loans[base_origin(place)[5..-1]][0]
    end
    a = address(place)
    a ? a[0] : nil
  end

  def record_loan_values(values)
    if @record_uses
      values.each do |v|
        v = base_origin(v)
        id = nil
        id = v[5..-1] if v.start_with?('loan:')
        id = owned_loan(v) if owned_loan(v)
        id = v[8..-1] if v.start_with?('expired:')
        @record_uses << id if id && !@record_uses.include?(id)
      end
    end
    values
  end

  # A borrow of the argument for as long as the result lives is one of what the argument's references borrow too: in
  # `&'c mut Q<'b>`, 'b outlives 'c. So the loans held in the memory of a loan that CHILD, of the reborrow ID, keeps are kept.
  def find_kept(id, child, state)
    seen = []
    work = (@kept_loans[child] || []).dup
    held_values_of(@reborrow_holds[id] || [], state).each { |v| (b = base_origin(v)).start_with?('loan:') && work << b[5..-1] }
    until work.empty?
      k = work.pop
      next if seen.include?(k) || !@loans.key?(k)
      seen << k
      root, _kind, _parent, off, width = @loans[k]
      next unless @slot_info[root]
      prefix = "pointer:#{@slot_info[root][0]}:"
      state.each_in(prefix) do |key, values|
        parts = key.split(':')
        next unless overlaps(off, width, parts[2].to_i, parts[3].to_i)
        values.each do |v|
          base = base_origin(v)
          work << base[5..-1] if base.start_with?('loan:')
        end
      end
    end
    fresh = seen - (@kept_loans[child] || []) - [child]
    return if fresh.empty?
    list = (@found_keeps[id] ||= [])
    fresh.each { |l| list << l unless list.include?(l) }
  end

  # The value of a reborrow with several parents (reborrow_children): for each loan the source pointer may hold, the
  # child made of it, else the pointer itself (a loan that is not one of its parents, or at another offset).
  def several_reborrow(id, sources, state)
    children = @reborrow_children[id] || {}
    made = []
    result = with_alternatives(sources) do
      sources.map do |p|
        base = base_origin(p)
        parent = base.start_with?('loan:') ? base[5..-1] : nil
        child = parent && !ranged?(p) && children[parent]
        if parent && !child && !ranged?(p) && @multi_reborrows[id][4]
          list = (@found_parents[id] ||= [])
          list << parent unless list.include?(parent)
        end
        a = child && address(p)
        next p unless a && a[1] == @loans[child][3]
        loan = @loans[child]
        record_loan_definition(child)
        # Making the loan uses the loans it keeps: they must not have ended by then.
        record_loan_values((@kept_loans[child] || []).map { |k| 'loan:' + k })
        find_kept(id, child, state) if @deep_borrows && @reborrow_keeps[id]
        loan_remade(child, state)
        # The object a loaded source points into (address-only) grants no access; an access through the child is the error.
        address = @addr_regions[@loans[parent][0]]
        if loan[1] != 'shared' && @loans[parent][1] == 'shared' && !address
          diagnostic('exclusive-reborrow-of-shared', @regions.values.any? { |r| r[:name] == parent } ? parent + ' (' + child + ')' : child)
        end
        @creating_loan = true
        @taking_address = address
        access(p, state, true, loan[1], loan[4], loan[5], address)
        @taking_address = false
        @creating_loan = false
        deep_borrow(loan[0], loan[3], loan[4], loan[1] == 'exclusive', state)
        made << child
        'loan:' + child
      end
    end
    made.each do |child|
      state['loan:' + child] = ['active']
      state['phase:' + child] = ['reserved'] if @loans[child][1] == 'two-phase'
    end
    result.uniq.sort
  end

  # A loan made again while an earlier one of the same statement is active. Two shared loans of a place do not conflict, and
  # a Rust loop makes them (v.push(&x)).
  def loan_remade(id, state)
    return unless state['loan:' + id].include?('active')
    @remade_in = state
    diagnostic('loan-already-active', id, id) unless @deep_borrows && @loans[id][1] == 'shared'
  end

  def record_loan_definition(id)
    @record_defs << id if @record_defs && !@record_defs.include?(id)
  end

  # DESC: the record of the value that is used, when its bytes may hold another one (an enum's other variant): only the
  # pointers of its own type are then its.
  def record_memory_loan_values(root, off, width, state, desc = nil)
    prefix = 'pointer:' + @slot_info[root][0].to_s + ':'
    state.each_in(prefix) do |key, values|
      parts = key.split(':')
      next unless overlaps(off, width, parts[2].to_i, parts[3].to_i)
      next if desc && !desc[:opaque] && !desc[:pointers].include?(parts[2].to_i - off)
      record_loan_values(values)
    end
  end

  # A byval-deep argument: the callee reads what the pointers stored in ROOT[OFF, OFF + WIDTH) reach,
  # transitively (formatting reads the values a fmt::Arguments refers to). Each pointer's referent is
  # the range of its loan, or the rest of its slot. Its bytes are read as a copy would, carrying their
  # states (the callee reads only the bytes its types define). A pointer of unknown provenance
  # could reach a local, so it is refused; one into external memory reaches nothing tracked.
  # LIST: an initializer_list, of which an unknown pointer (that of an empty list) is no refusal.
  def read_through(root, off, width, state, seen, list = false)
    prefix = 'pointer:' + @slot_info[root][0].to_s + ':'
    state.keys_in(prefix).each do |key|
      parts = key.split(':')
      next unless overlaps(off, width, parts[2].to_i, parts[3].to_i)
      state[key].each do |v|
        b = base_origin(v)
        next if b == 'external' || b == 'eh'
        if b.start_with?('ended:') || b.start_with?('expired:') || owned_loan(b)
          access(v, state, true)
          next
        end
        a = address(v)
        a ||= [nil, nil, nil] if @deep_borrows && ranged?(v) && array_range(b)
        next if list && a.nil?
        raise BorrowRefused, 'read-through argument holds a pointer of unknown provenance' unless a
        record_loan_values([v])
        name, poff, own = a
        if poff.nil?
          # An unknown position in an array (a slice's dynamic start): any of its elements may be read.
          name, poff, n, own = array_range(b)
          raise BorrowRefused, 'read-through argument holds a pointer of unknown provenance' unless name
        else
          n = own ? @loans[own][3] + @loans[own][4] - poff : @slot_info[name][1] - poff
        end
        next if n <= 0 || seen.include?([name, poff, n])
        seen << [name, poff, n]
        access(v, state, true, nil, n, nil, true)
        read_through(name, poff, n, state, seen, list)
      end
    end
  end

  # A std::initializer_list of pointers at ROOT[OFF, OFF + WIDTH), passed by value to a callee that copies its elements into memory
  # the checker does not track (a std::vector of pointers built from the list): no local address may get there (the escape rule), so
  # each pointer of the array the list points to must be external or null, as a pushed pointer must (the `keep` check of
  # apply_call_effects). The array is the rest of the local slot (or of the loan) the list's pointer points into, as read_through
  # takes it. A list in memory the checker does not track (external or owned, or a list whose array is such memory) holds only
  # such pointers already; a list's pointer of unknown provenance, an element the state has no pointer for (written by a call or a
  # copy of unknown bytes), and one that is or may be a local's address are refused.
  def check_kept_list(root, off, width, state)
    prefix = 'pointer:' + @slot_info[root][0].to_s + ':'
    seen = false
    state.keys_in(prefix).each do |key|
      parts = key.split(':')
      next unless overlaps(off, width, parts[2].to_i, parts[3].to_i)
      seen = true
      state[key].each do |v|
        b = base_origin(v)
        next if b == 'external' || b == 'eh' || b.start_with?('ended:') || b.start_with?('expired:') || owned_loan(b)
        a = address(v)
        raise BorrowRefused, 'a pointer kept by a call has unknown provenance' unless a && !a[1].nil?
        name, poff, own = a
        n = own ? @loans[own][3] + @loans[own][4] - poff : @slot_info[name][1] - poff
        next if n <= 0
        known = []
        state.each_in('pointer:' + @slot_info[name][0].to_s + ':') do |akey, values|
          aparts = akey.split(':')
          next unless overlaps(poff, n, aparts[2].to_i, aparts[3].to_i)
          raise BorrowRefused, 'a pointer kept by a call may hold a local address' if values.any? { |e| e != 'external' }
          known << [aparts[2].to_i, aparts[3].to_i]
        end
        # (every byte of the array is a pointer the state knows: the ranges, in any order, reach from its start to its end)
        at = poff
        more = true
        while more
          more = false
          known.each do |o, w|
            next unless o <= at && o + w > at
            at = o + w
            more = true
          end
        end
        raise BorrowRefused, 'a pointer kept by a call has unknown provenance' unless at >= poff + n
      end
    end
    raise BorrowRefused, 'a pointer kept by a call has unknown provenance' unless seen
  end

  def scalar_abi_class(ty)
    return 's' if ty == 'float'
    return 'd' if ty == 'double'
    return nil unless ty.is_a?(String) && BorrowLayouts::PRIMITIVES.key?(ty)
    BorrowLayouts::PRIMITIVES[ty] <= 4 ? 'w' : 'l'
  end

  def check_memory_argument_abi(arg)
    return if arg.is_a?(IRSym)
    # The register of a by-value parameter is the address of the callee's own copy: a pointer.
    return if arg.is_a?(String) && @byval.key?(arg)
    return if bh(arg) == 'null' && arg.length == 2 && bh(arg[1]) == 'ptr' # a null pointer constant: pointer class
    return check_memory_argument_abi(arg[1]) if bh(arg) == 'offset'
    actual = @register_types[arg] || []
    unless !actual.empty? && actual.all? { |t| bh(t) == 'ptr' || scalar_abi_class(t) == 'l' }
      raise BorrowRefused, 'memory call argument does not have a pointer ABI class'
    end
  end

  def check_value_argument(arg, ty)
    actual = bh(arg) == 'const' ? [arg[1]] : (@register_types[arg] || [])
    if actual.empty? || actual.any? { |t| scalar_abi_class(t) != scalar_abi_class(ty) }
      raise BorrowRefused, 'value call argument ABI class disagrees with its contract'
    end
  end

  # A variadic tail argument (after the named ones). The IR gives it no parameter type, so the type comes from the
  # operand: a constant's, a register's (let ...) type, or a symbol's address, which is a pointer. A pointer must
  # name only external memory. printf reads through a %s pointer and writes through a %n one, so a pointer into local
  # storage, or of unknown provenance, is refused. A local's address never reaches external memory (a store there
  # is refused), so external pointers name no local. A scalar must carry no provenance, as a value contract requires:
  # a pointer-to-integer cast is refused, so no integer holds a local address in checked code.
  def check_tail_argument(arg, state)
    if arg.is_a?(IRSym) || bh(arg) == 'null'
      pointer = true
    else
      ty = if bh(arg) == 'const' && arg.length == 3 then arg[1]
           elsif arg.is_a?(String) && arg.start_with?('%')
             types = @register_types[arg] || []
             raise BorrowRefused, 'variadic argument of unknown type' unless types.length == 1
             types[0]
           else
             raise BorrowRefused, 'variadic argument form'
           end
      pointer = bh(ty) == 'ptr'
    end
    origins = value(arg, state)
    if pointer
      raise BorrowRefused, 'variadic pointer argument may name local storage' unless origins.all? { |p| p == 'external' }
      access('external', state, true) unless origins.empty?
    else
      raise BorrowRefused, 'variadic argument has no scalar ABI class' unless scalar_abi_class(ty)
      raise BorrowRefused, 'variadic scalar argument carries pointer provenance' unless origins.empty?
    end
  end

  # Pointer values as a load gives them: INIT_POINTER is unknown, an access through it is refused.
  def pointer_loaded(values)
    values.include?(INIT_POINTER) ? values.map { |p| p == INIT_POINTER ? 'unknown' : p }.uniq.sort : values
  end

  # Pointer values as a transfer takes them (stored into argument or external memory, copied): INIT_POINTER is external.
  def pointer_transfer(values)
    values.include?(INIT_POINTER) ? values.map { |p| p == INIT_POINTER ? 'external' : p }.uniq.sort : values
  end

  # The byte offsets of the pointers of a value of TY (a struct, at any depth, or a pointer), none for any other type.
  def initialized_pointers(ty)
    return [] unless ty.is_a?(Array)
    @layouts.field_type(ty, [])[:pointers]
  rescue BorrowRefused, BadIR
    []
  end

  # weak: the argument may name this place or another one, so the place may also keep its old bytes.
  def apply_call_output(root, off, width, ty, state, initialize, weak = false)
    required = semantic_bytes(root, off, ty)
    drop_str_windows(root, off, width, state)
    forget_pointer_values(root, off, width, state)
    # An init argument's pointers are those the callee stored. A summary that stores no address of an argument (a
    # contract-escape otherwise) other than an into effect's source (set by the caller after this) leaves only pointers
    # to memory no local reaches, as does a declared one, whose noescape the module trusts. The pointer is INIT_POINTER:
    # a transfer (an into effect's loaded source, a copy into the caller's buffer) takes it as external memory, but a
    # load gives it as unknown, since the callee may have left null or a singular value, which no access may use.
    initialized_pointers(ty).each { |o| state[pointer_key(root, off + o, 8)] = [INIT_POINTER] if o >= 0 && o + 8 <= width } if initialize
    # An opaque record (a library class with a virtual base) has no padding: every byte of its object is meaningful and
    # the callee's mutation of a base of it leaves the others as they were, so none becomes uninitialized.
    required = nil if initialize && opaque_root?(root)
    call_output_bytes(root, off, width, state, 'initialized', weak, required, false) if initialize
    # A typed mutation/construction does not promise to preserve or define
    # padding, even when the caller had initialized those bytes earlier.
    call_output_bytes(root, off, width, state, 'uninitialized', weak, required, true) if required && !opaque_root?(root)
    # Which member of a union the callee set (or a writing one left) is not known, so with --lenient-init each of its bytes may be set.
    return unless lenient_init?(root) && (desc = @layouts.lookup(ty))
    change_bytes(root, off, width, state, 'maybe-set', desc[:unions]) { |old| old == STORAGE_STATUS['uninitialized'] ? MAYBE_SET : old } unless desc[:unions].empty?
  end

  # Gives the bytes OFFS (all if nil; the others with REST) that a callee may write the state TO.
  def call_output_bytes(root, off, width, state, to, weak, offs, rest)
    change_bytes(root, off, width, state, "call-#{to}-#{weak}", offs, rest) do |old|
      weak ? old.flat_map { |v| v == 'dead' ? [v] : [v, to] }.uniq.sort : status_set(old, to)
    end
  end

  # A C++ object is in EDG's region table while it is live, and the unwind runs its destructor: only the other
  # obligations would need a cleanup contract.
  def refuse_live_drops(state)
    live = @drops.keys.select { |id| !@drops[id][:object] && (state[drop_key(id)] || []).include?('live') }
    raise BorrowRefused, 'throwing calls with live drop obligations require cleanup contracts' unless live.empty?
  end

  # EDG's exception runtime (lib_src/throw.c), whose protocol the checker knows by name, like its globals:
  #   _setjmp(buf)                 the try block's first return (0); the handler is entered by exceptional edges
  #   __throw(), __rethrow()       throw points that do not return
  #   __throw_setup*(ti, size, f)  the exception object: provenance eh, storage of the runtime
  #   __exception_caught()         bookkeeping
  #   __destroy_exception_object() ends the caught object: pointers to it become dangling
  # Returns nil for any other callee.
  def eh_runtime_call(x, state)
    name = x[2].name
    args = x.drop(3)
    case name
    when '_setjmp'
      raise BadIR, '_setjmp form' unless args.length == 1
      v = value(args[0], state)
      raise BorrowRefused, '_setjmp requires a local frame buffer' unless v.length == 1 && address(v[0])
      []
    when '__exception_caught'
      raise BadIR, "#{name} form" unless args.empty?
      []
    when '__destroy_exception_object'
      raise BadIR, "#{name} form" unless args.empty?
      invalidate_pointers(state, ['eh'], 'ended:exception object')
      []
    when '__throw', '__rethrow'
      raise BadIR, "#{name} form" unless args.empty?
      refuse_live_drops(state)
      @throws = true
      []
    when '__throw_setup', '__throw_setup_dtor', '__throw_setup_ptr'
      args.each do |a|
        v = value(a, state)
        raise BorrowRefused, 'exception setup with a local address' if v.any? { |p| p != 'external' }
      end
      ['eh']
    # the Itanium C++ ABI's calls (exception tables, docs/notes/pathb-zero-cost-eh.md): the same protocol
    when '__cxa_allocate_exception'
      raise BadIR, "#{name} form" unless args.length == 1
      ['eh']
    when '__cxa_throw'
      raise BadIR, "#{name} form" unless args.length == 3
      obj = value(args[0], state)
      raise BorrowRefused, 'throw of an object that is not the exception object' unless obj == ['eh']
      args.drop(1).each do |a|
        raise BorrowRefused, 'exception setup with a local address' if value(a, state).any? { |p| p != 'external' }
      end
      refuse_live_drops(state)
      @throws = true
      []
    when '__cxa_rethrow'
      raise BadIR, "#{name} form" unless args.empty?
      refuse_live_drops(state)
      @throws = true
      []
    when '__cxa_begin_catch'
      raise BadIR, "#{name} form" unless args.length == 1
      # A handler inside a handler catches another object, and its end is not the outer one's: what points into the outer object is
      # no longer followed.
      invalidate_pointers(state, ['eh'], 'external')
      # (of a thrown pointer the call returns the pointer, which is no local's address: see the store into 'eh')
      [@eh_pointer_catch && @eh_pointer_catch[x.object_id] ? 'external' : 'eh']
    when '__cxa_end_catch'
      raise BadIR, "#{name} form" unless args.empty?
      invalidate_pointers(state, ['eh'], 'ended:exception object')
      []
    when '_ZSt9terminatev', '__cxa_call_unexpected'
      []
    end
  end

  # The bytes from OFF to the end of the object or loan a pointer names (ROOT, OWN): every byte a read through it may
  # touch when the read stops at a terminator or count the checker does not know. An empty or past-the-end extent
  # names no byte to read, and is refused.
  def extent_width(root, off, own)
    end_off = own ? @loans[own][3] + @loans[own][4] : @slot_info[root][1]
    width = end_off - off
    raise BorrowRefused, 'string or counted argument at the end of its object' if width <= 0
    width
  end

  # True when a pointer to byte OFF of ROOT may reach past the object that ROOT is: argument memory without a (span T) contract,
  # which names one scalar, one pointer, or a struct or union of which that byte is no array member's (`(const char *)s` of a
  # `const S *s`, whose caller may have an array of S there). A string or a count that starts in an array member ends in it.
  def lone_region?(root, off)
    return false if @regions.empty?
    r = @regions.values.find { |q| q[:name] == root }
    return false unless r && !r[:span]
    t = unconst(r[:type])
    return true unless t.is_a?(Array) && %w[struct array union].include?(bh(t))
    bh(t) != 'array' && !@layouts.array_member_at?(t, off)
  end

  # (held K OFF span): the callee reads any element from the member's pointer to the end of the object it points into, so the
  # caller checks that whole rest, as it does for a (span T) argument: every byte of it initialized, else the call is refused (the
  # callee may stop before one that is not). In this function's own argument memory the rest is known only for a (span T) argument,
  # whose caller checked it; for any other argument the refusal names it, and inference tries (span T) for it.
  def held_span_width(root, off, own, state)
    width = extent_width(root, off, own)
    r = @regions.empty? ? nil : @regions.values.find { |q| q[:name] == root }
    if r
      unless r[:span]
        note_span_region(root)
        raise BorrowRefused, 'string or counted argument of unknown extent'
      end
      return width
    end
    return width if state[byte_key(root, off)] == ['dead'] # (ended storage: the access reports it)
    (0...width).each do |k|
      raise BorrowRefused, 'string or counted argument may read bytes not known to be initialized' unless state[byte_key(root, off + k)] == ['initialized']
    end
    width
  end

  # The element count of a constant count argument, or nil for any other operand.
  def constant_count(x)
    return nil unless bh(x) == 'const' && x.length == 3 && x[2].is_a?(String) && !x[2].empty?
    return nil unless x[2].bytes.all? { |c| c >= 48 && c <= 57 }
    x[2].to_i
  end

  # A call whose contract has a success condition ((success zero), (success arg K)): its init effects hold only when
  # it succeeded. The bytes they initialized are put back as they were before the call (the failure state), and the
  # initialized ones kept aside (@success_pending), for the register that takes the result (success_record).
  def apply_call(x, state, returned_id = nil)
    result = apply_call_summary(x, state, returned_id)
    @elem_new = nil
    result
  end

  def apply_call_summary(x, state, returned_id = nil)
    summary = x.length >= 3 && x[2].is_a?(IRSym) && x[2].sig == '&' && @call_effects.lookup(x[2].name)
    return apply_call_effects(x, state, returned_id) unless summary && summary[:success]
    before = state.dup
    result = apply_call_effects(x, state, returned_id)
    pending = {}
    state.keys_of('byte').each do |k|
      next unless state[k] == ['initialized'] && before[k] != ['initialized']
      pending[k] = state[k]
      before.key?(k) ? state[k] = before[k] : state.delete(k)
      # (whether it succeeded may be tested in ways that are not followed: `p && !stat(p, &a) && !stat(q, &b)`)
      state[k] = %w[initialized uninitialized] if state[k] == ['uninitialized'] && @layouts.lenient_init && !@layouts.rust
    end
    @success_pending = pending
    result
  end

  # The loans the by-value iterators of a call hold (the ids of their owned pointers).
  def callable_range_loans(summary, resolved, state)
    ids = {}
    summary[:args].each_index do |i|
      next unless summary[:args][i][0] == 'byval'
      resolved[i][2].each do |pl|
        prefix = 'pointer:' + @slot_info[pl[1]][0].to_s + ':'
        state.each_in(prefix) do |key, values|
          parts = key.split(':')
          next unless overlaps(pl[2], pl[3], parts[2].to_i, parts[3].to_i)
          values.each do |p|
            id = owned_loan(base_origin(p))
            ids[id] = true if id
          end
        end
      end
    end
    ids
  end

  # A library algorithm called with a closure walks the elements its iterators name (the memory the container owns), which the closure's
  # writes may invalidate when it writes the container itself. The iterators of a local container hold a loan of their own, which the
  # closure's write conflicts with; those of an argument's object borrow the argument's loan, which the write goes through, so the
  # conflict is reported here.
  def check_callable_ranges(summary, resolved, held_resolved, state)
    written = {}
    held_resolved.each { |mode, _ty, places| places.each { |pl| written[pl[1]] = true } if mode == 'write' }
    summary[:args].each_index do |i|
      next unless summary[:args][i][0] == 'byval'
      resolved[i][2].each do |pl|
        prefix = 'pointer:' + @slot_info[pl[1]][0].to_s + ':'
        state.each_in(prefix) do |key, values|
          parts = key.split(':')
          next unless overlaps(pl[2], pl[3], parts[2].to_i, parts[3].to_i)
          values.each do |p|
            id = owned_loan(base_origin(p))
            next unless id && @loans[id] && @loans[id][0]
            # The call reads the memory the iterators name, so the object that owns it is reached: an argument's summary says read,
            # not addr, and a caller that passes the same object as another argument is refused.
            @touched[@loans[id][0]] = true
            raise BorrowRefused, 'a closure writes the container that the algorithm walks' if written[@loans[id][0]]
          end
        end
      end
    end
  end

  # Whether a call argument that is a local value (an iterator's copy) holds a pointer into memory the caller owns, other than the
  # memory an argument owns: an argument's object, external memory or a pointer of unknown provenance. A closure that writes memory
  # the caller owns may write what such a pointer reaches, which the caller's check of places cannot see.
  def reaches_caller_memory?(r, state)
    r[2].each do |pl|
      prefix = 'pointer:' + @slot_info[pl[1]][0].to_s + ':'
      state.each_in(prefix) do |key, values|
        parts = key.split(':')
        next unless overlaps(pl[2], pl[3], parts[2].to_i, parts[3].to_i)
        next if values.any? { |p| owned_loan(base_origin(p)) } # an iterator into memory a local owns: it holds a loan of its own
        values.each do |p|
          return true if p == 'external' || p == 'unknown' || p == INIT_POINTER
          b = base_origin(p)
          next if owned_loan(b)
          if !b.start_with?('ended:') && !b.start_with?('expired:') && !ranged?(p)
            a = address(p)
            return true if a && region?(a[0])
          end
        end
      end
    end
    false
  end

  # ---- Loan-carrying std::function objects (docs/notes/pathb-borrowck.md, "Loan-carrying closures").
  # A std::function built from a closure that holds references (`[&]`, `[&x]`) keeps a copy of it, so it holds the addresses of the
  # places those refer to. The checker names them in the object's pointer state, at byte 0 (the places the closure's call operators
  # only read) and byte 8 (those they write) of the object: a model, not the library's layout (the bytes are the library's). Calls of
  # the object (`calls`) read and write those places as the closure would; copies (`carry`) take them. The places belong to this
  # frame, so the object must stay in it: any call but the library's std::function members that receives one is refused (lcf_before_call),
  # and a copy into memory the checker does not track is.
  LCF_OFFSETS = [[0, 'read'], [8, 'write']].freeze

  # The byte offsets of the std::function objects a value of TY holds (itself included).
  def lcf_function_offsets(ty)
    return [] unless ty.is_a?(Array) && (bh(ty) == 'struct' || bh(ty) == 'array')
    @lcf_offsets ||= {}
    k = lcf_type_key(ty)
    return @lcf_offsets[k] if @lcf_offsets.key?(k)
    offs = []
    begin
      @layouts.field_type(ty, [])[:objects].each do |o, kk|
        offs << o if kk.is_a?(Array) && kk[1].to_s.start_with?('_ZSt8functionI')
      end
    rescue BorrowRefused, BadIR
      offs = []
    end
    @lcf_offsets[k] = offs
  end

  # A string naming the struct or array type TY (the cache key of lcf_function_offsets).
  def lcf_type_key(ty)
    return ty.to_s unless ty.is_a?(Array)
    return 's:' + ty[1].to_s if bh(ty) == 'struct'
    return 'a:' + ty[1].to_s + ':' + lcf_type_key(ty[2]) if bh(ty) == 'array'
    'x'
  end

  # Whether a std::function in [OFF, OFF + WIDTH) of ROOT holds addresses of this frame (model pointers other than external ones).
  def lcf_carrier?(root, off, width, ty, state)
    lcf_function_offsets(ty).each do |o|
      next if off + o + 16 > off + width
      LCF_OFFSETS.each do |mo, _mode|
        vals = state[pointer_key(root, off + o + mo, 8)]
        next unless vals
        return true if vals.any? { |v| v != 'external' && v != INIT_POINTER && v != 'unknown' }
      end
    end
    false
  end

  # Whether the variable a reference names holds a std::function that holds addresses of this frame, other than the object SELF
  # ([root, off]: a std::function that captures itself by reference reads its own object, which its own `calls` effect covers).
  # A call of a closure that reaches such an object runs a closure of its own, whose reads and writes the call would have to add.
  def lcf_reaches_carrier?(place, self_place, state)
    root = place[0]
    ty = @slot_info[root][2]
    return false if lcf_function_offsets(ty).empty?
    return false if self_place && self_place[0] == root && self_place[1] == place[1] && ty.is_a?(Array) && bh(ty) == 'struct' && ty[1].to_s.start_with?('_ZSt8functionI')
    lcf_carrier?(root, 0, @slot_info[root][1], ty, state)
  end

  # Before a call: no std::function that holds addresses of this frame reaches a callee but the library's std::function members (a
  # callee could keep it), as an argument or through a reference member of one; the calls of such an object read and write what its
  # closure does.
  def lcf_before_call(name, summary, resolved, held_resolved, state)
    return unless @lcf_created || !(summary[:calls] || []).empty? || !(summary[:carry] || []).empty?
    exempt = (summary[:calls] || []) + (summary[:carry] || []).flatten
    exempt << 0 if name.start_with?('_ZNSt8functionI') || name.start_with?('_ZNKSt8functionI') || name.start_with?('_ZNSt14_Function_base')
    summary[:args].each_index do |i|
      next if exempt.include?(i)
      mode, ty, places = resolved[i]
      next if %w[value addr external].include?(mode)
      places.each do |pl|
        raise BorrowRefused, 'a std::function that holds references of this frame reaches a call that may keep it' if lcf_carrier?(pl[1], pl[2], pl[3], ty, state)
      end
    end
    held_resolved.each do |mode, ty, places|
      places.each do |pl|
        raise BorrowRefused, 'a closure refers to a std::function that holds references of this frame' if lcf_carrier?(pl[1], pl[2], pl[3], ty, state)
      end
    end
    # The places a copy's source holds, taken before the call's effects (a move writes its source).
    @lcf_carry = (summary[:carry] || []).map do |_d, c|
      src = resolved[c]
      LCF_OFFSETS.map do |mo, _mode|
        src[4] ? [] : src[2].flat_map { |s| state[pointer_key(s[1], s[2] + mo, 8)] || [] }.reject { |v| v == 'external' || v == INIT_POINTER || v == 'unknown' }.uniq.sort
      end
    end
    (summary[:calls] || []).each do |k|
      arg = resolved[k]
      next if arg[4] # memory the checker does not track holds no model pointers: a parameter's object, a heap object
      arg[2].each do |src|
        root, off = src[1], src[2]
        LCF_OFFSETS.each do |mo, mode|
          (state[pointer_key(root, off + mo, 8)] || []).each do |p|
            if p == 'external'
              access(p, state, mode == 'read') # external memory: an open summary
              next
            end
            next if p == INIT_POINTER || p == 'unknown'
            b = base_origin(p)
            if b.start_with?('ended:') || b.start_with?('expired:') || owned_loan(b)
              access(p, state, mode == 'read')
              next
            end
            raise BorrowRefused, 'a std::function holds a reference that names no place' if b == 'eh' || ranged?(p)
            place = address(p)
            raise BorrowRefused, 'a std::function holds a reference of unknown provenance' unless place && @slot_info[place[0]]
            raise BorrowRefused, 'a std::function holds a reference to another std::function that holds references of this frame' if lcf_reaches_carrier?(place, [root, off], state)
            # A call that writes a std::function (the object itself, or one reachable from it) may replace the closure that is running:
            # its captured places would then be destroyed while the call still uses them.
            raise BorrowRefused, 'a std::function is written by a closure that is called through a std::function' if mode == 'write' && !lcf_function_offsets(@slot_info[place[0]][2]).empty?
            width = @slot_info[place[0]][1] - place[1]
            check_range(place[0], place[1], width)
            # The closure reads or writes what the member refers to; a conflicting argument, a live loan, an ended place are reported.
            resolved.each_with_index do |r, j|
              next if j == k || j >= summary[:args].length || %w[addr value].include?(r[0])
              next if mode == 'read' && READ_MODES.include?(r[0])
              r[2].each do |pl|
                raise BorrowRefused, 'overlapping mutating call arguments require an aliasing contract' if pl[1] == place[0] && overlaps(pl[2], pl[3], place[1], width)
              end
            end
            # The variable the pointer names (its whole object: what a closure captures), read as its type requires.
            whole = place[1] == 0 && width == @slot_info[place[0]][1]
            @bytes_unchecked = !whole
            access(p, state, true, mode == 'write' ? 'exclusive' : nil, width, whole ? @slot_info[place[0]][2] : nil)
            @bytes_unchecked = false
            # A write through a pointer that a shared loan gave (an argument the summary grants only a read of) is reported.
            diagnostic('write-through-shared-loan', place[2]) if mode == 'write' && place[2] && @loans[place[2]][1] == 'shared'
            record_memory_loan_values(place[0], place[1], width, state)
            forget_pointer_values(place[0], place[1], width, state) if mode == 'write'
          end
        end
      end
    end
  end

  # After a call: the std::function the call built from a closure holds its reference members' places (`lcf`), and a copy of one holds
  # those of its source (`carry`); an object a plain callable was built from or assigned holds none.
  def lcf_after_call(summary, resolved, state, x)
    if (l = summary[:lcf])
      dest = resolved[l[:dest]]
      clos = resolved[l[:closure]]
      # `return [&k] { ... };` as a std::function: the caller gets references to what ends here
      if @assume && dest[4] && !clos[4] && clos[2].length == 1 && last_before_return?(x)
        src = clos[2][0]
        (l[:read] + l[:write]).each do |o|
          ended = returned_locals(held_values(src[1], src[2] + o, state) || [])
          return diagnostic('return-local-address', ended[0]) if ended
        end
      end
      raise BorrowRefused, 'a std::function built from a closure that holds references needs one known local place' if dest[4] || dest[2].length != 1 || ranged?(dest[2][0][0]) || region?(dest[2][0][1]) || clos[4] || clos[2].empty?
      groups = [l[:read], l[:write]].map do |offs|
        offs.flat_map do |o|
          clos[2].flat_map do |src|
            values = held_values(src[1], src[2] + o, state)
            raise BorrowRefused, 'reference member of unknown pointer provenance' if values.nil? || values.empty? || values.include?('unknown')
            values.each do |p|
              b = base_origin(p)
              if b.start_with?('ended:') || b.start_with?('expired:')
                access(p, state, true)
              elsif !owned_loan(b) && p != 'external' && !ranged?(p) && (pl = address(p)) && @slot_info[pl[0]]
                raise BorrowRefused, 'a closure refers to a std::function that holds references of this frame' if lcf_reaches_carrier?(pl, [dest[2][0][1], dest[2][0][2]], state)
              end
            end
            values
          end
        end.uniq.sort
      end
      root, off = dest[2][0][1], dest[2][0][2]
      LCF_OFFSETS.each_with_index do |(mo, _mode), n|
        if groups[n].empty?
          state[pointer_key(root, off + mo, 8)] = [INIT_POINTER]
        else
          @lcf_created = true
          state[pointer_key(root, off + mo, 8)] = groups[n]
        end
      end
    end
    (summary[:carry] || []).each_with_index do |(d, _c), n|
      dest = resolved[d]
      groups = @lcf_carry[n]
      if dest[4] || dest[2].length != 1 || region?(dest[2][0][1])
        raise BorrowRefused, 'a std::function that holds references of this frame is copied where the checker cannot follow it' unless groups.all? { |g| g.empty? }
        next
      end
      root, off = dest[2][0][1], dest[2][0][2]
      LCF_OFFSETS.each_with_index do |(mo, _mode), n|
        if groups[n].empty?
          state[pointer_key(root, off + mo, 8)] = [INIT_POINTER]
        else
          @lcf_created = true
          state[pointer_key(root, off + mo, 8)] = groups[n]
        end
      end
    end
  end

  # A std::function member called in a frame that holds a closure over this. The callable of a std::function that is a member, a parameter, a global or a
  # result may have been set in another unit (an invisible handler that deletes the object), so the call is allowed only on a local that this frame
  # filled from a closure or functor of this module (the template constructor), where MayFree knows every handler; a default-constructed local may be
  # destroyed; operator bool reads no callable; copies, moves, assignments and swaps are refused.
  # The slots of this function whose address is used by anything other than the std::function member calls (a memcpy over the object, a store of its address,
  # a call of another function): such a std::function's callable may be anything.
  def stdfn_escaped_slots
    return @stdfn_escaped if @stdfn_escaped
    esc = {}
    regslot = {}
    scan = lambda do |x|
      next unless x.is_a?(Array)
      if bh(x) == 'let' && x.length == 4 && x[1].is_a?(String)
        r = x[3]
        r = r[2] if r.is_a?(Array) && bh(r) == 'bitcast' && r.length == 3
        regslot[x[1]] = r.name if r.is_a?(IRSym) && r.sig == '$'
      end
      x.each { |y| scan.call(y) }
    end
    scan.call(@fn_form)
    mark = lambda do |y, member|
      slot = y.is_a?(IRSym) && y.sig == '$' ? y.name : (y.is_a?(String) ? regslot[y] : nil)
      esc[slot] = true if slot && !member
      slot
    end
    walk = lambda do |x|
      if x.is_a?(Array)
        h = bh(x)
        next if %w[decl scope-end drop-live drop-state drop-vacant drop-maybe variant-is drop-obligation rref-arg].include?(h)
        next if h == 'let' && x.length == 4 && x[1].is_a?(String) && regslot.key?(x[1])
        if h == 'call' && x.length >= 3 && x[2].is_a?(IRSym)
          member = x[2].name =~ /\A_ZNK?St8functionI/ ? true : false
          x.drop(3).each { |arg| walk.call(arg) unless mark.call(arg, member) }
          next
        end
        x.each { |y| walk.call(y) }
      elsif x.is_a?(IRSym)
        esc[x.name] = true if x.sig == '$'
      elsif x.is_a?(String)
        esc[regslot[x]] = true if regslot[x]
      end
    end
    @fn_form.drop(4).each { |y| walk.call(y) }
    @stdfn_escaped = esc
  end

  def stdfn_frame_guard(name, args, summary, resolved)
    refuse = lambda { raise BorrowRefused, 'a function that holds a closure over this (or a std::function) calls a std::function that may hold an unknown callable' }
    obj = nil
    summary[:args].each_index do |i|
      ty = resolved[i][1]
      obj ||= resolved[i] if i == 0 && ty.is_a?(Array) && bh(ty) == 'struct' && ty[1].to_s.start_with?('_ZSt8functionI')
    end
    refuse.call unless obj
    local = !obj[4] && obj[2].length == 1 && !region?(obj[2][0][1]) && !stdfn_escaped_slots[obj[2][0][1]]
    root = local ? obj[2][0][1] : nil
    @stdfn_known ||= {}
    if name =~ /\A_ZNSt8functionI.*EC[12]I/
      raise BorrowRefused, 'a function that holds a closure over this (or a std::function) makes a std::function of a callable the checker cannot see' if MayFree.call?(name, args) || !MayFree.stdfn_local_storage?(name)
      refuse.call unless local
      @stdfn_known[root] = true
    elsif name =~ /\A_ZNSt8functionI.*EC[12]Ev\z/
      refuse.call unless local
    elsif name =~ /\A_ZNKSt8functionI.*EcvbEv\z/
      nil
    elsif name =~ /\A_ZNKSt8functionI.*EclE/
      refuse.call unless local && @stdfn_known[root] && !MayFree.pseudo_may?('<stdfn-call>') && MayFree.stdfn_sig_plain?(name)
    elsif name =~ /\A_ZNSt8functionI.*ED[012]Ev\z/
      refuse.call unless local
      refuse.call if @stdfn_known[root] && MayFree.pseudo_may?('<stdfn-drop>')
    else
      refuse.call
    end
  end

  # Whether this function makes a closure over this (a local or temporary of a closure type with the captured this, which a std::function
  # made of it holds a copy of; a by-value parameter is the function's own copy). The region of a pointer argument of such a type (`*%N`
  # under a summary: the closure of a call operator, which is its `this`) is not one: that closure is a local of the frame that made it,
  # which is guarded for as long as the closure lives and judges this function by the call graph (MayFree) at every call that can reach
  # it. In the operator's own body the object is what `this` is to a member function. (The check of the body without a summary has no
  # such region and never took the operator for such a frame; only the search for its summary did.)
  def this_closure_frame?
    return @this_closure_frame unless @this_closure_frame.nil?
    copies = @byval.values
    @this_closure_frame = @slot_info.any? { |name, si| (!name.start_with?('*') || copies.include?(name)) && !@layouts.this_offsets(si[2]).empty? }
  end

  # A constructor or destructor by its Itanium name (C1E, C2E, C3E, D0Ev, D1Ev, D2Ev): a name that has one of them as part
  # of an identifier matches too, which only refuses more.
  def constructor_name?(name)
    %w[C1E C2E C3E].any? { |t| name.include?(t) }
  end

  def member_special_call?(name)
    %w[C1E C2E C3E D0Ev D1Ev D2Ev].any? { |t| name.include?(t) }
  end

  def atomic_result?(ty, declared)
    size = ty.is_a?(String) && BorrowLayouts::PRIMITIVES[ty]
    ty == 'void' || (size && size == BorrowLayouts::PRIMITIVES[declared])
  end

  # In a body that is checked against a summary (--assume-calls): whether the call X, of a callee without a contract, can reach no
  # local and no argument: all that it is given is numbers and external memory. What it does then changes nothing that is known here,
  # as in assume_statement. An object passed by value counts by the pointers it holds. A buffer for the result (sret) is not given to
  # the callee: the form is for a class that may be copied as bytes, and the callee returns it in registers or in its own buffer, which
  # the caller copies (docs/notes/pathb-hosted.md, "Aggregates by value"). A body without a summary is checked with such a call too.
  def apart_call?(x, state)
    return false unless @layouts.apart_calls && !@deep_borrows && bh(x) == 'call' && x.length >= 3 && !this_closure_frame?
    result = x.any? { |a| bh(a) == 'sret' }
    return false unless @summary || (@assume && result && state.keys_of('leak').empty?)
    return false if result && !(bh(x[3]) == 'sret' && x[1] == 'void' && x[3].length == 3 && apart_result?(x[3], state))
    [x[2], *x.drop(result ? 4 : 3)].all? do |a|
      next true if bh(a) == 'variadic'
      next apart_copy?(a, state) if bh(a) == 'byval'
      next false if bh(a) == 'sret'
      apart_value?(a, state)
    end
  end

  def apart_value?(a, state)
    return a.sig != '$' if a.is_a?(IRSym)
    return a.all? { |y| apart_value?(y, state) } if a.is_a?(Array)
    return true if a.is_a?(IRStr) || !a.is_a?(String) || !a.start_with?('%')
    values = state['value:' + a]
    !values.nil? && values.all? { |v| v == 'external' }
  end

  # The object at a by-value argument (byval T PLACE): each pointer that T may hold is external memory there.
  def apart_copy?(a, state)
    return false unless a.length == 3 && @layouts.lookup(a[1]) && @layouts.held_offsets(a[1]).empty?
    offs = @layouts.loaded_pointers(a[1]).keys
    return false unless (@layouts.field_type(a[1], [])[:pointers] - offs).empty?
    value(a[2], state).all? do |v|
      next true if v == 'external'
      next false if ranged?(v) || !(place = address(v))
      offs.all? { |o| (held = state[pointer_key(place[0], place[1] + o, 8)]) && pointer_transfer(held).all? { |q| q == 'external' } }
    end
  end

  # The buffer (sret T PLACE) of such a call: one place, or external memory.
  def apart_result?(a, state)
    return false unless @layouts.lookup(a[1]) && @layouts.held_offsets(a[1]).empty?
    values = value(a[2], state)
    return true if external_only?(values)
    values.length == 1 && !ranged?(values[0]) && !address(values[0]).nil? && (@layouts.field_type(a[1], [])[:pointers] - @layouts.loaded_pointers(a[1]).keys).empty?
  end

  # The callee's result is copied into it: every pointer in it is external memory, as a pointer result is.
  def apply_apart_result(a, state)
    to = value(a[2], state)[0]
    return if to == 'external'
    root, off, = address(to)
    width = type_width(a[1])
    check_range(root, off, width)
    access(to, state, false, nil, width, a[1])
    track_drop_write(root, off, width, state)
    apply_call_output(root, off, width, a[1], state, true)
    @layouts.loaded_pointers(a[1]).each_key { |o| state[pointer_key(root, off + o, 8)] = ['external'] }
  end

  # The effects of such a call: those of an open summary that may throw, whose pointer result is external memory.
  def apply_apart_call(x, state)
    x.drop(3).each { |a| access_copied(a, state) if bh(a) == 'byval' }
    access('external', state, false)
    name = direct_callee(x)
    if name.nil? || !name.start_with?('_') || name.start_with?('_Z', VIRTUAL_PREFIX)
      refuse_live_drops(state)
      @throws = true
    end
    apply_apart_result(x[3], state) if bh(x[3]) == 'sret'
    bh(x[1]) == 'ptr' ? ['external'] : []
  end

  MAX_ELEMENTS = 64

  # The function that an argument of the array helpers names: the symbol itself, or a register that is its address under a cast.
  def element_function(c)
    d = c.is_a?(String) ? @register_defs[c] : nil
    c = d[0][3] if d && d.length == 1 && d[0].length == 4
    c = c[2] if bh(c) == 'bitcast' && c.length == 3
    c.is_a?(IRSym) && c.sig == '&' ? c : nil
  end

  # The constructor that __cxa_vec_ctor(PLACE, N, SIZE, CTOR, DTOR) runs for each of N elements, where both are known and N is small;
  # else nil. The constructor does not throw, so the helper never runs DTOR (it destroys the elements made so far when a constructor
  # throws, and nothing else): DTOR is null, or a function whose calls __cxa_vec_dtor makes at the array's end (element_destructor).
  def element_constructor(x)
    return nil unless x.length == 8 && [x[4], x[5]].all? { |c| bh(c) == 'const' && c.length == 3 }
    return nil unless bh(x[7]) == 'null' || element_function(x[7])
    c = element_function(x[6])
    return nil unless c
    made = @call_effects.lookup(c.name)
    return nil unless made && !made[:throws] && made[:result] == 'void' && made[:args].length == 1 && %w[init write].include?(made[:args][0][0])
    n = const_int(x[4])
    size = const_int(x[5])
    n && n > 0 && n <= MAX_ELEMENTS && size == type_width(made[:args][0][1]) ? c : nil
  end

  def construct_elements(x, state)
    ctor = element_constructor(x)
    size = const_int(x[5])
    const_int(x[4]).times { |i| apply_call_effects(['call', 'void', ctor, ['offset', x[3], (i * size).to_s]], state) }
    []
  end

  # The destructor that __cxa_vec_dtor(PLACE, N, SIZE, DTOR) runs for each of N elements, the last first (and __cxa_vec_cleanup, the
  # same on an unwinding path), where both are known and N is small; else nil. The destructor has a summary of one argument, the
  # element, and does not throw (the helper would destroy the remaining elements and throw again, or terminate): the call is that
  # many calls of it, each checked as a destructor call the program wrote would be.
  def element_destructor(x)
    return nil unless x.length == 7 && [x[4], x[5]].all? { |c| bh(c) == 'const' && c.length == 3 }
    c = element_function(x[6])
    return nil unless c
    made = @call_effects.lookup(c.name)
    return nil unless made && !made[:throws] && made[:result] == 'void' && made[:args].length == 1 && %w[addr read write init].include?(made[:args][0][0])
    n = const_int(x[4])
    size = const_int(x[5])
    n && n > 0 && n <= MAX_ELEMENTS && size == type_width(made[:args][0][1]) ? c : nil
  end

  def destroy_elements(x, state)
    dtor = element_destructor(x)
    size = const_int(x[5])
    n = const_int(x[4])
    n.times { |i| apply_call_effects(['call', 'void', dtor, ['offset', x[3], ((n - 1 - i) * size).to_s]], state) }
    []
  end

  def access_copied(a, state)
    value(a[2], state).each { |v| access(v, state, true, nil, type_width(a[1]), a[1]) }
  end

  def apply_call_effects(x, state, returned_id = nil)
    unless x.length >= 3 && x[2].is_a?(IRSym) && x[2].sig == '&'
      return apply_apart_call(x, state) if apart_call?(x, state)
      raise BorrowRefused, 'contracted calls require direct function symbols'
    end
    # The exception runtime runs the destructor of the exception object (in __cxa_end_catch), which may be program code that frees the object: a
    # frame that makes a closure over this neither throws nor catches (a callee's exception unwinding through it is not a path that uses the closure).
    if this_closure_frame? && MayFree::EH_NAMES[x[2].name]
      raise BorrowRefused, 'a function that holds a closure over this (or a std::function) throws or catches an exception'
    end
    eh = eh_runtime_call(x, state)
    return eh if eh
    named_values([x[4]], state).each { |v| remake(v[6..-1], state) if v.start_with?('local:') && @slot_info[v[6..-1]] } if x[2].name == '_ZnwmPv'
    summary = @call_effects.lookup(x[2].name)
    unless summary
      return construct_elements(x, state) if x[2].name == '__cxa_vec_ctor' && element_constructor(x)
      return destroy_elements(x, state) if %w[__cxa_vec_dtor __cxa_vec_cleanup].include?(x[2].name) && element_destructor(x)
      return apply_apart_call(x, state) if apart_call?(x, state)
      @no_contract = x[2].name
      raise BorrowRefused, 'calls require lifetime/effect contracts'
    end
    if summary[:throws] && x[2].name != @name
      # Unwinding out of this function is not a path: the runtime runs the destructors of its frames (the same
      # destructors the normal path checks at scope end), and every local dies with it. An enclosing try block of
      # this function gets an exceptional edge instead (sequence). Obligations that only a destructor frame would
      # discharge are refused.
      refuse_live_drops(state)
      @throws = true
    end
    # An unknown result names no memory, so only its pointer class must agree: C++ declares strchr's result as char* or
    # const char* by overload, and the C function has one contract.
    # GCC's __atomic builtins take and give an integer of the size in their name, of the sign that the program has, or drop the result.
    unless same_type?(x[1], summary[:result]) || (summary[:unknown] && bh(x[1]) == 'ptr') ||
           (x[2].name.start_with?('__atomic_') && summary[:declared] && atomic_result?(x[1], summary[:result])) ||
           (x[1] == 'void' && x[2].name == 'raise') # `__asm__("int $3")`, whose result nothing uses
      raise BadIR, 'call return type disagrees with its effect contract'
    end
    args = x.drop(3)
    # (variadic N) after the callee: N named arguments, then the tail. Only a variadic contract takes it, and it must
    # name as many arguments as the contract (a frontend mismatch is malformed IR, as an arity mismatch is).
    if bh(args[0]) == 'variadic'
      raise BadIR, 'variadic call form' unless args[0].length == 2 && args[0][1].is_a?(String) && !args[0][1].empty? &&
                                              args[0][1].bytes.all? { |c| c >= 48 && c <= 57 }
      raise BadIR, 'call arity disagrees with its effect contract' unless summary[:variadic] && args[0][1].to_i == summary[:args].length
      args = args.drop(1)
    elsif summary[:variadic]
      raise BadIR, 'call arity disagrees with its effect contract'
    end
    raise BadIR, 'call arity disagrees with its effect contract' unless args.length >= summary[:args].length
    raise BadIR, 'call arity disagrees with its effect contract' unless summary[:variadic] || args.length == summary[:args].length
    resolved = []
    # Set when a counted write may reach memory the checker does not track (see the check after the arguments).
    untracked_write = false
    args.each_with_index do |arg, i|
      if i >= summary[:args].length
        check_tail_argument(arg, state)
        next
      end
      mode, ty = summary[:args][i]
      deep = false
      result_slot = false
      if bh(arg) == 'sret'
        # (sret T PLACE): the caller's buffer for an aggregate result, which the callee initializes.
        raise BadIR, 'sret argument form' unless arg.length == 3
        raise BadIR, 'sret argument disagrees with its effect contract' unless mode == 'init' && same_type?(arg[1], ty)
        arg = arg[2]
        result_slot = true
      elsif bh(arg) == 'byval'
        # (byval T PLACE): the callee gets its own copy, a read of the caller's object.
        raise BadIR, 'byval argument form' unless arg.length == 3
        unless %w[byval byval-deep].include?(mode) && same_type?(arg[1], ty)
          raise BadIR, 'by-value call argument disagrees with its effect contract'
        end
        arg = arg[2]
        deep = mode == 'byval-deep' || initializer_list?(ty) # (a list is passed to have its elements read)
        mode = 'read'
      elsif %w[byval byval-deep].include?(mode)
        raise BadIR, 'by-value contract argument passed by address'
      end
      origins = value(arg, state)
      if (SYSTEM_LITERAL[x[2].name] || []).include?(i) && !rodata?(arg)
        raise BorrowRefused, 'a character array argument must be a string literal'
      end
      if summary[:manipulator].include?(i)
        # An iostream manipulator is called with the stream and nothing else (std::endl, std::flush). The library's own
        # are trusted to keep no pointer to the stream; a program's own function, or a pointer loaded from memory, could
        # keep it (a global's value), which a noescape contract cannot state: only a library function's address, named
        # right in the call, is accepted.
        # A function of namespace std that the module only declares (std::ws, an instantiation libstdc++.so holds) is the library's too, when an
        # --effects file gives it a contract.
        library = arg.is_a?(IRSym) && arg.sig == '&' && arg.name.start_with?('_ZSt') && !@call_effects.lookup(arg.name).nil? && @call_effects.lookup(arg.name)[:declared]
        unless arg.is_a?(IRSym) && arg.sig == '&' && (SYSTEM_FUNCTIONS.key?(arg.name) || library)
          raise BorrowRefused, 'manipulator argument must name a library function directly'
        end
        resolved << ['addr', 'void', []]
        next
      end
      if summary[:transient].include?(i)
        # (transient void): sqlite3's destructor argument, SQLITE_TRANSIENT (the pointer constant -1): the library copies
        # the bytes the call reads, so it keeps no pointer. SQLITE_STATIC (null) and a function keep or free the
        # caller's pointer, which a noescape contract cannot state: any other argument is refused.
        unless arg.is_a?(Array) && arg[0] == 'const' && arg.length == 3 && bh(arg[1]) == 'ptr' && arg[2] == '18446744073709551615'
          raise BorrowRefused, 'transient call argument must be the constant SQLITE_TRANSIENT'
        end
        resolved << ['addr', 'void', []]
        next
      end
      if mode == 'value'
        raise BorrowRefused, 'value call argument carries pointer provenance' unless origins.empty?
        check_value_argument(arg, ty)
        resolved << [mode, ty, []]
        next
      end
      if mode == 'external'
        # The callee reads through the pointer, but its extent is not described (a NUL-terminated format string, say).
        # Only external memory qualifies: a local buffer would need its whole extent initialized, which no contract
        # here states. Local and unknown provenance are refused, and external memory is accessed as in the branch below.
        if !origins.empty? && origins.all? { |p| b = base_origin(p); owned_loan(b) || b.start_with?('ended:') || b.start_with?('expired:') }
          # Memory a place owns (a string's heap buffer), which is not the place's own storage: its owner's loan must
          # be live, and must be exclusive when the callee takes the pointer only (operator delete frees the buffer).
          # Its bytes are not tracked, as for any owned memory, so the callee's reads need no initialized bytes here.
          # A pointer whose owner's scope or loan has ended is an error at the call, as for any other argument.
          # That holds for a callee that does not keep the pointer, which a declared contract promises. An inferred external
          # argument is one that the body stores into an external field or passes on to a callee that may: the pointer then
          # outlives the call and nothing ties it to the owner, which frees the memory when it ends or grows. So it is refused
          # (a direct store of such a pointer into an external field is `external-field`).
          # Unless the summary says that the body only passes the pointer on to callees that do not keep it, (passed K KIND): then
          # the owner's loan is checked as those callees need it, exclusive where one of them frees the memory.
          passed = summary[:declared] ? nil : (summary[:passed] || {})[i]
          raise BorrowRefused, OWNED_NOT_EXTERNAL if !summary[:declared] && passed.nil? && origins.any? { |p| owned_loan(base_origin(p)) }
          check_memory_argument_abi(arg)
          origins.each { |p| access(p, state, passed ? passed == 'shared' : ty != 'void') }
          resolved << [mode, ty, [], deep, true]
          next
        end
        if origins == ['eh']
          # The exception object (a thrown std::runtime_error under construction): the runtime's storage, which the
          # checker does not track, and which no local address reaches (a store of one into it is refused).
          resolved << [mode, ty, [], deep, true]
          next
        end
        unless origins == ['external'] || origins.empty? # a null pointer qualifies
          # In a body checked against a summary, an argument region passed here names that argument, so summary
          # inference can make it external in turn (an allocator's deallocate passes its pointer to operator delete).
          region = origins.length == 1 && @regions.values.find { |r| r[:name] == storage(origins[0]) }
          raise BorrowRefused, NOT_EXTERNAL unless @summary && region
          # What the callee does with the pointer, for the (passed K KIND) of this function (SummaryInference#tell_passed): the
          # callees known not to keep one are operator delete and free, which end the memory, a variadic callee, which reads its
          # format, and a function whose inferred summary says so. Any other may keep it (a unique_ptr's constructor does).
          kind = if summary[:declared]
                   HeapUse::FREES[x[2].name] ? 'exclusive' : summary[:variadic] && ty != 'void' ? 'shared' : nil
                 else
                   (summary[:passed] || {})[i]
                 end
          if kind.nil?
            @ext_kept[region[:name]] = true
          elsif kind == 'exclusive' || @ext_passed[region[:name]].nil?
            @ext_passed[region[:name]] = kind
          end
          diagnostic('external-argument', region[:name])
        end
        check_memory_argument_abi(arg)
        # A void pointee has no bytes to read: operator delete takes the pointer only. An inferred external argument is
        # one the callee's body only passes on (an access there is contract-not-closed), so it reads nothing either.
        access('external', state, true) unless ty == 'void' || !summary[:declared] || origins.empty?
        resolved << [mode, ty, [], deep, true]
        next
      end
      if (mode == 'addr' || (mode == 'init' && summary[:optional].include?(i))) && origins.empty?
        # A null pointer (an allocator's unused hint, strtol's absent end pointer): there is no place, and the callee does not access it.
        resolved << [mode, ty, []]
        next
      end
      if bh(arg) == 'null' && !summary[:declared] && %w[read write span].include?(mode)
        # A null constant for an argument that the body, whose summary this is, reads or writes: the check of the body took it as an
        # object that no other argument reaches, which holds for none too. It is no local's address, so it counts as external memory.
        resolved << [mode, ty, [], deep, true, ['external']]
        next
      end
      # A pointer to ended storage or through an ended loan is an error at the call.
      dead = origins.select { |p| b = base_origin(p); b.start_with?('ended:') || b.start_with?('expired:') }
      dead.each { |p| access(p, state, true) }
      origins -= dead
      if origins.empty? && !dead.empty?
        resolved << [mode, ty, []]
        next
      end
      untracked_write ||= COUNTED_WRITES.include?(mode) && origins.any? { |p| %w[external eh].include?(p) || owned_loan(p) }
      if origins.include?('eh')
        # The exception object is the runtime's storage, which the checker does not track (its constructor, say).
        raise BorrowRefused, 'call argument that may be the exception object or a local place' unless origins == ['eh']
        resolved << [mode, ty, []]
        next
      end
      if !origins.empty? && origins.all? { |p| p == 'external' || owned_loan(p) } && mode != 'consume'
        # External memory, as for a load or store through it: the checker tracks none of it, and it is not
        # this frame's storage, so it overlaps no other argument's local place. The contract is noescape, so
        # the callee stores no argument pointer into it. A returned alias into it is external memory.
        check_memory_argument_abi(arg)
        # Memory an owned pointer reaches is not tracked either, but the loan of its owner must allow the access.
        # A read of constant data (a string literal) touches no state the summary would have to describe: it is not
        # an access to external memory for a closed summary (see BORROW_RODATA).
        unless mode == 'addr' || (READ_MODES.include?(mode) && rodata?(arg))
          origins.each { |p| access(p, state, READ_MODES.include?(mode)) }
        end
        resolved << [mode, ty, [], deep, true, origins]
        next
      end
      # A string or counted argument of a local place reads (or writes) as far as its terminator or count goes, which
      # the checker does not know: it may touch any byte the object or loan has from that place on (see extent_width).
      extent = mode == 'cstr' || mode == 'span' || BorrowCallEffects::COUNTED_MODES.include?(mode)
      # The moved pointer of a (span T) argument, or of a (held K OFF span) member, passed on to a callee that only reads (`memcpy(d,
      # p + pos, n)`, `strlen(s + 1)`): it points into the rest of the object that the caller of this function checked as a whole (every
      # byte initialized, the loan live for the call), and the callee's reads stay in that object, as this body's own reads through the
      # view do. So it is read as this body reads it: the span's loan must be live, and no byte is checked again.
      if extent && READ_MODES.include?(mode) && !origins.empty? && origins.all? { |p| ranged?(p) && span_view?(base_origin(p)) }
        check_memory_argument_abi(arg)
        origins.each { |p| access(p, state, true) }
        resolved << [mode, ty, [], deep, true, origins]
        next
      end
      raise BorrowRefused, 'string or counted argument of unknown extent' if extent && origins.any? { |p| ranged?(p) }
      raise BorrowRefused, 'memory call arguments require known local provenance' if origins.empty? || origins.any? { |p| !address(p) }
      # What a pointer member points to is one object of its type: a string or a count that runs on past it (strlen(s) on a `char *s`
      # member) reaches bytes the summary's pointee does not name, and the caller checks only the pointee.
      if extent && !@pheld_regions.empty? && origins.any? { |p| @pheld_regions[address(p)[0]] }
        raise BorrowRefused, 'string or counted argument through a pointer member'
      end
      check_memory_argument_abi(arg)
      # A write argument that may name several places mutates one of them; init and consume need the one place.
      # (In a Rust function an init argument too: each place may then have been written, or not.)
      if !READ_MODES.include?(mode) && mode != 'addr' && origins.length != 1 && (!(mode == 'write' || (mode == 'init' && @deep_borrows)) || origins.any? { |p| ranged?(p) })
        raise BorrowRefused, 'mutating call arguments require one known local place'
      end
      # A counted argument with a constant count reads exactly that many elements; a dynamic one reads a prefix of
      # its extent, as does a string. The extent is then conservative: any byte of it that is not initialized may be
      # the one the callee reads, so the call is refused rather than reported as an error.
      counted = BorrowCallEffects::COUNTED_MODES.include?(mode)
      counts = counted ? summary[:args][i].drop(2).map { |k| constant_count(args[k]) } : []
      count = nil
      if counted && counts.all? { |c| c }
        count = 1
        counts.each { |c| count *= c }
      end
      unknown_extent = mode == 'cstr' || (counted && count.nil?)
      # An argument at a dynamic index of an array (a ranged view) has no offset to check: refused, not a crash.
      raise BorrowRefused, 'memory call arguments at a dynamic index are not supported' if origins.any? { |p| ranged?(p) }
      unknown_extent = mode == 'cstr' || mode == 'span' || (counted && count.nil?)
      places = origins.map do |p|
        root, off, own = address(p)
        # A pointer argument of this function, passed on where the callee reads or writes as far as a terminator or a count goes: the
        # argument's region is the one element that this function's caller checked, and the rest of the object it points into is
        # known only for a (span T) argument, whose caller checked it whole. So the call is refused; for a callee that reads, the
        # refusal names the argument and inference tries (span T) for it (see held_span_width for a member's pointer).
        if unknown_extent && lone_region?(root, off)
          note_span_region(root) if READ_MODES.include?(mode)
          raise BorrowRefused, 'string or counted argument of unknown extent'
        end
        width = if mode == 'cstr' || unknown_extent
                  extent_width(root, off, own)
                elsif counted
                  # (The elements of an array are whole objects, at their size apart: not what a pointer to one reaches.)
                  raise BorrowRefused, 'counted argument of a class whose tail padding is reused' if @layouts.lookup(ty) && @layouts.extent(ty) != @layouts.lookup(ty)[:size]
                  count * type_width(ty, root, off)
                else
                  type_width(ty, root, off)
                end
        check_range(root, off, width)
        semantic_bytes(root, off, ty)
        # A callee writes the whole of its result, padding too (cut_copy): the return slot must be a complete object, not
        # a base whose tail padding holds a member of the derived object.
        if result_slot && (whole = @layouts.lookup(ty)) && whole[:size] > width && !(root == @sret_region && off == 0)
          unless off + whole[:size] <= @slot_info[root][1] && @layouts.cut_object(@slot_info[root][2], off, whole[:size])
            raise BorrowRefused, 'result written into a base whose tail padding is reused'
          end
        end
        # A byte write over an owner's bytes would replace or tear the value the obligation later releases. It is
        # refused, as a store through a dynamic index into one is. A C++ object's bytes take it as they take a store
        # (EDG zeroes a member before its constructor runs); one already destroyed is refused in access.
        if COUNTED_WRITES.include?(mode) && drops_at(root).values.any? { |d| !d[:object] && d[:root] == root && overlaps(off, width, d[:off], d[:width]) }
          raise BorrowRefused, 'counted write into drop-obligated storage'
        end
        # Untyped bytes may hold any pointer: an external field takes external memory only, and a reference member of
        # argument memory is never rebound.
        if COUNTED_WRITES.include?(mode) && (marked_overlap?(root, off, width, true) || (region?(root) && marked_overlap?(root, off, width)))
          raise BorrowRefused, 'counted write over an external field or a reference member'
        end
        # An argument region is the caller's memory: what is copied there outlives this frame, as in external memory.
        untracked_write = true if COUNTED_WRITES.include?(mode) && @regions.values.any? { |r| r[:name] == root }
        # Ended storage is an error at the first byte, which access reports; any other byte the extent may reach
        # must be initialized, else the read may be an unknown-extent read of bytes that are not.
        str_read = false
        if unknown_extent && READ_MODES.include?(mode) && state[byte_key(root, off)] != ['dead']
          # A string that starts where a counted-write-str put one ends within its window, whose bytes need not be
          # initialized: the read is as long as the window at most.
          window = mode == 'cstr' ? string_window(root, off, state) : nil
          if window && window <= width
            width = window
            str_read = true
          else
            (0...width).each do |k|
              raise BorrowRefused, 'string or counted argument may read bytes not known to be initialized' unless state[byte_key(root, off + k)] == ['initialized']
            end
          end
        end
        # Exact: a counted-init of a constant count writes every byte of its width; any other counted write may
        # leave some of them as they were (a weak update). A counted-write-str of a positive constant count to the
        # one local place starts a string window there (last element).
        str_write = mode == 'counted-write-str' && !unknown_extent && count > 0 && origins.length == 1 && !region?(root)
        [p, root, off, width, own, mode == 'counted-init' && !unknown_extent, str_read, str_write]
      end
      resolved << [mode, ty, places, deep]
    end
    # (rend T K) arguments: the end of a range must be provably the end of the range that begins at argument K, so both name one
    # local object (never external memory, memory a place owns, or a parameter: a pointer of unknown extent) and the end is not before
    # the beginning. Anything else is refused (a range over two objects, a reversed one, or one that reads past its object).
    (summary[:rends] || []).each do |i, k|
      b = resolved[k][2]
      e = resolved[i][2]
      unless b.length == 1 && e.length == 1 && b[0][1] == e[0][1] && e[0][2] >= b[0][2] && !region?(b[0][1])
        raise BorrowRefused, 'range end is not tied to its begin'
      end
    end
    # (keep T) arguments: the callee keeps a copy of the pointer an argument holds (a pushed element of pointer type), in
    # memory the checker does not track, where no local address may be (the escape rule). The pointer must therefore be
    # external or null: a pointer to a local, into memory a place owns, or of unknown provenance is refused. A slot
    # of untracked memory (external or owned) holds only such pointers already.
    (summary[:kept] || []).each do |i|
      resolved[i][2].each do |_p, root, off, width|
        prefix = 'pointer:' + @slot_info[root][0].to_s + ':'
        seen = false
        state.each_in(prefix) do |key, values|
          parts = key.split(':')
          next unless overlaps(off, width, parts[2].to_i, parts[3].to_i)
          seen = true
          raise BorrowRefused, 'a pointer kept by a call may hold a local address' if values.any? { |v| v != 'external' }
        end
        raise BorrowRefused, 'a pointer kept by a call has unknown provenance' unless seen
      end
    end
    # A list of pointers whose elements the callee keeps copies of (SYSTEM_KEPTLIST): the same for each pointer of the list's array.
    (SYSTEM_KEPTLIST[x[2].name] || []).each do |i|
      resolved[i][2].each { |_p, root, off, width| check_kept_list(root, off, width, state) }
    end
    # A counted write into memory the checker does not track (external memory, the exception object, an owned buffer)
    # or into the caller's memory (an argument region) may copy what the call reads (memcpy's source) there. Untracked memory never holds a local's address (the escape
    # rule: a store of one there is refused), so a pointer to local storage, or of unknown provenance, held in the bytes
    # a read argument reaches would escape: refused.
    if untracked_write
      resolved.each do |mode, _ty, places|
        next unless READ_MODES.include?(mode)
        places.each do |_p, root, off, width|
          prefix = 'pointer:' + @slot_info[root][0].to_s + ':'
          state.each_in(prefix) do |key, values|
            parts = key.split(':')
            next unless overlaps(off, width, parts[2].to_i, parts[3].to_i)
            raise BorrowRefused, 'counted write into untracked memory may copy a local address' if values.any? { |v| v != 'external' }
          end
        end
      end
    end
    # (held K OFF MODE): the object a reference member of argument K refers to is accessed as an argument of that mode
    # is, through the pointer the member holds at the call: a local place's (its loan must be live, and exclusive for a
    # write), or external memory. A member whose pointer the checker does not know, or of memory it does not track (an
    # element of a vector), is refused.
    ext_held = [] # the modes of held effects that reach external or owned memory, which no place names
    held_at = {} # [argument, offset] => the held object there, resolved, which nested ones (after it) are reached through
    held_outside = {} # those that may be in external or owned memory
    held_resolved = (summary[:held] || []).map do |h|
      arg = h[:inner] ? held_at[[h[:arg], h[:offset]]] : resolved[h[:arg]]
      if h[:inner] && held_outside[[h[:arg], h[:offset]]]
        access('external', state, h[:mode] == 'read')
        ext_held << [h[:mode], h[:arg]]
      end
      # An object in external memory (a struct reached through a pointer the function was given, or loaded from external
      # memory) refers, through its reference members, to external memory too: checked code never stores a local
      # address there (the escape rule), and a member is never rebound, so the referent outlives the call.
      if arg[4] && external_only?(arg[5])
        access('external', state, h[:mode] == 'read')
        ext_held << [h[:mode], h[:arg]]
        held_outside[[h[:arg], h[:offset]]] = true unless h[:inner]
        next held_at[[h[:arg], h[:offset]]] = [h[:mode], h[:type], [], false]
      end
      raise BorrowRefused, 'reference member of untracked memory' if arg[4]
      places = arg[2].flat_map do |src|
        values = held_values(src[1], src[2] + (h[:inner] || h[:offset]), state)
        # An argument region whose summary gives the member no held region (an init candidate during inference): the
        # body has no claim on the object, which blames the argument.
        if values.nil? && region?(src[1])
          diagnostic('held-member', src[1])
          next []
        end
        next [] if @deep_borrows && values == [] # None, of an Option<&T>: there is nothing to reach
        raise BorrowRefused, 'reference member of unknown pointer provenance' if values.nil? || values.empty? || values.include?('unknown')
        values.map do |p|
          b = base_origin(p)
          if p == 'external'
            access(p, state, h[:mode] == 'read')
            ext_held << [h[:mode], h[:arg]]
            held_outside[[h[:arg], h[:offset]]] = true unless h[:inner]
            next nil
          end
          if b.start_with?('ended:') || b.start_with?('expired:')
            access(p, state, true)
            next nil
          end
          if owned_loan(b)
            # Memory a place owns (a vector's element): not tracked, but its owner's loan must be live, and exclusive for a write.
            access(p, state, h[:mode] == 'read')
            ext_held << [h[:mode], h[:arg]]
            held_outside[[h[:arg], h[:offset]]] = true unless h[:inner]
            next nil
          end
          raise BorrowRefused, 'reference member of untracked memory' if b == 'eh' || ranged?(p)
          root, off, own = address(p)
          raise BorrowRefused, 'reference member of unknown pointer provenance' unless root
          width = h[:span] ? held_span_width(root, off, own, state) : type_width(h[:type], root, off)
          check_range(root, off, width)
          semantic_bytes(root, off, h[:type])
          [p, root, off, width, own, false]
        end.compact
      end
      raise BorrowRefused, 'a written reference member may name several places' if h[:mode] == 'write' && places.length > 1 && !@deep_borrows
      out = [h[:mode], h[:type], places, false]
      held_at[[h[:arg], h[:offset]]] = out unless h[:inner]
      out
    end
    # An object reached in external (or owned) memory is no place, so the overlap check below cannot compare it: it may be
    # the memory another argument reaches (`f(*a, w)` with w's member bound to *b, a == b). A write of it, or any access
    # when another argument that reaches external memory is mutated, is refused.
    unless ext_held.empty?
      resolved.each_with_index do |r, k|
        next unless r[4] && !%w[addr value].include?(r[0])
        ext_held.each do |mode, owner|
          next if owner == k # the object whose member it is
          raise BorrowRefused, 'a reference member reaches external memory that another argument may reach' if mode == 'write' || !READ_MODES.include?(r[0])
        end
      end
    end
    # A by-value closure that writes through a member bound to memory the caller owns (an argument region, or a held
    # region: the object a parameter's member refers to) may write what another such argument reaches, when the caller
    # passes both the same memory; the caller's check names places only, so it cannot see two external pointers alias.
    # The closure's own body is checked against the summary, which the caller must satisfy: refuse here.
    # (Two references of a Rust function's parameters are never of one place that either may write: its callers are checked.)
    summary[:held].each_with_index do |h, j|
      next if @deep_borrows && ext_held.empty?
      next unless h[:mode] == 'write' && summary[:args][h[:arg]][0] == 'byval'
      hr = held_resolved[j]
      next unless hr[2].any? { |pl| region?(pl[1]) } || ext_held.any? { |mode, owner| mode == 'write' && owner == h[:arg] }
      resolved.each_with_index do |r, k|
        next if k == h[:arg] || k >= summary[:args].length || %w[addr value].include?(r[0])
        if r[4] || r[2].any? { |pl| region?(pl[1]) } || (summary[:args][k][0] != 'init' && reaches_caller_memory?(r, state))
          raise BorrowRefused, 'a closure writes memory the caller owns that another argument may reach'
        end
      end
    end
    resolved += held_resolved
    # Summaries do not prescribe an evaluation order within the callee. Reject
    # overlapping mutation footprints before any postcondition can initialize,
    # overwrite, or consume memory that another argument still needs.
    resolved.each_with_index do |left, i|
      resolved.drop(i + 1).each do |right|
        next if READ_MODES.include?(left[0]) && READ_MODES.include?(right[0])
        next if left[0] == 'addr' || right[0] == 'addr' # no access, so no footprint
        left[2].each do |a|
          right[2].each do |b|
            if a[1] == b[1] && overlaps(a[2], a[3], b[2], b[3])
              # Rust has no call whose arguments may write what another reaches.
              next diagnostic('argument-overlap', a[1]) if @deep_borrows
              raise BorrowRefused, 'overlapping mutating call arguments require an aliasing contract'
            end
          end
        end
      end
    end
    check_callable_ranges(summary, resolved, held_resolved, state) if SYSTEM_CALLABLE.key?(x[2].name)
    lcf_before_call(x[2].name, summary, resolved, held_resolved, state)
    if this_closure_frame?
      if x[2].name =~ /\A_ZNK?St8functionI/
        stdfn_frame_guard(x[2].name, x.drop(3), summary, resolved)
      elsif MayFree.call?(x[2].name, x.drop(3))
        raise BorrowRefused, "a function that holds a closure over this (or a std::function) calls something that may free or destroy an object"
      end
    end
    # A loaded source is the pointer an argument holds before the call (an iterator's, which its operator++ moves).
    summary[:outside].each { |k| check_outside(resolved[k], state) }
    held_before = {} # what a member that an into effect may set held before the call, where the argument may be one of several
    if @deep_borrows
      summary[:into].each do |t|
        places = (t[:inner] ? held_at[[t[:arg], t[:offset]]] : resolved[t[:arg]])[2]
        next unless places.length > 1
        at = t[:inner] || t[:offset]
        places.each { |_p, root, off, *_rest| held_before[pointer_key(root, off + at, 8)] = held_values(root, off + at, state) || ['unknown'] }
      end
    end
    loaded = {}
    ((summary[:alias] || []).map { |a| [a, false] } + summary[:into].map { |t| [t[:source], true] }).each do |a, raw|
      next unless a[:loaded]
      next loaded[a.object_id] = loaded_values(resolved[a[:arg]], a[:offset], state, a[:exact], raw) unless a[:inner]
      # Through the held object: what each of its places holds, and external memory's where it may be there.
      key = [a[:arg], a[:offset]]
      values = held_at[key][2].empty? ? [] : loaded_values(held_at[key], a[:inner], state, a[:exact], raw)
      loaded[a.object_id] = held_outside[key] ? (values + ['external']).uniq : values
    end
    tied = SYSTEM_TIED[x[2].name]
    check_tied_range(resolved, tied, state, args) if tied
    own = SYSTEM_OWNPOS[x[2].name]
    check_own_position(resolved, own, state, args) if own
    same = SYSTEM_SAME[x[2].name]
    check_same_object(resolved, same, state) if same
    summary[:uses].each { |a| use_held(resolved[a[:arg]], a[:offset], state, a[:strict]) }
    positions = summary[:positions] || []
    # A position argument (a vector's iterator) names where the callee inserts or erases. The loans its pointers hold
    # (begin()'s exclusive loan of the container) would conflict with the call's own write of the container, though
    # the call is their last use. They end here instead: every pointer that holds one, a copy of the iterator the
    # caller keeps included, is a pointer through an ended loan afterwards (inactive-loan on a use), which is the
    # rule for an iterator after a mutation. So do the loans of the container that only temporaries hold (the receiver
    # of `v.begin() + 2`, whose pointer the argument was computed from). A loan that a named variable holds (another
    # iterator, an element reference) stays and conflicts with the write as usual.
    unless positions.empty?
      temp_ids = {}
      @temps.each_key { |n| temp_ids[@slot_info[n][0].to_s] = true if @slot_info[n] }
      ended = []
      positions.each do |index|
        resolved[index][2].each do |_origin, root, off, width|
          prefix = 'pointer:' + @slot_info[root][0].to_s + ':'
          state.each_in(prefix) do |key, values|
            parts = key.split(':')
            next unless overlaps(off, width, parts[2].to_i, parts[3].to_i)
            values.each do |v|
              id = owned_loan(base_origin(v))
              ended << id if id
            end
          end
        end
      end
      named = {}
      state.each_of('pointer') do |key, values|
        next if temp_ids[key.split(':')[1]]
        values.each do |v|
          id = owned_loan(base_origin(v))
          named[id] = true if id
        end
      end
      roots = {}
      resolved.each { |m, _t, places| places.each { |pl| roots[pl[1]] = true } if m == 'write' }
      @loans.each do |id, loan|
        next unless roots[loan[0]] && loan[1] != 'addr' && !named[id] && (state['loan:' + id] || []).include?('active')
        ended << id
      end
      # The container itself may be reached by a reference that holds a loan (`auto &v = m[k]; v.erase(v.begin());`): that loan, of
      # what holds the container, goes on. Its elements' memory is no place of its own, so an iterator into it holds the same loan,
      # and a kept one is not reported.
      receiver = {}
      resolved.each_with_index do |(m, _t, _places), index|
        next if m != 'write' || positions.include?(index) || !args[index].is_a?(String)
        (state['value:' + args[index]] || []).each do |v|
          b = base_origin(v)
          id = owned_loan(b) || (b.start_with?('loan:') ? b[5..-1] : nil)
          ([id] + (@ancestors[id] || [])).each { |l| receiver[l] = true } if id
        end
      end
      ended.uniq.each do |id|
        next if contract_loan?(id)
        ([id] + @ancestors[id]).each do |l|
          next if receiver[l] || contract_loan?(l) || !(state['loan:' + l] || []).include?('active')
          state['loan:' + l] = state['loan:' + l].map { |t| t == 'active' ? 'inferred-ended' : t }.uniq.sort
          invalidate_pointers(state, ['loan:' + l], 'expired:' + l)
        end
      end
    end
    # An element call (a contract with an (index N) or (elem N) source): the loans and owned pointers of the same container
    # that provably select another element do not conflict with it (see elem_disjoint?).
    @elem_new = elem_desc_for(summary, args, state)
    taken = take_buffers(x, resolved.map { |r| (r[2] || []).map { |pl| pl[1, 3] } }, state)
    @own_range_loans = nil
    copied = copied_elements(x[2].name, resolved, args, state)
    resolved.each_with_index do |(mode, ty, places, deep), index|
      @copied_elems = index == 0 ? copied : nil
      # A closure's read of the container the algorithm walks does not conflict with the loans of the call's own iterators: the
      # algorithm never resizes it, so what the closure reads stays where it is (a write of it still conflicts).
      @own_range_loans = mode == 'read' && index >= summary[:args].length && SYSTEM_CALLABLE.key?(x[2].name) ? callable_range_loans(summary, resolved, state) : nil
      with_alternatives(places.map { |pl| pl[0] }) do
      places.each do |origin, root, off, width, own, exact, str_read, str_write|
        activate_memory_loans(root, off, width, state) unless %w[init addr counted-init counted-write counted-write-str].include?(mode) || positions.include?(index)
        case mode
        when 'addr'
          # The callee takes the address only: the place must be live, and its bytes need not be initialized.
          ([own] + (own ? @ancestors[own] : [])).compact.each do |id|
            diagnostic('inactive-loan', id) unless state['loan:' + id].include?('active')
          end
          diagnostic('use-after-scope', root) if (0...width).any? { |k| (state[byte_key(root, off + k)] || ['dead']).include?('dead') }
          # `if (get(&x)) use(x);` with a GET that has nothing to give: its result says whether x was set, and here it never is.
          maybe_set(root, off, width, state) if x[1] == 'bool' || BorrowCallEffects::STRING_COUNTS.include?(x[1])
        when 'read', 'cstr', 'span', 'counted'
          @bytes_unchecked = str_read
          # A (header T) argument reads the container's header only: the loans an owned source took of the container (the
          # element references and iterators) do not conflict with it (see access).
          @header_read = mode == 'read' && (summary[:headers] || []).include?(index)
          access(origin, state, true, nil, width, ty)
          @header_read = false
          @bytes_unchecked = false
          record_memory_loan_values(root, off, width, state)
          read_through(root, off, width, state, [], initializer_list?(ty)) if deep
        when 'write'
          if interior_write?([origin], width, state) { |s| apply_call_output(root, off, width, ty, s, false, places.length > 1) }
            access(origin, state, true, nil, width, ty)
            record_memory_loan_values(root, off, width, state)
            next
          end
          # A mutation requires an existing initialized value and preserves its
          # ownership identity; its resulting pointer contents are unknown.
          # A constructor or destructor of an object some of whose members are uninitialized (`S s;` with a scalar
          # member the constructor leaves alone) has `write` here only because it does not initialize every byte
          # (init is refused) while it touches the other members: it need not read the uninitialized ones. Which
          # bytes it reads is not in the summary, so the call is refused rather than reported as a read.
          # A destructor of an object with no initialized byte at all is an error (it was never constructed).
          @uninit_refuses = index == 0 && bh(ty) == 'struct' && member_special_call?(x[2].name) &&
                            (constructor_name?(x[2].name) || (0...width).any? { |k| (state[byte_key(root, off + k)] || []).include?('initialized') })
          # (In C++ code a reference to a variable that has no value yet may be only written: `int n; in >> n;`.)
          @maybe_out = !@uninit_refuses && lenient_init?(root)
          begin
            access(origin, state, true, 'exclusive', width, ty)
          ensure
            @uninit_refuses = false
          end
          maybe_set(root, off, width, state) if @maybe_out
          @maybe_out = false
          record_memory_loan_values(root, off, width, state)
          # The access is mutable even when its input representation is read.
          if own && @loans[own][1] == 'shared'
            diagnostic('write-through-shared-loan', own)
          end
          # The callee does not rebind a reference member (a store there is refused in a body): the pointer it holds stays.
          kept = @layouts.held_offsets(ty).map { |o| [off + o, state[pointer_key(root, off + o, 8)]] }
          # Nor does it rebind a plain pointer member that its own summary reaches (held K OFF MODE): its body is checked not to,
          # (check_contract_exit). The member's entry, or its absence (the held region's loan), stays as it was.
          before = @deep_borrows ? slot_pointer_values(root, state) + (state[linger_key(root)] || []) : nil
          kept_plain = ((summary[:held] || []).select { |h| h[:plain] } + (summary[:intact] || [])).select { |h| h[:inner].nil? && h[:arg] == index }.map { |h| [off + h[:offset], state[pointer_key(root, off + h[:offset], 8)]] }
          # The same for the members of a held object.
          if index >= summary[:args].length && (outer = summary[:held][index - summary[:args].length])
            nested = (summary[:held] + (summary[:intact] || [])).select { |h| h[:inner] && outer[:inner].nil? && h[:arg] == outer[:arg] && h[:offset] == outer[:offset] }
            kept_plain += nested.map { |h| [off + h[:inner], state[pointer_key(root, off + h[:inner], 8)]] }
          end
          apply_call_output(root, off, width, ty, state, false, places.length > 1)
          linger(root, before, state) if before
          kept.each { |o, v| state[pointer_key(root, o, 8)] = v if v }
          kept_plain.each do |o, v|
            if v
              state[pointer_key(root, o, 8)] = v
            else
              state.delete(pointer_key(root, o, 8))
            end
          end
        when 'advance'
          # A mutation that moves each pointer the value holds within the object it points into (an iterator's
          # operator++): a write, after which the pointers wholly inside the value keep their objects (see moved).
          prefix = 'pointer:' + @slot_info[root][0].to_s + ':'
          held = {}
          state.each_in(prefix) do |key, values|
            parts = key.split(':')
            held[key] = values if parts[2].to_i >= off && parts[2].to_i + parts[3].to_i <= off + width
          end
          access(origin, state, true, 'exclusive', width, ty)
          record_memory_loan_values(root, off, width, state)
          diagnostic('write-through-shared-loan', own) if own && @loans[own][1] == 'shared'
          apply_call_output(root, off, width, ty, state, false)
          held.each { |key, values| state[key] = values.map { |p| moved(p) }.uniq.sort }
        when 'init'
          access(origin, state, false, nil, width, ty)
          track_drop_write(root, off, width, state)
          apply_call_output(root, off, width, ty, state, true, places.length > 1)
        when 'counted-init', 'counted-write', 'counted-write-str'
          # Untyped bytes written without reading the old ones (memcpy's or memset's destination, snprintf's buffer):
          # the place must allow a write of every byte. An exact write initializes each byte, padding included, as a
          # store does; any other is a weak update that initializes none, as a store through a dynamic index is (the
          # checker cannot tell which bytes the callee reached). Either way the pointer values held there are unknown.
          access(origin, state, false, nil, width)
          if exact
            write_memory(root, off, width, state)
          else
            forget_pointer_values(root, off, width, state)
            drop_str_windows(root, off, width, state)
            maybe_set(root, off, width, state)
          end
          # snprintf with a positive size ends its output with a NUL within the first K bytes: the string starts
          # here, and its first byte is a character or that NUL. It is not known how long the string is, so the other
          # bytes stay as they were.
          if str_write
            write_memory(root, off, 1, state)
            state[strz_key(root, off)] = [width.to_s]
          end
        when 'consume'
          raise BorrowRefused, 'consume calls require an unborrowed owned place' if own
          match = @drops.find do |id, d|
            d[:root] == root && d[:off] == off && d[:width] == width && same_type?(d[:type], ty)
          end
          raise BorrowRefused, 'consume call has no matching drop obligation' unless match
          drop_event(['drop-state', IRStr.new(match[0])], state)
        end
      end
      end
    end
    @copied_elems = nil
    give_buffers(taken, state) if taken
    copied&.each_key do |id|
      next if contract_loan?(id) || !(state['loan:' + id] || []).include?('active')
      state['loan:' + id] = state['loan:' + id].map { |t| t == 'active' ? 'inferred-ended' : t }.uniq.sort
      invalidate_pointers(state, ['loan:' + id], 'expired:' + id)
    end
    implicit = @implicit_loans[x.object_id] || {}
    # (into K OFF SOURCE): the pointer at OFF of argument K's one place now points into the source. It is a store of
    # that pointer: into argument memory under a summary it is an escape, as a store there is (weak_store).
    stored = {}
    summary[:into].each_with_index do |t, k|
      dest = t[:inner] ? held_at[[t[:arg], t[:offset]]] : resolved[t[:arg]]
      at = t[:inner] || t[:offset]
      if dest[4] || (t[:inner] && held_outside[[t[:arg], t[:offset]]])
        # The destination is memory the checker does not track (external, or owned by a place): the pointer stored there
        # outlives this call, so it may be external memory only, as for a store through external storage (a pointer to
        # a local, or one that may name one, is refused).
        a = t[:source]
        values = a[:null] ? [] : a[:external] ? ['external'] : a[:loaded] ? loaded[a.object_id] : source_values(a, resolved, state, implicit['into' + k.to_s])
        raise BorrowRefused, 'into effects require one known local place' unless pointer_transfer(values).all? { |q| q == 'external' }
        next
      end
      next if t[:source][:external] && !t[:source][:null] && dest[2].length > 1 && !@deep_borrows # (each place is as unknown as it was made)
      raise BorrowRefused, 'into effects require one known local place' if dest[2].length > 1 && !@deep_borrows
      next if dest[2].empty? # ended storage, already diagnosed
      a = t[:source]
      # In a Rust function the destination may be one of several places: each may hold the source now, or what it held.
      dest[2].each do |_p, root, off, *_rest|
      values = a[:null] ? [] : a[:external] ? ['external'] : a[:loaded] ? loaded[a.object_id] : source_values(a, resolved, state, implicit['into' + k.to_s])
      if @regions.values.any? { |r| r[:name] == root }
        raise BorrowRefused, 'store of unknown pointer provenance into argument memory' if values.include?('unknown')
        check_escape(root, off + at, pointer_transfer(values))
      end
      # Several effects for one pointer (std::minmax's `first` may be either argument) say it may point into any of the sources: the union.
      key = pointer_key(root, off + at, 8)
      # With (intact K OFF) too, the callee may have left the pointer as it was.
      if (summary[:intact] || []).any? { |i| i[:inner] == t[:inner] && i[:arg] == t[:arg] && i[:offset] == t[:offset] }
        values = (values + (held_values(root, off + at, state) || ['unknown'])).uniq
      end
      values = (values + held_before[key]).uniq if dest[2].length > 1
      state[key] = stored[key] ? (state[key] + values).uniq : values
      stored[key] = true
      end
    end
    lcf_after_call(summary, resolved, state, x)
    return ['external'] if summary[:external] # a fresh allocation: no local storage reaches it
    if summary[:unknown] && RETURNS_DESTINATION.include?(x[2].name) && args[0].is_a?(String) && args[0].start_with?('%')
      # memcpy, memmove and memset return their first argument: the same pointer, with the provenance it has here.
      return value(args[0], state)
    end
    return ['unknown'] if summary[:unknown] # a pointer the checker does not name: no access through it is checked
    return [] unless summary[:alias]
    return returned_loan(summary[:alias][0], resolved, state, returned_id) if returned_id
    # The result may point into any of the sources, so its provenance is the union of theirs.
    summary[:alias].each_with_index.flat_map do |a, j|
      next loaded[a.object_id] if a[:loaded]
      values = source_values(a, resolved, state, implicit[j])
      a[:owned] ? values + held_owned_values(a, summary, resolved, state) : values
    end.uniq
  end

  # (outside K): the pointers held in the argument RESOLVED are external memory or null.
  def check_outside(resolved, state)
    _mode, ty, places, _deep, untracked, origins = resolved
    ok = untracked ? external_only?(origins) : !places.empty?
    ok &&= places.all? do |_origin, root, off, *_rest|
      @layouts.outside_offsets(ty).all? do |o|
        values = held_values(root, off + o, state)
        values && values.all? { |v| v == 'external' }
      end
    end
    raise BorrowRefused, HOLDS_NOT_EXTERNAL unless ok
  end

  # True when every origin in ORIGINS (the pointers of a call argument that names external or owned memory) is external.
  def external_only?(origins)
    !origins.nil? && !origins.empty? && origins.all? { |p| p == 'external' }
  end

  # An owned source of an argument whose summary also reaches reference members of it, (held K OFF MODE): the result
  # points into memory the argument owns, or that an object one of those members refers to owns (a getter's
  # `in.insts[i]`). The member's referent is borrowed for as long as the result lives, as the argument is: the
  # result carries the owned pointer of each loan the member holds there.
  def held_owned_values(a, summary, resolved, state)
    out = []
    (summary[:held] || []).each do |h|
      next unless h[:arg] == a[:arg] && h[:inner].nil?
      arg = resolved[a[:arg]]
      if arg[4] && external_only?(arg[5])
        out << 'external'
        next
      end
      raise BorrowRefused, 'reference member of untracked memory' if arg[4]
      arg[2].each do |src|
        values = held_values(src[1], src[2] + h[:offset], state)
        raise BorrowRefused, 'reference member of unknown pointer provenance' if values.nil? || values.empty? || values.include?('unknown')
        values.each do |p|
          b = base_origin(p)
          if p == 'external' || b.start_with?('ended:') || b.start_with?('expired:') || owned_loan(b)
            out << b
          elsif b.start_with?('loan:') && !ranged?(p)
            @owned_seen = true
            out << 'owned:' + b[5..-1]
          else
            raise BorrowRefused, 'owned result of a reference member that names no loan'
          end
        end
      end
    end
    out
  end

  # The provenance a source (a returned alias's, or an into effect's owned one) gives at a call.
  def source_values(a, resolved, state, implicit_id)
    return returned_loan(a, resolved, state, implicit_id) if implicit_id
    # The source is a pointer value, not a local place the call site could name (Rust passes a reference it
    # already holds): the result is that pointer, moved by the alias offset. It keeps the source's loans and
    # storage, so its uses need them live, as for a copy of the pointer.
    sources = resolved[a[:arg]][2]
    return resolved[a[:arg]][5] if resolved[a[:arg]][4] # already external or owned memory: see project
    raise BorrowRefused, 'returned alias requires a known source place' if sources.empty?
    return sources.map { |src| project(src[0], a[:offset]) } unless a[:owned]
    # Memory owned by the place the source pointer borrows: it is reached through that loan, which must stay live.
    # (An address-only source gives the loan's own owned pointer here: a mutation through that loan invalidates it,
    # see access, and a dereference of it is as safe as of any pointer the loan's owned memory gives.)
    sources.map do |src|
      b = base_origin(src[0])
      next b if b.start_with?('ended:') || b.start_with?('expired:') || owned_loan(b)
      # One of several places a reference may name, with no loan of its own (a C++ program): nothing is said of its memory.
      next 'unknown' if @assume && sources.length > 1 && !b.start_with?('loan:')
      raise BorrowRefused, 'owned returned alias requires a borrowed source' unless b.start_with?('loan:')
      @owned_seen = true
      place = ranged?(src[0]) ? nil : address(src[0])
      place ? 'owned:' + b[5..-1] + ' @' + place[1].to_s + '+' + a[:width].to_s + elem_suffix(a) : 'owned:' + b[5..-1]
    end
  end

  # The pointers held at byte OFF of a call argument (RESOLVED, an entry of apply_call's), each moved within its object:
  # a loaded source's provenance. A pointer loaded from memory the checker does not track (external or owned) is unknown.
  # RAW keeps INIT_POINTER, for a pointer stored on (an into effect's source): a transfer, so it is external memory where
  # it is checked (pointer_transfer) and stays one that no access may use.
  def loaded_values(resolved, off, state, exact = false, raw = false)
    # A pointer loaded from external memory is external memory, as a load through an external pointer gives (no local
    # address is ever stored there). Memory an owned pointer reaches is not tracked, and its pointers are unknown.
    return external_only?(resolved[5]) ? ['external'] : ['unknown'] if resolved[4]
    # The pointer a load of it would give: an external field's is external memory, a reference member's of an argument
    # region its held region's loan, an owned object's (a string's) its owned memory.
    resolved[2].flat_map do |src|
      root, at = src[1], src[2] + off
      next ['external'] if external_field?(root, at)
      held_values(root, at, state, raw) || owned_field(root) || ['unknown']
    end.map do |p|
      next project(p, exact) if exact.is_a?(Integer) && p != 'unknown' && p != INIT_POINTER
      exact || p == INIT_POINTER ? p : moved(p)
    end.uniq.sort
  end

  # The owner place and loan of the pointer a by-value iterator argument holds: exactly one owned pointer that nothing moved (a pointer moved by
  # arithmetic demotes its loan, see ranged/elem_lose, so begin() + k, ++it and the result of find() are not "exactly begin() or end()") and
  # that no element source selected (vv[0].begin() is an element of the owner, not the owner). Raises the refusal MESSAGE otherwise.
  # The library functions whose (sret T SLOT) calls write the slot (a temporary's name is reused by later statements), through plain whole-slot
  # copies of it, when nothing else names the slot (no address taken, no other write: a named iterator that was incremented or assigned has
  # more mentions). nil when any writer is not such a call.
  def slot_origin_callees(slot, depth)
    return nil if depth > 3 || (@slot_other[slot] || 0) > 0
    writers = @slot_writers[slot]
    return nil unless writers && !writers.empty?
    out = []
    writers.each do |w|
      if w[0] == 'call'
        out << w[1]
      else
        return nil if w[0] == 'conv' && @reg_mentions.fetch(w[2], 0) != 2
        inner = slot_origin_callees(w[1], depth + 1)
        return nil unless inner
        out.concat(inner)
      end
    end
    out
  end

  def exact_iterator_owner(r, state, message, role, arg)
    # The argument must be a temporary of this very call: (byval T $tmp) where $tmp is named twice in the function, by the (sret T $tmp) of one
    # call of a library begin() (cbegin, rbegin excluded) or end() and by this argument. A named iterator, one moved by `+`, `++` or the
    # result of find() has other mentions or another writer.
    place = bh(arg) == 'byval' && arg.length == 3 ? arg[2] : nil
    callees = place.is_a?(IRSym) && place.sig == '$' ? slot_origin_callees(place.name, 0) : nil
    raise BorrowRefused, message unless callees && !callees.empty? && callees.all? { |c| SYSTEM_FUNCTIONS.key?(c) }
    kinds = callees.map do |c|
      c.end_with?('5beginEv') || c.end_with?('6cbeginEv') ? 'begin' : c.end_with?('3endEv') || c.end_with?('4cendEv') ? 'end' : nil
    end
    raise BorrowRefused, message unless kinds.all? { |k| k && (role == 'any' || role == k) }
    raise BorrowRefused, message unless r && r[2].length == 1 && !r[4]
    values = state[pointer_key(r[2][0][1], r[2][0][2], 8)] || []
    raise BorrowRefused, message unless values.length == 1
    b = base_origin(values[0])
    id = owned_loan(b)
    raise BorrowRefused, message unless id && @loans[id] && @loans[id][0]
    raise BorrowRefused, message if elem_tag(b)
    [@loans[id][0], @loans[id][1]]
  end

  # The by-value iterators at INDICES of a call (first, last): exactly begin() and end() of one object, as temporaries of the call. An offset
  # (begin() + k), a reversed pair, a named iterator or an end taken first names a range whose extent the checker does not know: refused.
  def check_tied_range(resolved, indices, state, args)
    message = 'range is not tied to one object'
    owners = indices.each_with_index.map { |k, n| exact_iterator_owner(resolved[k], state, message, n == 0 ? 'begin' : 'end', args[k]) }
    raise BorrowRefused, message unless owners.length == 2 && owners[0][0] == owners[1][0]
  end

  # Two iterators that a call compares or subtracts: each pointer must be an owned pointer under a loan of one object (the vector they walk), else the
  # distance or the order of two unrelated places is asked, which names no range: refused (an iterator of unknown provenance, one of another vector).
  def check_same_object(resolved, indices, state)
    message = 'iterators are not tied to one object'
    places = []
    indices.each do |k|
      r = resolved[k]
      raise BorrowRefused, message unless r && r[2].length == 1 && !r[4]
      values = state[pointer_key(r[2][0][1], r[2][0][2], 8)] || []
      raise BorrowRefused, message if values.empty?
      values.each do |v|
        id = owned_loan(base_origin(v))
        raise BorrowRefused, message unless id && @loans[id] && @loans[id][0]
        places << @loans[id][0]
      end
    end
    raise BorrowRefused, message unless places.uniq.length == 1
  end

  # The `ownpos` argument K of a call: exactly begin() or end() of the object argument 0 names, a temporary of the call.
  def check_own_position(resolved, k, state, args)
    message = "position is not the container's own begin() or end()"
    owner = exact_iterator_owner(resolved[k], state, message, 'any', args[k])
    object = resolved.find { |q| q[0] != 'init' }
    raise BorrowRefused, message unless object && object[2].length == 1 && object[2][0][1] == owner[0]
  end

  # (uses K OFF): the pointers held at byte OFF of a call argument are used as values (compared), so they must not
  # point into ended storage or through an ended loan, as a dereference must not; nothing is accessed through them.
  def use_held(resolved, off, state, strict = false)
    # (derefs): the callee accesses memory through the pointer, as a dereference does: one of unknown provenance (held in memory the checker
    # does not track, or stored by a call that named no source) is refused, as a load through it is.
    raise BorrowRefused, 'unknown pointer provenance' if strict && resolved[4]
    return if resolved[4] # held in memory the checker does not track: unknown, compared without an access
    resolved[2].each do |src|
      values = state[pointer_key(src[1], src[2] + off, 8)] || []
      raise BorrowRefused, 'unknown pointer provenance' if strict && (values.empty? || values.include?('unknown') || values.include?(INIT_POINTER))
      record_loan_values(values)
      if strict
        # The callee reads or writes the memory behind the pointer: an access of the object the pointer is into, so a summary reads the argument
        # (the caller's overlap rule then sees `f(v, v)` where one parameter's bit iterator is used after the other is resized).
        values.each { |p| access(p, state, true) }
        next
      end
      values.each do |p|
        b = base_origin(p)
        if b.start_with?('ended:')
          diagnostic('use-after-scope', b[6..-1])
        elsif b.start_with?('expired:')
          diagnostic('inactive-loan', b[8..-1])
        elsif (id = owned_loan(b) || (b.start_with?('loan:') ? b[5..-1] : nil))
          ([id] + @ancestors[id]).each { |l| diagnostic('inactive-loan', l) unless state['loan:' + l].include?('active') }
        end
      end
    end
  end

  # A pointer moved by an unknown amount within the object it points into (C++ pointer arithmetic stays there):
  # external and owned memory stay so, a pointer into a local array becomes its ranged view (see ranged), and an
  # unknown pointer stays unknown. Any other local pointer is refused, as pointer arithmetic on it is.
  def moved(p)
    # INIT_POINTER (what an init call stored, apply_call_output) stays so: moving an unknown pointer within its object
    # gives an unknown one (a deque iterator's _M_first, _M_last and _M_node after operator++).
    return p if p == 'unknown' || p == INIT_POINTER
    # A loaded region's loan (contract_regions): nothing accesses the object, and only which object it is is checked,
    # so the pointer stays as it is.
    if @loaded_regions.key?(storage(p).to_s)
      (@moved_loaded ||= {})[storage(p).to_s] = true # (it is not the pointer itself: see into_value?)
      return p
    end
    ranged(p)
  end

  # The loan a call creates for a returned alias whose source is a local place: named by call-borrow, or implicit.
  def returned_loan(a, resolved, state, returned_id)
    loan = @loans[returned_id]
    sources = resolved[a[:arg]][2]
    raise BorrowRefused, 'returned alias requires one known source place' unless sources.length == 1
    origin = sources[0][0]
    parent = loan[2]
    if parent && base_origin(origin) != 'loan:' + parent
      raise BorrowRefused, 'returned alias source must preserve declared parent identity'
    end
    projected = project(origin, a[:offset])
    actual = address(projected)
    unless actual && actual[0] == loan[0] && actual[1] == loan[3] && (parent || actual[2].nil?)
      raise BorrowRefused, 'returned alias source does not match its declared range'
    end
    record_loan_definition(returned_id)
    @remade_in = state
    # (`s = m.find(s->second)` in a loop: s still holds what the last round's call gave. Two pointers into one object are no error in C++)
    if state['loan:' + returned_id].include?('active') && (!@layouts.lenient_init || @layouts.rust)
      diagnostic('loan-already-active', returned_id, returned_id)
    end
    diagnostic('exclusive-reborrow-of-shared', returned_id) if parent && loan[1] == 'exclusive' && @loans[parent][1] == 'shared'
    # A loan of an addr source needs no initialized bytes: what the caller reads through it is checked then.
    @creating_loan = true
    access(projected, state, true, loan[1], loan[4], loan[5], resolved[a[:arg]][0] == 'addr')
    @creating_loan = false
    state['loan:' + returned_id] = ['active']
    if a[:owned] && (a[:index] || a[:elem])
      @elem_new ? state['elem:' + returned_id] = [@elem_new] : state.delete('elem:' + returned_id)
    end
    [(a[:owned] ? 'owned:' : 'loan:') + returned_id + elem_suffix(a)]
  end

  def elem_suffix(a)
    a[:owned] && @elem_new && (a[:index] || a[:elem]) ? ' #' + @elem_new + '@0' : ''
  end

  # The element an element source selects at a call, as an element descriptor (see elem_tag), or nil for any element:
  # a constant index (or (elem N)) names its byte range, [I * SIZE, (I + 1) * SIZE) of the owner's memory, and a symbolic
  # one names its value (sym_value). An index of 2^40 or more is not tracked: an element that far is out of any real
  # container, which is undefined anyway, but its range must not be able to wrap into another element's.
  def elem_desc_for(summary, args, state)
    return nil unless summary[:alias] && summary[:alias].length == 1
    a = summary[:alias][0]
    return nil unless a[:owned] && (a[:index] || a[:elem]) && a[:elem_size] && a[:elem_size] > 0
    size = a[:elem_size].to_s
    return (a[:elem] < (1 << 40) ? 'c|' + a[:elem].to_s + '|' + size : nil) if a[:elem]
    sym = sym_value(args[a[:index]], state)
    return nil unless sym
    parts = sym.split(',')
    if parts[0] == 'c'
      n = parts[2].to_i
      return n >= 0 && n < (1 << 40) ? 'c|' + n.to_s + '|' + size : nil
    end
    's|' + parts.drop(1).join(',') + '|' + size
  end

  # Integer values the checker can compare, for the indices of element calls (only in a function that has one with a
  # non-constant index, @track_syms). A value is a string: "c,T,N" is the constant N of integer type T (as an unsigned
  # residue), and "v,TOK,T0,K0,CHAIN,K1" is conv(TOK + K0) + K1: TOK names the value a load of a local variable gave
  # (every load of one variable between two writes of it gives the same token), T0 is its type, CHAIN the widening
  # conversions applied after, as T1>T2..., and K0 and K1 constants added before and after them. Two values with the same
  # token, type and chain are different when exactly one of K0 and K1 differs: an addition of a constant and a widening
  # conversion are injective, so the same value never gives the same result for two different constants.
  SYM_INTS = {'char'=>[8, true], 'signed_char'=>[8, true], 'unsigned_char'=>[8, false], 'short'=>[16, true],
              'unsigned_short'=>[16, false], 'int'=>[32, true], 'unsigned_int'=>[32, false], 'long'=>[64, true],
              'unsigned_long'=>[64, false], 'long_long'=>[64, true], 'unsigned_long_long'=>[64, false]}.freeze

  def sym_const(ty, n)
    info = SYM_INTS[ty]
    return nil unless info
    if info[0] == 64
      return nil if n < 0 || n >= (1 << 62) # stays inside the interpreter's integers: such an index is not tracked
      return 'c,' + ty + ',' + n.to_s
    end
    'c,' + ty + ',' + (n % (1 << info[0])).to_s
  end

  # The constant K as a number of the type of its sym, in the signed reading.
  def sym_signed(sym)
    parts = sym.split(',')
    info = SYM_INTS[parts[1]]
    n = parts[2].to_i
    info[1] && n >= (1 << (info[0] - 1)) ? n - (1 << info[0]) : n
  end

  def sym_final_type(sym)
    parts = sym.split(',')
    return parts[1] if parts[0] == 'c'
    parts[4].empty? ? parts[2] : parts[4].split('>').last
  end

  def sym_norm(k, ty)
    bits = SYM_INTS[ty][0]
    return (k > -(1 << 31) && k < (1 << 31) ? k : nil) if bits == 64
    k % (1 << bits)
  end

  def sym_add(sym, k)
    return nil unless sym
    parts = sym.split(',')
    return sym_const(parts[1], parts[2].to_i + k) if parts[0] == 'c'
    at = parts[4].empty? ? 3 : 5
    nk = sym_norm(parts[at].to_i + k, at == 3 ? parts[2] : sym_final_type(sym))
    return nil unless nk
    parts[at] = nk.to_s
    parts.join(',')
  end

  def sym_conv(sym, ty)
    info = SYM_INTS[ty]
    return nil unless sym && info
    parts = sym.split(',')
    return sym_const(ty, sym_signed(sym)) if parts[0] == 'c'
    final = SYM_INTS[sym_final_type(sym)]
    # Only a widening conversion (or one of the same width) is injective; a constant added after one is not representable.
    return nil unless final && info[0] >= final[0] && parts[5] == '0'
    parts[4] = parts[4].empty? ? ty : parts[4] + '>' + ty
    parts.join(',')
  end

  def int_text(t)
    return nil unless t.is_a?(String) && !t.empty? && t.length <= 18
    digits = t.start_with?('-') ? t[1..-1] : t
    return nil if digits.empty? || digits.bytes.any? { |c| c < 48 || c > 57 }
    t.to_i
  end

  def sym_value(x, state)
    if x.is_a?(String)
      v = x.start_with?('%') ? state['sym:' + x] : nil
      return v && v.length == 1 ? v[0] : nil
    end
    return nil unless x.is_a?(Array)
    case bh(x)
    when 'const'
      n = x.length == 3 ? int_text(x[2]) : nil
      n ? sym_const(x[1], n) : nil
    when 'iconv'
      x.length == 3 ? sym_conv(sym_value(x[2], state), x[1]) : nil
    when 'wadd', 'cadd', 'wsub', 'csub'
      return nil unless x.length == 4 && SYM_INTS[x[1]]
      l = sym_value(x[2], state)
      r = sym_value(x[3], state)
      return nil unless l && r && sym_final_type(l) == x[1] && sym_final_type(r) == x[1]
      sub = bh(x) == 'wsub' || bh(x) == 'csub'
      return sym_add(l, sub ? -sym_signed(r) : sym_signed(r)) if r.start_with?('c,')
      return sym_add(r, sym_signed(l)) if l.start_with?('c,') && !sub
      nil
    when 'load'
      sym_load(x, state)
    end
  end

  def sval_slot(x)
    place = direct_place(x)
    return nil unless place && @slots[place[0]] && !@regions.values.any? { |r| r[:name] == place[0] }
    place
  end

  def sval_key(name, off, width)
    'sval:' + @slot_info[name][0].to_s + ':' + off.to_s + ':' + width.to_s
  end

  # A load of an integer local: the value its variable holds, when it is known (a store of a known value, or an earlier
  # load that no write of the variable followed), else a new token, which names this load's value from here on. The same
  # load in the next iteration of a loop gets the same token for a different value, so what was known of the old one
  # is forgotten first (purge_token).
  def sym_load(x, state)
    return nil unless x.length == 3 && SYM_INTS[x[1]]
    place = sval_slot(x[2])
    return nil unless place
    key = sval_key(place[0], place[1], type_width(x[1]))
    cur = state[key]
    return cur[0] if cur && cur.length == 1 && cur[0] != 'unknown' && sym_final_type(cur[0]) == x[1]
    tok = 'L' + x.object_id.to_s
    purge_token(tok, state) if @tok_seen[tok]
    @tok_seen[tok] = true
    sym = ['v', tok, x[1], '0', '', '0'].join(',')
    state[key] = [sym]
    sym
  end

  def purge_token(tok, state)
    sym_pre = 'v,' + tok + ','
    tag_pre = 's|' + tok + ','
    tag_in = ' #' + tag_pre
    # The entries that name the token, found before any is changed (an entry's test reads nothing but the entry), in the order of
    # the kinds and of the keys in each: a key's kind is the kind of its bucket (BorrowKeys#add).
    gone = nil
    state.each_of('sym') { |k, values| (gone ||= []) << k if values.any? { |v| v.start_with?(sym_pre) } }
    state.each_of('sval') { |k, values| (gone ||= []) << k if values.any? { |v| v.start_with?(sym_pre) } }
    state.each_of('elem') { |k, values| (gone ||= []) << k if values.any? { |v| v.start_with?(tag_pre) } }
    stripped = nil
    state.each_of('value') { |k, values| (stripped ||= []) << k if values.any? { |v| v.include?(tag_in) } }
    state.each_of('pointer') { |k, values| (stripped ||= []) << k if values.any? { |v| v.include?(tag_in) } }
    gone.each { |k| state.delete(k) } if gone
    return unless stripped
    stripped.each { |k| state[k] = state[k].map { |v| v.include?(tag_in) ? elem_strip(v) : v }.uniq.sort }
  end

  # The state an edge brings to the head of a loop: the integer value of each local is a new token there, named by the
  # head and the variable, whatever the edge knew of it. A loop's first and later iterations then see the same facts at
  # the head (not a constant in the first and a join of values after), and what was known of the value a variable held
  # in the iteration before (other values made from its token, pointers to the elements it indexed) is forgotten.
  def generalize_syms(edge, head)
    out = edge.dup
    edge.keys_of('sval').each do |k|
      cur = edge[k]
      if cur.length != 1 || cur[0] == 'unknown'
        out.delete(k)
        next
      end
      tok = 'J' + head.to_s + '_' + k.split(':').drop(1).join('_')
      purge_token(tok, out)
      out[k] = [['v', tok, sym_final_type(cur[0]), '0', '', '0'].join(',')]
    end
    out
  end

  # Writes of the bytes [OFF, OFF + WIDTH) of a local forget what was known of its integer value.
  def forget_sym(name, off, width, state)
    return unless @track_syms
    prefix = ((@sval_prefixes ||= {})[name] ||= "sval:#{@slot_info[name][0]}:".freeze)
    state.keys_in(prefix).each do |k|
      parts = k.split(':')
      state.delete(k) if overlaps(off, width, parts[2].to_i, parts[3].to_i)
    end
  end

  # "value:REG", the key of what a register holds, one frozen string for each register name.
  VALUE_KEYS = {}

  # "local:NAME", the origin that is a local's address, and the name in one.
  LOCAL_ORIGINS = {}
  ORIGIN_LOCALS = {}

  def value_key(reg)
    VALUE_KEYS[reg] ||= ('value:' + reg).freeze
  end

  def value(x, state)
    if x.is_a?(IRSym)
      return [LOCAL_ORIGINS[x.name] ||= ('local:' + x.name).freeze] if x.sig == '$'
      return ['external']
    end
    if x.is_a?(String)
      return record_loan_values(state[value_key(x)] || ['unknown']) if x.start_with?('%')
      return []
    end
    raise BadIR, 'operand form' unless x.is_a?(Array)
    h = bh(x)
    return scalar_value(x, state) if SCALAR_FORMS.key?(h)
    return load_value(x, state) if h == 'load'
    form_value(x, state)
  end

  # Scalar operations, integer and floating, and the conversions between them. The checked conversions (cf2i)
  # trap on NaN or an out-of-range value; a trap is not a memory access, so it is not modeled here.
  SCALAR_FORMS = %w[wadd wsub wmul wneg cadd csub cmul cdiv crem cshl cshr wshl cneg and or xor not eq ne lt.s lt.u le.s le.u gt.s gt.u ge.s ge.u
                    fadd fsub fmul fdiv fneg lt.f le.f gt.f ge.f iconv cf2i i2f u2f fconv].to_h { |f| [f, true] }.freeze
  POINTER_COMPARES = %w[eq ne lt.u le.u gt.u ge.u].to_h { |f| [f, true] }.freeze

  # `value` of a form of SCALAR_FORMS. (`value` and `transfer` are called for each statement of each path, so what most of them
  # need stands in methods without blocks: a compiled method that has one makes its frame on the heap.)
  def scalar_value(x, state)
    pointers = bh(x[1]) == 'ptr'
    # Comparing addresses reads no memory and its result has no provenance.
    raise BorrowRefused, 'pointer conversion requires provenance' if pointers && !POINTER_COMPARES.key?(x[0])
    raise BadIR, "#{x[0]} form" if pointers && x.length != 4
    carried = false
    i = 2
    while i < x.length
      carried = true unless value(x[i], state).empty?
      i += 1
    end
    raise BorrowRefused, 'pointer arithmetic/conversion requires place projections' if carried && !pointers
    []
  end

  # `value` of a (load TYPE ADDR)
  def load_value(x, state)
    borrow_scalar_type!(x[1])
    return record_loan_values(state['value:@eh'] || ['external']) if eh_top?(x[2]) && bh(x[1]) == 'ptr'
    return [] if eh_region?(x[2]) || eh_global?(x[2], '__catch_clause_number')
    return ['eh'] if eh_global?(x[2], '__caught_object_address') && bh(x[1]) == 'ptr'
    places = value(x[2], state)
    raise BorrowRefused, 'unknown pointer provenance' if places.empty?
    width = type_width(x[1])
    with_alternatives(places) { places.each { |p| access(p, state, true, nil, width) } }
    if bh(x[1]) == 'ptr'
      record_loan_values(places.flat_map do |p|
        # External memory holds no local address: checked code never stores one there (the escape rule), and the
        # contracts it calls are noescape. A pointer loaded from it (stderr, a global table) is external memory too.
        next ['external'] if p == 'external'
        next ranged_pointer_values(p, state) if width == 8 && ranged?(p)
        a = address(p)
        next ['unknown'] unless a
        # The vtable pointer of a library class with an opaque record, at its first byte, points to constant data
        # the library owns (external memory): the front end loads it to find a virtual base (virtual_base_projection).
        next ['external'] if a[1] == 0 && width == 8 && x[1] == ['ptr', ['const', 'long']] && opaque_root?(a[0]) && !@regions.values.any? { |r| r[:name] == a[0] }
        # An external field holds external memory only: every store into it is checked (below), and a byte write over
        # it is refused. A reference member of an argument region is its held region's loan (contract_regions).
        next ['external'] if width == 8 && external_field?(a[0], a[1])
        (width == 8 ? held_values(a[0], a[1], state) : (state[pointer_key(a[0], a[1], width)] && pointer_loaded(state[pointer_key(a[0], a[1], width)]))) || owned_field(a[0]) || ['unknown']
      end.uniq)
    else
      # A scalar read of bytes that hold a pointer (the integer member of a union) would carry the pointer without its
      # provenance: refused unless the pointer is external memory.
      places.each { |p| scalar_read_of_pointer(p, width, state) }
      []
    end
  end

  # The bytes that hold the WIDTH bits from bit BOFF of a storage unit of UNIT bytes (the least significant bit of the unit's first
  # byte is bit 0), as [[byte of the unit, mask of the bits in it], ...]: what (bfload T UNIT PTR BOFF WIDTH) reads of the object,
  # and what a bfstore sets. The unit's other bits are not the access's: a store writes them back as they were.
  def bit_field_bytes(unit, boff, width)
    ok = [unit, boff, width].all? { |v| v.is_a?(String) && v.to_i.to_s == v }
    raise BadIR, 'bit-field form' unless ok && width.to_i > 0 && boff.to_i >= 0 && boff.to_i + width.to_i <= 8 * unit.to_i
    lo = boff.to_i
    hi = lo + width.to_i
    out = []
    i = lo / 8
    while i * 8 < hi
      from = lo > i * 8 ? lo - i * 8 : 0
      to = hi - i * 8 > 8 ? 8 : hi - i * 8
      out << [i, ((1 << to) - 1) & ~((1 << from) - 1)]
      i += 1
    end
    out
  end

  # The status of a byte none of whose bits is set but those of the mask M: a bit-field's storage in part ("bits:M"). It is neither
  # initialized nor uninitialized: a read of the whole byte takes it as uninitialized (partial_bits?), a bfload asks for its own bits.
  BIT_STATUSES = []

  def bit_status(m)
    BIT_STATUSES[m] ||= ('bits:' + m.to_s).freeze
  end

  def partial_bits?(status)
    status.any? { |s| s.start_with?('bits:') }
  end

  # The mask of the bits of the byte OFF of ROOT that are bit-fields', which must hold all of MASK: an access of bits that the layout
  # of the local does not describe (a root without a record, a bit-field in a union, bits of another member) is refused.
  def described_bits(root, off, mask)
    masks = @layouts.bit_masks(@slot_info[root][2])
    raise BorrowRefused, 'bit-field of a local without a semantic layout' unless masks
    d = masks[off] || 0
    raise BorrowRefused, 'bit-field access outside the bit-fields of the semantic layout' unless d & mask == mask
    d
  end

  # What a store of the bits M makes of a byte's statuses OLD, where D is the mask of the byte's bits that are bit-fields': the bits
  # join those set before, and the byte is initialized once all of D is (its other bits are padding).
  def bits_written(old, m, d)
    out = old.map do |s|
      if s == 'initialized' || s == 'dead'
        s
      else
        have = s.start_with?('bits:') ? s[5..-1].to_i | m : m
        have & d == d ? 'initialized' : bit_status(have)
      end
    end.uniq.sort
    out.length == 1 && STORAGE_STATUS[out[0]] ? STORAGE_STATUS[out[0]] : out
  end

  # `value` of (bfload T UNIT PTR BOFF WIDTH): a read of the bit-field's own bits. Each must have been set: by a store of the bytes,
  # or by a bfstore of a bit-field that holds the bit.
  def bit_field_load(x, state)
    places = value(x[3], state)
    raise BorrowRefused, 'unknown pointer provenance' if places.empty?
    parts = bit_field_bytes(x[2], x[4], x[5])
    first = parts[0][0]
    with_alternatives(places) do
      places.each do |pl|
        p = first == 0 ? pl : project(pl, first)
        raise BorrowRefused, 'bit-field read through a dynamic index' if ranged?(p)
        # (the bytes' states are judged bit by bit below)
        unchecked = @bytes_unchecked
        @bytes_unchecked = true
        begin
          access(p, state, true, nil, parts.length)
        ensure
          @bytes_unchecked = unchecked
        end
        a = base_origin(p) == 'external' || base_origin(p) == 'eh' || owned_loan(base_origin(p)) ? nil : address(p)
        next unless a
        root = a[0]
        scalar_read_of_pointer(p, parts.length, state)
        # The bits may be unset (some), or are on every path (all), in one of the bytes.
        some = all = false
        parts.each do |i, m|
          off = a[1] + i - first
          described_bits(root, off, m)
          lacking = (state[byte_key(root, off)] || STORAGE_STATUS['dead']).map do |st|
            st == 'uninitialized' || (st.start_with?('bits:') && st[5..-1].to_i & m != m)
          end
          some = true if lacking.include?(true)
          all = true unless lacking.include?(false)
        end
        next unless some
        next if @assume && leaked?(root, state)
        # (with --lenient-init, as unset?: an error only where a byte's bits are unset on every path)
        next if !all && lenient_init?(root)
        raise BorrowRefused, 'read of bytes a string write may not have initialized' if str_window_cover?(root, a[1], parts.length, state)
        diagnostic('uninitialized', root + '[' + a[1].to_s + '..' + (a[1] + parts.length).to_s + ']')
      end
    end
    []
  end

  # (bfstore T UNIT PTR BOFF WIDTH VALUE): a write of the bit-field's own bits, which sets them whatever the unit's other bits are
  # (the read of the unit that the machine code makes is of bits it writes back unchanged, so it is no read of the program's).
  def bit_field_store(x, state)
    borrow_scalar_type!(x[1])
    raise BorrowRefused, 'pointer stored into a bit-field' unless value(x[6], state).empty?
    dest = value(x[3], state)
    raise BorrowRefused, 'store through an aliased destination' if dest.empty?
    parts = bit_field_bytes(x[2], x[4], x[5])
    first = parts[0][0]
    n = parts.length
    dest = dest.map { |pl| project(pl, first) }.uniq unless first == 0
    with_alternatives(dest) { dest.each { |p| access(p, state, false, nil, n) } }
    return state if dest.all? { |p| p == 'external' || owned_loan(p) } || dest == ['eh']
    raise BorrowRefused, 'store through external storage may escape a local address' if dest.any? { |p| %w[external eh].include?(base_origin(p)) || owned_loan(base_origin(p)) }
    if dest.any? { |p| ranged?(p) }
      # An element at a dynamic index: as a store there (store_form), it may have set bits of any element.
      raise BorrowRefused, 'store through an aliased destination' if dest.length > 1
      raise BorrowRefused, 'store through a dynamic index into memory of unknown extent' unless array_range(base_origin(dest[0]))
      root, lo, len, = array_range(base_origin(dest[0]))
      raise BorrowRefused, 'store through a dynamic index into drop-obligated storage' if drops_at(root).values.any? { |d| !d[:object] && d[:root] == root }
      raise BorrowRefused, 'bit-field of a local without a semantic layout' unless @layouts.bit_masks(@slot_info[root][2])
      forget_pointer_values(root, lo, len, state)
      maybe_set(root, lo, len, state)
      if lenient_init?(root)
        change_bytes(root, lo, len, state, 'maybe-set-bits') { |old| partial_bits?(old) ? (old + ['initialized']).uniq.sort : old }
      end
      return state
    end
    weak = dest.length > 1
    dest.each do |p|
      a = address(p)
      next unless a # ended storage or an expired loan, already diagnosed
      root = a[0]
      masks = parts.map { |i, m| [a[1] + i - first, m, described_bits(root, a[1] + i - first, m)] }
      check_marked_store(root, a[1], n, nil)
      raise BorrowRefused, 'store through an aliased destination into drop-obligated storage' if weak && drops_at(root).values.any? { |d| !d[:object] && d[:root] == root }
      track_drop_write(root, a[1], n, state, nil, p) unless weak
      drop_str_windows(root, a[1], n, state)
      forget_pointer_values(root, a[1], n, state)
      masks.each do |off, m, d|
        change_bytes(root, off, 1, state, "bits:#{m}:#{d}:#{weak}") do |old|
          now = bits_written(old, m, d)
          weak ? (old + now).uniq.sort : now
        end
      end
    end
    state
  end

  def form_value(x, state)
    case bh(x)
    when 'const'
      borrow_scalar_type!(x[1])
      bh(x[1]) == 'ptr' ? ['unknown'] : []
    when 'null'
      # A null pointer names no place: dereferencing a value that can only be
      # null is refused for lack of provenance, and a join adds nothing for it.
      raise BadIR, 'null form' unless x.length == 2 && bh(x[1]) == 'ptr'
      []
    when 'move-value', 'copy-value'
      raise BadIR, "#{bh(x)} form" unless x.length == 3
      borrow_scalar_type!(x[1])
      place = direct_place(x[2])
      raise BorrowRefused, 'value transfers require direct local slots or constant field offsets' unless place
      name, off = place
      raise BadIR, "value transfer refers to unknown slot #{name}" unless @slots[name]
      width = type_width(x[1])
      moving = bh(x) == 'move-value'
      track_drop_transfer(name, off, width, x[1], moving, state)
      access(project('local:' + name, off), state, true, moving ? 'exclusive' : nil, width)
      result = bh(x[1]) == 'ptr' ? record_loan_values(pointer_loaded(state[pointer_key(name, off, width)] || ['unknown'])) : []
      if moving
        drop_str_windows(name, off, width, state)
        change_bytes(name, off, width, state, 'move') { |old| old.map { |s| s == 'initialized' ? 'moved' : s }.uniq.sort }
      end
      result
    when 'borrow'
      id = bname(x[2])
      loan = @loans[id]
      record_loan_definition(id)
      loan_remade(id, state)
      @creating_loan = true
      access(project('local:' + loan[0], loan[3]), state, true, loan[1], loan[4], loan[5])
      @creating_loan = false
      deep_borrow(loan[0], loan[3], loan[4], loan[1] == 'exclusive', state)
      state['loan:' + id] = ['active']
      state['phase:' + id] = ['reserved'] if loan[1] == 'two-phase'
      ['loan:' + id]
    when 'reborrow'
      id = bname(x[2])
      return value(x[5], state) if @plain_reborrows[id]
      return several_reborrow(id, value(x[5], state), state) if @multi_reborrows.key?(id)
      loan = @loans[id]
      parent = loan[2]
      record_loan_definition(id)
      sources = value(x[5], state)
      allowed = ['loan:' + parent, 'expired:' + parent]
      raise BorrowRefused, 'reborrow source must preserve declared parent identity' if sources.empty? || sources.any? { |p| !allowed.include?(base_origin(p)) }
      loan_remade(id, state)
      if loan[1] != 'shared' && @loans[parent][1] == 'shared'
        # Through an argument region the place is the region's, so that summary inference blames the argument's mode.
        diagnostic('exclusive-reborrow-of-shared', @regions.values.any? { |r| r[:name] == parent } ? parent + ' (' + id + ')' : id)
      end
      with_alternatives(sources) do
      sources.each do |p|
        raise BorrowRefused, 'reborrow through a dynamic index' if ranged?(p)
        a = address(p)
        raise BorrowRefused, 'reborrow source offset does not match its declared range' if a && a[1] != loan[3]
        @creating_loan = true
        access(p, state, true, loan[1], loan[4], loan[5])
        @creating_loan = false
        deep_borrow(loan[0], loan[3], loan[4], loan[1] == 'exclusive', state)
      end
      end
      state['loan:' + id] = ['active']
      state['phase:' + id] = ['reserved'] if loan[1] == 'two-phase'
      ['loan:' + id]
    when 'offset'
      raise BadIR, 'offset form' unless x.length == 3
      delta = constant_offset(x[2])
      value(x[1], state).map { |p| project(p, delta) }.uniq
    when 'index'
      raise BadIR, 'index form' unless x.length == 4
      size = constant_offset(x[3])
      bases = value(x[1], state)
      raise BorrowRefused, 'pointer arithmetic requires place projections' if bases.empty?
      if bh(x[2]) == 'const'
        raise BadIR, 'index constant form' unless x[2].length == 3
        delta = constant_offset(x[2][2]) * size
        bases.map { |p| project(p, delta) }.uniq
      else
        raise BorrowRefused, 'pointer-valued index' unless value(x[2], state).empty?
        bases.map { |p| virtual_base_projection(p) || ranged(p) }.uniq
      end
    when 'tag-of'
      # The tag mrustc's cleanup of a partly moved enum tests (monomir-to-pathb's drop_switch?): no use of the value, whose
      # moved part may hold the tag's bytes.
      raise BadIR, 'tag-of form' unless x.length == 3 && @deep_borrows && bh(x[1]) != 'ptr'
      borrow_scalar_type!(x[1])
      value(x[2], state)
      []
    when 'bitcast'
      v = value(x[2], state)
      raise BorrowRefused, 'pointer cast without provenance' if bh(x[1]) == 'ptr' && v.empty?
      raise BorrowRefused, 'pointer-to-integer cast' if bh(x[1]) != 'ptr' && !v.empty?
      v
    when 'call-borrow'
      apply_call(['call', x[1], x[4]] + x.drop(5), state, bname(x[2]))
    when 'call'
      apply_call(x, state)
    else
      # Arithmetic on addresses would erase provenance. Restrict this first
      # increment to scalar arithmetic and conversions on non-pointer values (scalar_value).
      if bh(x) == 'pdiff'
        # (pdiff A B SIZE): the element distance of two pointers. Like a comparison it reads no memory, and its result
        # is an integer with no provenance; the operands are uses of the pointers (their loans must be live then).
        raise BadIR, 'pdiff form' unless x.length == 4
        x[1, 2].each { |v| value(v, state) }
        raise BorrowRefused, 'pdiff size carries pointer provenance' unless value(x[3], state).empty?
        return []
      end
      if bh(x) == 'p2i'
        # (p2i TYPE PTR): the address of external memory as an integer (a hash or an ordering of a GC object's pointer).
        # A scalar carries no provenance, and no i2p is accepted, so an integer never becomes a pointer again here; but
        # the integer of a local's address stored where unchecked code reads it back is exactly what the escape rule
        # keeps out of external memory. Only external memory, and a pointer with no provenance (null), converts.
        raise BadIR, 'p2i form' unless x.length == 3
        value(x[2], state).each do |p|
          raise BorrowRefused, 'expression p2i' unless p == 'external'
        end
        return []
      end
      # A bit-field: of external memory, a scalar that no layout is needed for, since nothing of that memory is tracked;
      # of a local or an argument, the bits its layout describes (bit_field_load).
      return bit_field_load(x, state) if bh(x) == 'bfload' && x.length == 6
      raise BorrowRefused, "expression #{bh(x)}"
    end
  end

  FORM_LENGTHS = {'join'=>[1], 'function-exit'=>[1], 'drop-live'=>[2], 'drop-state'=>[2], 'drop-state-if-live'=>[2], 'drop-vacant'=>[2, 3], 'variant-is'=>[3], 'drop-maybe'=>[2], 'unreachable'=>[1], 'trap'=>[1], 'barrier'=>[1], 'fence'=>[1], 'decl'=>[3], 'scope-end'=>[2],
                  'block-end'=>[2],
                  'let'=>[4], 'set'=>[3, 4], 'store'=>[4], 'return'=>[1,2],
                  'condition'=>[2], 'eval'=>[2], 'nonnull'=>[2], 'bounds'=>[3], 'rref-arg'=>[2], 'loan-end'=>[2], 'zero-fill'=>[3], 'copy'=>[4, 5], 'move'=>[3, 4], 'readonly'=>[2]}.freeze

  # With --assume-calls a statement that the checker cannot follow (a call without a contract, above all) refuses no function: it
  # is taken as opaque, one that may do anything to the memory it can reach, and the rest of the function is checked. What is
  # reported then holds whatever the statement did (docs/notes/pathb-borrowck.md, "Calls without a contract").
  ASSUME_MAX_NODES = 20_000 # statements: a larger function that has one is refused
  ASSUMED_FORMS = %w[let set eval condition nonnull bounds store zero-fill copy return bfstore bfstore.v store.v asm-block vastart].freeze

  # The function has a statement that cannot be checked (see step).
  def refuse_large
    raise BorrowRefused, "too large (#{@statements} statements) to check with a call that has no contract" if @statements > ASSUME_MAX_NODES
  end

  def step(x, state)
    return transfer(x, state) unless @assume
    kept = @errors.length
    begin
      out = transfer(x, state)
    rescue BorrowRefused => e
      raise unless ASSUMED_FORMS.include?(bh(x))
      # (one function of a generated or a very large source would take longer than the rest of the build of its file)
      raise if @statements > ASSUME_MAX_NODES
      @errors = @errors[0, kept]
      reason = @no_contract && e.message.include?('contracts') ? "a call of #{@no_contract}, which has no contract" : e.message
      apart = assume_statement(x, state)
      @assumed ||= reason unless apart
      return state
    end
    @leaks_seen && out ? leaks_after(x, out) : out
  end

  # A local whose address code that is not checked may hold (leak:SLOT): such code may write it at any later call, so what it holds
  # is not known after one, and a read of it is no read of an unset variable. Its lifetime is still the declaration's.
  def leak_key(root)
    (@leak_keys ||= {})[root] ||= "leak:#{@slot_info[root][0]}".freeze
  end

  def leaked?(root, state)
    @leaks_seen && state.key?(leak_key(root))
  end

  # The call in the statement X, or nil.
  def call_in(x)
    return nil unless x.is_a?(Array)
    return x if bh(x) == 'call' || bh(x) == 'call-borrow'
    x.each do |y|
      c = y.is_a?(Array) ? call_in(y) : nil
      return c if c
    end
    nil
  end

  # The pointer values of the registers and the local addresses that X names.
  def named_values(x, state, out = [])
    if x.is_a?(IRSym)
      out << ('local:' + x.name) if x.sig == '$' && @slot_info[x.name]
    elsif x.is_a?(String) && !x.is_a?(IRStr)
      out.concat(state[value_key(x)] || []) if x.start_with?('%')
    elsif x.is_a?(Array)
      x.each { |y| named_values(y, state, out) }
    end
    out
  end

  def value_root(v)
    b = base_origin(v)
    return nil unless b.start_with?('local:', 'loan:', 'owned:')
    root = storage(b)
    root && @slot_info[root] ? root.to_s : nil
  end

  # Marks the ROOTS, and every local that a pointer in one of them may point to, at any depth.
  def leak(roots, state)
    work = roots.dup
    until work.empty?
      root = work.pop
      next if leaked?(root, state) && slot_pointer_values(root, state) == UNKNOWN_VAL
      seen = leaked?(root, state)
      @leaks_seen = true
      state[leak_key(root)] = ['$' + root]
      held = slot_pointer_values(root, state).filter_map { |v| value_root(v) }.uniq
      work.concat(seen ? held.reject { |r| leaked?(r, state) } : held)
    end
  end

  # Code that is not checked ran: it may have written each leaked local.
  def forget_leaked(state)
    state.keys_of('leak').each do |key|
      (state[key] || []).each do |v|
        next unless v.start_with?('$')
        root = v[1..-1]
        width = @slot_info[root][1]
        drop_str_windows(root, 0, width, state)
        forget_sym(root, 0, width, state) if @track_syms
        prefix = ((@ptr_prefixes ||= {})[root] ||= "pointer:#{@slot_info[root][0]}:".freeze)
        state.keys_in(prefix).each { |k| state[k] = UNKNOWN_VAL }
      end
    end
  end

  # The statement X, which was refused, as opaque: its effects may have been applied in part. True for a call that can reach no
  # local: it is given none's address, nor a pointer of unknown value, and none's was given away before. What it does changes
  # nothing that is known of the function's locals, so the function is checked whole all the same.
  def assume_statement(x, state)
    apart = false
    @creating_loan = @taking_address = @header_read = @bytes_unchecked = @uninit_refuses = false
    @elem_new = @own_range_loans = @copied_elems = @success_pending = nil
    call = call_in(x)
    if call
      args = call.drop(bh(call) == 'call' ? 3 : 5)
      # a callee that is a value, not a name, is used too
      callee = bh(call) == 'call' ? call[2] : call[4]
      values = named_values([callee], state) + args.flat_map { |a| named_values(a, state) }
      record_loan_values(values)
      # No callee can use storage that is gone: a call given a pointer to it is an error whatever it does.
      values.each { |v| diagnostic('use-after-scope', base_origin(v)[6..-1]) if base_origin(v).start_with?('ended:') }
      roots = values.filter_map { |v| value_root(v) }.uniq
      apart = %w[let set eval condition].include?(bh(x)) && values.all? { |v| v == 'external' } && state.keys_of('leak').empty?
      if direct_callee(call)
        take_buffers(call, args.map { |a| named_values(a, state).filter_map { |v| (r = value_root(v)) && [r, 0, @slot_info[r][1]] } }, state)
      end
      leak(roots, state)
      forget_leaked(state)
      # It may have made a new object where one was destroyed.
      callee = direct_callee(call).to_s
      roots.each { |r| member_of?(callee, r) ? revive(r, state) : remake(r, state) if object_slot?(r) }
      if bh(call) == 'call-borrow' && @loans[bname(call[2])]
        state['loan:' + bname(call[2])] = ['inferred-ended']
      end
    end
    case bh(x)
    when 'store', 'zero-fill', 'copy', 'bfstore', 'bfstore.v', 'store.v', 'asm-block', 'vastart'
      # What it wrote may be any of the places it names, and the pointers it stored may be anywhere.
      leak(named_values(x.drop(1), state).filter_map { |v| value_root(v) }.uniq, state)
      forget_leaked(state)
    when 'let', 'set'
      pointer = x.length == 4 ? bh(x[2]) == 'ptr' : (@register_types[x[1]] || []).any? { |t| bh(t) == 'ptr' }
      # (the result of a call that can reach no local points to none)
      state[value_key(x[1])] = pointer ? (apart ? ['external'] : UNKNOWN_VAL) : []
      state.delete('sym:' + x[1]) if @track_syms
      leak_contents(x[-1], state) if pointer && !call
    end
    apart
  end

  # A pointer of unknown value came of X: it may be any that the locals X reads hold.
  def leak_contents(x, state)
    values = named_values(x, state)
    held = values.flat_map { |v| (r = value_root(v)) ? slot_pointer_values(r, state) : [] }
    leak((values.reject { |v| v.start_with?('local:') && bh(x) == 'load' } + held).filter_map { |v| value_root(v) }.uniq, state)
  end

  # Before the call X: the pointers into the containers whose elements it moves away name memory that lives on. Gives [entry, the loan
  # of the new owner or nil] for each entry of STATE that held one, 'unknown' until give_buffers.
  def take_buffers(x, args, state)
    return nil if @owned_src_loans.empty? || !@layouts.lenient_init || @layouts.rust
    name = x[2].name
    takes = TakesBuffer.of(name)
    return nil if takes.empty?
    kind = TakesBuffer.kind(name)
    out = []
    takes.each_key do |i|
      places = args[i] || []
      ids = {}
      @owned_src_loans.each_key do |id|
        loan = @loans[id]
        ids[id] = true if places.any? { |root, off, width| root == loan[0] && overlaps(off, width, loan[3], loan[4]) }
      end
      next if ids.empty?
      to = kind == 'swap' ? 1 - i : 0
      holds = !kind && i == 1 && (TakesBuffer.holder?(name) || TakesBuffer::NEST_PUSH.match?(name))
      id = (kind || holds) && (@moved_to[x.object_id] || {})[to]
      id = nil unless id && args[to] && args[to].length == 1 && args[to][0][0] == @loans[id][0] && args[to][0][1] == @loans[id][3]
      gone = lambda { |p| ids[owned_loan(base_origin(p))] }
      buckets_holding(ids.keys.map { |l| 'loan:' + l }).each do |bucket|
        (state.bucket(bucket) || {}).keys.each do |entry|
          next unless entry.start_with?('value:', 'pointer:') && state[entry].any? { |p| gone.call(p) }
          state[entry] = state[entry].map { |p| gone.call(p) ? 'unknown' : p }.uniq.sort
          out << [entry, id]
        end
      end
    end
    out
  end

  def give_buffers(taken, state)
    taken.each do |entry, id|
      next unless id && state[entry] && state[entry].include?('unknown')
      unless state['loan:' + id] == ['active']
        state['loan:' + id] = ['active']
        record_loan_definition(id)
      end
      state[entry] = (state[entry] - ['unknown'] + ["owned:#{id} @#{@loans[id][3]}+#{@loans[id][4]}"]).uniq.sort
    end
  end

  # Placement new in the storage of the local ROOT, whose object was destroyed: the local has an object again, to be destroyed as before.
  def remake(root, state)
    return unless object_slot?(root)
    revive(root, state)
    drops_at(root).each_key { |id| state[drop_key(id)] = state[drop_key(id)].map { |f| f == 'dropped' ? 'live' : f }.uniq.sort }
  end

  # Whether NAME is a member, but no constructor, of the class of the local ROOT.
  def member_of?(name, root)
    ty = unconst(@slot_info[root][2])
    return false unless bh(ty) == 'struct' && ty[1].is_a?(IRStr) && !constructor_name?(name)
    ty = ty[1].to_s
    ty = ty.start_with?('_Z') ? ty[2..-1].delete_prefix('N') : ty.length.to_s + ty
    ty = ty[0...-1] if ty.end_with?('E') && @slot_info[root][2][1].to_s.start_with?('_ZN')
    %w[_ZN _ZNK _ZNR _ZNO _ZNKR _ZNKO].any? { |p| name.start_with?(p + ty) }
  end

  def revive(root, state)
    change_bytes(root, 0, @slot_info[root][1], state, 'revive') { |old| old.map { |s| s == 'dropped' ? 'initialized' : s }.uniq.sort }
  end

  # After a statement that was followed, once a local's address has leaked: whether it may have written that local.
  def leaks_after(x, state)
    case bh(x)
    when 'store', 'copy'
      return state if bh(x) == 'store' && bh(x[1]) != 'ptr'
      forget_leaked(state) if outside?(x[2], state)
    when 'let', 'set', 'eval', 'condition', 'nonnull'
      return state unless (call = call_in(x))
      name = direct_callee(call)
      summary = name && @call_effects.lookup(name)
      forget_leaked(state) if summary && (summary[:open] || call.drop(3).any? { |a| outside?(a, state) })
    end
    state
  end

  def outside?(x, state)
    named_values(x, state).any? { |v| v == 'external' || v == 'unknown' }
  end

  def transfer(x, state)
    @cur_loc = @locs[x.object_id]
    sizes = FORM_LENGTHS[bh(x)]
    raise BadIR, "#{bh(x)} form" if sizes && !sizes.include?(x.length)
    case bh(x)
    when 'join', 'unreachable', 'trap', 'barrier', 'fence', 'loc', 'eh-state', 'eh-inline-begin', 'eh-inline-end', 'eh-state-outer', 'block-end'
      # Locations are preserved in input; diagnostics currently identify functions and slots. The exception states of
      # the tables mode are read when the CFG is built (eh_tables_setup).
      state
    when 'let', 'set'
      # (set %N OPERAND) reassigns a register its (let ...) typed.
      borrow_scalar_type!(x[2]) if x.length == 4
      @success_pending = nil
      v = value(x[-1], state)
      raise BadIR, 'register destination' unless x[1].is_a?(String) && x[1].start_with?('%')
      state[value_key(x[1])] = v
      leak_contents(x[-1], state) if @assume && v.include?('unknown')
      if @track_syms
        sym = sym_value(x[-1], state)
        sym ? state['sym:' + x[1]] = [sym] : state.delete('sym:' + x[1])
      end
      success_record(x[1], state) if @success_pending && bh(x) == 'let' && @success_calls.key?(x[1])
      @success_pending = nil
      success_implies(x, state) unless @success_calls.empty?
      state
    when 'condition', 'eval', 'nonnull'
      value(x[1], state)
      state
    when 'drop-live', 'drop-state', 'drop-state-if-live', 'drop-vacant', 'drop-maybe'
      drop_event(x, state)
    else
      transfer_form(x, state)
    end
  end

  # `transfer` of the rarer statements (see scalar_value): the state after X, or nil where no path goes on. The forms whose work
  # has blocks are methods of their own (store_form and those after it): a method with a block has its frame on the heap in the
  # native build, and this one runs for each statement.
  def transfer_form(x, state)
    case bh(x)
    when 'function-exit'
      check_eh_stack(state)
      check_contract_exit(state) if @summary
      check_pending_drops(state)
    when 'variant-is'
      return variant_is(x, state)
    when 'assume-flag'
      # A flag known to hold the other constant on every path (a conditional temporary made on every path, stored 1 just
      # before its guarded destructor): this arm is no path, so nothing flows into it.
      known = state['flag:' + x[1]]
      return nil if known && known.length == 1 && %w[0 1].include?(known[0]) && known[0] != x[2]
      guard_assume(x[1], x[2], state)
    when 'assume-implied', 'assume-implied-zero'
      assume_implied_form(x, state)
    when 'assume-null'
      assume_null_form(x, state)
    when 'array-filled'
      # (array-filled NAME BYTES): the exit of a counted loop that stored each of the elements in those bytes (counted_fill).
      # Only bytes that were stored or not yet set become set: one that ended, was moved or dropped stays so.
      change_bytes(x[1], 0, x[2], state, 'loop-filled') do |old|
        old.all? { |v| v == 'initialized' || v == 'uninitialized' } ? STORAGE_STATUS['initialized'] : old
      end
    when 'assign-whole'
      assign_whole_form(x, state)
    when 'through-mut'
      # (through-mut ADDR): the `&mut` stored at ADDR is written through, which needs the place that holds it to itself: a loan
      # of that place, a shared one too, conflicts. Reading the reference there is a statement of its own.
      raise BadIR, 'through-mut form' unless x.length == 2
      exclusive_use(value(x[1], state), 8, state)
    when 'may-hold'
      may_hold_form(x, state)
    when 'approximate'
      @approximate = x[1] == '1'
    when 'let-go'
      # (let-go ADDR): the drop of a Vec<&T> forgets the reference stored there. That uses no reference (#[may_dangle]).
      raise BadIR, 'let-go form' unless x.length == 2
      @dropping = true
      state = transfer(LET_GO + [x[1], NULL_POINTER], state)
      @dropping = false
    when 'infer-intact'
      # (infer-intact): for summary inference (SummaryInference#intact_pointers).
    when 'result-sources'
      result_sources_form(x, state)
    when 'readonly'
      readonly_form(x, state)
    when 'decl'
      raise BadIR, 'decl form' unless x.length == 3 && %w[val ref param temp].include?(x[2])
      k = key(x[1])
      if k && k.start_with?('slot:')
        name = k[5..-1]
        raise BadIR, "undeclared slot #{name}" unless @slots[name]
        check_pending_drops(state, name)
        reset_storage(name, state, 'uninitialized')
        reset_drop_flags(name, state, 'vacant')
      end
    when 'enter-scopes'
      enter_scopes_form(x, state)
    when 'scope-end'
      scope_end_form(x, state)
    when 'loan-end'
      loan_end_form(x, state)
    when 'store', 'zero-fill'
      return store_form(x, state)
    when 'return'
      return_form(x, state)
    when 'copy', 'move'
      copy_memory(x, state, bh(x) == 'move')
    when 'bounds'
      raise BorrowRefused, 'pointer-valued index' unless value(x[1], state).empty?
      value(x[2], state)
    when 'rref-arg'
      # A C++ rvalue-reference argument is a reference argument like any other: the callee's summary says what it does
      # to the source, which stays a live object that its destructor still ends. It is not an ownership move.
    else
      return state if @assume && %w[likely unlikely].include?(bh(x))
      return bit_field_store(x, state) if bh(x) == 'bfstore' && x.length == 7 # (as bfload)
      raise BorrowRefused, "statement #{bh(x)}"
    end
    state
  end

  def assume_implied_form(x, state)
    flags = state[(bh(x) == 'assume-implied' ? 'implies:' : 'impliesz:') + x[1]]
    flags.each { |flag| guard_assume(flag, '1', state) } if flags && flags != ['#false']
  end

  def assume_null_form(x, state)
    # The pointers a test found null (null_arms): they name no place here.
    x.drop(1).each do |s|
      key = s.is_a?(IRSym) ? pointer_key(s.name, 0, 8) : 'value:' + s
      state[key] = state[key].select { |v| v == 'external' || v == 'unknown' } if state[key]
    end
  end

  def assign_whole_form(x, state)
    # (assign-whole $"x"): the stores after this one, of its fields, assign the whole local.
    raise BadIR, 'assign-whole form' unless x.length == 2 && x[1].is_a?(IRSym) && @slot_info[x[1].name]
    root = x[1].name
    state.delete(linger_key(root))
    prefix = "pointer:#{@slot_info[root][0]}:"
    state.keys_in(prefix).each { |key| state[key] = [] }
  end

  def may_hold_form(x, state)
    # (may-hold DEST SOURCE...): the signature of the function called lets it leave the references SOURCE in DEST (or make its
    # result, DEST, of them), whatever its body does: their loans are needed while what DEST names is used. DEST is (at "SLOT") or
    # (behind "SLOT"), what the pointer in the slot refers to. SOURCE is the pointer at an offset of either, or all of them.
    raise BadIR, 'may-hold form' unless x.length > 2 && x.drop(1).all? { |s| %w[at behind].include?(bh(s)) && s[1].is_a?(IRStr) }
    values = held_values_of(x.drop(2), state)
    # (a parameter's loan has no end in the body)
    values = values.reject { |v| (b = base_origin(v)).start_with?('loan:') && @regions.values.any? { |r| r[:name] == b[5..-1] } }
    # With an offset, (behind "SLOT" OFF), the pointer there may be any of them from here on, or what it was: a Cell's `set`.
    held_places(x[1], state).each do |root, off, _width|
      if x[1][2] && x[1][2] != 'all' && @regions.values.none? { |r| r[:name] == root }
        key = pointer_key(root, off + @layouts.number(x[1][2]), 8)
        state[key] = ((state[key] || ['unknown']) + values).uniq
      end
      linger(root, values, state)
    end unless values.empty?
  end

  def result_sources_form(x, state)
    # (result-sources %N...): the parameters a reference result may borrow from, by the function's signature (a Rust
    # function's lifetimes). Summary inference makes each a source of the result and reports a body that returns a
    # borrow of any other (SummaryInference#declared_sources).
    raise BadIR, 'result-sources form' unless x.drop(1).all? { |r| r.is_a?(String) && @params.any? { |p| p[0] == r && p[2] } }
  end

  def readonly_form(x, state)
    # (readonly %N): the parameter is a pointer the function never writes through (a Rust `&T`). Summary
    # inference gives it read-only modes; a summary verified against the body enforces that.
    raise BadIR, 'readonly form' unless x[1].is_a?(String) && @params.any? { |p| p[0] == x[1] && p[2] }
  end

  def enter_scopes_form(x, state)
    # A jump into the scope of the variables X[1..] (enter_scopes): one that was not declared is alive from here on, with no value.
    x.drop(1).each do |name|
      next unless (0...@slot_info[name][1]).all? { |i| state[byte_key(name, i)] == ['dead'] }
      reset_storage(name, state, 'uninitialized')
      reset_drop_flags(name, state, 'vacant')
    end
  end

  def scope_end_form(x, state)
    k = key(x[1])
    k = 'slot:' + @byval[k] if k && @byval[k] # (scope-end %N) ends a by-value parameter's copy
    raise BadIR, 'scope-end requires a local slot' unless k && k.start_with?('slot:')
    name = k[5..-1]
    raise BadIR, "unknown local slot #{name}" unless @slots[name]
    check_pending_drops(state, name)
    reset_storage(name, state, 'dead', false)
    reset_drop_flags(name, state, 'dead')
    # A new lifetime in this slot cannot revive pointers from the old one.
    origins = ['local:' + name]
    loans_at(name).each do |id, loan|
      next unless loan[0] == name
      record_loan_definition(id)
      diagnostic('scope-end-with-loan', id, id) if state['loan:' + id].include?('active')
      origins << 'loan:' + id
      state['loan:' + id] = ['ended']
    end
    end_lingering(state, origins, 'ended:' + name) if @deep_borrows
    invalidate_pointers(state, origins, 'ended:' + name)
  end

  def loan_end_form(x, state)
    raise BadIR, 'loan-end form' unless x[1].is_a?(IRStr)
    id = bname(x[1])
    raise BadIR, "unknown loan #{id}" unless @loans.key?(id)
    raise BadIR, "contract argument loan #{id} cannot end inside the call" if contract_loan?(id)
    record_loan_definition(id)
    status = state['loan:' + id]
    valid = status == ['active'] || (@infer_loan_ends && status.all? { |s| ['active', 'inferred-ended'].include?(s) })
    diagnostic('inactive-loan', id) unless valid
    descendants(id).each do |child|
      record_loan_definition(child)
      diagnostic('loan-end-with-child', id) if state['loan:' + child].include?('active')
      state['loan:' + child] = ['ended']
      invalidate_pointers(state, ['loan:' + child], 'expired:' + child)
    end
    state['loan:' + id] = ['ended']
    invalidate_pointers(state, ['loan:' + id], 'expired:' + id)
  end

  def store_form(x, state)
    if bh(x) == 'store' && x[2].is_a?(IRSym) && x[2].sig == '$' && @guard_flags.key?(x[2].name)
      state['flag:' + x[2].name] = [x[3][2]] # a constant 0 or 1 (guard_flags_setup)
      guard_shadow_drop(x[2].name, state)
    end
    zero = bh(x) == 'zero-fill'
    borrow_scalar_type!(x[1]) unless zero
    width = zero ? constant_offset(x[1]) : type_width(x[1])
    raise BadIR, 'negative zero-fill length' if width < 0
    v = zero ? nil : value(x[3], state)
    stored_sym = @track_syms && !zero && SYM_INTS[x[1]] ? sym_value(x[3], state) : nil
    return state if eh_region?(x[2]) && !zero
    if !zero && eh_top?(x[2]) && bh(x[1]) == 'ptr'
      # Pushing or popping a frame of EDG's exception-handling stack.
      raise BorrowRefused, 'exception-stack entry of unknown provenance' if v.empty? || v.include?('unknown')
      state['value:@eh'] = v
      return state
    end
    dest = value(x[2], state)
    apply = lambda do |s|
      next weak_store(dest, width, nil, s) if dest.length > 1
      a = address(dest[0])
      write_memory(a[0], a[1], width, s)
    end
    if !zero && bh(x[1]) != 'ptr' && interior_write?(dest, width, state, &apply)
      with_alternatives(dest) { dest.each { |p| access(p, state, true, nil, width) } }
      return state
    end
    with_alternatives(dest) { dest.each { |p| access(p, state, false, nil, width) } }
    if dest.all? { |p| p == 'external' || owned_loan(p) } || dest == ['eh']
      # External memory and the exception object are not tracked; only a local address can escape into them.
      if v && v.any? { |p| p != 'external' && !(p == 'eh' && dest == ['eh']) }
        raise BorrowRefused, 'store into the exception object may escape a local address' if dest == ['eh']
        raise BorrowRefused, 'store through external storage may escape a local address'
      end
      return state
    end
    raise BorrowRefused, 'store through external storage may escape a local address' if dest.any? { |p| %w[external eh].include?(base_origin(p)) || owned_loan(base_origin(p)) }
    raise BorrowRefused, 'store through an aliased destination' if dest.empty?
    return weak_store(dest, width, !zero && bh(x[1]) == 'ptr' ? v : nil, state) if dest.length > 1
    if ranged?(dest[0])
      raise BorrowRefused, 'pointer store through a dynamic index' if !zero && bh(x[1]) == 'ptr'
      raise BorrowRefused, 'store through a dynamic index into memory of unknown extent' unless array_range(base_origin(dest[0]))
      root, lo, n, = array_range(base_origin(dest[0]))
      raise BorrowRefused, 'store through a dynamic index into drop-obligated storage' if drops_at(root).values.any? { |d| !d[:object] && d[:root] == root }
      forget_pointer_values(root, lo, n, state)
      maybe_set(root, lo, n, state)
      return state
    end
    a = address(dest[0])
    return state unless a
    check_marked_store(a[0], a[1], width, !zero && bh(x[1]) == 'ptr' ? v : nil)
    if v && @regions.values.any? { |r| r[:name] == a[0] }
      raise BorrowRefused, 'store of unknown pointer provenance into argument memory' if v.include?('unknown')
      check_escape(a[0], a[1], v)
    end
    track_drop_write(a[0], a[1], width, state, zero ? nil : x[1], dest[0])
    write_memory(a[0], a[1], width, state, !zero && bh(x[1]) == 'ptr' ? v : nil)
    # the variable holds the stored value, when it is a known one (sym_value), until the next write of it
    state[sval_key(a[0], a[1], width)] = [stored_sym] if stored_sym && sval_slot(x[2]) == [a[0], a[1]]
    state
  end

  def return_form(x, state)
    @returned = true
    check_eh_stack(state)
    refs = x[1] ? value(x[1], state) : []
    raise BorrowRefused, 'return with unknown pointer provenance' if refs.include?('unknown')
    if @summary
      check_contract_return(refs)
      check_contract_exit(state, true, x[1])
    end
    refs.each do |p|
      next if p == 'external'
      raise BorrowRefused, 'returning the address of an exception object' if p == 'eh'
      # Argument pointers are checked against the returned alias contract.
      next if @regions.values.any? { |r| r[:name] == storage(p) }
      # Memory a by-value parameter's copy refers to (an initializer_list's backing array) belongs to the caller, so
      # a pointer to it may outlive the copy: not an error, and not checked.
      own = owned_loan(p)
      raise BorrowRefused, 'returning memory that a by-value parameter refers to' if own && @loans[own] && @byval_regs.values.include?(@loans[own][0].to_s)
      raise BorrowRefused, 'returning memory that a by-value parameter refers to' if p.start_with?('expired:') && @loans[p[8..-1]] && @byval_regs.values.include?(@loans[p[8..-1]][0].to_s)
      if p.start_with?('expired:')
        diagnostic('inactive-loan', p[8..-1])
      else
        diagnostic('return-local-address', base_origin(p).start_with?('ended:') ? base_origin(p)[6..-1] : storage(p))
      end
    end
    check_pending_drops(state)
  end

  def initial_state
    initial = BorrowState.new(@state_keys ||= BorrowKeys.new(@slot_keys.names))
    @slots.each_key { |s| reset_storage(s, initial, 'dead') }
    @drops.each_key { |id| initial[drop_key(id)] = ['dead'] }
    @params.each do |p, name, pointer|
      initial['value:' + p] = pointer ? ['external'] : []
      if @byval[p]
        reset_storage(@byval[p], initial, 'initialized')
        initial['value:' + p] = ['local:' + @byval[p]]
      end
      if @slots[name]
        reset_storage(name, initial, 'uninitialized')
        reset_drop_flags(name, initial, 'vacant')
      end
    end
    EH_SLOTS.each { |s| reset_storage(s, initial, 'uninitialized') if @slots[s] }
    @loans.each_key { |id| initial['loan:' + id] = ['inactive'] }
    @loans.each { |id, loan| initial['phase:' + id] = ['reserved'] if loan[1] == 'two-phase' }
    initial['value:@eh'] = ['external']
    @regions.each do |reg, r|
      name = r[:name]
      if r[:mode] == 'init'
        set_storage(name, 'uninitialized', initial)
      elsif r[:required].length == r[:width] && r[:required].uniq.length == r[:width]
        set_storage(name, 'initialized', initial)
      else
        slot, size = @slot_info[name]
        initial.set_bucket(@slot_keys.byte(slot, 0), @slot_keys.partial(slot, size, r[:required]))
      end
      if r[:mode] == 'consume'
        initial['value:' + reg] = ['local:' + name]
        initial[drop_key(name)] = ['live']
      else
        initial['value:' + reg] = ['loan:' + name]
        initial['loan:' + name] = ['active']
      end
    end
    @loaded_regions.each { |name, (root, off)| initial[pointer_key(root, off, 8)] = ['loan:' + name] }
    (@summary ? @summary[:outside] : []).each do |k|
      reg = @params[k][0]
      root = @regions[reg] ? @regions[reg][:name] : @byval[reg]
      @layouts.outside_offsets(@slot_info[root][2]).each { |off| initial[pointer_key(root, off, 8)] = ['external'] }
    end
    @byval_external.each { |root, off| initial[pointer_key(root, off, 8)] = ['external'] }
    # (a success call that has not run has not succeeded: a path that never reaches it joins as one where its flag is 0, so
    # `stat(a, &x) == 0 && stat(b, &y) == 0 && ...` keeps the second call's states past the join of the first test's arms)
    @guard_flags.each_key { |flag| initial['flag:' + flag] = flag.start_with?('succ:') ? FLAG_ZERO : FLAG_UNKNOWN }
    initial
  end

  def contract_loan?(id)
    @regions.values.any? { |r| r[:name] == id && r[:mode] != 'consume' }
  end

  # The loans that the node ID needs no more end, in STATE, which comes to it from the node FROM. The active loans of a state at a
  # node are ones that the node needs, so those that end are the ones FROM needed and ID does not, or were made since.
  def expire_dead_loans(state, from, id)
    needed = @needed[id]
    pair = from * @nodes.length + id
    gone = @needed[from].equal?(needed) ? NO_LOANS : ((@gone_loans ||= {})[pair] ||= (@needed[from] - needed).map { |l| 'loan:' + l })
    set = state.take_loans_set
    (set.empty? ? gone : gone + set).each do |key|
      status = state[key]
      next unless status&.include?('active')
      loan = key[5..-1]
      next if needed.include?(loan) || contract_loan?(loan)
      state[key] = status.map { |s| s == 'active' ? 'inferred-ended' : s }.uniq.sort
      invalidate_pointers(state, [key], 'expired:' + loan)
    end
    state.take_loans_set
    state
  end

  NO_LOANS = [].freeze
  UNKNOWN_VAL = ['unknown'].freeze

  def join_states(old, edge)
    return old if old.equal?(edge)
    merged = nil
    # Missing register definitions cannot acquire provenance from just
    # one predecessor. Slot entries exist on every path.
    differing = old.differing(edge)
    edge.share
    differing.each do |id|
      next if @state_keys.guard?(id) # guard_shadow_join makes those
      a = old.bucket(id)
      r = join_buckets(id, a, edge.bucket(id))
      next if r.equal?(a)
      merged ||= old.dup
      merged.put_bucket(id, r)
    end
    return merged || old if @guard_flags.empty? && @success_calls.empty?
    merged ||= old.dup
    guard_shadow_join(old, edge, merged, differing) unless @guard_flags.empty?
    join_implies(old, edge, merged) unless @success_calls.empty?
    merged
  end

  # The join of the bucket ID of two states: A or B itself where that is what it holds, so that states that agree again share
  # it. A change that a loop makes is joined with the same old bucket at every later block of the function, so the results are kept.
  def join_buckets(id, a, b)
    a ||= NOTHING_AT
    b ||= NOTHING_AT
    if a.empty? || b.empty?
      return a if a.empty? && b.empty?
    else
      kept = (@joined_buckets[a.object_id] ||= {})[b.object_id]
      return kept[0] if kept
    end
    r = {}
    changed = false
    a.each do |k, v|
      j = join_values(k, v, b[k] || UNKNOWN_VAL)
      changed = true unless j.equal?(v) || j == v
      r[k] = j
    end
    b.each do |k, v|
      next if a.key?(k)
      changed = true
      r[k] = join_values(k, UNKNOWN_VAL, v)
    end
    if !changed
      r = a
    elsif r == b && r.keys == b.keys
      r = b
    else
      r.each_value { |values| @state_keys.note(id, values) }
    end
    # (A and B are kept too: their IDs stay their own)
    @joined_buckets[a.object_id][b.object_id] = [r, a, b] unless a.empty? || b.empty?
    r
  end

  # The join of one entry. Most entries hold one value that both sides agree on, or a join's result (frozen) that
  # the edge passed on unchanged: those need no sorting or widening again (a large function, such as a loop over
  # iterators, has hundreds of entries joined at every edge).
  def join_values(k, a, b)
    return a if a.equal?(b)
    return a if a.length == 1 && b.length == 1 && a[0] == b[0]
    return a if a.frozen? && a == b
    return a if a.frozen? && b.all? { |v| a.include?(v) } # a join's result already holds b: sorted, widened
    if a.length == 1 && b.length == 1 && !k.start_with?('value:', 'pointer:')
      return (a[0] < b[0] ? [a[0], b[0]] : [b[0], a[0]]).freeze
    end
    values = (a + b).uniq.sort
    values = widen(values) if k.start_with?('value:', 'pointer:')
    values.freeze
  end

  # The state at a handler's entry, from the states before and after a throwing call: the callee may have applied
  # any part of its effects. Unwinding destroyed the objects declared in the try body (their destructors are the ones
  # the normal path checks at scope end), and the runtime's longjmp leaves the try's frame on top of the stack.
  def unwind_to(state, frame, slots, kept = nil)
    state = state.dup
    # A temporary whose storage spans the function (its decl is not in the try body) may be a C++ object the unwind
    # destroys: the checker cannot tell whether it was made inside the try block.
    @drops.each do |id, d|
      next unless d[:object] && @temps[d[:root]] && !slots.include?(d[:root]) && (state[drop_key(id)] || []).include?('live')
      next if @assume # it stays live: what the unwinding did to it is not known, and nothing is reported of it
      raise BorrowRefused, 'a live C++ temporary at a throw into a handler of the function'
    end
    slots.each do |name|
      next unless @slots[name]
      status = kept && kept.include?(name) ? 'dropped' : 'dead'
      reset_storage(name, state, status, false)
      reset_drop_flags(name, state, status)
      origins = ['local:' + name]
      loans_at(name).each do |id, loan|
        next unless loan[0] == name
        origins << 'loan:' + id
        state['loan:' + id] = ['ended']
      end
      end_lingering(state, origins, 'ended:' + name) if @deep_borrows
      invalidate_pointers(state, origins, 'ended:' + name)
    end
    if frame
      state['value:@eh'] = ['local:' + frame]
    else
      # a pad's edge into a handler (exception tables): the pad stored the exception and the selector
      EH_SLOTS.each { |s| reset_storage(s, state, 'initialized') if @slots[s] }
    end
    state
  end

  # The nodes reachable from the entry in reverse postorder (the order the fixpoint visits them in: a node after its
  # forward predecessors, so a loop settles in few rounds) and in breadth-first order (the order of the states solve
  # returns, which the final pass reports in).
  def flow_orders
    return @orders[:flow] if @orders[:flow]
    succs = lambda { |id| @exc[id] ? @nodes[id][1] + @exc[id].map(&:first) : @nodes[id][1] }
    post = []
    seen = { @entry => true }
    stack = [[@entry, succs.call(@entry), 0]]
    until stack.empty?
      top = stack[-1]
      if top[2] < top[1].length
        succ = top[1][top[2]]
        top[2] += 1
        next if seen[succ]
        seen[succ] = true
        stack << [succ, succs.call(succ), 0]
      else
        post << top[0]
        stack.pop
      end
    end
    bfs = [@entry]
    found = { @entry => true }
    i = 0
    while i < bfs.length
      succs.call(bfs[i]).each do |succ|
        next if found[succ]
        found[succ] = true
        bfs << succ
      end
      i += 1
    end
    @orders[:flow] = [post.reverse, bfs]
  end

  # Compress straight-line CFG chains into basic blocks so `solve` only stores
  # `incoming` states at block headers (entry, join points, exception handlers,
  # loop heads, and targets of multi-exit/throwing nodes).
  def basic_blocks
    return @orders[:blocks] if @orders[:blocks]
    rpo, bfs = flow_orders
    in_deg = Hash.new(0)
    is_header = { @entry => true }
    pos = {}
    rpo.each_with_index { |id, i| pos[id] = i }
    rpo.each do |id|
      succs = @nodes[id][1]
      excs = @exc[id]
      has_exc = excs && !excs.empty?
      multi_exit = succs.length != 1 || has_exc
      succs.each do |succ|
        in_deg[succ] += 1
        is_header[succ] = true if multi_exit || in_deg[succ] >= 2 || (pos[succ] && pos[succ] <= pos[id])
      end
      if has_exc
        excs.each do |h, _, _|
          in_deg[h] += 1
          is_header[h] = true
        end
      end
    end
    header_rpo = rpo.select { |id| is_header[id] }
    blocks = {}
    header_rpo.each do |h|
      chain = [h]
      cur = h
      while true
        excs = @exc[cur]
        break if excs && !excs.empty?
        succs = @nodes[cur][1]
        break unless succs.length == 1
        nxt = succs[0]
        break if is_header[nxt]
        chain << nxt
        cur = nxt
      end
      blocks[h] = chain
    end
    @orders[:blocks] = [header_rpo, blocks, bfs]
  end

  # The order that the fixpoint visits the blocks in: each after its forward predecessors, and the blocks of a loop one after the
  # other right after its head (a weak topological order), so that a loop settles before anything after it is visited. (In a
  # reverse postorder what follows a loop may come before its body, and is then visited again for each round of the loop.)
  def visit_order(header_rpo, blocks)
    pos = {}
    header_rpo.each_with_index { |h, i| pos[h] = i }
    succs = {}
    header_rpo.each do |h|
      last = blocks[h].last
      succs[h] = (@nodes[last][1] + (@exc[last] || []).map(&:first)).uniq
    end
    out = []
    @loops = false
    work = [header_rpo] # lists of blocks to order, the last first; a head alone is in place
    until work.empty?
      part = work.pop
      if part.length == 1
        @loops = true if succs[part[0]].include?(part[0])
        out << part[0]
        next
      end
      # (the components come out last one first, as the stack needs them)
      components(part, succs).each do |c|
        @loops = true if c.length > 1 || succs[c[0]].include?(c[0])
        if c.length > 1
          head = c.min_by { |h| pos[h] }
          work << c.reject { |h| h == head }.sort_by { |h| pos[h] } << [head]
        else
          work << c
        end
      end
    end
    out
  end

  # The strongly connected components of the graph of the nodes PART, those that others lead to first.
  def components(part, succs)
    number = {}
    low = {}
    part.each { |h| number[h] = 0 }
    count = 0
    open = []
    found = []
    part.each do |root|
      next unless number[root] == 0
      calls = [[root, 0]]
      until calls.empty?
        h, i = calls.last
        if i == 0
          count += 1
          number[h] = low[h] = count
          open << h
        end
        s = succs[h][i]
        if s
          calls.last[1] = i + 1
          n = number[s]
          if n == 0
            calls << [s, 0]
          elsif n && n < low[h]
            low[h] = n # (a node of a finished component has no number any more)
          end
          next
        end
        calls.pop
        from = calls.last && calls.last[0]
        low[from] = low[h] if from && low[h] < low[from]
        next unless low[h] == number[h]
        c = []
        begin
          v = open.pop
          number[v] = nil
          c << v
        end until v == h
        found << c
      end
    end
    found
  end

  # WATCH: see WatchedBlocks.
  def solve(expire = false, watch = nil)
    @loans_at = @descendants = nil
    @joined_buckets = {}
    header_rpo, blocks, bfs = basic_blocks
    rpo, = flow_orders
    incoming = { @entry => initial_state }
    pending = { @entry => true }
    heads = {}
    if @track_syms
      pos = {}
      rpo.each_with_index { |id, i| pos[id] = i }
      rpo.each do |id|
        (@nodes[id][1] + (@exc[id] || []).map(&:first)).each { |t| heads[t] = true if pos[t] && pos[t] <= pos[id] }
      end
    end
    # A report names the first statement that cannot be checked in one sweep in reverse postorder. So there is one, until such a
    # statement is found; it solves a function without loops. Any other is solved from the start again, the first pending block in
    # visit_order next: going on from the states of the sweep, which have something of every loop's first round only, takes longer.
    @orders[:visit] ||= [visit_order(header_rpo, blocks), @loops]
    @visit_order, @loops = @orders[:visit]
    rank = {}
    @visit_order.each_with_index { |h, i| rank[h] = i }
    order = @loops && @assumed ? @visit_order : header_rpo
    at = 0
    flow = lambda do |succ, edge|
      edge = generalize_syms(edge, succ) if heads[succ]
      old = incoming[succ]
      merged = old ? join_states(old, edge) : edge.dup
      if old.nil? || !old.same?(merged)
        incoming[succ] = merged
        pending[succ] = true
        at = rank[succ] if rank[succ] < at && !order.equal?(header_rpo)
      end
    end
    has_guards = !@guard_flags.empty?
    until pending.empty?
      if @loops && order.equal?(header_rpo) && (@assumed || at == order.length)
        incoming = { @entry => initial_state }
        pending = { @entry => true }
        @joined_buckets = {}
        order = @visit_order
        at = 0
      end
      h = order[at]
      at += 1
      next unless pending.delete(h)
      chain = blocks[h]
      last_idx = chain.length - 1
      cur = incoming[h].dup
      cur.take_loans_set
      watch_block if watch
      chain.each_with_index do |nid, idx|
        cur = expire_dead_loans(cur, chain[idx - 1], nid) if expire && idx > 0
        if watch
          @at = nid
          watch.uses[nid] = @record_uses = []
          watch.defs[nid] = @record_defs = []
        end
        excs = @exc[nid]
        need_before = has_guards || (excs && !excs.empty?)
        before = need_before ? cur.dup : nil
        cur.mark if has_guards
        @shadow_fresh = nil
        out = step(@nodes[nid][0], cur)
        break if out.nil? # an arm no path reaches (assume-flag)
        guard_shadow_keep(before, out, out.equal?(cur) ? cur.touched.keys : nil) if has_guards
        if idx == last_idx
          succs = @nodes[nid][1]
          reuse_out = expire && succs.length == 1 && (excs.nil? || excs.empty?)
          succs.each do |succ|
            edge = if expire
                     expire_dead_loans(reuse_out ? out : out.dup, nid, succ)
                   else
                     out
                   end
            flow.call(succ, edge)
          end
          if excs && !excs.empty?
            excs.each do |handler, frame, slots, kept|
              joined = join_states(before, out)
              edge = unwind_to(joined, frame, slots, kept)
              guard_shadow_keep(joined, edge) if has_guards
              flow.call(handler, expire ? expire_dead_loans(edge, nid, handler) : edge)
            end
          end
        else
          cur = out
        end
      end
      watch.found[h] = [@errors, @returned_sources, @into_mismatch, @rebound, @escapes, @unset] if watch
    end
    result = {}
    bfs.each { |id| result[id] = incoming.delete(id) if incoming.key?(id) }
    result
  end

  # Yield each (id, state) allowing mutation without dup when no other node shares the state hash.
  def each_mutable_state(incoming)
    refs = Hash.new(0)
    incoming.each_value { |s| refs[s.object_id] += 1 }
    incoming.each do |id, s|
      oid = s.object_id
      if refs[oid] > 1
        refs[oid] -= 1
        yield id, s.dup
      else
        yield id, s
      end
    end
  end

  # Replay each basic block from its converged header state, yielding [nid, state]
  # for every reachable statement in BFS-grouped block order.
  def replay_blocks(incoming, expire = false)
    _, blocks, _ = basic_blocks
    has_guards = !@guard_flags.empty?
    each_mutable_state(incoming) do |h, cur|
      chain = blocks[h]
      next unless chain
      cur.take_loans_set
      chain.each_with_index do |nid, idx|
        cur = expire_dead_loans(cur, chain[idx - 1], nid) if expire && idx > 0
        before = has_guards ? cur.dup : nil
        cur.mark if has_guards
        @shadow_fresh = nil
        out = yield nid, cur
        break if out.nil?
        guard_shadow_keep(before, out, out.equal?(cur) ? cur.touched.keys : nil) if has_guards
        cur = out
      end
    end
  end

  # In a Rust function a loop may make a loan again while a local still holds the loan of an earlier round (w.r = &mut t on
  # some rounds only). Both have one ID, and making it ends the demand for the earlier one: a local that holds it and is
  # used later, before it is assigned whole, must keep that demand, so that making the loan again is the error.
  def keep_remade_loans(remade, uses, slot_uses, ids)
    kills = {}
    ids.each { |id| kills[id] = slots_assigned(@nodes[id][0]) }
    live = {}
    ids.each { |id| live[id] = [] }
    changed = true
    while changed
      changed = false
      ids.reverse_each do |id|
        now = (slot_uses[id] + (slots_live_after(id, live) - kills[id])).uniq
        next if now.length == live[id].length
        live[id] = now
        changed = true
      end
    end
    remade.each do |id, held|
      after = slots_live_after(id, live)
      held.each do |loan, roots|
        next unless roots.any? { |root| after.include?(root) || @regions.values.any? { |r| r[:name] == root } }
        uses[id] = uses[id] + [loan] unless uses[id].include?(loan)
      end
    end
  end

  def slots_live_after(id, live)
    (@nodes[id][1] + (@exc[id] || []).map(&:first)).flat_map { |succ| live[succ] || [] }.uniq
  end

  # The places that a (at "SLOT") or (behind "SLOT") of a may-hold names: [root, offset, width].
  def held_places(form, state)
    slot = bname(form[1])
    raise BadIR, 'may-hold names no slot' unless @slot_info[slot]
    return [[slot, 0, @slot_info[slot][1]]] if form[0] == 'at'
    (state[pointer_key(slot, 0, 8)] || []).filter_map do |p|
      next if p == 'external' || p == 'unknown' || ranged?(p) || owned_loan(base_origin(p))
      root, off, own = address(p)
      next unless root && @slot_info[root]
      [root, off, own ? [@loans[own][3] + @loans[own][4] - off, 0].max : @slot_info[root][1] - off]
    end
  end

  # What the sources of a may-hold hold.
  def held_values_of(sources, state)
    sources.flat_map do |s|
      # (What was left in the place by a call, or by Cell::set, is there too.)
      held_places(s, state).flat_map { |root, off, width| (state[linger_key(root)] || []) + (s[2] == 'all' ? pointers_in(root, off, width, state) : pointers_in(root, off + @layouts.number(s[2]), 8, state)) }
    end.uniq
  end

  # The pointers stored in WIDTH bytes at OFF of ROOT.
  def pointers_in(root, off, width, state)
    prefix = "pointer:#{@slot_info[root][0]}:"
    found = []
    state.each_in(prefix) do |key, values|
      parts = key.split(':')
      found.concat(values) if overlaps(off, width, parts[2].to_i, parts[3].to_i)
    end
    found.uniq
  end

  # The live loans that conflict with an exclusive use of WIDTH bytes at each of ORIGINS.
  def exclusive_use(origins, width, state)
    with_alternatives(origins) do
      origins.each do |p|
        next if p == 'external' || p == 'unknown' || ranged?(p) || owned_loan(base_origin(p))
        name, off, own = address(p)
        next unless name
        loans_at(name).each do |id, loan|
          next if id == own || (own && @ancestors[own].include?(id)) || loan[0] != name || !(state['loan:' + id] || []).include?('active')
          next if !overlaps(off, width, loan[3], loan[4]) || loan_kind(id, state) == 'addr' || (@alternatives && @alternatives[id])
          diagnostic('loan-conflict', name + '[' + off.to_s + '..' + (off + width).to_s + '] (' + id + ')')
        end
      end
    end
  end

  # The locals that a statement gives a new value or new storage whole, which ends what they held.
  def slots_assigned(x)
    target = case bh(x)
             when 'decl', 'scope-end', 'assign-whole' then x[1]
             when 'store'
               x[2].is_a?(IRSym) && @slot_info[x[2].name] && type_width(x[1]) == @slot_info[x[2].name][1] ? x[2] : nil
             when 'copy', 'move'
               x[2].is_a?(IRSym) && @slot_info[x[2].name] && constant_offset(x[1]) == @slot_info[x[2].name][1] ? x[2] : nil
             when 'eval'
               call = x[1]
               out = bh(call) == 'call' ? call.find { |a| bh(a) == 'sret' } : nil
               out && out[2]
             end
    target.is_a?(IRSym) && @slot_info[target.name] ? [target.name] : []
  end

  def whole_call?(x)
    call = %w[eval let].include?(bh(x)) ? x.last : nil
    bh(call) == 'call' && call.none? { |a| bh(a) == 'sret' }
  end

  # The loans a statement makes: (let %N T (borrow ..)) or a reborrow, with a child for each parent.
  def loan_ids_made(x)
    made = bh(x) == 'let' ? x[3] : nil
    return [] unless %w[borrow reborrow].include?(bh(made))
    id = bname(made[2])
    @multi_reborrows.key?(id) ? (@reborrow_children[id] || {}).values : [id]
  end

  # The locals whose stored pointers hold LOAN or a reborrow of it.
  def holders(loan, state)
    @pointer_buckets ||= @slot_info.keys.map { |root| [root, @state_keys.bucket("pointer:#{@slot_info[root][0]}:")] }
    possible = {}
    buckets_holding([loan, *descendants(loan)].map { |id| 'loan:' + id }).each { |id| possible[id] = true }
    return [] if possible.empty?
    lingering = possible[@state_keys.bucket('linger:')]
    @pointer_buckets.filter_map do |root, id|
      next unless possible[id] || lingering
      values = (possible[id] ? slot_pointer_values(root, state) : []) + ((lingering && state[linger_key(root)]) || [])
      root if values.any? do |p|
        b = base_origin(p)
        b.start_with?('loan:') && (b[5..-1] == loan || @ancestors[b[5..-1]].include?(loan))
      end
    end
  end

  # Recover uses from converged provenance first, without shrinking lifetimes.
  # This prevents tentative expiry from hiding a later use. Creation and
  # explicit end kill demands for the previous instance of a static loan ID.
  # WATCH: the WatchedBlocks that have what the replay would find, or nil.
  # (Not of a run on a candidate summary that ends here, see settled?: KEPT is the number of errors before.)
  def infer_needed_loans(incoming, kept, watch = nil)
    _, _, bfs = basic_blocks
    uses = watch ? watch.uses : {}
    defs = watch ? watch.defs : {}
    slot_uses = {}
    remade = {} # node => [[loan, the locals that hold its previous instance]]
    replay_blocks(watch ? {} : incoming, false) do |id, state|
      @at = id
      @record_uses = []
      @record_defs = []
      if @deep_borrows
        @slot_uses = []
        @slot_call = whole_call?(@nodes[id][0])
        made = loan_ids_made(@nodes[id][0])
        held = made.map { |loan| [loan, holders(loan, state)] }.reject { |_loan, roots| roots.empty? }
        remade[id] = held unless held.empty?
      end
      out = step(@nodes[id][0], state)
      uses[id] = @record_uses
      defs[id] = @record_defs
      slot_uses[id] = @slot_uses
      out
    end
    @record_uses = nil
    @record_defs = nil
    @slot_uses = nil
    return if @while_active.empty? && @errors.length > kept && settled?(kept)
    keep_remade_loans(remade, uses, slot_uses, bfs.select { |id| uses.key?(id) }) unless remade.empty?
    @needed = Array.new(@nodes.length) { [] }
    # From the last block back, and a loop again until it settles before what comes before it (visit_order). The lists are the
    # least solution whatever the order.
    _, blocks, _ = basic_blocks
    ids = @visit_order.flat_map { |h| blocks[h] }.select { |id| uses.key?(id) }
    from = {} # a node => the places in IDS of those that lead to it
    ids.each_with_index do |id, i|
      @nodes[id][1].each { |succ| (from[succ] ||= []) << i }
      (@exc[id] || []).each { |e| (from[e[0]] ||= []) << i }
    end
    pending = Array.new(ids.length, true)
    closed = {}
    i = ids.length - 1
    while i >= 0
      unless pending[i]
        i -= 1
        next
      end
      pending[i] = false
      id = ids[i]
      i -= 1
      succs = @nodes[id][1]
      if succs.length == 1 && uses[id].empty? && defs[id].empty? && !@exc.key?(id)
        # (most nodes: the same list as the next node's, which the nodes of a chain then share)
        after = @needed[succs[0]]
        entry = closed[after.object_id] ||= [after, needed_closure(after)] # AFTER is kept, so its ID stays its own
        before = entry[1]
      else
        succs += @exc[id].map(&:first) if @exc.key?(id)
        after = succs.flat_map { |succ| @needed[succ] }.uniq
        before = needed_closure((uses[id] + (after - defs[id])).uniq)
      end
      next if @needed[id] == before
      @needed[id] = before
      from[id]&.each do |j|
        pending[j] = true
        i = j if j > i
      end
    end
  end

  def needed_closure(loans)
    # A child can remain usable only while its ancestor chain remains live.
    return loans if loans.empty? || (loans.length == 1 && @ancestors[loans[0]].empty? && !@kept_loans[loans[0]])
    before = loans.flat_map { |loan| [loan] + @ancestors[loan] }.uniq
    before = before.flat_map { |loan| [loan] + (@kept_loans[loan] || []) }.uniq.sort
    before == loans ? loans : before
  end

  # What the statements of a function without loops do while it is solved. Each block is entered once then, with all that reaches it, so
  # the pass over the solved states (infer_needed_loans) would see the same again.
  class WatchedBlocks
    # USES, DEFS: node => loans. FOUND: a block => its errors, returned sources, mismatches, rebound members and escapes.
    attr_reader :uses, :defs, :found, :active

    def initialize
      @uses = {}
      @defs = {}
      @found = {}
      @active = []
    end
  end

  def watch_block
    @errors = []
    @returned_sources = []
    @into_mismatch = []
    @unset = []
    @rebound = []
    @escapes = []
  end

  def forget_watched
    watch_block
    @vague = nil
    @left_outside = {}
  end

  def loops?
    header_rpo, blocks, = basic_blocks
    @orders[:visit] ||= [visit_order(header_rpo, blocks), @loops]
    @orders[:visit][1]
  end

  def watched_solve(watch)
    @report = true
    @while_active = watch.active
    begin
      incoming = solve(false, watch)
    rescue BorrowRefused, BadIR
      forget_watched
      raise
    end
    @report = false
    @while_active = @record_uses = @record_defs = nil
    watch_block
    # In the order of the pass that this stands for.
    incoming.each_key do |h|
      errors, returned, mismatch, rebound, escapes, unset = watch.found[h]
      @errors |= errors
      @returned_sources |= returned
      @into_mismatch |= mismatch
      @unset |= unset
      @rebound |= rebound
      @escapes |= escapes
    end
    incoming
  end

  # Errors about an argument of the summary that is checked, whatever the loans in the body do: the mode that it has, or its bytes.
  SETTLED = %w[write-through-shared-loan external-argument uninitialized contract-output-uninitialized contract-address-only].to_h { |k| [k, true] }.freeze

  # Whether a run on a candidate summary ends with the errors of the first solution (those from KEPT on). The loan of an argument, *%N, lasts
  # the whole call, so what names only that is in the second solution too. Such a run says which candidate is next. None of these errors is one
  # that a summary may be taken with (SummaryInference#body_error?), so no summary rests on this.
  def settled?(kept)
    return false if @summary.nil? || @gate || @deep_borrows
    @errors.drop(kept).all? do |e|
      _fn, kind, place = e.split(': ', 3)
      kind == 'contract-not-closed' || (SETTLED.key?(kind) && place.to_s.start_with?('*%'))
    end
  end

  def run
    return if @entry.nil?
    vague = @vague
    # (@approximate goes from one statement to the next in the order of the pass; Rust's IR has it.)
    watch = @infer_loan_ends && !@deep_borrows && !@layouts.rust && !@track_syms && !loops? ? WatchedBlocks.new : nil
    if watch
      incoming = watched_solve(watch)
      # (A pointer of an element loan that moved past its element concerns the blocks before it too.)
      watch = nil unless @elem_demoted.empty?
      forget_watched unless watch
    else
      incoming = solve
    end
    # Each round lists at least one more parent of a reborrow, and there are only so many (adopt_found_parents).
    while adopt_found_parents
      # (what was seen under the shorter lists is not what a statement does now)
      forget_watched if watch
      watch = nil
      incoming = solve
    end
    if @infer_loan_ends
      # A loan that ends only takes conflicts away. So where nothing is reported while every loan lasts (most functions), nothing is
      # when they end, and the second solution is not needed.
      kept = watch ? 0 : @errors.length
      @report = true
      @while_active = watch ? watch.active : []
      infer_needed_loans(incoming, kept, watch)
      active = @while_active
      @while_active = nil
      @report = false
      again = (@errors.length > kept && !settled?(kept)) || @vague != vague || active.any? { |at, loan, held| held || @needed[at].include?(loan) }
      if again
        @errors = @errors[0, kept]
        @vague = vague
        incoming = nil # free first pass states before second solve allocates
        incoming = solve(true)
      end
    end
    if again || !@infer_loan_ends
      @report = true
      replay_blocks(incoming, @infer_loan_ends) { |id, s| @at = id; step(@nodes[id][0], s) }
    end
    @report = true
    # A summary that says nothrow must not describe a body that calls a throwing callee, unless it is noexcept: what is thrown there ends
    # the program.
    diagnostic('contract-may-throw', @name) if @summary && @throws && !@summary[:throws] && @fn_form.none? { |x| bh(x) == 'eh-noexcept' }
    # A result that is only ever external memory is not a pointer into any argument: its summary is (external), tried
    # after the sources, so a caller may keep it past the arguments' lifetimes.
    diagnostic('contract-return-mismatch', 'external memory') if @summary && @summary[:alias] && @ret_external && !@ret_source
    # A summary that says noreturn must not describe a body with a reachable normal return.
    diagnostic('contract-noreturn-returns', @name) if @summary && @summary[:noreturn] && @returned
  end
end

# The paths of a function, told apart by what its tests ask. An error of LocalLifetime may lie on a path that no run takes: `if (c) p = &x;
# ... if (!c) use(p)`, or the first round of a loop that sets p `if (i == 0)`. This copies the statements of the function for each
# different knowledge of the values that a later test depends on, and leaves out the arm that the knowledge excludes.
#
# A value is a text: a number, `&x` (an address, so not null), a parameter's register, `<N.R>` (what the statement N gave the last time),
# or an operation on those. A name (register, or local of a scalar type) stands for a value until it is written: by a store, or, where
# its address went anywhere but to a callee that only reads it, by any call or store through a pointer. `?ATOM` is the truth of a
# comparison, and `=VALUE` the number that a value was found equal to. Where a name has more than a few values at one statement, or a
# statement more than a few copies, nothing is known of them there. So each path that a run may take is still there.
#
# A load through a pointer, and a call of a function that writes nothing (PureReads), give the same again where the same is asked
# a second time: `~KIND|SHAPE|ARGUMENTS` remembers the value, and a `~m` one, which depends on memory, ends at whatever may
# write. A variable that holds the value keeps it.
class PathFacts
  SCALARS = {
    'bool' => [1, false], 'char' => nil, 'signed_char' => [8, true], 'unsigned_char' => [8, false], 'short' => [16, true],
    'unsigned_short' => [16, false], 'int' => [32, true], 'unsigned_int' => [32, false], 'long' => [64, true], 'unsigned_long' => [64, false],
    'long_long' => [64, true], 'unsigned_long_long' => [64, false]
  }.freeze
  PLAIN = %w[loc join eh-state enter-scopes rref-arg function-exit assume-flag assume-null assume-implied assume-implied-zero return unreachable
             array-filled drop-live drop-state drop-state-if-live drop-vacant drop-maybe block-end condition nonnull].to_h { |k| [k, true] }.freeze
  OPS = %w[const null load bitcast offset index iconv eq ne lt.s lt.u le.s le.u gt.s gt.u ge.s ge.u wadd wsub and or xor not].to_h { |k| [k, true] }.freeze
  MAX_VALUES = 4
  MAX_TEXT = 160

  def initialize(nodes, exc, entry, slots, switches, effects)
    @nodes = nodes
    @exc = exc
    @entry = entry
    @types = {}
    slots.each { |name, info| @types[name] = unconst(info[2]) if scalar?(unconst(info[2])) }
    @fields = {} # a local of a struct type => the names of its scalar members, "LOCAL+OFFSET"
    @addresses = {} # a register that is always one address in a local => [local, offset]
    find_fields
    @switches = switches
    @effects = effects
    @atoms = {} # a comparison `(eq A B)` => [A, B]
    @escaped = {}
    @mentions = @nodes.map { |x, _| mentioned(x) }
    count = Hash.new(0)
    @nodes.each do |x, _|
      shape = %w[let set].include?(bh(x)) && shape_of(x[-1])
      count[shape] += 1 if shape
    end
    @repeats = count.select { |_k, n| n > 1 }
    @live = live_names
  end

  def scalar?(ty)
    bh(ty) == 'ptr' || (ty.is_a?(String) && SCALARS.key?(ty))
  end

  # The members of locals that the function reads or writes by themselves, each always as one type.
  def find_fields
    defs = {}
    @nodes.each { |x, _| (defs[x[1]] ||= {})[x.object_id] = x if %w[let set].include?(bh(x)) }
    changed = true
    while changed
      changed = false
      defs.each do |reg, all|
        next if @addresses[reg] || all.length != 1
        at = address(all.values[0][-1])
        changed = true if at && (@addresses[reg] = at)
      end
    end
    used = {}
    note = lambda do |e, ty|
      root, off = address(e)
      next if root.nil? || @types[root]
      (used[root] ||= {})[[off, unconst(ty)]] = true if scalar?(unconst(ty))
    end
    walk = lambda do |e|
      next unless e.is_a?(Array)
      note.call(e[2], e[1]) if %w[load store].include?(bh(e)) && e.length > 2
      e.each { |y| walk.call(y) }
    end
    @nodes.each { |x, _| walk.call(x) }
    used.each do |root, all|
      ranges = all.keys.map { |off, ty| [off, bh(ty) == 'ptr' ? 8 : ((SCALARS[ty] || [8])[0] + 7) / 8, ty] }
      ranges.each do |at|
        next if ranges.any? { |o| !o.equal?(at) && o[0] < at[0] + at[1] && at[0] < o[0] + o[1] }
        name = "#{root}+#{at[0]}"
        @types[name] = at[2]
        (@fields[root] ||= []) << name
      end
    end
  end

  # What kind of asking E is, where a second one of that kind could be given the first's value.
  def shape_of(e)
    case bh(e)
    when 'load'
      e.length == 3 && !named(e[2]) && scalar?(unconst(e[1])) ? "load #{form_text([unconst(e[1])])}" : nil
    when 'call'
      callee = e[2].is_a?(IRSym) && e[2].sig == '&' ? e[2].name : nil
      callee && scalar?(unconst(e[1])) && PureReads.kind(callee) ? "call #{callee}" : nil
    end
  end

  # The key under which the value of E is remembered in ENV, nil where it is not.
  def memo_key(e, env)
    shape = shape_of(e)
    return nil unless shape && @repeats[shape]
    args = (bh(e) == 'load' ? [e[2]] : e.drop(3)).map { |a| value(a, env) || (a.is_a?(IRSym) && a.sig == '@' ? '@' + a.name : nil) }
    return nil unless args.all?
    kind = bh(e) == 'call' && PureReads.kind(e[2].name) == :value ? '~v' : '~m'
    key = "#{kind}|#{shape}|#{args.join('|')}"
    key.length > MAX_TEXT ? nil : key
  end

  # Whether the statement X may write memory that a load or a call reads again.
  def writes?(x)
    case bh(x)
    when 'decl', 'scope-end' then false
    when 'store'
      root = address(x[2])
      !(root && @types[root[0]] && !@escaped[root[0]])
    when 'let', 'set'
      e = x[-1]
      !(e.is_a?(String) || e.is_a?(IRSym) || OPS.key?(bh(e)) || (bh(e) == 'call' && shape_of(e)))
    else true
    end
  end

  # [the local, the offset] of the address E, nil where it is no fixed place of one.
  def address(e)
    return e.sig == '$' ? [e.name, 0] : nil if e.is_a?(IRSym)
    return @addresses[e] if e.is_a?(String)
    return address(e[2]) if bh(e) == 'bitcast' && e.length == 3 && bh(e[1]) == 'ptr'
    return nil unless bh(e) == 'offset' && e.length == 3 && e[2].is_a?(String) && e[2].match?(/\A-?[0-9]+\z/)
    at = address(e[1])
    at && [at[0], at[1] + e[2].to_i]
  end

  # The name of the scalar at the address E, nil where it has none.
  def named(e)
    root, off = address(e)
    return nil if root.nil?
    name = @types[root] ? (off == 0 ? root : nil) : "#{root}+#{off}"
    name && @types[name] ? name : nil
  end

  # Nothing is known any more of what the local ROOT holds.
  def forget(root, env)
    env.delete('$' + root)
    @fields[root]&.each { |n| env.delete('$' + n) }
  end

  # The locals that the statement X names other than as a whole value, all of which have escaped.
  def mentioned(x)
    found = nil
    walk = lambda do |e|
      root = e.is_a?(IRSym) || e.is_a?(String) ? address(e) : nil
      if root
        root = root[0]
        [root, *@fields[root]].each do |n|
          next unless @types[n]
          @escaped[n] = true
          (found ||= {})[n] = true
        end
      elsif e.is_a?(Array)
        case bh(e)
        when 'let', 'set' then walk.call(e[-1]) unless @addresses[e[1]]
        when 'load' then walk.call(e[2]) unless address(e[2])
        when 'store'
          walk.call(e[2]) unless address(e[2])
          walk.call(e[3])
        when 'decl', 'scope-end', 'rref-arg', 'enter-scopes', 'assume-null', 'block-end', 'array-filled' then nil
        when 'call'
          summary = e[2].is_a?(IRSym) && e[2].sig == '&' ? @effects.lookup(e[2].name) : nil
          pointer_result = e[1] != 'void' && !SCALARS.key?(unconst(e[1])) # (it may be the address that it is given)
          e.each_with_index do |a, i|
            mode = summary && i >= 3 && !pointer_result && address(a) ? summary[:args][i - 3] : nil
            next if mode && READ_MODES.include?(mode[0])
            walk.call(a)
          end
        else
          e.each { |y| walk.call(y) }
        end
      end
    end
    walk.call(x)
    found
  end

  # The names that the pure expression E reads.
  def reads(e, out)
    if bh(e) == 'call'
      e.drop(3).each { |y| reads(y, out) }
    elsif bh(e) == 'load' && !named(e[2])
      reads(e[2], out)
    elsif e.is_a?(String)
      out << e if e.start_with?('%')
    elsif bh(e) == 'load'
      (n = named(e[2])) ? out << '$' + n : nil
    elsif e.is_a?(Array) && OPS.key?(bh(e))
      e.drop(1).each { |y| reads(y, out) }
    end
    out
  end

  # For each statement, the names whose values a test at it or after it may depend on.
  def live_names
    live = Array.new(@nodes.length) { {} }
    preds = Array.new(@nodes.length) { [] }
    @nodes.each_with_index { |(_x, edges), id| (edges + (@exc[id] || []).map { |h| h[0] }).each { |s| preds[s] << id } }
    work = @nodes.each_index.to_a
    waiting = {}
    work.each { |id| waiting[id] = true }
    until work.empty?
      id = work.pop
      waiting.delete(id)
      x, edges = @nodes[id]
      now = {}
      (edges + (@exc[id] || []).map { |h| h[0] }).each { |s| live[s].each_key { |n| now[n] = true } }
      case bh(x)
      when 'condition'
        now[x[1]] = true if edges.length > 1 && x[1].is_a?(String) && x[1].start_with?('%')
      when 'let', 'set'
        shape = shape_of(x[-1])
        shape = nil unless shape && @repeats[shape]
        now['~' + shape] = true if shape
        # (what a remembered value is asked with is needed whether or not the result is)
        reads(x[-1], []).each { |n| now[n] = true } if now.delete(x[1]) || shape
      when 'store'
        n = named(x[2])
        reads(x[3], []).each { |m| now[m] = true } if n && now.delete('$' + n)
      when 'decl'
        forget(x[1].name, now) if x[1].is_a?(IRSym)
      end
      next if now.length == live[id].length
      live[id] = now
      preds[id].each do |p|
        next if waiting[p]
        waiting[p] = true
        work << p
      end
    end
    live
  end

  def number(ty, text)
    ty = unconst(ty)
    size = ty.is_a?(String) ? SCALARS[ty] : nil
    return nil unless size && text.is_a?(String) && text.match?(/\A(-?[0-9]+|0x[0-9a-fA-F]+)\z/)
    wrap(size, text.start_with?('0x') ? text[2..-1].to_i(16) : text.to_i).to_s
  end

  def wrap(size, n)
    return n == 0 ? 0 : 1 if size[0] == 1
    n %= 1 << size[0]
    size[1] && n >= 1 << (size[0] - 1) ? n - (1 << size[0]) : n
  end

  def number?(v)
    v.match?(/\A-?[0-9]+\z/)
  end

  # Whether the value V is itself the result of a comparison.
  def truth?(v)
    v.start_with?('!', '(eq ', '(lt.') || v == '0' || v == '1'
  end

  def negate(v)
    return v == '0' ? '1' : '0' if v == '0' || v == '1'
    v.start_with?('!') ? v[1..-1] : '!' + v
  end

  def same(a, b)
    return '1' if a == b
    return '0' if number?(a) && number?(b)
    a, b = b, a if number?(a)
    if b == '0'
      return '0' if a.start_with?('&')
      return negate(a) if truth?(a)
    end
    return a if b == '1' && truth?(a)
    a, b = b, a if !number?(b) && b < a
    atom = "(eq #{a} #{b})"
    @atoms[atom] = [a, b]
    atom
  end

  def less(op, ty, a, b)
    return (a.to_i < b.to_i ? '1' : '0') if number?(a) && number?(b)
    return '0' if a == b
    "(#{op} #{form_text([ty])} #{a} #{b})"
  end

  # What is known of the truth of V.
  def decided(v, env)
    no = v.start_with?('!')
    v = v[1..-1] if no
    known = v == '0' || v == '1' ? v : env['?' + v]
    known && no ? negate(known) : known
  end

  # The value of the expression E, nil where nothing is known of it.
  def value(e, env)
    v = find_value(e, env)
    return nil if v.nil? || v.length > MAX_TEXT
    v = env['=' + v] || v
    truth?(v) ? decided(v, env) || v : v
  end

  # The operation E with what is known of its operands, nil where one of them is unknown.
  def applied(e, env)
    parts = e.drop(1).map do |y|
      next value(y, env) if y.is_a?(String) && y.start_with?('%')
      y.is_a?(IRSym) ? y.sig + y.name : form_text([y])
    end
    parts.all? ? "(#{bh(e)} #{parts.join(' ')})" : nil
  end

  def find_value(e, env)
    return e.start_with?('%') ? env[e] : nil if e.is_a?(String)
    return e.sig == '$' ? '&' + e.name : nil if e.is_a?(IRSym)
    case bh(e)
    when 'const' then e.length == 3 ? number(e[1], e[2]) : nil
    when 'null' then '0'
    when 'load'
      n = e.length == 3 ? named(e[2]) : nil
      n && @types[n] == unconst(e[1]) ? env['$' + n] : nil
    when 'offset' then (at = address(e)) ? "&#{at[0]}+#{at[1]}" : applied(e, env)
    when 'index', 'iconv' then applied(e, env)
    when 'bitcast' then bh(e[1]) == 'ptr' && e.length == 3 ? value(e[2], env) : nil
    when 'eq', 'ne', 'lt.s', 'lt.u', 'le.s', 'le.u', 'gt.s', 'gt.u', 'ge.s', 'ge.u'
      return nil unless e.length == 4 && scalar?(unconst(e[1]))
      a = value(e[2], env)
      b = value(e[3], env)
      return nil unless a && b
      sign = bh(e)[2..-1]
      case bh(e)[0, 2]
      when 'eq' then same(a, b)
      when 'ne' then negate(same(a, b))
      when 'lt' then less('lt' + sign, e[1], a, b)
      when 'gt' then less('lt' + sign, e[1], b, a)
      when 'ge' then negate(less('lt' + sign, e[1], a, b))
      else negate(less('lt' + sign, e[1], b, a))
      end
    when 'wadd', 'wsub', 'and', 'or', 'xor'
      return nil unless e.length == 4 && e[1].is_a?(String) && SCALARS[e[1]]
      a = value(e[2], env)
      b = value(e[3], env)
      return nil unless a && b
      return "(#{bh(e)} #{e[1]} #{a} #{b})" unless number?(a) && number?(b)
      a = a.to_i
      b = b.to_i
      n = case bh(e)
          when 'wadd' then a + b
          when 'wsub' then a - b
          when 'and' then a & b
          when 'or' then a | b
          else a ^ b
          end
      wrap(SCALARS[e[1]], n).to_s
    end
  end

  # Adds to ENV that V is true, or that it is not. False where that cannot be.
  def assume(v, yes, env)
    v = negate(same(v, '0')) unless truth?(v)
    known = decided(v, env)
    return known == (yes ? '1' : '0') if known
    if v.start_with?('!')
      v = v[1..-1]
      yes = !yes
    end
    env['?' + v] = yes ? '1' : '0'
    a, b = @atoms[v]
    env['=' + a] = b if yes && a && number?(b)
    true
  end

  # Nothing is known any more of what the statement ID gave when it last ran.
  def renew(id, env)
    old = "<#{id}."
    env.delete_if { |k, v| k.include?(old) || v.include?(old) }
    old
  end

  # What is known after the statement ID.
  def after(id, env)
    x = @nodes[id][0]
    head = bh(x)
    env = env.dup
    if head == 'nonnull'
      v = value(x[1], env)
      assume(v, true, env) if v
      return env
    end
    return env if PLAIN.key?(head)
    env.delete_if { |k, _v| k.start_with?('~m') } if writes?(x)
    @mentions[id]&.each_key { |n| env.delete('$' + n) }
    case head
    when 'decl', 'scope-end'
      forget(x[1].name, env) if x[1].is_a?(IRSym)
    when 'let', 'set'
      e = x[-1]
      key = memo_key(e, env)
      v = value(e, env) || (key && env[key])
      loaded = bh(e) == 'load' && e.length == 3 ? named(e[2]) : nil
      loaded = nil if loaded && @types[loaded] != unconst(e[1])
      @escaped.each_key { |n| env.delete('$' + n) } unless e.is_a?(String) || e.is_a?(IRSym) || OPS.key?(bh(e)) || (bh(e) == 'call' && shape_of(e))
      old = v && !v.include?("<#{id}.") ? nil : renew(id, env)
      v = old + x[1] + '>' if old
      env[x[1]] = v
      env['$' + loaded] = v if old && loaded
      env[key] = v if key && !key.include?("<#{id}.")
    when 'store'
      root = address(x[2])
      name = named(x[2])
      if root.nil?
        @escaped.each_key { |n| env.delete('$' + n) }
      elsif name && @types[name] == unconst(x[1])
        v = value(x[3], env)
        v = renew(id, env) + '>' if v.nil? || v.include?("<#{id}.")
        env['$' + name] = v
      else
        forget(root[0], env)
      end
    else
      @escaped.each_key { |n| env.delete('$' + n) }
    end
    env
  end

  # ENV at the statement ID without what no test there or after it asks: names no test reads, facts on values that no name has, and
  # values of which nothing is known.
  def pruned(env, id)
    live = @live[id]
    names = env.select { |k, _v| live[k.start_with?('~') ? '~' + k.split('|', 3)[1] : k] }
    return names if names.empty?
    parts = {} # an unknown that some name's value is made of => how many names and facts have it
    names.each do |k, v|
      (k.start_with?('~') ? unknowns(v) | unknowns(k) : unknowns(v)).each { |u| parts[u] = (parts[u] || 0) + 1 }
    end
    facts = env.select { |k, _v| k.start_with?('?', '=') && unknowns(k).any? { |u| parts[u] } }
    facts.each_key { |k| unknowns(k).each { |u| parts[u] = (parts[u] || 0) + 1 } }
    names = names.reject { |_k, v| !(own = unknowns(v)).empty? && own.all? { |u| parts[u] == 1 } }
    names.merge(facts)
  end

  def unknowns(v)
    v.scan(/<[^>]*>|%[0-9]+/).uniq
  end

  # [the statements, the edges of exceptions, the first statement] with the paths apart, nil where that is too many (COPIES of one, or all).
  def split(copies)
    limit = [@nodes.length * copies, 60_000].min
    nodes = []
    exc = {}
    ids = Array.new(@nodes.length) { {} }
    seen = {} # [statement, name] => its values there
    work = []
    enter = lambda do |id, env|
      env = pruned(env, id)
      env.keys.each do |k|
        next if k.start_with?('?', '=')
        values = seen["#{id} #{k}"] ||= {}
        values[env[k]] = true if values.length <= MAX_VALUES
        env.delete(k) unless values.length <= MAX_VALUES && values[env[k]]
      end
      env = pruned(env, id)
      key = env.keys.sort.map { |k| k + "\t" + env[k] }.join("\n")
      if ids[id][key].nil? && ids[id].length >= copies
        env = {}
        key = ''
      end
      ids[id][key] ||= begin
        nodes << [@nodes[id][0], []]
        work << [nodes.length - 1, id, env]
        nodes.length - 1
      end
    end
    first = enter.call(@entry, {}.merge(@start || {}))
    until work.empty?
      return nil if nodes.length > limit
      at, id, env = work.pop
      x, edges = @nodes[id]
      env = after(id, env)
      nodes[at] = [x, arms(x, id, edges, env).map { |to, e| enter.call(to, e) }.uniq]
      next unless @exc[id]
      env = env.reject { |k, _v| k.start_with?('$eh.') } # (the landing pads, which are no statements here, write those)
      exc[at] = @exc[id].map { |h, frame, slots, kept| [enter.call(h, env), frame, slots, kept] }
    end
    [nodes, exc, first]
  end

  # The parameters' registers, which nothing writes.
  def parameters(names)
    @start = {}
    names.each { |n| @start[n] = n }
  end

  # The statements that may follow, each with what is known there.
  def arms(x, id, edges, env)
    return edges.map { |to| [to, env] } unless bh(x) == 'condition' && edges.length > 1
    v = value(x[1], env)
    return edges.map { |to| [to, env] } unless v
    cases = @switches[id]
    out = []
    if cases
      left = env.dup
      open = true
      cases.each do |c, to|
        next if c.nil?
        n = bh(c) == 'const' ? number(c[1], c[2]) : nil
        return edges.map { |t| [t, env] } unless n
        here = env.dup
        out << [to, here] if assume(same(v, n), true, here)
        open &&= assume(same(v, n), false, left)
      end
      cases.each { |c, to| out << [to, left] if c.nil? } if open
      return out
    end
    return edges.map { |to| [to, env] } unless edges.length == 2
    edges.each_with_index do |to, i|
      here = env.dup
      out << [to, here] if assume(v, i == 0, here)
    end
    out
  end
end

def form_text(x)
  add_form_text(+'', x)
end

# Text that is the same between quotes in the IR: no quote, backslash or byte to escape.
PLAIN_TEXT = /\A[ !#-\[\]-~]*\z/

# Adds the text of X to OUT.
def add_form_text(out, x)
  if x.is_a?(Array)
    out << '('
    first = true
    x.each do |y|
      out << ' ' unless first
      first = false
      add_form_text(out, y)
    end
    return out << ')'
  end
  return out << x.to_s unless x.is_a?(IRStr) || x.is_a?(IRSym) # (a part that a form was made without is nil)
  out << x.sig if x.is_a?(IRSym)
  text = x.is_a?(IRSym) ? x.name : x.to_s
  return out << '"' << text << '"' if text.match?(PLAIN_TEXT)
  out << '"'
  text.bytes.each do |c|
    out << if c == 34 || c == 92
             92.chr + c.chr
           elsif c >= 32 && c < 127
             c.chr
           else
             format('\\%03o', c)
           end
  end
  out << '"'
end

# The text of what a walk of HeapUse found, for BorrowCache: nil, true, false, an Integer, a String, a Symbol of a flow, and Arrays
# and Hashes of these.
module KeptValue
  SYMBOLS = %i[count uses frees writes exact stores ret read].to_h { |k| [k.to_s, k] }.freeze

  def self.dump(x, out = ''.b)
    case x
    when nil then out << 'n'
    when true then out << 't'
    when false then out << 'f'
    when Integer then out << 'i' << x.to_s << ';'
    when String then out << 's' << x.bytesize.to_s << ':' << x.b
    when Symbol then out << 'y' << x.to_s << ';'
    when Array
      out << 'a' << x.length.to_s << ':'
      x.each { |y| dump(y, out) }
    when Hash
      out << 'h' << x.length.to_s << ':'
      x.each do |k, v|
        dump(k, out)
        dump(v, out)
      end
    else raise "no text of #{x.class}"
    end
    out
  end

  # [the value at AT of TEXT, the index after it]
  def self.load(text, at = 0)
    tag = text.byteslice(at, 1)
    at += 1
    case tag
    when 'n' then [nil, at]
    when 't' then [true, at]
    when 'f' then [false, at]
    when 'i', 'y'
      stop = text.index(';', at)
      word = text.byteslice(at, stop - at)
      [tag == 'i' ? word.to_i : SYMBOLS.fetch(word), stop + 1]
    else
      stop = text.index(':', at)
      n = text.byteslice(at, stop - at).to_i
      at = stop + 1
      return [text.byteslice(at, n), at + n] if tag == 's'
      out = tag == 'a' ? [] : {}
      n.times do
        a, at = load(text, at)
        if tag == 'a'
          out << a
        else
          out[a], at = load(text, at)
        end
      end
      [out, at]
    end
  end
end

# What the search and the check of a function found, kept between runs (--cache DIR, docs/notes/pathb-borrowck.md, "Kept
# results"). The key of a function is a digest of all that they read: its text without its (loc ...) statements, what the module
# says of each name that the text reaches (`record`: layouts, marks, contracts, what main noted of a library function), and the
# summaries inferred so far of the functions among those names. The bodies of other functions are not in it, as the checker reads
# none. A result that names a line (a diagnostic) or that rests on the whole module (MayFree) is not kept.
class BorrowCache
  SEEN = %w[borrow-layout borrow-external borrow-held interior-mutable abi-type call-effects].freeze

  # DIR is one version of the checker's (the driver names it by a digest of this file); OPTIONS are those that change a result.
  # TAKES: the checks ask TakesBuffer (LocalLifetime#take_buffers), so what it says of a name is in the key.
  def initialize(dir, options, forms, effects, takes = false)
    @dir = dir
    @options = options
    @effects = effects
    @takes = takes
    @unsettled = {} # NAME => true, of each that TakesBuffer has no answer of the module alone for (TakesBuffer.settled)
    @forms = {} # NAME => the module's forms about it
    @functions = {} # NAME => true, of each function that is not the library's
    forms.each do |f|
      next unless f.is_a?(Array)
      if SEEN.include?(f[0])
        n = bh(f[1]) == 'struct' ? f[1][1] : f[1]
        (@forms[n.to_s] ||= []) << f if n.is_a?(IRStr)
      end
    end
    @records = {}
    @spelled = {} # the object_id of a function => [the digest of its text, the names in it]
    @scopes = {}
    @hits = 0
    @misses = 0
  end

  attr_reader :hits, :misses

  # The text of X in OUT, unambiguous and without (loc ...), and the names in it in NAMES.
  def spell(x, out, names)
    if x.is_a?(Array)
      return if x[0] == 'loc'
      out << '('
      x.each { |y| spell(y, out, names) }
      out << ')'
    elsif x.is_a?(IRStr)
      s = x.to_s
      names[s] = true
      out << '"' << s.bytesize.to_s << ':' << s
    elsif x.is_a?(IRSym)
      s = x.name
      names[s] = true
      out << x.sig << s.bytesize.to_s << ':' << s
    else
      out << ' ' << x.to_s
    end
  end

  # [digest, names] of the function F, whose text is made once: the search's key and HeapUse's walks both need it.
  def spelled(f)
    @spelled[f.object_id] ||= begin
      out = +''
      names = {}
      spell(f, out, names)
      [Digest::SHA256.hexdigest(out), names.keys]
    end
  end

  # [text, names] of what is known of NAME, or nil.
  def record(name)
    return @records[name] if @records.key?(name)
    out = +''
    names = {}
    (@forms[name] || []).each { |f| spell(f, out, names) }
    entry = @effects.stated(name)
    out << ' open' if entry && entry[:open]
    out << ' system' if SYSTEM_FUNCTIONS.key?(name)
    out << ' rodata' if BORROW_RODATA.key?(name)
    out << ' callable ' << SYSTEM_CALLABLE[name].join(',') if SYSTEM_CALLABLE.key?(name)
    out << ' lfunctor ' << SYSTEM_LFUNCTOR[name].to_s if SYSTEM_LFUNCTOR.key?(name)
    out << ' tied ' << SYSTEM_TIED[name].join(',') if SYSTEM_TIED.key?(name)
    out << ' ownpos ' << SYSTEM_OWNPOS[name].to_s if SYSTEM_OWNPOS.key?(name)
    out << ' literal ' << SYSTEM_LITERAL[name].join(',') if SYSTEM_LITERAL.key?(name)
    out << ' same ' << SYSTEM_SAME[name].join(',') if SYSTEM_SAME.key?(name)
    out << ' keptlist ' << SYSTEM_KEPTLIST[name].join(',') if SYSTEM_KEPTLIST.key?(name)
    pure = PureReads.kind(name)
    out << ' pure ' << pure.to_s if pure
    if @takes
      # Whose elements a call of NAME moves away is found in the bodies it reaches, and the container it moves in its parameters.
      takes = TakesBuffer.settled(name)
      @unsettled[name] = true if takes.nil?
      out << ' takes ' << takes if takes && !takes.empty?
      # (and whose elements it moves to a new array: ElementMoves)
      moves = ElementMoves.of(name)
      @unsettled[name] = true if moves.nil?
      out << ' regrows ' << moves.keys.sort.join(',') if moves && !moves.empty?
      if TakesBuffer.kind(name) || TakesBuffer.holder?(name) || TakesBuffer::NEST_PUSH.match?(name)
        [0, 1].each do |i|
          ty = TakesBuffer.object_type(name, i)
          next unless ty
          out << ' moved ' << i.to_s
          spell(ty, out, names)
        end
      end
    end
    { 'ops' => CLOSURE_OPS[name], 'virtual' => VIRTUAL_CALLS[name] }.each do |what, list|
      next unless list
      out << ' ' << what
      list.each do |n|
        names[n] = true
        out << ' ' << n.bytesize.to_s << ':' << n
      end
    end
    names.delete(name)
    @records[name] = out.empty? ? nil : [Digest::SHA256.hexdigest(out), names.keys]
  end

  # [digest, names reached, whether a result may be kept] of F: what of its key no summary changes.
  def scope(f)
    own = bname(f[1])
    @scopes[own] ||= begin
      text, names = spelled(f)
      out = +''
      out << text
      seen = {}
      names.each { |n| seen[n] = true }
      queue = seen.keys
      open = false
      at = 0
      while at < queue.length
        name = queue[at]
        at += 1
        r = record(name)
        open = true if @unsettled[name]
        next unless r
        out << "\n" << name << ' ' << r[0]
        r[1].each do |n|
          next if seen[n]
          seen[n] = true
          queue << n
        end
      end
      [Digest::SHA256.hexdigest(out), queue, !open]
    end
  end

  # The key of WHAT ('search' or 'check') of F, with the summaries INFERRED (name => text). nil where nothing of F is kept.
  def key(what, f, inferred)
    digest, names, kept = scope(f)
    return nil unless kept
    out = "#{what} #{@options} #{digest}"
    names.each do |n|
      text = inferred[n]
      out << "\n" << text if text
    end
    Digest::SHA256.hexdigest(out)
  end

  # The key of a walk of HeapUse over F: all that the walk reads but what it asks of other functions, which is kept with its result.
  def walk_key(f, flowing, engaged)
    out = "heap #{flowing ? 'flow' : 'summary'} ".b
    engaged.each { |type, offset| out << type.bytesize.to_s << ':' << type << offset.to_s << ' ' }
    out << spelled(f)[0]
    Digest::SHA256.hexdigest(out)
  end

  # The kept text of KEY, or nil.
  def read(key)
    return nil unless key
    path = "#{@dir}/#{key}"
    @misses += 1
    return nil unless File.file?(path)
    text = File.read(path)
    at = text.index("\n")
    return nil unless at == 64
    body = text[65..-1]
    return nil unless text[0, 64] == Digest::SHA256.hexdigest(key + body)
    @misses -= 1
    @hits += 1
    body
  rescue SystemCallError
    nil
  end

  # An entry is whole or not there: a file of this process's own, renamed. Nothing when the directory cannot be written.
  def write(key, body)
    return nil unless key
    path = "#{@dir}/#{key}"
    staged = "#{path}.#{Process.pid}"
    File.write(staged, Digest::SHA256.hexdigest(key + body) + "\n" + body)
    File.rename(staged, path)
  rescue SystemCallError
    nil
  end
end

# Processes that search and check functions beside each other (--jobs N). Each is a fork of this one, so it has the module, and is
# told the summaries found since. A command is a line on a worker's own pipe; its answer is a file, whole once it is there, so that a
# worker that is gone is noticed rather than waited for (the caller then does the work itself).
class BorrowWorkers
  # Those that run, for the end of the program (close_all), whatever ends it.
  OPEN = []

  def self.close_all
    OPEN.pop.close until OPEN.empty?
  end

  # The block answers a command with a text, in the worker.
  def initialize(count, &answer)
    OPEN << self
    @dir = Dir.mktmpdir('borrowck')
    @pids = []
    @pipes = []
    @asked = []
    count.times do |i|
      reader, writer = IO.pipe
      pid = Process.fork do
        writer.close
        serve(i, reader, answer)
        exit!(0)
      end
      reader.close
      @pids << pid
      @pipes << writer
      @asked << 0
    end
  end

  def serve(i, reader, answer)
    n = 0
    while (line = reader.gets)
      line = line.chomp
      break if line == 'quit'
      text = begin
        answer.call(line)
      rescue StandardError
        nil
      end
      next if line.start_with?('+')
      n += 1
      path = "#{@dir}/#{i}.#{n}"
      File.write("#{path}.part", text ? '=' + text : '!')
      File.rename("#{path}.part", path)
    end
  end

  def count
    @pids.length
  end

  def alive?(i)
    return false unless @pids[i]
    return true unless Process.wait2(@pids[i], Process::WNOHANG)
    @pids[i] = nil
    false
  end

  # Tells worker I the lines of NEWS (each starts with `+`), then asks COMMAND.
  def ask(i, news, command)
    news.each { |l| @pipes[i].write(l + "\n") }
    @pipes[i].write(command + "\n")
    @pipes[i].flush
    @asked[i] += 1
  end

  # The answer of worker I: a text, :none while there is none, or nil when it failed or is gone.
  def answer(i)
    path = "#{@dir}/#{i}.#{@asked[i]}"
    here = File.file?(path)
    unless here
      return :none if alive?(i)
      return nil unless File.file?(path) # (it may have answered just before it went)
    end
    text = File.read(path)
    File.unlink(path)
    text.start_with?('=') ? text[1..-1] : nil
  end

  def close
    @pids.each_with_index do |pid, i|
      next unless pid && alive?(i)
      @pipes[i].write("quit\n")
      @pipes[i].flush
      Process.wait(pid)
    end
    @pipes.each { |p| p.close }
    Dir.rmdir(@dir)
  rescue SystemCallError
    nil
  end
end

# What the search for a summary asks of a run that found errors. The passes of a search try some candidates again
# (SummaryInference#search_members, #search_outside), which would say the same.
class FailedRun
  attr_reader :errors, :returned_sources, :ret_external, :ret_source, :into_mismatch, :unset, :closed, :refusal, :no_contract, :span_hint, :bound_region
  attr_reader :uninit_copied, :member_span_hint, :moved_unknown

  # CLOSED: 'open' or 'closed', the candidate that the errors are of in the end. REFUSAL: what the run raised, or nil; CHECKER is nil
  # where that was before there was one.
  def initialize(checker, closed, refusal = nil)
    @refusal = refusal
    return if checker.nil?
    @no_contract = checker.no_contract
    @span_hint = checker.span_hint
    @member_span_hint = checker.member_span_hint
    @moved_unknown = checker.moved_unknown
    @bound_region = checker.bound_region
    @uninit_copied = checker.uninit_copied
    @errors = checker.errors
    @returned_sources = checker.returned_sources
    @ret_external = checker.ret_external
    @ret_source = checker.ret_source
    @into_mismatch = checker.into_mismatch
    @unset = checker.unset
    @closed = closed
  end
end

# Opt-in summary inference. Each defined function other than main without a
# summary gets the first candidate summary its body verifies against, so its
# callers can be checked without hand-written contracts. Callees are searched first, and a
# self-recursive call uses the candidate itself as its hypothesis. Mutually
# recursive functions get no summary. Every inferred summary is re-verified when
# its function is checked, so inference cannot make a body pass that fails.
class SummaryInference
  attr_reader :effects, :inferred, :errors, :unsummarized
  # NAME => why its searched candidates did not verify, the first WHYS of them (--per-function).
  attr_reader :reasons
  WHYS = 12
  # The pointer fields of each argument tried as a loaded result source, at most (a struct with many pointers).
  LOADED_CANDIDATES = 8

  def unconst_type(t)
    t = t[1] while t.is_a?(Array) && t[0] == 'const' && t.length == 2
    t
  end

  def same_type?(a, b)
    return a.is_a?(IRStr) && b.is_a?(IRStr) && a.to_s == b.to_s if a.is_a?(IRStr) || b.is_a?(IRStr)
    if a.is_a?(Array) || b.is_a?(Array)
      return false unless a.is_a?(Array) && b.is_a?(Array) && a.length == b.length
      return a.each_with_index.all? { |v, i| same_type?(v, b[i]) }
    end
    a == b
  end

  # The candidates tried for a library function, at most, with --assume-calls: a call of one without a summary is opaque there.
  MAX_TRIES = 32

  # The statements and expressions of the functions still to do, from which workers are worth starting, and in one command to a worker.
  PARALLEL_FROM = 20_000
  BATCH = 3_000

  def initialize(functions, layouts, effects, infer_loan_ends, abi_sizes = {}, assume_calls = false, cache = nil, jobs = 1)
    @cache = cache
    @jobs = jobs
    @assume_calls = assume_calls
    @texts = {} # NAME => the text of its inferred summary
    @news = [] # the same, in the order found: what a worker is told
    @weights = {}
    @checks = {}
    @abi_sizes = abi_sizes
    @functions = {}
    functions.each { |f| @functions[bname(f[1])] = f }
    @layouts = layouts
    @layouts.apart_calls = assume_calls
    @effects = effects
    @infer_loan_ends = infer_loan_ends
    @inferred = []
    @clean = {} # NAME => for each run that found nothing, the callees that had no summary then (clean?)
    @facts = {} # NAME => what the text of the function says (LocalLifetime.facts_of), from its search until its check
    @reasons = {}
    @whys = []
    @unsummarized = {} # NAME => the callee without a contract that its body calls
    @callees = {}
    @closures = {} # NAME => the call operators of the closure types it names
    @functions.each do |name, f|
      @callees[name] = []
      @closures[name] = []
      weight = 0
      collect = lambda do |x|
        if x.is_a?(IRSym) && x.sig == '&' && VIRTUAL_CALLS.key?(x.name)
          VIRTUAL_CALLS[x.name].each { |c| @callees[name] << c if @functions.key?(c) && !@callees[name].include?(c) }
        elsif x.is_a?(IRSym) && x.sig == '&' && @functions.key?(x.name)
          @callees[name] << x.name unless @callees[name].include?(x.name)
        elsif x.is_a?(Array)
          weight += 1
          # A closure passed by value to a library call that calls it (`callable`): its operators are callees, inferred first.
          cty = x[0] == 'byval' ? x[1] : x[0] == 'slot' ? x[2] : nil
          if cty.is_a?(Array) && cty[0] == 'struct' && cty[1].is_a?(IRStr) && CLOSURE_OPS.key?(cty[1].to_s)
            CLOSURE_OPS[cty[1].to_s].each { |c| @callees[name] << c if @functions.key?(c) && !@callees[name].include?(c) }
          end
          i = -1
          while (i += 1) < x.length
            collect.call(x[i]) unless String === x[i] # (a name by itself is no reference)
          end
        elsif x.is_a?(IRStr) && CLOSURE_OPS.key?(x.to_s)
          @closures[name].concat(CLOSURE_OPS[x.to_s])
        end
      end
      collect.call(f.drop(4))
      collect.call(f[3]) unless CLOSURE_OPS.empty?
      @weights[name] = weight
    end
    @releases = assume_calls ? find_releases : {}
    order = []
    seen = {}
    visit = lambda do |name|
      next if seen[name]
      seen[name] = true
      @callees[name].each { |c| visit.call(c) }
      order << name
    end
    @functions.each_key { |name| visit.call(name) }
    @errors = []
    @found = {} # NAME => its inferred summary
    @signature_errors = {}
    @names = @functions.keys
    @index = {}
    @names.each_with_index { |name, i| @index[name] = i }
    @workers = nil
    @left = 0 # the weight of the functions that share has still to do
    @runs = []
    @body_sources = [] # the [argument, offset] pairs the last verified body returns (search_modes)
    called = {}
    @callees.each_value { |list| list.each { |c| called[c] = true } }
    order = order.reject { |name| @effects.lookup(name) || name == 'main' || (assume_calls && !called[name]) }
    # (a summary is for the function's callers, itself included; the check of the function needs none)
    place = {}
    order.each_with_index { |name, i| place[name] = i }
    if @jobs > 1 && order.sum { |name| @weights[name] } >= PARALLEL_FROM
      infer_beside(order, place)
    else
      order.each { |name| infer(name) }
    end
    @inferred = @found.keys.sort_by { |name| place[name] }.map { |name| @found[name] }
    @errors = @signature_errors.keys.sort_by { |name| place[name] }.flat_map { |name| @signature_errors[name] }
  end

  # What is known of the function NAME before a search: nothing to do (true), or false.
  def unsearchable?(name)
    # A body that calls a function without a contract has no summary, whatever is tried.
    # (With only numbers and external memory for arguments the call may be apart: LocalLifetime#apart_call?.)
    missing = @assume_calls ? uncontracted_callee(@functions[name], true) : nil
    @unsummarized[name] = missing if missing
    missing ? true : false
  end

  def infer(name)
    return if unsearchable?(name)
    key = @cache && search_key(name)
    text = key && @cache.read(key)
    take(name, text || search_text(name), text ? nil : key)
  end

  # The search of NAME, as a text: a line with the summary (or -), the callee without a contract that ended it (or -), for each run
  # that found nothing to report the names it asked a summary of in vain, and the errors of the signature. The last line says
  # whether the result may be kept.
  def search_text(name)
    MayFree.asked!
    LocalLifetime.forget_callees
    f = @functions[name]
    @tries = @assume_calls && SYSTEM_FUNCTIONS.key?(name) ? MAX_TRIES : nil
    @runs = []
    @failed = {} # the text of a candidate => its FailedRun
    @clean_runs = {} # the text of a candidate => [its checker, 'open' or 'closed'], of a run with no error
    @passed_on = {}
    @unset = {}
    @stuck = false
    @observed = {} # the text of a form => what observed_intos saw, nil where it was refused
    @whys = []
    @hopeless = nil
    form = search(f)
    form = tell_passed(f, name, form) if form
    errors = []
    # The body returns a borrow of an argument that the signature does not let the result borrow from.
    declared = form && declared_sources(f)
    if declared
      form[2].each do |g|
        next unless g.is_a?(Array) && g[0] == 'from-arg' && !declared.include?(g[1].to_i)
        next unless @body_sources.any? { |i, _off| i == g[1].to_i } # a body that never returns verifies any source
        errors << "#{name}: lifetime-signature: #{f[3].drop(1)[g[1].to_i][1]}"
      end
    end
    # (the check of the function, after the searches of the others, reads the same text: check_text)
    facts = LocalLifetime.facts_of(f)
    @facts[name] = facts if facts
    out = "summary #{form ? form_text(form) : '-'}\nstopped #{@hopeless || '-'}\n"
    @whys.uniq.first(WHYS).each { |why| out << "why #{why}\n" } if form.nil? && !@hopeless
    clean_runs(name, form).each { |names| out << "clean #{names.join(' ')}\n" }
    errors.each { |e| out << "error #{e}\n" }
    out << (MayFree.asked! || !errors.empty? ? "once\n" : "kept\n")
  end

  # The runs of the last search of NAME that found nothing to report, with every contract they asked for as it is now that its
  # summary is FORM: for each, the names that had none (see clean?). One with none of those is enough.
  def clean_runs(name, form)
    return [] if @runs.empty?
    now = form ? @effects.with(name, form) : @effects
    runs = @runs.filter_map do |log|
      next unless log.all? { |callee, entry| entry.nil? || now.lookup(callee) == entry }
      log.keys.select { |callee| log[callee].nil? }.sort
    end
    runs.include?([]) ? [[]] : runs.uniq
  end

  # Notes what search_text said of NAME; under KEY in the cache too.
  def take(name, text, key)
    lines = text.split("\n")
    @cache.write(key, text) if key && lines[-1] == 'kept'
    lines.each do |line|
      at = line.index(' ')
      next unless at
      head = line[0...at]
      rest = line[(at + 1)..-1]
      case head
      when 'summary'
        note(name, rest) unless rest == '-'
      when 'stopped'
        @unsummarized[name] = rest unless rest == '-'
      when 'why'
        (@reasons[name] ||= []) << rest
      when 'clean'
        (@clean[name] ||= []) << rest.split(' ')
      when 'error'
        (@signature_errors[name] ||= []) << rest
      end
    end
  end

  # TEXT is the summary of NAME from now on.
  def note(name, text)
    form = parse_forms(text)[0]
    @effects.add(name, form)
    @found[name] = form
    @texts[name] = text
    @news << "+#{@index[name]} #{text}"
  end

  # The searches on several processes. A function is searched once its callees that come before it are done, as in the order of one
  # process, so each search sees the summaries that it would see there.
  def infer_beside(order, place)
    waits = {}
    after = {}
    order.each do |name|
      before = (@callees[name] + @closures[name]).uniq.select { |c| place[c] && place[c] < place[name] }
      waits[name] = before.length
      before.each { |c| (after[c] ||= []) << name }
    end
    ready = order.select { |name| waits[name] == 0 }
    @left = order.sum { |name| @weights[name] }
    done = lambda do |name|
      @left -= @weights[name]
      (after[name] || []).each do |n|
        waits[n] -= 1
        ready << n if waits[n] == 0
      end
    end
    keys = {}
    share('search', ready, lambda { |name, text| take(name, text, keys[name]) }, done) do |name|
      next true if unsearchable?(name)
      if @cache
        keys[name] = search_key(name)
        text = @cache.read(keys[name])
        if text
          take(name, text, nil)
          next true
        end
      end
      false
    end
  end

  # Hands the functions of READY (which DONE may add to) to the workers, WHAT ('search' or 'check') to do with each, and gives TAKE
  # each result. The block is asked first, in this process: true when there is nothing left to do for a function.
  def share(what, ready, take, done)
    todo = [] # asked, and to be done
    at = 0
    todo_at = 0
    busy = {}
    until at == ready.length && todo_at == todo.length && busy.empty?
      moved = false
      while at < ready.length
        name = ready[at]
        at += 1
        moved = true
        yield(name) ? done.call(name) : todo << name
      end
      if todo_at < todo.length
        # The heaviest first: what is left at the end is short.
        rest = todo.drop(todo_at).sort_by { |name| -@weights[name] }
        todo = rest
        todo_at = 0
        # Few and light, with nothing on the way: this process does them (a worker costs a fork and copies of what it writes to).
        if @workers.nil? && (@left < PARALLEL_FROM || !start_workers)
          name = todo[0]
          todo_at = 1
          take.call(name, do_here(what, name))
          done.call(name)
          next
        end
        @workers.count.times do |i|
          break if todo_at == todo.length
          next if busy[i] || @gone[i]
          unless @workers.alive?(i)
            @gone[i] = true
            next
          end
          batch = []
          weight = 0
          while todo_at < todo.length && (batch.empty? || weight + @weights[todo[todo_at]] <= BATCH)
            batch << todo[todo_at]
            weight += @weights[todo[todo_at]]
            todo_at += 1
          end
          @workers.ask(i, @news.drop(@told[i]), "#{what} #{batch.map { |name| @index[name] }.join(' ')}")
          @told[i] = @news.length
          busy[i] = batch
          moved = true
        end
        if busy.empty? # every worker is gone
          name = todo[todo_at]
          todo_at += 1
          take.call(name, do_here(what, name))
          done.call(name)
          next
        end
      end
      busy.keys.each do |i|
        text = @workers.answer(i)
        next if text == :none
        moved = true
        batch = busy.delete(i)
        parts = text ? text.split("\f") : []
        @gone[i] = true unless text
        batch.each_with_index do |name, k|
          take.call(name, parts[k] || do_here(what, name))
          done.call(name)
        end
      end
      sleep 0.001 unless moved
    end
  end

  def do_here(what, name)
    what == 'search' ? search_text(name) : check_text(name)
  end

  # Whether there are workers now (none without a directory for their answers, or when no process can be made).
  def start_workers
    return false if @jobs < 2
    @gone = {}
    @workers = BorrowWorkers.new(@jobs) do |line|
      if line.start_with?('+')
        at = line.index(' ')
        note(@names[line[1...at].to_i], line[(at + 1)..-1])
        nil
      else
        what, *which = line.split(' ')
        which.map { |i| do_here(what, @names[i.to_i]) }.join("\f")
      end
    end
    @told = Array.new(@jobs, @news.length)
    true
  rescue SystemCallError, ArgumentError
    @jobs = 1
    false
  end

  # The checks of FUNCTIONS with the summaries found, as check_text has them, name => text: those kept, and with several processes
  # the others too.
  def check_all(functions)
    # (a function that needs no check is not looked at again)
    @facts.keys.each { |name| @facts.delete(name) if clean?(name) }
    names = functions.map { |f| bname(f[1]) }.reject { |name| clean?(name) || (@assume_calls && SYSTEM_FUNCTIONS.key?(name)) }
    names = names.reject { |name| @unsummarized[name] && !@effects.lookup(@unsummarized[name]) } unless @assume_calls
    keys = {}
    if @cache
      names = names.reject do |name|
        keys[name] = @cache.key('check', @functions[name], @texts)
        text = @cache.read(keys[name])
        @checks[name] = text if text
      end
    end
    @check_keys = keys
    return if @jobs < 2 || names.length < 2 || names.sum { |name| @weights[name] } < PARALLEL_FROM
    @left = names.sum { |name| @weights[name] }
    share('check', names, lambda { |name, text| keep_check(name, text) }, lambda { |name| @left -= @weights[name] }) { |_name| false }
  end

  def keep_check(name, text)
    @checks[name] = text
    key = @check_keys && @check_keys[name]
    @cache.write(key, text) if key && text.end_with?("kept\n")
  end

  # What the check of NAME found, [refusal or nil, errors, what was assumed or nil].
  def check(name)
    keep_check(name, check_text(name)) unless @checks[name]
    refused = nil
    errors = []
    assumed = nil
    @checks[name].split("\n").each do |line|
      at = line.index(' ')
      next unless at
      rest = line[(at + 1)..-1]
      case line[0...at]
      when 'refused' then refused = rest
      when 'error' then errors << rest
      when 'assumed' then assumed = rest
      end
    end
    [refused, errors, assumed]
  end

  def check_text(name)
    MayFree.asked!
    LocalLifetime.forget_callees
    f = @functions[name]
    # --assume-calls: a statement that cannot be checked is opaque, and refuses no function. The summaries are of functions
    # that are checked whole; a call of any other is one without a contract.
    @layouts.assume_calls = @assume_calls
    out = +''
    facts = @facts.delete(name)
    LocalLifetime.recall_facts(f, facts) if facts
    begin
      # (a refused type of a local, `volatile`, is raised where the checker is made)
      checker = LocalLifetime.new(f, @infer_loan_ends, @layouts, @effects, @abi_sizes)
      checker.gate = true
      checker.refuse_large if @assume_calls && uncontracted_callee(f)
      checker.run
      raise BorrowRefused, 'a loan in a recursive value may be of another part of it' if checker.vague
      confirmed(checker, f).each { |e| out << "error #{e}\n" }
      out << "assumed #{checker.assumed}\n" if checker.assumed
    rescue BorrowRefused => e
      out = "refused #{e.message}\n"
    end
    out << (MayFree.asked! || out.start_with?('error ') ? "once\n" : "kept\n")
  end

  # The errors of CHECKER, a run on F, that some path has which a run of the program may take (PathFacts).
  def confirmed(checker, f)
    return checker.errors if checker.errors.empty? || !@layouts.lenient_init || @layouts.rust
    again = LocalLifetime.new(f, @infer_loan_ends, @layouts, @effects, @abi_sizes)
    again.gate = true
    return checker.errors unless again.split_paths
    begin
      again.run
    rescue BorrowRefused
      return checker.errors
    end
    # (a path by itself may have errors of other kinds, which say as little as the first run's)
    kept = checker.errors & again.errors
    again.vague || (kept.empty? && !again.errors.empty?) ? checker.errors : kept
  end

  # A function without a contract that the body of F calls, other than F, or nil. (The names of the C runtime, `__throw`, are left to
  # the check, which knows some of them, and so is std::terminate, which the landing pad of a destructor calls and nothing may reach.)
  # With NEAR only a call that is given a local's address.
  def uncontracted_callee(f, near = false)
    own = bname(f[1])
    work = [f]
    until work.empty?
      x = work.pop
      x.each { |y| work << y if y.is_a?(Array) }
      next unless x[0] == 'call' && x[2].is_a?(IRSym) && x[2].sig == '&'
      n = x[2].name
      next if n == own || n == '_ZSt9terminatev' || VIRTUAL_CALLS.key?(n) || (n.start_with?('_') && !n.start_with?('_Z'))
      return n unless @effects.lookup(n) || (near && x.drop(3).none? { |a| !%w[byval sret].include?(bh(a)) && names_local?(a) })
    end
    nil
  end

  def names_local?(x)
    x.is_a?(IRSym) ? x.sig == '$' : x.is_a?(Array) && x.any? { |y| names_local?(y) }
  end

  # (result-sources %N...) of a function, as parameter indexes; nil without the fact. The fact states what the
  # function's signature promises its callers: a result that borrows from these parameters and no other. A caller of
  # a Rust function is checked by rustc against the signature, not the body, so the summary's sources are all of them
  # (search_plain widens each candidate), and a body that returns a borrow of another parameter breaks the signature.
  def declared_sources(f)
    fact = f.drop(4).find { |x| bh(x) == 'result-sources' }
    return nil unless fact
    params = f[3].drop(1)
    fact.drop(1).map { |reg| params.index { |p| p[1] == reg } }.compact
  end

  # Width and alignment of a memory argument type, or nil if no contract can name it.
  # A void pointee has no bytes: such an argument can only be addr (see address_only).
  UNSIZED_TYPE = {size: nil}.freeze
  VOID_TYPE = {size: 0, align: 1, used: [], objects: []}.freeze

  def memory_type(ty)
    return VOID_TYPE if ty == 'void'
    return nil if bh(ty) == 'struct' && !@layouts.lookup(ty)
    return nil unless BorrowLayouts::PRIMITIVES.key?(ty) || bh(ty) == 'ptr' || bh(ty) == 'struct' || bh(ty) == 'array'
    @layouts.field_type(ty, [])
  rescue BorrowRefused, BadIR
    nil
  end

  # Summary inference. A function the plain search gives no summary, because it reads through a plain pointer member of an
  # argument (a pointer loaded from argument memory has unknown provenance), is searched again with `(held K OFF MODE)`
  # offered for those members: all of an argument's at once, then one at a time (a body that rebinds one member and reads
  # another). Verification of the candidate is unchanged, so this can only add summaries, and a function that already has one
  # keeps it byte for byte.
  # A Rust reference argument is only external memory for a body that no other summary fits: a caller's local would not
  # do. So such a function is searched without that choice first, the pointer members it reaches included.
  def search(f)
    views = f.any? { |x| bh(x) == 'infer-intact' } || SPECIAL_MEMBERS.any? { |t| bname(f[1]).include?(t) } ? NO_VIEWS : base_views(f)
    unless views.empty?
      # First with each such argument as the base object the body casts it to (see base_views). Only the plain search and its
      # members: an argument is never made external memory because its base's bytes did not do.
      @hopeless = nil
      @passed_on = {}
      @outside = @holding = NOTHING_OUTSIDE
      @arg_views = views
      @base_view = true
      @view_ended = false
      begin
        form = search_members(f)
      ensure
        @arg_views = nil
        @base_view = false
        @view_ended = false
      end
      return form if form && base_view_form?(form, views)
      @unset = {}
      @stuck = false
    end
    @hopeless = nil
    @passed_on = {} # the arguments that a run found passed on as external memory
    @outside = @holding = NOTHING_OUTSIDE
    return search_members(f) || search_derived(f) || (@assume_calls ? search_outside(f) : nil) unless f.any? { |x| bh(x) == 'infer-intact' }
    @no_external = true
    begin
      form = search_members(f)
    ensure
      @no_external = false
    end
    form || search_members(f)
  end

  NOTHING_OUTSIDE = [].freeze
  OUTSIDE_CANDIDATES = 8
  NO_VIEWS = {}.freeze
  # A constructor or destructor by its Itanium name (a name that has one of these inside an identifier matches too, which only
  # keeps the whole type). It makes or ends its whole object, whatever bytes its body touches, so it is not tried as a base: a
  # destructor that only runs the base's still ends the members a caller may hold a reference to, and a constructor that only runs
  # the base's would leave a caller that copies the object with an `uninitialized` where it is refused today ("Objects with
  # uninitialized members").
  SPECIAL_MEMBERS = %w[C1E C2E C3E D0Ev D1Ev D2Ev].freeze
  OUTSIDE_RANGE = 'local access is outside its storage range'.freeze # (LocalLifetime#check_range)

  # The pointer arguments of F whose body names a base class that lies at their offset 0 and is less than the whole object:
  # I => that type, the largest of them (a first member is not tried: the search costs runs, and it is the conversion to a base
  # that passes the object where less is taken). `int f(D &r) { return k(r); }` with `k(B)` copies the B of `*r` and
  # nothing else, so what f needs of its argument is a B: the summary `(read (struct "B"))`, which asks a caller for the B's bytes
  # only (a D whose own members are unset is no `uninitialized`). The candidate is verified as any other, with the region `*%I` the
  # B's bytes: a body that reaches a byte after them is `outside its storage range`, and the search goes on with the whole type.
  def base_views(f)
    out = NO_VIEWS
    f[3].drop(1).each_with_index do |p, i|
      next unless bh(p) == 'param'
      ty = unconst(p[3])
      next unless bh(ty) == 'ptr' && ty.length == 2
      pointee = unconst(ty[1])
      next unless bh(pointee) == 'struct'
      desc = @layouts.lookup(pointee)
      next unless desc && !desc[:opaque] && desc[:bases]
      whole = @layouts.extent(pointee)
      best = nil
      named = nil
      desc[:bases].each do |k|
        t = ['struct', IRStr.new(k[1])]
        e = @layouts.extent(t)
        next unless e > 0 && e < whole && (best.nil? || e > @layouts.extent(best))
        if named.nil?
          named = {}
          f.drop(4).each { |x| named_structs(x, named, true) }
        end
        best = t if named[k[1]]
      end
      next unless best
      out = {} if out.equal?(NO_VIEWS)
      out[i] = best
    end
    out
  end

  # Then, for a body that the argument's own type gave no summary (it reached past the bytes of the type, or returns a pointer to
  # more than them), with each such argument as the larger class that the body casts it down to (derived_views).
  def search_derived(f)
    return nil if @hopeless
    views = derived_views(f)
    return nil if views.empty?
    @arg_views = views
    form = search_members(f)
    @hopeless = nil unless form
    form
  ensure
    @arg_views = nil
  end

  # The pointer arguments of F that its body may cast down: I => the largest struct type that the body casts a pointer to, where
  # the argument's own type is an empty class (a CRTP base) or a base at offset 0 of that type (`std::_Rb_tree_node_base *` to `_Rb_tree_node<T> *`,
  # `static_cast<Derived *>(this)`). The summary then names the larger type, `(read (struct "D"))` for a parameter `B *`, and each
  # side is checked against it as against any summary: the body with the region `*%I` the D's bytes, and a caller as for a callee
  # that takes a `D *`. So the cast is not trusted: a caller whose pointer names a B alone, a B in an object of another class, or the
  # B that a region or loan of its own covers has no D there, and is refused (`outside its storage range`, `does not match a declared
  # subobject`).
  def derived_views(f)
    out = NO_VIEWS
    casts = nil
    f[3].drop(1).each_with_index do |p, i|
      next unless bh(p) == 'param'
      ty = unconst(p[3])
      next unless bh(ty) == 'ptr' && ty.length == 2
      pointee = unconst(ty[1])
      next unless bh(pointee) == 'struct'
      desc = @layouts.lookup(pointee)
      next unless desc && !desc[:opaque] && desc[:objects]
      own = @layouts.key(pointee)
      empty = desc[:used].empty? && desc[:objects] == [[0, own]]
      whole = @layouts.extent(pointee)
      if casts.nil?
        casts = {}
        f.drop(4).each { |x| cast_structs(x, casts) }
      end
      best = nil
      casts.each_key do |name|
        t = ['struct', IRStr.new(name)]
        d = @layouts.lookup(t)
        next unless d && !d[:opaque] && d[:objects] && @layouts.extent(t) > (empty ? 0 : whole)
        # Not a class with a union whose active member is unknown (std::optional's payload): no byte of it is required or
        # followed, so a pointer into it that the view's summary returned would make a read of a value nobody set pass.
        next unless d[:unions].empty?
        next unless empty || d[:objects].include?([0, own])
        best = t if best.nil? || @layouts.extent(t) > @layouts.extent(best)
      end
      next unless best
      out = {} if out.equal?(NO_VIEWS)
      out[i] = best
    end
    out
  end

  # The struct types that X casts a pointer to, into OUT.
  def cast_structs(x, out)
    return unless x.is_a?(Array)
    if x[0] == 'bitcast' && x.length == 3 && bh(x[1]) == 'ptr' && x[1].length == 2
      t = unconst(x[1][1])
      out[t[1].to_s] = true if bh(t) == 'struct' && t.length == 2 && t[1].is_a?(IRStr)
    end
    x.each { |y| cast_structs(y, out) }
  end

  # Whether FORM, found with the arguments VIEWS as their bases, says of each that the body reads or writes the base: only that is
  # what the view is for. An argument that is only addressed needs no byte of either type, and one that is external memory is so
  # for the whole type's search to say, so those keep the summary they had. Nor may the result be memory that such an argument
  # `owned`: a pointer past the base's bytes (`&p.second` with the argument seen as its `first`) is not checked against an owned
  # source, and what lies there is the rest of the caller's object, which the whole type names by its offset.
  def base_view_form?(form, views)
    views.keys.all? { |i| %w[read write init].include?(form[6][i + 1][0]) && !owned_source?(form[2], i.to_s) }
  end

  # Whether the result part X of a summary names memory that argument K (a text) owns, as a source of the result or of an into effect.
  def owned_source?(x, k)
    return false unless x.is_a?(Array)
    return true if x[0] == 'owned' && x[1] == k
    x.any? { |y| owned_source?(y, k) }
  end

  # The struct types that X names, into OUT (a cast to one, a temporary of one, a by-value argument), and those that the functions
  # of this module which it calls take a pointer to (a derived object is passed to a base's function without a cast).
  def named_structs(x, out, calls)
    if x.is_a?(IRSym)
      g = calls && x.sig == '&' ? @functions[x.name] : nil
      g[3].each { |p| named_structs(p, out, false) } if g
      return
    end
    return unless x.is_a?(Array)
    if x.length == 2 && x[0] == 'struct' && x[1].is_a?(IRStr)
      out[x[1].to_s] = true
      return
    end
    x.each { |y| named_structs(y, out, calls) }
  end

  # Then with some of the pointer arguments external memory, which is all that their pointers reach (a walk along `f->parent`, an
  # object of a type without a layout, a callee without a contract), or with arguments that hold external pointers only (@holding). The
  # callers that pass a local are then the ones without a contract, not all of them.
  def search_outside(f)
    pointers = []
    must = []
    f[3].drop(1).each_with_index do |p, i|
      next unless bh(p) == 'param'
      ty = unconst(p[3])
      next unless bh(ty) == 'ptr'
      pointee = unconst(ty[1])
      next unless pointee == 'void' || bh(pointee) == 'struct' || (pointee.is_a?(String) && BorrowLayouts::PRIMITIVES.key?(pointee))
      pointers << i
      must << i unless memory_type(pointee)
    end
    return nil if pointers.length > OUTSIDE_CANDIDATES
    stopped = @hopeless
    @holding = holding_outside(f)
    return nil if pointers.empty? && @holding.empty?
    # All of them first: a body that this does not explain is not explained by fewer. Then without each that need not be.
    form = search_with_outside(f, pointers)
    @hopeless ||= stopped unless form
    return form if form.nil? || pointers == must
    if must.empty? && !@holding.empty? && pointers.length > 1
      fewer = search_with_outside(f, [])
      return fewer if fewer
    end
    (pointers - must).reverse_each do |i|
      fewer = search_with_outside(f, pointers - [i])
      next unless fewer
      form = fewer
      pointers -= [i]
    end
    form
  ensure
    @outside = NOTHING_OUTSIDE
    @holding = NOTHING_OUTSIDE
  end

  def search_with_outside(f, set)
    @hopeless = nil
    @outside = set
    search_plain(f)
  end

  # Whether F calls `free` or operator delete with anything but the memory that it got from operator new itself: `new T(...)` releases that
  # when the constructor throws.
  def frees_given?(f)
    body = f.drop(4)
    return false unless names_any?(body, HeapUse::FREES)
    lets = {}
    stores = {} # SLOT => the values stored there, nil where anything else names it
    freed = []
    walk = lambda do |x|
      if x.is_a?(IRSym)
        stores[x.name] = nil if x.sig == '$'
        freed << nil if x.sig == '&' && HeapUse::FREES.key?(x.name)
        next
      end
      next unless x.is_a?(Array)
      case x[0]
      when 'slot', 'decl', 'scope-end', 'loc' then next
      when 'let' then lets[x[1]] = x[3]
      when 'load'
        next if x[2].is_a?(IRSym)
      when 'store'
        if x[2].is_a?(IRSym) && x[2].sig == '$'
          stores[x[2].name] = (stores[x[2].name] || []) << x[3] unless stores.key?(x[2].name) && stores[x[2].name].nil?
          next walk.call(x[3])
        end
      when 'call'
        if x[2].is_a?(IRSym) && x[2].sig == '&' && HeapUse::FREES.key?(x[2].name)
          freed << x[3]
          next x.drop(3).each { |y| walk.call(y) }
        end
      end
      x.each { |y| walk.call(y) }
    end
    walk.call(body)
    freed.any? { |v| !own_memory?(v, lets, stores, 0) }
  end

  OPERATOR_NEW = %w[_Znwm _Znam _ZnwmSt11align_val_t _ZnamSt11align_val_t].to_h { |n| [n, true] }.freeze

  # Whether V is always what operator new gave this function.
  def own_memory?(v, lets, stores, depth)
    return false if depth > 8
    return lets.key?(v) && own_memory?(lets[v], lets, stores, depth + 1) if v.is_a?(String)
    return false unless v.is_a?(Array)
    case v[0]
    when 'bitcast' then own_memory?(v[2], lets, stores, depth + 1)
    when 'call' then v[2].is_a?(IRSym) && v[2].sig == '&' && OPERATOR_NEW.key?(v[2].name)
    when 'load'
      from = v[2].is_a?(IRSym) && v[2].sig == '$' ? stores[v[2].name] : nil
      from ? from.all? { |w| own_memory?(w, lets, stores, depth + 1) } : false
    else false
    end
  end

  # The functions of the program that call `free` or operator delete, and those that call one of them, NAME => true.
  def find_releases
    callers = {}
    @callees.each { |name, list| list.each { |c| (callers[c] ||= []) << name } }
    found = {}
    work = @functions.keys.select { |name| !SYSTEM_FUNCTIONS.key?(name) && frees_given?(@functions[name]) }
    until work.empty?
      name = work.pop
      next if found[name] || SYSTEM_FUNCTIONS.key?(name)
      found[name] = true
      work.concat(callers[name]) if callers[name]
    end
    found
  end

  # The cache's key of the search of the function NAME.
  def search_key(name)
    @cache.key(@releases[name] ? 'search releases' : 'search', @functions[name], @texts)
  end

  def names_any?(x, names)
    return x.sig == '&' && names.key?(x.name) if x.is_a?(IRSym)
    x.is_a?(Array) && x.any? { |y| names_any?(y, names) }
  end

  # The arguments that hold pointers a summary may say are external memory before the call. None of a function that releases memory: the
  # checker takes external memory as what nothing ends, and its summary would hide from the caller that a pointer it still has, which
  # the object gave out, dangles after the object's destructor.
  def holding_outside(f)
    return NOTHING_OUTSIDE if @releases[bname(f[1])]
    params = f[3].drop(1)
    params.each_index.select do |i|
      next false unless bh(params[i]) == 'param'
      ty = unconst(params[i][3])
      next false unless %w[ptr byval].include?(bh(ty)) && memory_type(unconst(ty[1]))
      !@layouts.outside_offsets(unconst(ty[1])).empty?
    end
  end

  # The summary FORM without each (outside K) that the body does not need, and its check.
  def drop_outside(f, name, form, checker)
    form[2].select { |g| g.is_a?(Array) && g[0] == 'outside' }.each do |g|
      candidate = form.dup
      candidate[2] = form[2].reject { |h| h.equal?(g) }
      begin
        again = run_with(f, name, candidate)
      rescue BorrowRefused, BadIR
        next
      end
      form, checker = candidate, again if again.errors.empty?
    end
    [form, checker]
  end

  # The summary FORM with (passed K KIND) for each external argument that the body only passes on to callees that do not keep the
  # pointer. An inferred external argument is one that the body may keep (it stores it into an external field, say), so a caller
  # may not pass memory that a place owns, which ends with its owner. Where the body is checked once more with such arguments as
  # read ones (a void pointee: address only) and all that is reported is that they are passed on as external memory, to callees
  # that do not keep them (LocalLifetime#ext_passed, and none in ext_kept), the body does nothing else with those pointers: a
  # region's pointer that is stored, returned or written through is reported, and a refusal ends the run. Then the caller may pass
  # owned memory as it may to those callees, the owner's loan live for the call (exclusive: one of them frees the memory).
  def tell_passed(f, name, form)
    params = f[3].drop(1)
    args = form[6].drop(1)
    asked = []
    args.each_with_index do |(mode, ty), i|
      next unless mode == 'external' && params[i]
      asked << i if ty == 'void' || (ty.is_a?(String) && BorrowLayouts::PRIMITIVES.key?(ty)) || (bh(ty) == 'struct' && @layouts.lookup(ty))
    end
    return form if asked.empty? || asked.length > PASSED_CANDIDATES
    found = passed_run(f, name, form, params, asked)
    # (one that is kept hides nothing of the others, but a refusal for one ends the run for all)
    found = asked.flat_map { |i| passed_run(f, name, form, params, [i]) } if found.empty? && asked.length > 1
    return form if found.empty?
    # A function that calls itself runs the candidate as its own hypothesis there, which keeps nothing: a pointer that it passes
    # to itself in another position (f(h, g) from f(g, h)) is kept where that one is. So it says nothing unless all are passed on.
    return form if names_itself?(f, name) && found.length != args.count { |mode, _ty| mode == 'external' }
    out = form.dup
    out[2] = form[2] + found.map { |i, kind| ['passed', i.to_s, kind] }
    begin
      @effects.with(name, out)
    rescue BorrowRefused, BadIR
      return form
    end
    out
  end

  PASSED_CANDIDATES = 4

  # [K, KIND] for each of the external arguments ASKED of FORM that a run with them as regions shows only passed on.
  def passed_run(f, name, form, params, asked)
    candidate = form.dup
    candidate[6] = form[6].each_with_index.map do |arg, at|
      next arg unless at > 0 && asked.include?(at - 1)
      # (a span for a scalar: the body may move the pointer and pass it on to a callee that reads on, which keeps nothing either)
      [arg[1] == 'void' ? 'addr' : arg[1].is_a?(String) ? 'span' : 'read', arg[1]]
    end
    begin
      effects = @effects.with(name, candidate)
      effects.log = {}
      checker = LocalLifetime.new(f, @infer_loan_ends, @layouts, effects, @abi_sizes)
      checker.run
    rescue BorrowRefused, BadIR
      return []
    end
    regions = asked.map { |i| '*' + params[i][1] }
    only = checker.errors.all? do |e|
      _fn, kind, place = e.split(': ', 3)
      # (with --ir-loc the place is followed by where it is)
      kind == 'external-argument' && regions.any? { |r| place == r || place.start_with?(r + ' at ') }
    end
    return [] unless only
    found = []
    asked.each_with_index do |i, k|
      kind = checker.ext_passed[regions[k]]
      found << [i, kind] if kind && !checker.ext_kept[regions[k]]
    end
    found
  end

  # The summary FORM with (into K OFF (external)) for each pointer that its check CHECKER saw left external at every return.
  def tell_outside(f, name, form, checker)
    return form unless @assume_calls && f.none? { |x| bh(x) == 'infer-intact' }
    params = f[3].drop(1)
    left = []
    form[6].drop(1).each_with_index do |(mode, ty), i|
      next unless %w[init write].include?(mode)
      @layouts.outside_offsets(ty).each do |off|
        next unless checker.left_outside[['*' + params[i][1], off]] && @layouts.out_pointer_type(ty, off)
        next if form[2].any? { |g| g.is_a?(Array) && %w[into intact held].include?(g[0]) && g[1] == i.to_s && g[2] == off.to_s }
        left << ['into', i.to_s, off.to_s, ['external']]
      end
    end
    return form if left.empty? || left.length > INTACT_CANDIDATES
    candidate = form.dup
    candidate[2] = form[2] + left
    begin
      @effects.with(name, candidate)
      # (The run that saw it is the check of it, unless the function calls itself.)
      return form if names_itself?(f, name) && !run_with(f, name, candidate).errors.empty?
    rescue BorrowRefused, BadIR
      return form
    end
    candidate
  end

  # The plain pointer members of a type that a summary may name: @no_external says that the function is a Rust one.
  def member_offsets(ty)
    @no_external ? @layouts.rust_pointer_offsets(ty) : @layouts.plain_pointer_offsets(ty)
  end

  def search_members(f)
    @last_refusal = nil
    @member_moved = false
    @member_spans = {} # [argument, offset] => true: the plain pointer members whose pointer the body moves, (held K OFF span)
    form = search_plain(f)
    return form if form
    return nil unless @last_refusal && (@last_refusal.include?('provenance') || @member_moved || (@no_external && ['a by-value argument holds', 'outside its storage range'].any? { |t| @last_refusal.include?(t) }))
    members = []
    f[3].drop(1).each_with_index do |p, i|
      ty = p[3]
      ty = ty[1] if bh(ty) == 'const' && ty.length == 2
      next unless bh(ty) == 'ptr' || (@no_external && bh(ty) == 'byval')
      pointee = unconst(ty[1])
      next unless bh(pointee) == 'struct' || (@no_external && bh(pointee) == 'ptr')
      member_offsets(pointee).each { |off| members << [i, off] }
    end
    return nil if members.empty? || members.length > LOADED_CANDIDATES
    @ptr_held_pass = true
    begin
      @ptr_held_only = nil
      form = search_plain(f)
      if form.nil? && members.length > 1
        members.each do |m|
          @ptr_held_only = m
          form = search_plain(f)
          break if form
        end
      end
      # Then a Rust function's members of those members (`q.w.r`).
      if form.nil? && @no_external && @last_refusal && @last_refusal.include?('provenance')
        @ptr_nested_pass = true
        members.each do |m|
          @ptr_held_only = members.length > 1 ? m : nil
          form = search_plain(f)
          break if form
        end
        if form.nil? && members.length > 1
          @ptr_held_only = nil
          form = search_plain(f)
        end
      end
    ensure
      @ptr_held_pass = false
      @ptr_nested_pass = false
      @ptr_held_only = nil
    end
    form
  end

  RESULT_CANDIDATES = 24

  # The places that a pointer to POINTEE at O of the result K may point into: each place of that type in an argument, and
  # the objects that the arguments' own pointers refer to.
  def result_sources(slots, k, o, pointee)
    out = []
    desc = memory_type(unconst(pointee))
    slots.each_with_index do |(_reg, ty, d, kind), j|
      next if j == k || kind == 'sret'
      member_offsets(ty).each { |off| out << [k, o, j, ['loaded', j.to_s, off.to_s]] } if d || kind == 'byval'
      next unless d && desc && desc[:size] > 0 && d[:size] >= desc[:size]
      at = 0.step(d[:size] - desc[:size], desc[:align]).to_a
      # (Of a type as small as a str's byte, or one whose places would overlap, the fields only: a String's bytes, a Vec's Strings.)
      if @no_external && bh(ty) == 'struct' && (at.length > RESULT_CANDIDATES / 2 || (at.length > 1 && desc[:size] > desc[:align]))
        at = at.select { |off| @layouts.typed_at?(ty, off, pointee) }
      end
      at.each do |off|
        out << [k, o, j, ['from-arg', j.to_s, off.to_s, kind == 'readonly' ? 'shared' : 'exclusive']]
      end
    end
    out
  end

  def search_plain(f)
    name = bname(f[1])
    ret = f[2][1]
    params = f[3].drop(1)
    readonly = f.drop(4).select { |x| bh(x) == 'readonly' }.map { |x| x[1] }
    slots = []
    params.each_with_index do |p, i|
      if bh(p) == 'sret'
        # The result buffer: initialized by the callee, its one choice is init.
        desc = memory_type(p[2])
        return no_type(p[2]) unless desc
        slots << [p[1], p[2], desc, 'sret']
        next
      end
      ty = unconst(p[3]) # a const pointer parameter, such as a destructor's this
      if bh(ty) == 'byval'
        return no_type(ty[1]) unless bh(ty[1]) == 'struct' && @layouts.lookup(ty[1])
        slots << [p[1], ty[1], nil, 'byval']
      elsif bh(ty) == 'ptr'
        pointee = unconst(ty[1])
        next slots << [p[1], pointee, nil, 'outside'] if @outside.include?(i)
        # (the class that the argument is tried as: base_views, derived_views)
        pointee = @arg_views[i] if @arg_views && @arg_views[i]
        desc = memory_type(pointee)
        # A struct without a record (a class that is only declared here, a pimpl's Impl or sqlite3; one of over 4096 bytes; one
        # with a member the front end does not describe): nothing can be said of its bytes, so the one thing the argument can be
        # is external memory, as it is to a body without a summary. An access through it is an (open) summary's, a caller
        # passes external memory only, and a local's address stored there is refused, as for any external argument.
        next slots << [p[1], pointee, nil, 'outside'] if desc.nil? && bh(pointee) == 'struct' && pointee.length == 2 && pointee[1].is_a?(IRStr)
        return no_type(pointee) unless desc
        # The fifth entry: a pointer to const (a const reference), which a member bound to it may not write through.
        slots << [p[1], pointee, desc, readonly.include?(p[1]) ? 'readonly' : nil, bh(ty[1]) == 'const']
      elsif ty.is_a?(String) && BorrowLayouts::PRIMITIVES.key?(ty)
        slots << [p[1], ty, nil]
      else
        return no_type(ty)
      end
    end
    aliases = [nil]
    if bh(ret) == 'ptr'
      # (Of a type without a layout, only a pointer that an argument held can be named, or external memory.)
      result = memory_type(unconst(ret[1])) || (bh(unconst(ret[1])) == 'struct' && UNSIZED_TYPE)
      return no_type(ret[1]) unless result
      readonly = bh(ret[1]) == 'const'
      aliases = []
      slots.each_with_index do |(_reg, _ty, desc), i|
        next unless desc && result[:size]
        # A void result is the pointer of a void argument (placement new), not an offset into a described one.
        next if result[:size] == 0 && desc[:size] != 0
        0.step(desc[:size] - result[:size], result[:align]) { |off| aliases << [i, off, readonly] }
      end
      # Then memory an argument owns (a string's buffer), which no offset of it names.
      slots.each_with_index { |(_reg, _ty, desc), i| aliases << [i, 'owned', readonly] if desc && result[:size] && result[:size] != 0 && desc[:size] != 0 }
      # Then the pointer an argument holds, as it was on entry (a getter of a pointer member): (loaded K OFF).
      slots.each_with_index do |(_reg, ty, desc, kind), i|
        if kind == 'byval'
          # The pointer a by-value argument holds (an iterator's base()): its copy holds the caller's pointer on entry.
          offs = @layouts.loaded_pointers(ty).keys - @layouts.held_offsets(ty) - @layouts.external_offsets(ty)
          offs.sort.first(LOADED_CANDIDATES).each { |off| aliases << [i, ['loaded', off], readonly] }
          next
        end
        next unless desc && kind != 'sret'
        @layouts.loaded_pointers(ty).keys.sort.first(LOADED_CANDIDATES).each { |off| aliases << [i, ['loaded', off], readonly] }
        # (a reference to a pointer, `T *&` or `T *const &`: the pointer it refers to)
        aliases << [i, ['loaded', 0], readonly] if bh(unconst_type(ty)) == 'ptr' && unconst_type(ty).length == 2
      end
      nested_members(slots).each { |i, at, _pointee, _w| aliases << [i, ['loaded'] + at, readonly] } if @ptr_nested_pass
    elsif !(ret == 'void' || BorrowLayouts::PRIMITIVES.key?(ret))
      return no_type(ret)
    end
    returned = []
    @unset = {}
    @stuck = false
    # The signature's sources (declared_sources) are sources of every candidate: each one the candidate lacks is added
    # at the first place in that argument the result fits.
    declared = bh(ret) == 'ptr' ? declared_sources(f) : nil
    with_declared = lambda do |srcs|
      next srcs unless declared && srcs.is_a?(Array)
      extra = (declared - srcs.map { |x| x[0] }).filter_map { |i| aliases.find { |a| a && a[0] == i && a[1].is_a?(Integer) } }
      srcs + extra
    end
    # The declared arguments are tried first: a candidate for another one also has them as sources, so it would verify
    # with a source that neither the signature nor the body gives the result.
    if declared
      near = aliases.select { |a| a && declared.include?(a[0]) }
      aliases = near + (aliases - near)
    end
    # What the runs so far say of the other offsets into an argument: the body returns the RETURNED ones whatever candidate it is
    # checked against, so an offset that is none of them does not verify, and a body refused for something other than its result is
    # refused for each offset into the same argument, which the candidates give the same modes. So is one that a run saw to the end
    # without an offset returned (it returns what a map's node holds): its other errors are the same for each. A body that calls itself
    # may return what the candidate says. This holds for offsets only: a run sees a pointer that an argument holds or owns only when its
    # candidate declares that source.
    refused = {}
    recursive = aliases.length > 1 && names_itself?(f, name)
    aliases.each do |a|
      offset = a && a[1].is_a?(Integer)
      next if offset && (refused[a[0]] || (!returned.empty? && !returned.include?(a[0, 2])))
      @only_refused = nil
      form = search_modes(f, name, ret, slots, a && with_declared.call([a]), returned)
      return form if form
      return search_modes(f, name, ret, slots, :external, []) if @returns_external
      refused[a[0]] = true if offset && (@only_refused || (@only_refused == false && returned.empty? && !recursive))
    end
    if @ptr_nested_pass && bh(ret) != 'ptr'
      # Members of held objects that the body sets: to an argument, to what an argument's member refers to, or to null; on every
      # path, or on some.
      items = nested_members(slots).select { |m| m[3] }.flat_map do |k, at, pointee, _w|
        binds = result_sources(slots, k, at, pointee)
        slots.each_with_index.filter_map do |(_r, ty, desc, kind), j|
          next unless j != k && desc && kind != 'byval' && kind != 'sret' && same_type?(unconst_type(ty), unconst_type(pointee))
          binds << [k, at, j, ['from-arg', j.to_s, '0', kind == 'readonly' || slots[j][4] ? 'shared' : 'exclusive']]
        end
        binds.uniq + [[k, at, nil, ['null']]]
      end
      [items, items + items.map { |k, at, _j, _src| [k, at, nil, ['intact']] }.uniq].each do |try|
        next if try.empty? || try.length > RESULT_CANDIDATES
        form = search_modes(f, name, ret, slots, nil, [], try)
        return form if form
      end
    end
    unless bh(ret) == 'ptr'
      # A copy of pointer members from one argument, or an object of the same type within it, into another (an
      # iterator's copy constructor, a container's begin()): each pointer the source held on entry, (into K OFF (loaded
      # J BASE+OFF)).
      slots.each_with_index do |(_r, ty, desc, kind), k|
        next unless desc && kind != 'readonly' && kind != 'byval'
        # An external field holds external memory only, so a copy of it needs no into effect (and the form could not name
        # a union member): it is left out, and the body's copy of its bytes is checked as any copy of one is.
        offs = @layouts.loaded_pointers(ty).keys.sort - @layouts.external_offsets(ty)
        tkey = bh(ty) == 'struct' ? @layouts.key(ty) : nil
        next if offs.empty? || offs.length > LOADED_CANDIDATES || tkey.nil?
        slots.each_with_index do |(_r2, ty2, desc2, kind2), j|
          if kind2 == 'byval'
            # The copy an iterator's by-value argument holds (std::__miter_base): its pointers on entry are the caller's.
            next unless j != k && bh(ty2) == 'struct' && @layouts.key(ty2) == tkey && (@layouts.held_offsets(ty2) & offs).empty?
            bases = [0]
          else
            next unless j != k && desc2 && kind2 != 'sret' && desc2[:objects]
            bases = desc2[:objects].select { |_o, key| key == tkey }.map(&:first).uniq.first(LOADED_CANDIDATES)
          end
          bases.each do |base|
            form = search_modes(f, name, ret, slots, nil, [], offs.map { |o| [k, o, j, ['loaded', j.to_s, (base + o).to_s]] })
            return form if form
          end
        end
      end
      # A swap of two objects of one type (a container's _M_swap_data): each takes the pointer members the other held
      # on entry, (into K OFF (loaded J OFF)) and (into J OFF (loaded K OFF)).
      slots.each_with_index do |(_r, ty, desc, kind), k|
        next unless desc && kind != 'readonly' && kind != 'byval' && kind != 'sret' && bh(ty) == 'struct'
        offs = @layouts.loaded_pointers(ty).keys.sort - @layouts.external_offsets(ty)
        next if offs.empty? || offs.length > LOADED_CANDIDATES
        slots.each_with_index do |(_r2, ty2, desc2, kind2), j|
          next unless j > k && desc2 && kind2 != 'readonly' && kind2 != 'byval' && kind2 != 'sret' && same_type?(ty, ty2)
          swap = offs.map { |o| [k, o, j, ['loaded', j.to_s, o.to_s]] } + offs.map { |o| [j, o, k, ['loaded', k.to_s, o.to_s]] }
          form = search_modes(f, name, ret, slots, nil, [], swap)
          return form if form
        end
      end
      # Pointers handed over by reference (`pair(T *const &, T *const &)`, `_Head_base(T *&)`, a constructor `H(N *&q) : p(q)`):
      # each pointer member takes what the argument that refers to a pointer of its type held on entry, the members and
      # those arguments in order, (into K OFF (loaded J 0)). And a swap of two pointers (`std::swap<char *>`).
      slots.each_with_index do |(_r, ty, desc, kind), k|
        next unless desc && kind != 'readonly' && kind != 'byval'
        pointers = @layouts.loaded_pointers(ty).reject { |o, _p| @layouts.external_offsets(ty).include?(o) }
        next if pointers.empty? || pointers.length > LOADED_CANDIDATES
        taken = {}
        items = pointers.sort.filter_map do |o, pointee|
          j = slots.each_index.find do |i|
            _r2, ty2, desc2, kind2 = slots[i]
            i != k && !taken[i] && desc2 && kind2 != 'byval' && kind2 != 'sret' && bh(unconst_type(ty2)) == 'ptr' && unconst_type(ty2).length == 2 &&
              same_type?(unconst_type(unconst_type(ty2)[1]), unconst_type(pointee))
          end
          next nil unless j
          taken[j] = true
          [k, o, j, ['loaded', j.to_s, '0']]
        end
        next if items.empty?
        form = search_modes(f, name, ret, slots, nil, [], items)
        return form if form
      end
      slots.each_with_index do |(_r, ty, desc, kind), k|
        next unless desc && kind != 'readonly' && kind != 'byval' && kind != 'sret' && bh(unconst_type(ty)) == 'ptr'
        slots.each_with_index do |(_r2, ty2, desc2, kind2), j|
          next unless j > k && desc2 && kind2 != 'readonly' && kind2 != 'byval' && kind2 != 'sret' && same_type?(unconst_type(ty), unconst_type(ty2))
          form = search_modes(f, name, ret, slots, nil, [], [[k, 0, j, ['loaded', j.to_s, '0']], [j, 0, k, ['loaded', k.to_s, '0']]])
          return form if form
        end
      end
      # A constructor binding pointer members (reference members) to its arguments: each member whose pointee is the
      # type of exactly one other argument holds that argument's address, (into K OFF (from-arg J 0 KIND)), shared for
      # a pointer to const, else exclusive.
      slots.each_with_index do |(_r, ty, desc, kind), k|
        next unless desc && kind != 'readonly' && kind != 'byval'
        pointers = @no_external && bh(ty) == 'ptr' && ty.length == 2 ? {0 => unconst(ty[1])} : @layouts.loaded_pointers(ty)
        binds = pointers.sort.filter_map do |o, pointee|
          js = slots.each_index.select do |j|
            _r2, ty2, desc2, kind2 = slots[j]
            j != k && desc2 && kind2 != 'byval' && kind2 != 'sret' && same_type?(unconst_type(ty2), unconst_type(pointee))
          end
          next nil unless js.length == 1
          j = js[0]
          [k, o, j, ['from-arg', j.to_s, '0', slots[j][3] == 'readonly' || slots[j][4] ? 'shared' : 'exclusive']]
        end
        if f.any? { |x| bh(x) == 'infer-intact' }
          # A Rust function: every argument the member could refer to, then those or what it referred to before. Then what
          # another member of the same argument referred to (a swap of two members).
          moved = kind == 'sret' ? [] : pointers.sort.flat_map { |o, pointee| pointers.sort.filter_map { |o2, other| [k, o, k, ['loaded', k.to_s, o2.to_s]] if o != o2 && same_type?(unconst_type(pointee), unconst_type(other)) } }
          binds = pointers.sort.flat_map do |o, pointee|
            js = slots.each_index.select do |j|
              _r2, ty2, desc2, kind2 = slots[j]
              j != k && desc2 && kind2 != 'byval' && kind2 != 'sret' && same_type?(unconst_type(ty2), unconst_type(pointee))
            end
            js.map { |j| [k, o, j, ['from-arg', j.to_s, '0', slots[j][3] == 'readonly' || slots[j][4] ? 'shared' : 'exclusive']] }
          end
          next if pointers.empty?
          nulls = pointers.keys.sort.map { |o| [k, o, nil, ['null']] }
          tries = if kind == 'sret'
                    # A result that holds references: into an argument, or to what an argument's reference refers to.
                    reached = pointers.sort.flat_map { |o, pointee| result_sources(slots, k, o, pointee) }
                    # (Then without the bytes of a struct as what a `&str` or `&[u8]` refers to: its text is seldom there.)
                    text = reached.reject { |_k, o, j, src| src[0] == 'from-arg' && unconst(pointers[o]) == 'unsigned_char' && bh(unconst(slots[j][1])) == 'struct' }
                    # (What the arguments refer to first: the places of a type as small as a str's byte are too many.)
                    held = @no_external ? reached.select { |c| c[3][0] == 'loaded' } : []
                                        [binds, binds + nulls, held, held + nulls, reached, reached + nulls, text, text + nulls]
                  else
                    # A member set on every path, or on some, or to null (Option::take).
                    maybe = pointers.keys.sort.map { |o| [k, o, nil, ['intact']] }
                    # Or to what a member of another argument refers to (a `Vec<&T>` that takes the items of an iterator).
                    held = (@no_external ? pointers.sort : []).flat_map do |o, pointee|
                      result_sources(slots, k, o, pointee).select do |c|
                        ty = slots[c[2]][1]
                        c[3][0] == 'loaded' && same_type?(unconst_type(@layouts.plain_pointer_type(ty, c[3][2].to_i)[0]), unconst_type(pointee))
                      end
                    end
                    [binds, binds.empty? ? [] : binds + maybe, binds + nulls, binds + maybe + nulls, moved, moved.empty? ? [] : moved + maybe, held, held.empty? ? [] : held + maybe]
                  end
          tries.uniq.each do |items|
            next if items.empty? || items.length > RESULT_CANDIDATES
            form = search_modes(f, name, ret, slots, nil, [], items)
            return form if form
          end
          next
        end
        next if binds.empty? || binds.length > LOADED_CANDIDATES
        form = search_modes(f, name, ret, slots, nil, [], binds)
        return form if form
      end
      return search_observed(f, name, ret, slots)
    end
    # No single source verifies: try the set of argument ranges the body was seen to return, growing it by what
    # each candidate returns. Every candidate is still verified, so the set only has to be found, not proven.
    set = []
    aliases.length.times do
      grown = aliases.select { |s| set.include?(s) || returned.include?(s[0, 2]) }
      break if grown.length < 2 || grown == set
      set = grown
      returned = []
      form = search_modes(f, name, ret, slots, with_declared.call(set), returned)
      return form if form
    end
    # `return *this;` of an assignment that takes pointers from its argument, and placement new of such a constructor.
    if @assume_calls && !@no_external
      aliases.each do |a|
        next unless a && a[1] == 0 && !a[2]
        form = search_observed(f, name, ret, slots, a)
        return form if form
      end
    end
    # Last, a result in external memory only: a fresh allocation the body returns (an allocator's allocate).
    search_modes(f, name, ret, slots, :external, [])
  end

  # Last, for a function that keeps pointers in an argument in another way (a constructor of a class with a std::string_view member that
  # takes one, a pair of references to two arguments of one type): the body is run once to see what it stores where, and the summary
  # that says so is verified like any other.
  # RESULT is the result, a pointer to an argument: then its members only.
  def search_observed(f, name, ret, slots, result = nil)
    return nil if @hopeless || f.any? { |x| bh(x) == 'infer-intact' }
    dests = slots.each_index.select do |k|
      _r, ty, desc, kind, const = slots[k]
      (result.nil? || k == result[0]) && desc && !const && kind != 'readonly' && kind != 'byval' && kind != 'outside' && bh(ty) == 'struct' && !@layouts.loaded_pointers(ty).empty?
    end
    return nil if dests.empty? || dests.length > LOADED_CANDIDATES
    dests.each do |k|
      (slots[k][3] == 'sret' ? ['init'] : result ? ['write'] : %w[init write]).each do |mode|
        items = observed_intos(f, name, ret, slots, k, mode, result)
        next if items.nil? || items.empty? || items.length > LOADED_CANDIDATES
        form = search_modes(f, name, ret, slots, result && [result], [], items)
        return form if form
      end
    end
    nil
  end

  # The into effects that the stores of a body into argument K need, K being an argument of MODE; nil when no effects say it.
  def observed_intos(f, name, ret, slots, k, mode, result = nil)
    args = slots.each_with_index.map do |(_reg, ty, desc, kind, const), i|
      next [mode, ty] if i == k
      m = if kind == 'byval' then 'byval'
          elsif kind == 'outside' then 'external'
          elsif kind == 'sret' then 'init'
          elsif desc.nil? then 'value'
          elsif ty == 'void' then 'addr'
          else const || kind == 'readonly' ? 'read' : 'write'
          end
      [m, ty]
    end
    returns = ['returns', ret]
    returns << ['from-arg', k.to_s, '0', 'exclusive'] if result
    form = ['call-effects', IRStr.new(name), returns, ['may-throw'], ['noescape'], ['open'], ['args'] + args]
    # (The passes of a search ask this again: see @failed.)
    key = form_text([returns, args])
    unless @observed.key?(key)
      @observed[key] = nil
      begin
        checker = LocalLifetime.new(f, @infer_loan_ends, @layouts, @effects.with(name, form), @abi_sizes, true)
        checker.run
      rescue BorrowRefused, BadIR
        return nil
      end
      @observed[key] = checker.escapes
    end
    escapes = @observed[key]
    return nil unless escapes
    names = slots.map { |s| '*' + s[0] }
    items = []
    escapes.each do |root, off, source|
      return nil unless root == names[k] && source
      j = names.index(source[1] ? source[0] : source[0][0...source[0].rindex('@')])
      return nil unless j && j != k
      src = source[1] ? ['from-arg', j.to_s, source[1].to_s, slots[j][3] == 'readonly' || slots[j][4] ? 'shared' : 'exclusive'] : ['loaded', j.to_s, source[0][(source[0].rindex('@') + 1)..-1]]
      items << [k, off, j, src]
    end
    return nil unless items.map { |i| i[1] }.uniq.length == items.length # a member with several sources: no effect says that
    items
  end

  # The region and offset that an into effect's member O of argument K is, in a body.
  def into_place(slots, k, o)
    o.is_a?(Array) ? ["*#{slots[k][0]}@#{o[0]}", o[1]] : ['*' + slots[k][0], o]
  end

  # The members of the objects that the arguments' own members refer to (`q.w.r`): [argument, [OFF, INNER], pointee, writable].
  def nested_members(slots)
    out = []
    slots.each_with_index do |(_reg, ty, desc, kind), i|
      next if kind == 'sret' || !(desc || kind == 'byval')
      member_offsets(ty).each do |off|
        next if @ptr_held_only && @ptr_held_only != [i, off]
        t = @layouts.plain_pointer_type(ty, off)
        next unless t
        @layouts.rust_pointer_offsets(t[0]).each do |inner|
          u = @layouts.plain_pointer_type(t[0], inner)
          out << [i, [off, inner], u[0], kind != 'readonly' && !t[1]] if u
        end
      end
    end
    out
  end

  # A read or write argument whose bytes the verified body never accessed becomes addr, the weaker effect, if the body still
  # verifies with it: its callers then need not initialize what they pass (an address taken by std::addressof).
  # A summary whose loaded sources all verify as exact, (loaded K OFF exact): the body returns or stores the pointer
  # it loaded, not one it moved, so a caller keeps that pointer as it is (it need not point into an array). Checked
  # again with every loaded source exact; else the summary stays as it was.
  def exact_loaded(f, name, form)
    exact = lambda { |src| bh(src) == 'loaded' && !src[-1].start_with?('exact') ? src + ['exact'] : src }
    returns = form[2].each_with_index.map do |g, i|
      next g if i < 2 || !g.is_a?(Array)
      bh(g) == 'into' ? g[0..-2] + [exact.call(g[-1])] : exact.call(g)
    end
    return form if returns == form[2]
    verified = nil
    2.times do
      candidate = form.dup
      candidate[2] = returns
      begin
        verified = run_with(f, name, candidate)
      rescue BorrowRefused, BadIR
        return form
      end
      return candidate if verified?(verified)
      return form unless verified.loaded_at
      # A Rust function that gives a field of the object (`&p.name`): each source at the one byte it was seen at.
      moved = false
      returns = returns.map do |g|
        src = bh(g) == 'into' ? g[-1] : g
        next g unless bh(src) == 'loaded' && src[-1] == 'exact'
        at = (verified.loaded_at['*' + f[3].drop(1)[src[1].to_i][1] + src[2..-2].map { |o| '@' + o }.join] || {}).keys
        next g if at == [0] || at.empty?
        return form if at.length > 1 || at[0].nil?
        moved = true
        exact_at = src[0..-2] + ["exact+#{at[0]}"]
        bh(g) == 'into' ? g[0..-2] + [exact_at] : exact_at
      end
      return form unless moved
    end
    form
  end

  # A Rust function's `(infer-intact)` fact asks which plain pointer members of its write arguments the body leaves as they
  # were: (intact K OFF) for each that a verification finds unchanged at every return. One that the summary reaches (held)
  # is unchanged already.
  def intact_pointers(f, name, _slots, form)
    return form unless f.any? { |x| bh(x) == 'infer-intact' }
    members = []
    form[6].drop(1).each_with_index do |(mode, ty), i|
      next unless mode == 'write'
      @layouts.rust_pointer_offsets(ty).each do |off|
        next if form[2].any? { |g| g.is_a?(Array) && %w[held into].include?(g[0]) && g.length != 5 && g[1] == i.to_s && g[2] == off.to_s }
        members << ['intact', i.to_s, off.to_s]
      end
    end
    # The members of the held objects that the body writes.
    form[2].each do |g|
      next unless g.is_a?(Array) && g[0] == 'held' && g.length == 4 && g[3] == 'write'
      t = @layouts.plain_pointer_type(form[6][1 + g[1].to_i][1], g[2].to_i)
      next unless t
      @layouts.rust_pointer_offsets(t[0]).each do |inner|
        members << ['intact', g[1], g[2], inner.to_s] unless form[2].any? { |h| h.is_a?(Array) && h.length == 5 && %w[held into].include?(h[0]) && h[1, 3] == [g[1], g[2], inner.to_s] } ||
                                                             form[2].include?(['intact', g[1], g[2], inner.to_s])
      end
    end
    return form if members.length > INTACT_CANDIDATES
    2.times do
      return form if members.empty?
      candidate = form.dup
      candidate[2] = form[2] + members
      begin
        verified = run_with(f, name, candidate)
      rescue BorrowRefused, BadIR
        return form
      end
      return candidate if verified?(verified)
      rebound = verified.rebound.map { |k| [k[0], k[1].to_s] }
      members = members.reject do |m|
        base = '*' + f[3].drop(1)[m[1].to_i][1]
        rebound.include?(m.length == 4 ? [base + '@' + m[2], m[3]] : [base, m[2]])
      end
    end
    form
  end

  # Pointer members that the summary says nothing of, so that a caller would no longer know what they hold: (into K OFF (null))
  # for one the body sets to null, with (intact K OFF) for one it may set to null (a Rust function that clears an Option<&T>).
  def null_pointers(f, name, form)
    return form unless f.any? { |x| bh(x) == 'infer-intact' }
    members = []
    form[6].drop(1).each_with_index do |(mode, ty), i|
      next unless %w[init write].include?(mode)
      @layouts.rust_pointer_offsets(ty).each do |off|
        next if form[2].any? { |g| g.is_a?(Array) && %w[held into intact].include?(g[0]) && g[1] == i.to_s && g[2] == off.to_s && (g[0] == 'held' || !g[3].is_a?(String)) }
        members << [i.to_s, off.to_s, mode]
      end
    end
    return form if members.length > INTACT_CANDIDATES
    members.each do |i, off, mode|
      null = ['into', i, off, ['null']]
      tries = mode == 'write' ? [[null], [['intact', i, off], null]] : [[null]]
      tries.each do |extra|
        candidate = form.dup
        candidate[2] = form[2] + extra
        begin
          verified = run_with(f, name, candidate)
        rescue BorrowRefused, BadIR
          next
        end
        if verified?(verified)
          form = candidate
          break
        end
      end
    end
    form
  end

  INTACT_CANDIDATES = 32

  def address_only(f, name, slots, form, checker)
    args = form[6].drop(1)
    weaker = args.each_with_index.map do |(mode, ty), i|
      %w[read write].include?(mode) && !checker.touched['*' + slots[i][0]] ? ['addr', ty] : [mode, ty]
    end
    return form if weaker == args
    candidate = form.dup
    candidate[6] = ['args'] + weaker
    begin
      verified = run_with(f, name, candidate)
    rescue BorrowRefused, BadIR
      return form
    end
    verified?(verified) ? candidate : form
  end

  # The candidate's (held ...) entries narrowed to the reference members the body reaches, each written only if the
  # body writes its object, so a caller lends no more than the body needs. The narrowed summary is checked again.
  def held_narrow(f, name, slots, form, checker)
    found, run = held_reached(f, name, slots, form, checker)
    return [found, run] unless found && f.any? { |x| bh(x) == 'infer-intact' } && (!@layouts.interior.empty? || names_itself?(f, name))
    # A Rust function that calls itself: the call wrote what the candidate said it does. Tried again with reads. So is one that
    # writes a member's object, which may be the inside of a cell (`h.c.borrow_mut()`): for the caller that is a read, as it
    # is for a cell that is an argument itself (interior_write?).
    reads = found[2].map { |g| g.is_a?(Array) && g[0] == 'held' && g[-1] == 'write' ? g[0..-2] + ['read'] : g }
    return [found, run] if reads == found[2]
    candidate = found.dup
    candidate[2] = reads
    begin
      again = run_with(f, name, candidate)
    rescue BorrowRefused, BadIR
      return [found, run]
    end
    again.errors.empty? ? [candidate, again] : [found, run]
  end

  # Whether the function F, NAME, names itself. The answer for the last one is kept: a search asks for each candidate.
  def names_itself?(f, name)
    @names_itself = [f, names_symbol?(f.drop(4), name)] unless @names_itself && @names_itself[0].equal?(f)
    @names_itself[1]
  end

  # Whether NAME is one of the function symbols in X.
  def names_symbol?(x, name)
    return x.sig == '&' && x.name == name if x.is_a?(IRSym)
    x.is_a?(Array) && x.any? { |y| names_symbol?(y, name) }
  end

  def held_reached(f, name, slots, form, checker)
    returns = form[2]
    held = returns.select { |g| g.is_a?(Array) && g[0] == 'held' }
    return [form, checker] if held.empty?
    kept = held.map do |g|
      region = '*' + slots[g[1].to_i][0] + '@' + g[2] + (g.length == 5 ? '@' + g[3] : '')
      # (a member that the summary also names as a loaded source has an entry, whose use the accesses show)
      next nil unless checker.held_used[region] || (checker.touched[region] && f.any? { |x| bh(x) == 'infer-intact' })
      g[0..-2] + [checker.held_written[region] ? 'write' : g[-1] == 'span' ? 'span' : 'read']
    end.compact
    return [form, checker] if kept == held
    narrowed = form.dup
    narrowed[2] = returns.reject { |g| g.is_a?(Array) && g[0] == 'held' } + kept
    begin
      again = run_with(f, name, narrowed)
    rescue BorrowRefused, BadIR
      return [nil, nil]
    end
    verified?(again) ? [narrowed, again] : [nil, nil]
  end

  # Start every memory argument at the weakest effect and advance only the
  # arguments that diagnostics blame, until the body verifies or a choice runs out.
  # SOURCES: the [argument, offset, const result] ranges the result may point into, or nil; the offset 'owned' is
  # the memory the argument owns. RETURNED collects the [argument, offset] pairs that the candidates' bodies return.
  # A body's own errors: conflicts that name a reborrow's loan (two `&mut s.x` through one `&mut S`), or on a local's place. No mode of an
  # argument removes them, where its other diagnostics (a write through a read argument) blame the mode. A candidate
  # whose diagnostics are all of this kind is the function's summary, and the check of the function against it
  # reports them. Without this the search would end at an external argument, which has no region, so no reborrows,
  # and the errors would never be seen.
  def body_errors?(checker)
    !checker.errors.empty? && checker.errors.all? { |e| body_error?(checker, e) }
  end

  def body_error?(checker, error)
    _fn, kind, place = error.split(': ', 3)
    # (in a Rust function also a call whose arguments overlap, and a loan made while its earlier one lives)
    return true if kind == 'argument-overlap' || (kind == 'loan-already-active' && @no_external)
    m = kind == 'loan-conflict' && place && place.match(/\(([^()]+)\)\z/)
    m && (checker.reborrow?(m[1]) || !place.start_with?('*%'))
  end

  def verified?(checker)
    checker.errors.empty? || body_errors?(checker)
  end

  # The body checked with the summary FORM.
  def run_with(f, name, form)
    effects = @effects.with(name, form)
    effects.log = {}
    checker = LocalLifetime.new(f, @infer_loan_ends, @layouts, effects, @abi_sizes)
    checker.run
    note_clean(checker, effects)
    checker
  end

  def not_closed?(error)
    error.split(': ', 3)[1] == 'contract-not-closed'
  end

  # Whether a call of a run that asked for the contracts of LOG may be of the function NAME itself.
  def asks_itself?(log, name)
    names_itself?(@functions[name], name) || log.any? { |callee, _| VIRTUAL_CALLS.key?(callee) && VIRTUAL_CALLS[callee].include?(name) }
  end

  def note_clean(checker, effects)
    @runs << effects.log if checker.errors.empty? && !checker.vague
    effects.log = nil
  end

  # Whether a run of the search found nothing to report in the function NAME, with every contract it asked for (its own included) as it
  # is in the end: the check of the function would be that run again.
  def clean?(name)
    (@clean[name] || []).any? { |without| without.none? { |callee| @effects.lookup(callee) } }
  end

  # A body that calls a function without a contract is refused whatever its own summary says: once a candidate was refused for that,
  # no other is tried, and @unsummarized names that callee.
  def search_modes(f, name, ret, slots, sources, returned, intos = [])
    @returns_external = false
    return nil if @hopeless || @stuck || @view_ended
    unless intos.empty? || @unset.empty?
      # A run found that the body puts no pointer there, so none of the sources is what it puts there.
      intos = intos.reject { |k, o, _j, _src| @unset[into_place(slots, k, o)] }
      return nil if intos.empty?
    end
    choices = slots.each_with_index.map do |(_reg, ty, desc, kind), i| # without ['external'] below, see search
      a = sources.is_a?(Array) && sources.find { |s| s[0] == i }
      if ty == 'void' && desc
        # A void pointer's callee can only take the address (placement new returns it).
        a ? (a[2] || kind == 'readonly' ? [%w[addr shared]] : [%w[addr exclusive], %w[addr shared]]) : [['addr'], ['external']]
      elsif kind == 'byval'
        [['byval']]
      elsif kind == 'sret'
        [['init']]
      elsif kind == 'outside'
        [['external']]
      elsif desc.nil?
        [['value']]
      elsif kind == 'readonly'
        a ? [%w[read shared]] : [['read']]
      elsif a && a[1].is_a?(Array)
        # A loaded result takes no loan of the argument: read it, or write it if the body does.
        [%w[read shared], %w[write shared]]
      elsif a && a[2]
        # A pointer to const grants no writes through the result.
        [%w[read shared], %w[write shared]]
      elsif a
        # A pointer to non-const lets the caller write through the result.
        [%w[write exclusive], %w[read shared], %w[write shared]]
      elsif (ty.is_a?(String) && BorrowLayouts::PRIMITIVES.key?(ty)) || bh(ty) == 'struct'
        # Last, external memory: an argument the body only passes on as external (stores into an external field).
        [['read'], ['init'], ['write'], ['external']] + (ty.is_a?(String) ? [['span']] : [])
      else
        # An external argument names a scalar, struct or void pointee only (BorrowCallEffects#parse).
        [['read'], ['init'], ['write']]
      end
    end
    # A closure that holds the this of an argument is not returned to the caller (an into effect from an argument): the object may
    # be on the heap or freed while the closure lives, which no loan states; the caller has no contract, so it is refused.
    return nil if intos.any? { |k, o, _j, src| !%w[loaded intact null].include?(src[0]) && @layouts.this_offsets(slots[k][1]).include?(o) }
    intos.each do |k, o, j, src|
      if %w[intact null].include?(src[0])
        next if o.is_a?(Array)
        choices[k] = choices[k].select { |c| c[0] == 'write' || (src[0] == 'null' && c[0] == 'init') }
        next
      end
      choices[k] = choices[k].select { |c| %w[init write].include?(c[0]) } unless o.is_a?(Array) # (the held object is written)
      if src[0] == 'loaded'
        choices[j] = choices[j].select { |c| %w[read write].include?(c[0]) } unless slots[j][3] == 'byval'
      else
        # The member keeps the address only: the body need not access the argument.
        read = @holding.include?(j) || intos.any? { |_k, _o, l, other| l == j && other[0] == 'loaded' }
        choices[j] = ((read ? [] : [['addr']]) + choices[j]).select { |c| %w[addr read write].include?(c[0]) && (src[3] == 'shared' || c[0] != 'read') }.uniq
      end
    end
    choices = choices.map { |c| c.reject { |m| m[0] == 'external' } } if @no_external
    return nil if choices.any?(&:empty?)
    index = Array.new(slots.length, 0)
    # An argument that a run found passed on as external memory is that whatever the candidate says of the others.
    @passed_on.each_key do |i|
      index[i] = choices[i].index(['external']) || (return nil)
    end
    open = false
    # The success conditions to try when an init argument is not written on every path ("Out-parameters written on
    # success"): a bool or integer result is a success value where it is nonzero (or, for an integer, zero), and the init
    # arguments need to be written only there. SUCC indexes KINDS, -1 for none: the unconditional summary is preferred.
    kinds = ret == 'bool' ? ['nonzero'] : BorrowCallEffects::STRING_COUNTS.include?(ret) ? %w[nonzero zero] : []
    succ = -1
    while true
      if @tries
        return nil if @tries == 0
        @tries -= 1
      end
      returns = ['returns', ret]
      args = slots.each_with_index.map { |(_reg, ty, _desc), i| [choices[i][index[i]][0], ty] }
      returns << ['external'] if sources == :external
      (sources.is_a?(Array) ? sources : []).each do |a|
        kind = choices[a[0]][index[a[0]]][1]
        returns << if a[1] == 'owned'
                     ['owned', a[0].to_s, kind]
                   elsif a[1].is_a?(Array)
                     ['loaded', a[0].to_s] + a[1].drop(1).map(&:to_s)
                   else
                     ['from-arg', a[0].to_s, a[1].to_s, kind]
                   end
      end
      # Into effects (see search): the destination initialized or written, the source read or written.
      # (O is [OFF, INNER] for a member of a held object)
      intos.each do |k, o, _j, src|
        at = o.is_a?(Array) ? o.map(&:to_s) : [o.to_s]
        returns << (src[0] == 'intact' ? ['intact', k.to_s] + at : ['into', k.to_s] + at + [src])
      end
      returns << ['success', kinds[succ]] if succ >= 0
      @holding.each { |i| returns << ['outside', i.to_s] if %w[read write byval].include?(args[i][0]) }
      # Each reference member of a read or write argument: its object is reachable, read (a const member) or written.
      # The body's run says which it reaches and writes, and the final summary keeps those only (see held_narrow).
      args.each_with_index do |(mode, ty), i|
        next unless %w[read write byval].include?(mode)
        @layouts.held_offsets(ty).each do |off|
          t = @layouts.held_type(ty, off)
          returns << ['held', i.to_s, off.to_s, t && t[1] ? 'read' : 'write'] if t
        end
        # Second pass only (see search): the plain pointer members of a read or write argument.
        next unless @ptr_held_pass && (mode != 'byval' || @no_external)
        member_offsets(ty).each do |off|
          next if @ptr_held_only && @ptr_held_only != [i, off]
          t = @layouts.plain_pointer_type(ty, off)
          next unless t
          returns << ['held', i.to_s, off.to_s, @member_spans[[i, off]] ? 'span' : t[1] ? 'read' : 'write']
          next unless @ptr_nested_pass
          @layouts.rust_pointer_offsets(t[0]).each do |inner|
            u = @layouts.plain_pointer_type(t[0], inner)
            returns << ['held', i.to_s, off.to_s, inner.to_s, u[1] ? 'read' : 'write'] if u
          end
        end
      end
      # Verified as may-throw, so a throwing body is not a contract violation. The final form says what the
      # body does: may-throw when it calls a throwing callee (other than itself), else nothrow.
      form = ['call-effects', IRStr.new(name), returns, ['may-throw'], ['noescape'], [open ? 'open' : 'closed'], ['args'] + args]
      checker = nil
      key = form_text([returns, form[5], args])
      failed = @failed[key]
      # (the passes of a search come to the same candidate again, and a run of it that found nothing would find nothing again)
      clean = failed ? nil : @clean_runs[key]
      begin
        if clean
          checker = clean[0]
          form[5] = [clean[1]]
          open = clean[1] == 'open'
        elsif failed
          checker = failed
          raise failed.refusal if failed.refusal
          form[5] = [failed.closed]
          open = failed.closed == 'open'
        else
          candidate = @effects.with(name, form)
          candidate.log = {}
          checker = LocalLifetime.new(f, @infer_loan_ends, @layouts, candidate, @abi_sizes)
          checker.run
          if form[5] == ['closed'] && checker.errors.any? { |e| not_closed?(e) } && !asks_itself?(candidate.log, name)
            # That is all that (closed) changes in a run whose calls do not read the function's own summary: it is the run of the open one.
            open = true
            form[5] = ['open']
            checker.errors.reject! { |e| not_closed?(e) }
            log = candidate.log
            candidate = @effects.with(name, form)
            log[name] = candidate.lookup(name)
            candidate.log = log
          end
          note_clean(checker, candidate)
          @clean_runs[key] = [checker, form[5][0]] if checker.errors.empty?
          @failed[key] = FailedRun.new(checker, form[5][0]) unless checker.errors.empty? || checker.errors.any? { |e| e.split(': ', 3)[1] == 'loan-conflict' } || verified?(checker)
        end
      rescue BorrowRefused, BadIR => e
        @failed[key] ||= FailedRun.new(checker, form[5][0], e)
        if e.is_a?(BorrowRefused) && checker && checker.no_contract
          @hopeless = checker.no_contract
          return nil
        end
        # The body reaches past the base that an argument is tried as (base_views): so it does under every other candidate of that view.
        if @base_view && e.is_a?(BorrowRefused) && e.message == OUTSIDE_RANGE
          @view_ended = true
          return nil
        end
        # A candidate the checker refuses blames no argument. One that makes an init argument of a struct with reference
        # members refuses at the first use of a member (the object is unbound: the member holds no known pointer),
        # which another mode of that argument (write, which has them bound) does not, so that argument moves on.
        # The summary found this way is verified like any other.
        # Pointer arithmetic on a scalar argument's pointer (a loop over `s[i]`): the argument is a (span T), a read of the
        # rest of its object, which the caller checks as a whole.
        if e.is_a?(BorrowRefused) && checker && checker.span_hint
          k = slots.index { |slot| slot[0] == register_name(checker.span_hint[1..-1]) }
          j = k && choices[k].index(['span'])
          if j && index[k] != j
            index[k] = j
            next
          end
        end
        # The same for the pointer of a plain pointer member (`p[i]` in a method, the member a held one): (held K OFF span).
        if e.is_a?(BorrowRefused) && checker && checker.member_span_hint && @ptr_held_pass && !@no_external
          at = checker.member_span_hint.rindex('@')
          k = slots.index { |slot| '*' + slot[0] == checker.member_span_hint[0, at] }
          member = k && [k, checker.member_span_hint[at + 1..-1].to_i]
          if member && !@member_spans[member]
            @member_spans[member] = true
            next
          end
        end
        @member_moved = true if e.is_a?(BorrowRefused) && checker && checker.moved_unknown
        k = !@no_external && checker && checker.bound_region ? slots.index { |slot| '*' + slot[0] == checker.bound_region } : nil
        if k && choices[k][index[k]] == ['read'] && (j = choices[k].index(['init']))
          index[k] = j
          next
        end
        # (a Rust function's later candidates do not hide that one was refused for a pointer member)
        @only_refused = !e.message.include?('return') if @only_refused != false
        @whys << e.message if @whys.length < 200
        @last_refusal = e.message if e.is_a?(BorrowRefused) && !(@no_external && @last_refusal && @last_refusal.include?('provenance'))
        i = e.is_a?(BorrowRefused) ? slots.each_index.find { |k| index[k] + 1 < choices[k].length && choices[k][index[k]][0] == 'init' && (@holding.include?(k) || !@layouts.held_offsets(slots[k][1]).empty? || (@ptr_held_pass && !@layouts.plain_pointer_offsets(slots[k][1]).empty?)) } : nil
        # A callee that takes external memory only is given something else. What the candidates say is returned or stored does not make
        # that external: with a source named, the pointer is one into that source. Only another set of outside arguments does.
        @stuck = true if i.nil? && !@no_external && (e.message == NOT_EXTERNAL || e.message == HOLDS_NOT_EXTERNAL)
        return nil unless i
        index[i] += 1
        next
      end
      @only_refused = false
      checker.returned_sources.each { |s| returned << s unless returned.include?(s) }
      checker.unset.each { |place| @unset[place] = true } unless @no_external
      # Whatever source the candidate names, the body returns external memory only.
      return nil if (@returns_external = sources.is_a?(Array) && !@no_external && @assume_calls && checker.ret_external && !checker.ret_source)
      if verified?(checker)
        # A Rust body that never stores one of the sources offered: the summary is without it.
        used = intos.select do |k, o, j, src|
          source = case src[0]
                   when 'intact' then next true
                   when 'null' then ['null', nil]
                   when 'from-arg' then ['*' + slots[j][0], src[2].to_i]
                   else ['*' + slots[j][0] + '@' + src[2].to_s + (src.length > 3 && !src[3].start_with?('exact') ? '@' + src[3].to_s : ''), nil]
                   end
          checker.into_used.include?(into_place(slots, k, o) + source)
        end
        if used.length < intos.length && f.any? { |x| bh(x) == 'infer-intact' }
          intos = used
          next
        end
        @body_sources = checker.returned_sources
        form[3] = [checker.throws ? 'may-throw' : 'nothrow']
        # No normal return is reachable: every path ends in a throw, a terminate or a noreturn callee, or never ends.
        form[3] << 'noreturn' unless checker.returned
        # A success condition with no init argument says nothing.
        returns.delete(['success', kinds[succ]]) if succ >= 0 && !args.any? { |mode, _ty| mode == 'init' }
        form, checker = held_narrow(f, name, slots, form, checker)
        return nil unless form
        form, checker = drop_outside(f, name, form, checker)
        form = null_pointers(f, name, intact_pointers(f, name, slots, exact_loaded(f, name, address_only(f, name, slots, form, checker))))
        return tell_outside(f, name, form, checker)
      end
      # Into effects whose destination held another pointer (a member the body sets otherwise, a string's buffer
      # pointer) are dropped, and the rest tried again.
      if !intos.empty? && !checker.into_mismatch.empty? &&
         checker.errors.all? { |e| e.split(': ', 3)[1] == 'contract-into-mismatch' || body_error?(checker, e) }
        intos = intos.reject { |k, o, _j, _src| checker.into_mismatch.include?(into_place(slots, k, o)) }
        return nil if intos.empty?
        next
      end
      # A body that touches external memory (a global, an object an external pointer reaches) has an open summary.
      if form[5] == ['closed'] && checker.errors.any? { |e| not_closed?(e) }
        open = true
        next
      end
      blamed = []
      external = []
      checker.errors.each do |e|
        _fn, kind, place = e.split(': ', 3)
        # An into effect's mismatch is narrowed away above once the other diagnostics are gone: it blames no mode.
        next if kind == 'contract-into-mismatch' && !intos.empty?
        next if body_error?(checker, e) # no mode's doing (there is another error: see verified?)
        reg = place && place.start_with?('*%') ? register_name(place[1..-1]) : nil
        i = reg ? slots.index { |slot| slot[0] == reg } : nil
        # A callee reaches a member that this candidate says nothing of, or the body stores a pointer into the object that a
        # member refers to (a closure's captured `&mut Vec<&T>`): search_members tries it with the member.
        @last_refusal = 'provenance of a held member' if @no_external && (kind == 'held-member' || (kind == 'contract-escape' && place.to_s.include?('@')))
        if i.nil? && kind == 'uninitialized'
          # A value the body copied out of an init argument before it wrote there, used unset (`a.total += v` of an __int128 member,
          # `T t = a.m; ...; a.m = t;`): the diagnostic names the copy, and the argument is not init. Its next mode is tried.
          from = slots.each_index.select { |k| choices[k][index[k]][0] == 'init' && checker.uninit_copied['*' + slots[k][0]] }
          unless from.empty?
            from.each { |k| blamed << k unless blamed.include?(k) }
            next
          end
        end
        return no_mode(e) unless i
        blamed << i unless blamed.include?(i)
        next unless kind == 'external-argument'
        external << i
        @passed_on[i] = true unless @no_external
      end
      return nil if blamed.empty? # no mode to change: the same candidate would be tried again
      # An argument passed on as external memory can only be external: no other choice removes that diagnostic. Its
      # pointer stored elsewhere (copied into the result) is blamed on that argument too, so move it alone first.
      # (span is the last choice, which a refusal's hint went to before the run that found the argument passed on)
      movable = external.select { |i| (j = choices[i].index(['external'])) && (j > index[i] || choices[i][index[i]] == ['span']) }
      blamed = movable unless movable.empty?
      # An init argument some return does not write: the function may write it only where it succeeds. Each success
      # condition is tried before the argument moves on to write (and the search for the others starts over).
      if !kinds.empty? && external.empty? && checker.errors.all? { |e| e.split(': ', 3)[1] == 'contract-output-uninitialized' } &&
         blamed.any? { |i| choices[i][index[i]][0] == 'init' }
        if succ + 1 < kinds.length
          succ += 1
          next
        end
        succ = -1
      end
      blamed.each do |i|
        j = choices[i].index(['external'])
        next index[i] = j if external.include?(i) && j && (j > index[i] || choices[i][index[i]] == ['span'])
        index[i] += 1
        return no_mode(checker.errors[0]) if index[i] >= choices[i].length
      end
    end
  end

  # A parameter or result of type TY, which no summary states.
  def no_type(ty)
    @whys << "no layout of #{form_text(ty)}"
    nil
  end

  # No mode of the arguments is left to try against the diagnostic ERROR.
  def no_mode(error)
    @whys << error.split(': ', 2)[1] if @whys.length < 200
    nil
  end
end

# The type of libstdc++'s std::string (__cxx11::basic_string<char>): a copy owns its characters.
SYSTEM_EFFECTS_STRING = '_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE'

# The struct's name, for a (struct "NAME") type; nil for any other type.
def system_effects_struct(ty)
  bh(ty) == 'struct' && ty.length == 2 && ty[1].is_a?(IRStr) ? ty[1].to_s : nil
end

# The functions the QBE emitter keeps (prune in scripts/pathb-qbe-emit.rb): the module's external definitions,
# (constructor)/(destructor) functions and alias targets, and what they refer to, transitively. A (weak) or (static)
# definition nothing reaches is not emitted. Another translation unit that needs a weak (inline, template) definition
# has its own copy, checked with that unit; the emitted program contains no other code.
# (system-effects "PREFIX" "INFIX" (returns SOURCE...) (nothrow|may-throw) (args MODE...)) in an --effects file: the
# contract of every (system) function of the module whose name starts with PREFIX and has INFIX after it, with one MODE
# per parameter (a class template's members, std::vector<T>::size() for every T, have a symbol per T). The types are
# the function's own: its result, a value parameter's type, a pointer parameter's pointee. The contract is a declared
# one, trusted as any in the file is. An argument after the first (the object) may be a copy the function keeps (a
# pushed element), so a pointer argument after the first must point to a scalar that is not a pointer, or be external
# memory (which holds no local address): one that could hold a local's address is not described, and the function gets
# no contract from the template. Three modes say more about such an argument:
#   peek  the function reads it and keeps nothing of it (a looked-up key): read, whatever its type;
#   copy  the function keeps a copy of its value (an inserted key, a copied container): read;
#   move  the same, leaving the argument valid but unspecified (a moved-from key or container): write.
# A copy or move of a pointer (a vector<T *>'s element) is a (keep (ptr T)) argument: the pointer held must be external
# or null, since untracked memory holds no local address (checked at the call, apply_call_effects).
# A copy or move is described only when the kept value holds no local address: a scalar that is not a pointer, a
# std::string (whose copy owns its characters), an object of the class itself (the first argument's type), whose
# contents get in only through these contracts and through its owned pointers, neither of which lets a local's address
# in, or a struct the module's (borrow-layout ...) forms show holds only such values (a map's key-value pair). Each is trusted as the rest of the template is.
def system_effects_template(f, path)
  ok = f.length == 6 && f[1].is_a?(IRStr) && f[2].is_a?(IRStr) && bh(f[3]) == 'returns' &&
       f[4].is_a?(Array) && f[4].length == 1 && %w[nothrow may-throw].include?(f[4][0]) && bh(f[5]) == 'args' &&
       f[5].drop(1).all? { |m| m.is_a?(String) || (m.is_a?(Array) && m.length == 2 && m[0].is_a?(String) && m[1].is_a?(IRStr)) }
  raise BadIR, "#{path}: system-effects form" unless ok
  {prefix: f[1].to_s, infix: f[2].to_s, returns: f[3].drop(1), throws: f[4], modes: f[5].drop(1)}
end

# Structs whose constructor or assignment that takes the struct itself (by reference or by value, with any further parameters: a copy or
# move constructor, operator=, S(const S &, int = 0)), defined in the module, may do more than copy its members: a library function
# that copies an element (a contracted vector constructor or push_back) calls it unseen, so a struct with one is not plain.
SYSTEM_EFFECTS_BAD_COPIERS = {}

def system_effects_copier_name?(n)
  %w[C1E C2E aSE].any? { |k| n.include?(k) }
end

# Whether the defined function `name` only copies, moves, assigns and destroys members, as an implicitly defined one does: its body
# refers to no global data, and to no function but a constructor, assignment or destructor that is itself such (or a library function).
def system_effects_implicit_like?(defs, name, seen)
  return true if seen[name]
  seen[name] = true
  f = defs[name]
  return false unless f
  return true if f.any? { |x| x.is_a?(Array) && bh(x) == 'system' }
  ok = true
  walk = lambda do |x|
    if x.is_a?(IRSym)
      if x.sig == '@'
        ok = false
      elsif x.sig == '&' && x.name != name
        n = x.name
        if n == '_ZSt9terminatev' || n == 'memcpy' || n == 'memmove'
          # fine
        else
          fine = system_effects_copier_name?(n) || n.include?('D1Ev') || n.include?('D2Ev')
          ok = false unless fine && system_effects_implicit_like?(defs, n, seen)
        end
      end
    elsif x.is_a?(Array)
      x.each { |y| walk.call(y) }
    end
  end
  walk.call(f.drop(2))
  ok
end

def system_effects_note_copiers(forms)
  SYSTEM_EFFECTS_BAD_COPIERS.clear
  defs = {}
  forms.each { |f| defs[bname(f[1])] = f if bh(f) == 'function' && f[1].is_a?(IRStr) }
  defs.each do |name, f|
    next unless system_effects_copier_name?(name)
    next if f.any? { |x| x.is_a?(Array) && bh(x) == 'system' }
    ps = f[3].is_a?(Array) ? f[3].drop(1) : []
    next unless ps.length >= 1 && bh(ps[0]) == 'param'
    t = unconst(ps[0][3])
    t = unconst(t[1]) if bh(t) == 'ptr'
    sname = system_effects_struct(t)
    next unless sname
    # a copy or move constructor or an assignment: the one other parameter is a reference to the same struct
    # (any further parameters, defaulted or not, are allowed: S(const S &, int = 0), operator=(S) by value, ...)
    next unless ps.length >= 2 && bh(ps[1]) == 'param'
    t1 = unconst(ps[1][3])
    t1 = unconst(t1[1]) if bh(t1) == 'ptr' || bh(t1) == 'byval'
    next unless system_effects_struct(t1) == sname
    SYSTEM_EFFECTS_BAD_COPIERS[sname] = true unless system_effects_implicit_like?(defs, name, {})
  end
end

# Whether the struct holds only scalars that are not pointers, std::strings and structs of those, by the module's
# (borrow-layout ...) forms: a copy of one holds no local address. A struct without a layout is not plain.
def system_effects_plain(layouts, name, depth = 0)
  fields = layouts[name]
  return false if fields.nil? || depth > 4 || SYSTEM_EFFECTS_BAD_COPIERS[name]
  # A std::vector of such values owns its elements on the heap: a copy is a deep copy and a move takes the buffer, so a vector of
  # scalars, strings, plain structs or such vectors holds no local address either.
  if name.start_with?('_ZSt6vectorI')
    elem = system_effects_vector_element(layouts, name)
    return !elem.nil? && system_effects_copyable(layouts, elem, depth + 1)
  end
  fields.each do |ty|
    ty = unconst(ty)
    next if ty.is_a?(String) && BorrowLayouts::PRIMITIVES.key?(ty)
    kept = system_effects_struct(ty)
    next if kept == SYSTEM_EFFECTS_STRING
    return false unless kept && system_effects_plain(layouts, kept, depth + 1)
  end
  true
end

# Whether a std::vector<E> or std::function's fields hold only values a copy owns: the vector's element type (the pointee of
# the first pointer in its layout: the vector's begin) must be a scalar that is not a pointer, a std::string or a plain struct;
# a std::function's contents get in only through the contracts of its constructors (a closure that passed `functor` below).
def system_effects_owned_class(layouts, name, depth)
  return true if name.start_with?('_ZSt8functionI')
  return false unless name.start_with?('_ZSt6vectorI')
  cur = name
  tries = 0
  while tries < 4
    tries += 1
    fields = layouts[cur]
    return false if fields.nil? || fields.empty?
    first = unconst(fields[0])
    if bh(first) == 'ptr'
      elem = unconst(first[1])
      return true if elem.is_a?(String) && BorrowLayouts::PRIMITIVES.key?(elem)
      kept = system_effects_struct(elem)
      return !kept.nil? && (kept == SYSTEM_EFFECTS_STRING || system_effects_plain(layouts, kept, depth + 1))
    end
    cur = system_effects_struct(first)
    return false if cur.nil?
  end
  false
end

# The pointee of the first pointer a class holds (its first fields drilled into): the T of a std::shared_ptr<T>, the element of a
# std::vector<T>. nil when the first field chain does not reach a pointer.
def system_effects_pointee_of(layouts, name, depth)
  cur = name
  tries = 0
  while tries < 5
    tries += 1
    fields = layouts[cur]
    return nil if fields.nil? || fields.empty?
    first = unconst(fields[0])
    return unconst(first[1]) if bh(first) == 'ptr'
    cur = system_effects_struct(first)
    return nil if cur.nil?
  end
  nil
end

# Whether a callable's closure (a lambda's struct, or a functor object) keeps nothing that could be a local's address, by the
# module's (borrow-layout ...) forms: every field is a scalar that is not a pointer (a function pointer is not plain either: a
# pointer cast can put a data address in one, and the layout does not show where it came from),
# a std::string, a std::vector or std::function of such, or a struct of those. A reference capture (lowered as a pointer
# field), a captured pointer, a std::string_view, a std::span or a std::shared_ptr is not plain: the std::function built from it
# would keep the address (`functor` mode in system_effects_instance). A lambda with no captures has a layout without fields.
def system_effects_closure(layouts, name, depth = 0)
  fields = layouts[name]
  return false if fields.nil? || depth > 4
  fields.each do |ty|
    ty = unconst(ty)
    next if ty.is_a?(String) && BorrowLayouts::PRIMITIVES.key?(ty)
    kept = system_effects_struct(ty)
    return false if kept.nil?
    next if kept == SYSTEM_EFFECTS_STRING || system_effects_owned_class(layouts, kept, depth)
    return false unless system_effects_closure(layouts, kept, depth + 1)
  end
  true
end

# Whether a closure struct (a lambda's, a functor's) can be passed to a library call that only calls it (`callable`): every field is a
# reference member (marked by the front end: bound when the closure is made, to a place that the caller's frame keeps) or a value that
# keeps no address (system_effects_closure: scalars that are not pointers, strings, vectors and std::functions of such, structs of those),
# and the type has call operators. A captured pointer, `this`, a std::string_view and a function pointer are not reference members:
# the pointer they hold is a value the closure's own body loads, which names no region of the call.
def system_effects_callable?(layouts, name)
  fields = SYSTEM_FIELD_OFFSETS[name]
  return false if fields.nil? || CLOSURE_OPS[name].nil? || CLOSURE_OPS[name].empty?
  held = SYSTEM_HELD_OFFSETS[name] || []
  fields.all? do |off, ty|
    ty = unconst(ty)
    next true if held.include?(off) && bh(ty) == 'ptr'
    next true if ty.is_a?(String) && BorrowLayouts::PRIMITIVES.key?(ty)
    kept = system_effects_struct(ty)
    next false if kept.nil?
    kept == SYSTEM_EFFECTS_STRING || system_effects_owned_class(layouts, kept, 0) || system_effects_closure(layouts, kept)
  end
end

# Whether the struct is a std::unique_ptr whose only data is its one pointer, by the module's (borrow-layout ...) forms (the chain of
# single-field bases down to the pointer: a deleter with state would add a second field): a unique_ptr gets its pointer only from the
# contracts of its constructor from a pointer, reset and release, which take external memory, so a copy (a move) of one holds no local
# address, and an empty deleter holds none either.
def system_effects_unique_ptr?(layouts, name)
  return false unless name.start_with?('_ZSt10unique_ptrI')
  cur = name
  8.times do
    fields = layouts[cur]
    return false unless fields && fields.length == 1
    f = unconst(fields[0])
    return true if bh(f) == 'ptr'
    cur = system_effects_struct(f)
    return false unless cur
  end
  false
end

# The Itanium letters of the builtin arithmetic types the algorithms accept: bool, char, signed/unsigned char, short, unsigned short, int,
# unsigned, long, unsigned long, long long, unsigned long long, float, double.
SYSTEM_BUILTIN_LETTERS = 'bcahstijlmxyfd'

# Whether a function template's name has a builtin type as its value argument T (`...EEiE...`: the end of the iterator type, T, the end of the
# argument list): an enum or class T is a name, and its operator== or conversion may be program code.
def system_effects_builtin_targ?(name)
  i = 0
  while i + 3 < name.length
    return true if name[i] == 'E' && name[i + 1] == 'E' && SYSTEM_BUILTIN_LETTERS.include?(name[i + 2]) && name[i + 3] == 'E'
    i += 1
  end
  false
end

# Whether a by-value iterator struct (a vector's or string's __normal_iterator) holds one pointer to a scalar that is not a pointer, by
# the module's (borrow-layout ...) forms: the elements an algorithm compares or moves are built-in values whose operations run no code of
# the program (no user operator<, operator== or assignment inside the library body).
def system_effects_scalar_iterator?(layouts, name)
  # The element is named in the symbol: a builtin type is one letter (`Pi`, `PKc`), an enum or class is a name or a substitution. The layout
  # alone cannot tell an enum from an int, and a program-defined operator== or operator< of an enum runs inside the algorithm.
  pre = '_ZN9__gnu_cxx17__normal_iteratorIP'
  return false unless name.start_with?(pre)
  at = pre.length
  at += 1 if name[at] == 'K'
  return false unless name[at] && SYSTEM_BUILTIN_LETTERS.include?(name[at]) && %w[S N].include?(name[at + 1])
  fields = layouts[name]
  return false unless fields && fields.length == 1
  first = unconst(fields[0])
  return false unless bh(first) == 'ptr' && first.length == 2
  elem = unconst(first[1])
  elem.is_a?(String) && BorrowLayouts::PRIMITIVES.key?(elem)
end

# Whether two types are the same, by the structure of their forms (a struct is named by its symbol).
def same_system_type?(a, b)
  return a.to_s == b.to_s if a.is_a?(IRStr) || b.is_a?(IRStr)
  if a.is_a?(Array) || b.is_a?(Array)
    return false unless a.is_a?(Array) && b.is_a?(Array) && a.length == b.length
    i = 0
    while i < a.length
      return false unless same_system_type?(a[i], b[i])
      i += 1
    end
    return true
  end
  a == b
end

# Whether a std::vector class name is vector<T, std::allocator<T>>: `_ZSt6vectorI` + T + `SaI` + U + `EE`, U being T again or a
# substitution (`S5_`, `S_`).
def system_effects_default_allocator?(name)
  head = '_ZSt6vectorI'
  return false unless name.start_with?(head) && name.length > head.length + 5 && name[-2, 2] == 'EE'
  r = name[head.length, name.length - head.length - 2]
  i = 1
  while i + 3 <= r.length
    if r[i, 3] == 'SaI'
      t = r[0, i]
      u = r[i + 3, r.length - i - 3]
      return true if u == t
      if u.length >= 2 && u[0] == 'S' && u[-1] == '_'
        mid = u[1, u.length - 2]
        j = 0
        j += 1 while j < mid.length && ((mid[j] >= '0' && mid[j] <= '9') || (mid[j] >= 'A' && mid[j] <= 'Z'))
        return true if j == mid.length
      end
    end
    i += 1
  end
  false
end

# The element type of a std::vector class, by the module's (borrow-layout ...) forms: the pointee of the first pointer of its
# storage struct (the object's first field, down to the struct that begins with `T *_M_start`). nil if a layout is missing.
def system_effects_vector_element(layouts, name)
  # Only std::vector<T, std::allocator<T>> (the mangled class is `_ZSt6vectorI` T `SaI` T-or-a-substitution `EE`): a stateful allocator
  # is copied into the vector and may hold a local address, whatever the elements are.
  return nil unless system_effects_default_allocator?(name)
  depth = 0
  while name && depth < 8
    fields = layouts[name]
    return nil if fields.nil? || fields.empty?
    first = unconst(fields[0])
    return unconst(first[1]) if bh(first) == 'ptr'
    name = system_effects_struct(first)
    depth += 1
  end
  nil
end

# Whether `std::vector<ELEM>::emplace_back` of NARGS arguments, the one at hand of the type POINTEE (a string literal when LITERAL), keeps no
# local address in the new element. One argument: the element is a pointer (checked by `keep`), a type whose copy keeps none, or the
# argument's own type (a std::unique_ptr moved in). Two or more: a std::pair of two members that are such types or pointers, built from
# scalars, string literals and pointers (a pointer argument is bounded by `keep`: external or null) only (a std::string argument may be an
# lvalue or an rvalue, which the name pattern cannot tell apart; a user type's constructor may keep the address of any reference argument).
def system_effects_emplace_element?(layouts, elem, pointee, literal, nargs)
  if nargs == 1
    return true if literal
    return true if bh(elem) == 'ptr' || system_effects_copyable(layouts, elem) || same_system_type?(elem, pointee)
    # A std::unique_ptr built from a pointer (`keep`: external or null): the constructor takes the pointer's value.
    kept = system_effects_struct(elem)
    return kept && bh(pointee) == 'ptr' && system_effects_unique_ptr?(layouts, kept)
  end
  return false unless nargs == 2 && (literal || bh(pointee) == 'ptr' || (pointee.is_a?(String) && BorrowLayouts::PRIMITIVES.key?(pointee)))
  name = system_effects_struct(elem)
  fields = name && name.start_with?('_ZSt4pairI') ? layouts[name] : nil
  return false unless fields && fields.length == 2
  # A reference member is a pointer in the layout too (pair<const int &, const int &>: the vector would keep the arguments' addresses), and only the
  # mangled name tells it from a pointer value (`R`/`O` before a member's type): pointer members need a name with no such letter.
  has_ptr = fields.any? { |ty| bh(unconst(ty)) == 'ptr' }
  targs = name[10..-1]
  return false if has_ptr && (targs.include?('R') || targs.include?('O'))
  fields.all? { |ty| bh(unconst(ty)) == 'ptr' || system_effects_copyable(layouts, unconst(ty)) }
end

# Whether copying a value of type `ty` keeps no local address: a scalar that is not a pointer, a std::string, or a plain struct.
def system_effects_copyable(layouts, ty, depth = 0)
  return true if ty.is_a?(String) && BorrowLayouts::PRIMITIVES.key?(ty)
  kept = system_effects_struct(ty)
  kept && (kept == SYSTEM_EFFECTS_STRING || system_effects_plain(layouts, kept, depth))
end

# The name a template is matched against: EDG mangles a function template of a type with internal linkage (a struct of an anonymous
# namespace, std::forward<Rec>) as `_ZN<n>_INTERNAL_<tu>St7forwardI...EE...`, a nested name whose first component is the unit's private
# marker. The marker is dropped (`_ZNSt7forwardI...`), which is the form a library template's contract is written in.
def system_effects_lookup_name(name)
  return name unless name.start_with?('_ZN') && name.length > 14
  i = 3
  i += 1 while i < name.length && name[i] >= '0' && name[i] <= '9'
  return name if i == 3 || name[i, 10] != '_INTERNAL_'
  n = name[3, i - 3].to_i
  return name if i + n >= name.length
  '_ZN' + name[(i + n)..-1]
end

# The templates by prefix, and the lengths that the prefixes have.
# A non-const member of a library class whose result is only viewed as a pointer to const (`const T &x = v[i];`, `v[i] == y`): the
# call is checked as a call of the const member of the same name (`_ZNK...` for `_ZN...`), when a template describes that one. The
# two overloads of a library accessor (operator[], at, front, back, data, begin, find) differ in the constness of what they return
# and in nothing they do, so the shared loan the const one states is what the caller holds: two such references into one vector
# coexist, where two results of the non-const member are two exclusive loans (`loan-conflict`). A write through the const view is
# reported as a write under a shared loan. Only a system function with no summary of its own is taken, and only where the result
# register has that one use. Returns the declarations made for const members the module does not have.
def const_view_calls!(forms, index, layouts, own)
  functions = {}
  forms.each { |f| functions[f[1].to_s] = f if bh(f) == 'function' && f[1].is_a?(IRStr) }
  twins = {}
  made = []
  forms.each_with_index do |f, at|
    next unless bh(f) == 'function' && f[1].is_a?(IRStr)
    lets = {}
    uses = Hash.new(0)
    changed = []
    views = {}
    walk = lambda do |x|
      if x.is_a?(Array)
        if x[0] == 'let' && x.length == 4 && x[1].is_a?(String)
          rhs = x[3]
          if bh(rhs) == 'call' && rhs[2].is_a?(IRSym) && rhs[2].sig == SIGIL_AMP
            lets[x[1]] = rhs
          elsif bh(rhs) == 'bitcast' && rhs.length == 3 && rhs[2].is_a?(String) && bh(rhs[1]) == 'ptr' && bh(rhs[1][1]) == 'const'
            views[rhs[2]] = true
          end
          walk.call(rhs)
        else
          x.each { |y| walk.call(y) }
        end
      elsif x.is_a?(String) && x.start_with?('%')
        uses[x] += 1
      end
    end
    f.drop(4).each { |x| walk.call(x) }
    lets.each do |reg, call|
      next unless views[reg] && uses[reg] == 1
      name = call[2].name.to_s
      next unless name.start_with?('_ZN') && !name.start_with?('_ZNK')
      twin = twins[name]
      if twin.nil?
        twin = false
        callee = functions[name]
        tname = '_ZNK' + name[3..-1]
        if callee && !own[name] && !own[tname] && callee.any? { |x| bh(x) == 'system' }
          decl = functions[tname]
          unless decl
            decl = [callee[0], IRStr.new(tname), callee[2], callee[3], ['system'].freeze].freeze
            decl = nil unless system_effects_instance(index, decl, layouts)
            (made << decl; functions[tname] = decl) if decl
          end
          twin = IRSym.new(SIGIL_AMP, tname) if decl && decl.any? { |x| bh(x) == 'system' } && system_effects_instance(index, decl, layouts)
        end
        twins[name] = twin
      end
      next unless twin
      # the const member's own result type (a pointer to const of the same type), on the call and on its register
      ret = functions[twin.name.to_s]
      ret = ret && ret[2].is_a?(Array) && ret[2].length == 2 ? ret[2][1] : call[1]
      next unless bh(ret) == 'ptr' && bh(call[1]) == 'ptr' && ret.length == 2 && call[1].length == 2 && unconst(ret[1]) == unconst(call[1][1])
      changed << [call, twin, ret]
    end
    next if changed.empty?
    # (the forms are frozen: the function is built again around the calls that changed)
    rebuild = lambda do |x|
      next x unless x.is_a?(Array)
      hit = bh(x) == 'call' ? changed.find { |c| c[0].equal?(x) } : nil
      next ([x[0], hit[2], hit[1]] + x.drop(3).map { |y| rebuild.call(y) }).freeze if hit
      if x[0] == 'let' && x.length == 4 && (hit = changed.find { |c| c[0].equal?(x[3]) })
        next [x[0], x[1], hit[2], rebuild.call(x[3])].freeze
      end
      kids = x.map { |y| rebuild.call(y) }
      kids.each_index.all? { |i| kids[i].equal?(x[i]) } ? x : kids.freeze
    end
    forms[at] = rebuild.call(f)
  end
  made
end

def system_effects_index(templates)
  by_prefix = {}
  templates.each_with_index { |t, i| (by_prefix[t[:prefix]] ||= []) << i }
  {templates: templates, by_prefix: by_prefix, lengths: by_prefix.keys.map(&:length).uniq.sort}
end

# The templates whose prefix the name LNAME starts with, in the files' order.
def system_effects_candidates(index, lname)
  found = []
  index[:lengths].each do |n|
    break if n > lname.length
    at = index[:by_prefix][lname[0, n]]
    found.concat(at) if at
  end
  found.sort.map { |i| index[:templates][i] }
end

def system_effects_instance(index, f, layouts = {})
  name = f[1].to_s
  lname = system_effects_lookup_name(name)
  params = f[3].drop(1)
  system_effects_candidates(index, lname).each do |t|
    next unless lname.index(t[:infix], t[:prefix].length)
    next unless params.length == t[:modes].length && params.all? { |p| bh(p) == 'param' || (bh(p) == 'sret' && p.length == 3) }
    # A template without `result` or `(init "PREFIX")` names the object as its first argument. When the first argument is not of the
    # template's class (a std::function's operator() declares `std::string *` first) and the second is, the first is the
    # caller's buffer for an aggregate result: only a `result` template describes it (reading it would be a use of
    # bytes the callee has yet to initialize).
    if params.length >= 2 && t[:modes].none? { |m| m == 'result' || (m.is_a?(Array) && m[0] == 'init') } && bh(params[0]) == 'param' && bh(params[1]) == 'param'
      cls = t[:prefix].start_with?('_ZNK') ? t[:prefix][4..-1] : t[:prefix][3..-1]
      cls_of = lambda do |p|
        ty = unconst(p[3])
        pt = bh(ty) == 'ptr' ? unconst(ty[1]) : nil
        pt && bh(pt) == 'struct' && pt[1].is_a?(IRStr) && pt[1].to_s.start_with?('_Z' + cls)
      end
      next if t[:prefix].start_with?('_ZN') && !cls_of.call(params[0]) && cls_of.call(params[1])
    end
    # A returned alias (owned, from-arg, loaded) describes a pointer result: a function the template's name pattern also matches
    # that returns a value (std::vector<bool>::operator[] const returns a bool, not an element) is not described by it.
    result = f[2][1]
    unless bh(result) == 'ptr'
      aliased = false
      t[:returns].each { |r| aliased = true if %w[owned from-arg loaded].include?(bh(r)) }
      next if aliased
    end
    # The arguments a (loaded ...) source reads a pointer from: what the function keeps of them is described.
    loaded = []
    t[:returns].each do |r|
      r = r[3] if bh(r) == 'into' && r.length == 4
      loaded << r[1].to_i if bh(r) == 'loaded' && [3, 4].include?(r.length) && r[1].is_a?(String)
    end
    # The first argument is the object, unless it is the caller's buffer for an aggregate result that the ABI passes as a
    # plain pointer: (init "PREFIX"), the buffer of a struct whose name starts with PREFIX (a deque's iterator).
    first = nil
    params.each_with_index do |p, i|
      next if first || bh(p) != 'param'
      first = i unless t[:modes][i] == 'result' || (t[:modes][i].is_a?(Array) && t[:modes][i][0] == 'init')
    end
    first_pointee = nil
    result_type = nil
    enters = false
    callables = []
    literals = []
    keptlists = []
    lfunctor = nil
    args = params.each_with_index.map do |p, i|
      mode = t[:modes][i]
      # (MODE "PREFIX"): the pointee is a struct whose name starts with PREFIX, such as another iterator of the same
      # template, which the author states the function does not keep.
      kind = mode.is_a?(Array) ? mode[1].to_s : nil
      mode = mode[0] if mode.is_a?(Array)
      # (sret %N T): the caller's buffer for an aggregate result, which the function initializes.
      if bh(p) == 'sret'
        break nil unless mode == 'init' && kind.nil?
        next [mode, p[2]]
      end
      ty = unconst(p[3])
      # `callable`: a closure passed by value that the function only calls during the call (an algorithm's comparator or predicate). Its
      # reference members refer to places of the caller that outlive the call; the call's effects are the held effects of the closure's
      # call operators (BorrowCallEffects#callable_entry). The closure may keep nothing else that could be an address: a captured
      # pointer, view or function pointer is refused (system_effects_callable?).
      if mode == 'callable' && kind.nil?
        break nil unless i != first && bh(ty) == 'byval' && bh(ty[1]) == 'struct' && ty[1][1].is_a?(IRStr) && system_effects_callable?(layouts, ty[1][1].to_s)
        enters = true
        callables << i
        next ['byval', ty[1]]
      end
      # A pointer parameter is not a `value` one (the next template that gives it another mode is tried).
      next [mode, ty] if mode == 'value' && kind.nil? && bh(ty) != 'ptr'
      break nil if mode == 'value'
      # (position "PREFIX"): a struct passed by value (a vector's iterator), whose name starts with PREFIX, that names a position
      # in a container: the callee's own copy, which it does not read through and keeps nothing of.
      if (mode == 'position' || mode == 'ownpos') && kind && bh(ty) == 'byval' && bh(ty[1]) == 'struct' && ty[1][1].is_a?(IRStr) && ty[1][1].to_s.start_with?(kind)
        next ['position', ty[1]]
      end
      # (byval "PREFIX"): the same by-value struct as a plain byval argument: a range's iterator, whose pointer the contract's
      # (uses ...) form names, so a stale or ended one is reported at the call.
      # `ilist`: a std::initializer_list passed by value, to a constructor that copies its elements into the vector that is the object: the
      # backing array is the caller's temporary, read and not kept; the element type is the vector's and must keep no local address.
      # A pointer element is copied as a pushed pointer is kept (`keep`): each pointer of the array must be external or null at the
      # call (SYSTEM_KEPTLIST, check_kept_list), so the vector holds no local address.
      # `rend`: the end of the range that the preceding `crange` argument begins.
      if mode == 'rend' && kind.nil? && bh(ty) == 'ptr'
        j = t[:modes][0, i].rindex('crange')
        break nil unless j
        next ['rend', unconst(ty[1]), j.to_s]
      end
      if mode == 'ilist' && kind.nil? && bh(ty) == 'byval' && bh(ty[1]) == 'struct' && ty[1][1].is_a?(IRStr) && ty[1][1].to_s.start_with?('_ZSt16initializer_list')
        arr = layouts[ty[1][1].to_s]
        elem = arr && arr.length == 2 && bh(unconst(arr[0])) == 'ptr' ? unconst(unconst(arr[0])[1]) : nil
        built = first_pointee && bh(first_pointee) == 'struct' ? system_effects_vector_element(layouts, first_pointee[1].to_s) : nil
        break nil unless elem && built && same_system_type?(built, elem) && (bh(elem) == 'ptr' || system_effects_copyable(layouts, elem))
        keptlists << i if bh(elem) == 'ptr'
        next ['byval', ty[1]]
      end
      if mode == 'byval' && kind && bh(ty) == 'byval' && bh(ty[1]) == 'struct' && ty[1][1].is_a?(IRStr) && ty[1][1].to_s.start_with?(kind)
        next ['byval', ty[1]]
      end
      # (sbyval "PREFIX"): the same, and the iterator's element is a scalar that is not a pointer (system_effects_scalar_iterator?): an
      # algorithm over such a range runs only built-in operations on the elements.
      # (tbyval "PREFIX"): the same by-value iterator, whose element is any type: the range must be begin() and end() of one object
      # (SYSTEM_TIED), as for `sbyval`, so an algorithm that calls a closure walks one container's elements.
      if mode == 'tbyval' && kind && bh(ty) == 'byval' && bh(ty[1]) == 'struct' && ty[1][1].is_a?(IRStr) && ty[1][1].to_s.start_with?(kind)
        next ['byval', ty[1]]
      end
      if mode == 'sbyval' && kind && bh(ty) == 'byval' && bh(ty[1]) == 'struct' && ty[1][1].is_a?(IRStr) && ty[1][1].to_s.start_with?(kind) &&
         system_effects_scalar_iterator?(layouts, ty[1][1].to_s)
        next ['byval', ty[1]]
      end
      # `svalue`: a scalar (not a pointer) passed by value, the algorithm's value (std::iota's start).
      next ['value', ty] if mode == 'svalue' && kind.nil? && ty.is_a?(String) && BorrowLayouts::PRIMITIVES.key?(ty) && system_effects_builtin_targ?(lname)
      break nil if mode == 'svalue' || mode == 'sbyval' || mode == 'tbyval'
      break nil unless bh(ty) == 'ptr'
      pointee = unconst(ty[1])
      # `cstr` on a reference to a character array (a string literal bound to `const T &` with T = char[N]): the string read
      # to its NUL, as `const char *` is.
      if mode == 'cstr' && kind.nil? && bh(pointee) == 'array' && pointee.length == 3 && unconst(pointee[2]) == 'char'
        next ['cstr', 'char']
      end
      # `result`: the leading pointer parameter is the buffer of an aggregate result (a std::string), which the function
      # initializes: an `init` argument, not the object (the first parameter that is not one).
      if mode == 'result'
        break nil unless kind.nil? && i == 0 && bh(pointee) == 'struct'
        result_type = pointee
        enters = true if t[:prefix] == '_ZSt11make_sharedI'
        next ['init', pointee]
      end
      # (position "PREFIX") on a pointer: the same position struct (a deque's iterator), read through the caller's copy.
      if mode == 'position' && kind && bh(pointee) == 'struct' && pointee[1].is_a?(IRStr) && pointee[1].to_s.start_with?(kind)
        next ['position-ref', pointee]
      end
      # `scalar`: a reference to a scalar that is not a pointer, read and not kept (the value an algorithm searches for or removes).
      if mode == 'scalar' && kind.nil?
        break nil unless pointee.is_a?(String) && BorrowLayouts::PRIMITIVES.key?(pointee) && system_effects_builtin_targ?(lname)
        next ['read', pointee]
      end
      first_pointee = pointee if i == first
      # `addr` takes the object's address only: a union, or a struct the module has no layout for (a node's raw storage), is named
      # as `void`, which has no bytes to describe. A struct with a layout keeps its type (the (owned K ...) sources need it).
      if mode == 'addr' && kind.nil? && (bh(pointee) == 'union' || bh(pointee) == 'array' || (bh(pointee) == 'struct' && (!layouts.key?(pointee[1].to_s) || UNION_OBJECT.key?(pointee[1].to_s))))
        next ['addr', 'void']
      end
      # An address-only argument after the object keeps nothing of what it points to (an empty allocator): no copy to bound.
      next ['addr', pointee] if mode == 'addr' && kind.nil? && i != first
      # `heap`: the pointer names memory the callee destroys, constructs into or releases (std::destroy_at, a construct that
      # places an object): external memory, or memory a place owns under an exclusive loan, as `operator delete` takes it. A
      # local is refused, whatever the pointee (its destructor or constructor would not be seen by the drop obligations).
      next ['external', 'void'] if mode == 'heap' && kind.nil?
      # `ccopy` and `cmove` (an argument after the object and the memory it is built in): the constructor's argument is a value of
      # the type being constructed (the pointee of the `heap` parameter), so the kept copy is that type's own: a copy of a scalar,
      # a std::string or a plain struct holds no local address, and a pointer must be external or null. Any other argument
      # (a std::string_view built from a std::string keeps its address) gets no contract from the template.
      if (mode == 'ccopy' || mode == 'cmove') && kind.nil?
        j = t[:modes].index('heap')
        built = j && bh(params[j]) == 'param' && bh(unconst(params[j][3])) == 'ptr' ? unconst(unconst(params[j][3])[1]) : nil
        break nil unless j && i > j && built
        # A scalar holds no address, but only a by-value copy of it into the same scalar type is that (a built struct holding a pointer
        # or a reference_wrapper could keep the address of the argument's referent): the type must match below.
        break nil unless same_system_type?(built, pointee)
        next ['keep', pointee] if bh(pointee) == 'ptr'
        kept = system_effects_struct(pointee)
        break nil unless (pointee.is_a?(String) && BorrowLayouts::PRIMITIVES.key?(pointee)) || kept == SYSTEM_EFFECTS_STRING ||
                         (kept && system_effects_plain(layouts, kept))
        next [mode == 'ccopy' ? 'read' : 'write', pointee]
      end
      # `crange` (a pointer to the first of a range the callee copies into storage it keeps): the elements are copied, as values of the
      # one type the destination holds (the pointee of the `heap` argument, or the element of the vector that is the object), and
      # that type is a scalar that is not a pointer, a std::string or a plain struct, so the copies hold no local address (a built
      # std::reference_wrapper<const long>, or a std::string from a std::string_view, would keep the source's). The callee reads
      # the range from this pointer on: a scalar is a `span`, a string or struct a read of the first element.
      if mode == 'crange' && kind.nil?
        built = first_pointee && bh(first_pointee) == 'struct' ? system_effects_vector_element(layouts, first_pointee[1].to_s) : nil
        break nil unless built && same_system_type?(built, pointee) && system_effects_copyable(layouts, pointee)
        next [pointee.is_a?(String) ? 'span' : 'read', pointee]
      end
      # `functor` (an argument after the object): the callable a std::function is built from or assigned. The object keeps a copy
      # of it, so it is described only when the callable keeps no local address (system_effects_closure): a closure of plain
      # captures. A reference capture, a captured pointer or view is not, and the call gets no contract from the template.
      if mode == 'functor' && kind.nil?
        kept = system_effects_struct(pointee)
        break nil unless i != first && kept
        # A closure with reference members (and values that keep no address): the object holds the places they refer to
        # (BorrowCallEffects#derive_lfunctor), described when the closure's call operators have summaries.
        if !system_effects_closure(layouts, kept)
          break nil unless system_effects_callable?(layouts, kept) && !(SYSTEM_HELD_OFFSETS[kept] || []).empty?
          lfunctor = i
        end
        enters = true
        next ['read', pointee]
      end
      # `forward` (after a `result` buffer that is a std::shared_ptr<T>): an argument std::make_shared forwards to T's constructor.
      # The call is described only when T keeps no address at all (a closure-plain type: scalars that are not pointers, strings,
      # vectors of those, function pointers excluded) whatever its constructor does with the argument, and the argument is itself a
      # value that holds none: a scalar, a character array (a string literal) or a closure-plain struct. A pointer argument, or a
      # T with a pointer, reference or view member (which could keep the address of an argument), is refused.
      if mode == 'forward' && kind.nil?
        built = result_type && system_effects_struct(result_type) ? system_effects_pointee_of(layouts, system_effects_struct(result_type), 0) : nil
        # A user type (a struct with a constructor the contract cannot see into) takes no arguments: its constructor could store the
        # address of a forwarded argument in a global. A scalar, a std::string, a std::vector or a std::function has no such code.
        std_built = built && ((built.is_a?(String) && BorrowLayouts::PRIMITIVES.key?(built)) ||
                              (system_effects_struct(built) && (system_effects_struct(built) == SYSTEM_EFFECTS_STRING ||
                               system_effects_owned_class(layouts, system_effects_struct(built), 0))))
        break nil unless std_built
        built_ok = built && ((built.is_a?(String) && BorrowLayouts::PRIMITIVES.key?(built)) ||
                             (system_effects_struct(built) && (system_effects_struct(built) == SYSTEM_EFFECTS_STRING ||
                              system_effects_owned_class(layouts, system_effects_struct(built), 0) || system_effects_closure(layouts, system_effects_struct(built)))))
        break nil unless built_ok
        kept = system_effects_struct(pointee)
        ok = (pointee.is_a?(String) && BorrowLayouts::PRIMITIVES.key?(pointee)) ||
             (bh(pointee) == 'array' && pointee.length == 3 && unconst(pointee[2]) == 'char') ||
             (kept && (kept == SYSTEM_EFFECTS_STRING || system_effects_owned_class(layouts, kept, 0) || system_effects_closure(layouts, kept)))
        break nil unless ok
        enters = true
        next ['cstr', 'char'] if bh(pointee) == 'array'
        next ['read', pointee]
      end
      scalar = pointee.is_a?(String) && BorrowLayouts::PRIMITIVES.key?(pointee)
      if kind
        break nil unless bh(pointee) == 'struct' && pointee[1].is_a?(IRStr) && pointee[1].to_s.start_with?(kind)
      else
        next ['read', pointee] if mode == 'peek'
        # std::vector::emplace_back builds the element from its arguments (ninth batch): the vector's element must be a type that keeps no
        # local address whatever it is built from (a scalar, a std::string, a plain struct, or a pointer, which `keep` bounds), or the
        # argument's own type; with two or more arguments, a std::pair of such members built from scalars, string literals and pointers.
        if (mode == 'copy' || mode == 'move') && i != first && t[:infix].start_with?('E12emplace_back') && t[:prefix].end_with?('St6vectorI')
          elem = first_pointee && bh(first_pointee) == 'struct' ? system_effects_vector_element(layouts, first_pointee[1].to_s) : nil
          literal = bh(pointee) == 'array' && pointee.length == 3 && unconst(pointee[2]) == 'char'
          break nil unless elem && system_effects_emplace_element?(layouts, elem, pointee, literal, params.length - first - 1)
        end
        # A pointer element: the call keeps a copy of the pointer, which must be external or null (apply_call_effects).
        next ['keep', pointee] if (mode == 'copy' || mode == 'move') && i != first && bh(pointee) == 'ptr'
        # A character array (a string literal forwarded to the key or value's constructor: `m.emplace("k", 1)`): the library builds
        # the element from it and may keep its address (a std::string_view) or copy its characters (a std::string), so the array must
        # be a string literal (constant data: no NUL is checked, so a global or heap array of unknown content is refused too, SYSTEM_LITERAL).
        if (mode == 'copy' || mode == 'move') && i != first && bh(pointee) == 'array' && pointee.length == 3 && unconst(pointee[2]) == 'char'
          literals << i
          next ['external', 'void']
        end
        if mode == 'copy' || mode == 'move'
          kept = system_effects_struct(pointee)
          break nil unless i != first && (scalar || kept == SYSTEM_EFFECTS_STRING || (kept && kept == system_effects_struct(first_pointee)) ||
                                    (kept && system_effects_plain(layouts, kept)) || (kept && mode == 'move' && system_effects_unique_ptr?(layouts, kept)))
          next [mode == 'copy' ? 'read' : 'write', pointee]
        end
        break nil if i != first && mode != 'external' && !(mode == 'result') && !scalar && !loaded.include?(i)
      end
      [mode, pointee]
    end
    next unless args
    # The constructor from a raw pointer makes a control block whose disposal runs the destructor of the managed object.
    enters = true if t[:infix] == 'vEEPT_' && t[:prefix].include?('shared_ptrI')
    SYSTEM_ENTER[name] = true if enters
    SYSTEM_CALLABLE[name] = callables unless callables.empty?
    SYSTEM_LITERAL[name] = literals unless literals.empty?
    SYSTEM_KEPTLIST[name] = keptlists unless keptlists.empty?
    SYSTEM_SAME[name] = [0, 1] if t[:prefix].include?('Bit_iterator_base') && params.length == 2
    SYSTEM_LFUNCTOR[name] = lfunctor if lfunctor
    tied = []
    t[:modes].each_with_index do |m, i|
      tied << i if m.is_a?(Array) && (m[0] == 'sbyval' || m[0] == 'tbyval')
      SYSTEM_OWNPOS[name] = i if m.is_a?(Array) && m[0] == 'ownpos'
    end
    SYSTEM_TIED[name] = tied if tied.length >= 2
    # (from-arg K 0 auto): the alias is shared when the argument points to a const object (std::forward<const T &>), else exclusive.
    rets = t[:returns].map do |r|
      next r unless bh(r) == 'from-arg' && r.length == 4 && r[3].to_s == 'auto'
      pk = params[r[1].to_i]
      ty = pk && bh(pk) == 'param' ? unconst(pk[3]) : nil
      r[0, 3] + [ty && bh(ty) == 'ptr' && bh(ty[1]) == 'const' ? 'shared' : 'exclusive']
    end
    return ['call-effects', IRStr.new(name), ['returns', f[2][1]] + rets, t[:throws], ['noescape'], ['closed'], ['args'] + args]
  end
  nil
end

# TRUSTED: names of functions whose bodies are not checked (system functions with a declared contract): they are
# emitted, but what only they refer to is not checked code, so the walk does not enter them.
# Virtual calls (docs/notes/pathb-borrowck.md, "Virtual calls"). The front end lowers `p->f(x)` to loads of the object's vtable
# pointer, of a slot of the table, and a call through the register that holds it. The vtables and type_infos of the module are
# globals with initializers, so the functions a call may reach are known when the class of the object is:
#  * the object is a local variable of a class (or a pointer that is only ever stored the address of one, never
#    otherwise used): its dynamic type is that class, and the call is a direct call of its vtable's entry;
#  * the class of the pointer is declared in an anonymous namespace: no other translation unit can derive from it, so the
#    classes derived from it that this module has (read from the type_info graph) are all there are, and the call reaches
#    one entry of their vtables. The call is made to the symbol VIRTUAL_PREFIX..., whose summary is the join of theirs
#    (BorrowCallEffects#join_entries).
# Only single inheritance is resolved (every class involved has a type_info of kind class or si_class, so the vtable pointer
# of every object points 16 bytes into its class's table); a class with a virtual base or several bases refuses. A pure virtual
# entry is a call that terminates and is left out of the join.
class Devirtualizer
  CLASS_KIND = {'__class_type_info' => 'plain', '__si_class_type_info' => 'single', '__vmi_class_type_info' => 'multiple'}.freeze

  def initialize(forms)
    @tables = {}
    @typeinfo = {}
    forms.each do |f|
      next unless bh(f) == 'global' && f[1].is_a?(IRStr)
      name = f[1].to_s
      next unless name.start_with?('_ZTV') || name.start_with?('_ZTI')
      init = nil
      f.drop(2).each { |part| init = part if bh(part) == 'init' }
      if name.start_with?('_ZTV')
        next if name.start_with?('_ZTVN10__cxxabiv1')
        @tables[name] = init ? vtable_entries(init) : nil
      else
        @typeinfo[name] = init ? typeinfo_entry(init) : nil
      end
    end
    # A vtable defined here whose class has no type_info defined here: the classes derived from it cannot be listed.
    @complete = true
    @tables.each do |n, t|
      @complete = false if t && @typeinfo['_ZTI' + n[4, n.length - 4]].nil?
    end
  end

  def digits?(x)
    return false unless x.is_a?(String) && !x.empty?
    i = x.bytesize
    while (i -= 1) >= 0
      c = x.getbyte(i)
      return false if c < 48 || c > 57
    end
    true
  end

  # The function symbols of a vtable, by byte offset. Another entry (a null, a type_info pointer) is no function.
  def vtable_entries(init)
    out = {}
    init.drop(1).each do |e|
      next unless bh(e) == 'addr' && e.length == 5 && digits?(e[1]) && e[3].is_a?(IRSym) && e[3].sig == '&' && e[4] == '0'
      out[e[1].to_i] = e[3].name
    end
    out
  end

  # [kind, base type_info names] of a type_info: kind 'plain' (no base), 'single', 'multiple', or 'other' (not a class).
  def typeinfo_entry(init)
    kind = 'other'
    bases = []
    init.drop(1).each do |e|
      next unless bh(e) == 'addr' && e.length == 5 && digits?(e[1]) && e[3].is_a?(IRSym) && e[3].sig == '@'
      if e[1] == '0'
        CLASS_KIND.each { |k, v| kind = v if e[3].name == cxxabiv_name(k) }
      elsif e[3].name.start_with?('_ZTI')
        bases << e[3].name
      end
    end
    [kind, bases]
  end

  def cxxabiv_name(k)
    '_ZTVN10__cxxabiv1' + k.length.to_s + k + 'E'
  end

  # The type_info (_ZTI...) and vtable (_ZTV...) names of a class from its struct name: the mangled name of the type
  # (`_ZN...E`) without its _Z, or a plain name N as <length>N. Only classes of an anonymous namespace are closed.
  def self.rest(struct_name)
    return struct_name[2, struct_name.length - 2] if struct_name.start_with?('_Z')
    struct_name.length.to_s + struct_name
  end

  # A class in an anonymous namespace: one of the namespace or class components of its own mangled name (`_ZN` then
  # <length><identifier> components) other than the last, the class's own, is the anonymous namespace's `_GLOBAL__N_...`.
  # A name inside an identifier, a template argument or a substitution does not count.
  def self.anonymous?(struct_name)
    return false unless struct_name.start_with?('_ZN')
    i = 3
    names = []
    while i < struct_name.length && struct_name[i] >= '0' && struct_name[i] <= '9'
      j = i
      j += 1 while j < struct_name.length && struct_name[j] >= '0' && struct_name[j] <= '9'
      len = struct_name[i, j - i].to_i
      return false if len == 0 || j + len > struct_name.length
      names << struct_name[j, len]
      i = j + len
    end
    names.length >= 2 && names[0, names.length - 1].any? { |n| n.start_with?('_GLOBAL__N_') }
  end

  # The vtable entry of class RESTNAME (the part after _ZTV) for SLOT, the function's name; nil when there is none to take
  # (no vtable, or an entry that is no function) and :pure for an entry of a pure virtual function.
  def entry_of(rest_name, slot)
    t = @tables['_ZTV' + rest_name]
    return nil unless t
    fn = t[16 + 8 * slot]
    return nil unless fn
    return :pure if fn == '__cxa_pure_virtual' || fn == '__cxa_deleted_virtual'
    fn
  end

  # The functions a virtual call of SLOT on an object of the class STRUCT_NAME (its static type) may reach: when the dynamic
  # type is known (DYNAMIC, a class derived from it by single inheritance), its entry; else, for a class of an anonymous
  # namespace, the entries of every class derived from it. Nil when unresolved.
  def candidates(struct_name, slot, dynamic)
    rest_name = Devirtualizer.rest(struct_name)
    ti = @typeinfo['_ZTI' + rest_name]
    return nil unless ti && (ti[0] == 'plain' || ti[0] == 'single')
    if dynamic
      drest = Devirtualizer.rest(dynamic)
      cur = '_ZTI' + drest
      steps = 0
      while cur != '_ZTI' + rest_name
        info = @typeinfo[cur]
        return nil unless info && info[0] == 'single'
        cur = info[1][0]
        steps += 1
        return nil if steps > 64
      end
      info = @typeinfo['_ZTI' + drest]
      return nil unless info && (info[0] == 'plain' || info[0] == 'single') && @tables['_ZTV' + drest]
      fn = entry_of(drest, slot)
      return nil unless fn.is_a?(String)
      return [fn]
    end
    return nil unless Devirtualizer.anonymous?(struct_name) && @complete
    return nil unless ti[0] == 'plain' || ti[0] == 'single'
    @closed ||= {}
    key = struct_name + ':' + slot.to_s
    @closed[key] = closed_candidates(rest_name, slot) unless @closed.key?(key)
    @closed[key]
  end

  # The entries of every class derived from the class REST_NAME (and of it) at SLOT, or nil.
  def closed_candidates(rest_name, slot)
    members = {'_ZTI' + rest_name => true}
    changed = true
    while changed
      changed = false
      @typeinfo.each do |n, info|
        next if members[n] || info.nil?
        if info[1].any? { |b| members[b] }
          members[n] = true
          changed = true
        end
      end
    end
    out = []
    members.each_key do |n|
      info = @typeinfo[n]
      return nil unless info && (info[0] == 'plain' || info[0] == 'single')
      mrest = n[4, n.length - 4]
      next unless @tables.key?('_ZTV' + mrest)
      return nil unless @tables['_ZTV' + mrest]
      fn = entry_of(mrest, slot)
      return nil unless fn
      next if fn == :pure
      out << fn unless out.include?(fn)
    end
    out.empty? ? nil : out
  end

  # F with the virtual calls it makes resolved, or F itself.
  # Whether X has a call through a register, the only statement that rewrite changes.
  def indirect_call?(x)
    return false unless x.is_a?(Array)
    return true if x[0] == 'call' && x.length >= 3 && x[2].is_a?(String) && x[2].start_with?('%')
    i = -1
    while (i += 1) < x.length
      return true if x[i].is_a?(Array) && indirect_call?(x[i])
    end
    false
  end

  def rewrite(f)
    return f unless indirect_call?(f) # (most functions: what follows finds out what each register and local is)
    regs = {}
    slots = {}
    uses = {}
    stores = {}
    @slot_bad = {}
    @reg_bad = {}
    @var_loads = {}
    @alias_of = {}
    f.each do |x|
      next unless bh(x) == 'params'
      x.drop(1).each { |p| regs[p[1]] = [p[3], nil] if bh(p) == 'param' && p[1].is_a?(String) }
    end
    scan = lambda do |x|
      next unless x.is_a?(Array)
      if bh(x) == 'let' && x.length == 4 && x[1].is_a?(String)
        regs[x[1]] = [x[2], x[3]]
      elsif bh(x) == 'slot' && x[1].is_a?(IRStr)
        slots[x[1].to_s] = x[2]
      end
      i = -1
      while (i += 1) < x.length
        y = x[i]
        # (let R T (bitcast T $"d")) and (let R T (offset $"d" N)), N >= 8: R is an alias of the object that may only be stored
        # into a pointer variable (a cast) or be the address of a load or store (a field at an offset past the vptr).
        if i == 3 && bh(x) == 'let' && x.length == 4 && (bh(y) == 'bitcast' || bh(y) == 'offset') && y.length >= 3
          o = bh(y) == 'bitcast' ? y[2] : y[1]
          if o.is_a?(IRSym) && o.sig == '$'
            if bh(y) == 'bitcast' || (digits?(y[2]) && y[2].to_i >= 8)
              @alias_of[x[1]] = [o.name, bh(y)]
            else
              @slot_bad[o.name] = true
            end
            next
          end
        end
        if y.is_a?(IRSym) && y.sig == '$'
          ok = (i == 2 && (bh(x) == 'load' || bh(x) == 'store')) || (i == 1 && (bh(x) == 'decl' || bh(x) == 'scope-end'))
          uses[y.name] = true unless ok
          (stores[y.name] ||= []) << x[3] if ok && bh(x) == 'store'
          # An object's own storage may be named only as a method's receiver, by a read of its vtable pointer, by the
          # declaration, by the store of its own class's vtable (an inlined constructor), as the value stored into a pointer
          # variable, and through the aliases above: any other use (a cast, a copy, a projection) can change its vptr
          # (see known_class).
          vstore = false
          if i == 2 && bh(x) == 'store' && x[1] == ['ptr', ['const', 'long']] && x[3].is_a?(String) && regs[x[3]] && bh(slots[y.name]) == 'struct' && slots[y.name][1].is_a?(IRStr)
            e = regs[x[3]][1]
            vstore = bh(e) == 'offset' && e.length == 3 && e[1].is_a?(IRSym) && e[1].sig == '@' && e[2] == '16' &&
                     e[1].name == '_ZTV' + Devirtualizer.rest(slots[y.name][1].to_s)
          end
          obj_ok = vstore || (i == 3 && bh(x) == 'drop-obligation') ||
                   (i == 1 && (bh(x) == 'decl' || bh(x) == 'scope-end')) ||
                   (i == 3 && bh(x) == 'call' && x[2].is_a?(IRSym) && x[2].sig == '&') ||
                   (i == 3 && bh(x) == 'store' && x[2].is_a?(IRSym) && x[2].sig == '$' && bh(slots[x[2].name]) == 'ptr') ||
                   (i == 2 && bh(x) == 'load' && x[1] == ['ptr', ['const', 'long']])
          @slot_bad[y.name] = true unless obj_ok
        elsif y.is_a?(String) && y.start_with?('%')
          reg_ok = (i == 1 && (bh(x) == 'let' || bh(x) == 'decl' || bh(x) == 'nonnull')) ||
                   (i == 2 && bh(x) == 'load' && x[1] == ['ptr', ['const', 'long']]) ||
                   (i == 3 && bh(x) == 'call')
          @reg_bad[y] = true unless reg_ok
          al = @alias_of[y]
          if al
            al_ok = (al[1] == 'bitcast' && i == 3 && bh(x) == 'store' && x[2].is_a?(IRSym) && x[2].sig == '$' && bh(slots[x[2].name]) == 'ptr') ||
                    (al[1] == 'offset' && i == 2 && (bh(x) == 'load' || bh(x) == 'store'))
            @slot_bad[al[0]] = true unless al_ok
          end
        end
        scan.call(y)
      end
      if bh(x) == 'let' && x.length == 4 && bh(x[3]) == 'load' && x[3].length == 3 && x[3][2].is_a?(IRSym) && x[3][2].sig == '$'
        (@var_loads[x[3][2].name] ||= []) << x[1]
      end
    end
    scan.call(f)
    # (a form with no such call in it is itself in the result)
    walk = lambda do |x|
      next x unless x.is_a?(Array)
      callee = resolve(x[2], regs, slots, uses, stores) if bh(x) == 'call' && x.length >= 3 && x[2].is_a?(String) && x[2].start_with?('%')
      out = nil
      i = -1
      while (i += 1) < x.length
        y = x[i]
        z = callee && i == 2 ? callee : walk.call(y)
        next if z.equal?(y)
        out ||= x.dup
        out[i] = z
      end
      out ? out.freeze : x
    end
    walk.call(f)
  end

  def def_of(reg, regs)
    d = regs[reg]
    d && d[1]
  end

  # The callee symbol for the call through register FN, or nil.
  def resolve(fn, regs, slots, uses, stores)
    e = def_of(fn, regs)
    return nil unless bh(e) == 'load' && e.length == 3 && e[2].is_a?(String)
    a = def_of(e[2], regs)
    a = def_of(a[2], regs) if bh(a) == 'bitcast' && a.length == 3 && a[2].is_a?(String)
    return nil unless bh(a) == 'index' && a.length == 4 && a[1].is_a?(String) && a[3] == '8'
    k = a[2]
    return nil unless bh(k) == 'const' && k.length == 3 && digits?(k[2])
    slot = k[2].to_i
    v = def_of(a[1], regs)
    return nil unless bh(v) == 'load' && v.length == 3 && v[1] == ['ptr', ['const', 'long']]
    obj = v[2]
    static = obj.is_a?(String) && regs[obj] ? regs[obj][0] : nil
    static = ['ptr', slots[obj.name]] if obj.is_a?(IRSym) && obj.sig == '$' && slots[obj.name]
    return nil unless bh(static) == 'ptr' && bh(static[1]) == 'struct' && static[1][1].is_a?(IRStr)
    sname = static[1][1].to_s
    dynamic = known_class(obj, regs, slots, uses, stores, 0)
    names = candidates(sname, slot, dynamic ? dynamic : nil)
    return nil unless names
    return IRSym.new('&', names[0]) if names.length == 1
    key = VIRTUAL_PREFIX + sname + ':' + slot.to_s
    VIRTUAL_CALLS[key] = names
    IRSym.new('&', key)
  end

  # The class of the local variable whose address X is (the object's dynamic type), or nil.
  # The class of the local variable whose address X is (the object's dynamic type), or nil. The object's storage must not be
  # used in a way that could rewrite its vtable pointer: it, and every pointer loaded from the variable that holds its
  # address, appear only as receivers, vptr reads and the stored-once address (a cast, a copy or a store through either could
  # make the object another class).
  def known_class(x, regs, slots, uses, stores, depth)
    return nil if depth > 6
    if x.is_a?(IRSym)
      ty = x.sig == '$' ? slots[x.name] : nil
      return nil if @slot_bad[x.name]
      return (bh(ty) == 'struct' && ty[1].is_a?(IRStr)) ? ty[1].to_s : nil
    end
    return nil unless x.is_a?(String) && regs[x]
    e = regs[x][1]
    return nil unless bh(e) == 'load' && e.length == 3 && e[2].is_a?(IRSym) && e[2].sig == '$'
    var = e[2].name
    return nil unless (@var_loads[var] || []).all? { |r| !@reg_bad[r] }
    s = stores[var]
    return nil if uses[var] || s.nil? || s.length != 1
    v = s[0]
    al = v.is_a?(String) ? @alias_of[v] : nil
    v = IRSym.new('$', al[0]) if al && al[1] == 'bitcast'
    known_class(v, regs, slots, uses, stores, depth + 1)
  end
end

def emitted_functions(forms, trusted = {})
  defs = {}
  forms.each { |f| defs[bname(f[1])] = f if %w[function global].include?(bh(f)) && f[1].is_a?(IRStr) }
  live = {}
  work = []
  defs.each do |name, f|
    parts = f.drop(2)
    linked = parts.none? { |p| %w[static extern].include?(bh(p)) || p == ['weak'] } # (weak attr) is an interface symbol
    startup = bh(f) == 'function' && parts.any? { |p| %w[constructor destructor].include?(bh(p)) }
    next unless linked || startup
    live[name] = true
    work << name
  end
  forms.each do |f|
    next unless bh(f) == 'alias' && f[2].is_a?(IRStr)
    t = bname(f[2])
    next unless defs.key?(t) && !live.key?(t)
    live[t] = true
    work << t
  end
  refs = lambda do |x, out|
    if x.is_a?(IRSym)
      out << x.name if x.sig == '@' || x.sig == '&'
    elsif x.is_a?(Array)
      i = -1
      while (i += 1) < x.length
        refs.call(x[i], out) unless String === x[i]
      end
    end
  end
  until work.empty?
    out = []
    name = work.pop
    if trusted.key?(name)
      # A contract that hands a callable or arguments to the program's code (SYSTEM_ENTER) does not check that code: it stays
      # live, found through the bodies of the system functions between (which are not checked themselves).
      if SYSTEM_ENTER.key?(name)
        seen = {name => true}
        scan = [name]
        until scan.empty?
          sub = []
          refs.call(defs[scan.pop], sub)
          sub.each do |r|
            next if seen.key?(r) || !defs.key?(r)
            seen[r] = true
            if SYSTEM_FUNCTIONS.key?(r) || bh(defs[r]) == 'global'
              scan << r
            elsif !live.key?(r)
              live[r] = true
              work << r
            end
          end
        end
      end
      next
    end
    refs.call(defs[name], out)
    out.each do |r|
      # A long double function's own name is its x87 entry, which calls the __nfcxx_ldr_ function.
      r = '__nfcxx_ldr_' + r if !defs.key?(r) && defs.key?('__nfcxx_ldr_' + r)
      next unless defs.key?(r) && !live.key?(r)
      live[r] = true
      work << r
    end
  end
  forms.select { |f| bh(f) == 'function' && (!f[1].is_a?(IRStr) || live.key?(bname(f[1]))) }
end

# The text up to the first '[' or space: `text.split(/[\[ ]/)[0]` without a Regexp (the closed world has none). The text
# is never empty at the call site (it follows a '*%' prefix), so the result is the same string.
def register_name(text)
  i = 0
  i += 1 while i < text.length && text[i] != '[' && text[i] != ' '
  text[0, i]
end

# --heap-use: a use of heap memory that this function has freed on every path to the use (docs/notes/pathb-borrowck.md, "Heap
# memory after its release"). The checker takes heap memory as external memory, which nothing ends. This pass is apart from it and
# knows no loans: it numbers pointer values and says which of them are certainly released, so what it does not know makes it silent,
# never wrong, and it also reads the functions that the checker refuses. One walk in the order of the text is enough: that a value
# was released is never undone, so all a loop changes are the places that hold values, and those it may write are forgotten at
# its head. A label that a jump not yet seen reaches forgets everything.
class HeapUse
  FREES = %w[_ZdlPv _ZdaPv _ZdlPvm _ZdaPvm _ZdlPvSt11align_val_t _ZdaPvSt11align_val_t _ZdlPvmSt11align_val_t _ZdaPvmSt11align_val_t
             free].to_h { |n| [n, true] }.freeze
  # A value is [NUMBER, OFFSET], OFFSET nil when it is not constant. The null pointer (a unique_ptr that was moved from holds
  # ['moved NAME', 0]):
  NULL_VALUE = ['null', 0].freeze
  # What a state says of a number ("!NUMBER"): released, null, or either one, by path.
  FREED = ['freed', nil].freeze
  NULLED = ['null', nil].freeze
  GONE = ['freed or null', nil].freeze
  USED = ['used', nil].freeze
  MAX_DEPTH = 60
  MAX_FLOW = 400 # the forms of a function that `flow` looks at, at most
  KEPT_FORMS = 200 # a walk of a function with fewer forms costs about what reading it back does, and is not kept

  attr_reader :errors, :engaged, :functions, :scope_errors

  # ENGAGED: the offset of the flag in a std::optional<T>, by T as a name spells it (engaged_flags).
  # FORMS: the module, with the functions of the library that are not walked, but whose bodies `flow` reads.
  def initialize(functions, engaged = {}, forms = [], cache = nil)
    @cache = cache
    @asked = nil # what the walk under way asked of other functions: the kind and the name => the answer's text
    @functions = {}
    @engaged = engaged
    functions.each { |f| @functions[bname(f[1])] = f if f[1].is_a?(IRStr) }
    @bodies = {}
    forms.each { |f| @bodies[bname(f[1])] = f if bh(f) == 'function' && f[1].is_a?(IRStr) }
    @summaries = {}
    @flows = {}
    @deleters = {} # T, as a name spells it => plain_deleter?
    @errors = []
    @scope_errors = [] # [FUNCTION, ERROR]: a local used after its scope, which the check of the loans may have found too
    @depth = 0
  end

  OPTIONAL_BASE = '_ZSt22_Optional_payload_baseI'

  def self.engaged_flags(forms)
    out = {}
    forms.each do |f|
      next unless bh(f) == 'borrow-layout' && bh(f[1]) == 'struct' && f[1][1].to_s.start_with?(OPTIONAL_BASE)
      flag = f.find { |x| bh(x) == 'field' && x[1].to_s == '_M_engaged' }
      out[f[1][1].to_s[OPTIONAL_BASE.length..-2]] = flag[2].to_i if flag
    end
    out
  end

  def run
    @functions.each_key { |name| summary(name) }
    self
  end

  # The parameters that a function releases, and those it reads or writes through, on every path to a return: {INDEX => 'freed' or
  # 'used'}. Nil when it is not known (no body, a cycle of calls).
  def summary(name)
    return @summaries[name] if @summaries.key?(name)
    f = @functions[name]
    return nil if f.nil? || @depth > MAX_DEPTH
    @summaries[name] = nil
    @depth += 1
    errors, scope_errors, params = walked(f, false)
    @depth -= 1
    unless f.any? { |x| x.is_a?(Array) && %w[system unchecked].include?(bh(x)) }
      @errors.concat(errors)
      scope_errors.each { |e| @scope_errors << [name, e] }
    end
    @summaries[name] = replaceable?(f) ? nil : params
  end

  # What a walk asks: whether NAME is a function of the module that is walked ('f'), its summary ('s'), its flow ('w'), or whether it
  # is a member of a std::unique_ptr whose deleter only frees ('d').
  def ask(kind, name)
    answer = answer_to(kind, name)
    @asked[kind + name] ||= KeptValue.dump(answer) if @asked
    answer
  end

  # (weak attr): another definition may take its place
  def replaceable?(f)
    f.any? { |x| bh(x) == 'weak' && x.length > 1 }
  end

  # What a small function does with the pointers in the memory that its parameters point to (HeapWalk#flow), nil when it is not known.
  def flow(name)
    return @flows[name] if @flows.key?(name)
    f = @functions[name] || @bodies[name]
    return nil if f.nil? || @depth > MAX_DEPTH
    @flows[name] = nil
    return nil if replaceable?(f) || forms_in(f, 0) > MAX_FLOW
    @depth += 1
    found = walked(f, true)[2]
    @depth -= 1
    @flows[name] = found
  end

  # The forms of a function that only passes its pointer to operator delete (default_delete<T>::operator() of a T with no destructor).
  DELETER_FORMS = %w[ret params system weak slot decl store let eval scope-end return block loc].to_h { |n| [n, true] }.freeze

  # Whether the std::unique_ptr<T> with the default deleter, of which NAME is a member, ends its object by operator delete and
  # nothing else: the body of default_delete<T>::operator() is in the module and runs no destructor of T. The end, the reset or the
  # assignment of such a unique_ptr then writes its own pointer and no memory that another name reaches.
  def plain_deleter?(name)
    at = name.index('St10unique_ptrI')
    to = at && name.index('St14default_deleteI', at)
    return false unless to
    type = name[at + 15...to]
    return @deleters[type] if @deleters.key?(type)
    prefix = '_ZNKSt14default_deleteI' + type + 'EclEP'
    found = nil
    @bodies.each { |n, f| found ||= f if n.start_with?(prefix) }
    @functions.each { |n, f| found ||= f if n.start_with?(prefix) }
    @deleters[type] = !found.nil? && !replaceable?(found) && frees_only?(found.drop(2), true)
  end

  def frees_only?(forms, statements)
    forms.each do |x|
      next unless x.is_a?(Array)
      h = bh(x)
      return false if statements && !DELETER_FORMS[h]
      return false if h == 'call' && !(x[2].is_a?(IRSym) && x[2].sig == '&' && FREES[x[2].name])
      return false if h == 'store' && !(x[2].is_a?(IRSym) && x[2].sig == '$')
      return false unless frees_only?(x, h == 'block')
    end
    true
  end

  def answer_to(kind, name)
    case kind
    when 'f' then @functions.key?(name)
    when 's' then summary(name)
    when 'd' then plain_deleter?(name)
    else flow(name)
    end
  end

  # [errors, scope errors, result] of a walk of F, from the walk or from what was kept of one. Only a walk that found no error is kept.
  def walked(f, flowing)
    key = @cache && forms_in(f, 0) > KEPT_FORMS && @cache.walk_key(f, flowing, @engaged)
    kept = key && recall(key)
    return [[], [], kept[0]] if kept
    outer = @asked
    @asked = key ? {} : nil
    walker = HeapWalk.new(self, f, flowing)
    walker.run
    result = flowing ? walker.flow : walker.params
    @cache.write(key, KeptValue.dump([@asked.to_a, result])) if key && walker.errors.empty? && walker.scope_errors.empty?
    @asked = outer
    [walker.errors, walker.scope_errors, result]
  end

  # [result] of the walk kept under KEY, when each thing that it asked is still answered the same. The questions are asked in the walk's
  # order, so where one has another answer, those before it are the ones that a new walk asks first: none is asked that it would not.
  def recall(key)
    body = @cache.read(key)
    return nil unless body
    asked, result = KeptValue.load(body.b)[0]
    asked.each do |question, was|
      return nil unless KeptValue.dump(answer_to(question.byteslice(0, 1), question.byteslice(1, question.bytesize - 1))) == was
    end
    [result]
  end

  def forms_in(x, n)
    x.each { |y| n = forms_in(y, n + 1) if y.is_a?(Array) && n <= MAX_FLOW }
    n
  end
end

# Where the elements of a function's local vectors of pointers, std::string_views or unique_ptrs may point (docs/notes/pathb-borrowck.md,
# "What a vector's elements point to"). It takes no account of the order of the statements: a slot, a register and a vector's elements have
# the set of all that is ever put in them, so the set is never too small. Its members:
#   '&NAME'  a local's storage (for a std::string its characters too)     '@V'  an element of the vector V, or an iterator of it
#   '%V'     (a mark) the value was read from an element of V             '?'   anything else
class HeapPoints
  VECTORS = { '_ZSt6vectorIP' => 'pointer', '_ZSt6vectorISt17basic_string_viewI' => 'view', '_ZSt6vectorISt10unique_ptrI' => 'owner' }.freeze
  VIEW = 'St17basic_string_viewI'
  STRING = 'NSt7__cxx1112basic_stringI'
  ITERATOR = '9__gnu_cxx17__normal_iteratorI'
  # What the members give, by the end of their name.
  ELEMENT = %w[EixEm E2atEm E5frontEv E4backEv E4dataEv].freeze
  ENDS = %w[E5beginEv E3endEv E6cbeginEv E4cendEv].freeze
  CHARS = (ELEMENT + ENDS + %w[E5c_strEv]).freeze
  QUIET = %w[E5clearEv E8pop_backEv E7reserveEm E13shrink_to_fitEv ED1Ev ED2Ev EC1Ev EC2Ev E4sizeEv E5emptyEv E8capacityEv E8max_sizeEv].freeze
  MAX_PASSES = 12

  attr_reader :vectors

  def initialize(form)
    @form = form
    @vectors = {}  # a local vector => the kind of its elements
    @strings = {}
    @moved = {}
    @declared = {}
    form.each do |x|
      next unless bh(x) == 'slot' && x[1].is_a?(IRStr) && bh(x[2]) == 'struct' && x[2][1].is_a?(IRStr)
      type = x[2][1].to_s
      VECTORS.each { |prefix, kind| @vectors[x[1].to_s] = kind if type.start_with?(prefix) }
      @strings[x[1].to_s] = true if type.start_with?('_Z' + STRING)
    end
  end

  # False when there is nothing to know.
  def run
    return false if @vectors.empty?
    @sets = {}      # a register (its name), a slot ('$NAME') or a vector's elements ('@NAME') => its set
    params = @form[3].is_a?(Array) ? @form[3].drop(1).select { |p| bh(p) == 'param' } : []
    params.each { |p| add(p[1], ['?']) }
    passes = 0
    begin
      @changed = false
      passes += 1
      return false if passes > MAX_PASSES
      @form.drop(4).each { |x| statement(x) }
    end while @changed
    true
  end

  # The locals that the pointer X, read from an element of a vector, may name; nil when it is no such pointer, or may name anything else.
  def named(x)
    set = value(x)
    return nil unless set.any? { |t| t.start_with?('%') }
    set = set.reject { |t| t.start_with?('%') }
    return nil if set.empty? || set.any? { |t| !t.start_with?('&') || !@declared[t[1..-1]] || @moved[t[1..-1]] }
    set.map { |t| t[1..-1] }
  end

  # The same of what the object at X (a std::string_view) holds.
  def held(x)
    @sets['held'] = loaded(value(x))
    named('held')
  end

  # The vector that X is the address of an element of, when no element of it leaves it but by its end.
  def element(x)
    set = value(x)
    return nil unless set.length == 1 && set[0].start_with?('@')
    kept?(set[0][1..-1]) ? set[0][1..-1] : nil
  end

  def kept?(name)
    @vectors[name] == 'owner' && !get('@' + name).include?('?')
  end

  # The local vector at the address X, or nil.
  def vector(x)
    set = value(x)
    set.length == 1 && set[0].start_with?('&') && @vectors.key?(set[0][1..-1]) ? set[0][1..-1] : nil
  end

  private

  def get(key)
    @sets[key] || []
  end

  def add(key, set)
    old = get(key)
    more = set.reject { |t| old.include?(t) }
    return if more.empty?
    @sets[key] = old + more
    @changed = true
  end

  def value(x)
    if x.is_a?(IRSym)
      return ['&' + x.name] if x.sig == '$'
      return ['?']
    end
    return x.start_with?('%') || x == 'held' ? get(x) : [] if x.is_a?(String)
    return ['?'] unless x.is_a?(Array)
    case bh(x)
    when 'null', 'const' then []
    when 'offset', 'index' then value(x[1])
    when 'bitcast' then value(x[2])
    else ['?']
    end
  end

  # What is read through a pointer of the set.
  def loaded(set)
    out = []
    set.each do |t|
      if t.start_with?('&')
        out += get('$' + t[1..-1])
      elsif t.start_with?('@')
        out += get(t) + ['%' + t[1..-1]]
      elsif t == '?'
        out << t
      end
    end
    out.uniq
  end

  # VALUES are put where a pointer of the set TO points.
  def put(to, values)
    to.each do |t|
      if t.start_with?('&')
        add('$' + t[1..-1], values)
        add('@' + t[1..-1], values) if @vectors.key?(t[1..-1])
      elsif t.start_with?('@')
        add(t, values)
      elsif t == '?'
        lose(values)
      end
    end
  end

  # The pointers of the set go to code that is not followed: it may write what they point to, and all that is reached from there.
  def lose(set, seen = {})
    set.each do |t|
      next if t == '?' || t.start_with?('%') || seen[t]
      seen[t] = true
      put([t], ['?'])
      lose(get('$' + t[1..-1]), seen) if t.start_with?('&')
      lose(get('@' + t[1..-1]), seen)
    end
  end

  def statement(x)
    return unless x.is_a?(Array)
    case bh(x)
    when 'let'
      if bh(x[3]) == 'call'
        call(x[3], x[1])
      elsif bh(x[3]) == 'load'
        add(x[1], loaded(value(x[3][2]))) if bh(unconst(x[2])) == 'ptr'
      elsif bh(unconst(x[2])) == 'ptr'
        add(x[1], value(x[3]))
      end
    when 'set'
      add(x[1], value(x[2])) if x[2].is_a?(Array) || (x[2].is_a?(String) && x[2].start_with?('%'))
    when 'eval'
      call(x[1], nil) if bh(x[1]) == 'call'
    when 'store'
      put(value(x[2]), value(x[3])) if bh(unconst(x[1])) == 'ptr'
    when 'copy'
      put(value(x[2]), loaded(value(x[3])))
    when 'decl'
      @declared[x[1].name] = true if x[1].is_a?(IRSym) && x[1].sig == '$' && x[2] != 'ref'
    when 'block', 'loop', 'body', 'step', 'then', 'else', 'eh-pad'
      x.drop(1).each { |y| statement(y) }
    when 'if', 'switch'
      x.drop(2).each { |y| y.is_a?(Array) && %w[then else].include?(bh(y)) ? statement(y) : (y.is_a?(Array) ? y.drop(1).each { |z| statement(z) } : nil) }
    when 'slot', 'scope-end', 'block-end', 'loc', 'label', 'goto', 'return', 'case', 'default', 'nonnull', 'rref-arg', 'bounds', 'drop-obligation'
      nil
    else
      lose_named(x) unless HeapWalk::QUIET.key?(bh(x))
    end
  end

  def lose_named(x)
    return x.each { |y| lose_named(y) } if x.is_a?(Array)
    lose(value(x)) if x.is_a?(IRSym) || (x.is_a?(String) && x.start_with?('%'))
  end

  def call(e, reg)
    callee = e[2].is_a?(IRSym) && e[2].sig == '&' ? e[2].name : nil
    args = e.drop(3)
    result = nil
    if bh(args[0]) == 'sret'
      result = value(args[0][2])
      args = args.drop(1)
    end
    given = callee && args[0] ? member(callee, args) : nil
    if given.nil?
      args.each { |a| bh(a) == 'byval' ? lose(loaded(value(a[2]))) : lose(value(a)) }
      lose(value(e[2])) unless callee
      given = ['?']
    end
    add(reg, given) if reg && bh(unconst(e[1])) == 'ptr'
    put(result, given) if result
  end

  # What the call of a member that is known gives (a pointer, or what the object it returns holds), nil for any other call.
  def member(name, args)
    this = value(args[0])
    if name.start_with?('_ZSt4moveIR', '_ZSt7forwardI')
      moved(this)
      return this
    elsif name.start_with?('_ZNSt6vectorI', '_ZNKSt6vectorI')
      return vector_member(name, args, this)
    elsif name.start_with?('_ZNK' + VIEW)
      return loaded(this) if name.end_with?(*CHARS) || name.include?('E6substrE')
      return []
    elsif name.start_with?('_ZN' + VIEW)
      return [] if name.end_with?('EC1Ev', 'E13remove_prefixEm', 'E13remove_suffixEm')
      return nil unless name.end_with?('EC1EPKc', 'EC1EPKcm')
      put(this, value(args[1]))
      return []
    elsif name.start_with?('_ZNSt7__cxx1112basic_stringI', '_ZNKSt7__cxx1112basic_stringI')
      return this if name.end_with?(*CHARS) || name.include?('EcvSt17basic_string_viewI')
      moved(this + (args[1] ? value(args[1]) : [])) if name.include?('E4swapER')
      return []
    elsif name.start_with?('_ZN' + ITERATOR, '_ZNK' + ITERATOR)
      return this if name.end_with?('EppEv', 'EmmEv', 'EpLEl', 'EmIEl')
      if name.include?('EC1I') && args.length == 2
        put(this, loaded(value(args[1])))
        return []
      end
      return loaded(this)
    elsif name.start_with?('_ZN9__gnu_cxxeqI', '_ZN9__gnu_cxxneI', '_ZN9__gnu_cxxmiI')
      return []
    elsif name.start_with?('_ZNSt10unique_ptrI', '_ZNKSt10unique_ptrI')
      return ['?'] if name.end_with?('E3getEv', 'EptEv', 'EdeEv', 'EcvbEv', 'ED1Ev')
    elsif reader?(name)
      return ['?']
    end
    nil
  end

  # The characters of a string that is moved from may live on in another one.
  def moved(set)
    set.each { |t| @moved[t[1..-1]] = true if t.start_with?('&') && @strings[t[1..-1]] }
  end

  # The functions that read what their pointers (or views) name, and keep none.
  def reader?(name)
    READERS.key?(name) || name.start_with?('_ZStlsIcSt11char_traitsIcEERSt13basic_ostreamIT_T0_ES6_St17basic_string_viewI', '_ZStlsISt11char_traitsIcEERSt13basic_ostreamIcT_ES5_PKc')
  end
  READERS = { 'puts' => true, 'strlen' => true, 'strcmp' => true, 'atoi' => true }.freeze
  public :reader?

  def vector_member(name, args, this)
    names = this.select { |t| t.start_with?('&') && @vectors.key?(t[1..-1]) }.map { |t| '@' + t[1..-1] }
    return nil unless names.length == this.length # (another type's, or one that may be anything)
    return names if name.end_with?(*ELEMENT) || name.end_with?(*ENDS)
    return [] if name.end_with?(*QUIET)
    return nil unless args.length == 2 && (name.include?('E9push_backE') || name.include?('E12emplace_backIJ'))
    from = value(args[1])
    names.each do |n|
      if @vectors[n[1..-1]] == 'owner'
        lose(from)
      elsif @vectors[n[1..-1]] == 'view' && from.any? { |t| @strings[t[1..-1]] }
        add(n, from)
      else
        add(n, loaded(from).reject { |t| t.start_with?('%') })
      end
    end
    names
  end
end

# A value may also be the address of a local, ['&NAME', OFFSET], once it is stored or given to a function: at the local's scope-end it is
# released.
#
# FLOWING: the walk reports nothing and finds what the function does with the pointers that its caller's objects hold (`flow`). A pointer
# that was in the memory of a parameter when the function was called has a number of its own (`entry`), and it is assumed that no two
# parameters point to the same memory: the caller sees whether that is so.
class HeapWalk
  attr_reader :errors, :scope_errors, :params, :flow

  def initialize(owner, form, flowing = false)
    @owner = owner
    @form = form
    @flowing = flowing
    @flow = nil
    @scope_errors = []
    @entries = {}  # the number of a pointer that a parameter's memory held at the call => its path, [INDEX, OFFSET...]
    @param_at = {} # a parameter's register => its index among the arguments of a call
    @writes = []   # the bytes written through a parameter, [INDEX, OFFSET, WIDTH]
    @exact = true  # whether @writes has all that is written to memory that is not the function's own
    @fresh = {}    # the numbers that operator new gave
    @pointed = {}  # the locals whose address is a value
    @kept_in = {}  # the registers that are such an address, read from a local (@referred)
    @name = bname(form[1])
    @errors = []
    @params = {}
    @regs = {}    # a register's value
    @addrs = {}   # a register that is the address of a local, [SLOT, OFFSET]
    @conds = {}   # a register that is true (or false) where a value is not null, [VALUE, true]
    @offs = {}    # the offsets of a place's pointers that the walk has written
    @names = {}   # a number's name in a message
    @escaped = {}
    @label_gotos = {}
    @jumps = {}
    @breaks = []
    @continues = []
    @switches = []
    @returns = []
    @loc = nil
    @bail = false
    @set = {}     # the registers that are assigned more than once
    @epochs = 0
    @members = {}
    @node_members = {}
    @stores = {}  # how many times a local is written, or named for more than a load of it
    @referred = {} # a local reference (`const T &x`, set once): the address that it holds, [SLOT, OFFSET]
    @shared = {}  # the numbers of the objects that one local shared_ptr owns alone
    @params_seen = {}
    @points = nil # (HeapPoints) where the elements of local vectors may point, nil when there is no such vector
    @keyed = false # whether the function takes a reference to a map's element by its key
    @keys = {}     # the number of a key's value => its place among the references to a map's elements
    @moved = {}    # the numbers of the vectors' buffers that went from one vector to another
    @owned_in = {} # a local vector of unique_ptrs => the numbers of the objects that were seen in its elements
    @flags = {}   # the offsets of a place's bool members, a std::optional's flag among them, that the walk knows
    @optionals = {}
    @ints = {}     # a register's integer, where the walk knows it
    @round = nil   # in first_rounds and first_round, the round
    @certain = nil # in first_round, whether an error counts
    @optional_slots = {} # a local std::optional => the offset of its flag
    form.each do |x|
      next unless bh(x) == 'slot' && bh(x[2]) == 'struct' && x[2][1].to_s.start_with?('_ZSt8optionalI')
      flag = owner.engaged[x[2][1].to_s['_ZSt8optionalI'.length...-1]]
      @optional_slots[bname(x[1])] = flag if flag
    end
  end

  # The rounds of a loop that first_rounds walks, at most, and the integer types it reckons with.
  MAX_ROUNDS = 3
  INT_TYPES = {'int' => false, 'long' => false, 'long_long' => false, 'unsigned_int' => true, 'unsigned_long' => true,
               'unsigned_long_long' => true}.freeze
  INT_LIMIT = 1 << 30

  # An iterator of a container that keeps each element in a node of its own holds one pointer, to the node; erasing it frees the node.
  NODE_ITERATORS = %w[St14_List_iteratorI St20_List_const_iteratorI St17_Rb_tree_iteratorI St23_Rb_tree_const_iteratorI
                      NSt8__detail14_Node_iteratorI NSt8__detail20_Node_const_iteratorI].freeze
  NODE_CONTAINERS = %w[_ZNSt7__cxx114listI _ZNSt3setI _ZNSt3mapI _ZNSt8multisetI _ZNSt8multimapI _ZNSt13unordered_setI _ZNSt13unordered_mapI
                       _ZNSt18unordered_multisetI _ZNSt18unordered_multimapI].freeze
  # The ends of the paths through a loop's body that its step is walked from, one by one.
  MAX_TAILS = 8

  MAKERS = %w[_ZSt11make_uniqueI _ZSt11make_sharedI].freeze
  SIZES = { 'bool' => 1, 'char' => 1, 'signed_char' => 1, 'unsigned_char' => 1, 'short' => 2, 'unsigned_short' => 2, 'int' => 4, 'unsigned_int' => 4,
            'float' => 4, 'long' => 8, 'unsigned_long' => 8, 'long_long' => 8, 'unsigned_long_long' => 8, 'double' => 8 }.freeze
  # The forms that read or write no memory, or that the walk knows.
  PURE = %w[iconv eq ne index const lt.u lt.s lt.f le.u le.s le.f eh-sel eh-exc wadd wmul wsub wneg pdiff and or xor not cshl cshr cdiv crem
            fconv cf2i alloca p2i i2p u2f fadd fsub fmul fdiv fneg null load bitcast offset bfload eh-tid eh-match].to_h { |n| [n, true] }.freeze
  QUIET = %w[loc nonnull bounds rref-arg eh-state eh-state-outer eh-noexcept drop-live drop-state drop-state-if-live drop-vacant drop-maybe
             block-end barrier unlikely likely weak static system slot drop-obligation ret params join readonly eh-inline-begin eh-inline-end
             eh-types].to_h { |n| [n, true] }.freeze

  def run
    body = @form.drop(4).reject { |x| bh(x) == 'eh-pad' }
    assigned(body)
    body.each { |x| mentions(x) }
    scan(@form)
    return if @bail
    points = HeapPoints.new(@form)
    @points = points if points.run
    state = {}
    params = @form[3].is_a?(Array) ? @form[3].drop(1) : []
    params.each_with_index do |p, i|
      next unless %w[param sret].include?(bh(p))
      @regs[p[1]] = [p[1], 0]
      @param_at[p[1]] = i
      @params_seen[p[1]] = true if bh(p) == 'param'
    end
    last = sequence(body, state)
    @returns << last if last
    return if @returns.empty?
    end_state = @returns[0]
    @returns.drop(1).each { |s| end_state = join(end_state, s) }
    return @flow = found_flow(params.length, end_state) if @flowing
    params.each_with_index do |p, i|
      next unless bh(p) == 'param'
      fact = end_state['!' + p[1]]
      if fact && (fact[0] == 'freed' || fact[0] == 'freed or null')
        @params[i] = 'freed'
      elsif end_state['?' + p[1]]
        @params[i] = 'used'
      end
    end
  end

  # What the caller needs to know of this function, from the state at its end. A path is [INDEX] for the pointer that is the argument
  # itself, and [INDEX, OFFSET...] for one that was read from there.
  #   uses, frees  the paths of the pointers that it reads or writes through, or releases, on each way to a return
  #   writes       the bytes that it writes through a parameter: all that it writes to the caller's memory, when `exact`
  #   stores       [INDEX, OFFSET, SOURCE], the pointers that are there at the end
  #   ret          the SOURCE of the pointer that it returns
  #   read         the parameters whose memory a path goes through
  # A SOURCE is ['at', PATH, OFFSET], ['null'], ['new'] (from operator new), ['gone', NAME] (the address of a local of the function), or nil.
  def found_flow(count, state)
    uses = []
    frees = []
    @entries.each do |n, path|
      fact = state['!' + n]
      frees << path if fact && fact[0] != 'null'
      uses << path if state['?' + n]
    end
    stores = []
    regs = @param_at.invert
    @writes.map { |w| w[0] }.uniq.each do |i|
      root = '*' + regs[i]
      (@offs[root] || []).each do |o|
        next unless @writes.any? { |w| w[0] == i && o >= w[1] && o + 8 <= w[1] + w[2] }
        from = source(kept([root, o], state))
        stores << [i, o, from] if from
      end
    end
    ret = source(state['ret'])
    paths = uses + frees + (stores.map { |s| s[2] } + [ret]).select { |s| s && s[0] == 'at' }.map { |s| s[1] }
    { count: count, uses: uses, frees: frees, writes: @writes, exact: @exact, stores: stores, ret: ret,
      read: paths.select { |p| p.length > 1 }.map { |p| p[0] }.uniq }
  end

  def source(v)
    return nil if v.nil?
    return ['null'] if null?(v)
    return ['new'] if @fresh[v[0]] && v[1] == 0
    return ['gone', v[0].delete_prefix('&').delete_prefix('^')] if v[0].start_with?('&') && !v[0].start_with?('&@')
    path = @entries[v[0]] || (@param_at.key?(v[0]) ? [@param_at[v[0]]] : nil)
    path && ['at', path, v[1]]
  end

  def maker?(callee)
    MAKERS.any? { |m| callee.start_with?(m) }
  end

  # std::move and std::forward
  def moves?(callee)
    callee.is_a?(IRSym) && callee.sig == '&' && callee.name.start_with?('_ZSt4moveIR', '_ZSt7forwardI')
  end

  def assigned(x)
    return unless x.is_a?(Array)
    @set[x[1]] = (@set[x[1]] || 0) + 1 if x[0] == 'set'
    i = -1
    while (i += 1) < x.length
      assigned(x[i]) if x[i].is_a?(Array) # (most of a form is names)
    end
  end

  # The forms whose slot names are no use of the slot's value.
  W_NOT_MENTIONS = %w[slot decl scope-end].freeze

  # Counts what @stores tells of each local.
  def mentions(x)
    if x.is_a?(IRSym)
      @stores[x.name] = (@stores[x.name] || 0) + 1 if x.sig == '$'
      return
    end
    return unless x.is_a?(Array) && !W_NOT_MENTIONS.include?(bh(x))
    return if bh(x) == 'let' && bh(x[3]) == 'load' && x[3][2].is_a?(IRSym)
    if bh(x) == 'store' && x.length == 4 && x[2].is_a?(IRSym) && x[2].sig == '$'
      @stores[x[2].name] = (@stores[x[2].name] || 0) + 1
      return mentions(x[3])
    end
    i = -1
    while (i += 1) < x.length
      mentions(x[i]) unless String === x[i] # (most of a form is names, which mention no local)
    end
  end

  # The locals whose address goes somewhere that this walk does not follow, and how many jumps go to each label.
  def scan(x)
    return unless x.is_a?(Array)
    case bh(x)
    when 'goto'
      @label_gotos[bname(x[1])] = (@label_gotos[bname(x[1])] || 0) + 1
      return
    when 'let'
      if x.length == 4 && x[1].is_a?(String)
        e = x[3]
        return scan_address(x[1], e[2], 0) if bh(e) == 'bitcast' && e.length == 3
        return scan_address(x[1], e[1], number(e[2])) if bh(e) == 'offset' && e.length == 3
        if bh(e) == 'load' && address(e[2])
          to = e[2].is_a?(IRSym) && e[2].sig == '$' ? @referred[e[2].name] : nil
          @kept_in[x[1]] = true if to
          if to && @set[x[1]]
            @escaped[to[0]] = true
          elsif to
            @addrs[x[1]] = to
          end
          return
        end
        if bh(e) == 'call' && e.length == 4 && moves?(e[2])
          # the argument's own address again
          return scan_address(x[1], e[3], 0)
        end
        if bh(e) == 'call' && e.length == 5 && e[2].is_a?(IRSym) && owner_member(e[2].name) == 'assign'
          return scan_address(x[1], e[3], 0)
        end
        if bh(e) == 'call' && e.length >= 4 && e[2].is_a?(IRSym) && (op = optional_member(e[2].name)) && %w[use get assign clear value emplace].include?(op[0])
          e.drop(4).each { |y| y.is_a?(Array) ? scan(y) : escape(y) } if %w[value emplace].include?(op[0])
          # the optional again, or its value, which is at its start
          return scan_address(x[1], e[3], 0)
        end
        # (++it gives `it` again)
        return scan_address(x[1], e[3], 0) if bh(e) == 'call' && e.length == 4 && e[2].is_a?(IRSym) && node_member(e[2].name) == 'step'
      end
    when 'store'
      if x.length == 4 && address(x[2])
        to = address(x[3])
        if to && x[2].is_a?(IRSym) && x[2].sig == '$' && @stores[x[2].name] == 1 && !to[0].start_with?('@')
          @referred[x[2].name] = to
        else
          escape(x[3])
        end
        return
      end
    when 'copy', 'move', 'zero-fill', 'decl', 'scope-end', 'drop-live', 'drop-state', 'drop-state-if-live', 'slot', 'drop-obligation', 'loc', 'nonnull', 'rref-arg'
      return
    when 'call'
      callee = x[2].is_a?(IRSym) && x[2].sig == '&' ? x[2].name : nil
      @bail = true if callee && callee.include?('setjmp')
      if callee && callee.start_with?('_ZNSt6vectorI', '_ZNKSt6vectorI')
        # (it keeps no address of itself)
        x.drop(%w[swap take assign].include?(vector_kind(callee)) ? 5 : 4).each { |y| y.is_a?(Array) ? scan(y) : escape(y) }
        scan(x[3]) if x[3].is_a?(Array)
        return
      end
      if callee && map_member(callee)
        @keyed = true if map_member(callee) == 'at'
        x.drop(map_member(callee) == 'other' ? 4 : 5).each { |y| y.is_a?(Array) ? scan(y) : escape(y) }
        return
      end
      if callee && optional_member(callee)
        # (no member keeps the optional's address; the value may keep one of another argument)
        x.drop(4).each { |y| y.is_a?(Array) ? scan(y) : escape(y) } if %w[value emplace].include?(optional_member(callee)[0])
        return
      end
      if callee && node_member(callee)
        # The iterators do not escape; the container does.
        x.drop(3).each { |y| y.is_a?(Array) ? scan(y) : escape(y) } if node_member(callee) == 'erase'
        return
      end
      if callee && (owner_member(callee) || maker?(callee))
        # The object itself, and the one a move takes from, do not escape. What else is passed does (`unique_ptr<T>(&local)`).
        x.drop(%w[take assign].include?(owner_member(callee)) ? 5 : 4).each { |y| y.is_a?(Array) ? scan(y) : escape(y) }
        return
      end
    when 'byval'
      return if node_iterator?(x[1]) # the callee's own copy
    when 'sret'
      return if node_iterator?(x[1])
      # (a unique_ptr that a call returns: the callee does not keep its address)
      return if bh(x[1]) == 'struct' && x[1][1].to_s.start_with?('_ZSt10unique_ptrI')
    when 'asm', 'asm-block', 'label-addr', 'goto-ind', 'igoto'
      @bail = true
    end
    x.each { |y| y.is_a?(Array) ? scan(y) : escape(y) }
  end

  # A null pointer, for lack of an object or because its unique_ptr was moved from.
  def null?(v)
    v[0] == 'null' || moved?(v)
  end

  def moved?(v)
    v[0].start_with?('moved ')
  end

  def number(x)
    x.is_a?(String) && x.match?(/\A-?[0-9]+\z/) ? x.to_i : nil
  end

  def scan_address(reg, base, off)
    a = address(base)
    @kept_in[reg] = true if base.is_a?(String) && @kept_in[base]
    if a && @set[reg]
      @escaped[a[0]] = true
    elsif a
      @addrs[reg] = [a[0], a[1] && off ? a[1] + off : nil]
    else
      scan(base)
    end
  end

  def escape(x)
    a = address(x)
    @escaped[a[0]] = true if a
  end

  # The local that X is the address of, [SLOT, OFFSET], or nil. A global is a place too, one that any call may write.
  def address(x)
    if x.is_a?(IRSym)
      return [x.name, 0] if x.sig == '$'
      return ['@' + x.name, 0] if x.sig == '@'
      return nil
    end
    return @addrs[x] if x.is_a?(String)
    if bh(x) == 'offset' && x.length == 3
      a = address(x[1])
      return a && [a[0], a[1] && number(x[2]) ? a[1] + number(x[2]) : nil]
    end
    nil
  end

  # The root of the place at X, [ROOT, OFFSET]: a local's or a global's pointer, or one in the object that a known value points to.
  def place(x)
    a = address(x)
    return a[1] ? a : nil if a
    v = value(x)
    v && v[1] && !null?(v) ? [pointee(v), v[1]] : nil
  end

  # The root of the place that the value V points to.
  def pointee(v)
    v[0].start_with?('&') ? v[0][1..-1] : '*' + v[0]
  end

  # The value of X, also where it is the address of a local.
  def pointer(x, state)
    v = value(x)
    return v if v
    a = address(x)
    return nil unless a
    # (it is named, so it is alive)
    state.delete('!&' + a[0])
    @pointed[a[0]] = true
    ['&' + a[0], a[1]]
  end

  # Whose memory a root is: 'local', the function's own; 'param', what a parameter points to, which is never the function's own; 'any'.
  def owner_of(root)
    return root.start_with?('@') ? 'any' : 'local' unless root.start_with?('*')
    @param_at.key?(root[1..-1]) ? 'param' : 'any'
  end

  # Whether two values certainly point to memory of different owners.
  def apart?(v, w)
    return false if v.nil? || w.nil? || null?(v) || null?(w)
    a = pointee(v)
    b = pointee(w)
    return false if a == b
    x = owner_of(a)
    y = owner_of(b)
    x, y, a, b = y, x, b, a if y == 'local'
    return y == 'param' && x == 'param' && @flowing unless x == 'local'
    # (what was there before the function was called, or is from operator new, is no local of it)
    y != 'any' || b.start_with?('@') || !reachable?(a) || @entries.key?(b[1..-1]) || @fresh.key?(b[1..-1])
  end

  # Whether a place may be reached by a name that this walk does not see: heap memory, a global, a local whose address escapes.
  def reachable?(root)
    root.start_with?('*') || root.start_with?('@') || @escaped[root]
  end

  # The value kept for the place AT, nil when none is. What a reachable place holds counts until the next forget_reachable.
  def kept(at, state)
    v = state[at[0] + ':' + at[1].to_s]
    return nil if v.nil? || (v[2] && v[2] != epoch(at[0], state))
    v
  end

  def keep(at, v, state)
    list = (@offs[at[0]] ||= [])
    list << at[1] unless list.include?(at[1])
    state[at[0] + ':' + at[1].to_s] = [v[0], v[1], reachable?(at[0]) ? epoch(at[0], state) : nil]
  end

  # A write to one owner's memory leaves another's: '#' has the last write that may be to any memory, '#p' that or one to what a parameter
  # points to, '#a' the last of all.
  def epoch(root, state)
    k = owner_of(root)
    e = state[k == 'local' ? '#' : (k == 'param' ? '#p' : '#a')]
    e ? e[0] : 0
  end

  # The WIDTH bytes at OFF of ROOT are written (all of it when either is nil).
  def written(root, off, width, state)
    width = nil if off.nil?
    forget(root, width && off, width || 0, state)
    return unless reachable?(root)
    k = owner_of(root)
    i = k == 'param' && @flowing ? @param_at[root[1..-1]] : nil
    return forget_reachable(state) if k == 'any' || (i && (width.nil? || @writes.length >= MAX_WRITES))
    @writes << [i, off, width] if i && !@writes.include?([i, off, width])
    @epochs += 1
    state['#a'] = [@epochs, nil]
    state['#p'] = [@epochs, nil] if k == 'param' && !@flowing
  end
  MAX_WRITES = 40

  def value(x)
    return @regs[x] if x.is_a?(String)
    return nil unless x.is_a?(Array)
    case bh(x)
    when 'null'
      HeapUse::NULL_VALUE
    when 'offset'
      v = value(x[1])
      v && !null?(v) ? [v[0], v[1] && number(x[2]) ? v[1] + number(x[2]) : nil] : nil
    when 'bitcast'
      value(x[2])
    end
  end

  # Forget the pointers of a place that overlap WIDTH bytes at OFF (all of them when OFF is nil).
  def forget(root, off, width, state)
    state.delete('=' + root)
    flags = @flags[root]
    flags&.each { |o| state.delete('~' + root + ':' + o.to_s) if off.nil? || (o < off + width && off <= o) }
    list = @offs[root]
    return unless list
    list.each { |o| state.delete(root + ':' + o.to_s) if off.nil? || (o < off + width && off < o + 8) }
  end

  # A write that this walk does not follow (a call, a store through a pointer): what may be reached by another name is forgotten.
  def forget_reachable(state)
    @exact = false
    renew(state)
  end

  def renew(state)
    @epochs += 1
    state['#'] = state['#p'] = state['#a'] = [@epochs, nil]
  end

  def join(a, b)
    return b if a.nil?
    return a if b.nil?
    out = {}
    a.each do |k, v|
      w = b[k]
      next if w.nil?
      if v == w
        out[k] = v
      elsif k.start_with?('!')
        out[k] = HeapUse::GONE
      end
    end
    # (a local that is alive on one path may be alive)
    b.each { |k, v| out[k] = v if k.start_with?('+') } if @points
    a.each { |k, v| out[k] = v if k.start_with?('+') } if @points
    if a['#'] != b['#']
      renew(out)
    elsif a['#a'] != b['#a']
      @epochs += 1
      out['#p'] = [@epochs, nil] unless a['#p'] == b['#p']
      out['#a'] = [@epochs, nil]
    end
    out
  end

  def join_all(states)
    out = nil
    states.each { |s| out = join(out, s) }
    out
  end

  def report(code, v)
    return if @certain == false
    if v[0].start_with?('&')
      msg = "#{@name}: use-after-scope: #{v[0].delete_prefix('&').delete_prefix('^')}"
      msg += " at #{@loc[0]}:#{@loc[1]}" if @loc
      @scope_errors << msg unless @scope_errors.include?(msg)
      return
    end
    msg = "#{@name}: #{code}: #{moved?(v) ? v[0][6..-1] : @names[v[0]] || 'heap memory'}"
    msg += " at #{@loc[0]}:#{@loc[1]}" if @loc
    @errors << msg unless @errors.include?(msg)
  end

  # A read or a write through V.
  def use(v, state)
    return if v.nil? || v[0] == 'null'
    return report('use-after-move', v) if moved?(v)
    fact = state['!' + v[0]]
    report('use-after-free', v) if fact && fact[0] != 'null'
    state['?' + v[0]] = HeapUse::USED if @params_seen[v[0]] || @entries[v[0]]
  end

  def free(v, state)
    return if v.nil? || v[1].nil? || null?(v) || v[0].start_with?('&')
    fact = state['!' + v[0]]
    report('double-free', v) if fact && fact[0] != 'null'
    state['!' + v[0]] = HeapUse::FREED
  end

  # The number of a value that is new at REG: another one in each round of a loop that is walked round by round (first_rounds).
  def new_number(reg)
    @round ? reg + '~' + @round.to_s : reg
  end

  # A read or a write through X, an address that a local kept.
  def kept_use(x, state)
    a = x.is_a?(String) && @kept_in[x] ? @addrs[x] : nil
    use(['&' + a[0], a[1]], state) if a && state['!&' + a[0]]
  end

  # The value in the place AT, a new number when nothing is known of it.
  def read(at, reg, state, title = nil)
    return [new_number(reg), 0] if at.nil?
    v = kept(at, state)
    if v.nil?
      v = entry(at, state) || [new_number(reg), 0]
      @names[v[0]] = title if title
      keep(at, v, state)
    end
    v
  end

  # The number of the pointer that the place AT held when the function was called, nil when it may have been written since (or is not the
  # caller's).
  def entry(at, state)
    return nil unless @flowing && at[0].start_with?('*')
    base = at[0][1..-1]
    path = @param_at.key?(base) ? [@param_at[base]] : @entries[base]
    return nil if path.nil? || path.length > MAX_PATH || state[path.length == 1 ? '#p' : '#a']
    return nil if path.length == 1 && @writes.any? { |w| w[0] == path[0] && at[1] < w[1] + w[2] && w[1] < at[1] + 8 }
    n = base + '>' + at[1].to_s
    @entries[n] ||= path + [at[1]]
    [n, 0]
  end
  MAX_PATH = 3

  def title(x)
    a = address(x)
    if a.nil? && x.is_a?(String) && @regs[x] && @regs[x][0].start_with?('&')
      a = [@regs[x][0][1..-1]]
    end
    a ? (a[0].start_with?('@') ? a[0][1..-1] : a[0]) : nil
  end

  def sequence(xs, state)
    xs.each do |x|
      next unless x.is_a?(Array)
      state = statement(x, state)
    end
    state
  end

  # The state after X, nil when nothing runs there.
  def statement(x, state)
    h = bh(x)
    case h
    when 'loc'
      @loc = [x[1].to_s, x[2]] if x.length >= 3
    when 'block'
      return sequence(x.drop(1), state)
    when 'label'
      return label(bname(x[1]), state)
    when 'case', 'default'
      top = @switches.last
      return nil if top.nil?
      top[1] = true if h == 'default'
      return top[0] ? join(state, top[0].dup) : state
    end
    return nil if state.nil? && !%w[if loop switch].include?(h)
    case h
    when 'if' then return branch(x, state)
    when 'loop' then return loop_form(x, state)
    when 'switch'
      @certain = false if @certain
      @switches << [state, false]
      @breaks << []
      last = sequence(x[2].drop(1), nil)
      default = @switches.pop[1]
      return join_all(@breaks.pop + [last, default ? nil : state])
    when 'break'
      @breaks.last << state if @breaks.last
      return nil
    when 'continue'
      @continues.last << state if @continues.last
      return nil
    when 'goto'
      (@jumps[bname(x[1])] ||= []) << state
      return nil
    when 'return'
      if @flowing
        v = x[1] && pointer(x[1], state)
        v ? state['ret'] = v : state.delete('ret')
      end
      @returns << state
      return nil
    when 'unreachable', 'trap'
      return nil
    when 'let'
      return let(x, state)
    when 'set'
      @regs.delete(x[1])
      @conds.delete(x[1])
    when 'eval'
      bh(x[1]) == 'call' ? call(x[1], nil, state) : write_unknown(x, state)
    when 'store'
      store(x, state)
    when 'decl', 'scope-end'
      a = address(x[1])
      forget(a[0], nil, 0, state) if a
      if a && @pointed[a[0]]
        h == 'decl' ? state.delete('!&' + a[0]) : state['!&' + a[0]] = HeapUse::FREED
      end
      if a && @points
        h == 'decl' ? state['+' + a[0]] = HeapUse::USED : state.delete('+' + a[0])
      end
    when 'copy', 'move'
      copy(x, state)
    when 'drop-live', 'drop-state', 'block-end'
      # (the destructor of a local or a temporary has run, at the end of its life, or a compound literal's block ends)
      name = bname(x[1])
      h == 'drop-live' ? state.delete('!&' + name) : state['!&' + name] = HeapUse::FREED if @pointed[name]
    else
      write_unknown(x, state) unless QUIET.key?(h)
    end
    state
  end

  # A form that this walk does not know, or does not follow: every place it names may be written.
  def write_unknown(x, state)
    forget_named(x, state)
    forget_reachable(state)
  end

  def forget_named(x, state)
    return x.each { |y| forget_named(y, state) } if x.is_a?(Array)
    a = address(x)
    forget(a[0], nil, 0, state) if a
  end

  # Nothing is known, and any local may be alive.
  def unknown_state
    state = { '+*' => HeapUse::USED }
    renew(state)
    state
  end

  def label(name, state)
    seen = @jumps[name] || []
    return unknown_state unless seen.length == (@label_gotos[name] || 0)
    join_all([state] + seen)
  end

  def branch(x, state)
    a = b = state
    if state
      a = assume(x[1], true, state.dup)
      b = assume(x[1], false, state.dup)
    end
    # (an arm that leaves the loop is no way to another round)
    a = guarded(b.nil? || (x[3] && leaves?(x[3]))) { sequence(x[2].drop(1), a) }
    b = guarded(a.nil? && leaves?(x[2])) { sequence(x[3].drop(1), b) } if x[3]
    base_pointer(x, a, b) if a || b
    join(a, b)
  end

  # `p ? p + OFFSET : null` in a register, as a pointer to a base class is made (`(set R ...)` in both arms): it is taken for p + OFFSET, which
  # is null where p is. A and B are the states after the arms.
  def base_pointer(x, a, b)
    one = x[2].last
    two = x[3]&.last
    return unless bh(one) == 'set' && bh(two) == 'set' && x[3].length == 2 && one[1] == two[1] && bh(two[2]) == 'null' && @set[one[1]] == 2
    v = a ? pointer(one[2], a) : HeapUse::NULL_VALUE
    b['!' + v[0]] = a['!' + v[0]] if a && b && v && a['!' + v[0]] && v[0].start_with?('&')
    v ? @regs[one[1]] = v : @regs.delete(one[1])
  end

  # Whether the block X ends with a way out of the loop that it is in, for first_round.
  def leaves?(x)
    last = x.length - 1
    last -= 1 while last > 0 && (!x[last].is_a?(Array) || QUIET.key?(bh(x[last])) || bh(x[last]) == 'scope-end')
    return false if last < 1
    return leaves?(x[last]) if bh(x[last]) == 'block'
    %w[break return unreachable trap].include?(bh(x[last]))
  end

  # What a test tells of the pointer it tests, nil where the test cannot go that way.
  def assume(cond, holds, state)
    known = cond.is_a?(String) ? @ints[cond] : nil
    return (known != 0) == holds ? state : nil if known
    c = cond.is_a?(String) ? @conds[cond] : nil
    return state unless c
    v = c[0]
    some = c[1] == holds
    return some ? nil : state if null?(v)
    return some ? state : nil if v[0].start_with?('&')
    return state unless v[1] == 0
    fact = state['!' + v[0]]
    if some
      return nil if fact && fact[0] == 'null'
      state['!' + v[0]] = HeapUse::FREED if fact
    else
      state['!' + v[0]] = HeapUse::NULLED
    end
    state
  end

  def loop_form(x, state)
    return guarded(false) { loop_walk(x, state) } unless @certain.nil?
    first_round(x, state) if state && @round.nil? && !@flowing && state.any? { |k, v| k.start_with?('!') && v[0] != 'null' }
    loop_walk(x, state)
  end

  def loop_walk(x, state)
    first_rounds(x, state) if state && @round.nil? && !@flowing && state.any? { |k, _v| k.start_with?('=') }
    if state
      state = state.dup
      loop_writes(x, state)
      renew(state) # (the walk of the body finds what it writes)
    end
    @breaks << []
    @continues << []
    body = x.find { |p| bh(p) == 'body' }
    step = x.find { |p| bh(p) == 'step' }
    # The step follows each way through the body by itself, so that `if (c) s.erase(it);` before `++it` is seen.
    lasts = tails(body ? body.drop(1) : [], state)
    lasts = @continues.pop.compact + lasts
    lasts = [nil] if lasts.empty?
    lasts.each { |last| sequence(step.drop(1), last && last.dup) } if step
    join_all(@breaks.pop)
  end

  # The first rounds of the loop X, one by one, from the state before it: `for (int i = 0; i < 2; i++)` with a delete in the first
  # and a use in the second. A round counts only when it is known to run whole (each test on the way that could leave the loop is
  # decided, and no jump is taken), so what is reported does happen where the loop is reached. The walk of the loop goes on after this
  # as if nothing had been done, but for the errors.
  def first_rounds(x, state)
    body = x.find { |p| bh(p) == 'body' }
    step = x.find { |p| bh(p) == 'step' }
    return unless body
    kept = [@returns, @jumps, @breaks, @continues, @loc, @regs, @conds, @ints]
    good = @errors
    good_scope = @scope_errors
    state = state.dup
    MAX_ROUNDS.times do |i|
      @round = i
      @errors = good.dup
      @scope_errors = good_scope.dup
      @returns = []
      @jumps = {}
      @breaks = [[]]
      @continues = [[]]
      @regs = @regs.dup
      @conds = @conds.dup
      @ints = @ints.dup
      state = sequence(body.drop(1), state)
      state = sequence(step.drop(1), state) if state && step
      break unless state && @returns.empty? && @jumps.empty? && @breaks[0].empty? && @continues[0].empty?
      good = @errors
      good_scope = @scope_errors
    end
    @round = nil
    @errors = good
    @scope_errors = good_scope
    @returns, @jumps, @breaks, @continues, @loc, @regs, @conds, @ints = kept
  end

  # The first round of the loop X, where something was released before it: `for (int x : B(n).r())` reads the array of an object that is gone.
  # The walk of the loop itself does not know what its first round reads, as the later ones may read something else. An error counts only
  # where every round that comes to the line has it in the first one: not in an arm of a test that another round may take, nor after a
  # `continue` or a jump.
  def first_round(x, state)
    body = x.find { |p| bh(p) == 'body' }
    return unless body
    kept = [@returns, @jumps, @breaks, @continues, @loc, @regs, @conds, @ints]
    @round = 0
    @certain = true
    @returns = []
    @jumps = {}
    @breaks = [[]]
    @continues = [[]]
    @regs = @regs.dup
    @conds = @conds.dup
    @ints = @ints.dup
    sequence(body.drop(1), state.dup)
    @certain = nil
    @round = nil
    @returns, @jumps, @breaks, @continues, @loc, @regs, @conds, @ints = kept
  end

  # In first_round: what the block does, and whether an error in it counts. The block gives a state.
  def guarded(counts)
    return yield if @certain.nil?
    was = @certain
    @certain = false unless counts
    out = yield
    @certain = was && @jumps.empty? && @continues[0].empty?
    out
  end

  # The integer that E is, nil when it is not known (or not small).
  def int_value(e, state)
    return @ints[e] if e.is_a?(String)
    h = bh(e)
    return nil unless h && e.length >= 3
    if h == 'const' || h == 'load'
      return nil unless INT_TYPES.key?(e[1])
      return number(e[2]) if h == 'const'
      a = address(e[2])
      v = a && a[1] == 0 && !reachable?(a[0]) ? state['=' + a[0]] : nil
      return v && v[1] == e[1] ? v[0] : nil
    end
    return nil unless e.length == 4 && INT_TYPES.key?(e[1])
    a = int_value(e[2], state)
    b = a && int_value(e[3], state)
    return nil unless b
    v = case h
        when 'wadd' then a + b
        when 'wsub' then a - b
        when 'eq' then a == b ? 1 : 0
        when 'ne' then a == b ? 0 : 1
        when 'lt.s', 'lt.u' then a < b ? 1 : 0
        when 'le.s', 'le.u' then a <= b ? 1 : 0
        end
    v && v < INT_LIMIT && v > (INT_TYPES[e[1]] ? -1 : -INT_LIMIT) ? v : nil
  end

  # The states after XS, one for each branch of an `if` that ends it, and for each jump to a label there.
  def tails(xs, state)
    at = xs.length - 1
    at -= 1 while at >= 0 && (!xs[at].is_a?(Array) || QUIET.key?(bh(xs[at])) || bh(xs[at]) == 'scope-end')
    x = at >= 0 ? xs[at] : nil
    return [sequence(xs, state)].compact unless x && %w[if block label].include?(bh(x))
    if bh(x) == 'label' # (`continue` in a `for`)
      out = tails(xs[0, at], state)
      seen = @jumps[bname(x[1])] || []
      out = seen.length == (@label_gotos[bname(x[1])] || 0) ? out + seen.compact : [unknown_state]
    elsif bh(x) == 'block'
      out = tails(x.drop(1), sequence(xs[0, at], state))
    else
      state = sequence(xs[0, at], state)
      a = b = state
      if state
        a = assume(x[1], true, state.dup)
        b = assume(x[1], false, state.dup)
      end
      out = tails(x[2].drop(1), a)
      out += x[3] ? tails(x[3].drop(1), b) : [b].compact
    end
    out = [join_all(out)] if out.length > MAX_TAILS
    rest = xs.drop(at + 1)
    out.map { |s| sequence(rest, s.dup) }.compact
  end

  # Forget the locals that a loop may write: every one it names but as the place of a load.
  def loop_writes(x, state)
    if x.is_a?(Array)
      return if bh(x) == 'let' && bh(x[3]) == 'load' && address(x[3][2])
      return if bh(x) == 'let' && %w[bitcast offset].include?(bh(x[3])) && @addrs[x[1]]
      x.each { |y| loop_writes(y, state) }
    else
      forget_named(x, state)
    end
  end

  def let(x, state)
    reg = x[1]
    ty = x[2]
    e = x[3]
    @conds.delete(reg)
    @regs.delete(reg)
    known = @set[reg] ? nil : int_value(e, state)
    known ? @ints[reg] = known : @ints.delete(reg)
    case bh(e)
    when 'load'
      through = address(e[2]) ? nil : value(e[2])
      use(through, state) if through
      kept_use(e[2], state)
      element_use(e[2], state) if @points
      payload_use(e[2], state) if e[2].is_a?(String) && !@optional_slots.empty?
      if bh(unconst(ty)) == 'ptr'
        @regs[reg] = read(place(e[2]), reg, state, title(e[2]))
      elsif @keyed && address(e[2])
        @regs[reg] = read(place(e[2]), reg, state)
      end
    when 'offset', 'bitcast'
      unless @addrs[reg]
        v = value(e)
        @regs[reg] = v if v
      end
    when 'index'
      v = value(e[1])
      @regs[reg] = [v[0], nil] if v && !null?(v)
    when 'ne', 'eq'
      test(reg, bh(e) == 'ne', e[2], e[3])
    when 'call'
      call(e, reg, state)
    when 'const', 'null'
      v = @keyed && bh(e) == 'const' ? ['#' + e[2].to_s, 0] : value(e)
      @regs[reg] = v if v
    else
      write_unknown(e, state) unless PURE.key?(bh(e)) || !e.is_a?(Array)
    end
    if @set[reg]
      @regs.delete(reg)
      @conds.delete(reg)
    end
    state
  end

  def test(reg, ne, a, b)
    zero = lambda { |y| bh(y) == 'null' || (bh(y) == 'const' && y[2] == '0') }
    a, b = b, a if zero.call(a)
    return unless zero.call(b) && a.is_a?(String)
    if @conds[a]
      @conds[reg] = [@conds[a][0], ne ? @conds[a][1] : !@conds[a][1]]
    elsif bh(b) == 'null' && @regs[a]
      @conds[reg] = [@regs[a], ne]
    end
  end

  def store(x, state)
    a = address(x[2])
    ptr = bh(unconst(x[1])) == 'ptr'
    use(value(x[2]), state) unless a
    kept_use(x[2], state)
    element_use(x[2], state) if @points
    payload_use(x[2], state) if x[2].is_a?(String) && !@optional_slots.empty?
    v = ptr ? pointer(x[3], state) : nil
    to = a || place(x[2])
    size = ptr ? 8 : SIZES[x[1].is_a?(String) ? x[1] : '']
    size ||= 16 unless @flowing
    to ? written(to[0], to[1], size, state) : forget_reachable(state)
    if a && a[1] == 0 && !reachable?(a[0]) && INT_TYPES.key?(x[1])
      known = int_value(x[3], state)
      state['=' + a[0]] = [known, x[1]] if known
    end
    if @keyed && a && !ptr
      v = bh(x[3]) == 'const' ? ['#' + x[3][2].to_s, 0] : value(x[3])
      keep(a, v, state) if v && a[1]
    end
    at = place(x[2])
    keep_flag(at, HeapUse::NULL_VALUE, state) if at && x[1] == 'bool' && bh(x[3]) == 'const' && x[3][2] == '0'
    return unless ptr
    @shared.delete(v[0]) if v && (at.nil? || reachable?(at[0]))
    return unless at && v
    keep(at, v, state)
    @names[v[0]] ||= a[0] if a && !a[0].start_with?('tmp', '@') && !v[0].start_with?('&')
  end

  def copy(x, state)
    dest = x[2]
    from = x[3]
    return write_unknown(x, state) unless bh(x) == 'copy'
    d = address(dest)
    s = address(from)
    use(value(dest), state) unless d
    use(value(from), state) unless s
    size = number(x[1])
    d ||= place(dest)
    s ||= place(from)
    held = []
    if d && s && d[1] && s[1] && size
      # (the pointers that the caller's object held, though nothing has read them here)
      (0...size / 8).each { |i| read([s[0], s[1] + 8 * i], fresh[0], state) } if @flowing && size <= 64 && entry(s, state)
      (@offs[s[0]] || []).each do |o|
        v = kept([s[0], o], state)
        held << [d[1] + o - s[1], v] if v && o >= s[1] && o + 8 <= s[1] + size
      end
    end
    flags = held_flags(place(dest), place(from), size, state)
    d ? written(d[0], d[1], size, state) : forget_reachable(state)
    held.each { |o, v| keep([d[0], o], v, state) }
    flags.each { |to, v| keep_flag(to, v, state) }
  end

  # What is known of the bool at the place AT, as of a pointer: HeapUse::NULL_VALUE where it is false, else a number that a test may
  # tell something of.
  def kept_flag(at, state)
    v = state['~' + at[0] + ':' + at[1].to_s]
    v.nil? || (v[2] && v[2] != epoch(at[0], state)) ? nil : v
  end

  def keep_flag(at, v, state)
    list = (@flags[at[0]] ||= [])
    list << at[1] unless list.include?(at[1])
    state['~' + at[0] + ':' + at[1].to_s] = [v[0], v[1], reachable?(at[0]) ? epoch(at[0], state) : nil]
  end

  # The flags in the SIZE bytes at FROM as a copy of them to the place TO has them: [[PLACE, VALUE]...].
  def held_flags(to, from, size, state)
    out = []
    return out unless to && from && to[1] && from[1] && size && @flags[from[0]]
    @flags[from[0]].each do |o|
      v = kept_flag([from[0], o], state)
      out << [[to[0], to[1] + o - from[1]], v] if v && o >= from[1] && o < from[1] + size
    end
    out
  end

  # What a function does with a std::optional, [KIND, the offset of its flag, the type of its value], nil for one that is no member or
  # keeps what it is given: 'use' (* and ->), 'get' (value(), which throws when there is none), 'test' (has_value, bool), 'none' (== nullopt), 'some' (!= nullopt), 'empty' (the constructors with no
  # value, reset), 'clear' (= nullopt), 'copy', 'assign', 'value' (a constructor, assignment or emplace from anything else), or 'end'.
  def optional_member(name)
    @optionals[name] = optional_kind(name) unless @optionals.key?(name)
    @optionals[name]
  end

  OPTIONAL_MEMBERS = [%w[EdeEv use], %w[EptEv use], %w[E5valueEv get], %w[EcvbEv test], %w[E9has_valueEv test], %w[EC1Ev empty], %w[EC1ESt9nullopt_t empty],
                      %w[E5resetEv empty], %w[EaSESt9nullopt_t clear], %w[ED1Ev end], %w[ED2Ev end]].freeze

  def optional_kind(name)
    if name.start_with?('_ZSteqI', '_ZStneI') && name.end_with?('EbRKSt8optionalIT_ESt9nullopt_t')
      # (a type with substitutions is spelled in another way there)
      type = name[7...-('EbRKSt8optionalIT_ESt9nullopt_t'.length)]
      return @owner.engaged.key?(type) && !type.match?(/S[0-9A-Z]*_/) ? [name.start_with?('_ZSteqI') ? 'none' : 'some', @owner.engaged[type]] : nil
    end
    at = name.index('St8optionalI')
    return nil unless at && %w[_ZN _ZNK _ZNR _ZNO _ZNKR _ZNKO].include?(name[0, at])
    rest = name[(at + 12)..-1]
    OPTIONAL_MEMBERS.each do |suffix, kind|
      return optional_type(rest[0...-suffix.length], kind) if rest.end_with?(suffix)
    end
    # The parameter is the optional's own type, spelled as a substitution.
    [%w[EC1ERK copy], %w[EC1EO copy], %w[EaSERK assign], %w[EaSEO assign]].each do |part, kind|
      cut = rest.rindex(part)
      return optional_type(rest[0, cut], kind) if cut && rest[(cut + part.length)..-1].match?(/\AS[0-9A-Z]*_\z/)
    end
    %w[EC1I EaSI E7emplaceI].each do |part|
      cut = rest.index(part)
      while cut
        return [part == 'EC1I' || part == 'EaSI' ? 'value' : 'emplace', @owner.engaged[rest[0, cut]], rest[0, cut]] if @owner.engaged.key?(rest[0, cut])
        cut = rest.index(part, cut + 1)
      end
    end
    nil
  end

  def optional_type(type, kind)
    @owner.engaged.key?(type) ? [kind, @owner.engaged[type], type] : nil
  end

  def optional_call(op, args, reg, state)
    kind = op[0]
    at = place(args[0])
    flag = at && [at[0], at[1] + op[1]]
    v = flag && kept_flag(flag, state)
    case kind
    when 'use'
      report_empty(args[0], at) if v && (null?(v) || (state['!' + v[0]] || [])[0] == 'null')
    when 'get'
      # (of an empty one it throws: nothing after it is reached)
      state.delete('~' + flag[0] + ':' + flag[1].to_s) if v && null?(v)
    when 'test', 'none', 'some'
      return unless reg && flag
      if v.nil?
        v = fresh
        keep_flag(flag, v, state)
      end
      @conds[reg] = [v, kind != 'none']
    else
      from = %w[copy assign].include?(kind) ? place(args[1]) : nil
      v = from && kept_flag([from[0], from[1] + op[1]], state)
      end_payload(op, at, state) if at && %w[empty clear end emplace].include?(kind) && !(flag && (w = kept_flag(flag, state)) && null?(w))
      # (the value's own constructor, assignment or destructor may run)
      forget_reachable(state)
      forget(at[0], at[1], op[1] + 1, state) if at
      keep_flag(flag, v, state) if flag && v
      keep_flag(flag, HeapUse::NULL_VALUE, state) if flag && %w[empty clear].include?(kind)
    end
    @regs[reg] = value(args[0]) if reg && %w[use get assign clear value emplace].include?(kind) && !@addrs[reg] && value(args[0])
  end

  # The destructor of the value of the optional at the place AT runs. What is known of the pointers in it was read there, so there is a
  # value.
  def end_payload(op, at, state)
    return unless (@offs[at[0]] || []).any? { |o| o >= at[1] && o < at[1] + op[1] && kept([at[0], o], state) }
    type = op[2]
    type = type[1...-1] if type.start_with?('N') && type.end_with?('E')
    destructor = '_ZN' + type + 'D1Ev'
    @regs['%payload'] = [at[0].start_with?('*') ? at[0][1..-1] : '&' + at[0], at[1]]
    if vector_kind(destructor) == 'end'
      v = kept(at, state)
      state['!' + v[0]] = HeapUse::FREED if v && !null?(v)
    else
      call(['call', 'void', IRSym.new(SIGIL_AMP, destructor), '%payload'], nil, state)
    end
    @regs.delete('%payload')
  end

  # A read or a write through X, the address of the value of a local optional that is empty by now.
  def payload_use(x, state)
    a = address(x) || place(x)
    flag = a && @optional_slots[a[0]]
    return unless flag && a[1] && a[1] < flag
    v = kept_flag([a[0], flag], state)
    report_empty(x, a) if v && null?(v)
  end

  def report_empty(x, at)
    return if @certain == false
    name = title(x)
    if name.nil? && at[0].start_with?('*')
      param = @form[3].find { |p| bh(p) == 'param' && p[1] == at[0][1..-1] }
      name = @names[at[0][1..-1]] || (param && param[2].to_s)
    end
    name ||= 'a std::optional'
    msg = "#{@name}: empty-optional: #{name}"
    msg += " at #{@loc[0]}:#{@loc[1]}" if @loc
    @errors << msg unless @errors.include?(msg)
  end

  # A read or a write through X, a pointer that comes from an element of a local vector: an error where each local that the vector was
  # ever given the address of has ended.
  def element_use(x, state, names = @points.named(x))
    return if @certain == false || names.nil? || state['+*'] || names.any? { |n| state['+' + n] }
    msg = "#{@name}: use-after-scope: #{names[0]}"
    msg += " at #{@loc[0]}:#{@loc[1]}" if @loc
    @errors << msg unless @errors.include?(msg)
  end

  # What a call does with the elements of local vectors.
  def element_call(callee, args, state)
    args.each { |a| bh(a) == 'byval' ? element_use(nil, state, @points.held(a[2])) : element_use(a, state) } if @points.reader?(callee)
    return unless callee.start_with?('_ZNSt6vectorI') && callee.end_with?('E5clearEv', 'ED1Ev')
    name = @points.vector(args[0])
    return unless name && @points.kept?(name)
    (@owned_in[name] || []).each { |n| state['!' + n] = HeapUse::FREED }
  end

  def call(e, reg, state)
    callee = e[2].is_a?(IRSym) && e[2].sig == '&' ? e[2].name : nil
    ret = bh(unconst(e[1])) == 'ptr'
    args = e.drop(3)
    element_call(callee, args, state) if callee && @points
    if callee && HeapUse::FREES.key?(callee)
      free(value(args[0]), state)
      return
    end
    if moves?(e[2]) && args.length == 1
      v = value(args[0])
      @regs[reg] = v if reg && v
      return
    end
    op = callee && vector_kind(callee)
    return vector_call(op, args, reg, state, callee.start_with?('_ZNK') || callee.match?(/\A_ZNSt6vectorI(P|[a-z]S)/)) if op
    op = callee && map_member(callee)
    return map_call(op, args, reg, state, callee.include?('EixEO')) if op && op != 'other'
    op = callee && optional_member(callee)
    return optional_call(op, args, reg, state) if op
    op = callee && node_member(callee)
    return node_call(op, args, reg, state) if op
    op = callee && owner_member(callee)
    return owner_call(op, args, reg, state, %w[end reset assign].include?(op) && @owner.ask('d', callee)) if op
    args.each { |a| @shared.delete(value(a)[0]) if value(a) } unless @shared.empty?
    @regs[reg] = [new_number(reg), 0] if reg && ret
    if callee && NEWS.key?(callee) && !@owner.ask('f', callee)
      @fresh[@regs[reg][0]] = true if reg && ret && !@set[reg]
      return
    end
    if callee && callee.start_with?('_ZNK') # (a const member function reads its object)
      this = value(args[bh(args[0]) == 'sret' ? 1 : 0])
      use(this, state) if this && this[0].start_with?('&')
      kept_use(args[bh(args[0]) == 'sret' ? 1 : 0], state)
    end
    known = callee && @owner.ask('s', callee)
    if known
      args.each_with_index do |a, i|
        next unless known[i]
        payload_use(a, state) if a.is_a?(String) && !@optional_slots.empty?
        kept_use(a, state)
        next if address(a)
        known[i] == 'freed' ? free(value(a), state) : use(value(a), state)
      end
    end
    # (what makes an object that is followed by its members is known better below)
    flow = callee && !maker?(callee) && args.none? { |a| bh(a) == 'sret' && node_iterator?(a[1]) } ? @owner.ask('w', callee) : nil
    return if flow && flow_call(flow, args, ret ? reg : nil, state)
    args.each do |a|
      next unless bh(a) == 'sret'
      p = address(a[2])
      forget(p[0], nil, 0, state) if p
    end
    forget_reachable(state)
    args.each { |a| keep(place(a[2]), fresh, state) if bh(a) == 'sret' && node_iterator?(a[1]) && place(a[2]) }
    made = callee && maker?(callee) ? args[0] : nil
    made = made[2] if bh(made) == 'sret'
    return unless made && place(made)
    @epochs += 1
    keep(place(made), ['%new' + @epochs.to_s, 0], state)
    # The only owner, while the shared_ptr is named by nothing but its own members and no call is given the object.
    @shared['%new' + @epochs.to_s] = true if callee.start_with?('_ZSt11make_sharedI') && address(made) && !reachable?(address(made)[0])
  end

  NEWS = %w[_Znwm _Znam _ZnwmSt11align_val_t _ZnamSt11align_val_t].to_h { |n| [n, true] }.freeze

  # A call of a function whose flow is known. False, and nothing done, where two of the arguments that it needs apart may point to the
  # same memory.
  def flow_call(flow, args, reg, state)
    return false unless args.length == flow[:count]
    bases = args.map { |a| pointer(%w[sret byval].include?(bh(a)) ? a[2] : a, state) }
    writes = flow[:writes].reject { |w| bh(args[w[0]]) == 'byval' } # (the callee's own copy)
    into = writes.map { |w| w[0] }.uniq
    return false if into.any? { |i| (into + flow[:read]).any? { |j| i != j && !apart?(bases[i], bases[j]) } }
    uses = flow[:uses].map { |p| at_path(p, bases, args, state) }
    frees = flow[:frees].map { |p| at_path(p, bases, args, state) }
    stores = flow[:stores].map { |i, o, from| [i, o, from_source(from, bases, args, state)] }
    ret = from_source(flow[:ret], bases, args, state)
    uses.each { |v| use(v, state) }
    # The pointers may be null, and a null one may be released twice: only one from operator new is known not to be.
    frees.each { |v| free(v, state) if v && (@fresh[v[0]] || !state['!' + v[0]]) }
    forget_reachable(state) unless flow[:exact]
    writes.each do |i, o, width|
      b = bases[i]
      next if b && null?(b)
      b ? written(pointee(b), b[1] && b[1] + o, width, state) : forget_reachable(state)
    end
    stores.each do |i, o, v|
      b = bases[i]
      next unless v && b && b[1] && !null?(b) && bh(args[i]) != 'byval'
      keep([pointee(b), b[1] + o], v, state)
      @moved[v[0]] = true # (if it is a vector's buffer)
    end
    @regs[reg] = ret if reg && ret
    true
  end

  # The value that the path P of a callee names here.
  def at_path(p, bases, args, state)
    v = bases[p[0]]
    return nil if p.length == 1 && bh(args[p[0]]) == 'byval' # (the callee's own copy)
    p.drop(1).each do |o|
      return nil if v.nil? || v[1].nil? || null?(v)
      a = args[p[0]]
      name = title(%w[sret byval].include?(bh(a)) ? a[2] : a)
      v = read([pointee(v), v[1] + o], fresh[0], state)
      @names[v[0]] ||= name if name && !v[0].start_with?('&')
    end
    v
  end

  def from_source(from, bases, args, state)
    return nil if from.nil?
    return HeapUse::NULL_VALUE if from[0] == 'null'
    if from[0] == 'new'
      v = fresh
      @fresh[v[0]] = true
      return v
    end
    if from[0] == 'gone' # (^: no local of this function)
      state['!&^' + from[1]] = HeapUse::FREED
      return ['&^' + from[1], 0]
    end
    v = at_path(from[1], bases, args, state)
    return v if v.nil? || null?(v)
    [v[0], v[1] && from[2] ? v[1] + from[2] : nil]
  end

  # What a member of std::vector does with its buffer: 'data' (a pointer to it, or to an element), 'swap', 'take' (the move
  # constructor), 'assign' (the move assignment), 'end', 'same' (the buffer stays), 'other' (it may have a new one). Nil for a function that
  # is no member.
  def vector_kind(name)
    return nil unless name.start_with?('_ZNSt6vectorI', '_ZNKSt6vectorI')
    return 'other' if name.start_with?('_ZNSt6vectorIbSaI', '_ZNKSt6vectorIbSaI')
    return 'data' if name.end_with?(*HeapPoints::ELEMENT)
    return 'same' if name.start_with?('_ZNK') || name.end_with?('E5clearEv', 'E8pop_backEv', 'E5beginEv', 'E3endEv')
    return 'end' if name.end_with?('ED1Ev')
    return 'swap' if name.include?('E4swapER')
    return 'take' if name.include?('EC1EOS') && name.end_with?('_')
    return 'assign' if name.include?('EaSEOS')
    'other'
  end

  def buffer(at, state)
    v = at && (kept(at, state) || entry(at, state))
    v.nil? || null?(v) ? fresh : v
  end

  # PLAIN: its elements have no destructor, or it is a const member.
  def vector_call(op, args, reg, state, plain)
    at = place(args[0])
    if op == 'data'
      v = buffer(at, state)
      keep(at, v, state) if at
      @names[v[0]] ||= title(args[0]) if title(args[0])
      @regs[reg] = [v[0], nil] if reg
      return
    end
    args.each do |a|
      # (an iterator that begin() gives)
      forget(place(a[2])[0], nil, 0, state) if bh(a) == 'sret' && place(a[2])
    end
    # (begin() puts the vector second, and emplace_back() gives a reference)
    at = place(args[1]) if bh(args[0]) == 'sret'
    @regs[reg] = [new_number(reg), 0] if reg
    if op == 'other'
      args.each { |a| @shared.delete(value(a)[0]) if value(a) } unless @shared.empty?
      forget_reachable(state)
      forget(at[0], nil, 0, state) if at
      return
    end
    if op == 'same' && args.length == 1
      @exact = false unless plain # (clear() ends the elements)
      return
    end
    v = buffer(at, state)
    from = %w[swap take assign].include?(op) && args.length == 2 ? place(args[1]) : nil
    w = from && buffer(from, state)
    if at && from && (plain || op != 'assign') # (no element is touched)
      [at, from].each { |p| written(p[0], p[1], 24, state) }
    else
      forget_reachable(state) unless plain && op == 'end' # (the destructors of the elements run)
    end
    return if at.nil?
    if op == 'end'
      state['!' + v[0]] = HeapUse::FREED if @moved[v[0]] || @entries[v[0]]
      forget(at[0], at[1], 8, state)
    elsif op != 'same'
      forget(at[0], at[1], 8, state)
      return unless w
      keep(at, w, state)
      @moved[w[0]] = true
      @moved[v[0]] = true if op == 'swap'
      keep(from, op == 'swap' ? v : fresh, state)
    end
  end

  # A member of a map or a set: 'at' (operator[] and at(), a reference to the element of a key), 'erase' of a key, 'other' (one that
  # gives the elements to no other container), nil for the rest.
  def map_member(name)
    return nil unless name.start_with?('_ZNSt3mapI', '_ZNSt13unordered_mapI', '_ZNKSt3mapI', '_ZNKSt13unordered_mapI')
    return nil if name.include?('E4swapE') || name.include?('E7extractE') || name.include?('E5mergeI') || name.include?('C1EOS') || name.include?('aSEOS')
    @node_members['map ' + name] = map_kind(name) unless @node_members.key?('map ' + name)
    @node_members['map ' + name]
  end

  def map_kind(name)
    return nil if node_member(name)
    return 'at' if name.include?('EEixER') || name.include?('EEixEO') || name.include?('EE2atER')
    return 'erase' if name.include?('EE5eraseER')
    'other'
  end

  def map_call(op, args, reg, state, moved)
    map = address(args[0])
    key = place(args[1])
    k = read(key, fresh[0], state)
    forget_reachable(state)
    keep(key, k, state) if key && !moved # (a key is not written)
    @regs[reg] = [new_number(reg), 0] if reg && op == 'at'
    return unless map && map[1] == 0 && args.length == 2 && k[1] == 0
    @keys[k[0]] ||= 8 * @keys.length
    element = [map[0] + '=', @keys[k[0]]]
    v = reachable?(map[0]) ? nil : kept(element, state)
    if op == 'erase'
      state['!' + v[0]] = HeapUse::FREED if v
      forget(element[0], element[1], 8, state)
    elsif reg
      v ||= [new_number(reg), 0]
      @names[v[0]] ||= title(args[0]) if title(args[0])
      @regs[reg] = v
      keep(element, v, state) unless reachable?(map[0])
    end
  end

  def fresh
    @epochs += 1
    ['%new' + @epochs.to_s, 0]
  end

  def node_iterator?(ty)
    ty = unconst(ty)
    return false unless bh(ty) == 'struct' && ty[1].is_a?(IRStr)
    name = ty[1].to_s
    NODE_ITERATORS.any? { |n| name.start_with?('_Z' + n) }
  end

  # What a function does with a node iterator, nil for one that is no member of theirs: 'use' (* and ->), 'step' (++it, --it),
  # 'post' (it++), 'copy' (a constructor from another iterator), 'compare', or 'erase', a container's erase of one iterator.
  def node_member(name)
    @node_members[name] = node_kind(name) unless @node_members.key?(name)
    @node_members[name]
  end

  def node_kind(name)
    return nil unless name.start_with?('_ZN', '_ZSt')
    return 'erase' if name.include?('5erase') && node_erase?(name)
    return 'compare' if name.start_with?('_ZNSt8__detaileqERKNS_19_Node_iterator_baseI', '_ZNSt8__detailneERKNS_19_Node_iterator_baseI')
    return 'compare' if NODE_ITERATORS.any? { |n| name.start_with?('_ZSteqRK' + n, '_ZStneRK' + n) }
    member = NODE_ITERATORS.any? do |n|
      n = n[1..-1] if n.start_with?('N')
      name.start_with?('_ZN' + n, '_ZNK' + n)
    end
    return nil unless member
    return 'use' if name.end_with?('EdeEv', 'EptEv')
    return 'step' if name.end_with?('EppEv', 'EmmEv')
    return 'post' if name.end_with?('EppEi', 'EmmEi')
    return 'copy' if name.include?('EC1ERK') || name.include?('EC1EOS')
    nil
  end

  # erase(it), not a range's or a key's: the name ends with one parameter, a node iterator.
  def node_erase?(name)
    return false unless NODE_CONTAINERS.any? { |c| name.start_with?(c) }
    at = nil
    from = 0
    while (from = name.index('5erase', from))
      at = from
      from += 6
    end
    rest = name[(at + 6)..-1]
    rest = rest[7..-1] if rest.start_with?('B5cxx11')
    rest.start_with?('E') && NODE_ITERATORS.any? { |n| rest[1..-1].start_with?(n) }
  end

  def node_call(op, args, reg, state)
    return if op == 'compare'
    result = args.find { |a| bh(a) == 'sret' }
    args = args.reject { |a| bh(a) == 'sret' }
    if op == 'erase'
      forget_reachable(state) # (the element's destructor runs)
      # The one iterator, last (the range's has two).
      if args.length == 2 && bh(args[1]) == 'byval' && node_iterator?(args[1][1])
        at = place(args[1][2])
        v = at && kept(at, state)
        free(v, state) if v
      end
    else
      from = op == 'copy' ? args[1] : args[0]
      at = place(from)
      v = read(at, fresh[0], state, title(from))
      name = title(from)
      @names[v[0]] = name if name && (@names[v[0]].nil? || @names[v[0]].start_with?('tmp'))
      if op == 'copy'
        to = place(args[0])
        forget_reachable(state) if to.nil? || reachable?(to[0])
        keep(to, v, state) if to
        return
      end
      use(v, state)
      # (the address of the element, or of what is in it)
      @regs[reg] = [v[0], nil] if op == 'use' && reg
      if op != 'use'
        forget_reachable(state) if at.nil? || reachable?(at[0])
        keep(at, fresh, state) if at
      end
    end
    to = result && place(result[2])
    return unless to
    forget_reachable(state) if reachable?(to[0])
    keep(to, op == 'post' ? v : fresh, state)
  end

  # Which member of std::unique_ptr<T> with the default deleter, or of std::shared_ptr<T>, a function is, nil for any other function.
  def owner_member(name)
    return nil unless name.start_with?('_ZNSt10unique_ptrI', '_ZNKSt10unique_ptrI', '_ZNSt10shared_ptrI', '_ZNSt12__shared_ptrI', '_ZNKSt12__shared_ptrI',
                                       '_ZNKSt19__shared_ptr_accessI')
    @members[name] = member_kind(name) unless @members.key?(name)
    @members[name]
  end

  def member_kind(name)
    unless name.include?('St10unique_ptrI')
      # (a copy of the shared_ptr names it in a call that is none of these, which makes it escape)
      return 'get' if name.end_with?('E3getEv', 'EptEv', 'EdeEv')
      return 'bool' if name.end_with?('EcvbEv')
      return 'shared end' if name.end_with?('ED1Ev', 'ED2Ev', 'E5resetEv')
      return nil
    end
    at = name.index('St14default_deleteI')
    rest = name[(name.index('St10unique_ptrI') + 15)..-1]
    # (S_I: a unique_ptr of something whose template arguments are a unique_ptr's own)
    return nil if at.nil? || name.index('St14default_deleteI', at + 1)
    return nil if rest.include?('10unique_ptrI') || rest.start_with?('S_I')
    return 'get' if name.end_with?('E3getEv', 'EptEv', 'EdeEv')
    return 'bool' if name.end_with?('EcvbEv')
    return 'end' if name.end_with?('ED1Ev', 'ED2Ev')
    return 'release' if name.end_with?('E7releaseEv')
    return 'reset' if name.include?('E5resetEP')
    return 'take' if name.include?('EC1EOS') || name.include?('EC2EOS')
    return 'assign' if name.include?('EaSEOS')
    return 'own' if name.include?('EC1I') && name.include?('vEEP')
    return 'empty' if name.include?('EC1I') && name.end_with?('vEEv')
    nil
  end

  # PLAIN: the deleter only frees (HeapUse#plain_deleter?).
  def owner_call(op, args, reg, state, plain = false)
    at = place(args[0])
    name = title(args[0])
    case op
    when 'get', 'bool', 'release'
      v = read(at, reg || '%none', state, name)
      @names[v[0]] ||= name if name && v[0] != 'null'
      if @points && op == 'get' && (vector = @points.element(args[0]))
        @names[v[0]] ||= vector
        list = (@owned_in[vector] ||= [])
        list << v[0] unless list.include?(v[0])
      end
      if op == 'bool'
        @conds[reg] = [v, true] if reg
      elsif reg
        @regs[reg] = v
      end
      if op == 'release'
        forget_reachable(state) if at.nil? || reachable?(at[0])
        keep(at, HeapUse::NULL_VALUE, state) if at
      end
      return
    end
    held = at && (kept(at, state) || entry(at, state))
    if op == 'shared end'
      if held && @shared[held[0]]
        @names[held[0]] ||= name if name
        free(held, state)
      end
      forget_reachable(state)
      forget(at[0], at[1], 8, state) if at
      return
    end
    from = %w[take assign].include?(op) ? place(args[1]) : nil
    return forget_reachable(state) if from && at && from[0] == at[0] && from[1] == at[1]
    taken = nil
    if from
      @epochs += 1
      taken = read(from, '%new' + @epochs.to_s, state, title(args[1]))
    elsif op == 'reset' || op == 'own'
      taken = value(args[1])
    elsif op == 'empty'
      taken = HeapUse::NULL_VALUE
    end
    if held && %w[end reset assign].include?(op)
      @names[held[0]] ||= name if name
      free(held, state)
    end
    # The managed object's destructor runs, which may write what other names reach. A place that others reach may be written by this.
    # (Not where the object has no destructor and the unique_ptr is a local: then all that is written is the unique_ptr's own pointer.)
    forget_reachable(state) unless plain && at && owner_of(at[0]) == 'local' && !(from && owner_of(from[0]) != 'local')
    if at
      forget(at[0], at[1], 8, state)
      keep(at, taken, state) if taken && op != 'end'
    end
    if from
      keep(from, ['moved ' + (title(args[1]) || 'a unique_ptr'), 0], state)
    end
  end
end

# The command line goes through main, which returns the exit status: the script is then a closed world for bc2cpp
# (tests/bc2cpp/run_pathb_borrowck.sh), whose tail is the two statements at the end of this file.
def main(argv)
  args = argv.dup
  infer = false
  summaries = false
  emitted_only = false
  lenient_init = false
  heap_use = false
  assume_calls = false
  per_function = false # --per-function: what became of each function, on standard error (scripts/pathb-borrowck-census.sh)
  cache_dir = nil # --cache DIR: results of functions kept there (BorrowCache)
  keep_heap = false # --cache-heap: and the walks of HeapUse
  jobs = 1 # --jobs N: processes that check functions beside each other (BorrowWorkers)
  effect_files = []
  while args[0] && args[0].start_with?('--')
    option = args.shift
    if option == '--infer-loan-ends'
      infer = true
    elsif option == '--effects'
      raise BadIR, '--effects requires a file' unless args[0]
      effect_files << args.shift
    elsif option == '--infer-summaries'
      summaries = true
    elsif option == '--emitted-only'
      emitted_only = true
    elsif option == '--lenient-init'
      lenient_init = true
    elsif option == '--heap-use'
      heap_use = true
    elsif option == '--assume-calls'
      assume_calls = true
    elsif option == '--per-function'
      per_function = true
    elsif option == '--cache'
      raise BadIR, '--cache requires a directory' unless args[0]
      cache_dir = args.shift
    elsif option == '--cache-heap'
      keep_heap = true
    elsif option == '--jobs'
      raise BadIR, '--jobs requires a number' unless args[0] && args[0] =~ /\A[1-9][0-9]*\z/
      jobs = args.shift.to_i
    else
      raise BadIR, "unknown option #{option}"
    end
  end
  unless args.length == 1
    raise BadIR, 'usage: scripts/mrb.rb scripts/pathb-borrowck.rb [--infer-loan-ends] [--infer-summaries] [--emitted-only] [--lenient-init] [--heap-use] [--assume-calls] [--per-function] [--cache DIR] [--cache-heap] [--jobs N] [--effects FILE]... FILE.ir'
  end
  forms = read_module(args[0], emitted_only)
  raise BadIR, 'missing ir-module' unless bh(forms[0]) == 'ir-module'
  layout = forms[0].find { |part| bh(part) == 'layout' }
  expected_widths = {'pointer'=>'8', 'short'=>'2', 'int'=>'4', 'long'=>'8', 'long_long'=>'8', 'float'=>'4', 'double'=>'8'}
  if layout
    layout.drop(1).each do |part|
      if part.is_a?(Array) && expected_widths.key?(part[0]) && part[1] != expected_widths[part[0]]
        raise BorrowRefused, 'byte-range analysis currently requires LP64 layout'
      end
    end
  end
  # --effects FILE: trusted (call-effects ...) forms for functions the module
  # does not describe itself, such as runtime helpers (scripts/pathb-runtime.effects).
  own = {}
  forms.each { |f| own[f[1].to_s] = true if bh(f) == 'call-effects' && f[1].is_a?(IRStr) }
  module_own = own.dup
  extra = []
  templates = []
  effect_files.each do |path|
    text = File.read(path).split("\n").reject { |l| l.lstrip.start_with?(';') }.join("\n")
    parse_forms(text).each do |f|
      if bh(f) == 'system-effects'
        templates << system_effects_template(f, path)
        next
      end
      raise BadIR, "#{path}: only call-effects and system-effects forms are allowed" unless bh(f) == 'call-effects' && f[1].is_a?(IRStr)
      next if module_own[f[1].to_s]
      own[f[1].to_s] = true
      extra << f
    end
  end
  # (user-system): a function of a program header that is marked as a system header (#pragma GCC system_header, a -isystem
  # directory) is no library function: it loses (system), so it is checked and judged by its body, never trusted by name.
  forms.each_with_index do |f, i|
    next unless bh(f) == 'function' && f.any? { |x| x.is_a?(Array) && bh(x) == 'user-system' }
    forms[i] = f.reject { |x| x.is_a?(Array) && (bh(x) == 'system' || bh(x) == 'user-system') }.freeze
  end
  struct_fields = {}
  SYSTEM_FIELD_OFFSETS.clear
  SYSTEM_HELD_OFFSETS.clear
  CLOSURE_OPS.clear
  SYSTEM_CALLABLE.clear
  SYSTEM_LITERAL.clear
  SYSTEM_SAME.clear
  SYSTEM_KEPTLIST.clear
  SYSTEM_LFUNCTOR.clear
  forms.each do |f|
    if bh(f) == 'borrow-held' && f.length == 3 && bh(f[1]) == 'struct' && f[1][1].is_a?(IRStr) && f[2].is_a?(String)
      (SYSTEM_HELD_OFFSETS[f[1][1].to_s] ||= []) << f[2].to_i
    end
    next unless bh(f) == 'borrow-layout' && f.length >= 4 && bh(f[1]) == 'struct' && f[1][1].is_a?(IRStr)
    struct_fields[f[1][1].to_s] = f.drop(4).select { |x| bh(x) == 'field' && x.length >= 4 }.map { |x| x[3] }
    SYSTEM_FIELD_OFFSETS[f[1][1].to_s] = f.drop(4).select { |x| bh(x) == 'field' && x.length >= 4 && x[2].is_a?(String) }.map { |x| [x[2].to_i, x[3]] }
  end
  # The call operators of the closure types (`callable`): a first-party function whose first parameter points to a closure struct and
  # whose name continues the closure's own (`Ul...E_`) with `cl`.
  forms.each do |f|
    next unless bh(f) == 'function' && f[1].is_a?(IRStr) && f[3].is_a?(Array) && f[3].length >= 2 && !f.any? { |x| x.is_a?(Array) && bh(x) == 'system' }
    p0 = f[3][1]
    next unless bh(p0) == 'param' && p0.length >= 4
    t = unconst(p0[3])
    next unless bh(t) == 'ptr'
    st = unconst(t[1])
    next unless bh(st) == 'struct' && st[1].is_a?(IRStr)
    cname = st[1].to_s
    u = cname.rindex('Ul')
    next unless u && cname.end_with?('_') && f[1].to_s.include?(cname[u..-1] + 'cl')
    (CLOSURE_OPS[cname] ||= []) << f[1].to_s
  end
  system_effects_note_copiers(forms)
  template_index = system_effects_index(templates)
  forms.concat(const_view_calls!(forms, template_index, struct_fields, own))
  forms.each do |f|
    next unless bh(f) == 'function' && f[1].is_a?(IRStr) && !own[f[1].to_s] && f.any? { |x| x.is_a?(Array) && bh(x) == 'system' }
    form = system_effects_instance(template_index, f, struct_fields)
    next unless form
    own[f[1].to_s] = true
    extra << form
  end
  semantic_layouts = BorrowLayouts.new(forms, BadIR, BorrowRefused)
  semantic_layouts.lenient_init = lenient_init
  BORROW_RODATA.clear
  forms.each { |f| BORROW_RODATA[f[1].to_s] = true if bh(f) == 'data' && f[1].is_a?(IRStr) && bh(f[2]) == 'const' }
  semantic_layouts.marks!(forms)
  interior = {}
  forms.each do |f|
    next unless bh(f) == 'interior-mutable'
    raise BadIR, 'interior-mutable form' unless f.length >= 2 && bh(f[1]) == 'struct'
    raise BadIR, 'interior-mutable struct needs a semantic layout' unless semantic_layouts.lookup(f[1])
    ranges = f.drop(2).map do |b|
      raise BadIR, 'interior-mutable bytes' unless bh(b) == 'bytes' && b.length == 3 && b.drop(1).all? { |n| n.is_a?(String) && n =~ /\A[0-9]+\z/ }
      [b[1].to_i, b[2].to_i]
    end
    interior[semantic_layouts.key(f[1])] = ranges.empty? ? nil : ranges
  end
  semantic_layouts.interior = interior
  # A file summary this module cannot state (its layouts are absent, say) is dropped rather than refusing the module:
  # a call the module makes to it is then refused at the call. A malformed file is still an error. Of several file
  # summaries of one function, the first that the module can state is used (a constructor that initializes a struct
  # whose layout the module has, else one that takes external memory only).
  stated = {}
  extra = extra.select do |f|
    next false if stated[f[1].to_s]
    BorrowCallEffects.new([f], semantic_layouts, BadIR, BorrowRefused)
    stated[f[1].to_s] = true
  rescue BorrowRefused
    false
  end
  call_effects = BorrowCallEffects.new(forms + extra, semantic_layouts, BadIR, BorrowRefused)
  # A function of a system header (the (system) head: libstdc++, libc) with a declared contract (the module's or an
  # --effects file's) is trusted to keep it, as a callee without a body is: its body is not checked against it, and
  # with --emitted-only neither is what only its body reaches. libstdc++'s bodies store pointers to an object's own
  # buffer and walk external pointers, which the checker does not model, while their callers' contracts
  # (std::string's constructors, say) are what the program relies on. A system function without a declared contract
  # is inferred and checked as any other, and a first-party function never takes this path.
  trusted = {}
  forms.each do |f|
    next unless bh(f) == 'function' && f[1].is_a?(IRStr) && f.any? { |x| x.is_a?(Array) && bh(x) == 'system' }
    SYSTEM_FUNCTIONS[bname(f[1])] = true
    entry = call_effects.entries[bname(f[1])]
    trusted[bname(f[1])] = true if entry && entry[:declared]
  end
  # The program's own operator new and delete have the library's contracts, but may use its globals (count what they allocate).
  forms.each do |f|
    next unless bh(f) == 'function' && f[1].is_a?(IRStr) && f[1].to_s.match?(/\A_Z(n[wa]|d[la])/)
    entry = call_effects.entries[f[1].to_s]
    entry[:open] = true if entry && entry[:declared] && !trusted[f[1].to_s]
  end
  MayFree.build(forms, SYSTEM_FUNCTIONS)
  TakesBuffer.build(forms)
  ElementMoves.build
  PureReads.build(forms)
  functions = emitted_only ? emitted_functions(forms, trusted) : forms.select { |f| bh(f) == 'function' }
  functions = functions.reject { |f| f[1].is_a?(IRStr) && trusted.key?(bname(f[1])) }
  # Virtual calls whose class is known or closed (Devirtualizer) become calls of a symbol with a summary.
  VIRTUAL_CALLS.clear
  devirt = Devirtualizer.new(forms)
  functions = functions.map { |f| devirt.rewrite(f) }
  if functions.empty?
    raise BorrowRefused, 'no functions to analyze' unless assume_calls
    puts 'ok: no functions to check'
    return 0
  end
  functions = functions.map { |f| without_large_slots(f) } if assume_calls
  # (abi-type "N" SIZE ALIGN ...) gives the size of a by-value aggregate parameter.
  abi_sizes = {}
  forms.each do |f|
    next unless bh(f) == 'abi-type' && f.length >= 3 && f[1].is_a?(IRStr) && f[2].is_a?(String)
    abi_sizes[f[1].to_s] = f[2].to_i if f[2].bytes.all? { |c| c >= 48 && c <= 57 }
  end
  inference = nil
  if summaries
    cache = nil
    if cache_dir
      options = "1 #{infer} #{lenient_init} #{assume_calls} #{semantic_layouts.rust}"
      cache = BorrowCache.new(cache_dir, options, forms + extra, call_effects, lenient_init && !semantic_layouts.rust)
    end
    inference = SummaryInference.new(functions, semantic_layouts, call_effects, infer, abi_sizes, assume_calls, cache, jobs)
    call_effects = inference.effects
    inference.inferred.each { |form| puts 'inferred: ' + form_text(form) }
    signature_errors = inference.errors
  end
  # [[nfcxx::unchecked]] (the (unchecked) head): the function is not checked. Its callers still need a contract.
  # The skipped functions are named on standard error, so the opt-out stays visible.
  unchecked, functions = functions.partition { |f| f.any? { |x| x.is_a?(Array) && bh(x) == 'unchecked' } }
  unchecked.each { |f| $stderr.puts "unchecked: #{bname(f[1])} (not checked: [[nfcxx::unchecked]])" }
  # A refusal of one function does not hide a lifetime error in another: each function is checked on its own,
  # errors are reported first (exit 1), and a refusal with no error is exit 3.
  errors = signature_errors || []
  past_scope = []
  if heap_use
    heap = HeapUse.new(functions, HeapUse.engaged_flags(forms), forms, keep_heap ? cache : nil).run
    errors.concat(heap.errors)
    past_scope = heap.scope_errors if assume_calls # (the driver's view: without it the function is refused)
  end
  if per_function
    errors.each { |e| $stderr.puts "FNERROR\t#{e.split(': ', 2)[0]}\t#{e}" }
  end
  refusal = nil
  # --assume-calls: a statement that cannot be checked is opaque, and refuses no function. The summaries above are of functions
  # that are checked whole; a call of any other is one without a contract.
  semantic_layouts.assume_calls = assume_calls
  inference.check_all(functions) if inference
  if per_function && inference
    inference.reasons.each { |name, whys| whys.each { |why| $stderr.puts "FNNOSUMMARY\t#{name}\t#{why}" } }
    inference.unsummarized.each { |name, callee| $stderr.puts "FNNOSUMMARY\t#{name}\ta call of #{callee}, which has no contract" unless callee == name }
  end
  partly = []
  checked = 0
  skipped = [] # [NAME, REASON]
  functions.each do |f|
    # Refused for a call without a contract, as the search found: only the first refusal is reported.
    callee = refusal && inference && inference.unsummarized[bname(f[1])]
    if callee && !assume_calls && !call_effects.lookup(callee)
      $stderr.puts "FNREFUSED\t#{bname(f[1])}\tcalls require lifetime/effect contracts" if per_function
      next
    end
    if inference && inference.clean?(bname(f[1]))
      $stderr.puts "FNDONE\t#{bname(f[1])}" if per_function
      checked += 1
      next
    end
    # (what a template of the library does wrong is not the program's to fix; its use of it is checked where it is called)
    next if assume_calls && SYSTEM_FUNCTIONS.key?(bname(f[1]))
    begin
      if inference
        refused, found, assumed = inference.check(bname(f[1]))
        raise BorrowRefused, refused if refused
      else
        checker = LocalLifetime.new(f, infer, semantic_layouts, call_effects, abi_sizes)
        checker.gate = true
        checker.run
        raise BorrowRefused, 'a loan in a recursive value may be of another part of it' if checker.vague
        found = checker.errors
        assumed = checker.assumed
      end
      if per_function
        $stderr.puts "FNDONE\t#{bname(f[1])}"
        found.each { |e| $stderr.puts "FNERROR\t#{bname(f[1])}\t#{e}" }
        $stderr.puts "FNPARTLY\t#{bname(f[1])}\t#{assumed}" if assumed
      end
      errors.concat(found)
      partly << assumed if assumed
      checked += 1
    rescue BorrowRefused => e
      refusal ||= e.message
      $stderr.puts "FNREFUSED\t#{bname(f[1])}\t#{e.message}" if per_function
      skipped << [bname(f[1]), e.message]
    end
  end
  # A use of a dead local that the check of the loans did not find: it has no contract of some call on the way there.
  past_scope.each do |name, e|
    next if errors.any? { |x| x.start_with?(name + ': ') }
    $stderr.puts "FNERROR\t#{name}\t#{e}" if per_function
    errors << e
  end
  # One function that cannot be checked is named, and what holds for the others stands.
  if assume_calls && refusal && checked > 0
    refusal = nil
    $stderr.puts "partly checked: #{skipped.length} of #{functions.length} functions not at all, the first #{skipped[0][0]}: #{skipped[0][1]}"
  end
  $stderr.puts "partly checked: #{partly.length} of #{functions.length} functions, the first for #{partly[0]}" unless partly.empty?
  if !errors.empty?
    errors.each { |e| puts e }
    1
  elsif refusal
    $stderr.puts "refused: #{refusal}"
    3
  else
    puts 'ok: local lifetime checks passed (supported subset only)'
    0
  end
rescue BorrowRefused => e
  $stderr.puts "refused: #{e.message}"
  3
rescue BadIR => e
  $stderr.puts "error: #{e.message}"
  2
ensure
  BorrowWorkers.close_all
end

rc = main(ARGV)
exit(rc) if rc != 0
