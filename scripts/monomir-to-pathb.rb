#!/usr/bin/env ruby
# monomir-to-pathb.rb: translate mrustc monomir (.mir) to Path B IR (.ir)
# --borrow: input for scripts/pathb-borrowck.rb, not for code generation. Only the program's own
# functions get bodies (standard library calls stay external, some with the trusted summaries of
# scripts/monomir-std.rb), locals are not zero-filled, mrustc's
# SCOPEEND statements (MRUSTC_MMIR_SCOPE_END=1) become decl/scope-end facts, and a borrow of a local
# place becomes a shared or exclusive loan. See docs/notes/mrustc-borrowck.md.
# --hir FILE (with --borrow): mrustc's `-Z dump-hir` output, whose `impl Copy` items tell which of
# the program's own types are copied rather than moved, and `impl Drop` items which are dropped as a
# whole. Without it, no move or drop obligation is marked.


module MonomirSha256
  K = [
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
  ].freeze

  module_function

  def rotr(x, n)
    ((x >> n) | (x << (32 - n))) & 0xffffffff
  end

  def hex8(x)
    s = x.to_s(16)
    s.length < 8 ? ("0" * (8 - s.length)) + s : s
  end

  def hexdigest(data)
    bytes = data.is_a?(String) ? data.bytes : data.dup
    bit_len = bytes.length * 8
    bytes << 0x80
    bytes << 0 while (bytes.length % 64) != 56
    bytes << ((bit_len >> 56) & 0xff)
    bytes << ((bit_len >> 48) & 0xff)
    bytes << ((bit_len >> 40) & 0xff)
    bytes << ((bit_len >> 32) & 0xff)
    bytes << ((bit_len >> 24) & 0xff)
    bytes << ((bit_len >> 16) & 0xff)
    bytes << ((bit_len >> 8) & 0xff)
    bytes << (bit_len & 0xff)

    h0 = 0x6a09e667; h1 = 0xbb67ae85; h2 = 0x3c6ef372; h3 = 0xa54ff53a
    h4 = 0x510e527f; h5 = 0x9b05688c; h6 = 0x1f83d9ab; h7 = 0x5be0cd19
    w = Array.new(64, 0)
    off = 0
    total = bytes.length
    while off < total
      i = 0
      while i < 16
        j = off + i * 4
        w[i] = (bytes[j] << 24) | (bytes[j + 1] << 16) | (bytes[j + 2] << 8) | bytes[j + 3]
        i += 1
      end
      while i < 64
        x = w[i - 15]
        s0 = rotr(x, 7) ^ rotr(x, 18) ^ (x >> 3)
        y = w[i - 2]
        s1 = rotr(y, 17) ^ rotr(y, 19) ^ (y >> 10)
        w[i] = (w[i - 16] + s0 + w[i - 7] + s1) & 0xffffffff
        i += 1
      end
      a = h0; b = h1; c = h2; d = h3; e = h4; f = h5; g = h6; h = h7
      i = 0
      while i < 64
        s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)
        ch = (e & f) ^ ((~e & 0xffffffff) & g)
        t1 = (h + s1 + ch + K[i] + w[i]) & 0xffffffff
        s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)
        maj = (a & b) ^ (a & c) ^ (b & c)
        t2 = (s0 + maj) & 0xffffffff
        h = g; g = f; f = e; e = (d + t1) & 0xffffffff
        d = c; c = b; b = a; a = (t1 + t2) & 0xffffffff
        i += 1
      end
      h0 = (h0 + a) & 0xffffffff; h1 = (h1 + b) & 0xffffffff
      h2 = (h2 + c) & 0xffffffff; h3 = (h3 + d) & 0xffffffff
      h4 = (h4 + e) & 0xffffffff; h5 = (h5 + f) & 0xffffffff
      h6 = (h6 + g) & 0xffffffff; h7 = (h7 + h) & 0xffffffff
      off += 64
    end
    hex8(h0) + hex8(h1) + hex8(h2) + hex8(h3) + hex8(h4) + hex8(h5) + hex8(h6) + hex8(h7)
  end
end

# The name of a line that starts with `(abi-type "NAME"`, as it is written.
def abi_type_name(line)
  close = line.index("\"", 11)
  name = line[11...close] if close
  return name if name && !name.include?("\\")
  line[/\A\(abi-type "((?:\\.|[^"\\])*)"/, 1]
end

def split_top(s)
  res = []
  depth = 0
  instr = false
  esc = false
  start = 0
  len = s.bytesize
  i = 0
  while i < len
    b = s.getbyte(i)
    if instr
      if esc
        esc = false
      elsif b == 92 # \
        esc = true
      elsif b == 34 # "
        instr = false
      end
    elsif b == 34 # "
      instr = true
    elsif b == 40 || b == 91 || b == 123 || b == 60 # ( [ { <
      depth += 1
    elsif b == 41 || b == 93 || b == 125 # ) ] }
      depth -= 1
    elsif b == 62 # >
      depth -= 1 if i > start && s.getbyte(i - 1) != 45 # -
    elsif b == 44 && depth == 0 # ,
      part = s.byteslice(start, i - start)
      part.strip!
      res << part
      start = i + 1
    end
    i += 1
  end
  tail = s.byteslice(start, len - start)
  tail.strip!
  res << tail unless tail.empty?
  res
end

def parse_params_str(s)
  s = s.strip
  return [] if s.empty?
  split_top(s)
end

def fat_rest?(rest, types = nil)
  rest = rest.strip
  return true if rest == "str"
  return true if rest.start_with?("dyn")
  if rest.start_with?("[") && rest.end_with?("]")
    inner = rest[1...-1].strip
    return true unless inner.include?(";")
  end
  if types && types[rest] && types[rest][:size] == 18446744073709551615
    return true
  end
  false
end

EMPTY_OPS = [].freeze

def type_size_align(ty, types)
  ty = ty.strip
  case ty
  when "i8","u8","bool" then return [1,1]
  when "i16","u16" then return [2,2]
  when "i32","u32","f32","char" then return [4,4]
  when "i64","u64","f64","isize","usize" then return [8,8]
  when "i128","u128" then return [16,8]
  when "()" then return [0,1]
  end
  if $tsa_cache_types.equal?(types) && $tsa_cache_len == types.size
    hit = $tsa_cache[ty]
    return hit if hit
  else
    $tsa_cache_types = types
    $tsa_cache_len = types.size
    $tsa_cache = {}
  end
  res =
    if ty.start_with?("&") || ty.start_with?("*const") || ty.start_with?("*mut") || ty.start_with?("*move")
      rest = ty.sub(/\A(?:&mut\s+|&move\s+|&\s*|\*const\s+|\*mut\s+|\*move\s+)/, "")
      fat_rest?(rest, types) ? [16, 8] : [8, 8]
    elsif ty.start_with?("[") && ty.include?(";")
      inner, n = ty[1...-1].split(";", 2)
      es, ea = type_size_align(inner.strip, types)
      [es * n.strip.to_i, ea]
    elsif ty.start_with?("[") && ty.end_with?("]")
      [16, 8]
    # A function item's type (`fn NAME`, a struct field of a closure that captured it) is zero-sized; a pointer is 8.
    elsif ty.match?(/\Afn\s+[A-Za-z_]/)
      [0, 1]
    elsif ty.start_with?("fn")
      [8, 8]
    elsif types.key?(ty)
      t = types[ty]
      [t[:size], t[:align]]
    else
      [8, 8]
    end
  $tsa_cache[ty] = res
end

# The statements that clear the object at ADDR of Rust type TY to zero with typed stores, or nil when
# its layout is not known well enough (then the caller uses a zero-fill). A struct is cleared field by
# field at its offsets (padding is left as it was, which no Rust program can read), a fat pointer as its
# pointer and length, and a scalar or a thin pointer as one store. OFFSET is the address's offset in TY.
def clear_stores(addr, ty, types, offset: 0, regs: nil, depth: 0)
  return nil if depth > 8

  regs ||= [0]
  pt = rust_type_to_pathb(ty, types)
  scalars = %w[signed_char unsigned_char short unsigned_short int unsigned_int long unsigned_long bool float double]
  if scalars.include?(pt)
    return ["(store #{pt} #{addr} (const #{pt} 0))"] if offset == 0
    r = "cz#{regs[0]}"
    regs[0] += 1
    return ["(let %#{r} (ptr #{pt}) (offset #{addr} #{offset}))",
            "(store #{pt} %#{r} (const #{pt} 0))"]
  end
  if pt.start_with?("(ptr ")
    return ["(store #{pt} #{addr} (null #{pt}))"] if offset == 0
    r = "cz#{regs[0]}"
    regs[0] += 1
    return ["(let %#{r} (ptr #{pt}) (offset #{addr} #{offset}))", "(store #{pt} %#{r} (null #{pt}))"]
  end
  if ty.strip.start_with?("&") && type_size_align(ty, types) == [16, 8]
    # a fat pointer (&[T], &str, &dyn Trait): its pointer, then its length
    out = []
    if offset == 0
      out << "(store (ptr unsigned_char) #{addr} (null (ptr unsigned_char)))"
    else
      r = "cz#{regs[0]}"
      regs[0] += 1
      out << "(let %#{r} (ptr unsigned_char) (offset #{addr} #{offset}))"
      out << "(store (ptr unsigned_char) %#{r} (null (ptr unsigned_char)))"
    end
    l = "cz#{regs[0]}"
    regs[0] += 1
    out << "(let %#{l} (ptr unsigned_long) (offset #{addr} #{offset + 8}))"
    out << "(store unsigned_long %#{l} (const unsigned_long 0))"
    return out
  end
  # An array of a known length: each element at its offset.
  if (ap = array_parts(ty)) && ap[1]
    es, _ = type_size_align(ap[0], types)
    out = []
    ap[1].to_i.times do |i|
      elem = clear_stores(addr, ap[0], types, offset: offset + i * es, regs: regs, depth: depth + 1)
      return nil if elem.nil?
      out.concat(elem)
    end
    return out
  end
  return nil unless types.key?(ty)

  out = []
  types[ty][:fields].each do |f|
    next if f[:off].nil?
    field = clear_stores(addr, f[:type], types, offset: offset + f[:off], regs: regs, depth: depth + 1)
    return nil if field.nil?
    out.concat(field)
  end
  out
end

# Clear a small aligned local with word stores instead of spilling live
# registers around a memset call.
def clear_words(stmts, addr, sz, types, regs, start = 0)
  (start...sz).step(8) do |off|
    stmts.concat(clear_stores(addr, "u64", types, offset: off, regs: regs))
  end
end

# The statements that clear SZ bytes at ADDR of Rust type TY: typed stores where the layout is known
# (clear_stores), else one zero-fill. A zero-fill takes ADDR's address, which stops QBE from promoting
# a slot that is only loaded and stored, so the stores are preferred. REGS is the function's register
# counter (unique names over the function).
def clear_or_zero_fill(stmts, addr, ty, sz, types, regs)
  stores = ty ? clear_stores(addr, ty, types, regs: regs) : nil
  if stores.nil?
    stmts << "(zero-fill #{sz} #{addr})"
  else
    stmts.concat(stores)
  end
end

def rust_type_to_pathb(ty, types)
  ty = ty.strip
  case ty
  when "i8" then return "signed_char"
  when "u8" then return "unsigned_char"
  when "i16" then return "short"
  when "u16" then return "unsigned_short"
  when "i32" then return "int"
  when "u32" then return "unsigned_int"
  when "i64" then return "long"
  when "u64" then return "unsigned_long"
  when "i128" then return "(struct \"i128\")"
  when "u128" then return "(struct \"u128\")"
  when "isize" then return "long"
  when "usize" then return "unsigned_long"
  when "f32" then return "float"
  when "f64" then return "double"
  when "bool" then return "bool"
  when "char" then return "unsigned_int"
  when "()" then return "void"
  when "!" then return "void"
  end
  if $rtp_cache_types.equal?(types) && $rtp_cache_len == types.size && $rtp_cache_borrow == $borrow
    hit = $rtp_cache[ty]
    if hit
      $array_types[ty] = true if $array_types && !$borrow && ty.start_with?("[") && ty.include?(";")
      return hit
    end
  else
    $rtp_cache_types = types
    $rtp_cache_len = types.size
    $rtp_cache_borrow = $borrow
    $rtp_cache = {}
  end
  res =
    if ty.start_with?("&") || ty.start_with?("*const") || ty.start_with?("*mut") || ty.start_with?("*move")
      rest = ty.sub(/\A(?:&mut\s+|&move\s+|&\s*|\*const\s+|\*mut\s+|\*move\s+)/, "")
      if fat_rest?(rest, types)
        "(struct #{ty.inspect})"
      else
        "(ptr #{rust_type_to_pathb(rest, types)})"
      end
    elsif ty.start_with?("[")
      if ty.include?(";") && $borrow
        # The checker follows provenance through array types: keep them arrays there.
        k = ty.rindex(";")
        "(array #{ty[k + 1...-1].strip.to_i} #{rust_type_to_pathb(ty[1...k], types)})"
      elsif ty.include?(";")
        # A fixed-size array is an aggregate named by its Rust type, as mrustc's C wraps it in a struct: it is passed
        # and returned by value with the abi-type of its elements (declared at the end of the module).
        $array_types[ty] = true if $array_types
        "(struct #{ty.inspect})"
      else
        inner = ty[1...-1].strip
        "(array ? #{rust_type_to_pathb(inner, types)})"
      end
    elsif ty.include?("fn") && (ty.include?("extern") || ty.include?("unsafe") || ty.start_with?("fn"))
      # A function pointer is a pointer-sized scalar (a bare function type is not an object type in Path B).
      "(ptr (fn void ()))"
    else
      "(struct #{ty.inspect})"
    end
  $rtp_cache[ty] = res
end

# A for loop normally calls Iterator::next and immediately switches on the
# returned Option. Fuse that pair when the only other uses read Some. Keep
# arbitrary iterators, escaped Options and zero-sized slice elements on the
# normal call path. The layouts here are from the current mrustc dump.
def emit_iterator_step(call, dest, switch, body, locals, types, paths, stmts, regi)
  return unless dest.match?(/\Avar\d+\z/) && switch
  arms = switch.strip.match(/\ASWITCH #{dest} \{ (\d+), (\d+) \}\z/)
  return unless arms
  m = call.match(/\A(\w+)\((var\d+), \)\z/)
  return unless m
  callee, receiver = m.captures
  receiver_ty = locals[receiver]
  return unless receiver_ty&.start_with?("&mut ")
  iter = receiver_ty.delete_prefix("&mut ")
  fields = types.dig(iter, :fields)
  option = locals[dest]
  variant = types.dig(option, :fields, 1)
  payload = variant && types.dig(variant[:type], :fields, 0)
  return unless fields && fields.length >= 2 && payload && option.start_with?("ZRG2cE9core0_0_06option6Option1g")
  base, cur, end_addr, limit, more, after, out = (regi..regi+6).to_a
  case paths[callee]
  when /\A<core::ops::range::Range<(\w+)> as core::iter::range::RangeIteratorImpl>::spec_next\z/
    t = $1
    return unless payload[:type] == t
    return unless %w[usize u32 u64 isize i32 i64].include?(t) && fields.map { |f| f[:type] } == [t, t]
    op = t.start_with?("u") ? "lt.u" : "lt.s"
    pt = rust_type_to_pathb(t, types)
    advance = "(wadd #{pt} %#{cur} (const #{pt} 1))"
  when /\A<core::slice::iter::Iter<(\w+)> as core::iter::traits::iterator::Iterator>::next\z/
    t = $1
    return unless payload[:type] == "&#{t}"
    return unless %w[u8 i8 u16 i16 u32 i32 u64 i64 usize isize f32 f64].include?(t)
    return unless fields[1][:type] == "*const #{t}" && types.dig(fields[0][:type], :fields, 0, :off) == 0
    op = "ne"
    pt = "(ptr #{rust_type_to_pathb(t, types)})"
    advance = "(offset %#{cur} #{type_size_align(t, types).first})"
  else
    return
  end
  return unless fields[0][:off] == 0
  uses = body.lines.grep(/\b#{dest}\b(?!@1 \.0)/).map(&:strip)
  return unless uses.size == 3 && uses.include?(switch.strip)
  return unless uses.any? { |ln| ln.start_with?("let #{dest}:") }

  label = "next_#{regi}"
  ptr = rust_type_to_pathb(receiver_ty, types)
  stmts << "(let %#{base} #{ptr} (load #{ptr} $\"#{receiver}\"))"
  stmts << "(let %#{cur} #{pt} (load #{pt} %#{base}))"
  stmts << "(let %#{end_addr} (ptr #{pt}) (offset %#{base} #{fields[1][:off]}))"
  stmts << "(let %#{limit} #{pt} (load #{pt} %#{end_addr}))"
  stmts << "(let %#{more} bool (#{op} #{pt} %#{cur} %#{limit}))"
  stmts << "(if %#{more} (then (goto #{label.inspect})) (else (goto #{arms[1].inspect})))"
  stmts << "(label #{label.inspect})"
  stmts << "(let %#{after} #{pt} #{advance})"
  stmts << "(store #{pt} %#{base} %#{after})"
  stmts << "(let %#{out} (ptr #{pt}) (offset $\"#{dest}\" #{variant[:off] + payload[:off]}))"
  stmts << "(store #{pt} %#{out} %#{cur})"
  stmts << "(goto #{arms[2].inspect})"
  regi + 7
end

def parse_fn_header(header)
  # (a header is parsed three times a build, and is the same header at the next build: the session's memo keeps the
  # parts, and each caller gets strings of its own)
  parts = memo_fetch(:fn_header, header) do
    header = header.strip
    m = header.match(/^(\S+?)\s*\((.*)\)\s*:\s*(.+)$/)
    name = pb_sym(m[1])
    name = "main" if name == "main#"
    name = "panic_impl" if name == "panic_impl#" || name.start_with?("panic_impl#")
    params_str = m[2]
    ret = m[3].strip
    ret = ret.sub(/\s*=.*$/, "").strip
    [name, params_str, ret]
  end
  parts.map(&:dup)
end

# The linkage attribute of a definition: weak without --linkage (the dump repeats functions of mrustc's gcc-built objects,
# whose strong definitions win), else the one of the C route's object.
def linkage_attr(name)
  return "(weak)" unless $linkage
  t = $linkage[name.gsub("__DOLLAR__", "$")]
  return "(static)" if t.nil? || t =~ /\A[a-z]\z/
  t == "V" || t == "W" ? "(weak)" : ""
end

# --borrow: whether NAME is a standard library function whose instance names one of the program's types (mem::swap::<W>):
# it is the library's, not one of the functions to check. A trait of the program implemented for a library type is the
# program's (`<Vec<i32> as bin::Trait>::f`).
def std_instance?(name)
  $std_instances ||= ($fn_path_map || {}).each_with_object({}) do |(path, fname), out|
    next if path.include?('"bin#"') && MonomirStd.program_impl?(MonomirStd.normalize(path))
    # (`<[T]>::first` and `<[T] as core::..>::index` too: a program implements nothing of a library's for a slice.)
    out[pb_sym(fname)] = true if path.match?(/\A(?:<?(?:&(?:'[#\w]+ )?(?:mut )?)?::"(?:core|alloc|std|hashbrown)-|<(?:& ?(?:mut )?)?\[|<str\b|<usize as ::"core-[\d_]+"::slice::index::SliceIndex)/) && !path.match?(/ as ::"bin#"::[^>]*>::/)
    # (and a library trait's for a scalar, `<i32 as Sum<i32>>::sum::<Map<.., closure>>`, but not `<i32 as Add<bin::W>>::add`)
    out[pb_sym(fname)] = true if path.match?(/\A<(?:[iuf]\d+|[iu]size|bool|char) as (?:(?!"bin#").)*?>::\w+(?:<.*)?\z/m)
    # (and the methods of a raw pointer, and an index's of a slice)
    out[pb_sym(fname)] = true if path.match?(/\A<\*(?:const|mut) .*>::\w+(?:<.*)?\z/m) && !path.include?(" as ::\"bin#\"")
    out[pb_sym(fname)] = true if path.match?(/\A<\S+ as ::"core-[^"]*"::slice::index::SliceIndex<\[.*\],?>>::\w+/m)
    # (and a reference to one of its own closures)
    out[pb_sym(fname)] = true if path.match?(/\A<&(?:'\S+ )?(?:mut )?::"(?:core|alloc|std)-.* as ::"core-[^"]*"::ops::function::Fn/m)
    # (and its impls for any closure, but for the closure's own Fn traits)
    out[pb_sym(fname)] = true if path.match?(/\A<(?:&(?:'\S+ )?(?:mut )?)?::"bin#"::(?:\w+::)*closure#[^ ]* (?:\/\*.*?\*\/ ?)?as /) && !path.match?(/\A<::"bin#"\S* as ::"core-[^"]*"::ops::function::Fn/)
  end
  $std_instances[name]
end

# --borrow: the checker's IR approximates some of what a function does, which is enough to check it and not enough to
# say what it computes: a container as one element, a slice without its indexes, a panic left out. What is lowered so
# is recorded here, for a reader of the values (--abstracted).
def abstracted(why)
  $abstracted_why ||= why if $borrow
end

def program_item?(name)
  return true if $iter_checked && $iter_checked[pb_sym(name)] # (a library function with a body from monomir-iter.rb)
  return false if $borrow && std_instance?(name)
  name.include?("D3bin") || name == "main" || name == "main#" || name.start_with?("panic_impl")
end

def static_type(name)
  return nil unless $statics_types
  $statics_types[name]
end

def local_type(name, locals, params)
  if name == "retval" || name == "$\"retval\""
    return $cur_ret
  end
  st = static_type(name)
  return st unless st.nil?
  t = locals[name]
  if t.nil? && name.start_with?("arg")
    i = name.sub("arg", "").to_i
    t = params[i] if i < params.size
  end
  t
end

def parse_place(expr)
  s = expr.strip
  s = s[1..-1].strip if s.start_with?("=")
  if !s.include?(".") && !s.include?("@") && !s.include?("[") && !(s.start_with?("(*") && s.end_with?(")"))
    return {root: s, derefs: 0, wrappers: EMPTY_OPS, inner: EMPTY_OPS, outer: EMPTY_OPS, ops: EMPTY_OPS}
  end
  events = []
  loop do
    m = s.match(/\A(.*)\.(\d+)\z/)
    if m
      events << {k: :field, idx: m[2].to_i}
      s = m[1].strip
      next
    end
    m = s.match(/\A(.*)@(\d+)\z/)
    if m
      events << {k: :downcast, idx: m[2].to_i}
      s = m[1].strip
      next
    end
    m = s.match(/\A(.*)\[([A-Za-z0-9_]+)\]\z/)
    if m
      events << {k: :index, idx: m[2].strip}
      s = m[1].strip
      next
    end
    if s.start_with?("(*") && s.end_with?(")")
      s = s[2..-2].strip
      events << {k: :deref}
      next
    end
    break
  end
  if events.empty?
    return {root: s, derefs: 0, wrappers: EMPTY_OPS, inner: EMPTY_OPS, outer: EMPTY_OPS, ops: EMPTY_OPS}
  end
  ops = events.reverse
  nderef = ops.count { |o| o[:k] == :deref }
  if nderef == 0
    return {root: s, derefs: 0, wrappers: ops, inner: ops, outer: EMPTY_OPS, ops: ops}
  end
  pre_deref = []
  post_deref = []
  seen_deref = false
  ops.each do |o|
    if o[:k] == :deref
      seen_deref = true
      next
    end
    if seen_deref
      post_deref << o
    else
      pre_deref << o
    end
  end
  {root: s, derefs: nderef, wrappers: pre_deref + post_deref, inner: pre_deref, outer: post_deref, ops: ops}
end

# The element type and the count of an array type "[T; N]" ([T, nil] for a slice "[T]"), nested brackets allowed;
# nil for any other type.
def array_parts(ty)
  ty = ty.strip
  return nil unless ty.start_with?("[") && ty.end_with?("]")
  body = ty[1...-1]
  depth = 0; semi = nil
  body.each_char.with_index do |c, i|
    depth += 1 if "[(<".include?(c)
    depth -= 1 if "])>".include?(c)
    semi = i if c == ";" && depth == 0
  end
  semi ? [body[0...semi].strip, body[semi + 1..].strip] : [body.strip, nil]
end

def type_deref_once(ty, types)
  ty = ty.strip
  m = ty.match(/^(?:&mut\s+|&move\s+|&\s*|\*const\s+|\*mut\s+|\*move\s+)(.+)$/)
  if m
    rest = m[1].strip
    if fat_rest?(rest, types)
      ap = array_parts(rest)
      return [ap[0], :slice_elem] if ap && ap[1].nil?
      # A struct whose last field is unsized (`&mut PolymorphicIter<[T]>`): the place is the struct, at the data pointer.
      return [rest, nil] if !$borrow && types[rest] && !types[rest][:fields].empty?
      return [nil, :fat]
    end
    return [rest, nil]
  end
  ap = array_parts(ty)
  return [ap[0], ap[1] ? :array_elem : :slice_elem] if ap
  [nil, nil]
end

def field_offset_and_type(ty, idx, types)
  ty = ty.strip
  if types.key?(ty)
    f = types[ty][:fields][idx]
    return [f[:off], f[:type]] if f
    return [idx * 8, nil]
  end
  if (ap = array_parts(ty))
    # An array or a slice: field N is element N (a constant index).
    inner = ap[0]
    es, _ = type_size_align(inner, types)
    return [idx * es, inner]
  end
  [idx * 8, nil]
end

def apply_wrapper_ty(cur, w, types)
  case w[:k]
  when :field
    _, ft = field_offset_and_type(cur || "", w[:idx], types)
    return nil if ft.nil?
    ft.strip
  when :downcast
    if cur && types.key?(cur)
      vf = types[cur][:fields][w[:idx]]
      return nil if vf.nil?
      vf[:type].strip
    else
      nil
    end
  when :index
    inner, _ = type_deref_once(cur || "", types)
    return nil if inner.nil?
    inner.strip
  end
end

def place_type(expr, types, locals, params)
  p = parse_place(expr)
  t = nil
  if p[:root].start_with?("STATIC_") || (p[:root] =~ /^[A-Z]/ && local_type(p[:root], locals, params).nil?)
    # A static: its declared type, when the dump has it.
    t = static_type(p[:root])
    return nil if t.nil?
  end
  t ||= local_type(p[:root], locals, params)
  return nil if t.nil?
  cur = t.strip
  (p[:ops] || p[:wrappers]).each do |w|
    if w[:k] == :deref
      inner, kind = type_deref_once(cur, types)
      return nil if inner.nil?
      # Through a slice pointer the place is the slice: an index or a field (a constant index) then gives an element.
      # (--borrow models a slice by its first element, scripts/monomir-std.rb: the place is that element there.)
      cur = kind == :slice_elem && cur !~ /\A\[/ && (!$borrow || $values) ?"[#{inner.strip}]" : inner.strip
    else
      cur = apply_wrapper_ty(cur, w, types)
      return nil if cur.nil?
    end
  end
  cur
end

def place_root_addr(root, types, locals, params, param_reg, stmts, regi)
  if root == "$\"retval\"" || root == "retval"
    return ["$\"retval\"", regi]
  end
  if static_type(root)
    return ["@\"#{pb_sym(root)}\"", regi]
  end
  known = locals.key?(root) || (root.start_with?("arg") && local_type(root, locals, params))
  unless known
    if root.match(/^[A-Z]/) && root.match(/^[A-Za-z0-9_]+$/)
      return ["@\"#{pb_sym(root)}\"", regi]
    end
  end
  ["$\"#{root}\"", regi]
end

def apply_wrapper_addr(addr, cur_ty, w, types, locals, params, stmts, regi)
  case w[:k]
  when :field
    off, ft = field_offset_and_type(cur_ty || "", w[:idx], types)
    if off != 0
      fpt = ft ? rust_type_to_pathb(ft, types) : "unsigned_long"
      r = regi; regi += 1
      stmts << "(let %#{r} (ptr #{fpt}) (offset #{addr} #{off}))"
      addr = "%#{r}"
    end
    [addr, ft, regi]
  when :downcast
    if cur_ty && types.key?(cur_ty)
      vf = types[cur_ty][:fields][w[:idx]]
      cur_ty = vf ? vf[:type].strip : nil
      # A variant need not start at 0: a #[repr(C, u8)] enum has its tag first and the variants after it.
      if vf && vf[:off] != 0
        r = regi; regi += 1
        stmts << "(let %#{r} (ptr #{rust_type_to_pathb(cur_ty, types)}) (offset #{addr} #{vf[:off]}))"
        addr = "%#{r}"
      end
      [addr, cur_ty, regi]
    else
      [addr, nil, regi]
    end
  when :index
    inner, _ = type_deref_once(cur_ty || "", types)
    if inner.nil? && cur_ty && !cur_ty.empty?
      inner = cur_ty.strip
    end
    es = 8
    ept = "unsigned_long"
    if inner
      es, _ = type_size_align(inner, types)
      ept = rust_type_to_pathb(inner, types)
    end
    idxv = w[:idx]
    irm = idxv.match(/^(\d+)$/)
    if irm
      off = irm[1].to_i * es
      if off != 0
        r = regi; regi += 1
        stmts << "(let %#{r} (ptr #{ept}) (offset #{addr} #{off}))"
        addr = "%#{r}"
      end
    else
      it = local_type(idxv, locals, params)
      ipt = it ? rust_type_to_pathb(it, types) : "unsigned_long"
      r0 = regi; regi += 1
      stmts << "(let %#{r0} #{ipt} (load #{ipt} $\"#{idxv}\"))"
      r2 = regi; regi += 1
      stmts << "(let %#{r2} (ptr #{ept}) (index #{addr} %#{r0} #{es}))"
      addr = "%#{r2}"
    end
    [addr, inner, regi]
  end
end

def place_addr(expr, types, locals, params, param_reg, stmts, regi, want_type = false)
  p = parse_place(expr)
  base, regi = place_root_addr(p[:root], types, locals, params, param_reg, stmts, regi)
  cur_ty = local_type(p[:root], locals, params)
  cur_ty = cur_ty.strip unless cur_ty.nil?
  addr = base
  addr_ty = cur_ty
  slice_elem = false
  elem_base = false
  (p[:ops] || p[:wrappers]).each do |w|
    if w[:k] == :deref
      $mut_derefs << addr if $mut_derefs && cur_ty.to_s.match?(/\A&(?:mut|move)\s/)
      inner, kind = type_deref_once(cur_ty || "", types)
      if inner.nil?
        r = regi; regi += 1
        stmts << "(let %#{r} (ptr unsigned_long) (load (ptr unsigned_long) #{addr}))"
        addr = "%#{r}"
        addr_ty = nil
        cur_ty = nil
      elsif kind == :slice_elem || kind == :array_elem
        et = inner
        es, _ = type_size_align(et, types)
        ept = rust_type_to_pathb(et, types)
        r = regi; regi += 1
        stmts << "(let %#{r} (ptr #{ept}) (load (ptr #{ept}) #{addr}))"
        addr = "%#{r}"
        addr_ty = et
        cur_ty = et
        slice_elem = $borrow && !$values && kind == :slice_elem
      else
        ipt = rust_type_to_pathb(inner, types)
        r = regi; regi += 1
        stmts << "(let %#{r} (ptr #{ipt}) (load (ptr #{ipt}) #{addr}))"
        addr = "%#{r}"
        addr_ty = inner
        cur_ty = inner
      end
    elsif slice_elem && w[:k] == :index
      # --borrow: a slice's elements are modelled by its first (scripts/monomir-std.rb, KEPT).
      slice_elem = false
    elsif elem_base && w[:k] == :field
      # A constant index into the slice or array the deref gave (a slice pattern's `(*s).1`): element N.
      es, _ = type_size_align(cur_ty, types)
      if w[:idx] * es != 0
        r = regi; regi += 1
        stmts << "(let %#{r} (ptr #{rust_type_to_pathb(cur_ty, types)}) (offset #{addr} #{w[:idx] * es}))"
        addr = "%#{r}"
      end
    else
      addr, cur_ty, regi = apply_wrapper_addr(addr, cur_ty, w, types, locals, params, stmts, regi)
      addr_ty = cur_ty
    end
    slice_elem = false unless w[:k] == :deref
    elem_base = w[:k] == :deref && (kind == :slice_elem || kind == :array_elem)
  end
  if want_type
    return [addr, addr_ty, regi]
  end
  [addr, regi]
end

# --borrow: PLACE is written, or borrowed as &mut. Where it is reached through a `&mut` stored in a place that may be borrowed
# (`w.r.x = 1`, w.r a `&mut S`), that is a mutation of the place that holds the reference: (through-mut ADDR) for each.
# BODY is the function's text; a local that it never borrows can have no loan.
def through_mut(place, body, types, locals, params, param_reg, stmts, regi)
  return regi unless place.include?("*")
  root = parse_place(place)[:root]
  only_local = place.count("*") == 1 && place.match?(/\(?\*#{root}\b/)
  return regi if only_local && !body.match?(/&(?:mut |move )?\(*#{root}\b/)
  $mut_derefs = []
  _, regi = place_addr(place, types, locals, params, param_reg, stmts, regi)
  found = $mut_derefs
  $mut_derefs = nil
  found.each { |addr| stmts << "(through-mut #{addr})" }
  regi
end

def place_load(expr, types, locals, params, param_reg, stmts, regi)
  addr, fty, regi = place_addr(expr, types, locals, params, param_reg, stmts, regi, true)
  pt = fty ? rust_type_to_pathb(fty, types) : "unsigned_long"
  if pt == "void" || fty == "()" || fty == "!"
    return ["(const unsigned_char 0)", "unsigned_char", regi]
  end
  if fty.nil?
    r = regi; regi += 1
    stmts << "(let %#{r} unsigned_long (load unsigned_long #{addr}))"
    return ["%#{r}", "unsigned_long", regi]
  end
  if pt.start_with?("(") && !pt.start_with?("(ptr") && !pt.start_with?("(fn")
    return [addr, pt, regi]
  end
  r = regi; regi += 1
  stmts << "(let %#{r} #{pt} (load #{pt} #{addr}))"
  ["%#{r}", pt, regi]
end

# asm! (scripts/monomir-asm.rb): each operand that is written has a cell of its own, which the block writes and which is
# copied to the place after it, so an operand may be read from one place and written to another, or be discarded. The next
# register, or nil, with nothing added, when the statement is not translated.
def emit_asm(line, types, locals, params, param_reg, stmts, regi, pathb_ret, ret)
  asm = MonomirAsm.parse(line)
  return nil unless asm

  scalar = lambda do |place|
    ty = place_type(place, types, locals, params)
    pt = ty && rust_type_to_pathb(ty, types)
    size = ty ? type_size_align(ty, types)[0] : 0
    pt && !pt.start_with?("(struct", "(array") && pt != "void" && [1, 2, 4, 8].include?(size) ? [pt, size] : nil
  end
  # The size of a place that is moved as bytes: a vector (__m128i), or a MaybeUninit of what a register holds.
  bytes = lambda do |place|
    ty = place == "RETURN" ? ($agg_ret ? ret : nil) : place_type(place, types, locals, params)
    pt = ty && rust_type_to_pathb(ty, types)
    size = pt && pt.start_with?("(struct") ? type_size_align(ty, types)[0] : 0
    [1, 2, 4, 8, 16, 32].include?(size) ? size : nil
  end
  before = stmts.size
  numbers = []
  operands = []
  clobbers = []
  results = []
  fail = lambda do
    stmts.pop(stmts.size - before)
    nil
  end
  asm[:params].each do |param|
    if param[:kind] == "const"
      numbers << operands.size
      operands << "(opnd imm \"i\" 8 (const long #{param[:value]}))"
      next
    elsif param[:kind] == "sym"
      name = pb_sym(param[:value])
      numbers << operands.size
      operands << "(opnd sym \"i\" 8 #{$statics_names && $statics_names.include?(param[:value]) ? "@" : "&"}\"#{name}\")"
      next
    elsif param[:clobber]
      numbers << nil
      clobbers << param[:code] if param[:code] && !MonomirAsm.vector?(param[:code])
      next
    end
    whole = (param[:input] && bytes.call(param[:input])) || (param[:output] && bytes.call(param[:output]))
    if whole
      # (both places then have the one type, but for a discarded one; a vector takes a vector register, and it alone)
      return fail.call if [param[:input], param[:output]].compact.any? { |place| bytes.call(place) != whole }
      return fail.call if whole > 8 && !MonomirAsm.vector?(param[:code])

      cell = "asmtmp#{($lit_slots ||= []).size}"
      $lit_slots << "(slot #{cell.inspect} (array #{[whole / 8, 1].max} unsigned_long) #{[whole, 8].max} 8)"
      if param[:input]
        from, regi = place_addr(param[:input], types, locals, params, param_reg, stmts, regi)
        stmts << "(copy #{whole} $#{cell.inspect} #{from})"
      end
      numbers << operands.size
      kind = param[:input].nil? ? "out" : param[:output] || whole > 8 ? "inout" : nil
      if kind
        operands << "(opnd #{kind} #{param[:code].inspect} #{whole} $#{cell.inspect})"
      else
        word = { 1 => "unsigned_char", 2 => "unsigned_short", 4 => "unsigned_int", 8 => "unsigned_long" }.fetch(whole)
        stmts << "(let %#{regi} #{word} (load #{word} $#{cell.inspect}))"
        operands << "(opnd in #{param[:code].inspect} #{whole} %#{regi})"
        regi += 1
      end
      results << [cell, param[:output], whole] if param[:output]
      next
    end
    input = output = nil
    if param[:input]
      pt = operand_pt(param[:input], types, locals, params)
      literal = param[:input].match?(/\A(?:[+-]?\d+ \w+|true|false|[+-]?0x\h\.\h*p[+-]?\d+ f\d+)\z/)
      size = literal ? { "f32" => 4, "u32" => 4, "i32" => 4, "u16" => 2, "i16" => 2, "u8" => 1, "i8" => 1, "true" => 1, "false" => 1 }.fetch(param[:input][/\w+\z/], 8) : (scalar.call(param[:input]) || [nil, 0])[1]
      return fail.call if pt.nil? || size == 0 || param[:input].match?(/ [iu]128\z/)

      input, regi = load_operand(param[:input], types, locals, params, param_reg, stmts, regi)
    end
    if param[:output]
      output = param[:output] == "RETURN" ? [pathb_ret, 0] : scalar.call(param[:output])
      return fail.call if output.nil? || output[0] == "void" || output[0].start_with?("(struct", "(array")
    end
    written = param[:dir] != "in" && (param[:output] || param[:input].nil?)
    # a fixed register's name stands for its 64 bits, and so does a discarded operand's cell
    numbers << operands.size
    if written
      out_size = output && output[1] > 0 ? output[1] : 8
      out_size = size if size && size > out_size
      cell = "asmtmp#{($lit_slots ||= []).size}"
      $lit_slots << "(slot #{cell.inspect} unsigned_long 8 8)"
      if input
        # (the cell is read whole when the types of the two places differ in size)
        stmts << "(store unsigned_long $#{cell.inspect} (const unsigned_long 0))" if size != out_size
        stmts << "(store #{pt} $#{cell.inspect} #{input})"
      end
      operands << "(opnd #{input ? "inout" : "out"} #{param[:code].inspect} #{out_size} $#{cell.inspect})"
      results << [cell, param[:output], output[0]] if param[:output]
    else
      operands << "(opnd in #{param[:code].inspect} #{size} #{input})"
    end
  end
  text = MonomirAsm.template(asm, numbers)
  return fail.call unless text

  stmts << "(asm-block \"#{text.unpack1("H*")}\" #{(operands + clobbers.map { |c| "(clobber #{c.inspect})" }).join(" ")})".sub(" )", ")")
  results.each do |cell, place, pt|
    if pt.is_a?(Integer)
      to = "$\"retval\""
      to, regi = place_addr(place, types, locals, params, param_reg, stmts, regi) unless place == "RETURN"
      stmts << "(copy #{pt} #{to} $#{cell.inspect})"
      next
    end
    value = regi
    regi += 1
    stmts << "(let %#{value} #{pt} (load #{pt} $#{cell.inspect}))"
    if place == "RETURN"
      $ret_reg = value
      stmts << "(store #{pt} $\"retval\" %#{value})"
    else
      regi = store_place(place, "%#{value}", pt, types, locals, params, param_reg, stmts, regi)
    end
  end
  regi
end

def store_place(expr, val, vty, types, locals, params, param_reg, stmts, regi)
  addr, fty, regi = place_addr(expr, types, locals, params, param_reg, stmts, regi, true)
  sz = 8
  if fty
    sz, _ = type_size_align(fty, types)
    sz = 1 if sz == 0
  end
  return regi if sz == 0
  pt = fty ? rust_type_to_pathb(fty, types) : (vty || "unsigned_long")
  return regi if pt == "void"
  if pt.start_with?("(") && !pt.start_with?("(ptr") && !pt.start_with?("(fn")
    stmts << "(copy #{sz} #{addr} #{val})"
  else
    vpt = vty ? rust_type_to_pathb(vty, types) : nil
    if vpt.nil? && val.to_s.match?(/^%/)
      vpt = nil
    end
    flt = ->(t) { t == "float" || t == "double" }
    if !vpt.nil? && vpt != pt && !vpt.start_with?("(") && !pt.start_with?("(")
      op = flt.(pt) && flt.(vpt) ? "fconv" : (flt.(pt) ? (vpt.include?("unsigned") ? "u2f" : "i2f") : (flt.(vpt) ? "cf2i" : "iconv"))
      r = regi; regi += 1
      stmts << "(let %#{r} #{pt} (#{op} #{pt} #{val}))"
      val = "%#{r}"
    elsif vpt.nil? && val.to_s.start_with?("%")
      vint = {"signed_char"=>8, "unsigned_char"=>8, "short"=>16, "unsigned_short"=>16, "int"=>32, "unsigned_int"=>32, "long"=>64, "unsigned_long"=>64, "bool"=>1}[pt]
      if vint && vint < 64
        r = regi; regi += 1
        stmts << "(let %#{r} #{pt} (iconv #{pt} #{val}))"
        val = "%#{r}"
      end
    end
    stmts << "(store #{pt} #{addr} #{val})"
  end
  regi
end

def unescape_mir(s)
  out = []
  i = 0
  n = s.bytesize
  while i < n
    c = s[i]
    if c == "\\"
      if i + 1 < n
        e = s[i+1]
        if e == "n"
          out << 10; i += 2; next
        elsif e == "t"
          out << 9; i += 2; next
        elsif e == "r"
          out << 13; i += 2; next
        elsif e == "\\" || e == "\""
          out << e.ord; i += 2; next
        elsif e == "x"
          if i + 3 < n
            out << s[i+2,2].to_i(16); i += 4; next
          end
        elsif e == "u" && i + 2 < n && s[i+2] == "{"
          j = s.index("}", i + 3)
          if j
            cp = s[i+3...j].to_i(16)
            if cp < 0x80
              out << cp
            elsif cp < 0x800
              out << (0xC0 | (cp >> 6)); out << (0x80 | (cp & 0x3F))
            elsif cp < 0x10000
              out << (0xE0 | (cp >> 12)); out << (0x80 | ((cp >> 6) & 0x3F)); out << (0x80 | (cp & 0x3F))
            else
              out << (0xF0 | (cp >> 18)); out << (0x80 | ((cp >> 12) & 0x3F)); out << (0x80 | ((cp >> 6) & 0x3F)); out << (0x80 | (cp & 0x3F))
            end
            i = j + 1; next
          end
        elsif e == "0"
          # mrustc writes a NUL as \0 and the digits after it as themselves (no octal escapes).
          out << 0; i += 2; next
        end
      end
      out << c.ord; i += 1
    else
      out << c.ord; i += 1
    end
  end
  out
end

def encode_pb_str(bytes)
  res = ""
  bytes.each do |b|
    if b == 10
      res << "\\n"
    elsif b == 34
      res << "\\\""
    elsif b == 92
      res << "\\\\"
    elsif b >= 32 && b <= 126
      res << b.chr
    else
      res << "\\%03o" % b
    end
  end
  res
end

def resolve_fn_item(expr)
  m = expr.strip.match(/^fn (.+)$/)
  return nil if m.nil?
  ($fn_path_map || {})[m[1].strip]
end

def pb_sym(name)
  name.gsub("$", "__DOLLAR__")
end

def abi_leaves(ty, types, base_off = 0)
  ty = ty.strip
  case ty
  when "i8", "u8", "bool" then return [[base_off, "b"]]
  when "i16", "u16" then return [[base_off, "h"]]
  when "i32", "u32", "f32", "char" then return [[base_off, ty == "f32" ? "s" : "w"]]
  when "i64", "u64", "f64", "isize", "usize" then return [[base_off, ty == "f64" ? "d" : "l"]]
  when "i128", "u128" then return [[base_off, "l"], [base_off + 8, "l"]]
  when "()", "!" then return []
  end
  if ty.start_with?("&") || ty.start_with?("*const") || ty.start_with?("*mut") || ty.start_with?("*move")
    rest = ty.sub(/^&mut\s+|^&move\s+|^&\s*|^\*const\s+|^\*mut\s+|^\*move\s+/, "")
    if fat_rest?(rest, types)
      return [[base_off, "l"], [base_off + 8, "l"]]
    end
    return [[base_off, "l"]]
  end
  if ty.start_with?("[") && ty.include?(";")
    inner, n = ty[1...-1].split(";", 2).map(&:strip)
    es, _ = type_size_align(inner, types)
    out = []
    n.to_i.times do |i|
      sub = abi_leaves(inner, types, base_off + i * es)
      return nil if sub.nil?
      out.concat(sub)
    end
    return out
  end
  if ty.start_with?("[") && ty.end_with?("]")
    return [[base_off, "l"], [base_off + 8, "l"]]
  end
  if ty.start_with?("fn")
    return [[base_off, "l"]]
  end
  if types.key?(ty)
    t = types[ty]
    return [] if t[:size] == 0
    return nil if t[:family] # (MonomirRecursive: a field may be the whole record)
    out = []
    t[:fields].each do |f|
      sub = abi_leaves(f[:type], types, base_off + f[:off])
      return nil if sub.nil?
      out.concat(sub)
    end
    return out
  end
  nil
end

def abi_shape(ty, types)
  ty = ty.strip
  sz, al = type_size_align(ty, types)
  return ["empty", nil] if sz == 0
  return ["memory", nil] if sz > 16
  leaves = abi_leaves(ty, types, 0)
  return ["memory", nil] if leaves.nil?
  leaves = leaves.sort_by(&:first)
  classes = []
  [0, 8].each do |base|
    chunk = leaves.select { |off, _| off >= base && off < base + 8 }
    if chunk.empty?
      classes << nil
      next
    end
    kinds = chunk.map(&:last).uniq
    if kinds.include?("d") || kinds.include?("s")
      if chunk.any? { |off, k| (k == "l" || k == "w" || k == "h" || k == "b") }
        return ["memory", nil]
      end
      classes << "sse"
    else
      classes << "int"
    end
  end
  if classes.all?(&:nil?)
    return ["empty", nil]
  end
  if classes.compact.size == 1 && sz <= 8
    k = leaves.first[1]
    return ["one", k]
  end
  ["two", classes]
end

def abi_form(ty, types)
  return nil if ty.nil?
  key = ty.strip
  return $abi_table[key] if $abi_table.key?(key)
  shape, extra = abi_shape(key, types)
  sz, al = type_size_align(key, types)
  al = 8 if al > 8
  al = 1 if al < 1
  form = nil
  if shape == "memory" || shape == "empty"
    form = "(#{shape})"
  else
    leaves = abi_leaves(key, types, 0)
    if leaves.nil? || leaves.empty?
      form = "(empty)"
    else
      by8 = {}
      leaves.each do |off, k|
        b = (off / 8) * 8
        by8[b] ||= []
        by8[b] << k
      end
      mem = false
      parts = []
      by8.keys.sort.each do |b|
        ks = by8[b].uniq
        has_fp = ks.any? { |k| k == "s" || k == "d" }
        has_int = ks.any? { |k| k == "l" || k == "w" || k == "h" || k == "b" }
        if has_fp && has_int
          mem = true
          break
        end
        rem = sz - b
        if has_fp
          k = rem >= 8 ? "d" : "s"
        else
          k = rem >= 8 ? "l" : (rem >= 4 ? "w" : (rem >= 2 ? "h" : "b"))
        end
        parts << "(leaf #{b} #{k})"
      end
      if mem
        form = "(memory)"
      else
        form = parts.join(" ")
      end
    end
  end
  $abi_table[key] = form
  form
end
# [Path B type, size in bytes] of an atomic intrinsic's element type: an integer, a bool or a (thin) pointer.
def atomic_scalar(ety, types)
  pt = rust_type_to_pathb(ety, types)
  pt = "unsigned_long" if pt.start_with?("(") && !pt.start_with?("(ptr ")
  sz, _ = type_size_align(ety, types)
  sz = 8 unless [1, 2, 4, 8].include?(sz)
  [pt, sz]
end

def note_fat(ty, types)
  return unless ty
  ty = ty.strip
  return unless ty.start_with?("&")
  rest = ty.sub(/^&mut\s+|^&move\s+|^&\s*/, "")
  return unless fat_rest?(rest, types)
  $fat_types[ty] = true
end

def mir_unescape_str(s)
  unescape_mir(s)
end

def parse_hex_float(s)
  m = s.strip.match(/^([+-]?)0x([0-9A-Fa-f]*)\.?([0-9A-Fa-f]*)p([+-]?\d+)$/)
  return nil if m.nil?
  sign = m[1] == "-" ? -1.0 : 1.0
  intpart = m[2].empty? ? 0 : m[2].to_i(16)
  fracpart = m[3]
  frac = 0.0
  fracpart.each_char.with_index do |c, i|
    frac += c.to_i(16) * (16.0 ** -(i + 1))
  end
  exp = m[4].to_i
  sign * (intpart + frac) * (2.0 ** exp)
end

def pb_const_for_rust(ty, val, types)
  pt = rust_type_to_pathb(ty, types)
  if (pt == "float" || pt == "double") && val.match?(/[xXp]/)
    f = parse_hex_float(val) || val.to_f
    if pt == "float"
      f = [f].pack("f").unpack("f")[0]
    end
    orig = val
    val = f.to_s
    val += ".0" if val.match?(/\A-?\d+\z/)
    # mrustc writes an infinity as 0x1.0p1024 (p128 for f32) and a NaN with a mantissa (0x1.8p1024); Path B reads
    # 1e999 and nan.
    if f.infinite? || f.nan?
      m = orig.match(/\.([0-9a-fA-F]*)p\+?(?:1024|128)\z/)
      nan = f.nan? || (m && !m[1].delete("0").empty?)
      val = nan ? "nan" : (f.positive? ? "1e999" : "-1e999")
    end
  end
  "(const #{pt} #{val})"
end

def materialize_str(bytes, stmts, regi, lines)
  n = bytes.size
  data_name = $literal_names[[:strlit, bytes]] ||= begin
    name = "strlit_#{MonomirSha256.hexdigest(bytes)}"
    lines << "(data #{name.inspect} (array #{n+1} (const char)) (string \"#{encode_pb_str(bytes)}\"))"
    name
  end
  $lit_slots ||= []
  slot = "strtmp#{$lit_slots.size}"
  $lit_slots << "(slot #{slot.inspect} (struct \"&str\") 16 8)"
  r1 = regi; regi += 1
  stmts << "(let %#{r1} (ptr (const char)) &\"#{data_name}\")"
  stmts << "(store (ptr (const char)) $\"#{slot}\" %#{r1})"
  r2 = regi; regi += 1
  stmts << "(let %#{r2} unsigned_long (const unsigned_long #{n}))"
  r3 = regi; regi += 1
  stmts << "(let %#{r3} (ptr unsigned_long) (offset $\"#{slot}\" 8))"
  stmts << "(store unsigned_long %#{r3} %#{r2})"
  ["$\"#{slot}\"", regi]
end

def materialize_bytes(bytes, stmts, regi, lines)
  n = bytes.size
  data_name = $literal_names[[:bytelit, bytes]] ||= begin
    name = "bytelit_#{MonomirSha256.hexdigest(bytes)}"
    lines << "(data #{name.inspect} (array #{n} unsigned_char) #{n == 0 ? "(zero 0 0)" : "(string \"#{encode_pb_str(bytes)}\")"})"
    name
  end
  r1 = regi; regi += 1
  stmts << "(let %#{r1} (ptr unsigned_char) &\"#{data_name}\")"
  ["%#{r1}", regi]
end

def materialize_i128(ty, val, stmts, regi, lines)
  lo, hi = split_i128(val, ty == "i128")
  $lit_slots ||= []
  slot = "i128tmp#{$lit_slots.size}"
  $lit_slots << "(slot #{slot.inspect} (struct \"#{ty}\") 16 8)"
  stmts << "(store unsigned_long $\"#{slot}\" (const unsigned_long #{lo}))"
  r = regi; regi += 1
  stmts << "(let %#{r} (ptr unsigned_long) (offset $\"#{slot}\" 8))"
  stmts << "(store unsigned_long %#{r} (const unsigned_long #{hi}))"
  ["$\"#{slot}\"", regi]
end

def load_operand(expr, types, locals, params, param_reg, stmts, regi)
  expr = expr.strip
  m = expr.match(/^([+-]?(?:\d+|0x[0-9A-Fa-f.]+p[+-]?\d+))\s+([A-Za-z0-9_]+)$/)
  if m
    val = m[1].sub(/^\+/, ""); ty = m[2]
    return [pb_const_for_rust(ty, val, types), regi]
  end
  if expr == "true"
    return ["(const bool 1)", regi]
  end
  if expr == "false"
    return ["(const bool 0)", regi]
  end
  v, pt, regi = place_load(expr, types, locals, params, param_reg, stmts, regi)
  [v, regi]
end

def operand_pt(expr, types, locals, params)
  expr = expr.strip
  m = expr.match(/^([+-]?\d+)\s+([A-Za-z0-9_]+)$/)
  if m
    return rust_type_to_pathb(m[2], types)
  end
  return "bool" if expr == "true" || expr == "false"
  pt = place_type(expr, types, locals, params)
  pt ? rust_type_to_pathb(pt, types) : nil
end

def coerce_to(ty, v, vpt, stmts, regi)
  return [v, regi] if vpt == ty
  if v.start_with?("(const")
    m = v.match(/^\(const \S+ (.+)\)$/)
    if m
      return ["(const #{ty} #{m[1]})", regi]
    end
    return [v, regi]
  end
  r = regi; regi += 1
  if (ty == "float" || ty == "double") != ((vpt || "").include?("float") || (vpt || "") == "double")
    if ty == "float" || ty == "double"
      op = (vpt || "").include?("unsigned") ? "u2f" : "i2f"
      stmts << "(let %#{r} #{ty} (#{op} #{ty} #{v}))"
    else
      stmts << "(let %#{r} #{ty} (cf2i #{ty} #{v}))"
    end
  else
    stmts << "(let %#{r} #{ty} (iconv #{ty} #{v}))"
  end
  ["%#{r}", regi]
end

# The abi-type of a zero-sized type of alignment ALIGN: mrustc's C struct of one char, aligned (its size is the alignment).
def zst_abi(align)
  a = [align.to_i, 1].max
  [a, [a, 8].min, "(leaf 0 b)"]
end

def const_int_value(expr)
  m = expr.strip.match(/^([+-]?\d+)\s+([A-Za-z0-9_]+)$/)
  return nil if m.nil?
  [m[1].sub(/^\+/, ""), m[2]]
end

def eval_binop128(op, lt, rt, l, r, signed, types, locals, params, param_reg, stmts, regi)
  ty = signed ? "(struct \"i128\")" : "(struct \"u128\")"
  load128 = lambda do |v, expr|
    if v.start_with?("$\"") || v.start_with?("%") || v.start_with?("@\"")
      r1 = regi; regi += 1
      stmts << "(let %#{r1} unsigned_long (load unsigned_long #{v}))"
      r2 = regi; regi += 1
      stmts << "(let %#{r2} (ptr unsigned_long) (offset #{v} 8))"
      r3 = regi; regi += 1
      stmts << "(let %#{r3} unsigned_long (load unsigned_long %#{r2}))"
      regi = r3 + 1
      ["%#{r1}", "%#{r3}"]
    else
      mc = expr.strip.match(/^([+-]?\d+)\s+(i128|u128)$/)
      if mc
        lo, hi = split_i128(mc[1], mc[2] == "i128")
        ["(const unsigned_long #{lo})", "(const unsigned_long #{hi})"]
      else
        ["(const unsigned_long 0)", "(const unsigned_long 0)"]
      end
    end
  end
  lloc, lhic = load128.call(lt, l)
  # A shift's amount is any integer: not loaded as a 128-bit value unless it is one.
  rpt128 = operand_pt(r, types, locals, params)
  rloc, rhic = (op == "<<" || op == ">>") && !(rpt128 || "").start_with?("(struct") ? [rt, "(const unsigned_long 0)"] : load128.call(rt, r)
  $lit_slots ||= []
  slot = "i128tmp#{$lit_slots.size}"
  $lit_slots << "(slot #{slot.inspect} #{ty} 16 8)"
  out = "$\"#{slot}\""
  # The address of a 128-bit operand (a constant is put in a slot of its own).
  addr128 = lambda do |v, lo, hi|
    next v if v.start_with?("$\"") || v.start_with?("%") || v.start_with?("@\"")
    s2 = "i128tmp#{$lit_slots.size}"
    $lit_slots << "(slot #{s2.inspect} #{ty} 16 8)"
    stmts << "(store unsigned_long $\"#{s2}\" #{lo})"
    ra = regi; regi += 1
    stmts << "(let %#{ra} (ptr unsigned_long) (offset $\"#{s2}\" 8))"
    stmts << "(store unsigned_long %#{ra} #{hi})"
    "$\"#{s2}\""
  end
  store_hi = lambda do |val|
    rh = regi; regi += 1
    stmts << "(let %#{rh} (ptr unsigned_long) (offset #{out} 8))"
    stmts << "(store unsigned_long %#{rh} #{val})"
  end
  case op
  when "+", "-"
    o = op == "+" ? "wadd" : "wsub"
    r1 = regi; regi += 1
    stmts << "(let %#{r1} unsigned_long (#{o} unsigned_long #{lloc} #{rloc}))"
    stmts << "(store unsigned_long #{out} %#{r1})"
    # The carry of the low halves (a sum below an operand), or the borrow (a difference above the minuend).
    carry = op == "+" ? "(lt.u unsigned_long %#{r1} #{lloc})" : "(lt.u unsigned_long #{lloc} %#{r1})"
    rc = regi; regi += 1
    stmts << "(let %#{rc} bool #{carry})"
    rc2 = regi; regi += 1
    stmts << "(let %#{rc2} unsigned_long (iconv unsigned_long %#{rc}))"
    r4 = regi; regi += 1
    stmts << "(let %#{r4} unsigned_long (#{o} unsigned_long #{lhic} #{rhic}))"
    r5 = regi; regi += 1
    stmts << "(let %#{r5} unsigned_long (#{o} unsigned_long %#{r4} %#{rc2}))"
    store_hi.call("%#{r5}")
  when "&", "|", "^"
    o = { "&" => "and", "|" => "or", "^" => "xor" }[op]
    r1 = regi; regi += 1
    stmts << "(let %#{r1} unsigned_long (#{o} unsigned_long #{lloc} #{rloc}))"
    stmts << "(store unsigned_long #{out} %#{r1})"
    r2 = regi; regi += 1
    stmts << "(let %#{r2} unsigned_long (#{o} unsigned_long #{lhic} #{rhic}))"
    store_hi.call("%#{r2}")
  when "*", "/", "%"
    # libgcc's helpers: an __int128 is passed and returned as two 64-bit integers, like the struct here.
    fn = case op
         when "*" then "__multi3"
         when "/" then signed ? "__divti3" : "__udivti3"
         else signed ? "__modti3" : "__umodti3"
         end
    la = addr128.call(lt, lloc, lhic)
    ra = addr128.call(rt, rloc, rhic)
    stmts << "(eval (call void &\"#{fn}\" (sret #{ty} #{out}) (byval #{ty} #{la}) (byval #{ty} #{ra})))"
  when "<<", ">>"
    fn = op == "<<" ? "__ashlti3" : (signed ? "__ashrti3" : "__lshrti3")
    la = addr128.call(lt, lloc, lhic)
    # The shift amount is an int (Rust has checked or masked it to 0..127); its low word if it is 128-bit itself.
    rpt = operand_pt(r, types, locals, params)
    if rpt && rpt.start_with?("(struct")
      amt = rloc
    else
      amt = rt
    end
    ri = regi; regi += 1
    stmts << "(let %#{ri} int (iconv int #{amt}))"
    stmts << "(eval (call void &\"#{fn}\" (sret #{ty} #{out}) (byval #{ty} #{la}) %#{ri}))"
  when "==", "!=", "<", "<=", ">", ">="
    cmp = case op
    when "==" then "eq"; when "!=" then "ne"
    when "<" then signed ? "lt.s" : "lt.u"
    when "<=" then signed ? "le.s" : "le.s"
    when ">" then signed ? "lt.s" : "lt.u"
    when ">=" then signed ? "le.s" : "le.s"
    end
    r1 = regi; regi += 1
    if op == "=="
      r2 = regi; regi += 1
      stmts << "(let %#{r2} bool (eq unsigned_long #{lloc} #{rloc}))"
      r3 = regi; regi += 1
      stmts << "(let %#{r3} bool (eq unsigned_long #{lhic} #{rhic}))"
      stmts << "(let %#{r1} bool (and bool %#{r2} %#{r3}))"
    elsif op == "!="
      r2 = regi; regi += 1
      stmts << "(let %#{r2} bool (ne unsigned_long #{lloc} #{rloc}))"
      r3 = regi; regi += 1
      stmts << "(let %#{r3} bool (ne unsigned_long #{lhic} #{rhic}))"
      stmts << "(let %#{r1} bool (or bool %#{r2} %#{r3}))"
    elsif op == "<" || op == ">"
      a_lo, a_hi, b_lo, b_hi = op == "<" ? [lloc, lhic, rloc, rhic] : [rloc, rhic, lloc, lhic]
      r2 = regi; regi += 1
      stmts << "(let %#{r2} bool (#{signed ? "lt.s" : "lt.u"} long #{a_hi} #{b_hi}))"
      r3 = regi; regi += 1
      stmts << "(let %#{r3} bool (eq unsigned_long #{a_hi} #{b_hi}))"
      r4 = regi; regi += 1
      stmts << "(let %#{r4} bool (lt.u unsigned_long #{a_lo} #{b_lo}))"
      r5 = regi; regi += 1
      stmts << "(let %#{r5} bool (and bool %#{r3} %#{r4}))"
      stmts << "(let %#{r1} bool (or bool %#{r2} %#{r5}))"
    else
      a_lo, a_hi, b_lo, b_hi = op == "<=" ? [lloc, lhic, rloc, rhic] : [rloc, rhic, lloc, lhic]
      r2 = regi; regi += 1
      stmts << "(let %#{r2} bool (#{signed ? "le.s" : "le.u"} long #{a_hi} #{b_hi}))"
      stmts << "(let %#{r1} bool %#{r2})" if false
      r3 = regi; regi += 1
      stmts << "(let %#{r3} bool (eq unsigned_long #{a_hi} #{b_hi}))"
      r4 = regi; regi += 1
      stmts << "(let %#{r4} bool (le.u unsigned_long #{a_lo} #{b_lo}))"
      r5 = regi; regi += 1
      stmts << "(let %#{r5} bool (and bool %#{r3} %#{r4}))"
      r6 = regi; regi += 1
      stmts << "(let %#{r6} bool (#{signed ? "lt.s" : "lt.u"} long #{a_hi} #{b_hi}))"
      stmts << "(let %#{r1} bool (or bool %#{r6} %#{r5}))"
    end
    return ["%#{r1}", "bool", regi]
  end
  [out, ty, regi]
end

def eval_binop(op, l, r, types, locals, params, param_reg, stmts, regi, hint_ty = nil)
  lt, regi = load_operand(l, types, locals, params, param_reg, stmts, regi)
  rt, regi = load_operand(r, types, locals, params, param_reg, stmts, regi)
  ty = hint_ty || "int"
  lc = const_int_value(l)
  rc = const_int_value(r)
  if hint_ty.nil? && (op == "<<" || op == ">>") && !lc && (lt2 = place_type(l, types, locals, params))
    ty = rust_type_to_pathb(lt2, types)
  elsif hint_ty.nil?
    if lc
      ty = rust_type_to_pathb(lc[1], types)
    elsif rc
      ty = rust_type_to_pathb(rc[1], types)
    elsif (fm = "#{l}\n#{r}".match(/^\S+\s+(f32|f64)$/))
      ty = rust_type_to_pathb(fm[1], types)   # a float literal operand
    else
      lt2 = place_type(l, types, locals, params)
      ty = rust_type_to_pathb(lt2, types) unless lt2.nil?
    end
  end
  if ty == "(struct \"i128\")" || ty == "(struct \"u128\")"
    return eval_binop128(op, lt, rt, l, r, ty.include?("i128"), types, locals, params, param_reg, stmts, regi)
  end
  lpt = operand_pt(l, types, locals, params)
  rpt = operand_pt(r, types, locals, params)
  lt, regi = coerce_to(ty, lt, lpt, stmts, regi)
  rt, regi = coerce_to(ty, rt, rpt, stmts, regi)
  unsigned = ty.include?("unsigned")
  is_float = ty == "float" || ty == "double"
  # Unsigned div/rem by constant: power-of-two shift/mask, or <=32-bit magic multiply.
  # 64-bit magic-mulhi expands one div into many ALU ops and regressed code size/runtime.
  if !is_float && unsigned && (op == "/" || op == "%") && (m = rt.match(/\A\(const \S+ (\d+)\)\z/))
    d = m[1].to_i
    bits = {"unsigned_char"=>8,"unsigned_short"=>16,"unsigned int"=>32,"unsigned_long"=>64}[ty]
    if bits && d > 0 && d < (1 << bits)
      if (d & (d - 1)) == 0
        shift = int_bit_length(d) - 1
        code = op == "/" ? "(cshr #{ty} #{lt} (const #{ty} #{shift}))" : "(and #{ty} #{lt} (const #{ty} #{d - 1}))"
        return [code, ty, regi]
      elsif bits <= 32
        wty = bits <= 8 ? "unsigned_short" : (bits <= 16 ? "unsigned int" : "unsigned_long")
        nc = ((1 << bits) - 1) - (((1 << bits) - 1) % d)
        p = bits - 1
        while (1 << p) < nc * (d - 1 - ((1 << p) - 1) % d)
          p += 1
        end
        mag = ((1 << p) + d - 1 - ((1 << p) - 1) % d) / d
        shift = p - bits
        if mag < (1 << bits)
          r1 = regi; regi += 1; stmts << "(let %#{r1} #{wty} (iconv #{wty} #{lt}))"
          r2 = regi; regi += 1; stmts << "(let %#{r2} #{wty} (wmul #{wty} %#{r1} (const #{wty} #{mag})))"
          r3 = regi; regi += 1; stmts << "(let %#{r3} #{wty} (cshr #{wty} %#{r2} (const #{wty} #{bits})))"
          r4 = regi; regi += 1; stmts << "(let %#{r4} #{ty} (iconv #{ty} %#{r3}))"
          q = r4
          if shift > 0
            r5 = regi; regi += 1; stmts << "(let %#{r5} #{ty} (cshr #{ty} %#{r4} (const #{ty} #{shift})))"
            q = r5
          end
        else
          mag2 = mag - (1 << bits)
          r1 = regi; regi += 1; stmts << "(let %#{r1} #{wty} (iconv #{wty} #{lt}))"
          r2 = regi; regi += 1; stmts << "(let %#{r2} #{wty} (wmul #{wty} %#{r1} (const #{wty} #{mag2})))"
          r3 = regi; regi += 1; stmts << "(let %#{r3} #{wty} (cshr #{wty} %#{r2} (const #{wty} #{bits})))"
          r4 = regi; regi += 1; stmts << "(let %#{r4} #{ty} (iconv #{ty} %#{r3}))"
          r5 = regi; regi += 1; stmts << "(let %#{r5} #{ty} (wsub #{ty} #{lt} %#{r4}))"
          r6 = regi; regi += 1; stmts << "(let %#{r6} #{ty} (cshr #{ty} %#{r5} (const #{ty} 1)))"
          r7 = regi; regi += 1; stmts << "(let %#{r7} #{ty} (wadd #{ty} %#{r6} %#{r4}))"
          q = r7
          sh2 = shift - 1
          if sh2 > 0
            r8 = regi; regi += 1; stmts << "(let %#{r8} #{ty} (cshr #{ty} %#{r7} (const #{ty} #{sh2})))"
            q = r8
          end
        end
        if op == "/"
          return ["%#{q}", ty, regi]
        else
          rq = regi; regi += 1; stmts << "(let %#{rq} #{ty} (wmul #{ty} %#{q} (const #{ty} #{d})))"
          rr = regi; regi += 1; stmts << "(let %#{rr} #{ty} (wsub #{ty} #{lt} %#{rq}))"
          return ["%#{rr}", ty, regi]
        end
      end
    end
  end
  code = case op
  when "+" then is_float ? "(fadd #{ty} #{lt} #{rt})" : "(wadd #{ty} #{lt} #{rt})"
  when "-" then is_float ? "(fsub #{ty} #{lt} #{rt})" : "(wsub #{ty} #{lt} #{rt})"
  when "*" then is_float ? "(fmul #{ty} #{lt} #{rt})" : "(wmul #{ty} #{lt} #{rt})"
  when "/" then is_float ? "(fdiv #{ty} #{lt} #{rt})" : "(cdiv #{ty} #{lt} #{rt})"
  when "%" then is_float ? "(call #{ty} &\"#{ty == "float" ? "fmodf" : "fmod"}\" #{lt} #{rt})" : "(crem #{ty} #{lt} #{rt})"
  when "&" then "(and #{ty} #{lt} #{rt})"
  when "|" then "(or #{ty} #{lt} #{rt})"
  when "^" then "(xor #{ty} #{lt} #{rt})"
  when "<<" then "(cshl #{ty} #{lt} #{rt})"
  when ">>" then "(cshr #{ty} #{lt} #{rt})"
  when "==" then "(eq #{ty} #{lt} #{rt})"
  when "!=" then "(ne #{ty} #{lt} #{rt})"
  when "<" then "(#{is_float ? "lt.f" : (unsigned ? "lt.u" : "lt.s")} #{ty} #{lt} #{rt})"
  when "<=" then "(#{is_float ? "le.f" : (unsigned ? "le.u" : "le.s")} #{ty} #{lt} #{rt})"
  when ">" then "(#{is_float ? "lt.f" : (unsigned ? "lt.u" : "lt.s")} #{ty} #{rt} #{lt})"
  when ">=" then "(#{is_float ? "le.f" : (unsigned ? "le.u" : "le.s")} #{ty} #{rt} #{lt})"
  end
  [code, ty, regi]
end

def eval_rvalue_operand(expr, types, locals, params, param_reg, stmts, regi, lines, hint_ty = nil)
  expr = expr.strip
  mc = expr.match(/^([+-]?\d+)\s+(i128|u128)$/)
  if mc
    return materialize_i128(mc[2], mc[1], stmts, regi, lines)
  end
  if expr.start_with?("fn ")
    mangled = resolve_fn_item(expr)
    if mangled.nil? && hint_ty && hint_ty.strip.start_with?("fn ")
      mangled = hint_ty.strip.sub(/^fn\s+/, "").split(/[\( ]/, 2)[0].strip
    end
    if mangled
      return ["&\"#{pb_sym(mangled)}\"", regi]
    end
  end
  if expr.start_with?('"') && expr.end_with?('"') && expr.length >= 2
    inner = expr[1...-1]
    bytes = unescape_mir(inner)
    return materialize_str(bytes, stmts, regi, lines)
  end
  if expr.start_with?('b"') && expr.end_with?('"') && expr.length >= 3
    inner = expr[2...-1]
    bytes = unescape_mir(inner)
    return materialize_bytes(bytes, stmts, regi, lines)
  end
  m = expr.match(/^UNIOP\s+(!|-)\s+(.+)$/)
  if m
    op = m[1]; v = m[2].strip
    vt, regi = load_operand(v, types, locals, params, param_reg, stmts, regi)
    pt = place_type(v, types, locals, params)
    ty = pt ? rust_type_to_pathb(pt, types) : "int"
    if ty == "(struct \"i128\")" || ty == "(struct \"u128\")"
      # 128-bit: !x is x ^ all ones, -x is 0 - x (the binop's 128-bit path; the result is a slot).
      sg = ty.include?("i128")
      ones = sg ? "-1 i128" : "#{(1 << 128) - 1} u128"
      zero = sg ? "0 i128" : "0 u128"
      out, _, regi = op == "!" ? eval_binop128("^", vt, "", v, ones, sg, types, locals, params, param_reg, stmts, regi) :
                                 eval_binop128("-", "", vt, zero, v, sg, types, locals, params, param_reg, stmts, regi)
      return [out, regi]
    end
    ty = "int" if ty.start_with?("(")
    if op == "!"
      return ["(not #{ty} #{vt})", regi]
    else
      if ty == "float" || ty == "double"
        return ["(fneg #{ty} #{vt})", regi]
      else
        return ["(wneg #{ty} #{vt})", regi]
      end
    end
  end
  m = expr.match(/^BINOP\s+(.+?)\s+(<=?|>=?|==|!=|<<|>>|[+\-*\/%&|^])\s+(.+)$/)
  if m
    code, ty, regi = eval_binop(m[2], m[1].strip, m[3].strip, types, locals, params, param_reg, stmts, regi, $binop_hint)
    $binop_ty = ty
    return [code, regi]
  end
  if expr.start_with?("ADDROF")
    target = expr.sub(/^ADDROF\s+/, "").strip
    if $statics_names && $statics_names.include?(target)
      return ["@\"#{pb_sym(target)}\"", regi]
    end
    return ["&\"#{pb_sym(target)}\"", regi]
  end
  if expr.start_with?("&mut ") || expr.start_with?("&move ") || expr.start_with?("&")
    place = expr.sub(/^&mut\s+|^&move\s+|^&\s*/, "").strip
    p = parse_place(place)
    if $borrow && p[:ops].size >= 1 && p[:ops].last[:k] == :deref
      wide, regi = wide_reborrow(expr, place, p, types, locals, params, param_reg, stmts, regi)
      return [wide, regi] if wide
    end
    if p[:ops].size >= 1 && p[:ops].first[:k] == :deref
      root_ty = local_type(p[:root], locals, params)
      if root_ty
        rt = root_ty.strip.sub(/^&(mut|move)?\s*|^\*(const|mut|move)\s+/, "").strip
        if fat_rest?(rt, types)
          res_ty = nil
          begin
            res_ty = place_type(expr, types, locals, params)
          rescue
            res_ty = nil
          end
          if res_ty.nil?
            begin
              res_ty = place_type(place, types, locals, params)
              res_ty = res_ty ? "&" + res_ty : nil
            rescue
              res_ty = nil
            end
            if res_ty.nil?
              cur2 = rt
              ok2 = true
              (p[:ops][1..] || []).each do |w|
                if w[:k] == :field
                  f = types[cur2] && types[cur2][:fields].find { |ff| ff[:off] == w[:idx] * 0 + w[:idx] }
                  f ||= begin
                    types[cur2] && types[cur2][:fields][w[:idx]]
                  rescue
                    nil
                  end
                  if f
                    cur2 = f[:type]
                  else
                    ok2 = false
                    break
                  end
                elsif w[:k] == :deref
                  inner, _ = type_deref_once(cur2, types)
                  if inner.nil?
                    ok2 = false
                    break
                  end
                  cur2 = inner
                else
                  ok2 = false
                  break
                end
              end
              res_ty = ok2 ? "&" + cur2 : nil
            end
          end
          if res_ty && fat_rest?(res_ty.sub(/^&(mut|move)?\s*|^\*(const|mut|move)\s+/, "").strip, types)
            daddr, regi = place_addr(place, types, locals, params, param_reg, stmts, regi)
            rroot, regi = place_addr(p[:root], types, locals, params, param_reg, stmts, regi)
            r1 = regi; regi += 1
            stmts << "(let %#{r1} (ptr unsigned_long) (offset #{rroot} 8))"
            r2 = regi; regi += 1
            stmts << "(let %#{r2} unsigned_long (load unsigned_long %#{r1}))"
            $lit_slots ||= []
            slot = "fattmp#{$lit_slots.size}"
            apt = rust_type_to_pathb(res_ty, types)
            $lit_slots << "(slot #{slot.inspect} #{apt} 16 8)"
            stmts << "(store unsigned_long $\"#{slot}\" #{daddr})"
            r3 = regi; regi += 1
            stmts << "(let %#{r3} (ptr unsigned_long) (offset $\"#{slot}\" 8))"
            stmts << "(store unsigned_long %#{r3} %#{r2})"
            return ["$\"#{slot}\"", regi]
          end
        end
      end
    end
    if p[:ops].size >= 1 && p[:ops].last[:k] == :deref
      prefix_ops = p[:ops][0...-1]
      cur = local_type(p[:root], locals, params)
      unless cur.nil?
        cur = cur.strip
        ok = true
        prefix_ops.each do |w|
          if w[:k] == :deref
            inner, _ = type_deref_once(cur, types)
            if inner.nil?
              ok = false
              break
            end
            cur = inner.strip
          else
            nc = apply_wrapper_ty(cur, w, types)
            if nc.nil?
              ok = false
              break
            end
            cur = nc
          end
        end
        prefix_str = p[:root]
        prefix_ops.each do |w|
          case w[:k]
          when :field then prefix_str = "#{prefix_str}.#{w[:idx]}"
          when :downcast then prefix_str = "#{prefix_str}@#{w[:idx]}"
          when :index then prefix_str = "#{prefix_str}[#{w[:idx]}]"
          when :deref then prefix_str = "(*#{prefix_str})"
          end
        end
        # An element of a slice behind a pointer (`&(*(*s)[i].0)`): place_type knows the deref of a slice pointer.
        if !ok && !$borrow && (pt = begin
          place_type(prefix_str, types, locals, params)
        rescue
          nil
        end)
          cur = pt.strip; ok = true
        end
        if ok
          rest = cur.sub(/^&mut\s+|^&move\s+|^&\s*|^\*const\s+|^\*mut\s+|^\*move\s+/, "")
          if cur != rest && fat_rest?(rest.strip, types)
            addr, regi = place_addr(prefix_str, types, locals, params, param_reg, stmts, regi)
            return [addr, regi]
          end
        end
      end
    end
    if $borrow
      loan = borrow_loan(expr, place, types, locals, params, stmts, regi, param_reg)
      return loan if loan
    end
    addr, regi = place_addr(place, types, locals, params, param_reg, stmts, regi)
    return [addr, regi]
  end
  load_operand(expr, types, locals, params, param_reg, stmts, regi)
end

# --borrow: `&place` and `&mut place` of a local place reached without a deref become
# (borrow (ptr T) "Ln" shared|exclusive PLACE), PLACE being the slot or a constant offset into it.
# Other borrows (through a deref, a dynamic index, of a static or a zero-sized place) stay plain
# addresses, which carry the provenance of the pointer they come from. A `&mut` that
# mir_two_phase_locals finds to be a call's receiver is two-phase instead of exclusive.
def borrow_loan(expr, place, types, locals, params, stmts, regi, param_reg = nil)
  p = parse_place(place)
  return nil unless locals.key?(p[:root]) || p[:root] =~ /^arg\d+$/
  ty = local_type(p[:root], locals, params)
  return nil unless ty
  ty = ty.strip
  if p[:ops].first && p[:ops].first[:k] == :deref && ty.start_with?("&") && p[:ops].drop(1).none? { |w| w[:k] == :deref }
    return reborrow_loan(expr, p, ty, types, stmts, regi)
  end
  if (at = p[:ops].rindex { |w| w[:k] == :deref }) && at > 0
    # `&mut (*w.r).f`: the reference is in memory.
    holder = {root: p[:root], ops: p[:ops][0...at]}
    prefix = place_text(holder)
    hty = begin
      place_type(prefix, types, locals, params)
    rescue StandardError
      nil
    end
    if hty && hty.strip.start_with?("&")
      load_from = lambda { |ri| place_addr(prefix, types, locals, params, param_reg, stmts, ri) }
      return reborrow_loan(expr, {root: nil, ops: p[:ops][at..-1]}, hty.strip, types, stmts, regi, load_from)
    end
  end
  off = 0
  p[:ops].each do |w|
    case w[:k]
    when :field
      o, ft = field_offset_and_type(ty, w[:idx], types)
      return nil unless ft
      off += o; ty = ft.strip
    when :downcast
      vf = types[ty] && types[ty][:fields][w[:idx]]
      return nil unless vf
      off += vf[:off]; ty = vf[:type].strip
    else
      return nil
    end
  end
  sz, _ = type_size_align(ty, types)
  return nil if sz == 0
  pt = rust_type_to_pathb(ty, types)
  kind = expr.start_with?("&mut ") || expr.start_with?("&move ") ? "exclusive" : "shared"
  kind = "two-phase" if kind == "exclusive" && $borrow_dst && $two_phase[$borrow_dst] == expr
  base = "$\"#{p[:root]}\""
  base = "(offset #{base} #{off})" if off != 0
  r = regi; regi += 1
  stmts << "(let %#{r} (ptr #{pt}) (borrow (ptr #{pt}) \"#{next_loan_id}\" #{kind} #{base}))"
  ["%#{r}", regi]
end

# --borrow: a program function's reference result gets a loan of its own, a reborrow of what the pointer
# holds: (reborrow (ptr T) "R<n>" KIND (parents any) %R (keeps "A" ...)), the loans kept being those of the
# arguments the signature lets the result borrow from (sig_result_sources). They stay borrowed while the
# result is used even where the pointer is not into them: `fn g<'b>(w: &'b mut W) -> &'b mut i32 { &mut
# w.r.x }` returns a borrow of what w.r refers to. FROM is where the call's statements start.
def reborrow_result(stmts, from, dest, name, args, types, locals, params, regi, held = [])
  return regi unless name && program_item?(name) && dest && dest =~ /\Avar\d+\z/
  ty = local_type(dest, locals, params).to_s.strip
  fields = MonomirStd.reference_fields(ty, types)
  return regi if fields.nil? || fields.empty?
  sources = sig_result_sources($sig_facts[name], args.size)
  return regi unless sources && !(sources.empty? && held.empty?)
  keeps = sources.flat_map { |i| (n = args[i].to_s[/\A(?:var|arg)\d+\z/]) ? reborrow_parent_set(n) : [] }.uniq
  return regi if keeps.empty? && held.empty?
  kept = ["keeps", *keeps.map(&:inspect), *held].join(' ')
  unless ty.start_with?("&")
    # A result that holds references (an Option<&mut T>, a struct): each is reborrowed in its place.
    at = (from...stmts.size).find { |i| stmts[i].start_with?("(eval (call void &\"#{name}\" ") }
    return regi unless at
    added = fields.flat_map do |off, ref|
      pt = rust_type_to_pathb(ref, types)
      $loan_n += 1
      place = local_place_text(dest, off)
      kind = ref.match?(/\A&(mut|move)\s/) ? "exclusive" : "shared"
      regi += 2
      ["(let %#{regi - 2} #{pt} (load #{pt} #{place}))",
       "(let %#{regi - 1} #{pt} (reborrow #{pt} \"R#{$loan_n}\" #{kind} (parents any) %#{regi - 2} (#{kept})))",
       "(store #{pt} #{place} %#{regi - 1})"]
    end
    stmts.insert(at + 1, *added)
    return regi
  end
  at = (from...stmts.size).find { |i| stmts[i].match?(/\A\(let %\S+ \(ptr .*\) \(call /) && stmts[i].include?("&\"#{name}\"") }
  return regi unless at
  reg = stmts[at][/\A\(let (%\S+) /, 1]
  pt = rust_type_to_pathb(ty, types)
  $loan_n += 1
  kind = ty.match?(/\A&(mut|move)\s/) ? "exclusive" : "shared"
  new = "%#{regi}"
  (at + 1...stmts.size).each { |i| stmts[i] = stmts[i].gsub(/#{reg}(?!\d)/) { new } }
  stmts.insert(at + 1, "(let #{new} #{pt} (reborrow #{pt} \"R#{$loan_n}\" #{kind} (parents any) #{reg} (#{kept})))")
  regi + 1
end

# --borrow: what a signature's lifetimes say of a call beyond its result's own sources (sig_result_sources), as rustc does
# whatever the body does. A reference held in what an argument refers to, or in a by-value argument, whose lifetime
# outlives one of the result's: `fn pick<'a>(w: &R<'a>, o: &'a i32) -> &'a i32` keeps what w.r borrows while the result is used.
# A `&mut` argument's type is invariant in its lifetimes: `fn put<'a>(v: &mut W<'a>, t: &'a i32)` may store t in *v, so *v
# holds t's loan from then on, stored or not. The statements for before the call, and what the result keeps (reborrow_result).
def sig_call_effects(name, args, dest, types, locals, params)
  f = sig_parts($sig_facts[name], args.size)
  return [[], []] unless f
  vars = args.map { |a| a.to_s[/\A(?:var|arg)\d+\z/] }
  tys = vars.map { |v| v && local_type(v, locals, params).to_s.strip }
  held = args.each_index.map { |i| tys[i] ? sig_refs(f[:args][i], tys[i], types) : [] }
  into = lambda { |lts, wanted| !lts.empty? && lts.all? { |l| sig_outlives(f[:where], wanted).include?(l) } }
  src = lambda do |i, refs|
    refs.map { |where, off, _lts| "(#{where} #{vars[i].inspect} #{off || 'all'})" }
  end
  after = [] # for the reborrow of the result (reborrow_result)
  result = sig_lifetimes(f[:ret])
  if dest && dest =~ /\Avar\d+\z/ && !result.empty?
    after = held.each_index.flat_map { |i| src.call(i, held[i].select { |w, off, lts| !(w == "at" && off == 0 && tys[i].start_with?("&")) && into.call(lts, result) }) }
  end
  before = []
  args.each_index do |i|
    next unless tys[i] && (inner = f[:args][i][/\A&'\S+ (?:mut|move) (.*)\z/m, 1] || (f[:args][i][/\A&'\S+ (.*)\z/m, 1] if tys[i].start_with?("&") && MonomirStd.shares_writes?(tys[i].sub(/\A&(?:mut |move )?\s*/, ""), types)))
    kept = sig_lifetimes(inner)
    next if kept.empty?
    from = held.each_index.flat_map { |j| j == i ? [] : src.call(j, held[j].select { |_w, _off, lts| kept.any? { |l| into.call(lts, [l]) } }) }
    next if from.empty?
    before << "(may-hold (behind #{vars[i].inspect}) #{from.join(' ')})"
    # A body can store through a `&Cell` what no summary tells: each reference in a cell may be any of these from then on.
    MonomirStd.cell_spots(tys[i], types).each { |off| before << "(may-hold (behind #{vars[i].inspect} #{off}) #{from.join(' ')})" }
  end
  [before, after]
end

# The arguments, result and bounds of a signature fact for NPARAMS parameters, or nil.
def sig_parts(sig, nparams)
  m = sig && sig.match(/\A\((.*)\) -> (.*?)(?: where (.*))?\z/m)
  return nil unless m
  args = sig_split(m[1])
  return nil unless args.size == nparams
  {args: args, ret: m[2], where: (m[3] || "").scan(/'([A-Za-z0-9_#]+): '([A-Za-z0-9_#]+)/)}
end

# The lifetimes a signature binds that a type names.
def sig_lifetimes(text)
  text.scan(/'([MI]\d+)\b/).flatten.uniq
end

# WANTED and the lifetimes that outlive one of them.
def sig_outlives(bounds, wanted)
  ok = wanted.dup
  loop do
    more = bounds.select { |a, b| ok.include?(b) && !ok.include?(a) }.map(&:first)
    return ok if more.empty?
    ok.concat(more)
  end
end

# The references in a value of the type TEXT (as in a signature; TY in the dump): [WHERE, offset or nil, lifetimes], WHERE being
# `at` for one in the value itself and `behind` for one in what the value refers to. Without an offset, any there.
def sig_refs(text, ty, types)
  if (m = text.match(/\A&'(\S+) (?:mut |move )?(.*)\z/m))
    return [] unless ty.start_with?("&")
    return (m[1].match?(/\A[MI]\d+\z/) ? [["at", 0, [m[1]]]] : []) +
           sig_fields(m[2], ty.sub(/\A&(?:mut |move )?/, ""), types).map { |off, lts| ["behind", off, lts] }
  end
  sig_fields(text, ty, types).map { |off, lts| ["at", off, lts] }
end

def sig_fields(text, ty, types)
  return [] if sig_lifetimes(text).empty?
  if (m = text.match(/\A&'(\S+) /))
    return m[1].match?(/\A[MI]\d+\z/) ? [[0, [m[1]]]] : []
  end
  all = [[nil, sig_lifetimes(text)]]
  m = text.match(/\A::"bin#"::((?:\w+::)*)(\w+)(?:<(.*)>)?(?:\/\*\S\*\/)?\z/m)
  rec = types[ty.strip]
  return all unless m && $hir_src && rec && !rec[:tag] && !rec[:family]
  given = sig_split(m[3].to_s).map { |a| a[/\A'(\S+)\z/, 1] }
  return all if given.any?(&:nil?) # type parameters too
  defs = $hir_src.scan(/^\s*struct #{m[2]}(?:<[^\n]*>)?\n(?:\s*where [^\n]*\n)?\s*\{\n(.*?)^\s*\}/m)
  return all unless defs.size == 1
  fields = defs[0][0].lines.map { |l| l[/\A\s*(?:pub(?:\([^)]*\))? )?\w+: (.*),\s*\z/, 1] }
  return all unless fields.none?(&:nil?) && fields.size == rec[:fields].size
  fields.each_with_index.flat_map do |t, i|
    t = t.gsub(/'I(\d+)\b/) { "'" + (given[$1.to_i] || "none") }
    sig_fields(t, rec[:fields][i][:type].strip, types).map { |off, lts| [off && off + rec[:fields][i][:off], lts] }
  end
end

# --borrow: whether `SWITCH PLACE { TARGETS }` is mrustc's drop of what is left of a partly moved enum: from its targets on,
# the blocks only drop parts of PLACE and switch on them, up to the one block (or return) where all paths go on. Its read of
# the tag is then no use of the value, whose moved part may hold the tag's bytes.
def drop_switch?(place, targets, blocks)
  dropped = false
  exits = []
  seen = []
  work = targets.map(&:to_i)
  until work.empty?
    t = work.pop
    next if seen.include?(t)
    seen << t
    *drops, last = (blocks[t] || blocks[t.to_s] || "").lines.map(&:strip).reject(&:empty?)
    onward = case last
             when "RETURN" then []
             when /\AGOTO (\d+)\z/ then [$1.to_i]
             when /\ASWITCH (.+) \{ ([^}]*) \}\z/ then $1.start_with?("#{place}@") ? $2.split(",").map(&:strip).reject(&:empty?).map(&:to_i) : nil
             end
    if onward.nil? || !drops.all? { |l| l.start_with?("DROP #{place}@") }
      exits << t
      next
    end
    dropped = true unless drops.empty?
    exits << "RETURN" if onward.empty?
    work.concat(onward)
  end
  dropped && exits.uniq.size == 1
end

# --borrow: the MIR text of the place P (parse_place's reverse).
def place_text(p)
  p[:ops].reduce(p[:root]) do |s, w|
    case w[:k]
    when :field then "#{s}.#{w[:idx]}"
    when :downcast then "#{s}@#{w[:idx]}"
    when :index then "#{s}[#{w[:idx]}]"
    else "(*#{s})"
    end
  end
end

# --borrow: the id of the loan being made. The one borrow that a reference local is ever assigned
# (mir_reborrow_parents) has the id that reborrows through the local name as their parent.
def next_loan_id
  id = $borrow_dst && $reborrow_parents[$borrow_dst]
  if id && !id.start_with?("*")
    $loans_made[id] = true
    return id
  end
  if $borrow_dst && $reborrow_defs.key?($borrow_dst)
    $reborrow_defs[$borrow_dst] += 1
    return "#{loan_name($borrow_dst)}.#{$reborrow_defs[$borrow_dst]}"
  end
  $loan_n += 1
  "L#{$loan_n}"
end

# --borrow: the name of the loans that the borrows assigned to a reference local or parameter make.
def loan_name(n)
  n.sub("var", "V").sub("arg", "A")
end

# --borrow: `&(*r).f` and `&mut (*r).f`, a borrow through the reference R (fields and enum variants
# after the deref), become (reborrow (ptr T) "ID" shared|exclusive|two-phase "PARENT" ADDR): a loan of the
# place that is a child of the loan R holds (pathb-borrowck.md, "Parent/child reborrows"), so two
# `&mut s.x` through one `&mut S` conflict as in rustc (E0499), where a plain address would carry only
# R's own loan. PARENT is known when R is a reference parameter that is never assigned (its
# argument region, "*%N") or a local whose one assignment is a borrow (mir_reborrow_parents). For any other
# reference local or parameter the form lists the loans it may hold (reborrow_parent_set). A
# shared reborrow through a `&T` cannot conflict with anything the `&T` allows, and stays a plain
# address, as does any borrow through another reference. A two-phase receiver's is two-phase.
def reborrow_loan(expr, p, ty, types, stmts, regi, load_from = nil)
  parent = $reborrow_parents[p[:root]]
  several = parent || load_from ? [] : reborrow_parent_set(p[:root])
  mutable = expr.start_with?("&mut ") || expr.start_with?("&move ")
  return nil if !mutable && !ty.match?(/\A&(mut|move)\s/)
  kind = !mutable ? 'shared' : $borrow_dst && $two_phase[$borrow_dst] == expr ? 'two-phase' : 'exclusive'
  ty = ty.sub(/\A&(mut\s+|move\s+)?/, "").strip
  return nil if fat_rest?(ty, types)
  base_pt = rust_type_to_pathb(ty, types)
  off = 0
  p[:ops].drop(1).each do |w|
    case w[:k]
    when :field
      o, ft = field_offset_and_type(ty, w[:idx], types)
      return nil unless ft
      off += o; ty = ft.strip
    when :downcast
      vf = types[ty] && types[ty][:tag] && types[ty][:fields][w[:idx]]
      return nil unless vf
      off += vf[:off]; ty = vf[:type].strip
    else
      return nil
    end
  end
  sz, _ = type_size_align(ty, types)
  return nil if sz == 0 || base_pt == "void"
  pt = rust_type_to_pathb(ty, types)
  return nil if pt == "void"
  from = "$\"#{p[:root]}\""
  from, regi = load_from.call(regi) if load_from
  r = regi; regi += 1
  stmts << "(let %#{r} (ptr #{base_pt}) (load (ptr #{base_pt}) #{from}))"
  src = off == 0 ? "%#{r}" : "(offset %#{r} #{off})"
  r2 = regi; regi += 1
  plain = "(let %#{r2} (ptr #{pt}) #{src})"
  names = parent ? parent.inspect : "(parents #{(several.map(&:inspect) + ["any"]).join(' ')})"
  stmts << "(let %#{r2} (ptr #{pt}) (reborrow (ptr #{pt}) \"#{next_loan_id}\" #{kind} #{names} #{src}))"
  $reborrow_sites << [stmts.last, parent, plain] if parent
  ["%#{r2}", regi]
end

# --borrow: `&(*P)` where P is a slice or str reference: its two words, with a loan of its own as reborrow_loan's. Returns
# [the address of a temporary that holds them, the next register], or [nil, REGI] when P is not one.
def wide_reborrow(expr, place, p, types, locals, params, param_reg, stmts, regi)
  from = place.start_with?("(*") && place.end_with?(")") ? place[2...-1].strip : nil
  ty = begin
    from && place_type(from, types, locals, params)
  rescue StandardError
    nil
  end
  fe = ty && MonomirStd.fat_elem(ty, types)
  return [nil, regi] unless fe
  addr, regi = place_addr(from, types, locals, params, param_reg, stmts, regi)
  slot = "fattmp#{$lit_slots.size}"
  mutable = expr.start_with?("&mut ") || expr.start_with?("&move ")
  $lit_slots << "(slot #{slot.inspect} (struct #{ty.strip.inspect}) 16 8)"
  stmts << "(let %#{regi} (ptr #{fe}) (load (ptr #{fe}) #{addr}))"
  value = "%#{regi}"
  regi += 1
  if mutable || ty.strip.match?(/\A&(mut|move)\s/)
    root = p[:ops].size == 1 ? p[:root] : nil
    parent = root && $reborrow_parents[root]
    several = parent || root.nil? ? [] : reborrow_parent_set(root)
    kind = !mutable ? "shared" : $borrow_dst && $two_phase[$borrow_dst] == expr ? "two-phase" : "exclusive"
    names = parent ? parent.inspect : "(parents #{(several.map(&:inspect) + ["any"]).join(' ')})"
    stmts << "(let %#{regi} (ptr #{fe}) (reborrow (ptr #{fe}) \"#{next_loan_id}\" #{kind} #{names} #{value}))"
    $reborrow_sites << [stmts.last, parent, "(let %#{regi} (ptr #{fe}) #{value})"] if parent
    value = "%#{regi}"
    regi += 1
  end
  stmts << "(let %#{regi} (ptr unsigned_long) (offset #{addr} 8))"
  stmts << "(let %#{regi + 1} unsigned_long (load unsigned_long %#{regi}))"
  # The temporary lives for the one statement that copies it out: its loan must not outlive that.
  stmts << "(decl $\"#{slot}\" val)"
  ($stmt_temps ||= []) << slot
  stmts << "(store (ptr #{fe}) $\"#{slot}\" #{value})"
  stmts << "(let %#{regi + 2} (ptr unsigned_long) (offset $\"#{slot}\" 8))"
  stmts << "(store unsigned_long %#{regi + 2} %#{regi + 1})"
  ["$\"#{slot}\"", regi + 3]
end

# --borrow: the elements of a parenthesised list of Rust types as mrustc prints them, split at its
# top-level commas (`<...>`, `(...)` and `[...]` nest; the `>` of a `->` does not close anything).
def sig_split(text)
  out = []
  depth = 0
  cur = +""
  i = 0
  while i < text.length
    c = text[i]
    if c == "-" && text[i + 1] == ">"
      cur << "->"; i += 2; next
    end
    depth += 1 if "<([".include?(c)
    depth -= 1 if ">)]".include?(c)
    if c == "," && depth == 0
      out << cur.strip; cur = +""
    else
      cur << c
    end
    i += 1
  end
  out << cur.strip unless cur.strip.empty?
  out
end

# --borrow: the indexes of the parameters that a function's reference result may borrow from, by
# its signature SIG (a `SIG (ARGS) -> RET [where 'x: 'y, ...]` fact): the references whose own lifetime
# is one of the result's type, one that outlives it by a declared bound (transitively), or 'static. A
# lifetime further inside a parameter's type (`w: &R<'a>`) is that of what the parameter holds, not of
# the parameter: the result may outlive the borrow of w. nil when the result names no
# lifetimes, or the fact is missing or does not match the function (a generic signature has none).
def sig_result_sources(sig, nparams)
  return nil unless sig
  m = sig.match(/\A\((.*)\) -> (.*?)(?: where (.*))?\z/m)
  return nil unless m
  args = sig_split(m[1])
  return nil unless args.size == nparams
  lifetimes = lambda { |t| t.scan(/'([A-Za-z0-9_#]+)/).flatten.uniq }
  result = lifetimes.call(m[2])
  # Only lifetimes the signature binds or 'static: an erased or inferred one says nothing.
  return nil if result.empty? || result.any? { |l| l !~ /\A(?:[MI]\d+|static)\z/ }
  outlives = (m[3] || "").scan(/'([A-Za-z0-9_#]+): '([A-Za-z0-9_#]+)/)
  ok = result.dup
  loop do
    more = outlives.select { |a, b| ok.include?(b) && !ok.include?(a) }.map(&:first)
    break if more.empty?
    ok.concat(more)
  end
  ok << "static"
  args.each_index.select { |i| (l = args[i][/\A&'([A-Za-z0-9_#]+)/, 1]) && ok.include?(l) }
end

# --borrow: the loans that reborrows through a reference name as their parent, local => id. A
# reference parameter that the body never assigns, and whose own address it never takes mutably,
# holds its argument's loan throughout: the region "*%N" of its register. A reference local with one
# assignment in the function, a borrow, holds that borrow's loan, "V<n>" (next_loan_id).
def mir_reborrow_parents(blocks, params, param_reg, locals, types)
  text = blocks.values.join("\n")
  taken = lambda { |n| text.match?(/&mut #{n}[;,) ]/) }
  parents = {}
  params.each_with_index do |t, i|
    next unless t.strip.start_with?("&") && param_reg[i] && !MonomirStd.fat_elem(t, types)
    next if text.match?(/^\s*(?:ASSIGN|CALL) arg#{i} = /) || taken.call("arg#{i}")
    parents["arg#{i}"] = "*%#{param_reg[i]}"
  end
  locals.each do |n, t|
    next unless n =~ /\Avar(\d+)\z/ && t.strip.start_with?("&")
    num = $1
    defs = text.scan(/^\s*(?:ASSIGN|CALL) #{n} = [^\n]*/)
    next unless defs.size == 1 && defs[0].match?(/^\s*ASSIGN #{n} = &/) && !taken.call(n)
    parents[n] = "V#{num}"
  end
  parents
end

# --borrow: the assignments of the reference locals and parameters, name => [right-hand side...], and
# in $reborrow_defs the names that more than one loan may reach, name => 0 (a count of the borrows made
# so far, next_loan_id). Slice and str references are left out.
def mir_reference_defs(blocks, params, locals, types)
  defs = {}
  (params.each_with_index.map { |t, i| ["arg#{i}", t] } + locals.to_a).each do |n, t|
    defs[n] = [] if t.strip.start_with?("&") && !MonomirStd.fat_elem(t, types)
  end
  blocks.each_value do |text|
    text.scan(/^\s*(ASSIGN|CALL) ((?:var|arg)\d+) = ([^\n]*)/) do |op, n, rhs|
      defs[n] << [op, rhs.strip.sub(/;\z/, "")] if defs.key?(n)
    end
  end
  $reborrow_defs = {}
  defs.each_key { |n| $reborrow_defs[n] = 0 unless $reborrow_parents.key?(n) }
  defs
end

# --borrow: the loans that the reference N may hold, for a reborrow through it (the checker's `parents`):
# a parameter's region, the loan of each borrow assigned to it, those of a reference copied to it, and
# those of the reference arguments of a call whose result it is. The checker takes the one the pointer
# holds where the reborrow is made, and a loan left out here (a reference loaded from memory) only
# leaves that reborrow a plain address.
def reborrow_parent_set(n, seen = [])
  return [$reborrow_parents[n]] if $reborrow_parents.key?(n)
  return [] if seen.include?(n) || !$reference_defs.key?(n)
  out = []
  out << "*%#{$param_reg[n[3..-1].to_i]}" if n.start_with?("arg") && $param_reg[n[3..-1].to_i]
  borrows = 0
  $reference_defs[n].each do |op, rhs|
    if op == "CALL"
      args = rhs[/\((.*)\) goto/, 1] || ""
      args.scan(/\b(?:var|arg)\d+\b/).uniq.each { |a| out.concat(reborrow_parent_set(a, seen + [n])) }
    elsif rhs.start_with?("&")
      borrows += 1
      out << "#{loan_name(n)}.#{borrows}"
    elsif (m = rhs.match(/\A=((?:var|arg)\d+)\z/))
      out.concat(reborrow_parent_set(m[1], seen + [n]))
    end
  end
  out.uniq
end

# --borrow: a reborrow whose parent local turned out to hold no loan (its borrow stayed a plain
# address) is that address too.
def settle_reborrows(stmts)
  $reborrow_sites.each do |text, parent, plain|
    next if parent.start_with?("*") || $loans_made[parent]
    stmts.map! { |s| s.include?(text) ? s.sub(text) { plain } : s }
  end
end

# Match simple, top-level call statements in a unique function body. Require
# one AST site per MIR call, in straight-line order. On ambiguous syntax keep
# the conservative name-based exclusion for explicit mutable arguments.
def ast_method_receivers(name, method, lines)
  path = $fn_path_map.key(name)
  return [] unless path && (m = path.match(/\A::"bin#"::(\w+)\z/))
  bodies = $ast_src.scan(/^fn #{m[1]}\([^\n]*\n\{\n(.*?)^\}/m)
  return [] unless bodies.size == 1
  return [] if lines.any? { |ln| ln.match?(/^(?:IF|SWITCH|GOTO)/) }
  sites = bodies[0][0].lines.grep(/\b#{method}\s*(?:\/\*.*?\*\/)?\(/)
  calls = lines.grep(/^CALL .* = ZR\w*#{method.length}#{method}0g\(/)
  return [] unless sites.size == calls.size
  sites.zip(calls).filter_map do |site, call|
    next unless site.match?(/^    \w+\/\*v:Var\(\d+\)\[[^*]*\]\*\/\.#{method}\(/)
    next unless site.scan(/\b#{method}\b/).size == 1
    call
  end
end

# Rust ends the storage of the locals of a scope in the reverse order of their declarations, among their drops. mrustc
# emits the drops first and then one SCOPEEND, so that a value dropped there could use a local that is gone by then (one
# declared later that needs no drop). Ends those locals before the drop. CONTENT is a block's text.
def mir_scope_order(content)
  return content unless content.include?("SCOPEEND") && content.include?("DROP")
  out = []
  run = []
  content.lines.each do |line|
    text = line.strip
    if text.start_with?("DROP ")
      run << line
      next
    end
    if text.start_with?("SCOPEEND") && !run.empty?
      ends = text.sub(/;$/, "").split.drop(1)
      dropped = run.map { |d| d[/\bvar\d+/] }
      run.each_with_index do |d, i|
        if dropped[i] && ends.include?(dropped[i])
          at = dropped[i][3..].to_i
          later = dropped.drop(i)
          early = ends.select { |v| !later.include?(v) && v.start_with?("var") && v[3..].to_i > at }
          out << "\t\tSCOPEEND #{early.join(' ')};\n" unless early.empty?
          ends -= early
        end
        out << d
      end
      run = []
      out << "\t\tSCOPEEND #{ends.join(' ')};\n" unless ends.empty?
      next
    end
    out.concat(run)
    run = []
    out << line
  end
  out.concat(run)
  out.join
end

# IndexMut takes its receiver exclusively before evaluating the index.
# mrustc emits the receiver after the index. For a straight-line chain of
# index temporaries, move the borrow back to the first input in that same
# temporary scope. A separately bound index has a different scope.
def mir_index_borrows(blocks)
  return [] unless blocks.values.any? { |body| body.include?("9index_mut0g") }
  exclusive = []
  ends = {}
  preds = Hash.new { |h, k| h[k] = [] }
  blocks.each do |b, body|
    mir_successors(body).each { |to| preds[to] << b }
    body.each_line do |line|
      next unless line.strip.start_with?("SCOPEEND ")
      line.scan(/var\d+/).each { |v| ends[v] = line }
    end
  end
  blocks.each do |b, body|
    call = body.match(/CALL .* = ZR\w*8IndexMut\w*9index_mut0g\((var\d+), (var\d+), /)
    next unless call
    receiver, index = call.captures
    scope = ends[receiver]
    next unless scope && ends[index].equal?(scope)
    borrow = body.lines.find { |l| l.strip.match?(/^ASSIGN #{receiver} = &mut var\d+;$/) }
    next unless borrow
    needed = [index]
    seen = []
    current = b
    first = nil
    while current && !seen.include?(current) && !needed.empty?
      seen << current
      blocks[current].lines.reverse_each do |line|
        defn = line.match(/(?:CALL|ASSIGN) (var\d+) = (.*)/)
        next unless defn && needed.delete(defn[1])
        first = [current, line]
        needed |= defn[2].scan(/\bvar\d+\b/).select { |v| ends[v].equal?(scope) }
      end
      break unless preds[current].one?
      prev = preds[current].first
      break unless blocks[prev].match?(/goto #{current} else /)
      current = prev
    end
    next unless first && needed.empty?
    at, line = first
    # An explicit method call already evaluates its receiver first.
    next if at == b && body.index(borrow) < body.index(line)
    exclusive << receiver
    blocks[b] = body.sub(borrow, "")
    blocks[at] = blocks[at].sub(line) { borrow + line }
  end
  exclusive
end

# --borrow: the locals that hold a `&mut` of a place only to pass it as the first argument of a call,
# local => the borrow. This is the shape of an autoref'd method receiver (`c.set(c.get() + 1)`) and of
# an overloaded compound assignment's left side (`c += c.get()`), which rustc makes two-phase: the
# local is assigned once, from `&mut PLACE`, and its one other mention is as the first argument of a
# call to a path. A user's `&mut` variable does not match, since mrustc passes it as a reborrow
# `&mut (*varN)`. An explicit `&mut x` first argument (`set(&mut c, ..)`) or receiver does match, and
# rustc does not make it two-phase. With MRUSTC_MMIR_BORROW_FACTS the dump marks each autoref
# (`TWOPHASE varN;`), and only a marked local is found. Without those facts the MIR and the HIR have
# lost the difference, so the AST identifies explicit calls, and where individual sites cannot be
# matched, all calls of that name are excluded.
# The checker makes these loans two-phase: shared until the
# call, exclusive from there.
def mir_two_phase_locals(blocks, name, exclusive)
  return {} unless $ast_src || $copy_facts
  $explicit_mut_callees ||= ast_explicit_mut_callees($ast_src) unless $copy_facts
  lines = blocks.values.flat_map { |c| c.lines.map(&:strip) }.reject { |l| l.empty? || l.start_with?("SCOPEEND") }
  found = {}
  lines.each do |ln|
    m = ln.match(/^ASSIGN (var\d+) = (&mut [^;]+);$/)
    next unless m
    v = m[1]
    uses = lines.select { |l| l =~ /\b#{v}\b/ }
    next unless uses.length == 2 && uses.count(ln) == 1
    call = (uses - [ln])[0]
    c = call.match(/^CALL [^=]+ = (ZR[^\s(]+)\(#{v}, /)
    next unless c && call.scan(/\b#{v}\b/).length == 1
    # mrustc's mangled paths spell a name as its length and its text (`3set`).
    next if exclusive.include?(v)
    if $copy_facts
      # MRUSTC_MMIR_BORROW_FACTS: the dump marks the autorefs itself (`TWOPHASE varN;`), so no site is guessed.
      next unless $two_phase_facts[name][v]
    else
      explicit = $explicit_mut_callees.find { |n| c[1].include?("#{n.length}#{n}") }
      next if explicit && !ast_method_receivers(name, explicit, lines).include?(call)
    end
    found[v] = m[2].strip
  end
  found
end

# --borrow: the names of the functions that the AST (-Z dump-ast, after macro expansion) calls with
# an explicit `&mut` first argument (`set(&mut c, ..)`, `C::set(&mut c, ..)`, under a `use` alias
# too). A `&mut` elsewhere in an expression (`(&mut c).set(..)`, `f((&mut c), ..)`, `let r = &mut c`)
# names every function called on its line. A `&mut` after `:`, `->`, `<` or `as` is a type.
# A name too many only loses a two-phase borrow, which rejects more programs, not fewer.
def ast_explicit_mut_callees(ast)
  names = []
  ast.each_line do |ln|
    next unless ln.include?("&mut")
    # The resolved path of a called function is a comment after it: `s/*v:Function[crate::set]*/(`.
    s = ln.gsub(%r{/\*v:Function\[(?:[^\]]*::)?(\w+)\]\*/}) { " #{$1}" }.gsub(%r{/\*.*?\*/}, "")
    s.to_enum(:scan, /&mut\b/).each do
      pre = $~.pre_match
      next if pre =~ /(?:[:<]|->|\bas|\bdyn|\bimpl)\s*\z/
      m = pre.match(/([A-Za-z_]\w*)(?:::<[^()]*>)?(?:\s+([A-Za-z_]\w*))?\s*\(\s*\z/)
      if m
        names << m[1]
        names << m[2] if m[2]
      else
        names.concat(s.scan(/([A-Za-z_]\w*)\s*(?:::<[^()]*>)?\s*\(/).flatten)
      end
    end
  end
  names.uniq
end

# --borrow: the local whose storage a MIR statement writes as a whole or in part (not through a
# deref): ASSIGN's destination, or a call's result.
def mir_written_local(ln)
  m = ln.match(/^ASSIGN (.+?) = /) || ln.match(/^CALL (.+?) = /)
  return nil unless m
  p = parse_place(m[1].strip)
  return nil if p[:ops].any? { |w| w[:k] == :deref }
  p[:root] =~ /^var\d+$/ ? p[:root] : nil
end

# --borrow: the path of one of the program's types, "m::S" for ZRG2cD3bin1m1S0g, or nil for
# another crate's type or a closure (a component with '#'). A capital letter before a component's
# length is the position of a '#' in it.
def bin_type_path(ty)
  m = ty.match(/^ZRG(\d+)cD3bin/)
  return nil unless m
  rest = m.post_match
  parts = m[1].to_i.times.map do
    c = rest.match(/^([A-Z]?)(\d+)/)
    return nil unless c
    part = c.post_match[0, c[2].to_i]
    rest = c.post_match[c[2].to_i..-1] || ""
    return nil unless c[1].empty?
    part
  end
  parts.join("::")
end

# --borrow: whether a value of TY is copied rather than moved. mrustc prints a move and a copy both
# as a use. With MRUSTC_MMIR_BORROW_FACTS the record of a type says whether it is Copy (`COPY;`),
# for every type with a record: the program's, the standard library's and tuples alike. Without
# those facts a type moves when it has drop glue, is a `&mut`, or is one of the program's own types
# without an `impl Copy` in the HIR dump; tuples follow their elements, and others (the standard
# library's types without drop glue, closures) count as Copy: taking a move for a copy only misses
# an error, and the opposite would report false ones. Arrays follow their elements either way.
def copy_type?(ty, types)
  ty = ty.strip
  return false if ty.start_with?("&mut ") || ty.start_with?("&move ")
  return copy_type?(ty[1...-1].split(";", 2)[0], types) if ty.start_with?("[") && ty.include?(";")
  t = types[ty]
  return t[:copy] if t && $copy_facts
  return true unless t && $copy_impls
  return false if t[:drop] || MonomirStd.holds_unsafe_cell?(ty, types)
  return t[:fields].all? { |f| copy_type?(f[:type], types) } if ty.start_with?("ZRTT")
  path = bin_type_path(ty)
  path.nil? || $copy_impls.include?(path)
end

# --borrow: [root, offset, type] of a local place reached without a deref (fields and enum variants
# included), as for borrow_loan; nil otherwise.
def local_place(place, types, locals, params)
  p = parse_place(place)
  return nil unless locals.key?(p[:root]) || p[:root] =~ /^arg\d+$/
  ty = local_type(p[:root], locals, params)
  return nil unless ty
  ty = ty.strip
  off = 0
  p[:ops].each do |w|
    case w[:k]
    when :field
      o, ft = field_offset_and_type(ty, w[:idx], types)
      return nil unless ft
      off += o; ty = ft.strip
    when :downcast
      vf = types[ty] && types[ty][:tag] && types[ty][:fields][w[:idx]]
      return nil unless vf
      off += vf[:off]; ty = vf[:type].strip
    else
      return nil
    end
  end
  [p[:root], off, ty]
end

# --borrow: the values a place of TY owes a drop, as [id, offset, type]: a std type with drop glue,
# or a program type with an `impl Drop`, is one; a program struct or a tuple without one owes its
# fields' drops, each moved and dropped on its own (mrustc drops what a partial move leaves field by
# field), and an array its elements'. [] when TY has no drop glue; nil when one of them cannot be an
# obligation: an enum (no layout, and mrustc's drop elaboration of enums is not complete, below) or
# a type without a borrow layout.
def drop_units(ty, types, id, base = 0)
  ty = ty.strip
  sz, _ = type_size_align(ty, types)
  return [] if sz == 0
  parts = nil
  if ty.start_with?("[") && ty.include?(";")
    inner, n = ty[1...-1].split(";", 2).map(&:strip)
    es, _ = type_size_align(inner, types)
    parts = n.to_i.times.map { |i| [inner, "#{id}[#{i}]", base + i * es] }
  else
    t = types[ty]
    return [] unless t && t[:drop]
    return [] if t[:family] # (MonomirRecursive: its drops are left out.)
    return enum_drop_units(ty, t, types, id, base) if t[:tag]
    path = bin_type_path(ty)
    if ty.start_with?("ZRTT") || MonomirStd.model(ty, types)&.fetch(:kind) == :box || (path && !($drop_impls || []).include?(path))
      parts = t[:fields].each_with_index.map { |f, i| [f[:type], "#{id}.#{i}", base + f[:off]] }
    end
  end
  if parts
    return parts.each_with_object([]) do |(pty, pid, poff), out|
      sub = drop_units(pty, types, pid, poff)
      return nil unless sub
      out.concat(sub)
    end
  end
  borrow_layout?(ty, types) ? [[id, base, ty]] : nil
end

# --borrow: the variants of the enum whose record is T, as indexes of its fields. A tag of its own
# is the field the tag names, after the variants; a niche is inside a variant.
def enum_variants(t)
  n = t[:fields].size
  t[:tag][:sub].to_s.empty? ? (0...n).reject { |i| i == t[:tag][:field] } : (0...n).to_a
end

# --borrow: the drop units of an enum: those of each variant's fields, as [id, offset, type,
# variants], the id of a field being ID@K.N and VARIANTS the [enum id, K] of each enum around it.
# The units of different variants share bytes, and at most the built variant's hold values
# (pathb-borrowck.md, "Enum variants"). An enum with an `impl Drop` is one unit, dropped as a
# whole. nil for one of another crate that is not Option or Result (the HIR dump lists the program's impls only).
def enum_drop_units(ty, t, types, id, base)
  path = bin_type_path(ty)
  std = ty.match?(/\AZRG2cE9core0_0_0(?:6option6Option|6result6Result)\d/)
  return nil unless std || path
  return borrow_layout?(ty, types) ? [[id, base, ty]] : nil if path && ($drop_impls || []).include?(path)
  out = []
  enum_variants(t).each do |k|
    vf = t[:fields][k]
    vt = types[vf[:type].strip]
    next unless vt
    return nil if vt[:tag]
    vt[:fields].each_with_index do |f, i|
      sub = drop_units(f[:type], types, "#{id}@#{k}.#{i}", base + vf[:off] + f[:off])
      return nil unless sub
      sub.each { |u| out << [u[0], u[1], u[2], [[id, k]] + (u[3] || [])] }
    end
  end
  out
end

# --borrow: the scalars of a value of TY as [offset, Path B type], or nil when one is not a plain
# scalar (a fat pointer, i128). An enum field's bytes are left out, as which of them hold a value
# depends on the variant.
def move_leaves(ty, types, base = 0)
  ty = ty.strip
  sz, _ = type_size_align(ty, types)
  return [] if sz == 0
  if ty.start_with?("[") && ty.include?(";")
    inner, n = ty[1...-1].split(";", 2).map(&:strip)
    es, _ = type_size_align(inner, types)
    out = []
    n.to_i.times do |i|
      sub = move_leaves(inner, types, base + i * es)
      return nil unless sub
      out.concat(sub)
    end
    return out
  end
  if (t = types[ty])
    return [] if t[:tag] || t[:family]
    out = []
    t[:fields].each do |f|
      sub = move_leaves(f[:type], types, base + f[:off])
      return nil unless sub
      out.concat(sub)
    end
    return out
  end
  pt = rust_type_to_pathb(ty, types)
  return nil if pt.start_with?("(") && !pt.start_with?("(ptr ")
  [[base, pt]]
end

# --borrow: (borrow-layout (struct "T") SIZE ALIGN (field "fN" OFF TYPE)...) for each struct the
# functions name, from the dump's type records, so the checker can track their fields. A type with
# overlapping fields (an enum's variants) or a field the checker cannot describe gets none. Whether
# NAME gets one; the records are kept in $layout_records.
LAYOUT_PRIM = {"bool"=>1, "char"=>1, "signed_char"=>1, "unsigned_char"=>1, "short"=>2, "unsigned_short"=>2,
               "int"=>4, "unsigned_int"=>4, "long"=>8, "unsigned_long"=>8, "long_long"=>8,
               "unsigned_long_long"=>8, "float"=>4, "double"=>8}.freeze

def opaque_layout(name, t)
  "(borrow-layout (struct #{name.inspect}) #{t[:size]} #{t[:align]} (field \"<bytes>\" 0 (array #{t[:size]} unsigned_char)))"
end

# Whether a value of TY is an enum (but an Option<&T>) or has a field that is one, and so has no
# record of its fields.
def enum_inside?(ty, types)
  t = types[ty.strip]
  return false unless t && !MonomirStd.niche_ref(ty.strip, types)
  return false if MonomirStd.layout(ty.strip, types)
  return true if t[:tag]
  t[:fields].any? { |f| enum_inside?(f[:type], types) }
end

# The bytes of a value of TY that no field covers, as [offset, size]. An enum has none here: its record is opaque, so its
# bytes are all defined where it is built.
def padding_bytes(ty, types, base = 0)
  ty = ty.strip
  if ty.start_with?("[") && ty.include?(";")
    k = ty.rindex(";")
    n = ty[k + 1...-1].to_i
    es, _ = type_size_align(ty[1...k], types)
    return n > 64 || es == 0 ? [] : n.times.flat_map { |i| padding_bytes(ty[1...k], types, base + i * es) }
  end
  t = types[ty]
  return [] if t.nil? || t[:tag] || t[:family] || ty.start_with?("&", "*")
  out = []
  at = 0
  t[:fields].sort_by { |f| f[:off] }.each do |f|
    sz, _ = type_size_align(f[:type], types)
    next if sz == 0
    out << [base + at, f[:off] - at] if f[:off] > at
    out.concat(padding_bytes(f[:type], types, base + f[:off]))
    at = [at, f[:off] + sz].max
  end
  out << [base + at, t[:size] - at] if t[:size] > at
  out
end

# The padding to define after RHS is assigned to PLACE, which is in a value with an opaque record: that record has no padding, so
# the bytes that a copy of a struct leaves undefined would read as uninitialized. [] elsewhere.
def opaque_padding(place, rhs, types, locals, params)
  ty = begin
    place_type(place, types, locals, params)
  rescue StandardError
    nil
  end
  return [] unless ty && types[ty.strip]
  if (m = rhs.match(/\AENUM (\S+) (\d+)/))
    v = types[m[1]] && types[m[1]][:fields][m[2].to_i]
    return v && !MonomirStd.niche_ref(m[1], types) ? padding_bytes(v[:type], types, v[:off]) : []
  end
  cur = local_type(parse_place(place)[:root], locals, params).to_s.strip
  # (An enum with a record, MonomirStd.layout, has no padding either.)
  whole = ->(x) { enum_inside?(x, types) || (types[x] && types[x][:tag] && !MonomirStd.niche_ref(x, types)) }
  inside = whole.call(cur)
  parse_place(place)[:ops].each do |w|
    break if inside
    cur = w[:k] == :deref ? type_deref_once(cur, types)[0].to_s.strip : apply_wrapper_ty(cur, w, types).to_s
    inside = whole.call(cur)
  end
  inside ? padding_bytes(ty, types) : []
end

def borrow_layout?(name, types)
  records = ($layout_records ||= MonomirStd::LAYOUTS.dup)
  return records[name] != false if records.key?(name)
  records[name] = MonomirStd.layout(name, types) || false
  return true if records[name]
  t = types[name]
  if t && t[:size] == 0 && t[:tag].nil?
    # A value without bytes (a closure that captured nothing), which a call passes as an object of its own.
    records[name] = "(borrow-layout (struct #{name.inspect}) 1 1)"
    return true
  end
  return false unless t && t[:size] > 0 && t[:size] <= 4096 && t[:align] > 0 && t[:size] % t[:align] == 0
  if t[:tag] && (ref = MonomirStd.niche_ref(name, types))
    # An Option<&T> is the reference, or null.
    records[name] = "(borrow-layout (struct #{name.inspect}) 8 8 (field \"ref\" 0 #{rust_type_to_pathb(ref, types)}))"
    return true
  end
  if t[:tag]
    # An enum is an opaque record: its size is known and its bytes are untyped, since its variants overlap and which
    # one holds a value is not followed. A variant's field is then a described value at its offset inside it, as in a
    # root without a record, and a call that writes the enum defines every byte. A struct with an enum field gets such a
    # record too (below).
    records[name] = opaque_layout(name, t)
    return true
  end
  field_ok = nil
  field_ok = lambda do |pt|
    return [LAYOUT_PRIM[pt], LAYOUT_PRIM[pt]] if LAYOUT_PRIM[pt]
    return [8, 8] if pt.start_with?("(ptr ")
    if (m = pt.match(/^\(array (\d+) (.*)\)$/m))
      sa = field_ok.call(m[2])
      return sa && [sa[0] * m[1].to_i, sa[1]]
    end
    m = pt.match(/^\(struct "(.*)"\)$/)
    return nil unless m && !(types[m[1]] && enum_inside?(m[1], types)) && borrow_layout?(m[1], types)
    ft = types[m[1]]
    ft ? [ft[:size], ft[:align]] : [16, 8]
  end
  fields = []
  ranges = []
  t[:fields].each_with_index do |f, i|
    fsz, _ = type_size_align(f[:type], types)
    next if fsz == 0
    pt = rust_type_to_pathb(f[:type], types)
    if enum_inside?(f[:type], types)
      records[name] = opaque_layout(name, t)
      return true
    end
    sa = field_ok.call(pt)
    return false unless sa && sa[0] == fsz && f[:off] % sa[1] == 0 && sa[1] <= t[:align] && f[:off] + fsz <= t[:size]
    return false if ranges.any? { |o, n| f[:off] < o + n && o < f[:off] + fsz }
    ranges << [f[:off], fsz]
    fields << "(field \"f#{i}\" #{f[:off]} #{pt})"
  end
  records[name] = "(borrow-layout (struct #{name.inspect}) #{t[:size]} #{t[:align]} #{fields.join(' ')})"
  true
end

def local_place_text(root, off)
  off == 0 ? "$\"#{root}\"" : "(offset $\"#{root}\" #{off})"
end

# --borrow: the non-Copy local places among OPERANDS (MIR operands, which can also be constants), as
# [root, offset, type, size]. A use of one moves it.
def moved_places(operands, types, locals, params)
  operands.filter_map do |op|
    op = op.strip
    next unless op =~ /^(var|arg)\d+\b/
    root, off, ty = local_place(op, types, locals, params)
    next if root.nil? || copy_type?(ty, types) || MonomirRecursive.part?(op, types, locals, params)
    sz, _ = type_size_align(ty, types)
    next if sz == 0
    [root, off, ty, sz]
  end
end

# --borrow: whether a moved value of TY is a byte range (a struct, tuple, enum or array: `move`)
# rather than scalars (`move-value`). Fat pointers are neither, and get no mark.
def move_whole?(ty, types)
  ty = ty.strip
  return false unless types[ty] || (ty.start_with?("[") && ty.include?(";"))
  pt = rust_type_to_pathb(ty, types)
  (pt.start_with?("(struct ") && !pt.start_with?("(struct \"&")) || pt.start_with?("(array ")
end

# --borrow: the statements that move the non-Copy local places among OPERANDS, after the statement
# that read them: a (move N PLACE) for an aggregate, which moves its bytes and the drop obligations
# inside them, or an (eval (move-value T PLACE)) for each scalar of the place. The checker then
# rejects a move of a place with a live loan (E0505) and, as mrustc's validation does, a later read
# of it. For an ASSIGN, the translator turns the copy that read the place into a (move N DST PLACE)
# instead (mir_move_copies).
def move_marks(operands, types, locals, params)
  moved_places(operands, types, locals, params).flat_map do |root, off, ty, sz|
    next ["(move #{sz} #{local_place_text(root, off)})"] if move_whole?(ty, types)
    (move_leaves(ty, types, off) || []).map do |o, pt|
      "(eval (move-value #{pt} #{local_place_text(root, o)}))"
    end
  end
end

# --borrow: the moves of an ASSIGN whose statements are STMTS[FROM..]. The `(copy N DST SRC)` that
# read a moved aggregate becomes `(move N DST SRC)`, so that DST gets the value with its bytes and
# pointers; the other moved places get move_marks after the statements. A place INSIDE says is
# part of one drop obligation (a field of a value with an `impl Drop`, E0509) keeps its copy, which
# the checker refuses.
def mir_move_copies(stmts, from, operands, types, locals, params, inside)
  operands.each do |op|
    pl = moved_places([op], types, locals, params)[0]
    next unless pl
    next if inside.call(op)
    root, off, ty, sz = pl
    at = move_whole?(ty, types) && (from...stmts.size).find do |i|
      next false unless stmts[i].start_with?("(copy #{sz} ")
      e = sexp_elems(stmts[i])
      e.length == 4 && stmt_place(e[3], stmts[0...i]) == [root, off]
    end
    if at
      stmts[at] = stmts[at].sub(/\A\(copy /, "(move ")
    else
      stmts.concat(move_marks([op], types, locals, params))
    end
  end
end

# --borrow: the elements of the s-expression TEXT, one level deep.
def sexp_elems(text)
  inner = text.strip[1...-1]
  out = []; depth = 0; cur = +""; instr = false
  inner.each_char do |c|
    if instr
      cur << c; instr = false if c == '"'; next
    end
    case c
    when '"' then instr = true; cur << c
    when '(' then depth += 1; cur << c
    when ')' then depth -= 1; cur << c
    when ' '
      if depth == 0
        out << cur unless cur.empty?
        cur = +""
      else
        cur << c
      end
    else cur << c
    end
  end
  out << cur unless cur.empty?
  out
end

# --borrow: [slot, offset] of an address operand of STMTS: $"x", (offset A N), or a register a
# (let %r T A) defines; nil otherwise.
def stmt_place(addr, stmts)
  addr = addr.strip
  return [$1, 0] if addr =~ /\A\$"([^"]+)"\z/
  if addr.start_with?("(offset ")
    e = sexp_elems(addr)
    return nil unless e.length == 3 && e[2] =~ /\A-?\d+\z/
    base = stmt_place(e[1], stmts)
    return base && [base[0], base[1] + e[2].to_i]
  end
  return nil unless addr =~ /\A%\d+\z/
  d = stmts.reverse_each.find { |s| s.start_with?("(let #{addr} ") }
  return nil unless d
  e = sexp_elems(d)
  e.length == 4 ? stmt_place(e[3], stmts) : nil
end

# --borrow: the operands an ASSIGN's right-hand side moves: a use's place, or the operands of an
# aggregate (struct, tuple, array or enum variant).
def mir_moved_operands(rhs)
  case rhs
  when /^=(.+)$/ then [$1]
  when /^\{(.*)\}:/, /^ENUM \S+ \d+ \{(.*)\}$/, /^\((.*)\)$/, /^\[(.*)\]$/ then split_top($1)
  else []
  end
end

def mir_successors(content)
  term = content.lines.map(&:strip).reject(&:empty?).last || ""
  case term
  when /^GOTO (\d+)/ then [$1]
  when /^SWITCHVALUE /
    term.sub(/^SWITCHVALUE .*? \{ /, "").scan(/= (\d+)/).flatten
  when /^SWITCH /
    term[term.rindex("{")..-1].scan(/\d+/)
  when /goto (\d+) else (\d+)/ then [$1, $2]
  when /^PANIC (\d+)/ then [$1]
  else []
  end
end

# --borrow: the locals whose storage may have started on some path into each block. A write to a
# local outside that set starts its storage there (a decl); SCOPEEND ends it. MIR has no storage-start
# statement, and a write is where Rust's storage is first observable.
def mir_storage_starts(blocks, block_nums, locals)
  succ = {}
  block_nums.each { |b| succ[b] = mir_successors(blocks[b] || "") }
  gen = lambda do |b, live|
    (blocks[b] || "").each_line do |ln|
      ln = ln.strip
      if ln.start_with?("SCOPEEND")
        ln.sub(/;$/, "").split.drop(1).each { |v| live.delete(v) unless MonomirStd.keeps_storage?(locals[v]) }
      else
        root = mir_written_local(ln)
        live << root if root && !live.include?(root)
      end
    end
    live
  end
  inn = {}
  block_nums.each { |b| inn[b] = [] }
  work = block_nums.first ? [block_nums.first] : []
  seen = {}
  until work.empty?
    b = work.shift
    seen[b] = true
    out = gen.call(b, inn[b].dup)
    succ[b].each do |t|
      next unless inn.key?(t)
      merged = (inn[t] | out)
      next if seen[t] && merged.size == inn[t].size
      inn[t] = merged
      work << t unless work.include?(t)
    end
  end
  # And the locals started on every path into each block (nil: not reached). mrustc ends a temporary on some arms of an
  # `if let` only, so in a loop its storage can be started on one path and ended on another.
  must = {}
  must[block_nums.first] = [] if block_nums.first
  work = block_nums.first ? [block_nums.first] : []
  until work.empty?
    b = work.shift
    out = gen.call(b, must[b].dup)
    succ[b].each do |t|
      next unless inn.key?(t)
      merged = must[t] ? must[t] & out : out.dup
      next if must[t] && merged.size == must[t].size
      must[t] = merged
      work << t unless work.include?(t)
    end
  end
  {in: inn, must: must}
end

# Whether TY is the type of a function item (`fn NAME`), which has no bytes: the type names the function.
def fn_item?(ty)
  ty.match?(/\A\s*fn\s+[A-Za-z_]/)
end

def is_zst_ty(ty, types)
  return false if ty.nil?
  sz, _ = type_size_align(ty.strip, types)
  sz == 0
end

def split_i128(val, signed)
  v = val.sub(/^\+/, "").to_i
  if signed && v < 0
    v += 2**128
  end
  v &= (2**128 - 1)
  [v & ((1 << 64) - 1), (v >> 64) & ((1 << 64) - 1)]
end

def store_rvalue(dst_place, rhs, types, locals, params, param_reg, stmts, regi, lines, pathb_ret, clear_regs = nil)
  dst_root = begin
    parse_place(dst_place)[:root]
  rescue
    dst_place.split(/[^A-Za-z0-9_]/).first
  end
  mc = rhs.strip.match(/^([+-]?\d+)\s+(i128|u128)$/)
  if mc
    lo, hi = split_i128(mc[1], mc[2] == "i128")
    addr, regi = place_addr(dst_place, types, locals, params, param_reg, stmts, regi)
    stmts << "(store unsigned_long #{addr} (const unsigned_long #{lo}))"
    r = regi; regi += 1
    stmts << "(let %#{r} (ptr unsigned_long) (offset #{addr} 8))"
    stmts << "(store unsigned_long %#{r} (const unsigned_long #{hi}))"
    return regi
  end
  if dst_root == "RETURN"
    if rhs.strip.gsub(/\s+/, "") == "()"
      return regi
    end
    ret_active = pathb_ret != "void" || $agg_ret
    composite = rhs.start_with?("ENUM") || rhs.start_with?("{") || rhs.start_with?("UNION") || rhs.start_with?('"') || rhs.start_with?("MAKEDST") || rhs.start_with?("CAST") || rhs.start_with?("DSTPTR") || rhs.start_with?("DSTMETA") || (rhs.start_with?("(") && rhs.include?(",")) || (rhs.start_with?("[") && rhs.end_with?("]"))
    if composite && ret_active
      regi = store_rvalue("$\"retval\"", rhs, types, locals, params, param_reg, stmts, regi, lines, pathb_ret, clear_regs)
      unless $agg_ret
        r = regi; regi += 1
        stmts << "(let %#{r} #{pathb_ret} (load #{pathb_ret} $\"retval\"))"
        $ret_reg = r
      end
      return regi
    end
    if ret_active
      val, regi = eval_rvalue_operand(rhs, types, locals, params, param_reg, stmts, regi, lines)
      if $agg_ret
        rsz, _ = type_size_align($cur_ret, types)
        stmts << "(copy #{rsz} $\"retval\" #{val})"
      else
        r = regi; regi += 1
        stmts << "(let %#{r} #{pathb_ret} #{val})"
        $ret_reg = r
        stmts << "(store #{pathb_ret} $\"retval\" %#{r})"
      end
    end
    return regi
  end
  if rhs.start_with?('"')
    inner = rhs[1..rhs.rindex('"')-1]
    bytes = unescape_mir(inner)
    tmp, regi = materialize_str(bytes, stmts, regi, lines)
    addr, regi = place_addr(dst_place, types, locals, params, param_reg, stmts, regi)
    stmts << "(copy 16 #{addr} #{tmp})"
    return regi
  end
  if rhs.start_with?("MAKEDST")
    rest = rhs.sub(/^MAKEDST\s+/, "")
    parts = nil
    if rest.start_with?('b"') || rest.start_with?('"')
      q = rest[0] == 'b' ? 'b"' : '"'
      qi = rest.index('"', q.length)
      while qi
        bs = 0
        k = qi - 1
        while k >= 0 && rest[k] == "\\"
          bs += 1
          k -= 1
        end
        break if bs.even?
        qi = rest.index('"', qi + 1)
      end
      if qi
        after = rest[qi+1..].strip
        if after.start_with?(",")
          parts = [rest[0..qi].strip, after[1..].strip]
        end
      end
    end
    parts ||= rest.split(",", 2).map(&:strip)
    ptr_expr = parts[0]
    meta_expr = parts[1]
    pv, regi = eval_rvalue_operand(ptr_expr, types, locals, params, param_reg, stmts, regi, lines)
    mty = nil
    begin
      mty = place_type(meta_expr, types, locals, params)
    rescue
      mty = nil
    end
    if meta_expr.start_with?("ADDROF") || meta_expr.start_with?("&") || meta_expr.start_with?('"') || meta_expr.match?(/^([+-]?\d+)\s+[A-Za-z0-9_]+$/) || meta_expr == "true" || meta_expr == "false"
      mty = "usize"
    end
    if mty.nil? || mty == "()" || mty == "!" || is_zst_ty(mty, types)
      mv = "(const unsigned_long 0)"
    else
      mv, regi = eval_rvalue_operand(meta_expr, types, locals, params, param_reg, stmts, regi, lines)
    end
    addr, regi = place_addr(dst_place, types, locals, params, param_reg, stmts, regi)
    r1 = regi; regi += 1
    stmts << "(let %#{r1} (ptr (const char)) #{pv})"
    # --borrow: a slice's elements are modelled by its first (scripts/monomir-std.rb), which would
    # lose the pointers in the others of an array of references, so such a slice's pointer is unknown.
    dt = begin
      place_type(dst_place, types, locals, params)
    rescue
      nil
    end
    elem = dt && dt.strip[/\A&(?:mut )?\s*\[(.+)\]\z/, 1]
    if $borrow && elem && MonomirStd.borrowing?(elem, types)
      stmts << "(store unsigned_long #{addr} (const unsigned_long 0))"
    else
      stmts << "(store (ptr (const char)) #{addr} %#{r1})"
    end
    r2 = regi; regi += 1
    stmts << "(let %#{r2} unsigned_long #{mv})"
    r3 = regi; regi += 1
    stmts << "(let %#{r3} (ptr unsigned_long) (offset #{addr} 8))"
    stmts << "(store unsigned_long %#{r3} %#{r2})"
    return regi
  end
  if $borrow && (m2 = rhs.match(/^ENUM (\S+) \d+ \{\s*\}$/)) && (ref = MonomirStd.niche_ref(m2[1], types))
    # None, of an Option<&T>: a null pointer, which holds no loan.
    pt = rust_type_to_pathb(ref, types)
    addr, regi = place_addr(dst_place, types, locals, params, param_reg, stmts, regi)
    stmts << "(store #{pt} #{addr} (null #{pt}))"
    return regi
  end
  if rhs.start_with?("ENUM")
    m2 = rhs.match(/^ENUM (\S+) (\d+)\s*(\{(.*)\})?/)
    idx = m2 ? m2[2].to_i : 0
    ename = m2 ? m2[1] : nil
    vals_str = m2 && m2[4] ? m2[4].strip : ""
    vals = vals_str.empty? ? [] : split_top(vals_str)
    dst_ty = place_type(dst_place, types, locals, params)
    sz, _ = dst_ty ? type_size_align(dst_ty, types) : [8,8]
    sz = 1 if sz == 0
    stmts << "(zero-fill #{sz} $\"#{parse_place(dst_place)[:root]}\")" if false
    addr, regi = place_addr(dst_place, types, locals, params, param_reg, stmts, regi)
    addr_root = addr
    info = (ename && types.key?(ename)) ? types[ename] : (dst_ty && types.key?(dst_ty) ? types[dst_ty] : nil)
    if info && info[:tag]
      tag = info[:tag]
      arm = tag[:arms][idx]
      toff = 0
      fty = nil
      subs = tag[:sub].split(",").map(&:strip).reject(&:empty?).map(&:to_i)
      f0 = info[:fields][tag[:field]]
      unless f0.nil?
        toff += f0[:off]
        cur_t = f0[:type]
        fty = cur_t
        subs.each do |pi|
          rec = cur_t && types.key?(cur_t) ? types[cur_t] : nil
          f = rec ? rec[:fields][pi] : nil
          if f.nil?
            fty = nil
            break
          end
          toff += f[:off]
          fty = f[:type]
          cur_t = fty
        end
      end
      fty = "u8" if fty.nil?
      nbytes = 1
      if arm && arm[:val] && arm[:val] != "*"
        nbytes = [1, arm[:val].scan(/\\x[0-9A-Fa-f]{2}|\\0|\\.|[^\\"]/).size].max
      end
      fsz, _ = type_size_align(fty, types)
      fpt = rust_type_to_pathb(fty, types)
      if fsz != nbytes || fpt.start_with?("(") || fpt == "bool"   # a bool niche: a byte
        fpt = nbytes == 1 ? "unsigned_char" : (nbytes == 2 ? "unsigned_short" : (nbytes == 4 ? "unsigned_int" : "unsigned_long"))
      end
      taddr = toff == 0 ? addr_root : begin r = regi; regi += 1; stmts << "(let %#{r} (ptr #{fpt}) (offset #{addr_root} #{toff}))"; "%#{r}"; end
      if arm.nil? || arm[:val] == "*"
        clear_or_zero_fill(stmts, addr_root, fty, sz, types, clear_regs)
      else
        lit = arm[:val]
        blen = 0
        bval = 0
        lit.scan(/\\x([0-9A-Fa-f]{2})|\\0|\\(.)|([^\\"])/) do |hx, esc, ch|
          if hx then bval |= hx.to_i(16) << (blen*8)
          elsif esc then bval |= esc.ord << (blen*8)
          elsif ch then bval |= ch.ord << (blen*8)
          else bval |= 0
          end
          blen += 1
        end
        # Store a tag of up to one word and clear the aligned tail
        # directly, avoiding a memset that spills live payload registers.
        local_words = !$borrow && toff == 0 && blen.between?(1, 8) &&
                      (dst_place == '$"retval"' || dst_place.match?(/\Avar\d+\z/)) && info[:align] >= 8 &&
                      sz.between?(8, 64) && sz % 8 == 0
        if local_words
          # The dump encodes the tag little-endian. Store its zero-padded
          # first word once, then clear only the remaining unused words.
          start = MonomirScalarize.enum_clear_start(info, idx, vals, dst_place, locals, types)
          stmts << "(store unsigned_long #{addr_root} (const unsigned_long #{bval}))"
          clear_words(stmts, addr_root, sz, types, clear_regs, start)
        else
          stmts << "(store #{fpt} #{taddr} (const #{fpt} #{bval}))"
        end
        if !local_words && blen < sz && toff == 0
          r = regi; regi += 1
          stmts << "(let %#{r} (ptr unsigned_char) (offset #{addr_root} #{blen}))"
          stmts << "(zero-fill #{sz - blen} %#{r})"
        end
      end
    end
    # Even without a discriminant, mrustc wraps a single variant in its own
    # record. Its fields can be reordered, just as in a tagged enum.
    if info && (info[:tag] || info[:fields][idx])
      stmts << "(zero-fill #{sz} #{addr_root})" if vals.empty? && !info[:tag]
      unless vals.empty?
        vty = info[:fields][idx] ? info[:fields][idx][:type] : nil
        voff = info[:fields][idx] ? info[:fields][idx][:off] : 0
        vaddr = voff == 0 ? addr_root : begin r = regi; regi += 1; vpt0 = vty ? rust_type_to_pathb(vty, types) : "unsigned_long"; stmts << "(let %#{r} (ptr #{vpt0}) (offset #{addr_root} #{voff}))"; "%#{r}"; end
        vals.each_with_index do |fv, fi|
          fvv, regi = eval_rvalue_operand(fv, types, locals, params, param_reg, stmts, regi, lines)
          fvt = vty
          if vty && types.key?(vty)
            ff = types[vty][:fields][fi]
            if ff
              fvt = ff[:type]
              next if is_zst_ty(fvt, types)
              foff = ff[:off]
              faddr = foff == 0 ? vaddr : begin r = regi; regi += 1; fft = rust_type_to_pathb(fvt, types); stmts << "(let %#{r} (ptr #{fft}) (offset #{vaddr} #{foff}))"; "%#{r}"; end
              fsz2, _ = type_size_align(fvt, types)
              fpt2 = rust_type_to_pathb(fvt, types)
              if fpt2.start_with?("(") && !fpt2.start_with?("(ptr") && !fpt2.start_with?("(fn")
                stmts << "(copy #{fsz2} #{faddr} #{fvv})"
              else
                stmts << "(store #{fpt2} #{faddr} #{fvv})"
              end
              next
            end
          end
          next if fvt && is_zst_ty(fvt, types)
          fsz2, _ = fvt ? type_size_align(fvt, types) : [8,8]
          fpt2 = fvt ? rust_type_to_pathb(fvt, types) : "unsigned_long"
          if fpt2.start_with?("(") && !fpt2.start_with?("(ptr") && !fpt2.start_with?("(fn")
            stmts << "(copy #{fsz2} #{vaddr} #{fvv})"
          else
            stmts << "(store #{fpt2} #{vaddr} #{fvv})"
          end
        end
      end
    else
      if vals.empty?
        stmts << "(zero-fill #{sz} #{addr_root})"
      else
        vals.each_with_index do |fv, fi|
          fvv, regi = eval_rvalue_operand(fv, types, locals, params, param_reg, stmts, regi, lines)
          fvt = nil; foff = fi * 8
          if dst_ty && types.key?(dst_ty) && types[dst_ty][:fields][fi]
            foff = types[dst_ty][:fields][fi][:off]
            fvt = types[dst_ty][:fields][fi][:type]
          end
          fsz2, _ = fvt ? type_size_align(fvt, types) : [8,8]
          fpt2 = fvt ? rust_type_to_pathb(fvt, types) : "unsigned_long"
          faddr = foff == 0 ? addr_root : begin r = regi; regi += 1; stmts << "(let %#{r} (ptr #{fpt2}) (offset #{addr_root} #{foff}))"; "%#{r}"; end
          if fpt2.start_with?("(") && !fpt2.start_with?("(ptr") && !fpt2.start_with?("(fn")
            stmts << "(copy #{fsz2} #{faddr} #{fvv})"
          else
            if fvv.to_s.start_with?("%") && fpt2 != "unsigned_long"
              vint = {"signed_char"=>8, "unsigned_char"=>8, "short"=>16, "unsigned_short"=>16, "int"=>32, "unsigned_int"=>32, "long"=>64, "unsigned_long"=>64, "float"=>32, "double"=>64, "bool"=>1}[fpt2]
              if vint && vint < 64
                r = regi; regi += 1
                stmts << "(let %#{r} #{fpt2} (iconv #{fpt2} #{fvv}))"
                fvv = "%#{r}"
              end
            end
            stmts << "(store #{fpt2} #{faddr} #{fvv})"
          end
        end
      end
    end
    return regi
  end
  if rhs.start_with?("{") || (rhs.start_with?("(") && rhs.include?(","))
    is_struct = rhs.start_with?("{")
    inner = rhs[1..rhs.rindex(is_struct ? "}" : ")")-1].strip
    flds = inner.empty? ? [] : split_top(inner)
    dst_ty = place_type(dst_place, types, locals, params)
    addr, regi = place_addr(dst_place, types, locals, params, param_reg, stmts, regi)
    flds.each_with_index do |f, i|
      fvt = nil; foff = i * 8
      if dst_ty && types.key?(dst_ty) && types[dst_ty][:fields][i]
        foff = types[dst_ty][:fields][i][:off]
        fvt = types[dst_ty][:fields][i][:type]
      else
        fvt = place_type(f, types, locals, params)
      end
      next if fvt && is_zst_ty(fvt, types)
      fvv, regi = eval_rvalue_operand(f, types, locals, params, param_reg, stmts, regi, lines)
      fsz2, _ = fvt ? type_size_align(fvt, types) : [8,8]
      fpt2 = fvt ? rust_type_to_pathb(fvt, types) : "unsigned_long"
      faddr = foff == 0 ? addr : begin r = regi; regi += 1; stmts << "(let %#{r} (ptr #{fpt2}) (offset #{addr} #{foff}))"; "%#{r}"; end
      if fpt2.start_with?("(") && !fpt2.start_with?("(ptr") && !fpt2.start_with?("(fn")
        stmts << "(copy #{fsz2} #{faddr} #{fvv})"
      else
        stmts << "(store #{fpt2} #{faddr} #{fvv})"
      end
    end
    return regi
  end
  if rhs.start_with?("UNION")
    m2 = rhs.match(/^UNION (\S+) (\d+) (.+)$/)
    if m2
      fvt = place_type(m2[3].strip, types, locals, params)
      unless fvt && (fvt == "()" || fvt == "!" || is_zst_ty(fvt, types))
        fv, regi = eval_rvalue_operand(m2[3].strip, types, locals, params, param_reg, stmts, regi, lines)
        addr, regi = place_addr(dst_place, types, locals, params, param_reg, stmts, regi)
        fpt2 = fvt ? rust_type_to_pathb(fvt, types) : "unsigned_long"
        fsz2, _ = fvt ? type_size_align(fvt, types) : [8,8]
        if fpt2.start_with?("(") && !fpt2.start_with?("(ptr") && !fpt2.start_with?("(fn")
          stmts << "(copy #{fsz2} #{addr} #{fv})"
        else
          stmts << "(store #{fpt2} #{addr} #{fv})"
        end
      end
      return regi
    end
  end
  if rhs.start_with?("CAST")
    m2 = rhs.match(/^CAST (.+) as (.+)$/)
    if m2
      sv = m2[1].strip; dt = m2[2].strip
      svv, regi = eval_rvalue_operand(sv, types, locals, params, param_reg, stmts, regi, lines)
      sty = place_type(sv, types, locals, params)
      dpt = rust_type_to_pathb(dt, types)
      spt = sty ? rust_type_to_pathb(sty, types) : nil
      val = svv
      is128 = ->(t) { t == "(struct \"i128\")" || t == "(struct \"u128\")" }
      if is128.(spt || "") && !dpt.start_with?("(")
        # From a 128-bit value (svv is its address): a float through libgcc (__float[un]ti[sd]f), an integer is the
        # low half truncated.
        if dpt == "float" || dpt == "double"
          fn = "__float#{spt.include?("u128") ? "un" : ""}ti#{dpt == "float" ? "s" : "d"}f"
          r = regi; regi += 1
          stmts << "(let %#{r} #{dpt} (call #{dpt} &\"#{fn}\" (byval #{spt} #{svv})))"
        else
          lo = regi; r = regi + 1; regi += 2
          stmts << "(let %#{lo} unsigned_long (load unsigned_long #{svv}))"
          stmts << "(let %#{r} #{dpt} (iconv #{dpt} %#{lo}))"
        end
        return store_place(dst_place, "%#{r}", dpt, types, locals, params, param_reg, stmts, regi)
      end
      if is128.(dpt) && (spt == "float" || spt == "double")
        # To a 128-bit integer from a float: libgcc's __fix[uns][sd]fti (an out-of-range value is not saturated as
        # Rust's `as` saturates it).
        addr0, regi = place_addr(dst_place, types, locals, params, param_reg, stmts, regi)
        fn = "__fix#{dpt.include?("u128") ? "uns" : ""}#{spt == "float" ? "s" : "d"}fti"
        stmts << "(eval (call void &\"#{fn}\" (sret #{dpt} #{addr0}) #{svv}))"
        return regi
      end
      if is128.(dpt) && is128.(spt || "")
        addr0, regi = place_addr(dst_place, types, locals, params, param_reg, stmts, regi)
        stmts << "(copy 16 #{addr0} #{svv})"
        return regi
      end
      if (dt == "i128" || dt == "u128") && !(spt || "").start_with?("(struct")
        addr0, regi = place_addr(dst_place, types, locals, params, param_reg, stmts, regi)
        r = regi; regi += 1
        stmts << "(let %#{r} unsigned_long (iconv unsigned_long #{svv}))" if false
        ssigned = !(spt || "").include?("unsigned") && (spt || "") != "bool"
        rlo = regi; regi += 1
        if ssigned
          stmts << "(let %#{rlo} long (iconv long #{svv}))"
        else
          stmts << "(let %#{rlo} unsigned_long (iconv unsigned_long #{svv}))"
        end
        stmts << "(store unsigned_long #{addr0} %#{rlo})"
        rhi = regi; regi += 1
        stmts << "(let %#{rhi} (ptr unsigned_long) (offset #{addr0} 8))"
        if dt == "i128" && ssigned
          r2 = regi; regi += 1
          stmts << "(let %#{r2} long (cshr long %#{rlo} (const long 63)))"
          stmts << "(store unsigned_long %#{rhi} %#{r2})"
        else
          stmts << "(store unsigned_long %#{rhi} (const unsigned_long 0))"
        end
        return regi
      end
      # A fieldless enum as an integer: its discriminant, which is the value of its tag field (operand is its address).
      if sty && types[sty] && types[sty][:tag] && !dpt.start_with?("(") && dpt != "void" && (spt || "").start_with?("(struct")
        tag = types[sty][:tag]
        f0 = types[sty][:fields][tag[:field]]
        toff = f0 ? f0[:off] : 0
        tty = f0 ? f0[:type] : "u8"
        tag[:sub].split(",").map(&:strip).reject(&:empty?).map(&:to_i).each do |pi|
          rec = types[tty]
          f = rec && rec[:fields][pi]
          break if f.nil?
          toff += f[:off]
          tty = f[:type]
        end
        tpt = rust_type_to_pathb(tty, types)
        tpt = "unsigned_char" if tpt.start_with?("(") || tpt == "void"
        ra = regi; regi += 1
        stmts << "(let %#{ra} (ptr #{tpt}) (offset #{svv} #{toff}))"
        rv = regi; regi += 1
        stmts << "(let %#{rv} #{tpt} (load #{tpt} %#{ra}))"
        rc = regi; regi += 1
        stmts << "(let %#{rc} #{dpt} (iconv #{dpt} %#{rv}))"
        return store_place(dst_place, "%#{rc}", dpt, types, locals, params, param_reg, stmts, regi)
      end
      if dpt != spt && !dpt.start_with?("(") && !(spt || "").start_with?("(")
        if (dpt == "float" || dpt == "double") && !((spt || "").include?("float") || (spt || "") == "double")
          r = regi; regi += 1
          op = (spt || "").include?("unsigned") ? "u2f" : "i2f"
          stmts << "(let %#{r} #{dpt} (#{op} #{dpt} #{svv}))"
          val = "%#{r}"
        elsif ((spt || "") == "float" || (spt || "") == "double") && !(dpt.include?("float") || dpt == "double")
          r = regi; regi += 1
          stmts << "(let %#{r} #{dpt} (cf2i #{dpt} #{svv}))"
          val = "%#{r}"
        elsif ((spt || "") == "float" || (spt || "") == "double") && (dpt == "float" || dpt == "double")
          r = regi; regi += 1
          stmts << "(let %#{r} #{dpt} (fconv #{dpt} #{svv}))"
          val = "%#{r}"
        else
          r = regi; regi += 1
          stmts << "(let %#{r} #{dpt} (iconv #{dpt} #{svv}))"
          val = "%#{r}"
        end
      elsif dpt.start_with?("(ptr") && (spt || "").start_with?("(struct")
        r = regi; regi += 1
        stmts << "(let %#{r} #{dpt} (load #{dpt} #{svv}))"
        val = "%#{r}"
      elsif (dpt.start_with?("(ptr") && (spt || "").start_with?("(ptr")) && dpt != spt
        r = regi; regi += 1
        stmts << "(let %#{r} #{dpt} (bitcast #{dpt} #{svv}))"
        val = "%#{r}"
      end
      dtn = dt.sub(/^\*(const|mut|move)\s+/, "").strip
      stn = (sty || "").sub(/^&(mut|move)?\s*|^\*(const|mut|move)\s+/, "").strip
      if dpt.start_with?("(struct") && dtn != stn && fat_rest?(dtn, types) && !fat_rest?(stn, types)
        addr0, regi = place_addr(dst_place, types, locals, params, param_reg, stmts, regi)
        saddr, regi = place_addr(sv, types, locals, params, param_reg, stmts, regi)
        if stn.include?("PathBuf") || stn.include?("OsString") || stn.start_with?("Vec") || stn.include?("Vec<") || stn.include?("String")
          r1 = regi; regi += 1
          stmts << "(let %#{r1} (ptr unsigned_long) (load (ptr unsigned_long) #{saddr}))"
          stmts << "(store unsigned_long #{addr0} %#{r1})"
          r2 = regi; regi += 1
          stmts << "(let %#{r2} (ptr unsigned_long) (offset #{saddr} 8))"
          r3 = regi; regi += 1
          stmts << "(let %#{r3} unsigned_long (load unsigned_long %#{r2}))"
          r4 = regi; regi += 1
          stmts << "(let %#{r4} (ptr unsigned_long) (offset #{addr0} 8))"
          stmts << "(store unsigned_long %#{r4} %#{r3})"
        elsif (stn.start_with?("[") && stn.include?(";")) || stn.start_with?("&")
          r1 = regi; regi += 1
          stmts << "(let %#{r1} (ptr unsigned_long) (load (ptr unsigned_long) #{saddr}))" if false
          # --borrow: a slice of an array of scalars keeps the provenance of the reference it is made
          # from. Its elements are modelled by the first (scripts/monomir-std.rb), which would lose the
          # other elements' pointers for an array of references, so that slice's pointer is unknown.
          elem = stn[/\A\[\s*(\w+)\s*;/, 1]
          keep = $borrow && elem && MonomirStd::SCALARS.include?(elem)
          stmts << "(store #{keep ? "(ptr void)" : "unsigned_long"} #{addr0} #{svv})"
          n = stn[/\[\s*[^\];]+;\s*(\d+)/, 1]
          n ||= "0"
          r4 = regi; regi += 1
          stmts << "(let %#{r4} (ptr unsigned_long) (offset #{addr0} 8))"
          stmts << "(store unsigned_long %#{r4} (const unsigned_long #{n}))"
        else
          stmts << "(store unsigned_long #{addr0} #{svv})"
          r4 = regi; regi += 1
          stmts << "(let %#{r4} (ptr unsigned_long) (offset #{addr0} 8))"
          stmts << "(store unsigned_long %#{r4} (const unsigned_long 0))"
        end
        return regi
      end
      addr, fty, regi = place_addr(dst_place, types, locals, params, param_reg, stmts, regi, true)
      if dpt.start_with?("(") && !dpt.start_with?("(ptr") && !dpt.start_with?("(fn")
        dsz, _ = type_size_align(dt, types)
        stmts << "(copy #{dsz} #{addr} #{val})"
      else
        stmts << "(store #{dpt} #{addr} #{val})"
      end
      return regi
    end
  end
  if rhs.start_with?("DSTPTR")
    target = rhs.sub(/^DSTPTR\s+/, "").strip
    addr, regi = place_addr(target, types, locals, params, param_reg, stmts, regi)
    r = regi; regi += 1
    stmts << "(let %#{r} (ptr void) (load (ptr void) #{addr}))"
    return store_rvalue(dst_place, "%#{r} void*", types, locals, params, param_reg, stmts, regi, lines, pathb_ret) if false
    daddr, regi = place_addr(dst_place, types, locals, params, param_reg, stmts, regi)
    stmts << "(store (ptr void) #{daddr} %#{r})"
    return regi
  end
  if rhs.start_with?("DSTMETA")
    target = rhs.sub(/^DSTMETA\s+/, "").strip
    dty0 = place_type(dst_place, types, locals, params)
    if dty0.nil? || dty0 == "()" || dty0 == "!" || is_zst_ty(dty0, types)
      return regi
    end
    addr, regi = place_addr(target, types, locals, params, param_reg, stmts, regi)
    r = regi; regi += 1
    stmts << "(let %#{r} (ptr unsigned_long) (offset #{addr} 8))"
    r2 = regi; regi += 1
    stmts << "(let %#{r2} unsigned_long (load unsigned_long %#{r}))"
    daddr, regi = place_addr(dst_place, types, locals, params, param_reg, stmts, regi)
    dty = place_type(dst_place, types, locals, params)
    dpt = dty ? rust_type_to_pathb(dty, types) : "unsigned_long"
    dpt = "unsigned_long" if dpt.start_with?("(") && !dpt.start_with?("(ptr")
    stmts << "(store #{dpt} #{daddr} %#{r2})"
    return regi
  end
  if rhs.strip.gsub(/\s+/, "") == "()"
    return regi
  end
  if rhs.match(/^\[([^\]]+); (\d+)\]$/)
    m2 = rhs.match(/^\[([^\]]+); (\d+)\]$/)
    fv, regi = eval_rvalue_operand(m2[1].strip, types, locals, params, param_reg, stmts, regi, lines)
    n = m2[2].to_i
    # Literals are not places. Use the declared element width for both
    # the store and its stride, as for explicit array initializers.
    array = dst_place == '$"retval"' ? $cur_ret : place_type(dst_place, types, locals, params)
    fty = array_parts(array || "")&.first || place_type(m2[1].strip, types, locals, params)
    fsz, _ = fty ? type_size_align(fty, types) : [1,1]
    fpt = fty ? rust_type_to_pathb(fty, types) : "unsigned_char"
    addr, regi = place_addr(dst_place, types, locals, params, param_reg, stmts, regi)
    # Splat a byte into a word for a local [u8; 8]. Table probes
    # immediately reinterpret this array as an integer.
    if !$borrow && n == 8 && fty == "u8" && dst_place.match?(/\Avar\d+\z/) && locals[dst_place] == "[u8; 8]"
      stmts << "(let %#{regi} unsigned_long (iconv unsigned_long #{fv}))"
      mask = 0x0101_0101_0101_0101
      stmts << "(let %#{regi + 1} unsigned_long (wmul unsigned_long %#{regi} (const unsigned_long #{mask})))"
      stmts << "(store unsigned_long #{addr} %#{regi + 1})"
      return regi + 2
    end
    n.times do |k|
      off = k * fsz
      fa = off == 0 ? addr : begin r = regi; regi += 1; stmts << "(let %#{r} (ptr #{fpt}) (offset #{addr} #{off}))"; "%#{r}"; end
      if fpt.start_with?("(") && !fpt.start_with?("(ptr") && !fpt.start_with?("(fn")
        stmts << "(copy #{fsz} #{fa} #{fv})"
      else
        stmts << "(store #{fpt} #{fa} #{fv})"
      end
    end
    return regi
  end
  if rhs.start_with?("[") && rhs.end_with?("]")
    inner = rhs[1...-1].strip
    flds = inner.empty? ? [] : split_top(inner)
    addr, regi = place_addr(dst_place, types, locals, params, param_reg, stmts, regi)
    el_ty = nil
    dst_t0 = dst_place == "$\"retval\"" ? $cur_ret : place_type(dst_place, types, locals, params)
    el_ty = (ap = array_parts(dst_t0 || "")) ? ap[0] : nil
    flds.each_with_index do |f, i|
      fvv, regi = eval_rvalue_operand(f, types, locals, params, param_reg, stmts, regi, lines)
      fty = el_ty || place_type(f, types, locals, params)
      fsz, _ = fty ? type_size_align(fty, types) : [8,8]
      fpt = fty ? rust_type_to_pathb(fty, types) : "unsigned_long"
      off = i * fsz
      fa = off == 0 ? addr : begin r = regi; regi += 1; stmts << "(let %#{r} (ptr #{fpt}) (offset #{addr} #{off}))"; "%#{r}"; end
      if fpt.start_with?("(") && !fpt.start_with?("(ptr") && !fpt.start_with?("(fn")
        stmts << "(copy #{fsz} #{fa} #{fvv})"
      else
        if fvv.to_s.start_with?("%") && fpt != "unsigned_long"
          vint = {"signed_char"=>8, "unsigned_char"=>8, "short"=>16, "unsigned_short"=>16, "int"=>32, "unsigned_int"=>32, "long"=>64, "unsigned_long"=>64, "float"=>32, "double"=>64, "bool"=>1}[fpt]
          if vint && vint < 64
            r = regi; regi += 1
            stmts << "(let %#{r} #{fpt} (iconv #{fpt} #{fvv}))"
            fvv = "%#{r}"
          end
        end
        stmts << "(store #{fpt} #{fa} #{fvv})"
      end
    end
    return regi
  end
  hint = nil
  if rhs.strip.start_with?("BINOP")
    bm = rhs.strip.match(/^BINOP\s+(.+?)\s+(<=?|>=?|==|!=|<<|>>|[+\-*\/%&|^])\s+(.+)$/)
    if bm && !["==", "!=", "<", "<=", ">", ">="].include?(bm[2])
      dst_t0 = place_type(dst_place, types, locals, params)
      hint = dst_t0 ? rust_type_to_pathb(dst_t0, types) : nil
      hint = nil if hint && hint.start_with?("(")
    end
  end
  $binop_hint = hint
  $borrow_dst = dst_place.strip
  $binop_ty = nil
  val, regi = eval_rvalue_operand(rhs, types, locals, params, param_reg, stmts, regi, lines)
  $binop_hint = nil
  $borrow_dst = nil
  vty = place_type(rhs, types, locals, params)
  vpt = vty ? rust_type_to_pathb(vty, types) : nil
  # A binop's value has the type it was computed in (the destination's type may not be known).
  vpt ||= $binop_ty if bm && !["==", "!=", "<", "<=", ">", ">="].include?(bm[2]) && $binop_ty && !$binop_ty.start_with?("(")
  if val.start_with?("(") && !val.start_with?("(const") && !val.start_with?("(load")
    vpt2 = vpt
    if vpt2.nil? || vpt2.start_with?("(")
      dst_t = place_type(dst_place, types, locals, params)
      vpt2 = dst_t ? rust_type_to_pathb(dst_t, types) : "unsigned_long"
    end
    unless vpt2.start_with?("(")
      r = regi; regi += 1
      stmts << "(let %#{r} #{vpt2} #{val})"
      val = "%#{r}"
    end
  end
  regi = store_place(dst_place, val, vpt, types, locals, params, param_reg, stmts, regi)
  regi
end

# The type records (`type NAME { SIZE n, ALIGN n; off = ty; ... }`) of TEXT, added to TYPES.
def parse_type_records(text, types)
records = memo_scan(text, MONOMIR_RE_TYPE)
# (the whole table by the list of records, and a record by its name and body: two types with one body are two records)
table = memo_fetch(:type_table, memo_scan_key(text, MONOMIR_RE_TYPE)) do
  out = {}
  records.each do |name, body|
    out[name.strip] = memo_fetch(:type_record, "#{name}\0#{body}") { parse_type_record(body) }
  end
  out
end
types.merge!(table)
end

def parse_type_record(body)
  size = 0; align = 1; fields = []; drop = nil; tag = nil; copy = false; params = []
  # tag encoding block is multiline: @[FIELD, SUB] = { "BYTES" =IDX, ... * =IDX, ... }
  m = body.include?("@[") && body.match(/@\[(\d+),\s*([^\]]*)\] = \{(.*?)\}/m)
  if m
    tagfield = m[1].to_i; tagsub = m[2].strip; tagbody = m[3]
    arms = []
    tagbody.scan(/("(?:\\.|[^"\\])*"|\*)\s*(?:=\s*(\d+))?/) do |val, idx|
      arms << {val: val, idx: idx.nil? || idx.empty? ? nil : idx.to_i}
    end
    tag = {field: tagfield, sub: tagsub, arms: arms}
    body = body.sub(m[0], "")
  end
  body.each_line do |ln|
    ln = ln.strip
    if ln.start_with?("SIZE ")
      at = ln.index(", ALIGN ") or next
      size = ln[5...at].to_i
      align = ln[at + 8..].to_i
    elsif ln.start_with?("DROP ")
      drop = ln[5...-1].strip if ln.end_with?(";")
    elsif ln == "COPY;"
      copy = true
    elsif ln.start_with?("PARAM ")
      params << ln[6..].chomp(";").strip
    elsif (at = ln.index(" = ")) && ln.end_with?(";") && ln[0, at].match?(/\A\d+\z/)   # `OFFSET = TYPE;`
      fields << {off: ln[0, at].to_i, type: ln[at + 3...-1].strip}
    end
  end
  {size: size, align: align, fields: fields, drop: drop, tag: tag, copy: copy, params: params}
end

def emit_layout_of_val(iname, iparams, arg_vals, dest_ty, store_dest, regi, stmts, types)
  ty = dest_ty ? rust_type_to_pathb(dest_ty, types) : "unsigned_long"
  t = iparams[0] || "u8"
  t = t.sub(/^(?:&|&mut\s+|&move\s+|\*const\s+|\*mut\s+|\*move\s+)/, "")
  # The unsized tail: a struct whose last field is unsized (ArcInner<[u8]>) has a fixed head before it.
  head = 0; head_al = 1
  while types[t] && types[t][:size] == 18446744073709551615 && !types[t][:fields].empty?
    last = types[t][:fields].max_by { |f| f[:off] }
    head += last[:off]; head_al = [head_al, types[t][:align]].max
    t = last[:type].strip
  end
  if (head > 0 || head_al > 1 || t.start_with?("dyn")) && arg_vals.size >= 1 && fat_rest?(t, types)
    # size = head + tail size rounded up to the alignment (the larger of the head's and the tail's); a dyn
    # tail's size and alignment are in its vtable (drop, size, align), a slice's from its length.
    mp = regi; meta = regi + 1; regi += 2
    stmts << "(let %#{mp} (ptr unsigned_long) (offset #{arg_vals[0][0]} 8))"
    mt = t.start_with?("dyn") ? "(ptr unsigned_long)" : "unsigned_long"
    stmts << "(let %#{meta} #{mt} (load #{mt} %#{mp}))"
    if t.start_with?("dyn")
      p1 = regi; ts = regi + 1; p2 = regi + 2; ta = regi + 3; regi += 4
      stmts << "(let %#{p1} (ptr unsigned_long) (offset %#{meta} 8))"
      stmts << "(let %#{ts} unsigned_long (load unsigned_long %#{p1}))"
      stmts << "(let %#{p2} (ptr unsigned_long) (offset %#{meta} 16))"
      stmts << "(let %#{ta} unsigned_long (load unsigned_long %#{p2}))"
      ts = "%#{ts}"; ta = "%#{ta}"
    else
      es, ea = type_size_align(t == "str" ? "u8" : t[1...-1].strip, types)
      r = regi; regi += 1
      stmts << "(let %#{r} unsigned_long (wmul unsigned_long %#{meta} (const unsigned_long #{[es, 1].max})))"
      ts = "%#{r}"; ta = "(const unsigned_long #{[ea, 1].max})"
    end
    # al = max(head_al, ta): c * head_al + (1 - c) * ta, c = (ta < head_al).
    c = regi; cl = regi + 1; nc = regi + 2; a1 = regi + 3; a2 = regi + 4; al = regi + 5; regi += 6
    stmts << "(let %#{c} bool (lt.u unsigned_long #{ta} (const unsigned_long #{head_al})))"
    stmts << "(let %#{cl} unsigned_long (iconv unsigned_long %#{c}))"
    stmts << "(let %#{nc} unsigned_long (wsub unsigned_long (const unsigned_long 1) %#{cl}))"
    stmts << "(let %#{a1} unsigned_long (wmul unsigned_long %#{cl} (const unsigned_long #{head_al})))"
    stmts << "(let %#{a2} unsigned_long (wmul unsigned_long %#{nc} #{ta}))"
    stmts << "(let %#{al} unsigned_long (wadd unsigned_long %#{a1} %#{a2}))"
    if iname == "align_of_val"
      v = "%#{al}"
    else
      # A dyn tail starts at the head rounded up to its alignment.
      round = ->(x) do
        m = regi; s = regi + 1; nm = regi + 2; o = regi + 3; regi += 4
        stmts << "(let %#{m} unsigned_long (wsub unsigned_long %#{al} (const unsigned_long 1)))"
        stmts << "(let %#{s} unsigned_long (wadd unsigned_long #{x} %#{m}))"
        stmts << "(let %#{nm} unsigned_long (not unsigned_long %#{m}))"
        stmts << "(let %#{o} unsigned_long (and unsigned_long %#{s} %#{nm}))"
        "%#{o}"
      end
      start = t.start_with?("dyn") ? round.("(const unsigned_long #{head})") : "(const unsigned_long #{head})"
      e = regi; regi += 1
      stmts << "(let %#{e} unsigned_long (wadd unsigned_long #{start} #{ts}))"
      v = round.("%#{e}")
    end
    if ty != "unsigned_long"
      r = regi; regi += 1
      stmts << "(let %#{r} #{ty} (iconv #{ty} #{v}))"
      v = "%#{r}"
    end
    regi = store_dest.call(v, regi)
  elsif (t.start_with?("[") && t.end_with?("]") && !t.include?(";")) || t == "str" || t.start_with?("dyn")
    inner = t == "str" ? "u8" : (t.start_with?("dyn") ? "u8" : t[1...-1].strip)
    es, ea = type_size_align(inner, types)
    ea = 1 if ea == 0
    es = 1 if es == 0
    if arg_vals.size >= 1
      r = regi; regi += 1
      stmts << "(let %#{r} (ptr unsigned_long) (offset #{arg_vals[0][0]} 8))"
      r2 = regi; regi += 1
      stmts << "(let %#{r2} unsigned_long (load unsigned_long %#{r}))"
      if iname == "size_of_val" && es != 1
        r3 = regi; regi += 1
        stmts << "(let %#{r3} #{ty} (wmul #{ty} %#{r2} (const #{ty} #{es})))"
        regi = store_dest.call("%#{r3}", regi)
      elsif iname == "align_of_val"
        regi = store_dest.call("(const #{ty} #{ea})", regi)
      else
        r3 = regi; regi += 1
        stmts << "(let %#{r3} #{ty} (iconv #{ty} %#{r2}))" if ty != "unsigned_long"
        regi = store_dest.call(ty == "unsigned_long" ? "%#{r2}" : "%#{r3}", regi)
      end
    end
  else
    sz, al = type_size_align(t, types)
    v = iname == "size_of_val" ? sz : al
    regi = store_dest.call("(const #{ty} #{v})", regi)
  end
  regi
end

def emit_direct_call(fexpr, arg_vals, dest, dest_addr, dest_agg, dest_pt, dest_ty, ret, ret_void, pathb_ret, retblk, store_dest, regi, stmts, types)
  fname = fexpr
  if $extern_map && $extern_map[pb_sym(fname)]
    fname = $extern_map[pb_sym(fname)]
  end
  callee_code = "&\"#{pb_sym(fname)}\""
  argstr = arg_vals.map(&:first).join(' ')
  dest_sz = dest == "RETURN" ? type_size_align(ret, types)[0] : (dest_ty ? type_size_align(dest_ty, types)[0] : 0)
  dest_big = dest_agg && dest_sz > 16
  fat_dest = $borrow && dest_agg && program_item?(pb_sym(fname)) && MonomirStd.fat_elem(dest == "RETURN" ? ret : dest_ty, types)
  if fat_dest
    # A program function returns a slice's pointer (see $fat_ret). Its length is not tracked.
    stmts << "(let %#{regi} (ptr #{fat_dest}) (call (ptr #{fat_dest}) #{callee_code} #{argstr}))"
    stmts << "(store (ptr #{fat_dest}) #{dest_addr} %#{regi})"
    stmts << "(let %#{regi + 1} (ptr unsigned_long) (offset #{dest_addr} 8))"
    stmts << "(store unsigned_long %#{regi + 1} (const unsigned_long 0))"
    regi += 2
    stmts << "(goto #{retblk.inspect})"
  elsif dest == "RETURN"
    if $big_ret
      dpt = rust_type_to_pathb(ret, types)
      stmts << "(eval (call void #{callee_code} $\"retval\" #{argstr}))"
    elsif $agg_ret
      dpt = rust_type_to_pathb(ret, types)
      stmts << "(eval (call void #{callee_code} (sret #{dpt} $\"retval\") #{argstr}))"
    elsif ret_void || pathb_ret == "void"
      stmts << "(eval (call void #{callee_code} #{argstr}))"
    else
      r = regi; regi += 1
      stmts << "(let %#{r} #{pathb_ret} (call #{pathb_ret} #{callee_code} #{argstr}))"
      $ret_reg = r
      stmts << "(store #{pathb_ret} $\"retval\" %#{r})"
    end
    stmts << "(goto #{retblk.inspect})"
  else
    if dest_big
      stmts << "(eval (call void #{callee_code} #{dest_addr} #{argstr}))"
    elsif dest_agg
      dpt = rust_type_to_pathb(dest_ty, types)
      stmts << "(eval (call void #{callee_code} (sret #{dpt} #{dest_addr}) #{argstr}))"
    elsif ret_void
      stmts << "(eval (call void #{callee_code} #{argstr}))"
    else
      r = regi; regi += 1
      stmts << "(let %#{r} #{dest_pt} (call #{dest_pt} #{callee_code} #{argstr}))"
      regi = store_dest.call("%#{r}", regi)
    end
    stmts << "(goto #{retblk.inspect})"
  end
  regi
end

def emit_indirect_call(indirect_callee, arg_vals, dest, dest_addr, dest_agg, dest_pt, dest_ty, ret, ret_void, retblk, store_dest, locals, params, param_reg, regi, stmts, types, lines)
  callee_expr = indirect_callee.strip
  cm = callee_expr.match(/^\(\*(.+)\)\.(\d+)$/)
  if cm
    vtaddr, regi = begin
      place_addr("*" + cm[1].strip, types, locals, params, param_reg, stmts, regi)
    rescue
      [nil, regi]
    end
    base_expr = cm[1].strip
    fidx = cm[2].to_i
    vbase, regi = eval_rvalue_operand(base_expr, types, locals, params, param_reg, stmts, regi, lines)
    bty = place_type(base_expr, types, locals, params)
    vty = nil
    if bty
      inner, _ = type_deref_once(bty, types)
      vty = inner if inner
      if vty.nil?
        vty = bty
      else
        vty = vty.strip
        if vty.start_with?("&") || vty.start_with?("*")
          rest = vty.sub(/^&mut\s+|^&move\s+|^&\s*|^\*const\s+|^\*mut\s+|^\*move\s+/, "")
          vty = rest
        end
      end
    end
    foff = fidx * 8; fty2 = nil
    if vty && types.key?(vty) && types[vty][:fields][fidx]
      foff = types[vty][:fields][fidx][:off]
    end
    r1 = regi; regi += 1
    stmts << "(let %#{r1} (ptr (ptr void)) (offset #{vbase} #{foff}))"
    r2 = regi; regi += 1
    stmts << "(let %#{r2} (ptr void) (load (ptr void) %#{r1}))"
    rty = ret_void ? "void" : dest_pt
    argstr = arg_vals.map(&:first).join(' ')
    if dest_agg
      dty = dest == "RETURN" ? ret : dest_ty
      dpt = rust_type_to_pathb(dty, types)
      stmts << "(eval (call void %#{r2} (sret #{dpt} #{dest_addr}) #{argstr}))"
    elsif ret_void
      stmts << "(eval (call void %#{r2} #{argstr}))"
    else
      r3 = regi; regi += 1
      stmts << "(let %#{r3} #{dest_pt} (call #{dest_pt} %#{r2} #{argstr}))"
      regi = store_dest.call("%#{r3}", regi)
    end
  else
    cv, regi = eval_rvalue_operand(callee_expr, types, locals, params, param_reg, stmts, regi, lines)
    rty = ret_void ? "void" : dest_pt
    argstr = arg_vals.map(&:first).join(' ')
    if dest_agg
      dty = dest == "RETURN" ? ret : dest_ty
      dpt = rust_type_to_pathb(dty, types)
      stmts << "(eval (call void #{cv} (sret #{dpt} #{dest_addr}) #{argstr}))"
    elsif ret_void
      stmts << "(eval (call void #{cv} #{argstr}))"
    else
      r3 = regi; regi += 1
      stmts << "(let %#{r3} #{dest_pt} (call #{dest_pt} #{cv} #{argstr}))"
      regi = store_dest.call("%#{r3}", regi)
    end
  end
  stmts << "(goto #{retblk.inspect})"
  regi
end

def emit_call_stmt(ln, blocks, bn, body, byte_scans, clear_regs, iterator_paths, lines, locals, native_scan, negative_offsets, param_reg, params, pathb_ret, ret, regi, stmts, types, call_moves, call_dest)
  m = ln.match(/^CALL (.+?) = (.+) goto (\d+) else (\d+)$/)
  dest = m[1].strip
  call_expr = m[2].strip
  retblk = m[3]
  panicblk = m[4]
  if !$borrow && call_expr.include?("next0g(") &&
     (step = emit_iterator_step(call_expr, dest, blocks[retblk], body, locals, types, iterator_paths, stmts, regi))
    regi = step
    return [regi, call_moves, call_dest]
  end
  s = call_expr.strip
  indirect_callee = nil
  fexpr = nil
  args_str = ""
  find_close = lambda do |str, open_idx|
    depth = 0; instr = false; esc = false
    (open_idx...str.bytesize).each do |j|
      c = str[j]
      if instr
        if esc
          esc = false
        elsif c == "\\"
          esc = true
        elsif c == "\""
          instr = false
        end
        next
      end
      if c == "\""
        instr = true
      elsif c == "("
        depth += 1
      elsif c == ")"
        depth -= 1
        return j if depth == 0
      end
    end
    nil
  end
  if s.start_with?("(")
    close1 = find_close.call(s, 0)
    callee_str = s[1...close1].strip
    rest = s[close1+1..-1].strip
    if rest.start_with?("(")
      close2 = find_close.call(rest, 0)
      args_str = rest[1...close2].strip
    end
    indirect_callee = callee_str
  else
    adepth = 0
    start = nil
    prevc = nil
    paren = s.index("(")
    angle = s.index("<")
    if paren && (angle.nil? || angle > paren)
      start = paren   # (a symbol, as nearly every callee is)
    else
      s.each_char.with_index do |c, i|
        if c == "<"
          adepth += 1
        elsif c == ">"
          adepth -= 1 if adepth > 0 && prevc != "-"
        elsif c == "("
          if adepth == 0
            start = i
            break
          end
        end
        prevc = c
      end
    end
    if start.nil?
      fexpr = s
    else
      fexpr = s[0...start].strip
      close = find_close.call(s, start)
      args_str = close ? s[start+1...close].strip : ""
    end
  end
  genparams = nil
  if fexpr && fexpr.include?("<")
    gm = fexpr.match(/^(.*?)<(.*)>$/)
    if gm
      fexpr = gm[1].strip
      genparams = split_top(gm[2])
    end
  end
  quoted_callee = false
  if fexpr && fexpr =~ /\"([^\"]+)\"/
    fexpr = $1
    quoted_callee = true
  end
  if fexpr == "ZRG2cD8std0_0_02rt10lang_start0g"
    fexpr = "ZRG2cD8std0_0_02rt10lang_start1gT0"
    args_str = args_str.empty? ? "0 u8" : args_str + ", 0 u8"
  end
  raw_args = args_str.empty? ? [] : split_top(args_str)
  raw_args = raw_args.map(&:strip).reject(&:empty?)
  call_moves = raw_args if $borrow
  call_dest = dest if $borrow
  arg_vals = []
  raw_args.each_with_index do |a, ai|
    at = place_type(a, types, locals, params)
    if at == "()" || at == "!" || (at.nil? && a.gsub(/\s/, "") == "()")
      # mrustc's C passes a unit argument as a one-char struct (tUNIT) in a register: a byte here (not to intrinsics).
      arg_vals << ["(const unsigned_char 0)", "()"] unless quoted_callee
      next
    end
    if at.nil? && (a.match(/^[A-Za-z]/).nil? || const_int_value(a))
      # constant or unknown; keep
    end
    if a.strip.start_with?("fn ") && at.nil?
      callee_sig = nil
      callee = fexpr
      if $extern_map && $extern_map[pb_sym(callee)]
        callee = $extern_map[pb_sym(callee)]
      end
      fstart2 = $mir_src.index("fn #{callee}(")
      if fstart2
        fend2 = $mir_src.index(")", fstart2)
        params2 = $mir_src[fstart2...fend2]
        parts2 = split_top(params2.split("(", 2)[1] || "")
        if parts2[ai]
          at = parts2[ai].strip
          at = at.sub(/^&\s*/, "&").strip
        end
      end
    end
    if $borrow && !quoted_callee && at && type_size_align(at, types)[0] == 0 && (fn_item?(at) || !program_item?(fexpr.to_s))
      # A zero-sized value has no storage: a byte stands for it, as for a unit argument.
      arg_vals << ["(const unsigned_char 0)", at]
      next
    end
    v, regi = eval_rvalue_operand(a, types, locals, params, param_reg, stmts, regi, lines, at)
    apt = at ? rust_type_to_pathb(at, types) : nil
    mc128 = a.strip.match(/^([+-]?\d+)\s+(i128|u128)$/)
    if mc128 && at.nil?
      at = mc128[2]
      apt = rust_type_to_pathb(at, types)
    end
    agg_arg = at && (types.key?(at) || at == "i128" || at == "u128" || (at.start_with?("[") && at.include?(";")))
    fat_arg = apt && (apt.start_with?("(struct \"&") || (apt.start_with?("(struct \"*") && !quoted_callee))
    str_arg = a.strip.start_with?('"') && a.strip.end_with?('"')
    if agg_arg || fat_arg || str_arg
      if str_arg
        addr = v
        apt = "(struct \"&str\")"
      elsif mc128
        addr = v
      else
        addr, regi = place_addr(a, types, locals, params, param_reg, stmts, regi)
      end
      fe = $borrow && program_item?(fexpr.to_s) && MonomirStd.fat_elem(at || "&str", types)
      if fe
        # A program function takes a slice's two words (see its parameters).
        stmts << "(let %#{regi} (ptr #{fe}) (load (ptr #{fe}) #{addr}))"
        stmts << "(let %#{regi + 1} (ptr unsigned_long) (offset #{addr} 8))"
        stmts << "(let %#{regi + 2} unsigned_long (load unsigned_long %#{regi + 1}))"
        arg_vals << ["%#{regi}", at] << ["%#{regi + 2}", "usize"]
        regi += 3
        next
      end
      arg_vals << ["(byval #{apt} #{addr})", at || "&str"]
    else
      arg_vals << [v, at]
    end
  end
  dest_ty = dest == "RETURN" ? (pathb_ret == "void" && !$agg_ret ? nil : ret) : place_type(dest, types, locals, params)
  dest_pt = dest == "RETURN" ? ($agg_ret ? rust_type_to_pathb(ret, types) : pathb_ret) : (dest_ty ? rust_type_to_pathb(dest_ty, types) : "unsigned_long")
  ret_void = dest == "RETURN" ? (pathb_ret == "void" && !$agg_ret) : (dest_pt.nil? || dest_pt == "void")
  # A zero-sized result is not stored: its one-byte register value would overwrite the field it shares an offset with.
  ret_void = true if dest != "RETURN" && dest_ty && type_size_align(dest_ty, types)[0] == 0
  dest_agg = !ret_void && dest_pt.start_with?("(") && !dest_pt.start_with?("(ptr") && !dest_pt.start_with?("(fn")
  dest_addr = nil
  if dest_agg
    if dest == "RETURN"
      dest_addr = "$\"retval\""
    else
      dest_addr, regi = place_addr(dest, types, locals, params, param_reg, stmts, regi)
    end
  end
  store_dest = lambda do |val, cur_regi = nil|
    regi = cur_regi if cur_regi
    if val.start_with?("(byval ")
      m = val.match(/^\(byval (.+) (\S+)\)$/)
      if m
        baddr = m[2]
        if dest_agg
          dsz, _ = type_size_align(dest == "RETURN" ? ret : dest_ty, types)
          stmts << "(copy #{dsz} #{dest_addr} #{baddr})"
        elsif dest == "RETURN"
          if !ret_void && pathb_ret != "void"
            r = regi; regi += 1
            stmts << "(let %#{r} #{pathb_ret} (load #{pathb_ret} #{baddr}))"
            $ret_reg = r
            stmts << "(store #{pathb_ret} $\"retval\" %#{r})"
          end
        else
          r = regi; regi += 1
          stmts << "(let %#{r} #{dest_pt} (load #{dest_pt} #{baddr}))"
          regi = store_place(dest, "%#{r}", dest_pt, types, locals, params, param_reg, stmts, regi)
        end
        next regi
      end
    end
    if dest_agg
      dsz, _ = type_size_align(dest == "RETURN" ? ret : dest_ty, types)
      stmts << "(copy #{dsz} #{dest_addr} #{val})"
    elsif dest == "RETURN"
      if !ret_void && pathb_ret != "void"
        r = regi; regi += 1
        stmts << "(let %#{r} #{pathb_ret} #{val})"
        $ret_reg = r
        stmts << "(store #{pathb_ret} $\"retval\" %#{r})"
      end
    else
      r = regi; regi += 1
      stmts << "(let %#{r} #{dest_pt} #{val})"
      regi = store_place(dest, "%#{r}", dest_pt, types, locals, params, param_reg, stmts, regi)
    end
    regi
  end
  call_with_result = lambda do |callee, argstr|
    if dest_agg
      dty = dest == "RETURN" ? ret : dest_ty
      dpt = rust_type_to_pathb(dty, types)
      stmts << "(eval (call void #{callee} (sret #{dpt} #{dest_addr}) #{argstr}))"
    elsif ret_void
      stmts << "(eval (call void #{callee} #{argstr}))"
    else
      r = regi; regi += 1
      stmts << "(let %#{r} #{dest_pt} (call #{dest_pt} #{callee} #{argstr}))"
      store_dest.call("%#{r}")
    end
  end
  is_intrinsic = fexpr && fexpr.match?(/\A[a-z]/) && !fexpr.include?("0g") && !fexpr.include?("ZRG") && !fexpr.include?("ZRI") && !fexpr.include?("ZRQ") && !fexpr.include?("ZRT")
  if is_intrinsic
    iname = fexpr
    iparams = genparams || []
    case iname
    when "black_box", "likely", "unlikely"
      # The identity: the result is the argument.
      store_dest.call(arg_vals[0][0]) if !ret_void && arg_vals.size >= 1
    when "assume", "assert_inhabited", "caller_location", "unreachable"
      unless ret_void
        dty = dest == "RETURN" ? ret : dest_ty
        if dty
          dsz, _ = type_size_align(dty, types)
          if dsz > 0
            daddr = dest == "RETURN" ? "$\"retval\"" : place_addr(dest, types, locals, params, param_reg, stmts, regi)[0]
            clear_or_zero_fill(stmts, daddr, dty, dsz, types, clear_regs)
          end
        end
      end
    when "catch_unwind"
      if arg_vals.size >= 3
        r = regi; regi += 1
        stmts << "(let %#{r} (ptr void) (call (ptr void) #{arg_vals[0][0]} #{arg_vals[1][0]}))"
        if !ret_void && dest_ty
          dpt = rust_type_to_pathb(dest_ty, types)
          stmts << "(store #{dpt} #{dest == "RETURN" ? "$\"retval\"" : place_addr(dest, types, locals, params, param_reg, stmts, regi)[0]} (const #{dpt} 0))"
        end
      elsif !ret_void && dest_ty
        dpt = rust_type_to_pathb(dest_ty, types)
        dsz, _ = type_size_align(dest_ty, types)
        if dsz > 0
          daddr = dest == "RETURN" ? "$\"retval\"" : place_addr(dest, types, locals, params, param_reg, stmts, regi)[0]
          clear_or_zero_fill(stmts, daddr, dest_ty, dsz, types, clear_regs)
        end
      end
    when "transmute", "transmute_unchecked"
      if arg_vals.size >= 1 && !ret_void   # a zero-sized result has nothing to store
        v, at = arg_vals[0]
        if dest_agg && (v.start_with?("%") || v.start_with?("(const "))
          # A scalar (a register or a constant, `transmute::<usize, Alignment>(8)`) into an aggregate: stored.
          spt = at ? rust_type_to_pathb(at, types) : "unsigned_long"
          spt = "unsigned_long" if spt.start_with?("(") && !spt.start_with?("(ptr")
          stmts << "(store #{spt} #{dest_addr} #{v})"
        else
          dpt = dest_ty ? rust_type_to_pathb(dest_ty, types) : nil
          spt = at ? rust_type_to_pathb(at, types) : nil
          if dpt && spt && dpt != spt && !dpt.start_with?("(") && !spt.start_with?("(")
            dq = {"signed_char"=>"w", "unsigned_char"=>"w", "short"=>"w", "unsigned_short"=>"w", "int"=>"w", "unsigned_int"=>"w", "long"=>"l", "unsigned_long"=>"l", "float"=>"s", "double"=>"d", "bool"=>"w"}[dpt]
            sq = {"signed_char"=>"w", "unsigned_char"=>"w", "short"=>"w", "unsigned_short"=>"w", "int"=>"w", "unsigned_int"=>"w", "long"=>"l", "unsigned_long"=>"l", "float"=>"s", "double"=>"d", "bool"=>"w"}[spt]
            if dq && sq && dq != sq
              if (dq == "s" || dq == "d") != (sq == "s" || sq == "d")
                $lit_slots ||= []
                bslot = "bctmp#{$lit_slots.size}"
                $lit_slots << "(slot #{bslot.inspect} unsigned_long 8 8)"
                stmts << "(store #{spt} $\"#{bslot}\" #{v})"
                r = regi; regi += 1
                stmts << "(let %#{r} #{dpt} (load #{dpt} $\"#{bslot}\"))"
                store_dest.call("%#{r}")
              else
                r = regi; regi += 1
                stmts << "(let %#{r} #{dpt} (bitcast #{dpt} #{v}))"
                store_dest.call("%#{r}")
              end
            else
              store_dest.call(v)
            end
          else
            store_dest.call(v)
          end
        end
      end
    when "unchecked_add", "unchecked_sub", "unchecked_mul", "unchecked_div", "unchecked_rem", "exact_div",
         "unchecked_shl", "unchecked_shr", "wrapping_sub", "wrapping_mul", "wrapping_add"
      ty = dest_ty ? rust_type_to_pathb(dest_ty, types) : "unsigned_long"
      if ty == "(struct \"i128\")" || ty == "(struct \"u128\")"
        # 128-bit: the halves through the binop's 128-bit path, whose result is a slot.
        bop = { "add" => "+", "sub" => "-", "mul" => "*", "div" => "/", "rem" => "%", "shl" => "<<", "shr" => ">>" }[iname[/[a-z]+\z/]]
        if bop && arg_vals.size >= 2
          adr = ->(v) { (m = v.match(/^\(byval .+ (\S+)\)$/)) ? m[1] : v }
          out, _, regi = eval_binop128(bop, adr.(arg_vals[0][0]), adr.(arg_vals[1][0]), raw_args[0], raw_args[1],
                                       ty.include?("i128"), types, locals, params, param_reg, stmts, regi)
          store_dest.call("(byval #{ty} #{out})")
        end
      elsif arg_vals.size >= 2
        op = { "add" => "wadd", "sub" => "wsub", "mul" => "wmul", "div" => "cdiv", "rem" => "crem",
               "shl" => "cshl", "shr" => "cshr" }[iname[/[a-z]+\z/]]
        r = regi; regi += 1
        stmts << "(let %#{r} #{ty} (#{op} #{ty} #{arg_vals[0][0]} #{arg_vals[1][0]}))"
        store_dest.call("%#{r}")
      end
    when "saturating_add", "saturating_sub"
      ty = dest_ty ? rust_type_to_pathb(dest_ty, types) : "unsigned_long"
      if (ty == "(struct \"i128\")" || ty == "(struct \"u128\")") && arg_vals.size >= 2 && dest_addr
        # 128-bit: the wrapping result, then the bound where it overflowed (selected with a mask on each half).
        sg = ty.include?("i128")
        add = iname == "saturating_add"
        adr = ->(v) { (m = v.match(/^\(byval .+ (\S+)\)$/)) ? m[1] : v }
        pa = adr.(arg_vals[0][0]); pb = adr.(arg_vals[1][0])
        out, _, regi = eval_binop128(add ? "+" : "-", pa, pb, raw_args[0], raw_args[1], sg, types, locals, params, param_reg, stmts, regi)
        half = lambda do |base, off|
          if off == 0
            r = regi; regi += 1
            stmts << "(let %#{r} unsigned_long (load unsigned_long #{base}))"
          else
            q = regi; r = regi + 1; regi += 2
            stmts << "(let %#{q} (ptr unsigned_long) (offset #{base} #{off}))"
            stmts << "(let %#{r} unsigned_long (load unsigned_long %#{q}))"
          end
          "%#{r}"
        end
        rlo = half.(out, 0); rhi = half.(out, 8)
        if sg
          ahi = half.(pa, 8); bhi = half.(pb, 8)
          # overflow: the sign of the result differs from a's, and b's sign agrees with a's (add) or not (sub)
          x1 = regi; x2 = regi + 1; ov = regi + 2; sa = regi + 3; slo = regi + 4; shi = regi + 5; regi += 6
          stmts << "(let %#{x1} unsigned_long (xor unsigned_long #{ahi} #{rhi}))"
          stmts << "(let %#{x2} unsigned_long (xor unsigned_long #{ahi} #{bhi}))"
          if add
            n = regi; regi += 1
            stmts << "(let %#{n} unsigned_long (not unsigned_long %#{x2}))"
            stmts << "(let %#{ov} unsigned_long (and unsigned_long %#{x1} %#{n}))"
          else
            stmts << "(let %#{ov} unsigned_long (and unsigned_long %#{x1} %#{x2}))"
          end
          o1 = regi; regi += 1
          stmts << "(let %#{o1} unsigned_long (cshr unsigned_long %#{ov} (const unsigned_long 63)))"
          stmts << "(let %#{sa} unsigned_long (cshr unsigned_long #{ahi} (const unsigned_long 63)))"
          # the bound: a < 0 gives MIN (lo 0, hi 1 << 63), else MAX (lo all ones, hi (1 << 63) - 1)
          stmts << "(let %#{slo} unsigned_long (wsub unsigned_long %#{sa} (const unsigned_long 1)))"
          stmts << "(let %#{shi} unsigned_long (wadd unsigned_long (const unsigned_long 9223372036854775807) %#{sa}))"
          ovf = "%#{o1}"; satlo = "%#{slo}"; sathi = "%#{shi}"
        else
          c = regi; regi += 1
          lt, _, regi = add ? eval_binop128("<", out, pa, "", "0 u128", false, types, locals, params, param_reg, stmts, regi) :
                              eval_binop128("<", pa, pb, "", "0 u128", false, types, locals, params, param_reg, stmts, regi)
          stmts << "(let %#{c} unsigned_long (iconv unsigned_long #{lt}))"
          ovf = "%#{c}"
          satlo = add ? "(const unsigned_long 18446744073709551615)" : "(const unsigned_long 0)"
          sathi = satlo
        end
        # mask = -ovf: all ones when it overflowed
        mk = regi; nm = regi + 1; regi += 2
        stmts << "(let %#{mk} unsigned_long (wsub unsigned_long (const unsigned_long 0) #{ovf}))"
        stmts << "(let %#{nm} unsigned_long (not unsigned_long %#{mk}))"
        [[rlo, satlo, 0], [rhi, sathi, 8]].each do |rv, sv, off|
          a = regi; b = regi + 1; v = regi + 2; regi += 3
          stmts << "(let %#{a} unsigned_long (and unsigned_long #{rv} %#{nm}))"
          stmts << "(let %#{b} unsigned_long (and unsigned_long #{sv} %#{mk}))"
          stmts << "(let %#{v} unsigned_long (or unsigned_long %#{a} %#{b}))"
          if off == 0
            stmts << "(store unsigned_long #{dest_addr} %#{v})"
          else
            q = regi; regi += 1
            stmts << "(let %#{q} (ptr unsigned_long) (offset #{dest_addr} 8))"
            stmts << "(store unsigned_long %#{q} %#{v})"
          end
        end
      elsif arg_vals.size >= 2
        op = iname.include?("sub") ? "wsub" : "wadd"
        bits = ty.include?("char") || ty == "bool" ? 8 : (ty.include?("short") ? 16 : (ty == "int" || ty == "unsigned_int" ? 32 : 64))
        ssigned = !ty.include?("unsigned") && ty != "bool"
        if bits < 64
          a64 = regi; regi += 1
          b64 = regi; regi += 1
          stmts << "(let %#{a64} long (iconv long #{arg_vals[0][0]}))"
          stmts << "(let %#{b64} long (iconv long #{arg_vals[1][0]}))"
          rr = regi; regi += 1
          o2 = op == "wadd" ? "wadd" : "wsub"
          stmts << "(let %#{rr} long (#{o2} long %#{a64} %#{b64}))"
          if ssigned
            mn = -(1 << (bits - 1)); mx = (1 << (bits - 1)) - 1
          else
            mn = 0; mx = (1 << bits) - 1
          end
          rlo = regi; regi += 1
          stmts << "(let %#{rlo} bool (lt.s long %#{rr} (const long #{mn})))"
          rhi = regi; regi += 1
          stmts << "(let %#{rhi} bool (lt.s long (const long #{mx}) %#{rr}))"
          rcl = regi; regi += 1
          stmts << "(let %#{rcl} long (const long #{mn}))"
          rcl2 = regi; regi += 1
          stmts << "(let %#{rcl2} long (const long #{mx}))"
          rtmp = regi; regi += 1
          $lit_slots ||= []
          $lit_slots << "(slot \"sattmp#{rtmp}\" long 8 8)"
          stmts << "(store long $\"sattmp#{rtmp}\" %#{rr})"
          stmts << "(if %#{rlo} (then (store long $\"sattmp#{rtmp}\" %#{rcl})))"
          stmts << "(if %#{rhi} (then (store long $\"sattmp#{rtmp}\" %#{rcl2})))"
          rfin = regi; regi += 1
          stmts << "(let %#{rfin} long (load long $\"sattmp#{rtmp}\"))"
          r = regi; regi += 1
          stmts << "(let %#{r} #{ty} (iconv #{ty} %#{rfin}))"
          store_dest.call("%#{r}")
        else
          r = regi; regi += 1
          stmts << "(let %#{r} #{ty} (#{op} #{ty} #{arg_vals[0][0]} #{arg_vals[1][0]}))"
          store_dest.call("%#{r}")
        end
      end
    when "saturating_mul"
      op = "wmul"
      ty = dest_ty ? rust_type_to_pathb(dest_ty, types) : "unsigned_long"
      if arg_vals.size >= 2
        r = regi; regi += 1
        stmts << "(let %#{r} #{ty} (#{op} #{ty} #{arg_vals[0][0]} #{arg_vals[1][0]}))"
        store_dest.call("%#{r}")
      end
    when "sqrtf32", "sqrtf64", "sinf32", "sinf64", "cosf32", "cosf64",
         "expf32", "expf64", "exp2f32", "exp2f64", "logf32", "logf64",
         "log2f32", "log2f64", "log10f32", "log10f64", "fabsf32", "fabsf64",
         "floorf32", "floorf64", "ceilf32", "ceilf64", "truncf32", "truncf64",
         "roundf32", "roundf64", "round_ties_even_f32", "round_ties_even_f64",
         "powf32", "powf64", "powif32", "powif64", "fmaf32", "fmaf64", "fmuladdf32", "fmuladdf64"
      is32 = iname.end_with?("f32")
      base = iname.sub(/_?f(32|64)$/, "")
      # powi takes an i32 exponent. Keep it in an integer argument register for libgcc.
      if base == "powi"
        fn = is32 ? "__powisf2" : "__powidf2"
      else
        base = "roundeven" if base == "round_ties_even"
        base = "fma" if base == "fmuladd"
        fn = is32 ? base + "f" : base
      end
      ty = dest_ty ? rust_type_to_pathb(dest_ty, types) : "double"
      if arg_vals.size >= 1
        r = regi; regi += 1
        stmts << "(let %#{r} #{ty} (call #{ty} &\"#{fn}\" #{arg_vals.map(&:first).join(' ')}))"
        store_dest.call("%#{r}")
      end
    when "add_with_overflow", "mul_with_overflow", "sub_with_overflow"
      op = iname.include?("sub") ? "wsub" : (iname.start_with?("add") ? "wadd" : "wmul")
      ty = iparams[0] ? rust_type_to_pathb(iparams[0], types) : "unsigned_long"
      if ty == "(struct \"i128\")" || ty == "(struct \"u128\")"
        # 128-bit: the halves inline for + and -, libgcc's multiply (and __muloti4, or a division check) for *.
        signed = ty.include?("i128")
        if arg_vals.size >= 2
          adr = ->(v) { (m = v.match(/^\(byval .+ (\S+)\)$/)) ? m[1] : v }
          pa = adr.(arg_vals[0][0]); pb = adr.(arg_vals[1][0])
          addr, regi = place_addr(dest, types, locals, params, param_reg, stmts, regi)
          flag_off = 0; val_off = 8
          dty = place_type(dest, types, locals, params)
          (dty && types[dty] && types[dty][:fields] || []).each { |f| f[:type] == "bool" ? flag_off = f[:off] : val_off = f[:off] }
          half = lambda do |base, off|
            if off == 0
              rr = regi; regi += 1
              stmts << "(let %#{rr} unsigned_long (load unsigned_long #{base}))"
            else
              ro = regi; regi += 1
              stmts << "(let %#{ro} (ptr unsigned_long) (offset #{base} #{off}))"
              rr = regi; regi += 1
              stmts << "(let %#{rr} unsigned_long (load unsigned_long %#{ro}))"
            end
            "%#{rr}"
          end
          let = lambda do |t, e|
            rr = regi; regi += 1
            stmts << "(let %#{rr} #{t} #{e})"
            "%#{rr}"
          end
          rvp = let.("(ptr unsigned_long)", "(offset #{addr} #{val_off})")
          rfp = let.("(ptr bool)", "(offset #{addr} #{flag_off})")
          alo = half.(pa, 0); ahi = half.(pa, 8); blo = half.(pb, 0); bhi = half.(pb, 8)
          if op == "wadd" || op == "wsub"
            lo = let.("unsigned_long", "(#{op} unsigned_long #{alo} #{blo})")
            c = let.("bool", op == "wadd" ? "(lt.u unsigned_long #{lo} #{alo})" : "(lt.u unsigned_long #{alo} #{lo})")
            ci = let.("unsigned_long", "(iconv unsigned_long #{c})")
            h1 = let.("unsigned_long", "(#{op} unsigned_long #{ahi} #{bhi})")
            hi = let.("unsigned_long", "(#{op} unsigned_long #{h1} #{ci})")
            if signed
              # Overflow: the operands' signs agree (add) or differ (sub), and the result's sign is not a's.
              sa = let.("bool", "(lt.s long #{ahi} (const long 0))")
              sb = let.("bool", "(lt.s long #{bhi} (const long 0))")
              sr = let.("bool", "(lt.s long #{hi} (const long 0))")
              same = let.("bool", "(#{op == "wadd" ? "eq" : "ne"} bool #{sa} #{sb})")
              flip = let.("bool", "(ne bool #{sr} #{sa})")
              ovf = let.("bool", "(and bool #{same} #{flip})")
            else
              # The carry or borrow out of the high halves (in either of their two steps).
              o1 = let.("bool", op == "wadd" ? "(lt.u unsigned_long #{h1} #{ahi})" : "(lt.u unsigned_long #{ahi} #{h1})")
              o2 = let.("bool", op == "wadd" ? "(lt.u unsigned_long #{hi} #{h1})" : "(lt.u unsigned_long #{h1} #{hi})")
              ovf = let.("bool", "(or bool #{o1} #{o2})")
            end
            stmts << "(store unsigned_long #{rvp} #{lo})"
            rhp = let.("(ptr unsigned_long)", "(offset #{rvp} 8)")
            stmts << "(store unsigned_long #{rhp} #{hi})"
            stmts << "(store bool #{rfp} #{ovf})"
          elsif signed
            $lit_slots ||= []
            os = "i128ovf#{$lit_slots.size}"
            $lit_slots << "(slot #{os.inspect} int 4 4)"
            stmts << "(eval (call void &\"__muloti4\" (sret #{ty} #{rvp}) (byval #{ty} #{pa}) (byval #{ty} #{pb}) $\"#{os}\"))"
            ov = let.("int", "(load int $\"#{os}\")")
            stmts << "(store bool #{rfp} #{let.("bool", "(ne int #{ov} (const int 0))")})"
          else
            # The product overflowed when a is not 0 and product / a is not b (a 0 divisor is made 1).
            stmts << "(eval (call void &\"__multi3\" (sret #{ty} #{rvp}) (byval #{ty} #{pa}) (byval #{ty} #{pb})))"
            $lit_slots ||= []
            ds = "i128tmp#{$lit_slots.size}"
            $lit_slots << "(slot #{ds.inspect} #{ty} 16 8)"
            qs = "i128tmp#{$lit_slots.size}"
            $lit_slots << "(slot #{qs.inspect} #{ty} 16 8)"
            az = let.("unsigned_long", "(or unsigned_long #{alo} #{ahi})")
            z = let.("bool", "(eq unsigned_long #{az} (const unsigned_long 0))")
            zi = let.("unsigned_long", "(iconv unsigned_long #{z})")
            dlo = let.("unsigned_long", "(wadd unsigned_long #{alo} #{zi})")
            stmts << "(store unsigned_long $\"#{ds}\" #{dlo})"
            dh = let.("(ptr unsigned_long)", "(offset $\"#{ds}\" 8)")
            stmts << "(store unsigned_long #{dh} #{ahi})"
            stmts << "(eval (call void &\"__udivti3\" (sret #{ty} $\"#{qs}\") (byval #{ty} #{rvp}) (byval #{ty} $\"#{ds}\")))"
            qlo = half.("$\"#{qs}\"", 0); qhi = half.("$\"#{qs}\"", 8)
            n1 = let.("bool", "(ne unsigned_long #{qlo} #{blo})")
            n2 = let.("bool", "(ne unsigned_long #{qhi} #{bhi})")
            ne = let.("bool", "(or bool #{n1} #{n2})")
            nz = let.("bool", "(ne bool #{z} (const bool 1))")
            stmts << "(store bool #{rfp} #{let.("bool", "(and bool #{nz} #{ne})")})"
          end
        end
      elsif arg_vals.size >= 2
        r = regi; regi += 1
        stmts << "(let %#{r} #{ty} (#{op} #{ty} #{arg_vals[0][0]} #{arg_vals[1][0]}))"
        addr, regi = place_addr(dest, types, locals, params, param_reg, stmts, regi)
        # The (T, bool) tuple's fields are where its type record puts them (mrustc may put the bool first).
        flag_off = 8; val_off = 0
        dty = place_type(dest, types, locals, params)
        if dty && types[dty] && types[dty][:fields]
          types[dty][:fields].each do |f|
            if f[:type] == "bool" && ty != "bool"
              flag_off = f[:off]
            else
              val_off = f[:off]
            end
          end
        end
        if val_off == 0
          stmts << "(store #{ty} #{addr} %#{r})"
        else
          rvo = regi; regi += 1
          stmts << "(let %#{rvo} (ptr #{ty}) (offset #{addr} #{val_off}))"
          stmts << "(store #{ty} %#{rvo} %#{r})"
        end
        r2 = regi; regi += 1
        stmts << "(let %#{r2} (ptr bool) (offset #{addr} #{flag_off}))"
        ro = regi; regi += 1
        a64 = regi; regi += 1
        b64 = regi; regi += 1
        stmts << "(let %#{a64} long (iconv long #{arg_vals[0][0]}))"
        stmts << "(let %#{b64} long (iconv long #{arg_vals[1][0]}))"
        rr = regi; regi += 1
        o2 = op == "wadd" ? "wadd" : (op == "wsub" ? "wsub" : "wmul")
        stmts << "(let %#{rr} long (#{o2} long %#{a64} %#{b64}))"
        bits = ty.include?("char") || ty == "bool" ? 8 : (ty.include?("short") ? 16 : (ty == "int" || ty == "unsigned_int" ? 32 : 64))
        ssigned = !ty.include?("unsigned") && ty != "bool"
        if bits < 64
          if ssigned
            mn = -(1 << (bits - 1)); mx = (1 << (bits - 1)) - 1
          else
            mn = 0; mx = (1 << bits) - 1
          end
          rlo = regi; regi += 1
          stmts << "(let %#{rlo} bool (lt.s long %#{rr} (const long #{mn})))"
          rhi = regi; regi += 1
          stmts << "(let %#{rhi} bool (lt.s long (const long #{mx}) %#{rr}))"
          stmts << "(let %#{ro} bool (or bool %#{rlo} %#{rhi}))"
        else
          if ssigned
            rhi = regi; regi += 1
            stmts << "(let %#{rhi} long (cshr long %#{rr} (const long 63)))"
            ra = regi; regi += 1
            stmts << "(let %#{ra} long (cshr long %#{a64} (const long 63)))"
            rb = regi; regi += 1
            stmts << "(let %#{rb} long (cshr long %#{b64} (const long 63)))"
            if op == "wadd"
              r1 = regi; regi += 1
              stmts << "(let %#{r1} bool (eq long %#{ra} %#{rb}))"
              r2b = regi; regi += 1
              stmts << "(let %#{r2b} bool (ne long %#{rhi} %#{ra}))"
              stmts << "(let %#{ro} bool (and bool %#{r1} %#{r2b}))"
            elsif op == "wsub"
              r1 = regi; regi += 1
              stmts << "(let %#{r1} bool (ne long %#{ra} %#{rb}))"
              r2b = regi; regi += 1
              stmts << "(let %#{r2b} bool (ne long %#{rhi} %#{ra}))"
              stmts << "(let %#{ro} bool (and bool %#{r1} %#{r2b}))"
            else
              # The product overflowed when dividing it by a (not 0, not -1) does not give b back, or when
              # a is -1 and b is the minimum. The divisor is never 0 or -1 (cdiv traps on both).
              rz = regi; regi += 1
              stmts << "(let %#{rz} bool (eq long %#{a64} (const long 0)))"
              rm1 = regi; regi += 1
              stmts << "(let %#{rm1} bool (eq long %#{a64} (const long -1)))"
              rsk = regi; regi += 1
              stmts << "(let %#{rsk} bool (or bool %#{rz} %#{rm1}))"
              rdz = regi; regi += 1
              stmts << "(let %#{rdz} long (iconv long %#{rz}))"
              rdm = regi; regi += 1
              stmts << "(let %#{rdm} long (iconv long %#{rm1}))"
              rdm2 = regi; regi += 1
              stmts << "(let %#{rdm2} long (wadd long %#{rdm} %#{rdm}))"
              rd1 = regi; regi += 1
              stmts << "(let %#{rd1} long (wadd long %#{a64} %#{rdz}))"
              rd = regi; regi += 1
              stmts << "(let %#{rd} long (wadd long %#{rd1} %#{rdm2}))"
              rq = regi; regi += 1
              stmts << "(let %#{rq} long (cdiv long %#{rr} %#{rd}))"
              rq2 = regi; regi += 1
              stmts << "(let %#{rq2} bool (ne long %#{rq} %#{b64}))"
              rnsk = regi; regi += 1
              stmts << "(let %#{rnsk} bool (ne bool %#{rsk} (const bool 1)))"
              rmn = regi; regi += 1
              stmts << "(let %#{rmn} bool (and bool %#{rnsk} %#{rq2}))"
              rb2 = regi; regi += 1
              stmts << "(let %#{rb2} bool (eq long %#{b64} (const long -9223372036854775808)))"
              rmn2 = regi; regi += 1
              stmts << "(let %#{rmn2} bool (and bool %#{rm1} %#{rb2}))"
              stmts << "(let %#{ro} bool (or bool %#{rmn} %#{rmn2}))"
            end
          else
            if op == "wmul"
              # Overflow when a is not 0 and the product divided by a is not b; the divisor is a, or 1 when a is 0.
              rz = regi; regi += 1
              stmts << "(let %#{rz} bool (eq unsigned_long %#{a64} (const unsigned_long 0)))"
              rdz = regi; regi += 1
              stmts << "(let %#{rdz} unsigned_long (iconv unsigned_long %#{rz}))"
              rd = regi; regi += 1
              stmts << "(let %#{rd} unsigned_long (wadd unsigned_long %#{a64} %#{rdz}))"
              rq = regi; regi += 1
              stmts << "(let %#{rq} unsigned_long (cdiv unsigned_long %#{rr} %#{rd}))"
              rq2 = regi; regi += 1
              stmts << "(let %#{rq2} bool (ne unsigned_long %#{rq} %#{b64}))"
              rnz = regi; regi += 1
              stmts << "(let %#{rnz} bool (ne bool %#{rz} (const bool 1)))"
              stmts << "(let %#{ro} bool (and bool %#{rnz} %#{rq2}))"
            else
              if op == "wadd"
                stmts << "(let %#{ro} bool (lt.u unsigned_long %#{rr} %#{a64}))"
              else
                stmts << "(let %#{ro} bool (lt.u unsigned_long %#{a64} %#{rr}))"
              end
            end
          end
        end
        stmts << "(store bool %#{r2} %#{ro})"
      end
    when "offset"
      abstracted("arithmetic on a raw pointer")
      if arg_vals.size >= 2
        dty = dest_ty ? rust_type_to_pathb(dest_ty, types) : "(ptr unsigned_char)"
        ety = iparams[0] ? iparams[0].sub(/^\*(const|mut|move)\s+/, "") : "u8"
        es, _ = type_size_align(ety, types)
        es = 1 if es == 0
        es = -es if !$borrow && negative_offsets[bn]
        cnt = const_int_value(raw_args[1])
        if cnt
          off = cnt[0].to_i * es
          r = regi; regi += 1
          stmts << "(let %#{r} #{dty} (offset #{arg_vals[0][0]} #{off}))"
          store_dest.call("%#{r}")
        else
          r = regi; regi += 1
          stmts << "(let %#{r} #{dty} (index #{arg_vals[0][0]} #{arg_vals[1][0]} #{es}))"
          store_dest.call("%#{r}")
        end
      end
    when "copy_nonoverlapping"
      if arg_vals.size >= 3
        ety = iparams[0] || "u8"
        es, _ = type_size_align(ety, types)
        cnt = const_int_value(raw_args[2])
        if cnt
          total = cnt[0].to_i * es
          stmts << "(copy #{total} #{arg_vals[1][0]} #{arg_vals[0][0]})"
        else
          r = regi; regi += 1
          stmts << "(let %#{r} unsigned_long (wmul unsigned_long #{arg_vals[2][0]} (const unsigned_long #{es})))"
          stmts << "(copy.dyn %#{r} #{arg_vals[1][0]} #{arg_vals[0][0]})" if false
          stmts << "(eval (call void &\"memcpy\" #{arg_vals[1][0]} #{arg_vals[0][0]} %#{r}))"
        end
      end
    when "write_bytes"
      # write_bytes(dst, byte, count): count values of the type set to the byte.
      if arg_vals.size >= 3
        cnt = const_int_value(raw_args[2])
        es, _ = type_size_align(iparams[0] || "u8", types)
        bv = const_int_value(raw_args[1])
        if cnt && bv && bv[0].to_i == 0
          stmts << "(zero-fill #{cnt[0].to_i * es} #{arg_vals[0][0]})"
        else
          r = regi; regi += 1
          stmts << "(let %#{r} unsigned_long (wmul unsigned_long #{arg_vals[2][0]} (const unsigned_long #{es})))"
          b = regi; regi += 1
          stmts << "(let %#{b} int (iconv int #{arg_vals[1][0]}))"
          stmts << "(eval (call void &\"memset\" #{arg_vals[0][0]} %#{b} %#{r}))"
        end
      end
    when "ptr_offset_from_unsigned", "ptr_offset_from"
      ty = dest_ty ? rust_type_to_pathb(dest_ty, types) : "long"
      if arg_vals.size >= 2
        ety = iparams[0] ? iparams[0].sub(/^\*(const|mut|move)\s+/, "") : "u8"
        es, _ = type_size_align(ety, types)
        es = 1 if es == 0
        r = regi; regi += 1
        stmts << "(let %#{r} #{ty} (wsub #{ty} #{arg_vals[0][0]} #{arg_vals[1][0]}))"
        if es != 1
          r2 = regi; regi += 1
          stmts << "(let %#{r2} #{ty} (cdiv #{ty} %#{r} (const #{ty} #{es})))"
          store_dest.call("%#{r2}")
        else
          store_dest.call("%#{r}")
        end
      end
    when "arith_offset"
      abstracted("arithmetic on a raw pointer")
      if arg_vals.size >= 2
        dty = dest_ty ? rust_type_to_pathb(dest_ty, types) : "(ptr unsigned_char)"
        ety = iparams[0] ? iparams[0].sub(/^\*(const|mut|move)\s+/, "") : "u8"
        es, _ = type_size_align(ety, types)
        es = 1 if es == 0
        r = regi; regi += 1
        stmts << "(let %#{r} #{dty} (index #{arg_vals[0][0]} #{arg_vals[1][0]} #{es}))"
        store_dest.call("%#{r}")
      end
    when "drop_in_place"
      if arg_vals.size >= 1 && iparams.size >= 1
        tt = iparams[0]
        glue = types.key?(tt) ? types[tt][:drop] : nil
        if glue
          stmts << "(eval (call void &\"#{pb_sym(glue)}\" #{arg_vals[0][0]}))"
        end
      end
    when "three_way_compare"
      # Ordering's discriminant: -1, 0 or 1 by the operands' order, stored to the one-byte result.
      t = iparams[0] || "usize"
      if arg_vals.size >= 2 && dest_addr && !(t == "i128" || t == "u128")
        at = rust_type_to_pathb(t, types)
        sg = t.start_with?("i") ? "s" : "u"
        rl = regi; rg = regi + 1; rl8 = regi + 2; rg8 = regi + 3; rv = regi + 4; regi += 5
        stmts << "(let %#{rl} bool (lt.#{sg} #{at} #{arg_vals[0][0]} #{arg_vals[1][0]}))"
        stmts << "(let %#{rg} bool (lt.#{sg} #{at} #{arg_vals[1][0]} #{arg_vals[0][0]}))"
        stmts << "(let %#{rl8} signed_char (iconv signed_char %#{rl}))"
        stmts << "(let %#{rg8} signed_char (iconv signed_char %#{rg}))"
        stmts << "(let %#{rv} signed_char (wsub signed_char %#{rg8} %#{rl8}))"
        stmts << "(store signed_char #{dest_addr} %#{rv})"
      end
    when "size_of", "align_of"
      ty = dest_ty ? rust_type_to_pathb(dest_ty, types) : "unsigned_long"
      t = iparams[0] || "u8"
      sz, al = type_size_align(t, types)
      v = iname == "size_of" ? sz : al
      store_dest.call("(const #{ty} #{v})")
    when "copy"
      # memmove: the ranges may overlap (copy(src, dst, count)).
      if arg_vals.size >= 3
        es, _ = type_size_align(iparams[0] || "u8", types)
        r = regi; regi += 1
        stmts << "(let %#{r} unsigned_long (wmul unsigned_long #{arg_vals[2][0]} (const unsigned_long #{es})))"
        stmts << "(eval (call void &\"memmove\" #{arg_vals[1][0]} #{arg_vals[0][0]} %#{r}))"
      end
    when "abort"
      stmts << "(eval (call void &\"abort\"))"
    when "assert_zero_valid", "assert_mem_uninitialized_valid", "cold_path"
      # No code: mrustc has checked these.
    when "is_val_statically_known", "ub_checks"
      ty = dest_ty ? rust_type_to_pathb(dest_ty, types) : "bool"
      store_dest.call("(const #{ty} 0)")
    when "volatile_load", "unaligned_volatile_load"
      if arg_vals.size >= 1 && dest_ty
        dpt = rust_type_to_pathb(dest_ty, types)
        if dest_agg
          dsz, _ = type_size_align(dest_ty, types)
          stmts << "(copy #{dsz} #{dest_addr} #{arg_vals[0][0]})"
        else
          r = regi; regi += 1
          stmts << "(let %#{r} #{dpt} (load #{dpt} #{arg_vals[0][0]}))"
          store_dest.call("%#{r}")
        end
      end
    when "volatile_store", "unaligned_volatile_store"
      if arg_vals.size >= 2
        vt = arg_vals[1][1] || iparams[0]
        vpt = vt ? rust_type_to_pathb(vt, types) : "unsigned_long"
        if (m = arg_vals[1][0].match(/^\(byval .+ (\S+)\)$/))
          vsz, _ = type_size_align(vt, types)
          stmts << "(copy #{vsz} #{arg_vals[0][0]} #{m[1]})"
        else
          stmts << "(store #{vpt} #{arg_vals[0][0]} #{arg_vals[1][0]})"
        end
      end
    when "raw_eq"
      # The bytes of two values of the type, compared.
      if arg_vals.size >= 2
        sz, _ = type_size_align(iparams[0] || "u8", types)
        ty = dest_ty ? rust_type_to_pathb(dest_ty, types) : "bool"
        r = regi; regi += 1
        stmts << "(let %#{r} int (call int &\"memcmp\" #{arg_vals[0][0]} #{arg_vals[1][0]} (const unsigned_long #{sz})))"
        r2 = regi; regi += 1
        stmts << "(let %#{r2} bool (eq int %#{r} (const int 0)))"
        store_dest.call("(iconv #{ty} %#{r2})")
      end
    when "forget"
      # No code: the value is not dropped.
    when "minnumf32", "minnumf64", "maxnumf32", "maxnumf64", "copysignf32", "copysignf64"
      # libm's fmin, fmax and copysign (f suffix for f32).
      if arg_vals.size >= 2
        fty = iname.end_with?("32") ? "float" : "double"
        fn = { "minnum" => "fmin", "maxnum" => "fmax", "copysign" => "copysign" }[iname[0...-3]]
        fn += "f" if fty == "float"
        r = regi; regi += 1
        stmts << "(let %#{r} #{fty} (call #{fty} &\"#{fn}\" #{arg_vals[0][0]} #{arg_vals[1][0]}))"
        store_dest.call("%#{r}")
      end
    when "float_to_int_unchecked"
      if arg_vals.size >= 1 && dest_ty
        ity = rust_type_to_pathb(dest_ty, types)
        if (dest_ty == "i128" || dest_ty == "u128") && dest_addr
          # libgcc's __fix[uns][sd]fti
          fn = "__fix#{dest_ty == "u128" ? "uns" : ""}#{iparams[0] == "f32" ? "s" : "d"}fti"
          stmts << "(eval (call void &\"#{fn}\" (sret #{ity} #{dest_addr}) #{arg_vals[0][0]}))"
        else
          store_dest.call("(cf2i #{ity} #{arg_vals[0][0]})")
        end
      end
    when "rotate_left", "rotate_right", "bswap", "bitreverse"
      t = iparams[0] || "u64"
      ty = rust_type_to_pathb(t, types)
      # The bytes (bswap) or the bits (bitreverse) of a 64-bit register reversed; returns the register.
      rev64 = lambda do |v|
        steps = [[0x00ff00ff00ff00ff, 8], [0x0000ffff0000ffff, 16], [0x00000000ffffffff, 32]]
        steps = [[0x5555555555555555, 1], [0x3333333333333333, 2], [0x0f0f0f0f0f0f0f0f, 4]] + steps if iname == "bitreverse"
        steps.each do |mask, sh|
          a = regi; b = regi + 1; c = regi + 2; d = regi + 3; e = regi + 4; regi += 5
          stmts << "(let %#{a} unsigned_long (cshr unsigned_long #{v} (const unsigned_long #{sh})))"
          stmts << "(let %#{b} unsigned_long (and unsigned_long %#{a} (const unsigned_long #{mask})))"
          stmts << "(let %#{c} unsigned_long (and unsigned_long #{v} (const unsigned_long #{mask})))"
          stmts << "(let %#{d} unsigned_long (cshl unsigned_long %#{c} (const unsigned_long #{sh})))"
          stmts << "(let %#{e} unsigned_long (or unsigned_long %#{b} %#{d}))"
          v = "%#{e}"
        end
        v
      end
      if arg_vals.size >= 1 && (t == "u128" || t == "i128") && dest_addr
        # 128-bit: the halves swapped and each reversed; a rotation is two shifts (of at most 127) and an or.
        src = (m = arg_vals[0][0].match(/^\(byval .+ (\S+)\)$/)) ? m[1] : arg_vals[0][0]
        sg = t == "i128"
        if iname.start_with?("rotate")
          s = regi; s2 = regi + 1; regi += 2
          stmts << "(let %#{s} unsigned_int (and unsigned_int (iconv unsigned_int #{arg_vals[1][0]}) (const unsigned_int 127)))"
          stmts << "(let %#{s2} unsigned_int (wsub unsigned_int (const unsigned_int 127) %#{s}))"
          # rotate_left: (x << s) | ((x >> 1) >> (127 - s)); rotate_right with the shifts the other way. Unsigned
          # shifts: the value is taken as u128.
          near, far = iname == "rotate_left" ? ["<<", ">>"] : [">>", "<<"]
          a, _, regi = eval_binop128(near, src, "%#{s}", "", "0 u32", false, types, locals, params, param_reg, stmts, regi)
          b, _, regi = eval_binop128(far, src, "(const unsigned_int 1)", "", "0 u32", false, types, locals, params, param_reg, stmts, regi)
          c, _, regi = eval_binop128(far, b, "%#{s2}", "", "0 u32", false, types, locals, params, param_reg, stmts, regi)
          out, _, regi = eval_binop128("|", a, c, "", "0 u32", sg, types, locals, params, param_reg, stmts, regi)
          stmts << "(copy 16 #{dest_addr} #{out})"
        else
          lo = regi; hp = regi + 1; hi = regi + 2; regi += 3
          stmts << "(let %#{lo} unsigned_long (load unsigned_long #{src}))"
          stmts << "(let %#{hp} (ptr unsigned_long) (offset #{src} 8))"
          stmts << "(let %#{hi} unsigned_long (load unsigned_long %#{hp}))"
          nlo = rev64.("%#{hi}")
          nhi = rev64.("%#{lo}")
          dp = regi; regi += 1
          stmts << "(store unsigned_long #{dest_addr} #{nlo})"
          stmts << "(let %#{dp} (ptr unsigned_long) (offset #{dest_addr} 8))"
          stmts << "(store unsigned_long %#{dp} #{nhi})"
        end
      elsif arg_vals.size >= 1 && !ty.start_with?("(")
        bits = type_size_align(t, types)[0] * 8
        ut = { 8 => "unsigned_char", 16 => "unsigned_short", 32 => "unsigned_int", 64 => "unsigned_long" }[bits]
        x = regi; regi += 1
        stmts << "(let %#{x} #{ut} (iconv #{ut} #{arg_vals[0][0]}))"
        res = regi; regi += 1
        if iname.start_with?("rotate")
          s = regi; s2 = regi + 1; a = regi + 2; b = regi + 3; regi += 4
          stmts << "(let %#{s} #{ut} (and #{ut} (iconv #{ut} #{arg_vals[1][0]}) (const #{ut} #{bits - 1})))"
          stmts << "(let %#{s2} #{ut} (and #{ut} (wsub #{ut} (const #{ut} 0) %#{s}) (const #{ut} #{bits - 1})))"
          l, rr = iname == "rotate_left" ? [s, s2] : [s2, s]
          stmts << "(let %#{a} #{ut} (cshl #{ut} %#{x} %#{l}))"
          stmts << "(let %#{b} #{ut} (cshr #{ut} %#{x} %#{rr}))"
          stmts << "(let %#{res} #{ut} (or #{ut} %#{a} %#{b}))"
        else
          # In 64 bits, then shifted down to the type's width.
          v = regi; regi += 1
          stmts << "(let %#{v} unsigned_long (iconv unsigned_long %#{x}))"
          rv = rev64.("%#{v}")
          w = regi; regi += 1
          stmts << "(let %#{w} unsigned_long (cshr unsigned_long #{rv} (const unsigned_long #{64 - bits})))"
          stmts << "(let %#{res} #{ut} (iconv #{ut} %#{w}))"
        end
        store_dest.call("(iconv #{ty} %#{res})")
      else
        ($unknown_intrinsics ||= {})["#{iname}<#{t}>"] = true
        stmts << "(eval (call void &\"abort\"))" unless $borrow
        abstracted("an intrinsic it leaves out")
      end
    when "cttz", "cttz_nonzero", "ctlz", "ctlz_nonzero", "ctpop", "compare_bytes"
      ty = dest_ty ? rust_type_to_pathb(dest_ty, types) : "unsigned_long"
      if iname == "compare_bytes" && arg_vals.size >= 3
        r = regi; regi += 1
        stmts << "(let %#{r} #{ty} (call #{ty} &\"memcmp\" #{arg_vals[0][0]} #{arg_vals[1][0]} #{arg_vals[2][0]}))"
        store_dest.call("%#{r}")
        return [regi, call_moves, call_dest]
      end
      if arg_vals.size >= 1
        x = arg_vals[0][0]
        # Inlining can replace a place with a literal, which carries
        # no place type. The intrinsic still specifies the input width.
        input_ty = iparams[0] || arg_vals[0][1]
        xty = input_ty ? rust_type_to_pathb(input_ty, types) : "unsigned_long"
        xty = "unsigned_long" if xty.start_with?("(")
        bits = xty.include?("char") || xty == "bool" ? 8 : (xty.include?("short") ? 16 : (xty == "int" || xty == "unsigned_int" || xty == "float" ? 32 : 64))
        ty = xty
        m1 = bits == 64 ? 0x5555555555555555 : 0x55555555
        m2 = bits == 64 ? 0x3333333333333333 : 0x33333333
        m4 = bits == 64 ? 0x0f0f0f0f0f0f0f0f : 0x0f0f0f0f
        h01 = bits == 64 ? 0x0101010101010101 : 0x01010101
        popcount = lambda do |v, out|
          r0 = regi; regi += 1
          stmts << "(let %#{r0} #{ty} (cshr #{ty} #{v} (const #{ty} 1)))"
          r1 = regi; regi += 1
          stmts << "(let %#{r1} #{ty} (and #{ty} %#{r0} (const #{ty} #{m1})))"
          r2 = regi; regi += 1
          stmts << "(let %#{r2} #{ty} (wsub #{ty} #{v} %#{r1}))"
          r3 = regi; regi += 1
          stmts << "(let %#{r3} #{ty} (and #{ty} %#{r2} (const #{ty} #{m2})))"
          r3b = regi; regi += 1
          stmts << "(let %#{r3b} #{ty} (cshr #{ty} %#{r2} (const #{ty} 2)))"
          r4 = regi; regi += 1
          stmts << "(let %#{r4} #{ty} (and #{ty} %#{r3b} (const #{ty} #{m2})))"
          r5 = regi; regi += 1
          stmts << "(let %#{r5} #{ty} (wadd #{ty} %#{r3} %#{r4}))"
          r5b = regi; regi += 1
          stmts << "(let %#{r5b} #{ty} (cshr #{ty} %#{r5} (const #{ty} 4)))"
          r5c = regi; regi += 1
          stmts << "(let %#{r5c} #{ty} (wadd #{ty} %#{r5} %#{r5b}))"
          r6 = regi; regi += 1
          stmts << "(let %#{r6} #{ty} (and #{ty} %#{r5c} (const #{ty} #{m4})))"
          r6b = regi; regi += 1
          stmts << "(let %#{r6b} #{ty} (wmul #{ty} %#{r6} (const #{ty} #{h01})))"
          stmts << "(let %#{out} #{ty} (cshr #{ty} %#{r6b} (const #{ty} #{bits - 8})))"
        end
        wide = %w[u128 i128].include?(input_ty.to_s.strip)
        if wide
          # 128-bit: the count of each 64-bit half (a zero half counts 64), combined: ctpop adds them, ctlz adds
          # the low half's count when the high half is zero, cttz the high half's when the low half is zero.
          ty = "unsigned_long"; bits = 64
          m1, m2, m4, h01 = 0x5555555555555555, 0x3333333333333333, 0x0f0f0f0f0f0f0f0f, 0x0101010101010101
          src = (m = x.match(/^\(byval .+ (\S+)\)$/)) ? m[1] : x
          lo = regi; hp = regi + 1; hi = regi + 2; regi += 3
          stmts << "(let %#{lo} unsigned_long (load unsigned_long #{src}))"
          stmts << "(let %#{hp} (ptr unsigned_long) (offset #{src} 8))"
          stmts << "(let %#{hi} unsigned_long (load unsigned_long %#{hp}))"
          x = nil
        end
        halves = wide ? (iname.start_with?("cttz") ? ["%#{lo}", "%#{hi}"] : ["%#{hi}", "%#{lo}"]) : [x]
        counts = halves.map do |hx|
          x = hx
          r = regi; regi += 1
        if iname.start_with?("ctpop")
          rt = regi; regi += 1
          popcount.call(x, rt)
          stmts << "(let %#{r} #{ty} %#{rt})"
        elsif !$borrow && iname == "cttz_nonzero" && %w[u64 usize].include?(input_ty) && native_scan
          stmts << "(let %#{r} #{ty} (call #{ty} &\"__nfcxx_cttz_nonzero64\" #{x}))"
        elsif !$borrow && iname == "cttz_nonzero" && %w[u64 usize].include?(input_ty)
          # The six high bits of a de Bruijn product distinguish
          # each possible isolated low bit. A zero operand has no
          # such bit, so retain the general path for cttz and u128.
          factor = 0x03f7_9d71_b4cb_0a89
          table = Array.new(64)
          64.times { |i| table[((factor << i) >> 58) & 63] = byte_scans[bn] ? i / 8 : i }
          base, regi = materialize_bytes(table, stmts, regi, lines)
          neg, bit, product, idx, ptr, byte = (regi..regi + 5).to_a
          regi += 6
          stmts << "(let %#{neg} #{ty} (wneg #{ty} #{x}))"
          stmts << "(let %#{bit} #{ty} (and #{ty} #{x} %#{neg}))"
          stmts << "(let %#{product} #{ty} (wmul #{ty} %#{bit} (const #{ty} #{factor})))"
          stmts << "(let %#{idx} #{ty} (cshr #{ty} %#{product} (const #{ty} 58)))"
          stmts << "(let %#{ptr} (ptr unsigned_char) (index #{base} %#{idx} 1))"
          stmts << "(let %#{byte} unsigned_char (load unsigned_char %#{ptr}))"
          stmts << "(let %#{r} #{ty} (iconv #{ty} %#{byte}))"
        elsif iname.start_with?("cttz")
          r1 = regi; regi += 1
          stmts << "(let %#{r1} #{ty} (not #{ty} #{x}))"
          r2 = regi; regi += 1
          stmts << "(let %#{r2} #{ty} (wsub #{ty} #{x} (const #{ty} 1)))"
          r3 = regi; regi += 1
          stmts << "(let %#{r3} #{ty} (and #{ty} %#{r1} %#{r2}))"
          rt = regi; regi += 1
          popcount.call("%#{r3}", rt)
          stmts << "(let %#{r} #{ty} %#{rt})"
        else
          v = x
          s = 1
          while s < bits
            rs = regi; regi += 1
            stmts << "(let %#{rs} #{ty} (cshr #{ty} #{v} (const #{ty} #{s})))"
            r1 = regi; regi += 1
            stmts << "(let %#{r1} #{ty} (or #{ty} #{v} %#{rs}))"
            v = "%#{r1}"
            s *= 2
          end
          r8 = regi; regi += 1
          popcount.call(v, r8)
          stmts << "(let %#{r} #{ty} (wsub #{ty} (const #{ty} #{bits}) %#{r8}))"
        end
          "%#{r}"
        end
        r = counts[0][1..]
        if wide
          # ctpop: first + second; ctlz/cttz: first + second * (the first half is zero).
          z = regi; zl = regi + 1; m = regi + 2; s = regi + 3; regi += 4
          if iname.start_with?("ctpop")
            stmts << "(let %#{s} unsigned_long (wadd unsigned_long #{counts[0]} #{counts[1]}))"
          else
            stmts << "(let %#{z} bool (eq unsigned_long #{halves[0]} (const unsigned_long 0)))"
            stmts << "(let %#{zl} unsigned_long (iconv unsigned_long %#{z}))"
            stmts << "(let %#{m} unsigned_long (wmul unsigned_long #{counts[1]} %#{zl}))"
            stmts << "(let %#{s} unsigned_long (wadd unsigned_long #{counts[0]} %#{m}))"
          end
          r = s
        end
        dpt =dest_ty ? rust_type_to_pathb(dest_ty, types) : "unsigned_long"
        if dpt != ty && !dpt.start_with?("(")
          r2 = regi; regi += 1
          stmts << "(let %#{r2} #{dpt} (iconv #{dpt} %#{r}))"
          store_dest.call("%#{r2}")
        else
          store_dest.call("%#{r}")
        end
      end
    when "atomic_cxchg", "atomic_cxchgweak"
      # Atomics are calls of the __atomic_* functions, as be/nfcxx_ir.c lowers C's atomics: pathb-ssa-qbe makes the
      # 4- and 8-byte ones locked instructions, the others link libatomic. mrustc drops the orders: sequentially consistent.
      ety = iparams[0] || "u8"
      ept, asz = atomic_scalar(ety, types)
      if arg_vals.size >= 3
        addr, regi = place_addr(dest, types, locals, params, param_reg, stmts, regi)
        dty = place_type(dest, types, locals, params)
        val_off = 0; flag_off = asz
        if dty && types[dty] && types[dty][:fields]
          types[dty][:fields].each do |f|
            if f[:type] == "bool"
              flag_off = f[:off]
            else
              val_off = f[:off]
            end
          end
        end
        # The expected value goes in the result's value field, which the call updates to the old value on failure
        # (on success the old value is the expected one).
        rv = regi; regi += 1
        stmts << "(let %#{rv} (ptr #{ept}) (offset #{addr} #{val_off}))"
        stmts << "(store #{ept} %#{rv} #{arg_vals[1][0]})"
        rok = regi; regi += 1
        weak = iname == "atomic_cxchgweak" ? 1 : 0
        stmts << "(let %#{rok} bool (call bool &\"__atomic_compare_exchange_#{asz}\" #{arg_vals[0][0]} %#{rv} #{arg_vals[2][0]} (const bool #{weak}) (const int 5) (const int 5)))"
        r2 = regi; regi += 1
        stmts << "(let %#{r2} (ptr bool) (offset #{addr} #{flag_off}))"
        stmts << "(store bool %#{r2} %#{rok})"
      end
    when "atomic_load"
      ety = iparams[0] || "u8"
      ept, asz = atomic_scalar(ety, types)
      if arg_vals.size >= 1
        r = regi; regi += 1
        stmts << "(let %#{r} #{ept} (call #{ept} &\"__atomic_load_#{asz}\" #{arg_vals[0][0]} (const int 5)))"
        store_dest.call("%#{r}")
      end
    when "atomic_store"
      ety = iparams[0] || "u8"
      ept, asz = atomic_scalar(ety, types)
      if arg_vals.size >= 2
        stmts << "(eval (call void &\"__atomic_store_#{asz}\" #{arg_vals[0][0]} #{arg_vals[1][0]} (const int 5)))"
      end
    when "atomic_xchg", "atomic_xadd", "atomic_xsub", "atomic_and", "atomic_or", "atomic_xor", "atomic_nand"
      ety = iparams[0] || "u8"
      ept, asz = atomic_scalar(ety, types)
      fn = {"atomic_xchg" => "exchange", "atomic_xadd" => "fetch_add", "atomic_xsub" => "fetch_sub", "atomic_and" => "fetch_and",
            "atomic_or" => "fetch_or", "atomic_xor" => "fetch_xor", "atomic_nand" => "fetch_nand"}[iname]
      if arg_vals.size >= 2
        r1 = regi; regi += 1
        stmts << "(let %#{r1} #{ept} (call #{ept} &\"__atomic_#{fn}_#{asz}\" #{arg_vals[0][0]} #{arg_vals[1][0]} (const int 5)))"
        store_dest.call("%#{r1}")
      end
    when "atomic_max", "atomic_min", "atomic_umax", "atomic_umin"
      # No __atomic_* function: a compare-exchange loop whose expected value lives in the destination.
      ety = iparams[0] || "u8"
      ept, asz = atomic_scalar(ety, types)
      if arg_vals.size >= 2
        signed = iname == "atomic_max" || iname == "atomic_min"
        ipt = {1 => "signed_char", 2 => "short", 4 => "int", 8 => "long"}[asz]
        ipt = {1 => "unsigned_char", 2 => "unsigned_short", 4 => "unsigned_int", 8 => "unsigned_long"}[asz] unless signed
        # Into RETURN: the retval slot, which the function's RETURN reads.
        daddr, regi = dest == "RETURN" ? ["$\"retval\"", regi] : place_addr(dest, types, locals, params, param_reg, stmts, regi)
        n = regi
        r0 = regi; regi += 1
        stmts << "(let %#{r0} #{ept} (call #{ept} &\"__atomic_load_#{asz}\" #{arg_vals[0][0]} (const int 5)))"
        stmts << "(store #{ept} #{daddr} %#{r0})"
        stmts << "(goto \"amm#{n}\")"
        stmts << "(label \"amm#{n}\")"
        rc = regi; regi += 1
        stmts << "(let %#{rc} #{ept} (load #{ept} #{daddr}))"
        ra = regi; regi += 1
        stmts << "(let %#{ra} #{ipt} (iconv #{ipt} %#{rc}))"
        rb = regi; regi += 1
        stmts << "(let %#{rb} #{ipt} (iconv #{ipt} #{arg_vals[1][0]}))"
        # Keep the current value when it is already the max (val < cur) or the min (cur < val).
        cmp = signed ? "lt.s" : "lt.u"
        lhs, rhs = iname.end_with?("max") ? ["%#{rb}", "%#{ra}"] : ["%#{ra}", "%#{rb}"]
        rk = regi; regi += 1
        stmts << "(let %#{rk} bool (#{cmp} #{ipt} #{lhs} #{rhs}))"
        stmts << "(if %#{rk} (then (goto \"ammk#{n}\")) (else (goto \"ammn#{n}\")))"
        [["ammk", "%#{rc}"], ["ammn", arg_vals[1][0]]].each do |lab, des|
          stmts << "(label \"#{lab}#{n}\")"
          rok = regi; regi += 1
          stmts << "(let %#{rok} bool (call bool &\"__atomic_compare_exchange_#{asz}\" #{arg_vals[0][0]} #{daddr} #{des} (const bool 0) (const int 5) (const int 5)))"
          stmts << "(if %#{rok} (then (goto \"ammd#{n}\")) (else (goto \"amm#{n}\")))"
        end
        stmts << "(label \"ammd#{n}\")"
      end
    when "atomic_fence", "atomic_singlethreadfence"
      stmts << (iname == "atomic_fence" ? "(fence)" : "(barrier)")
    when "size_of_val", "align_of_val"
      regi = emit_layout_of_val(iname, iparams, arg_vals, dest_ty, store_dest, regi, stmts, types)
    when "discriminant_value"
      if arg_vals.size >= 1 && iparams.size >= 1
        t = iparams[0]
        info = types.key?(t) ? types[t] : nil
        if info && info[:tag]
          tag = info[:tag]
          toff = 0
          fty = nil
          subs = tag[:sub].split(",").map(&:strip).reject(&:empty?).map(&:to_i)
          f0 = info[:fields][tag[:field]]
          unless f0.nil?
            toff += f0[:off]
            cur_t = f0[:type]
            fty = cur_t
            subs.each do |pi|
              rec = cur_t && types.key?(cur_t) ? types[cur_t] : nil
              f = rec ? rec[:fields][pi] : nil
              if f.nil?
                fty = nil
                break
              end
              toff += f[:off]
              fty = f[:type]
              cur_t = fty
            end
          end
          fty = "u8" if fty.nil?
          fsz, _ = type_size_align(fty, types)
          fpt = rust_type_to_pathb(fty, types)
          if fsz > 8 || fpt.start_with?("(")
            fpt = "unsigned_long"
          end
          fpt = "unsigned_char" if fpt == "bool"   # a bool niche: a byte
          dpt = dest_ty ? rust_type_to_pathb(dest_ty, types) : "long"
          r = regi; regi += 1
          if toff == 0
            stmts << "(let %#{r} #{fpt} (load #{fpt} #{arg_vals[0][0]}))"
          else
            r0 = regi; regi += 1
            stmts << "(let %#{r0} (ptr #{fpt}) (offset #{arg_vals[0][0]} #{toff}))"
            stmts << "(let %#{r} #{fpt} (load #{fpt} %#{r0}))"
          end
          if dpt != fpt && !dpt.start_with?("(")
            r2 = regi; regi += 1
            stmts << "(let %#{r2} #{dpt} (iconv #{dpt} %#{r}))"
            store_dest.call("%#{r2}")
          else
            store_dest.call("%#{r}")
          end
        else
          store_dest.call("(const #{dest_ty ? rust_type_to_pathb(dest_ty, types) : "unsigned_long"} 0)")
        end
      end
    when "needs_drop"
      ty = dest_ty ? rust_type_to_pathb(dest_ty, types) : "bool"
      t = iparams[0] || "u8"
      nd = (types.key?(t) && types[t][:drop]) ? 1 : 0
      store_dest.call("(const #{ty} #{nd})")
    else
      ($unknown_intrinsics ||= {})[iname] = true
      stmts << "(eval (call void &\"abort\"))" unless $borrow
      abstracted("an intrinsic it leaves out")
    end
    stmts << "(goto #{retblk.inspect})"
  elsif indirect_callee
    regi = emit_indirect_call(indirect_callee, arg_vals, dest, dest_addr, dest_agg, dest_pt, dest_ty, ret, ret_void, retblk, store_dest, locals, params, param_reg, regi, stmts, types, lines)
  elsif $borrow && (guard = MonomirStd.guard_call(pb_sym(fexpr))) &&
        (low = MonomirStd.lower_guard(guard, pb_sym(fexpr), dest_addr, arg_vals.map(&:first), regi, types))
    # RefCell's borrow guards (scripts/monomir-std.rb): the stores and loads of the references they keep.
    abstracted("a library call replaced by the checker's model of it")
    stmts.concat(low[0])
    regi = low[1]
    store_dest.call(low[2]) if low[2]
    stmts << "(goto #{retblk.inspect})"
  elsif $borrow && dest_addr && (std_kind = MonomirStd.inline(pb_sym(fexpr)))
    # A standard library constructor that keeps references (scripts/monomir-std.rb): its stores.
    abstracted("a library call replaced by the checker's model of it")
    low, regi = MonomirStd.lower(std_kind, dest_addr, arg_vals.map(&:first), regi)
    stmts.concat(low)
    stmts << "(goto #{retblk.inspect})"
  elsif $extern_map && $extern_map[pb_sym(fexpr)].to_s.start_with?("llvm.")
    # An LLVM intrinsic core::arch declares as an extern (mrustc's C backend lowers each): spin-loop pause is a
    # no-op here; the others are listed as not translated.
    llvm = $extern_map[pb_sym(fexpr)]
    unless llvm == "llvm.x86.sse2.pause"
      ($unknown_intrinsics ||= {})[llvm] = true
      stmts << "(eval (call void &\"abort\"))" unless $borrow
      abstracted("an intrinsic it leaves out")
    end
    stmts << "(goto #{retblk.inspect})"
  else
    regi = emit_direct_call(fexpr, arg_vals, dest, dest_addr, dest_agg, dest_pt, dest_ty, ret, ret_void, pathb_ret, retblk, store_dest, regi, stmts, types)
  end
  [regi, call_moves, call_dest]
end

# The scans of the whole dump, and the values computed from one record or body of it. In the session's backend worker
# they are taken from the build before where the dump is the same (scripts/monomir-memo.rb); elsewhere memo_scan is
# String#scan and memo_fetch runs its block. monomir_learn runs each of them once, for the worker's state.
MONOMIR_RE_TYPE = /^type (.+?) \{\n(.*?)\n\}/m
MONOMIR_RE_STATIC = /^static (.+?): (.+?) = (.*?);\n/m
MONOMIR_RE_FOREIGN = /(?<![A-Za-z0-9_$])(Z[A-Za-z0-9_$]+)\s*(?:\.\s*\d|\[)/
MONOMIR_RE_FN_PATH = /\/\* (.+?) \*\/\nfn (\S+?)\(/
MONOMIR_RE_FN_TYPED = /^fn \S+?\([^\n]*?\)\s*:[^\n]+? \{\n(.*?)\n\}/m
MONOMIR_RE_FN_BODY = /^fn ([^\n]+?)\s*\{\n(.*?)\n\}/m
MONOMIR_RE_FN_EXTERN = /^fn ([^\n]+?) = ([^\n]*?);\n/
MONOMIR_RE_LET_REF = /^\tlet \S+: (&[^\n;]+);$/
MONOMIR_RE_FN_PARAMS = /^fn \S+?\((.*?)\)\s*:/
MONOMIR_RE_FN_LINE = /^fn .+$/
MONOMIR_RE_FN_SIG = /^fn ([^\s(:]+)\(([^\n]*?)\)/

# The large scans that MonomirScope's tables are made of (MonomirScope#load).
MONOMIR_SCOPE_SCANS = [MONOMIR_RE_TYPE, MONOMIR_RE_FN_PATH, MONOMIR_RE_FN_LINE].freeze

# A character that no match of the pattern contains except as its last, and after which the pattern matches as at the
# start of a text: the scan then covers the changed region alone, however far apart the matches are (MonomirMemo.scan).
MONOMIR_BREAKERS = { MONOMIR_RE_FOREIGN => ";", MONOMIR_RE_FN_EXTERN => "\n", MONOMIR_RE_LET_REF => "\n",
                     MONOMIR_RE_FN_LINE => "\n", MONOMIR_RE_FN_SIG => "\n" }.freeze

def memo_scan(src, re)
  return MonomirMemo.scan(src, re, MONOMIR_BREAKERS[re]) if defined?(MonomirMemo) && MonomirMemo.active?
  return MonomirCut.scan(src, re) unless src.equal?($dump_src)

  # (the type records are asked for five times: a result is not to be changed in place, as the memo's is not)
  ($dump_scans ||= {})[re] ||= MonomirCut.scan(src, re)
end

# The scans for the records of a dump, by substring searches: the patterns go through each record a character at a time to find its end.
# The results are the patterns' (tests/mrustc/check-cut.rb).
module MonomirCut
  module_function

  def scan(src, re)
    found = (re == MONOMIR_RE_TYPE ? types(src) : re == MONOMIR_RE_FN_BODY || re == MONOMIR_RE_FN_TYPED ? functions(src, re == MONOMIR_RE_FN_TYPED) : nil) if src.ascii_only?
    found || src.scan(re)
  end

  # Where the first line from `from` on that starts with WORD does: `from` is a line's start or a record's end.
  def line(src, word, from)
    return from if (from == 0 || src.getbyte(from - 1) == 10) && src[from, word.size] == word

    at = src.index("\n#{word}", from)
    at && at + 1
  end

  def types(src)
    out = []
    at = 0
    while (at = line(src, "type ", at))
      open = src.index(" {\n", at + 6) or break
      close = src.index("\n}", open + 3) or break
      out << [src[at + 5...open], src[open + 3...close]]
      at = close + 2
    end
    out
  end

  # typed: the bodies alone, of the functions whose header has a return type. nil: a header is not on one line.
  def functions(src, typed)
    out = []
    at = 0
    while (at = line(src, "fn ", at))
      stop = src.index("\n", at) or break
      header = src[at...stop]
      unless header.end_with?("{")
        after = src.index(/\S/, stop) or break
        return nil if src[after, 2] == "{\n"

        at = stop
        next
      end
      if typed && !header.match?(/\Afn \S+?\([^\n]*?\)\s*:[^\n]+? \{\z/)
        at = stop
        next
      end
      close = src.index("\n}", stop + 1) or break
      name = header[3...-1]
      name = name[/\A.*[^\s]/].to_s if name.match?(/\s\z/)
      return nil if name.empty?

      out << (typed ? [src[stop + 1...close]] : [name, src[stop + 1...close]])
      at = close + 2
    end
    out
  end
end

# What stands for the scan's result in a key of memo_fetch.
def memo_scan_key(src, re)
  (defined?(MonomirMemo) && MonomirMemo.scan_key(src, re, MONOMIR_BREAKERS[re])) || memo_scan(src, re)
end

def memo_fetch(kind, key)
  if defined?(MonomirMemo)
    MonomirMemo.fetch(kind, key) { yield }
  else
    yield
  end
end

# The block's value for KEY, kept from build to build in a worker (MonomirMemo.keep): it is not to be changed in place.
def memo_keep(kind, key)
  if defined?(MonomirMemo)
    MonomirMemo.keep(kind, key) { yield }
  else
    yield
  end
end

# A function body's `let VAR: fn TYPE;` variables that are assigned a path: [path, TYPE] for each, in order.
def fn_value_paths(body)
  memo_fetch(:fn_value_paths, body) do
    next [] unless body.include?(" = fn ")   # (most have none: neither pattern is run)

    var_fn_ty = {}
    body.scan(/^\tlet (var\d+): fn (\S+?);$/) { |v, t| var_fn_ty[v] = t }
    out = []
    body.scan(/^\t\tASSIGN (var\d+) = fn (.+);$/) do |v, path|
      out << [path.strip, var_fn_ty[v]] if var_fn_ty[v]
    end
    out
  end
end

# A function body's indexed copies of a static (`ASSIGN var = =NAME[i];`): [NAME, the variable's type or nil] for each.
def fn_index_copies(body)
  memo_fetch(:fn_index_copies, body) do
    next [] unless body.include?("];")

    out = []
    body.scan(/^\s*ASSIGN (var\d+) = =(Z[\w$]+)\[\w+\];$/) do |dest, name|
      out << [name, body[/^\tlet #{dest}: (.+);$/, 1]]
    end
    out
  end
end

# The (abi-type ...) line of each of the dump's types, with what computing them leaves in the two tables the lowering
# reads later ($abi_table, $array_types: both empty before).
def abi_type_lines(types)
  out = []
  types.each do |tname, tinfo|
    next if tname.start_with?("*") || tname.start_with?("[") || tname.start_with?("fn")
    next if ["i8", "u8", "i16", "u16", "i32", "u32", "i64", "u64", "isize", "usize", "f32", "f64", "bool", "char", "(", "!"].any? { |p| tname == p || tname.start_with?(p) }
    sz = tinfo[:size]; al = tinfo[:align]
    al = 8 if al > 8
    al = 1 if al < 1
    form = abi_form(tname, types)
    next if form.nil?
    # mrustc's C gives a zero-sized struct one char (`struct { char _d; }`, aligned as the type), which is passed in a
    # register: the same here, so that arguments after it line up with the gcc-built crates.
    sz, al, form = zst_abi(tinfo[:align]) if sz == 0
    out << "(abi-type #{tname.inspect} #{sz} #{al} #{form})"
  end
  [out, $abi_table.dup, $array_types.dup]
end

# The fat reference types of the dump's `let` statements and parameter lists, into $fat_types (empty before). They
# are the same while the type records and the two scans are (types_key: the records, or nil when a type is another
# crate's).
def note_fat_types(src, types, types_key)
  lets = memo_scan(src, MONOMIR_RE_LET_REF)
  params = memo_scan(src, MONOMIR_RE_FN_PARAMS)
  unless types_key
    lets.each { |m| note_fat(m[0], types) }
    params.each { |m| m[0].split(",").each { |p| note_fat(p.strip, types) } }
    return
  end
  found = memo_fetch(:fat_types, [types_key, memo_scan_key(src, MONOMIR_RE_LET_REF), memo_scan_key(src, MONOMIR_RE_FN_PARAMS)]) do
    lets.each { |m| note_fat(m[0], types) }
    params.each { |m| m[0].split(",").each { |p| note_fat(p.strip, types) } }
    $fat_types.keys
  end
  found.each { |ty| $fat_types[ty] = true }
end

# The names of other crates' statics that the dump reads by field or index.
def foreign_static_names(src, statics_types)
  memo_scan(src, MONOMIR_RE_FOREIGN).flatten.uniq.reject { |n| statics_types[n] }
end

# The IR lines of a static (the pieces of its initializer, then the global), and the array types that writing them
# notes. They depend on the static's record and the types alone, so the session's memo keeps them by both
# (types_key: the dump's type records, or nil when a type is another crate's or the linkage is given).
def static_ir_lines(st, types, types_key)
  return static_ir_lines_plain(st, types) unless types_key

  memo_fetch(:static_lines, [types_key, st[:name], st[:type], st[:init]]) { static_ir_lines_plain(st, types) }
end

def static_ir_lines_plain(st, types)
  noted = $array_types
  $array_types = {}
  lines = []
  sname = pb_sym(st[:name])
  ty = st[:type]
  size, align = type_size_align(ty, types)
  align = 1 if align == 0
  size = 0 if size < 0
  pathb_ty = rust_type_to_pathb(ty, types)
  init = st[:init]
  base = init[/^"(.*)"\{/m, 1]
  base = "" if base.nil?
  base_bytes = unescape_mir(base)
  base_bytes += [0] * (size - base_bytes.size) if base_bytes.size < size
  relocs = []
  init.scan(/@(\d+)\+(\d+)\s*=\s*("(?:\\.|[^"\\])*"|[^,}]+)/) do |off, len, target|
    relocs << [off.to_i, len.to_i, target.strip]
  end
  # covered ranges by relocations
  covered = Array.new(size, false)
  relocs.each do |off, len, target|
    (off...(off+len)).each { |i| covered[i] = true if i < size }
  end
  items = []
  # bytes segments for uncovered ranges (split into <=8-byte chunks)
  i = 0
  while i < size
    if covered[i]
      i += 1; next
    end
    j = i
    while j < size && !covered[j] && (j - i) < 8
      j += 1
    end
    seglen = j - i
    segbytes = base_bytes[i, seglen] || []
    segenc = encode_pb_str(segbytes)
    segname = "#{sname}_bytes#{i}"
    lines << "(data #{segname.inspect} (array #{seglen} (const char)) (string \"#{segenc}\"))"
    items << "(bytes #{i} #{seglen} @\"#{segname}\")"
    i = j
  end
  relocs.each do |off, len, target|
    if target.start_with?('"')
      tname = target.gsub(/^"|"$/, '')
      str_data = "#{sname}_str#{off}"
      tb = unescape_mir(tname)
      lines << "(data #{str_data.inspect} (array #{tb.size + 1} (const char)) (string \"#{encode_pb_str(tb)}\"))"
      items << "(addr #{off} (ptr (const char)) @\"#{str_data}\" 0)"
    else
      items << "(addr #{off} (ptr (const char)) &\"#{pb_sym(target)}\" 0)"
    end
  end
  lines << "(global #{sname.inspect} #{pathb_ty} #{size} #{align} #{linkage_attr(sname)} (init #{items.join(' ')}))"
  arrays = $array_types.keys
  [lines, arrays]
ensure
  $array_types = noted
end

def monomir_learn(src, used = nil)
  MonomirMemo.learn(src, used) do
    [MONOMIR_RE_FN_PATH, MONOMIR_RE_FN_EXTERN, MONOMIR_RE_FN_LINE, MONOMIR_RE_FN_SIG].each { |re| memo_scan(src, re) }
    types = {}
    parse_type_records(src, types)
    statics_types = {}
    memo_scan(src, MONOMIR_RE_STATIC).each { |name, ty, _| statics_types[name.strip] = ty.strip }
    memo_scan(src, MONOMIR_RE_FN_TYPED).each { |m| fn_value_paths(m[0]) }
    memo_scan(src, MONOMIR_RE_FN_BODY).each { |_, body| fn_index_copies(body) }
    own = foreign_static_names(src, statics_types).empty?
    records = own ? memo_scan_key(src, MONOMIR_RE_TYPE) : nil
    if own
      $abi_table = {}
      $array_types = {}
      memo_fetch(:abi_type_lines, records) { abi_type_lines(types) }
    end
    $fat_types = {}
    note_fat_types(src, types, records)
    if own
      memo_scan(src, MONOMIR_RE_STATIC).each do |name, ty, init|
        static_ir_lines({name: name.strip, type: ty.strip, init: init.strip}, types, records)
      end
    end
    memo_scan(src, MONOMIR_RE_FN_BODY).each { |header, _| parse_fn_header(header.strip) }
    MONOMIR_SCOPE_SCANS.each { |re| memo_scan_key(src, re) }
    memo_scan(src, MONOMIR_RE_FN_EXTERN).each { |header, _| parse_fn_header(header.strip) }
  end
end

def main(argv)
$borrow = !argv.delete("--borrow").nil?
# --lib: a library crate's dump (no main, allocator shims or panic globals).
$lib = !argv.delete("--lib").nil?
# --linkage FILE: `nm -P --defined-only` of the C route's object of the same crate. A definition gets the linkage it
# has there (global: strong, V/W: weak, local or absent: static), so that the object can replace that one.
$linkage = nil
if (i = argv.index("--linkage"))
  $linkage = {}
  File.foreach(argv[i + 1]) { |l| n, t = l.split; $linkage[n] = t if n && t }
  argv.slice!(i, 2)
end
if (i = argv.index("--hir"))
  hir = File.read(argv[i + 1])
  argv.slice!(i, 2)
  $hir_src = hir
  # The paths of the program's types with an `impl Copy`, whatever its bounds: an instance whose
  # impl does not apply then counts as Copy too, which only misses that instance's moves.
  $copy_impls = hir.scan(/^impl\b.*?::marker::Copy for ::"bin#"::((?:\w+::)*\w+)/).flatten.uniq
  # And those with an `impl Drop`: a value of one is dropped as a whole (drop_units).
  $drop_impls = hir.scan(/^impl\b.*?::ops::drop::Drop for ::"bin#"::((?:\w+::)*\w+)/).flatten.uniq
end
# --ast FILE (with --borrow): mrustc's `-Z dump-ast` output, which still tells an explicit `&mut x`
# from a method call's autoref (mir_two_phase_locals). Without it, no borrow is two-phase.
if (i = argv.index("--ast"))
  $ast_src = File.read(argv[i + 1])
  argv.slice!(i, 2)
end
# --abstracted FILE (with --borrow): write the functions the IR only approximates, a line each: name, tab, why.
$abstracted = {}
abstracted_path = nil
# --values (with --borrow): the IR for a reader of the values, which keeps a slice's indexes. Not for the checker.
$values = !argv.delete("--values").nil?
if (i = argv.index("--abstracted"))
  abstracted_path = argv[i + 1]
  argv.slice!(i, 2)
end
abort "usage: #{$0} [--borrow [--hir FILE] [--ast FILE] [--abstracted FILE]] INPUT.mir [OUTPUT.ir]" if argv.empty?
input = argv[0]
outpath = argv[1]
src = File.read(input)
# --borrow: the facts of MRUSTC_MMIR_BORROW_FACTS=1 (docs/notes/mrustc-borrowck.md, "What the dump carries"). A `SIG`
# line before a function is its signature as written, with lifetimes: kept by function name, and taken out of the
# text so that the dump reads as one without them. A `COPY;` line in a type record is read with the record.
$sig_facts = {}
$copy_facts = false
if $borrow && src.match?(/^SIG /)
  $copy_facts = true
  src.scan(/^SIG ([^\n]*)\nfn (\S+?)\(/) { |sig, fname| $sig_facts[fname] = sig }
  src = src.gsub(/^SIG [^\n]*\n/, "")
end
# A `CALLEE NAME(ARGS): RET /* PATH */;` line before the first call of a function: its path and the types it is called with,
# for one that nothing in the dump declares (MonomirStd.scan). Taken out too.
$callee_facts = []
if $borrow && src.include?("CALLEE ")
  src = src.gsub(/^[ \t]*CALLEE ([^\n]*?) \/\* ([^\n]*) \*\/;\n/) do
    $callee_facts << [$1, $2]
    ""
  end
end
# A `TWOPHASE varN;` line before `ASSIGN varN = &mut PLACE;` says the borrow is an autoref (a method call's receiver, an
# overloaded compound assignment's left side), which rustc makes two-phase: kept by function and local, and taken out.
$two_phase_facts = Hash.new { |h, k| h[k] = {} }
if $borrow && src.include?("TWOPHASE ")
  cur = nil
  src = src.each_line.reject do |ln|
    if (m = ln.match(/^fn (\S+?)\(/))
      cur = m[1]
      false
    elsif (m = ln.match(/^\s*TWOPHASE (var\d+);$/))
      $two_phase_facts[cur][m[1]] = true
      true
    else
      false
    end
  end.join
end
$dump_src = src
$dump_scans = nil
$mir_src = src
MonomirMemo.begin(src) if defined?(MonomirMemo)
require_relative "monomir-std"
require_relative "monomir-iter"

types = {}
parse_type_records(src, types)
MonomirStd.remodel(types) if $borrow

statics = []
memo_scan(src, MONOMIR_RE_STATIC).each do |name, ty, init|
  statics << {name: name.strip, type: ty.strip, init: init.strip}
end
$statics_names = statics.map { |st| st[:name] }
$statics_types = {}
statics.each { |st| $statics_types[st[:name]] = st[:type] }
# Another crate's static read by field or index (`=NAME.1`, `=NAME[var0]`): its type, and the layouts this dump lacks, come from that crate's
# own dump, found by the `crate` lines or by name in MONOMIR_MIR_PATH (directories, colon-separated). Without it the
# field's offset and type are unknown.
foreign = foreign_static_names(src, $statics_types)
unless foreign.empty?
  dirs = ENV["MONOMIR_MIR_PATH"].to_s.split(":").reject(&:empty?)
  files = src.scan(/^crate "(.*)";$/).flatten.flat_map { |f| [f] + dirs.map { |d| File.join(d, File.basename(f)) } }
  files = files.uniq.select { |f| File.file?(f) }
  dep_txt = {}
  foreign.each do |n|
    files.each do |f|
      txt = (dep_txt[f] ||= File.read(f))
      m = txt.match(/^static #{Regexp.escape(n)}: (.+?) = /) or next
      $statics_types[n] = m[1].strip
      want = [m[1].strip]
      while (t = want.shift)
        next if types.key?(t)
        tm = txt.match(/^type #{Regexp.escape(t)} \{\n(.*?)\n\}/m) or next
        parse_type_records(tm[0], types)
        types[t][:fields].each { |fl| want << fl[:type] }
      end
      break
    end
  end
end

iterator_paths = {}
fn_path_map = {}
memo_scan(src, MONOMIR_RE_FN_PATH).each do |comment, fname|
  fn_path_map[comment.strip] = fname.strip
  iterator_paths[fname] = MonomirStd.normalize(comment) if fname.end_with?("next0g")
end
$fn_path_map = fn_path_map
value_paths = []   # those that no function of the dump has

memo_scan(src, MONOMIR_RE_FN_TYPED).each do |m|
  fn_value_paths(m[0]).each do |path, ty|
    next if $fn_path_map[path]

    $fn_path_map[path] = ty
    value_paths << [path, ty]
  end
end

$abi_table = {}
$array_types = {}

require_relative "monomir-scalarize" unless $borrow
require_relative "monomir-loops" unless $borrow
require_relative "monomir-inline" unless $borrow
require_relative "monomir-drops" unless $borrow
require_relative "monomir-alloc" unless $borrow
require_relative "monomir-offset" unless $borrow
require_relative "monomir-vector" unless $borrow
require_relative "monomir-copies" unless $borrow
require_relative "monomir-loads" unless $borrow
require_relative "monomir-bytes" unless $borrow
require_relative "monomir-asm" unless $borrow
functions = []
memo_scan(src, MONOMIR_RE_FN_BODY).each do |header, body|
  # A gcc-built dependency may have no .rlib.mir. A direct indexed copy
  # gives the element type. Collect these before lowering any function so
  # comparisons in earlier functions also use the correct array stride.
  fn_index_copies(body).each do |name, elem|
    next if static_type(name)
    $statics_types[name] = "[#{elem}]" if elem
  end
  functions << {header: header.strip, body: body}
end
MonomirStd.scan_impls($hir_src) if $borrow && $hir_src
MonomirStd.scan(src, $callee_facts) if $borrow
$extern_map = {}
memo_scan(src, MONOMIR_RE_FN_EXTERN).each do |header, linkage|
  functions << {header: header.strip, body: nil, linkage: linkage.strip}
  hm = header.strip.match(/^(\S+?)\s*\(/)
  lm = linkage.strip.match(/^"([^"]+)"/)
  if hm && lm
    $extern_map[pb_sym(hm[1])] = lm[1]
  end
end
# A function with a body and an export name (#[no_mangle], #[export_name]: `fn NAME(..): RET = "SYM":"ABI" {`) is
# defined under that name, and calls of NAME go to it.
functions.each do |fn|
  m = fn[:header].match(/^(\S+?)\s*\(.*\)\s*:.*? = "([^"]+)":"[^"]*"$/)
  $extern_map[pb_sym(m[1])] = m[2] if m && fn[:body]
end

$literal_names = {}
lines = []
lines << "(ir-module \"#{File.basename(input)}\" (layout (short 2) (int 4) (long 8) (long_long 8) (pointer 8) (float 4) (double 8) (long_double 16)))"

# (the types' lines are the same while the dump's type records are, if every type is the dump's own)
abi_key = foreign.empty? && !$borrow && $abi_table.empty? && $array_types.empty? ? memo_scan_key(src, MONOMIR_RE_TYPE) : nil
abi_lines, abi_table, abi_arrays = abi_key ? memo_fetch(:abi_type_lines, abi_key) { abi_type_lines(types) } : abi_type_lines(types)
lines.concat(abi_lines)
$abi_table.merge!(abi_table)
$array_types.merge!(abi_arrays)

lines << "(abi-type \"i128\" 16 8 (leaf 0 l) (leaf 8 l))"
lines << "(abi-type \"u128\" 16 8 (leaf 0 l) (leaf 8 l))"

$fat_types = {}

note_fat_types(src, types, abi_key)
$fat_types.each_key do |ft|
  lines << "(abi-type #{ft.inspect} 16 8 (leaf 0 l) (leaf 8 l))"
end

static_lines = {}   # a static's name => [the index of its first line, the count]: the assembly cache takes them out again
statics_key = foreign.empty? && !$borrow && !$linkage ? memo_scan_key(src, MONOMIR_RE_TYPE) : nil
statics.each do |st|
  sname = pb_sym(st[:name])
  added, arrays = static_ir_lines(st, types, statics_key)
  static_lines[sname] = [lines.size, added.size]
  lines.concat(added)
  arrays.each { |ty| $array_types[ty] = true }
end

# --borrow: the drop glue of the program's enums, which is compiler-generated and switches on the
# variant through a pointer to the enum, which has no layout. It gets no body, so no summary: a drop
# of an enum is refused at its call (enums get no drop obligation, see drop_units), and a program
# that only moves its enums is checked.
enum_glue = []

if $borrow
  # The library functions that call closures are checked with bodies of their own (scripts/monomir-iter.rb).
  $iter_checked = MonomirIter.expand(functions, types, MonomirStd.paths, MonomirStd.sigs, method(:program_item?), ->(n) { MonomirStd.summary(n, types) })
end

# (The rewrites of the MIR see what an ASSIGN or a CALL writes, not what an asm! does: a function with one is not theirs.)
plain = functions.reject { |fn| fn[:body] && fn[:body].include?("\t\tASM") }
plain_count = plain.size
MonomirScalarize.one_way_switches(plain) unless $borrow
MonomirLoops.specialize(plain, statics, types) unless $borrow
MonomirInline.fuse(plain, types) unless $borrow
functions.concat(plain.drop(plain_count))
drop_plans = MonomirDrops.plans(functions, types) unless $borrow
MonomirAlloc.prune(drop_plans, functions) unless $borrow
forwarders = MonomirScalarize.forwarding_arms(functions, types) unless $borrow
if defined?(MonomirFunctionCache) && !$borrow && !$lib && !$linkage
  # (a type's record is its text in the dump, unless some come from another crate's)
  sources = nil
  if foreign.empty? && defined?(MonomirMemo) && MonomirMemo.active?
    sources = [*MONOMIR_SCOPE_SCANS.map { |re| memo_scan_key(src, re) }, $statics_names, $statics_types, $extern_map, value_paths, drop_plans, forwarders]
  end
  scope = MonomirScope.new(sources: sources, types: foreign.empty? ? memo_scan(src, MONOMIR_RE_TYPE).to_h : types,
                           statics: $statics_names, static_types: $statics_types, externs: $extern_map, paths: fn_path_map, iterators: iterator_paths,
                           drop_plans: drop_plans, forwarders: forwarders, lines: memo_scan(src, MONOMIR_RE_FN_LINE))
  scope.load(input)
  lowered = MonomirFunctionCache.open(input, scope)
end
leaves = RustLeafCache.open(File.dirname(input)) if defined?(RustLeafCache) && !$borrow && !$lib && !$linkage
# The assembly cache (MonomirAsmCache): a function whose entry holds is left out of the IR. Its key is sound where the
# lowered text depends on the function and the context alone, which is where MonomirFunctionCache keeps it too.
asm_cache = nil
if lowered && !leaves && defined?(MonomirAsmCache)
  asm_cache = MonomirAsmCache.open(input, scope)
end
if asm_cache
  functions.each do |fn|
    next if fn[:body].nil?

    name, = parse_fn_header(fn[:header])
    # (a function-valued operand reads its callee's parameter list from the dump: the headers it can reach are in its key)
    plain = !(name == "main" || name.start_with?("panic_impl"))
    name = $extern_map[name] if $extern_map[name]
    asm_cache.declare(name, fn, plain)
  end
  # the definitions written after the loop (not the 128-bit helpers and the TypeId objects, which depend on what
  # was lowered: a function that refers to one is not stored)
  asm_cache.fixed(%w[__rust_alloc __rust_dealloc __rust_realloc __rust_alloc_zeroed __rust_no_alloc_shim_is_unstable_v2
                     __rust_alloc_error_handler_should_panic_v2 __rust_alloc_error_handler panic_impl main],
                  statics.map { |st| pb_sym(st[:name]) } +
                  %w[mrustc_panic_target mrustc_panic_value __rust_alloc_error_handler_should_panic __rust_no_alloc_shim_is_unstable])
  # The statics with an entry leave the IR: nothing was added after their lines, which are in the statics' order.
  if static_lines.sum { |_, (_, count)| count } == lines.size - static_lines.values.first&.first.to_i
    inits = {}
    statics.each { |st| inits[pb_sym(st[:name])] = st[:init] }
    static_lines.to_a.reverse_each do |sname, (first, count)|
      lines.slice!(first, count) if asm_cache.restore_static(sname, inits[sname])
    end
  end
end
lower_one = lambda do |fn|
  header = fn[:header]
  name, params_str, ret = parse_fn_header(header)
  next if fn[:body].nil?
  next if name == "panic_impl" || name.start_with?("panic_impl")
  next if name == "main"
  name = $extern_map[name] if $extern_map[name]
  next if $borrow && (!program_item?(name) || name == "main#" || enum_glue.include?(name))
  if name.include?("sync6atomic11atomic_load1g") || name.include?("sync6atomic11atomic_store1g")
    params = parse_params_str(params_str)
    pathb_ret = rust_type_to_pathb(ret, types)
    ety = params[0] ? params[0].sub(/^\*(const|mut)\s+/, "").strip : "u8"
    ept = rust_type_to_pathb(ety, types)
    ept = "unsigned_long" if ept.start_with?("(")
    is_load = name.include?("atomic_load1g")
    func_text = []
    func_text << "(function #{name.inspect}"
    if is_load
      func_text << "  (ret #{ept})"
    else
      func_text << "  (ret void)"
    end
    if is_load
      func_text << "  (params (param %0 \"arg0\" (ptr #{ept})) (param %1 \"arg1\" unsigned_char))"
    else
      func_text << "  (params (param %0 \"arg0\" (ptr #{ept})) (param %1 \"arg1\" #{ept}) (param %2 \"arg2\" unsigned_char))"
    end
    func_text << "  #{linkage_attr(name)}"
    if is_load
      func_text << "  (let %10 #{ept} (load #{ept} %0))"
      func_text << "  (return %10)"
    else
      func_text << "  (store #{ept} %0 %1)"
      func_text << "  (return)"
    end
    func_text << ")"
    lines << func_text.join("\n")
    asm_cache.lowered(name) if asm_cache
    next
  end
  params = parse_params_str(params_str)
  pathb_ret = rust_type_to_pathb(ret, types)
  agg_ret = pathb_ret.start_with?("(") && !pathb_ret.start_with?("(ptr") && !pathb_ret.start_with?("(fn")
  rsz0, _ = type_size_align(ret, types)
  big_ret = false # agg_ret && rsz0 > 16 (disabled: breaks checked)
  if agg_ret && !big_ret
    pathb_ret = "void"
  elsif big_ret
    pathb_ret = "void"
  end
  body = fn[:body]
  specialized = fn[:specialized]
  next if leaves && leaves.restore(name, header, body)
  next if asm_cache && asm_cache.left?(name)
  if lowered && (cached = lowered.lookup(fn))
    lines << cached
    next
  end
  rewrites = !$borrow && !body.include?("\t\tASM")   # (as above: not in a function with an asm!)
  if rewrites
    body = MonomirScalarize.fold_linear_arrays(body, params)
    body = MonomirScalarize.scalarize_enums(body, types)
    body = MonomirScalarize.scalarize_pairs(body, types)
  end
  $abstracted_why = nil
  if $borrow
    body, exact = MonomirStd.rewrite_boxes(body, types, body.scan(/^\tlet (.+?): (.+);$/).to_h { |n, t| [n.strip, t.strip] }, params)
    abstracted("a Box or a container rewritten as the checker's model") unless exact
  end
  $lit_slots = []
  $cur_ret = ret
  $agg_ret = agg_ret && !big_ret
  $big_ret = big_ret
  # --borrow: a function returning a slice or str reference returns its pointer, which a summary can
  # describe as a returned alias. The result slot holds both words as before.
  $fat_ret = $borrow && MonomirStd.fat_elem(ret, types)
  $ret_reg = nil
  locals = []
  body.scan(/^\tlet (.+?): (.+);$/) { |n, t| locals << [n.strip, t.strip] }
  # (--values keeps a slice's indexes and both words of it; a returned one still loses its length, and a str is not
  # followed at all.)
  fat = $values ? [ret, *[*params, *locals.map { |l| l[1] }].select { |t| t.to_s.match?(/\bstr\z/) }] : [*params, ret, *locals.map { |l| l[1] }]
  if $borrow && fat.any? { |t| MonomirStd.fat_elem(t, types) }
    abstracted("a slice or a str, whose indexes and length the checker does not keep")
  end
  blocks = {}
  body.scan(/^\t(\d+): \{\n(.*?)\n\t\}/m) do |num, content|
    blocks[num] = content
  end

  native_scan = ENV["MRUSTC_MONOMIR_BSF"] == "1"
  negative_offsets = {}
  byte_scans = {}
  if rewrites
    blocks.merge!(MonomirLoops.unroll_bytes(blocks, locals))
    MonomirVector.batch_push(blocks, locals)
    MonomirVector.unroll(blocks, locals, params)
    byte_scans = MonomirScalarize.byte_scans(blocks) unless native_scan
    MonomirScalarize.forward_known_arms(blocks, locals, forwarders)
    MonomirScalarize.thread_enum_moves(blocks, locals)
    MonomirScalarize.branch_on_input(blocks, locals)
    negative_offsets = MonomirOffset.fold(blocks)
    MonomirLoads.reuse(blocks, locals, params, types)
    byte_bounds = {}
    MonomirScalarize.simplify_bounds(blocks, locals, params, byte_bounds)
    MonomirBytes.fold(blocks, locals, byte_bounds)
    successors = MonomirScalarize.successors_for(blocks)
    MonomirScalarize.spill_final_borrows(blocks, locals, successors)
  end
  # MIR passes can append temporaries. Index the final list once for place and type lookups.
  local_pairs = locals
  locals = local_pairs.to_h
  block_nums = blocks.keys.sort_by(&:to_i)
  slot_lines = []
  if pathb_ret != "void" || agg_ret
    rsz, ral = type_size_align(ret, types)
    ral = 1 if ral == 0
    rsz = 1 if rsz == 0
    rpt = agg_ret ? rust_type_to_pathb(ret, types) : pathb_ret
    slot_lines << "(slot \"retval\" #{rpt} #{rsz} #{ral})"
  end
  # --borrow: zero-sized locals have no storage to check, so they get no slot and no facts (but one passed by value is an
  # object of the call, without a field).
  zst_locals = {}
  zst_slots = {}
  empty_arrays = {}   # a `[T; 0]` local that has that room => its bytes
  locals.each do |n, t|
    sz, al = type_size_align(t, types)
    if $borrow && (sz == 0 || rust_type_to_pathb(t, types) == "void")
      zst_locals[n] = true
      zst_slots[n] = "(slot #{n.inspect} #{rust_type_to_pathb(t, types)} 1 1)" if types[t.strip]
      # A borrowed `[T; 0]` is lent as a slice, which the checker models by one element: room for that one.
      if (elem = t.strip[/\A\[(.*); 0\]\z/, 1])
        esz, eal = type_size_align(elem, types)
        zst_slots[n] = "(slot #{n.inspect} #{rust_type_to_pathb(t, types)} #{[esz, 1].max} #{[eal, 1].max})"
        empty_arrays[n] = [esz, 1].max
      end
      # (A function item's value is lowered as the function's address.)
      zst_slots[n] = "(slot #{n.inspect} #{rust_type_to_pathb(t, types)} 8 8)" if fn_item?(t)
      next
    end
    al = 1 if al == 0
    sz = 1 if sz == 0
    sz = al = 8 if fn_item?(t)   # (its value is lowered as the function's address, which a store writes)
    al = 8 if !$borrow && t == "[u8; 8]" # a repeated byte can use a word store
    slot_lines << "(slot #{n.inspect} #{rust_type_to_pathb(t, types)} #{sz} #{al})"
  end
  # --borrow: the drop obligations of the locals and by-value parameters with drop glue
  # (drop_units), local => [[id, offset, type]...]. A local one of whose values cannot be an
  # obligation gets none, and its DROPs stay calls of its drop glue. Without --hir no move is
  # marked, so no obligation either.
  drops = {}
  if $borrow && $copy_impls
    (local_pairs + params.each_with_index.map { |t, i| ["arg#{i}", t] }).each do |n, t|
      next if zst_locals[n] || rust_type_to_pathb(t, types) == "void"
      sz, _ = type_size_align(t, types)
      next if sz == 0 || sz > 4096
      units = drop_units(t, types, n)
      drops[n] = units if units && !units.empty?
    end
  end
  # The obligations of the values inside the local place PLACE (fields of a local), by id: those
  # whose field path it starts. A field of a value with an `impl Drop` holds none.
  drop_pid = lambda do |p|
    p[:root] + p[:ops].map { |w| w[:k] == :field ? ".#{w[:idx]}" : w[:k] == :downcast ? "@#{w[:idx]}" : ".?" }.join
  end
  drop_ids = lambda do |place|
    p = parse_place(place)
    next [] unless drops[p[:root]] && p[:ops].all? { |w| w[:k] == :field || w[:k] == :downcast }
    pid = drop_pid.call(p)
    drops[p[:root]].map(&:first).select { |id| id == pid || id.start_with?(pid + ".", pid + "[", pid + "@") }
  end
  # The obligations inside enum variants (enum_drop_units), by id.
  variant_unit = {}
  drops.each_value { |units| units.each { |u| variant_unit[u[0]] = true if u[3] } }
  # The events of the obligations IDS inside PLACE once it is written whole. A plain one is owed from
  # here. One inside an enum variant is owed if that variant was built here (RHS is `ENUM T K {...}`
  # and PLACE the enum), not owed if another was, and either when the value came from elsewhere.
  drop_arm = lambda do |place, ids, rhs|
    pid = drop_pid.call(parse_place(place))
    built = rhs && rhs.match(/\AENUM \S+ (\d+) \{/)
    ids.map do |id|
      next "(drop-live #{id.inspect})" unless variant_unit[id]
      rest = id[pid.length..]
      vm = built && rest.match(/\A@(\d+)\.(.*)\z/m)
      if vm && vm[1] == built[1] && !vm[2].include?("@")
        "(drop-live #{id.inspect})"
      elsif vm && vm[1] != built[1]
        "(drop-vacant #{id.inspect} #{pid.inspect})"
      else
        "(drop-maybe #{id.inspect})"
      end
    end
  end
  # What the arm for variant K of a switch on the local place PLACE knows: (variant-is ENUM K), when obligations depend on it.
  variant_is = lambda do |place, k|
    p = parse_place(place)
    next "" unless $borrow && drops[p[:root]] && p[:ops].all? { |w| w[:k] == :field || w[:k] == :downcast }
    pid = drop_pid.call(p)
    drops[p[:root]].any? { |u| (u[3] || []).any? { |g, _| g == pid } } ? "(variant-is #{pid.inspect} #{k}) " : ""
  end
  # Whether the local place PLACE is a proper part of one obligation's value.
  drop_inside = lambda do |place|
    p = parse_place(place.strip.sub(/\A=/, ""))
    next false unless drops[p[:root]] && !p[:ops].empty?
    pid = drop_pid.call(p)
    unit = drops[p[:root]].find { |id, _, _| pid.start_with?(id + ".", id + "@") }
    # mir_move_copies has already excluded Copy fields. A user destructor
    # must receive the complete value, even when the field spans all its bytes.
    if unit && ($drop_impls || []).include?(bin_type_path(unit[2]))
      warn "E0509: cannot move out of #{pid} because #{bin_type_path(unit[2])} implements Drop"
      exit 5
    end
    !unit.nil?
  end
  param_lines = []
  param_reg = {}
  fat_len_reg = {}
  ri = ($agg_ret || $big_ret) && !$fat_ret ? 1 : 0
  if $fat_ret
  elsif $agg_ret
    param_lines << "(sret %0 #{rust_type_to_pathb(ret, types)})"
  elsif $big_ret
    param_lines << "(param %0 \"__sret\" (ptr unsigned_char))"
  end
  params.each_with_index do |t, i|
    pt = rust_type_to_pathb(t, types)
    if pt == "void"
      param_reg[i] = nil
      # A unit parameter takes the register of its one-char struct (see the arguments).
      if t.strip == "()"
        param_lines << "(param %#{ri} \"arg#{i}\" unsigned_char)"
        ri += 1
      end
      next
    end
    if $borrow && fn_item?(t)
      # A function item has no value: a byte stands for it (see the arguments).
      param_reg[i] = nil
      param_lines << "(param %#{ri} \"arg#{i}\" unsigned_char)"
      ri += 1
      next
    end
    param_reg[i] = ri
    if $borrow && (fe = MonomirStd.fat_elem(t, types))
      # --borrow: a slice or str reference is passed as its two words, so that its pointer is a
      # parameter of its own, which a summary can describe (scripts/monomir-std.rb, fat_layout).
      param_lines << "(param %#{ri} \"arg#{i}\" (ptr #{fe})) (param %#{ri + 1} \"arg#{i}.len\" unsigned_long)"
      fat_len_reg[i] = ri + 1
      ri += 2
      next
    end
    if pt.start_with?("(") && !pt.start_with?("(ptr") && !pt.start_with?("(fn") && !pt.start_with?("(array ?")
      # aggregate: pass by value
      param_lines << "(param %#{ri} \"arg#{i}\" (byval #{pt}))"
    else
      param_lines << "(param %#{ri} \"arg#{i}\" #{pt})"
    end
    ri += 1
  end
  # Spill every non-void arg into a slot so places can take addresses uniformly.
  dfidx = body.scan(/\bdf(\d+)\b/).flatten.map(&:to_i).uniq.sort
  dfidx.each do |d|
    slot_lines << "(slot \"df#{d}\" bool 1 1)"
  end
  params.each_with_index do |t, i|
    pt = rust_type_to_pathb(t, types)
    next if pt == "void"
    sz, al = type_size_align(t, types)
    next if $borrow && fn_item?(t)
    al = 1 if al == 0
    sz = 1 if sz == 0
    slot_lines << "(slot \"arg#{i}\" #{pt} #{sz} #{al})"
  end

  regi = 100
  stmts = []
  # A flag starts at its `let dfN = V;` value (1 for a value that may be moved on some paths only).
  dfinit = body.scan(/^\tlet df(\d+) = (\d+);/).to_h { |d, v| [d.to_i, v.to_i] }
  dfidx.each do |d|
    stmts << "(store bool $\"df#{d}\" (const bool #{dfinit.fetch(d, 0) != 0 ? 1 : 0}))"
  end
  clear_regs = [0]   # the next number of clear_stores' temporary registers, unique over the function
  clear_sites = rewrites ? MonomirScalarize.clear_sites(blocks, successors) : {}
  overwritten = rewrites ? MonomirScalarize.overwritten_enums(blocks, successors, locals, types) : {}
  deferred_clears = Hash.new { |h, k| h[k] = [] }
  locals.each do |n, t|
    sz, align = type_size_align(t, types)
    next if sz == 0 || sz > 1024
    next if overwritten[n]
    site = clear_sites[n]
    next if t.start_with?("[") && MonomirScalarize.full_array_write?(blocks[site || "0"], n, t)
    output = site ? deferred_clears[site] : stmts
    addr = "$#{n.inspect}"
    stores = clear_stores(addr, t, types, regs: clear_regs)
    if stores
      output.concat(stores)
    elsif align >= 8 && sz <= 64 && sz % 8 == 0
      # Opaque locals (including formatting arguments on panic paths) still need
      # every byte cleared. Bound the expansion to eight aligned word stores.
      clear_words(output, addr, sz, types, clear_regs)
    else
      output << "(zero-fill #{sz} #{addr})"
    end
  end unless $borrow
  $loan_n = 0
  blocks.keys.each { |b| blocks[b] = mir_scope_order(blocks[b]) if blocks[b] } if $borrow
  exclusive = mir_index_borrows(blocks) if $borrow
  storage = $borrow ? mir_storage_starts(blocks, block_nums, locals) : nil
  $two_phase = $borrow ? mir_two_phase_locals(blocks, name, exclusive) : {}
  $reborrow_parents = $borrow ? mir_reborrow_parents(blocks, params, param_reg, locals, types) : {}
  $reborrow_sites = []
  $param_reg = param_reg
  $reborrow_defs = {}
  $reference_defs = $borrow ? mir_reference_defs(blocks, params, locals, types) : {}
  # --borrow: the drop flags the checker can follow, by number: stored only as constants or copies of other flags, and read
  # only by `DROP x IF dfN` and such copies.
  simple_flags = {}
  if $borrow
    text = blocks.values.join("\n")
    text.scan(/\bdf(\d+)\b/).flatten.uniq.each do |d|
      next if text.match?(/^\s*(?!SETFLAG)\w.*= !?df#{d}\b/) || text.match?(/^\s*LOADFLAG df#{d}\b/) ||
              text.match?(/^\s*(?:IF|SWITCH) df#{d}\b/)
      simple_flags[d] = true
    end
  end
  $loans_made = {}
  params.each_with_index do |t, i|
    r = param_reg[i]
    next if r.nil?
    pt = rust_type_to_pathb(t, types)
    agg = pt.start_with?("(") && !pt.start_with?("(ptr") && !pt.start_with?("(fn")
    sz0, _ = type_size_align(t, types)
    if fat_len_reg[i]
      stmts << "(store (ptr #{MonomirStd.fat_elem(t, types)}) $\"arg#{i}\" %#{r})"
      stmts << "(let %#{regi} (ptr unsigned_long) (offset $\"arg#{i}\" 8))"
      stmts << "(store unsigned_long %#{regi} %#{fat_len_reg[i]})"
      regi += 1
    elsif agg && drops["arg#{i}"]
      # The parameter owns the value the caller moved into it.
      stmts << "(move #{sz0} $\"arg#{i}\" %#{r})"
      stmts.concat(drop_arm.call("arg#{i}", drops["arg#{i}"].map(&:first), nil))
    elsif agg
      stmts << "(copy #{sz0} $\"arg#{i}\" %#{r})" unless sz0 == 0
    else
      stmts << "(store #{pt} $\"arg#{i}\" %#{r})"
    end
  end
  borrow_text = $borrow ? blocks.values.compact.join("\n") : nil
  block_nums.each do |bn|
    content = blocks[bn] || ""
    stmts << "(label #{bn.inspect})"
    stmts.concat(deferred_clears[bn]) if deferred_clears.key?(bn)
    live = storage && storage[:in][bn].dup
    sure = storage && (storage[:must][bn] || []).dup
    # mrustc ends a temporary's storage before the terminator that reads it (`SCOPEEND var13;`
    # then `IF var13 goto ...`). Those ends are emitted after the terminator's reads instead.
    term_line = content.lines.map(&:strip).reject(&:empty?).last
    deferred = []
    term_start = nil
    call_moves = nil
    call_dest = nil
    from_call = nil
    call_name = nil
    content.each_line do |ln|
      ln = ln.strip
      next if ln.empty?
      term_start = stmts.size if live && ln == term_line
      if live
        root = mir_written_local(ln)
        if root && !live.include?(root) && !zst_locals[root]
          kind = (locals[root] || "").start_with?("&") ? "ref" : "val"
          stmts << "(decl $\"#{root}\" #{kind})"
          live << root
        elsif root && !sure.include?(root) && !zst_locals[root] && ln.match?(/\A(?:ASSIGN|CALL) #{root} = /) &&
              (drops[root] || []).all? { |u| u[3] }
          # Ended on some path into here: this write of the whole local starts its storage again.
          stmts << "(decl $\"#{root}\" #{(locals[root] || "").start_with?("&") ? "ref" : "val"})"
        end
        sure << root if root && !sure.include?(root)
      end
      if ln.start_with?("SCOPEEND")
        ln.sub(/;$/, "").split.drop(1).each do |v|
          next if live && MonomirStd.keeps_storage?(locals[v])
          live.delete(v) if live
          sure.delete(v) if sure
          next if zst_locals[v]
          if live && term_line =~ /\b#{v}\b/
            deferred << v
          else
            stmts << "(scope-end $\"#{v}\")"
          end
        end
      elsif ln.start_with?("ASSIGN")
        m = ln.match(/^ASSIGN (.+?) = (.+);$/)
        place = m[1].strip
        rhs = m[2].strip
        if $borrow && rhs.start_with?("ENUM ") && (lp = local_place(place, types, locals, params)) &&
           types[lp[2]] && types[lp[2]][:tag] && borrow_layout?(lp[2], types) && !MonomirStd.niche_ref(lp[2], types)
          # A variant's stores write its own fields and the tag, and an enum's record is opaque: every byte counts.
          # The bytes the variant leaves are defined here, so that the enum is a whole value once built.
          stmts << "(zero-fill #{types[lp[2]][:size]} #{local_place_text(lp[0], lp[1])})"
        end
        # An aggregate is stored field by field: say that the whole local is assigned (it may hold other references).
        if $borrow && place =~ /\Avar\d+\z/ && !zst_locals[place] && rhs.match?(/\A(?:\{|\(|\[|ENUM |UNION )/) && !rhs.match?(/\b#{place}\b/)
          stmts << "(assign-whole $\"#{place}\")"
        end
        from = stmts.size
        # A zero-sized value stored through a pointer (Box::new of a ZST: `(*p) = =v`, p dangling) writes nothing;
        # its local slots have a byte (the C ABI's), which a store through the pointer must not touch.
        unless !$borrow && place.include?("*") && rhs.start_with?("=") &&
               is_zst_ty(begin
                 place_type(place, types, locals, params)
               rescue
                 nil
               end, types)
          if $borrow
            regi = through_mut(place, borrow_text, types, locals, params, param_reg, stmts, regi)
            regi = through_mut($1, borrow_text, types, locals, params, param_reg, stmts, regi) if rhs =~ /\A&mut (.+)\z/
          end
          regi = store_rvalue(place, rhs, types, locals, params, param_reg, stmts, regi, lines, pathb_ret, clear_regs)
        end
        stmts << "(zero-fill #{empty_arrays[place]} $\"#{place}\")" if empty_arrays[place]
        if $borrow
          mir_move_copies(stmts, from, mir_moved_operands(rhs), types, locals, params, drop_inside)
          # The value is complete: the obligations inside the place are owed from here.
          pads = zst_locals[place] ? [] : opaque_padding(place, rhs, types, locals, params)
          unless pads.empty?
            addr, regi = place_addr(place, types, locals, params, param_reg, stmts, regi)
            pads.each do |off, n|
              stmts << "(let %#{regi} (ptr unsigned_char) (offset #{addr} #{off}))"
              stmts << "(zero-fill #{n} %#{regi})"
              regi += 1
            end
          end
          # A variant without references: where another variant's are, this value has none.
          if (built = rhs.match(/\AENUM (\S+) (\d+)/)) && (at = MonomirStd.other_variant_refs(built[1], built[2].to_i, types)).any?
            addr = "$\"retval\""
            addr, regi = place_addr(place, types, locals, params, param_reg, stmts, regi) unless place == "RETURN"
            at.each do |off, t|
              stmts << "(let %#{regi} (ptr #{t}) (offset #{addr} #{off}))"
              stmts << "(store #{t} %#{regi} (null #{t}))"
              regi += 1
            end
          end
          stmts.concat(drop_arm.call(place, drop_ids.call(place), rhs))
          # What is written through a `&mut` to an enum may be another variant.
          if (bm = rhs.match(/\A&mut (.+)\z/))
            stmts.concat(drop_ids.call(bm[1]).select { |id| variant_unit[id] }.map { |id| "(drop-maybe #{id.inspect})" })
          end
        end
        ($stmt_temps || []).each { |t| stmts << "(scope-end $\"#{t}\")" }
        $stmt_temps = nil
      elsif ln.start_with?("APPROX")
        stmts << "(approximate #{ln[/\d/]})"
      elsif ln.start_with?("SETFLAG")
        m = ln.match(/^SETFLAG df(\d+) = (!?)df?(\d*);?$/)
        if m
          idx = m[1]; neg = m[2]; src = m[3]
          if src.empty?
            val = neg.empty? ? "(const bool 1)" : "(const bool 0)"
            stmts << "(store bool $\"df#{idx}\" #{val})"
          elsif $borrow
            # A copy as constants, which the checker follows (its guard flags): each arm knows both flags.
            r = regi; regi += 1
            stmts << "(let %#{r} bool (load bool $\"df#{src}\"))"
            one, zero = neg.empty? ? %w[1 0] : %w[0 1]
            stmts << "(if %#{r} (then (store bool $\"df#{idx}\" (const bool #{one}))) (else (store bool $\"df#{idx}\" (const bool #{zero}))))"
          else
            r = regi; regi += 1
            stmts << "(let %#{r} bool (load bool $\"df#{src}\"))"
            if neg.empty?
              stmts << "(store bool $\"df#{idx}\" %#{r})"
            else
              r2 = regi; regi += 1
              stmts << "(let %#{r2} bool (not bool %#{r}))"
              stmts << "(store bool $\"df#{idx}\" %#{r2})"
            end
          end
        else
          m2 = ln.match(/^SETFLAG df(\d+) = (\d+);?$/)
          if m2
            stmts << "(store bool $\"df#{m2[1]}\" (const bool #{m2[2]}))"
          end
        end
      elsif ln.start_with?("LOADFLAG")
        m = ln.match(/^LOADFLAG df(\d+) = (.+) BIT (\d+);?$/)
        if m
          idx = m[1]; slot = m[2].strip; bit = m[3].to_i
          addr, regi = place_addr(slot, types, locals, params, param_reg, stmts, regi)
          r = regi; regi += 1
          stmts << "(let %#{r} (ptr unsigned_char) (offset #{addr} #{bit / 8}))"
          r2 = regi; regi += 1
          stmts << "(let %#{r2} unsigned_char (load unsigned_char %#{r}))"
          r3 = regi; regi += 1
          stmts << "(let %#{r3} unsigned_char (and unsigned_char %#{r2} (const unsigned_char #{1 << (bit % 8)})))"
          r4 = regi; regi += 1
          stmts << "(let %#{r4} bool (ne unsigned_char %#{r3} (const unsigned_char 0)))"
          stmts << "(store bool $\"df#{idx}\" %#{r4})"
        end
      elsif ln.start_with?("SAVEFLAG")
        m = ln.match(/^SAVEFLAG (.+) BIT (\d+) = df(\d+);?$/)
        if m
          slot = m[1].strip; bit = m[2].to_i; idx = m[3]
          addr, regi = place_addr(slot, types, locals, params, param_reg, stmts, regi)
          r = regi; regi += 1
          stmts << "(let %#{r} bool (load bool $\"df#{idx}\"))"
          stmts << "(if %#{r} (then (let %#{regi} (ptr unsigned_char) (offset #{addr} #{bit / 8}))) )" if false
          r5 = regi; regi += 1
          stmts << "(let %#{r5} (ptr unsigned_char) (offset #{addr} #{bit / 8}))"
          r6 = regi; regi += 1
          stmts << "(let %#{r6} unsigned_char (load unsigned_char %#{r5}))"
          mask = 1 << (bit % 8)
          r7 = regi; regi += 1
          stmts << "(let %#{r7} unsigned_char (or unsigned_char %#{r6} (const unsigned_char #{mask})))"
          r8 = regi; regi += 1
          stmts << "(let %#{r8} unsigned_char (and unsigned_char %#{r6} (const unsigned_char #{255 - mask})))"
          r9 = regi; regi += 1
          stmts << "(let %#{r9} unsigned_char (if.val unsigned_char %#{r} %#{r7} %#{r8}))" if false
          stmts << "(if %#{r} (then (store unsigned_char %#{r5} %#{r7})) (else (store unsigned_char %#{r5} %#{r8})))"
        end
      elsif ln.start_with?("DROP")
        m = ln.match(/^DROP (.+?)( SHALLOW(?: (?!IF )(\S+?))?)?(?: IF df(\d+))?;?$/)
        ids = m && $borrow ? drop_ids.call(m[1].strip) : []
        if !ids.empty?
          # The drop of a local's value is the consumption of its obligations. A drop flag's DROP
          # consumes them on the paths where they are live: mrustc clears the flag where it moved
          # the value, which the checker sees as the move. What the glue does first that the checker
          # must see still happens: a RefCell guard's flag update, and a Vec<&T> letting go of its
          # references (MonomirStd.before_drop).
          r = nil
          sty = place_type(m[1].strip, types, locals, params)
          glue = sty && types.key?(sty) ? types[sty][:drop] : nil
          if glue
            g = pb_sym(glue)
            kind = MonomirStd.guard_call(g)
            if kind || MonomirStd.lets_go?(g, types)
              if m[4]
                r = regi; regi += 1
                stmts << "(let %#{r} bool (load bool $\"df#{m[4]}\"))"
              end
              before = stmts.size
              addr, regi = place_addr(m[1].strip, types, locals, params, param_reg, stmts, regi)
              regi = MonomirStd.before_drop(g, addr, stmts, regi, types)
              low = kind && MonomirStd.lower_guard(kind, g, nil, [addr], regi, types)
              if low
                regi = low[1]
                stmts.concat(low[0])
              end
              if m[4]
                added = stmts.pop(stmts.size - before)   # (taken off, not assigned over a range: mrbbc's runtime has no such []=)
                stmts << "(if %#{r} (then #{added.join(' ')}))"
              end
            elsif !m[4]
              # The same for the parts of a struct that drop on their own.
              ids.each do |id|
                next if id == m[1].strip || id.include?("@") || id.include?("[") || variant_unit[id]
                part = place_type(id, types, locals, params)
                part_glue = part && types.key?(part) ? types[part][:drop] : nil
                next unless part_glue && MonomirStd.lets_go?(pb_sym(part_glue), types)
                addr, regi = place_addr(id, types, locals, params, param_reg, stmts, regi)
                regi = MonomirStd.before_drop(pb_sym(part_glue), addr, stmts, regi, types)
              end
            end
          end
          # A Vec<&T> inside an enum lets go of its references too, once the values of the other variants (whose drop may
          # use a reference in the same bytes) are dropped.
          release = {}
          ids.each do |id|
            next unless variant_unit[id] && id != m[1].strip && !id.include?("[")
            part = place_type(id.gsub(/@(\d+)\./, '@\1 .'), types, locals, params)
            part_glue = part && types.key?(part) ? types[part][:drop] : nil
            next unless part_glue && MonomirStd.lets_go?(pb_sym(part_glue), types)
            before = stmts.size
            addr, regi = place_addr(id.gsub(/@(\d+)\./, '@\1 .'), types, locals, params, param_reg, stmts, regi)
            regi = MonomirStd.before_drop(pb_sym(part_glue), addr, stmts, regi, types)
            release[id] = stmts.pop(stmts.size - before).join(' ') + ' '
          end
          ids = ids.reject { |id| release[id] } + release.keys
          if m[4] && simple_flags[m[4]]
            # A flag that only constants are stored to is one the checker follows (its guard flags): the drop is under
            # a test of it, so each obligation must be live wherever the flag is set, and consumed wherever it is not.
            unless r
              r = regi; regi += 1
              stmts << "(let %#{r} bool (load bool $\"df#{m[4]}\"))"
            end
            stmts << "(if %#{r} (then #{ids.map { |id| "#{release[id]}(drop-state #{id.inspect})" }.join(' ')}))"
          else
            ids.each { |id| stmts << "#{release[id]}(#{m[4] ? 'drop-state-if-live' : 'drop-state'} #{id.inspect})" }
          end
        elsif m
          slot = m[1].strip; flag = m[4]
          # The contents of a Box were moved out: the function that frees it, not its glue, which drops them too.
          shallow = m[3] unless $borrow
          if m[2] && !m[3] && !$borrow
            abort "monomir-to-pathb: `#{ln}` names no function: the dump is of an mrustc without scripts/mrustc-drops.patch"
          end
          # A call of the drop glue, or for a RefCell guard (--borrow) the glue's effect on the flag.
          call_glue = lambda do |glue, addr|
            if !$borrow && drop_plans.key?(glue)
              calls = MonomirDrops.expand(drop_plans, glue)
              if calls.size <= 4
                next calls.map do |target, offset|
                  field = offset.zero? ? addr : "(offset #{addr} #{offset})"
                  "(eval (call void &\"#{pb_sym(target)}\" #{field}))"
                end.join(" ")
              end
            end
            kind = $borrow && MonomirStd.guard_call(pb_sym(glue))
            low = kind && MonomirStd.lower_guard(kind, pb_sym(glue), nil, [addr], regi, types)
            next "(eval (call void &\"#{pb_sym(glue)}\" #{addr}))" unless low
            regi = low[1]
            low[0].join(' ')
          end
          emit_drop = lambda do
            sty = place_type(slot, types, locals, params)
            glue = shallow || (sty && types.key?(sty) ? types[sty][:drop] : nil)
            if glue
              addr, regi2 = place_addr(slot, types, locals, params, param_reg, stmts, regi)
              regi2 = MonomirStd.before_drop(pb_sym(glue), addr, stmts, regi2, types) if $borrow
              regi = regi2
              stmts << call_glue.call(glue, addr)
            end
          end
          if flag
            r = regi; regi += 1
            sty = place_type(slot, types, locals, params)
            glue = shallow || (sty && types.key?(sty) ? types[sty][:drop] : nil)
            if glue
              stmts << "(let %#{r} bool (load bool $\"df#{flag}\"))"
              before = stmts.size
              addr, regi = place_addr(slot, types, locals, params, param_reg, stmts, regi)
              regi = MonomirStd.before_drop(pb_sym(glue), addr, stmts, regi, types) if $borrow
              stmts << call_glue.call(glue, addr)
              added = stmts.pop(stmts.size - before)   # (taken off, not assigned over a range: mrbbc's runtime has no such []=)
              stmts << "(if %#{r} (then #{added.join(' ')}))"
            end
          else
            emit_drop.call
          end
        end
      elsif ln.start_with?("CALL")
        from_call = stmts.size
        call_name = ln[/^CALL .+? = (ZR[^\s(]+)\(/, 1]
        regi, call_moves, call_dest = emit_call_stmt(ln, blocks, bn, body, byte_scans, clear_regs, iterator_paths, lines, locals, native_scan, negative_offsets, param_reg, params, pathb_ret, ret, regi, stmts, types, call_moves, call_dest)
      elsif ln == "RETURN"
        if $big_ret
          rsz, _ = type_size_align($cur_ret, types)
          stmts << "(copy #{rsz} %0 $\"retval\")"
          stmts << "(return)"
        elsif $fat_ret
          stmts << "(let %#{regi} (ptr #{$fat_ret}) (load (ptr #{$fat_ret}) $\"retval\"))"
          stmts << "(return %#{regi})"
          regi += 1
        elsif $agg_ret
          rsz, _ = type_size_align($cur_ret, types)
          stmts << "(copy #{rsz} %0 $\"retval\")"
          stmts << "(return)"
        elsif pathb_ret == "void"
          stmts << "(return)"
        else
          # A scalar result: every assignment of RETURN also stored it in the retval slot (the blocks that assign it
          # need not dominate this one, so the register of the last assignment is not the result).
          stmts << "(let %#{regi} #{pathb_ret} (load #{pathb_ret} $\"retval\"))"
          stmts << "(return %#{regi})"
          regi += 1
        end
      elsif ln == "DIVERGE"
        stmts << "(unreachable)"
      elsif ln.start_with?("GOTO")
        m = ln.match(/^GOTO (\d+)$/)
        stmts << "(goto #{m[1].inspect})" if m
      elsif ln.start_with?("IF")
        m = ln.match(/^IF (.+) goto (\d+) else (\d+)$/)
        if m
          cond = m[1].strip; tb = m[2]; fb = m[3]
          if cond.start_with?("df")
            d = cond.sub("df", "")
            r = regi; regi += 1
            stmts << "(let %#{r} bool (load bool $\"df#{d}\"))"
            stmts << "(if %#{r} (then (goto #{tb.inspect})) (else (goto #{fb.inspect})))"
          else
            cv, regi = eval_rvalue_operand(cond, types, locals, params, param_reg, stmts, regi, lines)
            stmts << "(if #{cv} (then (goto #{tb.inspect})) (else (goto #{fb.inspect})))"
          end
        end
      elsif ln.start_with?("SWITCHVALUE") && ln =~ /\{ "/
        # A match on a &str: each arm compares the length, then the bytes (memcmp).
        m = ln.match(/^SWITCHVALUE (.+?) \{ (.*) \}$/)
        abort "invalid SWITCHVALUE: #{ln}" unless m
        saddr, regi = place_addr(m[1].strip, types, locals, params, param_reg, stmts, regi)
        sp = regi; lp = regi + 1; sl = regi + 2; regi += 3
        stmts << "(let %#{sp} (ptr unsigned_char) (load (ptr unsigned_char) #{saddr}))"
        stmts << "(let %#{lp} (ptr unsigned_long) (offset #{saddr} 8))"
        stmts << "(let %#{sl} unsigned_long (load unsigned_long %#{lp}))"
        cases = split_top(m[2]).map do |entry|
          arm = entry.strip.match(/\A("(?:\\.|[^"\\])*"|_)\s*=\s*(\d+)\z/)
          abort "unsupported SWITCHVALUE arm: #{entry}" unless arm
          [arm[1], arm[2]]
        end
        fallback = cases.find { |value, _| value == "_" }
        branch = fallback ? "(goto #{fallback[1].inspect})" : "(unreachable)"
        # Tested in order; each test is its own block so that the memcmp runs only when the lengths are equal.
        tests = cases.reject { |value, _| value == "_" }
        labels = tests.each_index.map { |i| "sv#{regi}_#{i}" }
        regi += 1
        stmts << "(goto #{labels[0].inspect})" unless tests.empty?
        tests.each_with_index do |(value, target), i|
          bytes = unescape_mir(value[1...-1])
          nxt = i + 1 < tests.size ? "(goto #{labels[i + 1].inspect})" : branch
          cmp = "#{labels[i]}c"
          stmts << "(label #{labels[i].inspect})"
          le = regi; regi += 1
          stmts << "(let %#{le} bool (eq unsigned_long %#{sl} (const unsigned_long #{bytes.size})))"
          if bytes.empty?
            stmts << "(if %#{le} (then (goto #{target.inspect})) (else #{nxt}))"
            next
          end
          stmts << "(if %#{le} (then (goto #{cmp.inspect})) (else #{nxt}))"
          stmts << "(label #{cmp.inspect})"
          lit, regi = materialize_bytes(bytes, stmts, regi, lines)
          mc = regi; eqr = regi + 1; regi += 2
          stmts << "(let %#{mc} int (call int &\"memcmp\" %#{sp} #{lit} (const unsigned_long #{bytes.size})))"
          stmts << "(let %#{eqr} bool (eq int %#{mc} (const int 0)))"
          stmts << "(if %#{eqr} (then (goto #{target.inspect})) (else #{nxt}))"
        end
        stmts << branch if tests.empty?
      elsif ln.start_with?("SWITCHVALUE")
        m = ln.match(/^SWITCHVALUE (.+) \{ (.*) \}$/)
        abort "invalid SWITCHVALUE: #{ln}" unless m
        sval = m[1].strip
        sty = place_type(sval, types, locals, params)
        spt = rust_type_to_pathb(sty, types)
        sv, regi = eval_rvalue_operand(sval, types, locals, params, param_reg, stmts, regi, lines)
        cases = split_top(m[2]).map do |entry|
          arm = entry.match(/^([+-]?\d+|_)\s*=\s*(\d+)$/)
          abort "unsupported SWITCHVALUE arm: #{entry}" unless arm
          [arm[1], arm[2]]
        end
        fallback = cases.find { |value, _| value == "_" }
        branch = fallback ? "(goto #{fallback[1].inspect})" : "(unreachable)"
        cases.reverse_each do |value, target|
          next if value == "_"
          cr = regi; regi += 1
          stmts << "(let %#{cr} bool (eq #{spt} #{sv} (const #{spt} #{value.to_i})))"
          branch = "(if %#{cr} (then (goto #{target.inspect})) (else #{branch}))"
        end
        stmts << branch
      elsif ln.start_with?("SWITCH")
        m = ln.match(/^SWITCH (.+) \{ ([^}]*) \}$/)
        if m
          sval = m[1].strip; targets = m[2].split(",").map(&:strip).reject(&:empty?)
          sty = place_type(sval, types, locals, params)
          sv, regi = eval_rvalue_operand(sval, types, locals, params, param_reg, stmts, regi, lines)
          info = sty && types.key?(sty) ? types[sty] : nil
          if info && info[:tag]
            tag = info[:tag]
            toff = 0
            fty = nil
            cur_t = sty
            subs = tag[:sub].split(",").map(&:strip).reject(&:empty?).map(&:to_i)
            f0 = info[:fields][tag[:field]]
            if f0.nil?
              fty = nil
            else
              toff += f0[:off]
              cur_t = f0[:type]
              fty = cur_t
              subs.each do |pi|
                rec = cur_t && types.key?(cur_t) ? types[cur_t] : nil
                f = rec ? rec[:fields][pi] : nil
                if f.nil?
                  fty = nil
                  break
                end
                toff += f[:off]
                fty = f[:type]
                cur_t = fty
              end
            end
            fty = "u8" if fty.nil?
            saddr, regi = place_addr(sval, types, locals, params, param_reg, stmts, regi)
            lit0 = tag[:arms].find { |a| a[:val] != "*" }
            nbytes = 1
            if lit0
              nbytes = [1, lit0[:val].scan(/\\x[0-9A-Fa-f]{2}|\\0|\\.|[^\\"]/).size].max
            end
            fsz, _ = type_size_align(fty, types)
            fpt = rust_type_to_pathb(fty, types)
            # Test a null pointer niche as a pointer in borrow IR. Reading
            # its bits as an integer would erase the reference's provenance.
            drop_switch = $borrow && drop_switch?(sval, targets, blocks)
            pointer_tag = !drop_switch && $borrow && nbytes == 8 && (fpt.start_with?("(ptr ") || MonomirStd.fat_elem(fty, types)) &&
                          tag[:arms].all? { |a| a[:val] == "*" || a[:val].to_s.match?(/\A"(?:\\0|\\x00){8}"\z/) }
            if pointer_tag
              fpt = "(ptr void)"
            elsif fsz != nbytes || fpt.start_with?("(") || fpt == "bool"
              # A bool or char niche can hold values outside the type's range.
              fpt = nbytes == 1 ? "unsigned_char" : (nbytes == 2 ? "unsigned_short" : (nbytes == 4 ? "unsigned_int" : "unsigned_long"))
            end
            r = regi; regi += 1
            if drop_switch
              stmts << "(let %#{r} #{fpt} (tag-of #{fpt} #{saddr}))"
            elsif toff == 0
              stmts << "(let %#{r} #{fpt} (load #{fpt} #{saddr}))"
            else
              r0 = regi; regi += 1
              stmts << "(let %#{r0} (ptr #{fpt}) (offset #{saddr} #{toff}))"
              stmts << "(let %#{r} #{fpt} (load #{fpt} %#{r0}))"
            end
            arms = tag[:arms]
            decode_tag = lambda do |lit|
              bv = 0; bl = 0
              lit.scan(/\\x([0-9A-Fa-f]{2})|\\0|\\(.)|([^\\"])/) do |hx, esc, ch|
                if hx then bv |= hx.to_i(16) << (bl*8)
                elsif esc then bv |= esc.ord << (bl*8)
                elsif ch then bv |= ch.ord << (bl*8)
                end
                bl += 1
              end
              bv
            end
            if arms.all? { |a| a[:val] == "*" || a[:val].nil? }
              zidx = arms.index { |a| a[:val] != "*" } || 0
              zt = targets[zidx] || targets.first
              ot = targets.each_with_index.map { |t, i| i == zidx ? nil : t }.compact.first || targets.last
              cr = regi; regi += 1
              stmts << "(let %#{cr} bool (eq #{fpt} %#{r} (const #{fpt} 0)))"
              stmts << "(if %#{cr} (then (goto #{zt.inspect})) (else (goto #{ot.inspect})))"
            else
              cond_chain = targets.each_with_index.map do |t, i|
                arm = arms[i]
                av = nil
                if arm && arm[:val] && arm[:val] != "*"
                  av = decode_tag.call(arm[:val])
                end
                [t, av, variant_is.call(sval, i)]
              end
              niche_idx = cond_chain.index { |_, av| av.nil? }
              emit_sw = lambda do |idx|
                idx += 1 while idx < cond_chain.size && cond_chain[idx][1].nil?
                if idx >= cond_chain.size
                  if niche_idx
                    "#{cond_chain[niche_idx][2]}(goto #{cond_chain[niche_idx][0].inspect})"
                  else
                    "(unreachable)"
                  end
                elsif idx >= cond_chain.size - 1 && niche_idx.nil?
                  "#{cond_chain[idx][2]}(goto #{cond_chain[idx][0].inspect})"
                else
                  cr = regi; regi += 1
                  constant = pointer_tag ? "(null #{fpt})" : "(const #{fpt} #{cond_chain[idx][1]})"
                  stmts << "(let %#{cr} bool (eq #{fpt} %#{r} #{constant}))"
                  "(if %#{cr} (then #{cond_chain[idx][2]}(goto #{cond_chain[idx][0].inspect})) (else #{emit_sw.call(idx + 1)}))"
                end
              end
              stmts << emit_sw.call(0)
            end
          else
            if targets.size == 2
              stmts << "(if #{sv} (then (goto #{targets[0].inspect})) (else (goto #{targets[1].inspect})))"
            else
              stmts << "(goto #{targets.first.inspect})"
            end
          end
        end
      elsif ln.start_with?("PANIC")
        stmts << "(unreachable)"
      elsif ln.start_with?("INCOMPLETE")
        stmts << "(unreachable)"
      elsif !$borrow && ln.start_with?("ASM2 ") &&
            (after_asm = emit_asm(ln, types, locals, params, param_reg, stmts, regi, pathb_ret, ret))
        regi = after_asm
      elsif !$borrow
        # An asm! of a form that is not translated, or a statement this does not know: as an intrinsic that is not
        # translated, the build says so and the program stops where it is reached.
        kind = ln[/\A\w+/].to_s
        ($unknown_intrinsics ||= {})[kind.start_with?("ASM") ? "asm!" : "the statement #{kind}"] = true
        stmts << "(eval (call void &\"abort\"))"
      else
        abstracted("a statement it skips")
      end
      # A call moves its arguments after reading them, before its goto. Its result is complete there,
      # and owes the drops of its obligations.
      if call_moves
        sig_before, sig_kept = call_name && program_item?(call_name) ? sig_call_effects(call_name, call_moves, call_dest, types, locals, params) : [[], []]
        cell_after = []
        cell = []
        if $borrow && call_name && !program_item?(call_name) && (cell = MonomirStd.cell_effects(call_name, call_moves, call_dest, types)) != []
          sig_before, cell_after = cell if cell
        end
        # Without its may-holds the call has no summary. Nor has one that stores where a caller would not learn of it.
        if $borrow && call_name && (cell.nil? && !program_item?(call_name) ||
            ((program_item?(call_name) ? MonomirStd.takes_cell?(call_name, types) : !cell.empty? && !cell[0].empty?) && MonomirStd.hidden_cell?(name, params, $sig_facts[name], types)))
          (from_call...stmts.size).each { |i| stmts[i] = stmts[i].sub("&\"#{call_name}\"", "&\"#{call_name}.cell\"") }
          sig_before = []
        end
        regi = reborrow_result(stmts, term_start || from_call, call_dest, call_name, call_moves, types, locals, params, regi, sig_kept)
        at = ((term_start || stmts.size)...stmts.size).find { |i| stmts[i].start_with?("(goto ") } || stmts.size
        unless sig_before.empty?
          called = ((term_start || from_call)...stmts.size).find { |i| stmts[i].include?("(call ") && stmts[i].include?("&\"#{call_name}\"") }
          if called
            stmts.insert(called, *sig_before)
            at += sig_before.size
          end
        end
        stmts.insert(at, *(cell_after + move_marks(call_moves, types, locals, params) +
                           drop_arm.call(call_dest, drop_ids.call(call_dest), nil)))
        call_moves = nil
      end
    end
    unless deferred.empty?
      at = ((term_start || stmts.size)...stmts.size).find do |i|
        st = stmts[i]
        st =~ /^\((goto|return|unreachable)\b/ || (st.start_with?("(if ") && st.include?("(goto "))
      end || stmts.size
      stmts.insert(at, *deferred.flat_map { |v| ["(scope-end $\"#{v}\")"] })
    end
  end

  if $agg_ret && rewrites
    MonomirCopies.forward(stmts, body, rsz0, ret, local_pairs, params)
    forwarded = MonomirScalarize.forward_return(stmts, rsz0, body, ret)
    slot_lines.reject! { |slot| slot.start_with?("(slot #{forwarded.inspect} ") } if forwarded
  end
  settle_reborrows(stmts) if $borrow
  $abstracted[name] = $abstracted_why if $abstracted_why
  func_text = []
  func_text << "(function #{name.inspect}"
  func_text << "  (ret #{$fat_ret ? "(ptr #{$fat_ret})" : pathb_ret})"
  func_text << "  (params #{param_lines.join(' ')})"
  # Weak: the dump repeats std functions that also live in mrustc's gcc-built
  # rlib objects (linked for the functions the dump lacks); the strong
  # definitions there win, and only this program's own functions bind here.
  # The bin main and its closures are unique to the dump either way. --linkage: as in the C route's object.
  func_text << "  #{specialized ? '(static)' : linkage_attr(name)}"
  unless zst_slots.empty?
    passed = stmts.join("\n").scan(/\$"(var\d+)"/).flatten.uniq
    slot_lines.concat(passed.map { |n| zst_slots[n] }.compact)
  end
  slot_lines.each { |s| func_text << "  #{s}" }
  ($lit_slots || []).each { |s| func_text << "  #{s}" }
  # A value with an `impl Drop` is a deep obligation: its drop may use the references it holds, so
  # they must still be valid there (rustc's E0597 for a Drop type that outlives a borrowed local).
  # A standard library type's drop here frees memory of scalars only (scripts/monomir-std.rb).
  drops.each do |n, units|
    units.each do |id, off, ty, variants|
      deep = MonomirStd.drop_uses?(ty, types) ? " deep" : ""
      deep += (variants || []).map { |g, k| " (variant #{g.inspect} #{k})" }.join
      func_text << "  (drop-obligation #{id.inspect} #{rust_type_to_pathb(ty, types)} #{local_place_text(n, off)}#{deep})"
    end
  end
  if $borrow
    # Storage that no MIR statement starts (the result, drop flags, the translator's own
    # temporaries) lives for the whole call. Parameter spill slots are named after their parameter.
    declared = {}
    stmts.each { |st| declared[$1] = true if st =~ /^\(decl \$"([^"]+)"/ }
    params.each_index { |i| declared["arg#{i}"] = true }
    param_reg.each_value { |r| func_text << "  (decl %#{r} param)" if r }
    fat_len_reg.each_value { |r| func_text << "  (decl %#{r} param)" }
    # A shared reference parameter: the function cannot write through it (UnsafeCell aside).
    params.each_with_index do |t, i|
      r = param_reg[i]
      thin = rust_type_to_pathb(t, types).start_with?("(ptr ") || fat_len_reg[i]
      func_text << "  (readonly %#{r})" if r && t.strip =~ /^&(?!mut |move )/ && thin
    end
    func_text << "  (infer-intact)"
    # The parameters the signature's lifetimes let a reference result borrow from (sig_result_sources).
    if ret.strip.start_with?("&") && (sources = sig_result_sources($sig_facts[name], params.size))
      regs = sources.map { |i| param_reg[i] }.compact
      func_text << "  (result-sources#{regs.map { |r| " %#{r}" }.join})"
    end
    (slot_lines + ($lit_slots || [])).each do |sl|
      n = sl[/^\(slot "([^"]+)"/, 1]
      func_text << "  (decl $\"#{n}\" val)" unless declared[n]
    end
  end
  stmts.each { |s| func_text << "  #{s}" }
  func_text << ")"
  lines << func_text.join("\n")
  lowered.store(lines.last) if lowered
end

# What the program always has beside its functions and statics: written after them.
shims = []
unless $lib
  # (each is the same in every module of the version: with the assembly cache it has an entry like a lowered function)
  shims << "(function \"__rust_alloc\" (ret (ptr signed_char)) (params (param %0 \"a0\" unsigned_long) (param %1 \"a1\" unsigned_long)) (let %10 (ptr signed_char) (call (ptr signed_char) &\"__rdl_alloc\" %0 %1)) (return %10))"
  shims << "(function \"__rust_dealloc\" (ret void) (params (param %0 \"a0\" (ptr signed_char)) (param %1 \"a1\" unsigned_long) (param %2 \"a2\" unsigned_long)) (eval (call void &\"__rdl_dealloc\" %0 %1 %2)) (return))"
  shims << "(function \"__rust_realloc\" (ret (ptr signed_char)) (params (param %0 \"a0\" (ptr signed_char)) (param %1 \"a1\" unsigned_long) (param %2 \"a2\" unsigned_long) (param %3 \"a3\" unsigned_long)) (let %10 (ptr signed_char) (call (ptr signed_char) &\"__rdl_realloc\" %0 %1 %2 %3)) (return %10))"
  shims << "(function \"__rust_alloc_zeroed\" (ret (ptr signed_char)) (params (param %0 \"a0\" unsigned_long) (param %1 \"a1\" unsigned_long)) (let %10 (ptr signed_char) (call (ptr signed_char) &\"__rdl_alloc_zeroed\" %0 %1)) (return %10))"
  shims << "(function \"__rust_no_alloc_shim_is_unstable_v2\" (ret void) (params) (return))"
  shims << "(function \"__rust_alloc_error_handler_should_panic_v2\" (ret unsigned_char) (params) (return (const unsigned_char 0)))"
  shims << "(function \"__rust_alloc_error_handler\" (ret void) (params (param %0 \"s\" unsigned_long) (param %1 \"a\" unsigned_long)) (eval (call void &\"abort\")) (return))"
  shims << "(function \"panic_impl\" (ret unsigned_int) (params (param %0 \"payload\" unsigned_long)) (let %10 unsigned_int (call unsigned_int &\"ZRG2cD8std0_0_09panicking19begin_panic_handler0g\" %0)) (return %10))"
  shims << ["(function \"main\"", "  (ret int)", "  (params)", "  (eval (call void &\"ZRG1cD3bin4main0g\"))",
            "  (return (const int 0))", ")"].join("\n")
end

# What has an entry is left out first, and what nothing refers to (MonomirNeeded).
# The other functions are lowered one after another, or, in a first build (MONOMIR_PARTS), in that many processes (scripts/monomir-parallel.rb, which the driver loads: CRuby's): this process lowers one share and each child another, which sends back, for each function, the lines it added and the array
# types it noted, and the parent puts them in the functions' order. A function's text does not depend on the
# functions before it (a literal's data is named by its bytes and written where it is first used, so a second copy
# is dropped), so the module is the one the single process writes. If a child fails, its functions are lowered here.
lower_jobs = ENV["MONOMIR_PARTS"].to_i
bodies = functions.each_index.select { |i| functions[i][:body] }
lowered_apart = false
before_functions = lines.size
needed = nil
left_bytes = src.bytesize
least_bytes = 100_000
if asm_cache
  named = bodies.to_h do |i|
    name, = parse_fn_header(functions[i][:header])
    [i, $extern_map[name] || name]
  end
  # (not those that the loop below writes by hand or leaves out)
  named.reject! { |_, name| name == "main" || name.start_with?("panic_impl") || name.include?("sync6atomic11atomic_load1g") || name.include?("sync6atomic11atomic_store1g") }
  # (an exported function is there for others, as is one whose name could be written otherwise)
  exported = $extern_map.values.to_h { |name| [name, true] }
  free = named.reject { |_, name| exported[name] || !name.match?(/\AZR[\w$]+\z/) }
  needed = MonomirNeeded.new(asm_cache, free.map { |i, name| [name, functions[i][:header] + functions[i][:body]] })
  needed.names(asm_cache.static_refs)
  lines.each { |line| needed.lowered(line) }
  shims.each do |text|
    needed.lowered(text)
    needed.names(asm_cache.refs(text[/\A\(function "([^"]+)"/, 1]))
  end
  bodies.reject! do |i|
    next if free[i]

    left = named[i] && asm_cache.left?(named[i])
    if left then needed.names(asm_cache.refs(named[i]))
    else needed.lowered(functions[i][:body], true)
    end
    left
  end
  wanted = needed.take
  plain_name = ->(i) { free[i].gsub("__DOLLAR__", "$") }
  rest = bodies.select { |i| free[i] && !wanted[plain_name.call(i)] }
  bodies -= rest
  if asm_cache.restored?
    left_bytes = bodies.sum { |i| functions[i][:body].bytesize }
    least_bytes = 20_000   # (of functions alone, and what no other program has is the larger ones)
  end
end
if lower_jobs >= 2 && bodies.size >= 2 * lower_jobs && defined?(MonomirParallel) &&
   left_bytes >= (ENV["MONOMIR_PARTS_MIN"] || least_bytes).to_i &&
   !$borrow && !$lib && !$linkage && !leaves
  lowered_apart = MonomirParallel.lower(functions, bodies, lower_jobs, lower_one, lines, asm_cache, lowered)
end
bodies.each { |i| lower_one.call(functions[i]) } unless lowered_apart
if needed
  # (the lines of a function with inline assembly are not told from the others)
  asm = bodies.any? { |i| functions[i][:body].include?("\t\tASM") }
  at = before_functions
  loop do
    (at...lines.size).each { |n| needed.lowered(lines[n], asm) }
    at = lines.size
    wanted = needed.take
    break if wanted.empty?

    more, rest = rest.partition { |i| wanted[plain_name.call(i)] }
    more.each { |i| lower_one.call(functions[i]) }
    if lowered_apart   # (a child's literals: this process does not know that they are written)
      written = {}
      lines.reject! { |l| l.start_with?("(data \"strlit_", "(data \"bytelit_") && (written[l] || !(written[l] = true)) }
      at = before_functions
    end
  end
end

if lowered
  scope.save
  lowered.report
end
leaves.finish if leaves

if $borrow
  # Trusted summaries of the standard library functions the program calls (scripts/monomir-std.rb).
  text = lines.join("\n")
  # (Not of a closure's `<bin::closure as core::ops::FnMut<..>>::call_mut`, nor of one that monomir-iter.rb wrote: they are checked.)
  std_lines = text.scan(/&"([^"]+)"/).flatten.uniq.reject { |n| $iter_checked[n] || MonomirIter.closure_call?(MonomirStd.paths[n]) }.map { |n| MonomirStd.summary(n, types) }.compact
  used = (text + "\n" + std_lines.join("\n")).scan(/\(struct "([^"]+)"\)/).flatten.uniq
  used.each { |n| borrow_layout?(n, types) }
  records = $layout_records
  laid_out = records.select { |n, r| r && (used.include?(n) || !MonomirStd::LAYOUTS.key?(n)) }
  layout_lines = laid_out.values + MonomirStd.interior_forms(laid_out, types) + std_lines
  lines.insert(1, *layout_lines) unless layout_lines.empty?
  File.write(abstracted_path, $abstracted.map { |n, why| "#{n}\t#{why}\n" }.join) if abstracted_path
  File.write(outpath, lines.join("\n") + "\n") if outpath
  puts lines.join("\n") unless outpath
  exit 0
end

# `<T>::#type_id` (the TypeId of T) is not in the dump: mrustc's C backend makes it the address of a weak one-byte
# object `__typeid_<ZRT mangling of T>`, defined in every object that names it. Do the same, so both routes agree.
typeids = {}
lines.map! do |l|
  next l unless l.include?("A7type_id0g")
  l.gsub(/"ZRI(\w+?)A7type_id0g"/) { typeids["__typeid_ZRT#{$1}"] = true; "\"__typeid_ZRT#{$1}\"" }
end
# A name over 128 characters is cut and ends in `$<hash of the whole>`, so the `#type_id` suffix is gone and the C name
# (hashed from another string) cannot be derived: a cut `ZRI` name the dump neither defines nor declares is taken to be
# one, and is its own weak object. Its TypeId then differs from the C route's, which only matters if a gcc-built object
# compares TypeIds of such a type with this one.
known = nil
lines.each do |l|
  next unless l.include?("__DOLLAR__") && l.include?("&\"ZRI")
  l.scan(/&"(ZRI\w*?__DOLLAR__[0-9a-f]+)"/).flatten.each do |n|
    known ||= $dump_src.scan(/^(?:fn|static) ([^\s(:]+)/).flatten.map { |k| pb_sym(k) }.to_h { |k| [k, true] }
    typeids[n] = true unless known[n]
  end
end
typeids.each_key { |n| lines << "(global #{n.inspect} unsigned_char 1 1 (weak) (init (zero 0 1)))" }

# The 128-bit overflow helpers: weak, as every module may define them.
if $need_i128_helpers
  lines << "(function \"__monomir_add_u128_o\" (ret void) (params (param %0 \"a\" (ptr (struct \"u128\"))) (param %1 \"b\" (ptr (struct \"u128\"))) (param %2 \"o\" (ptr unsigned_long))) (weak) (let %10 unsigned_long (load unsigned_long %0)) (let %11 unsigned_long (load unsigned_long %1)) (let %12 unsigned_long (wadd unsigned_long %10 %11)) (let %13 (ptr unsigned_long) (offset %2 8)) (store unsigned_long %13 %12) (let %14 (ptr unsigned_long) (offset %0 8)) (let %15 unsigned_long (load unsigned_long %14)) (let %16 (ptr unsigned_long) (offset %1 8)) (let %17 unsigned_long (load unsigned_long %16)) (let %18 unsigned_long (wadd unsigned_long %15 %17)) (let %19 bool (lt.u unsigned_long %12 %10)) (let %22 unsigned_long (iconv unsigned_long %19)) (let %20 unsigned_long (wadd unsigned_long %18 %22)) (let %21 (ptr unsigned_long) (offset %2 16)) (store unsigned_long %21 %20) (store bool %2 %19) (return))"
  lines << "(function \"__monomir_mul_u128_o\" (ret void) (params (param %0 \"a\" (ptr (struct \"u128\"))) (param %1 \"b\" (ptr (struct \"u128\"))) (param %2 \"o\" (ptr unsigned_long))) (weak) (let %10 unsigned_long (load unsigned_long %0)) (let %11 (ptr unsigned_long) (offset %0 8)) (let %12 unsigned_long (load unsigned_long %11)) (let %13 unsigned_long (load unsigned_long %1)) (let %14 (ptr unsigned_long) (offset %1 8)) (let %15 unsigned_long (load unsigned_long %14)) (let %16 unsigned_long (wmul unsigned_long %10 %13)) (let %17 (ptr unsigned_long) (offset %2 8)) (store unsigned_long %17 %16) (let %18 unsigned_long (wmul unsigned_long %10 %15)) (let %19 unsigned_long (wmul unsigned_long %12 %13)) (let %20 unsigned_long (wadd unsigned_long %18 %19)) (let %21 unsigned_long (wadd unsigned_long %12 %15)) (let %25 bool (ne unsigned_long %21 (const unsigned_long 0))) (let %26 bool (ne unsigned_long %20 (const unsigned_long 0))) (let %22 bool (or bool %25 %26)) (let %23 (ptr unsigned_long) (offset %2 16)) (store unsigned_long %23 %20) (let %27 bool (lt.u unsigned_long %16 %10)) (let %24 bool (or bool %22 %27)) (store bool %2 %24) (return))"
end
# alloc shims, panic globals and main (mrustc codegen_c provides these in the C route): only in a program
# (--lib: a library crate, whose program brings them).
unless $lib
  lines << "(global \"mrustc_panic_target\" (ptr void) 8 8 (thread) (init (zero 0 8)))"
  lines << "(global \"mrustc_panic_value\" (ptr void) 8 8 (thread) (init (zero 0 8)))"
  lines << "(global \"__rust_alloc_error_handler_should_panic\" unsigned_char 1 1 (init (zero 0 1)))"
  lines << "(global \"__rust_no_alloc_shim_is_unstable\" unsigned_char 1 1 (init (zero 0 1)))"
  shims.each do |text|
    lines << text unless asm_cache && asm_cache.restore(text[/\A\(function "([^"]+)"/, 1])
  end
end
asm_cache.finish if asm_cache

# Every fat pointer type the code names (a struct named "&..." or "*...") needs its abi-type: the scans above only see
# the ones in `let` statements and parameter lists, not those of call arguments, casts or return types.
declared = {}
lines.each do |l|
  if l.start_with?("(abi-type \"")
    declared[abi_type_name(l)] = true
  elsif l.include?("(abi-type ") && l =~ /^\(abi-type "((?:\\.|[^"\\])*)"/
    declared[$1] = true
  end
end
extra = {}
lines.each do |l|
  l.scan(/\(struct "([&*](?:\\.|[^"\\])*)"\)/) do |m|
    n = m[0]
    next if declared[n] || extra[n]
    rest = n.gsub('\\"', '"').sub(/^&mut\s+|^&move\s+|^&\s*|^\*const\s+|^\*mut\s+|^\*move\s+/, "")
    extra[n] = true if fat_rest?(rest, types)
  end
end
lines.insert(1, *extra.keys.map { |n| "(abi-type \"#{n}\" 16 8 (leaf 0 l) (leaf 8 l))" }) unless extra.empty?
$array_types.each_key do |at|
  key = at.inspect[1...-1]
  next if declared[key]
  sz, al = type_size_align(at, types)
  if sz <= 0
    sz, al, form = zst_abi(al)   # a zero-length array: as a zero-sized struct
    lines.insert(1, "(abi-type #{at.inspect} #{sz} #{al} #{form})")
    next
  end
  form = abi_form(at, types)
  lines.insert(1, "(abi-type #{at.inspect} #{sz} #{[[al, 8].min, 1].max} #{form})") if form
end
# A static of another crate (one the dump does not define, such as alloc's STATIC_INNER_SLICE) is an extern global.
defined_g = {}
lines.each { |l| defined_g[$1] = true if (l.include?("(global ") || l.include?("(data ")) && l =~ /^\((?:global|data) "((?:\\.|[^"\\])*)"/ }
ext_g = {}
lines.each do |l|
  l.scan(/@"((?:\\.|[^"\\])*)"/) { |m| ext_g[m[0]] = true unless defined_g[m[0]] }
end
ext_g.each_key { |n| lines << "(global \"#{n}\" unsigned_char 1 1 (extern))" }

if $unknown_intrinsics
  # Each call of one aborts. A library crate (--lib) is refused instead: its C route object stays in use.
  $stderr.puts "monomir-to-pathb: intrinsics not translated: #{$unknown_intrinsics.keys.sort.join(" ")}"
  return 1 if $lib
end
# With functions and statics left to the assembly cache, most of the types' lines name types that nothing in the IR
# uses, and the SSA step reads, converts and declares every one. An abi-type is looked up by the name a form gives,
# so the lines whose quoted name is in no other line go. (Only then: the scan is of what is left, which is short.)
if asm_cache && asm_cache.restored?
  used = {}
  lines.each do |l|
    next if l.start_with?("(abi-type ")
    l.scan(/"(?:\\.|[^"\\])*"/) { |q| used[q] = true }
  end
  lines.reject! { |l| l.start_with?("(abi-type ") && !used["\"#{abi_type_name(l)}\""] }
end
output = lines.join("\n") + "\n"
output = output.gsub("__DOLLAR__", "$")
if outpath && outpath != "-"
  File.write(outpath, output)
  parts = ENV["MONOMIR_PARTS"].to_i
  File.write("#{outpath}.bytes", "#{output.bytesize}\n") if parts >= 2   # (the driver's limit is by the size)
  # (a part is a process, whose start takes what 20 KB of functions take: none for less than twice that)
  count = (output.bytesize / 43_000).clamp(1, [parts, 1].max)
  if parts >= 2 && !$borrow && !$lib && !$linkage
    if !(asm_cache && asm_cache.restored?)
      if ENV["MONOMIR_PARTS_MIN"]
        monomir_write_parts(lines, outpath, parts) if output.bytesize >= ENV["MONOMIR_PARTS_MIN"].to_i
      elsif count > 1
        monomir_write_parts(lines, outpath, count)
      end
    else
      # (OUT.kept has the restored functions, for the assembler: the parts are what is left, and fewer)
      text, named = asm_cache.kept
      if text
        monomir_write_parts(lines, outpath, count, named.map { |name| name.gsub("$", "__DOLLAR__") })
        File.write("#{outpath}.kept", text)
      end
    end
  end
else
  $stdout.write(output)
end
  0
end

# The module as `count` modules for as many SSA steps at once (the driver's first build of a program, which has no
# cache to take from: scripts/mrustc-monomir.sh): OUT.part0 has the statics, the data and its share of the functions,
# the others their share alone. A function of another part is called as a library's is, a static of part 0 is declared
# extern in the parts that name it, and a literal's data goes with each part that names it (the parts are assembled
# apart, so the copies are each part's own). The steps run with --no-prune, so what nothing reaches is left out here,
# by the prune's own rule: a definition that is not static, extern or weak is a root, and so is one with a startup
# attribute, or that is in `named` (what another object refers to); a definition this cannot read stays. The whole module (OUT) is as the single process writes it.
def monomir_write_parts(lines, outpath, count, named = [])
  name_re = /\A\((function|global|data) "((?:\\.|[^"\\])*)"/
  defs = {}
  lines.each_with_index do |l, i|
    m = name_re.match(l) or next
    defs[m[2]] = i unless m[1] == "global" && l.include?("(extern)")
  end
  refs = ->(i) { lines[i].scan(/[&@]"((?:\\.|[^"\\])*)"/).flatten.uniq }
  live = {}
  work = []
  defs.each do |name, i|
    l = lines[i]
    root = l.match?(/\((?:constructor|destructor|used)\b/) || !(l.include?("(static)") || l.include?("(weak)") || l.include?("(extern)"))
    next unless root

    live[name] = true
    work << i
  end
  named.each do |name|
    next if live[name] || !defs.key?(name)

    live[name] = true
    work << defs[name]
  end
  until work.empty?
    refs.call(work.pop).each do |name|
      next if live[name] || !defs.key?(name)

      live[name] = true
      work << defs[name]
    end
  end
  # the functions by size, largest first, each to the part that is smallest so far
  fns = defs.select { |name, i| live[name] && lines[i].start_with?("(function ") }.map { |_, i| i }
  count = fns.size.clamp(1, count) unless named.empty?
  bins = Array.new(count) { [] }
  sizes = Array.new(count, 0)
  fns.sort_by { |i| [-lines[i].bytesize, i] }.each do |i|   # (by the index too: the same parts from any Ruby)
    g = sizes.index(sizes.min)
    bins[g] << i
    sizes[g] += lines[i].bytesize
  end
  return if count > 1 && bins.any?(&:empty?)

  part_of = {}
  bins.each_with_index { |bin, g| bin.each { |i| part_of[i] = g } }
  write_part = lambda do |g|
    out = []
    lines.each_with_index do |l, i|
      m = name_re.match(l)
      if m.nil?
        out << l   # (the module's header and the types)
      elsif !defs.key?(m[2]) || defs[m[2]] != i
        next       # (an extern declaration: written below for what this part names)
      elsif !live[m[2]]
        next
      elsif m[1] == "function"
        # (a static function, a specialised closure, may be called from another part, which is another object: there
        # it is weak, under its name, which is a hash of what it is)
        out << l.sub(/^  \(static\)$/, "  (weak)") if part_of[i] == g
      elsif g.zero?
        out << l
      end
    end
    unless g.zero?
      named = {}
      bins[g].each { |i| refs.call(i).each { |name| named[name] = true } }
      named.each_key do |name|
        i = defs[name] or next
        l = lines[i]
        next if l.start_with?("(function ")

        if name.start_with?("strlit_", "bytelit_")
          out << l
        else
          out << "(global #{name.inspect} unsigned_char 1 1#{l.include?('(thread)') ? ' (thread)' : ''} (extern))"
        end
      end
    end
    # a static of another crate that only this part names, and the types this part uses
    declared = {}
    out.each { |l| declared[$1] = true if l =~ /^\((?:global|data) "((?:\\.|[^"\\])*)"/ }
    extern = {}
    out.each { |l| l.scan(/@"((?:\\.|[^"\\])*)"/) { |m| extern[m[0]] = true unless declared[m[0]] || defs.key?(m[0]) } }
    extern.each_key { |name| out << "(global \"#{name}\" unsigned_char 1 1 (extern))" }
    used = {}
    out.each do |l|
      next if l.start_with?("(abi-type ")
      l.scan(/"(?:\\.|[^"\\])*"/) { |q| used[q] = true }
    end
    out.reject! { |l| l.start_with?("(abi-type ") && !used["\"#{abi_type_name(l)}\""] }
    File.write("#{outpath}.part#{g}", (out.join("\n") + "\n").gsub("__DOLLAR__", "$"))
  end
  count.times { |g| write_part.call(g) } unless defined?(MonomirParallel) && MonomirParallel.each(count, write_part)
end

unless $monomir_preload_only
  rc = main(ARGV)
  exit(rc) if rc != 0
end
