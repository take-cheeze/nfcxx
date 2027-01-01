# Path B: emit C99 from the IR that tools/mrbbc's lowering writes (mrbbc_lower; docs/notes/mrbbc-pathb.md, "The C
# backend"), so any C compiler builds a lowered program: the host's cc, a cross gcc for 32-bit Arm (armhf Linux), or
# arm-none-eabi-gcc for a Cortex-M such as the Wio Terminal's ATSAMD51 (QBE has no 32-bit Arm target).
#
# Usage: scripts/mrb.rb scripts/pathb-c-emit.rb [--presym=HEADER] [--pack-call-names] [--stream] [FILE.ir | -]
# C on stdout (reads stdin for '-' or no argument). --presym: also define nfcx_presym_names, the table of HEADER
# (gen_presym.rb's) for a program built with -DNFCX_PRESYM_EXTERN, its names in the symbol blob not stored again.
# --pack-call-names (with mrbbc_lower --sym-ids): a send's name (its offset in the symbol blob) and its meta go in one
# constant, not an address of its own.
#
# Exit status:
#   0  the C was written
#   3  refused: the IR has a form, type or operand this emitter does not handle; the reason is on stderr
#   1  error: malformed IR text
#
# The emitter covers the subset of the Path B IR the mrbbc lowering produces (it is not a general Path B back end): data
# items that are char arrays, zeroed static globals (the inline-cache cells), static tables of data items' addresses, functions of scalar and pointer parameters, slots, and the statements let, set, store, eval,
# if/then/else, label, goto and return over the operations offset (by a constant or an integer register), load, call, const, and, or, eq, ne, lt.s, le.s, lt.u,
# le.u, wadd, wsub, wmul, wshl, cadd, csub, cmul, cdiv, crem and cshr, iconv of an unsigned char to a wider type, i2p of a word, bitcast between long and unsigned long and of a long to a double, and on doubles fadd, fsub, fmul, fdiv, cf2i (into a long), lt.f, le.f
# and i2f (from an integer). Anything else is refused, never guessed.
#
# The data model. The C keeps the IR's types: int is int, long is C long, long_long is long long, a pointer is void *.
# The IR's (layout ...) header says how big long and a pointer are, and the C checks that at compile time (a negative
# array size when they differ), so the LP64 IR of mrbbc_lower --pointer=8 does not build for an ILP32 target, where
# mrbbc_lower --pointer=4 makes long_long of the 64-bit value words. The (abi-type "MV" SIZE ...) form is checked against
# sizeof(MV) the same way: the runtime's MRBBC_VALUE must be the lowering's --value.
#
# Calls. The C includes the runtime's header (tests/mrbbc/runtime/mrbrt.h), which declares every runtime function the
# lowering calls: the compiler converts each argument and result to the prototype's type, so the ABI of a call is the
# runtime's own on every target. The functions the IR defines get prototypes from their IR signatures (a parameter of type
# pointer to MV is MV *, pointer to const MV is const MV *, any other pointer void *), which must agree with the header
# where it declares them too (mrbbc_user_call, mrbbc_user_yield): a disagreement is a compile error, not a silent ABI
# mismatch. A function the IR neither defines nor finds declared is an implicit declaration, an error in C99.
#
# Memory. Every load and store goes through memcpy (inline helpers that the compiler turns into one load or store), so
# the C never reads an object through a type it does not have: no strict-aliasing assumption, no -fno-strict-aliasing
# needed. Slots are unions of the byte array and the widest scalars (alignment 8). Wrapping arithmetic (wadd, wsub, wmul,
# wshl) is done in the unsigned type and converted back (implementation-defined, two's complement on every compiler the
# route uses; no signed overflow); the checked forms (cadd, csub, cmul) call abort() on overflow; cshr is an arithmetic
# shift written without shifting a negative number. Registers are locals declared at the top of their function and
# initialized, so a goto never skips an initialization and no read is of an indeterminate value; those never live at once
# share one (share).

class Refused < StandardError; end   # a form this emitter does not handle (exit status 3)
class BadIR < StandardError; end     # malformed IR text (exit status 1)

# ------------------------------------------------------------------ reading the IR text

# A double-quoted string: its bytes.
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

# A sigil and a quoted name: $"x" (slot), @"x" (data item), &"f" (function).
class IRSym
  attr_reader :sig, :name
  def initialize(sig, name)
    @sig = sig
    @name = name
  end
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

def octal?(c)
  c >= 48 && c <= 55
end

OPEN = "(".freeze
CLOSE = ")".freeze

def space?(c)
  c == 32 || c == 10 || c == 9 || c == 13
end

def tokenize(text)
  toks = []
  i = 0
  n = text.bytesize
  while i < n
    c = text.getbyte(i)
    if space?(c)
      i += 1
    elsif c == 40
      toks << OPEN
      i += 1
    elsif c == 41
      toks << CLOSE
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
        break if space?(d) || d == 40 || d == 41 || d == 34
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
    if t.equal?(OPEN)
      stack << []
    elsif t.equal?(CLOSE)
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

def text_of(x)
  if x.is_a?(Array)
    "(" + x.map { |y| text_of(y) }.join(" ") + ")"
  elsif x.is_a?(IRSym)
    x.sig + "\"" + x.name + "\""
  elsif x.is_a?(IRStr)
    "\"" + x.to_s + "\""
  else
    x.to_s
  end
end

# ------------------------------------------------------------------ types

# The scalar types: [C type, size, signed?, unsigned C type, helper suffix]. long's size comes from the layout header.
def scalars(long_bytes)
  {
    "bool" => ["_Bool", 1, false, "_Bool", "b"],
    "char" => ["char", 1, true, "unsigned char", "c"],
    "unsigned_char" => ["unsigned char", 1, false, "unsigned char", "uc"],
    "short" => ["short", 2, true, "unsigned short", "s"],
    "int" => ["int", 4, true, "unsigned int", "i"],
    "long" => ["long", long_bytes, true, "unsigned long", "l"],
    "long_long" => ["long long", 8, true, "unsigned long long", "ll"],
    "unsigned_long" => ["unsigned long", long_bytes, false, "unsigned long", "ul"],
    "double" => ["double", 8, true, "double", "d"]
  }
end

def ptr_type?(t)
  t.is_a?(Array) && t[0] == "ptr"
end

def struct_mv?(t)
  t.is_a?(Array) && t.length == 2 && t[0] == "struct" && t[1].is_a?(IRStr) && t[1].to_s == "MV"
end

# ------------------------------------------------------------------ the emitter

class CEmit
  attr_writer :stream_shims, :stream_modfn

  def initialize(presym = nil, pack_call_names = false)
    @presym = presym
    @pack_call_names = pack_call_names
    @out = []
    @long_bytes = nil
    @ptr_bytes = nil
    @sc = nil
    @data = {}        # name => C identifier of a data item
    @data_used = {}
    @fns = {}         # name => [ret type, params] of the functions the IR defines
    @accessors = {}   # name => the Thumb table entry of the methods that are one accessor call (note_accessor)
  end

  def ident?(s)
    return false if s.empty?
    i = 0
    while i < s.bytesize
      c = s.getbyte(i)
      ok = (c >= 97 && c <= 122) || (c >= 65 && c <= 90) || c == 95 || (i > 0 && c >= 48 && c <= 57)
      return false unless ok
      i += 1
    end
    true
  end

  # A C identifier for an IR name: letters, digits and _ kept, anything else as _xHH.
  def mangle(s)
    out = ""
    s.each_byte do |c|
      if (c >= 97 && c <= 122) || (c >= 65 && c <= 90) || (c >= 48 && c <= 57)
        out << c.chr
      else
        out << "_x" << (c < 16 ? "0" : "") << c.to_s(16)
      end
    end
    out
  end

  def scalar(t)
    raise Refused, "type #{text_of(t)}" unless t.is_a?(String) && @sc.key?(t)
    @sc[t]
  end

  # The C type of a register or a load of IR type t.
  def reg_ctype(t)
    return "void *" if ptr_type?(t)
    scalar(t)[0]
  end

  # The C type of a parameter or a result of IR type t.
  def param_ctype(t)
    if ptr_type?(t)
      return "MV *" if t.length == 2 && struct_mv?(t[1])
      return "const MV *" if t.length == 2 && t[1].is_a?(Array) && t[1][0] == "const" && struct_mv?(t[1][1])
      return "void *"
    end
    return "void" if t == "void"
    scalar(t)[0]
  end

  def int_lit(t, v)
    s = scalar(t)
    raise Refused, "constant #{v} of type #{t}" unless v.is_a?(String) && v.length > 0
    neg = v.getbyte(0) == 45
    mag = neg ? v[1, v.length - 1] : v
    raise Refused, "constant #{v} of type #{t}" unless numeral?(mag)
    n = v.to_i
    bits = s[1] * 8
    if t == "bool"
      raise Refused, "bool constant #{v}" unless n == 0 || n == 1
      return n.to_s
    end
    if s[2]
      lo = -(1 << (bits - 1))
      hi = (1 << (bits - 1)) - 1
    else
      lo = 0
      hi = (1 << bits) - 1
    end
    raise Refused, "constant #{v} does not fit #{t} (#{s[1]} bytes in this layout)" if n < lo || n > hi
    suffix = t == "long_long" ? "LL" : t == "long" ? "L" : ""
    # the most negative value has no literal: write it as (min + 1) - 1 (compared as text: mruby-bigint may not equate a
    # bignum with the same fixnum)
    return "(#{s[0]})(#{n + 1}#{suffix} - 1)" if s[2] && n.to_s == lo.to_s
    return "(#{s[0]})#{n}#{suffix}" if t != "int"
    n.to_s
  end

  # ------------------------------------------------------------ module

  def emit_module(forms)
    fns = module_head(forms) { nil }
    body = []
    fns.each { |f| body << emit_function(f) }
    module_data(forms, fns, body)
    @out.join("\n") + "\n"
  end

  # --stream: forms holds every top-level form but the functions, of which signatures has the header only. The data items
  # are all written (which are used is not known before the bodies), then each function as it is read (the block of
  # emit_stream).
  def stream_head(forms, signatures)
    fns = module_head(forms + signatures) { nil }
    @data.each_key { |name| @data_used[name] = true }
    module_data(forms, fns, [])
    @out.join("\n") + "\n"
  end

  # The checks and name tables of the module; returns its function forms.
  def module_head(forms)
    raise BadIR, "empty IR" if forms.empty?
    head = forms[0]
    raise BadIR, "the IR does not start with (ir-module ...)" unless head.is_a?(Array) && head[0] == "ir-module"
    layout = head.find { |x| x.is_a?(Array) && x[0] == "layout" }
    raise Refused, "the module has no (layout ...)" unless layout
    sizes = {}
    layout[1, layout.length - 1].each { |e| sizes[e[0]] = e[1].to_i }
    @long_bytes = sizes["long"]
    @ptr_bytes = sizes["pointer"]
    raise Refused, "layout #{text_of(layout)}: long and pointer are 4 or 8 bytes" unless [4, 8].include?(@long_bytes) && [4, 8].include?(@ptr_bytes)
    raise Refused, "layout #{text_of(layout)}: int is 4 bytes, long_long 8" unless sizes["int"] == 4 && sizes["long_long"] == 8
    @sc = scalars(@long_bytes)
    mv = nil
    producer = nil
    datas = []
    globals = []
    fns = []
    forms[1, forms.length - 1].each do |f|
      raise BadIR, "top-level atom #{text_of(f)}" unless f.is_a?(Array) && !f.empty?
      case f[0]
      when "producer" then producer = f[1].to_s
      when "abi-type"
        raise Refused, "abi-type #{text_of(f)}" unless f[1].is_a?(IRStr) && f[1].to_s == "MV" && f.length == 5
        mv = [f[2].to_i, f[3].to_i]
      when "data" then datas << f
      when "global" then globals << f
      when "function" then fns << f
      else
        raise Refused, "top-level form (#{f[0]} ...)"
      end
    end
    raise Refused, "producer #{producer.inspect} (this emitter handles the mrbbc lowering's IR)" unless producer && producer.start_with?("mruby-")
    raise Refused, "the module has no (abi-type \"MV\" ...)" unless mv

    fns.each do |f|
      name = f[1]
      raise BadIR, "function name #{text_of(name)}" unless name.is_a?(IRStr) && ident?(name.to_s)
      ret = f[2]
      params = f[3]
      raise BadIR, "function #{name}: (ret T) (params ...)" unless ret.is_a?(Array) && ret[0] == "ret" && params.is_a?(Array) && params[0] == "params"
      raise Refused, "a second definition of #{name}" if @fns.key?(name.to_s)
      @fns[name.to_s] = [ret[1], params[1, params.length - 1]]
      note_accessor(name.to_s, f)
    end
    datas.each do |d|
      name = d[1].to_s
      raise BadIR, "data name #{text_of(d[1])}" unless d[1].is_a?(IRStr)
      @data[name] = "d_" + mangle(name)
    end
    globals.each do |g|
      raise BadIR, "global name #{text_of(g[1])}" unless g[1].is_a?(IRStr)
      raise Refused, "a second definition of #{g[1]}" if @data.key?(g[1].to_s)
      @data[g[1].to_s] = record?(g) ? "(&g_#{mangle(g[1].to_s)})" : "g_" + mangle(g[1].to_s) + (address_table?(g) ? "" : ".b")
    end

    fns
  end

  # The data items, globals and prototypes, then body.
  def module_data(forms, fns, body)
    datas = forms.select { |f| f.is_a?(Array) && f[0] == "data" }
    globals = forms.select { |f| f.is_a?(Array) && f[0] == "global" }
    o = @out
    mv = forms.find { |f| f.is_a?(Array) && f[0] == "abi-type" }.values_at(2, 3).map(&:to_i)
    head = forms[0]
    o << "/* generated by scripts/pathb-c-emit.rb from the IR of #{c_comment(head[1].to_s)} */"
    o << "#include <stdlib.h>"
    o << "#include <string.h>"
    o << "#include \"mrbrt.h\""
    # the typed natives' C entry points (gen_typed_natives.rb --shims): the prototypes a call to one needs
    o << "#include \"nfcx_typed_shims.h\"" if @stream_shims || text_of(forms).include?("nfcx_shim_")
    # --module-natives' entry points, declared by the host
    o << "#include \"nfcx_modfn_shims.h\"" if @stream_modfn || text_of(forms).include?("nfcx_modfn_")
    o << ""
    o << "/* the IR's data model and value layout: a different target or MRBBC_VALUE is a compile error */"
    o << "typedef char mrbbc_c_long_bytes[sizeof(long) == #{@long_bytes} ? 1 : -1];"
    o << "typedef char mrbbc_c_pointer_bytes[sizeof(void *) == #{@ptr_bytes} ? 1 : -1];"
    o << "typedef char mrbbc_c_mv_bytes[sizeof(MV) == #{mv[0]} ? 1 : -1];"
    o << ""
    o << PRELUDE
    o << ""
    # the data items an address table that is used points to are used
    # (and those a used record points to, which may be records too: the IR has a record after the ones it points to)
    globals.reverse_each do |g|
      next unless @data_used[g[1].to_s] && (address_table?(g) || record?(g))
      g[6][1, g[6].length - 1].each { |it| @data_used[it[3].name] = true if it[0] == "addr" }
    end
    @tails = symblob_tails(datas)
    @aliases = []
    datas.each do |d|
      next unless @data_used[d[1].to_s]
      text = emit_data(d)
      o << text if text
    end
    o.concat(tail_aliases(@aliases))
    o.concat(presym_table) if @presym
    wrapper = @pack_call_names ? pack_call_names(body) : []
    globals.each { |g| o << emit_global(g) if @data_used[g[1].to_s] }
    o << ""
    fns.each { |f| o << prototype(f[1].to_s) + ";" }
    o << ""
    o.concat(wrapper)
    o.concat(body)
  end

  # nfcx_presym_names (mruby_compat's table, gen_presym.rb) with each name that the symbol blob holds, whole or as the
  # tail of another, pointing into it.
  def presym_table
    body = @presym[/nfcx_presym_names\[[^\]]*\] = \{\n(.*?)\n\};/m, 1] or raise BadIR, "--presym: no nfcx_presym_names table"
    blob = @data["mrbbc_symblob"]
    rows = body.scan(/^\s*(NULL|"(?:[^"\\]|\\.)*"),/).map do |(lit)|
      # (a name with an escape in its literal is left a literal)
      at = lit != "NULL" && !lit.include?("\\") && @tails[lit[1, lit.length - 2].b + "\0"]
      "  " + (at ? "#{blob} + #{at}" : lit) + ","
    end
    ["const char *const nfcx_presym_names[#{rows.size}] = {", *rows, "};"]
  end

  PACK_META = 13 # bits of a mrbbc_find_and_call_nb4 meta; the name's offset in the blob takes the other 19

  # Rewrite each mrbbc_find_and_call_nb4 whose meta and name fit one constant, and return the function they call.
  def pack_call_names(body)
    at = @aliases.to_h
    call = /(?<![\w])mrbbc_find_and_call_nb4\(\(long\)(\d+)L, (r\d+), (r\d+), \(void \*\)(d_\w+)\)/
    packed = false
    body.each do |fn|
      fn.gsub!(call) do |m|
        meta = $1.to_i
        off = at[$4]
        next m unless off && meta < (1 << PACK_META) && off < (1 << (32 - PACK_META))
        packed = true
        "mrbbc_find_and_call_nbk(#{meta | (off << PACK_META)}UL, #{$2}, #{$3})"
      end
    end
    return [] unless packed
    ["static __attribute__((noinline)) int mrbbc_find_and_call_nbk(unsigned long k, MV *self, MV *dst) {",
     "  return mrbbc_find_and_call_nb4((long)(k & #{(1 << PACK_META) - 1}UL), self, dst,",
     "                                 (void *)(#{@data["mrbbc_symblob"]} + (k >> #{PACK_META})));",
     "}", ""]
  end

  def c_comment(s)
    out = ""
    s.each_byte { |c| out << ((c >= 32 && c < 127 && c != 42 && c != 47) ? c.chr : "_") }
    out
  end

  # The symbol table's blob (mrbbc_symblob, mrbbc_lower --sym-ids) as each string it ends with => its offset there, so a
  # literal of one of its names is an address in it and not a second copy.
  def symblob_tails(datas)
    d = datas.find { |f| f[1].to_s == "mrbbc_symblob" }
    tails = {}
    return tails unless d && @data_used[d[1].to_s]
    pos = 0
    d[3][1].bytes.pack("C*").each_line("\0") do |name|
      (0...name.bytesize).each { |k| tails[name.byteslice(k, name.bytesize - k)] ||= pos + k }
      pos += name.bytesize
    end
    tails
  end

  # A name in the blob as a symbol of its own: as a plain `blob + offset` the compiler adds each offset to the blob's
  # address in code, which is larger than loading the name's own address. Without ELF's `.set` it is the sum.
  def tail_aliases(aliases)
    return [] if aliases.empty?
    blob = @data["mrbbc_symblob"]
    ["#if defined(__ELF__) && defined(__GNUC__)",
     *aliases.map { |n, at| "extern __attribute__((visibility(\"hidden\"))) const char #{n}[]; __asm__(\".set #{n}, #{blob} + #{at}\");" },
     "#else",
     *aliases.map { |n, at| "#define #{n} (#{blob} + #{at})" },
     "#endif"]
  end

  def emit_data(d)
    ty = d[2]
    init = d[3]
    ok = ty.is_a?(Array) && ty[0] == "const" && ty[1].is_a?(Array) && ty[1][0] == "array" && ty[1][2].is_a?(Array) &&
         ty[1][2][0] == "const" && ty[1][2][1] == "char"
    raise Refused, "data #{d[1]} of type #{text_of(ty)} (char arrays only)" unless ok && d.length == 4
    raise Refused, "data #{d[1]}: initializer #{text_of(init)}" unless init.is_a?(Array) && init[0] == "string" && init[1].is_a?(IRStr)
    n = ty[1][1].to_i
    bytes = init[1].bytes
    raise Refused, "data #{d[1]}: #{bytes.length} bytes for an array of #{n}" if bytes.length != n
    # a string literal without its own NUL (the IR's bytes include the terminator), in lines of at most 64 bytes
    lit = []
    cur = "\""
    count = 0
    bytes.each do |c|
      if c == 34 || c == 92
        cur << "\\" << c.chr
      elsif c == 63
        cur << "\\?"
      elsif c >= 32 && c < 127
        cur << c.chr
      else
        cur << "\\" << (c >> 6).to_s << ((c >> 3) & 7).to_s << (c & 7).to_s
      end
      count += 1
      if count == 64
        lit << cur + "\""
        cur = "\""
        count = 0
      end
    end
    lit << cur + "\"" if count > 0 || lit.empty?
    if bytes[-1] == 0 && bytes.count(0) == 1 && d[1].to_s != "mrbbc_symblob" && (at = @tails[bytes.pack("C*")])
      @aliases << [@data[d[1].to_s], at]
      return nil
    end
    # A NUL-terminated item with no other NUL is a string literal: the compiler and the linker merge equal ones, and one
    # that ends another, across the module and the program's other objects.
    if bytes[-1] == 0 && bytes.count(0) == 1
      lit[-1] = lit[-1].sub(/\\000"\z/, "\"")
      return "#define #{@data[d[1].to_s]} (#{lit.join(" \\\n  ")})"
    end
    # the array's last byte is the compiler's own NUL when the literal leaves its trailing \000 out
    lit[-1] = lit[-1].sub(/\\000"\z/, "\"") if bytes[-1] == 0
    # (the symbol blob is named in tail_aliases' assembly; its section keeps the data item's name, which the Wio places by)
    label = d[1].to_s == "mrbbc_symblob" ? " __attribute__((used))" : ""
    "static const char #{@data[d[1].to_s]}[#{n}]#{label} = #{lit.join("\n  ")};"
  end

  # A static global of the module that starts zeroed (the lowering's inline-cache cells):
  #   (global "NAME" TYPE SIZE ALIGN (static) (init (zero 0 SIZE)))
  # a static union of SIZE bytes and the widest scalars (alignment 8), which C zeroes.
  # A table of addresses of the module's data items (the lowering's def tables):
  #   (global "NAME" (const (array N (ptr char))) SIZE ALIGN (static) (init (addr OFF (ptr char) @"ITEM" 0) ...))
  # with an address item at each pointer-sized offset, as a static const array of pointers.
  def address_table?(g)
    return false unless g.length == 7 && g[5] == ["static"]
    ty = g[2]
    init = g[6]
    return false unless ty.is_a?(Array) && ty[0] == "const" && ty[1].is_a?(Array) && ty[1][0] == "array" && ty[1][2] == ["ptr", "char"]
    n = ty[1][1].to_i
    return false unless init.is_a?(Array) && init[0] == "init" && init.length == n + 1 && n > 0
    return false unless g[3] == (n * @ptr_bytes).to_s && g[4] == @ptr_bytes.to_s
    init[1, n].each_with_index.all? do |it, i|
      it.is_a?(Array) && it.length == 5 && it[0] == "addr" && it[1] == (i * @ptr_bytes).to_s && it[2] == ["ptr", "char"] &&
        it[3].is_a?(IRSym) && it[3].sig == "@" && it[4] == "0"
    end
  end

  def emit_address_table(g)
    items = g[6][1, g[6].length - 1].map do |it|
      d = @data[it[3].name]
      raise Refused, "global #{g[1]}: address of #{it[3].name}, not a data item" unless d && d.start_with?("d_")
      d
    end
    "static const char *const g_#{mangle(g[1].to_s)}[#{items.length}] = {\n  #{items.each_slice(8).map { |s| s.join(", ") }.join(",\n  ")}};"
  end

  # A constant record (the lowering's DEF_ROM nodes): (global "NAME" (const TYPE) SIZE ALIGN (static) (init ITEM...)) of
  # scalar items (scalar OFF TYPE (const TYPE V)) or (scalar OFF (ptr char) (null)) and address items (addr OFF (ptr char)
  # @"ITEM" ADD) of a data item, a table or a record before it (or itself), each at an offset its size aligns: a static const
  # struct of those members, with char arrays for the gaps.
  def record?(g)
    return false if address_table?(g)
    return false unless g.length == 7 && g[5] == ["static"] && g[2].is_a?(Array) && g[2][0] == "const"
    init = g[6]
    return false unless init.is_a?(Array) && init[0] == "init" && init.length > 1
    init[1, init.length - 1].all? do |it|
      next false unless it.is_a?(Array)
      (it[0] == "addr" && it.length == 5 && it[2] == ["ptr", "char"] && it[3].is_a?(IRSym) && it[3].sig == "@") ||
        (it[0] == "scalar" && it.length == 4 && it[3].is_a?(Array) && (it[3][0] == "const" || it[3] == ["null"]))
    end
  end

  def emit_record(g)
    name = "g_" + mangle(g[1].to_s)
    size = g[3].to_i
    raise Refused, "global #{g[1]}: size #{g[3]}" unless size > 0 && g[3] == size.to_s
    items = g[6][1, g[6].length - 1].sort_by { |it| it[1].to_i }
    members = []
    values = []
    pos = 0
    items.each_with_index do |it, k|
      off = it[1].to_i
      ty = it[0] == "addr" || ptr_type?(it[2]) ? nil : @sc[it[2]]
      raise Refused, "global #{g[1]}: item #{text_of(it)}" if it[0] == "scalar" && !ptr_type?(it[2]) && ty.nil?
      bytes = ty ? ty[1] : @ptr_bytes
      raise Refused, "global #{g[1]}: an item at #{off} overlaps or is not aligned to its #{bytes} bytes" if off < pos || off % bytes != 0
      if off > pos
        members << "unsigned char pad#{k}[#{off - pos}];"
        values << "{0}"
      end
      if ty.nil?
        members << "const void *m#{k};"
        if it[0] == "scalar"
          values << "0"
        else
          d = @data[it[3].name]
          raise Refused, "global #{g[1]}: address of #{it[3].name}, which the IR does not define" unless d
          values << "(const char *)#{d} + #{it[4].to_i}"
        end
      else
        members << "#{ty[0]} m#{k};"
        values << int_lit(it[2], it[3][2])
      end
      pos = off + bytes
    end
    raise Refused, "global #{g[1]}: items past its #{size} bytes" if pos > size
    if size > pos
      members << "unsigned char pad_end[#{size - pos}];"
      values << "{0}"
    end
    "struct #{name}_t { #{members.join(" ")} };\n" \
      "typedef char #{name}_size[sizeof(struct #{name}_t) == #{size} ? 1 : -1];\n" \
      "static const struct #{name}_t #{name} = {#{values.join(", ")}};"
  end

  def emit_global(g)
    return emit_address_table(g) if address_table?(g)
    return emit_record(g) if record?(g)
    raise Refused, "global #{text_of(g)}" unless g.length == 7
    size = g[3].to_i
    align = g[4].to_i
    raise Refused, "global #{g[1]}: size #{g[3]}, alignment #{g[4]}" unless size > 0 && g[3] == size.to_s && [1, 2, 4, 8].include?(align)
    raise Refused, "global #{g[1]}: linkage #{text_of(g[5])} (static only)" unless g[5] == ["static"]
    init = g[6]
    # a zeroed one whose first long starts at a value (ATTR_CLEAR's cells): (scalar 0 long (const long V)) (zero 8 REST)
    three = init.is_a?(Array) && init.length == 3 && init[0] == "init"
    first = three ? init[1] : nil
    rest = three ? init[2] : nil
    if first.is_a?(Array) && first[0, 3] == %w[scalar 0 long] && first[3].is_a?(Array) && first[3][0, 2] == %w[const long] &&
       rest == ["zero", "8", (size - 8).to_s] && size % 8 == 0
      return "static union { unsigned char b[#{size}]; long long w[#{size / 8}]; long long l; double d; void *p; } " \
             "g_#{mangle(g[1].to_s)} = { .w = { #{first[3][2].to_i}LL } };"
    end
    zero = init.is_a?(Array) && init.length == 2 && init[0] == "init" && init[1].is_a?(Array) && init[1].length == 3 &&
           init[1][0] == "zero" && init[1][1] == "0" && init[1][2] == g[3]
    raise Refused, "global #{g[1]}: initializer #{text_of(init)} (a zeroed one only)" unless zero
    "static union { unsigned char b[#{size}]; long long l; double d; void *p; } g_#{mangle(g[1].to_s)};"
  end

  # A method that only calls mrbbc_attr_get_i or mrbbc_attr_set_i of its own arguments: on Thumb the dispatcher's table holds
  # the name number instead of a function (emit_fn), told apart by bit 0, which every Thumb function address has set.
  ACCESSOR_KIND = { "mrbbc_attr_get_i" => 2, "mrbbc_attr_set_i" => 6 }.freeze
  def note_accessor(name, f)
    let, ret = f[4], f[5]
    return unless f.length == 6 && let.is_a?(Array) && let[0] == "let" && ret == ["return", let[1]]
    call = let[3]
    return unless call.is_a?(Array) && call.length == 6 && call[0] == "call" && call[2].is_a?(IRSym) && call[3] == "%0" && call[4] == "%1"
    kind = ACCESSOR_KIND[call[2].name]
    id = call[5]
    return unless kind && id.is_a?(Array) && id[0, 2] == %w[const int] && id[2].to_i.between?(0, 0xffff)
    @accessors[name] = (id[2].to_i << 3) | kind
  end

  def prototype(name)
    ret, params = @fns[name]
    ps = params.map do |p|
      raise BadIR, "param #{text_of(p)}" unless p.is_a?(Array) && p[0] == "param" && p.length == 4 && reg?(p[1])
      ct = param_ctype(p[3])
      "#{ct}#{ct.end_with?("*") ? "" : " "}p#{p[1][1, p[1].length - 1]}"
    end
    rt = param_ctype(ret)
    "#{rt} #{name}(#{ps.empty? ? "void" : ps.join(", ")})"
  end

  def reg?(x)
    x.is_a?(String) && x.length > 1 && x.getbyte(0) == 37 && numeral?(x[1, x.length - 1])
  end

  def numeral?(s)
    return false if s.empty?
    i = 0
    while i < s.bytesize
      c = s.getbyte(i)
      return false unless c >= 48 && c <= 57
      i += 1
    end
    true
  end

  # Counts a read of x when it is a register.
  def count(x)
    @reads[x] = (@reads[x] || 0) + 1 if reg?(x)
  end

  # ------------------------------------------------------------ functions

  # A dispatcher's branches as one run: the lowering tests the number (id: its type and register) in halves (`(let %n bool
  # (lt.s int %0 ...)) (if %n (then LOW) (else HIGH))`, mrbbc_lower without --flat-dispatch), which the tables below do not
  # need. The number is mrbbc_user_call's %0 or mrbbc_user_yield's %4.
  def flat_branches(stmts, id = %w[int %0])
    out = []
    i = 0
    while i < stmts.length
      l = stmts[i]
      b = stmts[i + 1]
      if l.is_a?(Array) && l[0] == "let" && l[2] == "bool" && l[3].is_a?(Array) && l[3][0, 3] == ["lt.s", *id] &&
         b.is_a?(Array) && b.length == 4 && b[0] == "if" && b[1] == l[1] && b[2][0] == "then" && b[3][0] == "else"
        out.concat(flat_branches(b[2][1, b[2].length - 1], id))
        out.concat(flat_branches(b[3][1, b[3].length - 1], id))
        i += 2
      else
        out << l
        i += 1
      end
    end
    out
  end

  def emit_function(f)
    name = f[1].to_s
    @fname = name
    @ret_ty = f[2][1]
    @regs = {}          # register => IR type
    @reads = {}         # register => times read
    @slots = {}         # slot name => C identifier
    @labels = {}        # label => C identifier
    @goto_used = {}
    @shared = {}        # register => the C variable it shares with others (share)
    params = @fns[name][1]
    @params = {}
    params.each { |p| @params[p[1]] = p[3]; @regs[p[1]] = p[3] }
    body = f[4, f.length - 4]
    stmts = []
    body.each do |s|
      if s.is_a?(Array) && s[0] == "slot"
        raise Refused, "slot #{text_of(s)}" unless s.length == 5 && s[1].is_a?(IRStr)
        raise Refused, "slot #{s[1]} aligned to #{s[4]} (at most 8)" if s[4].to_i > 8
        @slots[s[1].to_s] = ["s_" + mangle(s[1].to_s), s[3].to_i]
      else
        stmts << s
      end
    end
    # (a branch of block k: `(let %n bool (eq long %4 (const long k))) (if %n (then CALLS (return)))`)
    stmts = stmts[0, 4] + flat_branches(stmts[4, stmts.length - 4], %w[long %4]) if name == "mrbbc_user_yield" && stmts.length > 4
    if name == "mrbbc_user_yield" && stmts.length >= 5 && (stmts.length - 5).even?
      n_disp = (stmts.length - 5) / 2
      fns = []
      heap_ids = []
      ok_tbl = n_disp.times.all? do |k|
        l_s = stmts[4 + 2 * k]
        i_s = stmts[4 + 2 * k + 1]
        if l_s.is_a?(Array) && l_s[0] == "let" && l_s[3] == ["eq", "long", "%4", ["const", "long", k.to_s]] &&
           i_s.is_a?(Array) && i_s.length == 3 && i_s[0] == "if" && i_s[1] == l_s[1] &&
           i_s[2].is_a?(Array) && i_s[2][0] == "then"
          then_b = i_s[2]
          then_b = then_b[0, then_b.length - 1] if then_b.last == ["return"]
          call_stmt = nil
          if then_b.length == 2 && then_b[1].is_a?(Array) && then_b[1][0] == "eval"
            call_stmt = then_b[1][1]
          elsif then_b.length == 3 && then_b[1].is_a?(Array) && then_b[1][0] == "eval" &&
                then_b[1][1].is_a?(Array) && then_b[1][1][0] == "call" &&
                then_b[1][1][2].is_a?(IRSym) && then_b[1][1][2].name == "mrbbc_blk_enter" &&
                then_b[2].is_a?(Array) && then_b[2][0] == "eval"
            heap_ids << k
            call_stmt = then_b[2][1]
          end
          if call_stmt.is_a?(Array) && call_stmt[0] == "call"
            callee = call_stmt[2]
            if callee.is_a?(IRSym) && callee.sig == "&" && ident?(callee.name) && call_stmt[3..] == %w[%0 %2 %3 %5 %6 %7]
              fns << callee.name
              true
            end
          end
        end
      end
      if ok_tbl && !fns.empty?
        out = [prototype(name) + " {"]
        out << "  static void (*const tbl[#{fns.length}])(MV *, MV *, long, MV *, MV *, MV *) = {"
        fns.each_slice(8) { |sl| out << "    #{sl.join(", ")}," }
        out << "  };"
        unless heap_ids.empty?
          bytes = Array.new((fns.length + 7) / 8, 0)
          heap_ids.each { |idx| bytes[idx >> 3] |= (1 << (idx & 7)) }
          out << "  static const unsigned char heap_bits[#{bytes.length}] = { #{bytes.join(", ")} };"
        end
        out << "  long id = mrbbc_blk_id(p1);"
        out << "  if ((unsigned long)id < #{fns.length}uL) {"
        out << "    if ((heap_bits[(unsigned long)id >> 3] >> (id & 7)) & 1) { mrbbc_blk_enter(p1); }" unless heap_ids.empty?
        out << "    tbl[id](p0, p2, p3, (MV *)mrbbc_blk_frame(p1), (MV *)mrbbc_blk_home(p1), (MV *)mrbbc_blk_disp(p1));"
        out << "  }"
        out << "}"
        return out.join("\n")
      end
    end
    # The methods take the count and the keyword flag in one word (mrb_lower.cpp kMethodParams), which the dispatcher packs
    # first into %7.
    pk = stmts.length >= 4 && stmts[0] == ["let", "%6", "long", ["wshl", "long", "%4", ["const", "int", "2"]]] &&
         stmts[1] == ["let", "%7", "long", ["or", "long", "%6", "%5"]] ? 2 : 0
    stmts = stmts[0, pk] + flat_branches(stmts[pk, stmts.length - pk]) if name == "mrbbc_user_call_kw"
    if name == "mrbbc_user_call_kw" && stmts.length >= 2 + pk && (stmts.length - 2 - pk).even?
      n_disp = (stmts.length - 2 - pk) / 2
      want = pk.zero? ? params[1..].map { |q| q[1] } : %w[%1 %2 %3 %7]
      # (and return the unwind flag, mrb_lower.cpp kMethodFlag)
      fn_type = pk.zero? ? "void (*fn)(MV *, MV *, MV *, long, long)" : "int (*fn)(MV *, MV *, MV *, long)"
      fn_args = pk.zero? ? "p1, p2, p3, p4, p5" : "p1, p2, p3, (long)((unsigned long)p4 << 2 | (unsigned long)p5)"
      fns = []
      # A branch that calls a function with the dispatcher's own arguments is a table entry; any other call (a body
      # --prune-uncalled left out calls mrbbc_no_method) uses a name in the same table or a switch fallback.
      others = {}
      ok_tbl = n_disp.times.all? do |k|
        l_s = stmts[pk + 2 * k]
        i_s = stmts[pk + 2 * k + 1]
        if l_s.is_a?(Array) && l_s[0] == "let" &&
           l_s[3] == ["eq", "int", "%0", ["const", "int", k.to_s]] &&
           i_s.is_a?(Array) && i_s.length == 3 && i_s[0] == "if" && i_s[1] == l_s[1] &&
           i_s[2].is_a?(Array) && i_s[2].length == 3 && i_s[2][2] == ["return"] && i_s[2][0] == "then" && i_s[2][1].is_a?(Array) &&
           i_s[2][1][0] == "eval" && i_s[2][1][1].is_a?(Array) && i_s[2][1][1][0] == "call"
          callee = i_s[2][1][1][2]
          if callee.is_a?(IRSym) && callee.sig == "&" && ident?(callee.name)
            if i_s[2][1][1][3..] == want
              fns << callee.name
            else
              fns << "0"
              others[k] = i_s[2][1][1]
            end
            true
          end
        end
      end
      if ok_tbl && fns.any? { |f| f != "0" }
        out = [prototype(name) + " {"]
        pruned = !others.empty? && others.values.all? do |c|
          c[2].name == "mrbbc_no_method" && c.length == 5 && c[3] == "%2" &&
            c[4].is_a?(IRSym) && c[4].sig == "@"
        end
        if pruned
          out << "  static const union { #{fn_type}; const char *name; } tbl[] = {"
          bytes = Array.new((fns.length + 7) / 8, 0)
          fns.each_with_index do |fn, id|
            if others.key?(id)
              bytes[id >> 3] |= 1 << (id & 7)
              data = others[id][4]
              @data_used[data.name] = true
              out << "    { .name = #{@data.fetch(data.name)} },"
            else
              out << "    { .fn = #{fn} },"
            end
          end
          out << "  };"
          out << "  static const unsigned char pruned_bits[] = { #{bytes.join(", ")} };"
          out << "  if ((unsigned int)p0 < #{fns.length}u) {"
          out << "    if ((pruned_bits[(unsigned int)p0 >> 3] >> (p0 & 7)) & 1) { mrbbc_no_method(p2, tbl[p0].name); return; }"
          out << "    tbl[p0].fn(#{fn_args}); return;"
          out << "  }"
        else
          acc = pk.positive? && fns.any? { |fn| @accessors.key?(fn) }
          plain = ["  static #{fn_type.sub("(*fn)", "(*const tbl[#{fns.length}])")} = {",
                   *fns.each_slice(8).map { |sl| "    #{sl.join(", ")}," }, "  };"]
          if acc
            out << "#ifdef __thumb__"
            out << "  static const union { #{fn_type}; unsigned long acc; } entries[#{fns.length}] = {"
            fns.each_slice(8) do |sl|
              out << "    #{sl.map { |fn| @accessors.key?(fn) ? "{ .acc = #{@accessors[fn]}UL }" : fn == "0" ? "{ 0 }" : "{ #{fn} }" }.join(", ")},"
            end
            out << "  };"
            out << "  if ((unsigned int)p0 < #{fns.length}u && entries[p0].acc != 0) {"
            out << "    const unsigned long e = entries[p0].acc;"
            out << "    if ((e & 1) != 0) entries[p0].fn(#{fn_args});"
            out << "    else if ((e & 4) != 0) mrbbc_attr_set_i(p1, p2, (int)(e >> 3));"
            out << "    else mrbbc_attr_get_i(p1, p2, (int)(e >> 3));"
            out << "    return;"
            out << "  }"
            out << "#else"
          end
          out.concat(plain)
          out << "#endif" if acc
        end
        unless_thumb = ->(line) { acc ? ["#ifndef __thumb__", line, "#endif"] : [line] }
        if !pruned && others.empty?
          out.concat(unless_thumb.call("  if ((unsigned int)p0 < #{fns.length}u) { tbl[p0](#{fn_args}); return; }"))
        elsif !pruned
          used = others.values.flat_map { |c| c[3..].select { |a| reg?(a) } }.uniq
          used.each do |r|
            if pk.positive? && r == "%7"
              out << "  long r7 = (long)((unsigned long)p4 << 2 | (unsigned long)p5);"
              next
            end
            t = @regs[r]
            out << (ptr_type?(t) ? "  void *r#{r[1..]} = (void *)p#{r[1..]};" : "  #{reg_ctype(t)} r#{r[1..]} = p#{r[1..]};")
          end
          out << "  if ((unsigned int)p0 < #{fns.length}u) {"
          out.concat(unless_thumb.call("    if (tbl[p0]) { tbl[p0](#{fn_args}); return; }"))
          # A number in range with no function is one of others: the call most of them make needs no cases of its own.
          calls = others.transform_values { |c| call(c) }
          usual = calls.values.tally.max_by(&:last).first
          rare = calls.reject { |_, text| text == usual }
          unless rare.empty?
            out << "    switch (p0) {"
            rare.each { |k, text| out << "    case #{k}: #{text}; return;" }
            out << "    }"
          end
          out << "    #{usual}; return;"
          out << "  }"
        end
        out << "  mrbbc_native_user_call_kw(p0, p1, p2, p3, p4, p5);"
        out << "}"
        return out.join("\n")
      end
    end
    scan(stmts)
    variables = share(stmts)
    lines = []
    stmts.each { |s| stmt(s, lines, "  ") }
    out = [prototype(name) + " {"]
    @slots.each do |sname, v|
      id = v[0]
      size = v[1]
      raise Refused, "slot of #{size} bytes" if size <= 0
      # The register frame and the GC record are set by mrbbc_gc_enter; the other slots (the protect records, retpend) start
      # zeroed, so no path the compiler cannot rule out reads an indeterminate byte.
      init = (sname == "frame" || sname == "gcf") ? "" : " = {{0}}"
      out << "  union { unsigned char b[#{size}]; long long l; double d; void *p; } #{id}#{init};"
    end
    @regs.each do |r, t|
      next if @params.key?(r)
      next unless (@reads[r] || 0) > 0 && !@shared.key?(r)
      ct = reg_ctype(t)
      out << "  #{ct}#{ct.end_with?("*") ? "" : " "}r#{r[1, r.length - 1]} = 0;"
    end
    variables.each { |id, ct| out << "  #{ct}#{ct.end_with?("*") ? "" : " "}#{id} = 0;" }
    params.each do |p|
      r = p[1]
      n = r[1, r.length - 1]
      if (@reads[r] || 0) == 0
        out << "  (void)p#{n};"
      elsif ptr_type?(p[3])
        out << "  void *r#{n} = (void *)p#{n};"
      else
        out << "  #{reg_ctype(p[3])} r#{n} = p#{n};"
      end
    end
    out.concat(lines)
    out << "}"
    out << ""
    out.join("\n")
  end

  # The registers' types and how often each is read, and the labels that a goto names.
  # A let or set whose register is never read is dead, and so are the reads it makes (unless its value is a call, which is
  # kept for its effect): the scan repeats until no more die, so the C declares no variable that is set but not used.
  def scan(xs)
    @dead = {}
    while true
      @reads = {}
      @defs = []
      xs.each { |x| scan_form(x, true) }
      more = false
      @defs.each do |d|
        next if @dead[d.object_id] || (@reads[d[1]] || 0) > 0
        next if d[0] == "let" && d[3].is_a?(Array) && d[3][0] == "call"
        @dead[d.object_id] = true
        more = true
      end
      break unless more
    end
  end

  def scan_form(x, top)
    return unless x.is_a?(Array)
    if x[0] == "let" && top
      r = x[1]
      raise BadIR, "let of #{text_of(r)}" unless reg?(r)
      raise Refused, "register #{r} is a parameter and a let in #{@fname}" if @params.key?(r)
      t = x[2]
      if @regs.key?(r) && text_of(@regs[r]) != text_of(t)
        raise Refused, "register #{r} of two types (#{text_of(@regs[r])}, #{text_of(t)}) in #{@fname}"
      end
      @regs[r] = t
      @defs << x
      return if @dead[x.object_id]
      count(x[3])
      scan_form(x[3], false)
      return
    end
    if x[0] == "set" && top
      raise BadIR, "set of #{text_of(x[1])}" unless reg?(x[1])
      @defs << x
      return if @dead[x.object_id]
      count(x[2])
      scan_form(x[2], false)
      return
    end
    if x[0] == "goto"
      @goto_used[x[1].to_s] = true
      return
    end
    if x[0] == "then" || x[0] == "else"
      x[1, x.length - 1].each { |y| scan_form(y, true) }
      return
    end
    if x[0] == "if"
      count(x[1])
      scan_form(x[1], false)
      x[2, x.length - 2].each { |y| scan_form(y, true) }
      return
    end
    x.each do |y|
      if reg?(y)
        count(y)
      elsif y.is_a?(Array)
        scan_form(y, false)
      end
    end
    nil
  end

  # Registers that are never live at once share a C variable of their type (v0, v1, ...), [variable, C type] each: a compiler that gives
  # each variable a place on the stack (tcc, gcc -O0) otherwise makes frames of megabytes from the longest functions. A register
  # shares when one let sets it, every read follows in the let's own block (or one inside), and no label that a goto names lies
  # between the let and the last read: nothing outside that stretch of text then runs while the register is live.
  def share(stmts)
    pos = 0
    from = {}
    last = {}
    home = {}   # register => the block of its let
    own = {}    # registers that keep a variable of their own
    labels = []
    open = {}.compare_by_identity
    reads = lambda do |x|
      if x.is_a?(Array)
        x.each { |y| reads.call(y) }
      elsif reg?(x) && !@params.key?(x)
        open[home[x]] ? last[x] = pos : own[x] = true
      end
    end
    walk = lambda do |block, start|
      open[block] = true
      (start...block.length).each do |i|
        s = block[i]
        pos += 1
        case s[0]
        when "let"
          next if @dead[s.object_id]
          reads.call(s[3])
          own[s[1]] = true if from.key?(s[1])
          from[s[1]] = pos
          home[s[1]] = block
        when "set"
          own[s[1]] = true
          reads.call(s[2]) unless @dead[s.object_id]
        when "if"
          reads.call(s[1])
          s[2, s.length - 2].each { |b| walk.call(b, 1) }
        when "label"
          labels << pos if @goto_used[s[1].to_s]
        when "goto"
          nil
        else
          reads.call(s)
        end
      end
      open.delete(block)
    end
    walk.call(stmts, 0)
    ends = {}
    free = Hash.new { |h, k| h[k] = [] }
    variables = []
    done = 0
    from.each do |r, at|
      to = last[r]
      next if own[r] || to.nil?
      label = labels.bsearch { |l| l > at }
      next if label && label <= to
      # (a value that its last reader's statement sets may take the reader's variable: the read comes first)
      while done < at
        done += 1
        ends.delete(done)&.each { |id, ct| free[ct] << id }
      end
      ct = reg_ctype(@regs[r])
      id = free[ct].pop
      variables << [id = "v#{variables.length}", ct] if id.nil?
      @shared[r] = id
      (ends[to] ||= []) << [id, ct]
    end
    variables
  end

  def label_id(l)
    raise BadIR, "label #{text_of(l)}" unless l.is_a?(IRStr)
    @labels[l.to_s] ||= "L_" + mangle(l.to_s)
  end

  def reg_ref(r)
    raise Refused, "register #{r} is not defined in #{@fname}" unless @regs.key?(r)
    @shared[r] || "r" + r[1, r.length - 1]
  end

  # A register's IR type (for a typed operand).
  def reg_type(r)
    raise Refused, "register #{r} is not defined in #{@fname}" unless @regs.key?(r)
    @regs[r]
  end

  def stmt(s, out, ind)
    raise BadIR, "statement #{text_of(s)}" unless s.is_a?(Array) && !s.empty?
    case s[0]
    when "let"
      r = s[1]
      if (@reads[r] || 0) == 0
        # never read: only a call's side effect matters
        out << "#{ind}(void)#{expr(s[3], s[2])};" if s[3].is_a?(Array) && s[3][0] == "call"
      else
        out << "#{ind}#{reg_ref(r)} = #{expr(s[3], s[2])};"
      end
    when "set"
      r = s[1]
      raise BadIR, "set of #{text_of(r)}" unless reg?(r)
      out << "#{ind}#{reg_ref(r)} = #{operand(s[2], reg_type(r))};" if (@reads[r] || 0) > 0
    when "store"
      t = s[1]
      out << "#{ind}#{store_helper(t)}(#{pointer(s[2])}, #{operand(s[3], t)});"
    when "eval"
      e = s[1]
      raise Refused, "eval of #{text_of(e)}" unless e.is_a?(Array) && e[0] == "call"
      out << "#{ind}#{call(e)};"
    when "if"
      cond = operand(s[1], "bool")
      thn = s[2]
      els = s[3]
      raise BadIR, "if #{text_of(s)}" unless thn.is_a?(Array) && thn[0] == "then" && s.length <= 4
      raise BadIR, "if #{text_of(s)}" if els && !(els.is_a?(Array) && els[0] == "else")
      out << "#{ind}if (#{cond}) {"
      thn[1, thn.length - 1].each { |x| stmt(x, out, ind + "  ") }
      if els
        out << "#{ind}} else {"
        els[1, els.length - 1].each { |x| stmt(x, out, ind + "  ") }
      end
      out << "#{ind}}"
    when "label"
      out << "#{label_id(s[1])}:;" if @goto_used[s[1].to_s]
    when "goto"
      out << "#{ind}goto #{label_id(s[1])};"
    when "return"
      if s.length == 1
        raise Refused, "return without a value in #{@fname}, which returns #{text_of(@ret_ty)}" unless @ret_ty == "void"
        out << "#{ind}return;"
      else
        out << "#{ind}return #{operand(s[1], @ret_ty)};"
      end
    when "likely", "unlikely"
      # (a hint about what follows it, which the C compiler is left to find out)
    when "own"
      # (what tools/pathb-cg may do with the stores to a slot: nothing C can say)
    when "dead"
      out << "#{ind}(void)#{pointer(s[1])};"   # (the address may have no other use)
    else
      raise Refused, "statement (#{s[0]} ...)"
    end
  end

  # An expression of IR type t (the right-hand side of a let).
  def expr(e, t)
    return operand(e, t) unless e.is_a?(Array)
    case e[0]
    when "offset"
      raise Refused, "offset to a #{text_of(t)}" unless ptr_type?(t)
      k = e[2]
      if reg?(k)
        # a byte count in an integer register (signed)
        kt = text_of(reg_type(k))
        raise Refused, "offset by a register of type #{kt}" unless %w[int long long_long].include?(kt)
        return "(void *)((unsigned char *)#{pointer(e[1])} + #{reg_ref(k)})"
      end
      raise BadIR, "offset #{text_of(e)}" unless k.is_a?(String) && k.to_i.to_s == k
      return pointer(e[1]) if k == "0"
      "(void *)((unsigned char *)#{pointer(e[1])} + #{k})"
    when "load"
      lt = e[1]
      raise Refused, "load of #{text_of(lt)} into #{text_of(t)}" unless text_of(lt) == text_of(t) || (ptr_type?(lt) && ptr_type?(t))
      "#{load_helper(lt)}(#{pointer(e[2])})"
    when "call"
      rt = e[1]
      raise Refused, "call of #{text_of(rt)} into #{text_of(t)}" unless text_of(rt) == text_of(t) || (ptr_type?(rt) && ptr_type?(t))
      c = call(e)
      ptr_type?(t) ? "(void *)#{c}" : "(#{scalar(t)[0]})#{c}"
    when "const"
      operand(e, t)
    when "eq", "ne", "lt.s", "le.s", "lt.u", "le.u", "lt.f", "le.f"
      raise Refused, "#{e[0]} into #{text_of(t)}" unless t == "bool"
      compare(e)
    when "fadd", "fsub", "fmul", "fdiv"
      ot = e[1]
      raise Refused, "#{e[0]} of #{text_of(ot)} into #{text_of(t)}" unless ot == t && ot == "double"
      op = { "fadd" => "+", "fsub" => "-", "fmul" => "*", "fdiv" => "/" }[e[0]]
      "(#{operand(e[2], ot)} #{op} #{operand(e[3], ot)})"
    when "i2f"
      raise Refused, "i2f into #{text_of(t)}" unless e[1] == t && t == "double"
      x = e[2]
      xt = reg?(x) ? reg_type(x) : (x.is_a?(Array) && x[0] == "const" ? x[1] : nil)
      raise Refused, "i2f of #{text_of(x)}" unless %w[int long long_long].include?(xt)
      "((double)#{operand(x, xt)})"
    when "cf2i" # the truncation of a double that fits a long, and abort() for any other, as the IR's trap
      xt = reg?(e[2]) ? reg_type(e[2]) : nil
      raise Refused, "cf2i of #{text_of(e[2])} into #{text_of(t)}" unless e[1] == t && t == "long" && xt == "double"
      "mrbbc_c_cf2i_l(#{operand(e[2], xt)})"
    when "bitcast" # the bits of a long or a long_long as a double (a flonum's decode)
      xt = reg?(e[2]) ? reg_type(e[2]) : nil
      if e[1] == t && ((t == "unsigned_long" && xt == "long") || (t == "long" && xt == "unsigned_long"))
        "((#{scalar(t)[0]})#{operand(e[2], xt)})"
      elsif e[1] == t && t == "double" && xt == "long"
        "mrbbc_c_bits_d(#{operand(e[2], xt)})"
      else
        raise Refused, "bitcast of #{text_of(e[2])} into #{text_of(t)}"
      end
    when "i2p" # a word that holds an object's address, made the pointer it is
      xt = reg?(e[2]) ? reg_type(e[2]) : nil
      unless e[1] == t && t.is_a?(Array) && t[0] == "ptr" && %w[long long_long].include?(xt)
        raise Refused, "i2p of #{text_of(e[2])} into #{text_of(t)}"
      end
      "((void *)(uintptr_t)#{operand(e[2], xt)})"
    when "iconv" # an integer widened (its value is kept), or a word's low bytes; no other conversion
      xt = reg?(e[2]) ? reg_type(e[2]) : nil
      wide = %w[int long long_long].include?(t) && xt == "unsigned_char"
      wide ||= %w[long long_long].include?(t) && %w[short int].include?(xt)
      low = %w[unsigned_char short int].include?(t) && %w[long long_long].include?(xt)
      low ||= %w[unsigned_char short].include?(t) && xt == "int" # the word of a 32-bit target
      unless e[1] == t && (wide || low)
        raise Refused, "iconv of #{text_of(e[2])} into #{text_of(t)}"
      end
      "((#{scalar(t)[0]})#{operand(e[2], xt)})"
    when "and", "or", "xor"
      ot = e[1]
      raise Refused, "#{e[0]} of #{text_of(ot)} into #{text_of(t)}" unless ot == t && t != "bool"
      s = scalar(ot)
      op = e[0] == "and" ? "&" : e[0] == "or" ? "|" : "^"
      "(#{s[0]})(#{operand(e[2], ot)} #{op} #{operand(e[3], ot)})"
    when "wadd", "wsub", "wmul"
      ot = e[1]
      raise Refused, "#{e[0]} of #{text_of(ot)} into #{text_of(t)}" unless ot == t && %w[int long long_long].include?(ot)
      s = scalar(ot)
      op = e[0] == "wadd" ? "+" : e[0] == "wsub" ? "-" : "*"
      "(#{s[0]})((#{s[3]})#{operand(e[2], ot)} #{op} (#{s[3]})#{operand(e[3], ot)})"
    when "wshl"
      ot = e[1]
      raise Refused, "wshl of #{text_of(ot)} into #{text_of(t)}" unless ot == t && %w[int long long_long unsigned_long].include?(ot)
      s = scalar(ot)
      "(#{s[0]})((#{s[3]})#{operand(e[2], ot)} << #{shift_count(e[3], s)})"
    when "cshr"
      ot = e[1]
      raise Refused, "cshr of #{text_of(ot)} into #{text_of(t)}" unless ot == t && %w[int long long_long unsigned_long].include?(ot)
      s = scalar(ot)
      # (an unsigned value: a logical shift; shift_count traps a count past the type's bits)
      return "((#{operand(e[2], ot)}) >> #{shift_count(e[3], s)})" if ot == "unsigned_long"
      "mrbbc_c_sar_#{s[4]}(#{operand(e[2], ot)}, #{shift_count(e[3], s)})"
    when "cadd", "csub", "cmul", "cdiv", "crem"
      ot = e[1]
      raise Refused, "#{e[0]} of #{text_of(ot)} into #{text_of(t)}" unless ot == t && %w[int long long_long].include?(ot)
      s = scalar(ot)
      "mrbbc_c_#{e[0]}_#{s[4]}(#{operand(e[2], ot)}, #{operand(e[3], ot)})"
    else
      raise Refused, "operation (#{e[0]} ...)"
    end
  end

  # A shift count: a constant below the width (else refused), or a register checked at run time.
  def shift_count(x, s)
    width = s[1] * 8
    if x.is_a?(Array) && x[0] == "const"
      n = x[2].to_i
      raise Refused, "shift by #{x[2]} of a #{width}-bit value" unless n >= 0 && n < width && x[2] == n.to_s
      return n.to_s
    end
    # a count in a wider register (the lowering's >> of two small Integers shifts by a word it has checked) is checked
    # whole, before it narrows
    if reg?(x) && %w[long long_long].include?(text_of(reg_type(x)))
      return "mrbbc_c_count_ll((long long)#{reg_ref(x)}, #{width})"
    end
    "mrbbc_c_count(#{operand(x, "int")}, #{width})"
  end

  def compare(e)
    ot = e[1]
    s = scalar(ot)
    a = operand(e[2], ot)
    b = operand(e[3], ot)
    case e[0]
    when "eq" then "(#{a} == #{b})"
    when "ne" then "(#{a} != #{b})"
    when "lt.f", "le.f"
      raise Refused, "#{e[0]} of #{ot}" unless ot == "double"
      "(#{a} #{e[0] == "lt.f" ? "<" : "<="} #{b})"
    when "lt.s", "le.s"
      raise Refused, "#{e[0]} of unsigned #{ot}" unless s[2] && ot != "double"
      "(#{a} #{e[0] == "lt.s" ? "<" : "<="} #{b})"
    else
      "((#{s[3]})#{a} #{e[0] == "lt.u" ? "<" : "<="} (#{s[3]})#{b})"
    end
  end

  # An operand of IR type t: a register, a constant, or an address.
  def operand(x, t)
    if reg?(x)
      rt = reg_type(x)
      if ptr_type?(t)
        raise Refused, "register #{x} of type #{text_of(rt)} as a pointer" unless ptr_type?(rt)
        return reg_ref(x)
      end
      raise Refused, "register #{x} of type #{text_of(rt)} as a #{text_of(t)}" unless text_of(rt) == text_of(t)
      return reg_ref(x)
    end
    if x.is_a?(Array) && x[0] == "const"
      ct = x[1]
      raise Refused, "constant of type #{text_of(ct)} as a #{text_of(t)}" unless text_of(ct) == text_of(t)
      return int_lit(ct, x[2])
    end
    return pointer(x) if ptr_type?(t) && x.is_a?(IRSym)
    raise Refused, "operand #{text_of(x)} as a #{text_of(t)}"
  end

  # A pointer operand: a register, a slot, a data item.
  def pointer(x)
    if reg?(x)
      raise Refused, "register #{x} of type #{text_of(reg_type(x))} as an address" unless ptr_type?(reg_type(x))
      return reg_ref(x)
    end
    if x.is_a?(IRSym) && x.sig == "$"
      s = @slots[x.name]
      raise Refused, "slot #{x.name} is not defined in #{@fname}" unless s
      return "(void *)#{s[0]}.b"
    end
    if x.is_a?(IRSym) && x.sig == "@"
      d = @data[x.name]
      # the runtime's state that mrbbc's lowering names (RT_DIRECT): mrbrt.h, which the output includes, declares it
      return "(void *)&#{x.name}" if d.nil? && x.name.start_with?("mrbbc_rt_") && ident?(x.name)
      raise Refused, "data item #{x.name} is not defined" unless d
      @data_used[x.name] = true
      return "(void *)#{d}"
    end
    return expr(x, ["ptr", "unsigned_char"]) if x.is_a?(Array) && x[0] == "offset"
    raise Refused, "address #{text_of(x)}"
  end

  # A call: the callee by name, its arguments as the IR types them (the prototype converts them).
  def call(e)
    f = e[2]
    raise Refused, "call of #{text_of(f)} (direct calls only)" unless f.is_a?(IRSym) && f.sig == "&" && ident?(f.name)
    args = e[3, e.length - 3].map { |a| argument(a) }
    if @fns.key?(f.name)
      n = @fns[f.name][1].length
      raise Refused, "call of #{f.name} with #{args.length} arguments (it has #{n})" if n != args.length
    end
    "#{f.name}(#{args.join(", ")})"
  end

  def argument(a)
    if a.is_a?(IRSym) && a.sig == "&"
      raise Refused, "the address of #{a.name}, which the IR does not define" unless @fns.key?(a.name) && ident?(a.name)
      return a.name
    end
    return pointer(a) if a.is_a?(IRSym)
    return reg_ref(a) if reg?(a)
    return int_lit(a[1], a[2]) if a.is_a?(Array) && a[0] == "const"
    raise Refused, "argument #{text_of(a)}"
  end

  def load_helper(t)
    return "mrbbc_c_ld_p" if ptr_type?(t)
    "mrbbc_c_ld_#{scalar(t)[4]}"
  end

  def store_helper(t)
    return "mrbbc_c_st_p" if ptr_type?(t)
    "mrbbc_c_st_#{scalar(t)[4]}"
  end
end

# The helpers every module uses: memcpy loads and stores, the arithmetic shift, the checked operations.
PRELUDE = <<'C'
#if defined(__GNUC__)
#define MRBBC_C_INLINE static __inline__ __attribute__((always_inline, unused))
#else
#define MRBBC_C_INLINE static
#endif
#define MRBBC_C_LDST(sfx, T) \
  MRBBC_C_INLINE T mrbbc_c_ld_##sfx(const void *p) { T v; memcpy(&v, p, sizeof v); return v; } \
  MRBBC_C_INLINE void mrbbc_c_st_##sfx(void *p, T v) { memcpy(p, &v, sizeof v); }
MRBBC_C_LDST(b, _Bool)
MRBBC_C_LDST(c, char)
MRBBC_C_LDST(uc, unsigned char)
MRBBC_C_LDST(s, short)
MRBBC_C_LDST(i, int)
MRBBC_C_LDST(l, long)
MRBBC_C_LDST(ll, long long)
MRBBC_C_LDST(d, double)
MRBBC_C_LDST(p, void *)
/* an arithmetic right shift that shifts no negative number (the C leaves that to the implementation) */
#define MRBBC_C_SAR(sfx, T) \
  MRBBC_C_INLINE T mrbbc_c_sar_##sfx(T a, int n) { return a < 0 ? (T)~(~a >> n) : (T)(a >> n); }
MRBBC_C_SAR(i, int)
MRBBC_C_SAR(l, long)
MRBBC_C_SAR(ll, long long)
/* a shift count that is not below the width aborts, as the IR's checked shift traps */
MRBBC_C_INLINE int mrbbc_c_count(int n, int width) { if (n < 0 || n >= width) abort(); return n; }
MRBBC_C_INLINE int mrbbc_c_count_ll(long long n, int width) { if (n < 0 || n >= width) abort(); return (int)n; }
/* the checked add, subtract and multiply: abort() when the result does not fit */
#if defined(__GNUC__)
#define MRBBC_C_CHECKED(sfx, T, UT, MIN, MAX) \
  MRBBC_C_INLINE T mrbbc_c_cadd_##sfx(T a, T b) { T r; if (__builtin_add_overflow(a, b, &r)) abort(); return r; } \
  MRBBC_C_INLINE T mrbbc_c_csub_##sfx(T a, T b) { T r; if (__builtin_sub_overflow(a, b, &r)) abort(); return r; } \
  MRBBC_C_INLINE T mrbbc_c_cmul_##sfx(T a, T b) { T r; if (__builtin_mul_overflow(a, b, &r)) abort(); return r; }
#else
#define MRBBC_C_CHECKED(sfx, T, UT, MIN, MAX) \
  MRBBC_C_INLINE T mrbbc_c_cadd_##sfx(T a, T b) { if (b > 0 ? a > MAX - b : a < MIN - b) abort(); return a + b; } \
  MRBBC_C_INLINE T mrbbc_c_csub_##sfx(T a, T b) { if (b < 0 ? a > MAX + b : a < MIN + b) abort(); return a - b; } \
  MRBBC_C_INLINE T mrbbc_c_cmul_##sfx(T a, T b) { \
    if (a != 0 && b != 0) { \
      if (a > 0 ? (b > 0 ? a > MAX / b : b < MIN / a) : (b > 0 ? a < MIN / b : a < MAX / b)) abort(); \
    } \
    return a * b; \
  }
#endif
/* the checked quotient and remainder (truncating, as C's): abort() for a zero divisor and for MIN / -1, as the IR's trap */
#define MRBBC_C_DIVREM(sfx, T, MIN) \
  MRBBC_C_INLINE T mrbbc_c_cdiv_##sfx(T a, T b) { if (b == 0 || (a == MIN && b == -1)) abort(); return a / b; } \
  MRBBC_C_INLINE T mrbbc_c_crem_##sfx(T a, T b) { if (b == 0 || (a == MIN && b == -1)) abort(); return a % b; }
#include <limits.h>
MRBBC_C_INLINE double mrbbc_c_bits_d(unsigned long long b) { union { unsigned long long b; double d; } u; u.b = b; return u.d; }
MRBBC_C_INLINE long mrbbc_c_cf2i_l(double d) { if (!(d >= -9223372036854775808.0 && d < 9223372036854775808.0)) abort(); return (long)d; }
MRBBC_C_DIVREM(i, int, INT_MIN)
MRBBC_C_DIVREM(l, long, LONG_MIN)
MRBBC_C_DIVREM(ll, long long, LLONG_MIN)
MRBBC_C_CHECKED(i, int, unsigned int, INT_MIN, INT_MAX)
MRBBC_C_CHECKED(l, long, unsigned long, LONG_MIN, LONG_MAX)
MRBBC_C_CHECKED(ll, long long, unsigned long long, LLONG_MIN, LLONG_MAX)
C

def read_text(path)
  File.open(path, "rb") { |f| f.read }
end

# --stream: the IR is read a top-level form at a time (a form begins at a line that begins "("), so only one function is
# held: the first pass keeps every other form and the functions' first lines (their signatures), the second emits them.
def each_top_text(path)
  chunk = []
  File.open(path, "rb") do |file|
    file.each_line do |line|
      if line.start_with?("(") && !chunk.empty?
        yield chunk
        chunk = []
      end
      chunk << line
    end
  end
  yield chunk unless chunk.empty?
end

def emit_stream(path, emit, out)
  forms = []
  signatures = []
  each_top_text(path) do |lines|
    if lines[0].start_with?("(function ")
      signatures << parse_forms(tokenize(lines[0].chomp + ")"))[0]
      emit.stream_shims = true if lines.any? { |l| l.include?("nfcx_shim_") }
      emit.stream_modfn = true if lines.any? { |l| l.include?("nfcx_modfn_") }
    else
      parse_forms(tokenize(lines.join)).each { |f| forms << f }
    end
  end
  # (the module's closing parenthesis stands on the last form's text)
  raise BadIR, "the input is not an (ir-module ...) IR text" if forms.empty?
  out.write(emit.stream_head(forms, signatures))
  each_top_text(path) do |lines|
    next unless lines[0].start_with?("(function ")
    parse_forms(tokenize(lines.join)).each { |f| out.write(emit.emit_function(f) + "\n") }
  end
end

def main(argv)
  presym = argv.find { |a| a.start_with?("--presym=") }
  pack = argv.include?("--pack-call-names")
  stream = argv.include?("--stream")
  argv -= [presym, "--pack-call-names", "--stream"]
  presym &&= read_text(presym.delete_prefix("--presym="))
  if argv.length > 1
    $stderr.write("usage: pathb-c-emit.rb [--presym=HEADER] [--pack-call-names] [FILE.ir | -]\n")
    return 1
  end
  if stream
    return 1 if argv.length != 1 || pack
    begin
      emit_stream(argv[0], CEmit.new(presym, false), $stdout)
    rescue Refused => e
      $stderr.write("refused: #{e.message}\n")
      return 3
    rescue BadIR => e
      $stderr.write("error: #{e.message}\n")
      return 1
    end
    return 0
  end
  src = (argv.empty? || argv[0] == "-") ? $stdin.read : read_text(argv[0])
  begin
    out = CEmit.new(presym, pack).emit_module(parse_forms(tokenize(src)))
  rescue Refused => e
    $stderr.write("refused: #{e.message}\n")
    return 3
  rescue BadIR => e
    $stderr.write("error: #{e.message}\n")
    return 1
  end
  $stdout.write(out)
  0
end

rc = main(ARGV)
exit(rc) if rc != 0
