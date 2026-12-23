# Path B: emit C99 from the IR that tools/lean's lowering writes (lean_lower; docs/notes/lean-pathb.md, "Portable C"),
# so that any C compiler builds a lowered Lean module: clang for macOS or Windows, Emscripten for WebAssembly. QBE covers
# x86-64, arm64 and riscv64 only, and its output is assembly for one object format.
#
# Usage: ruby scripts/lean-pathb-c-emit.rb FILE.ir > module.c
# The IR must come from `LEAN_PATHB_PORTABLE=1 lean_lower`: without it the lowered code reads two of the runtime's
# tables with an 8-byte word, which is wrong where a pointer or a C long is smaller.
#
# Exit status: 0 the C was written; 3 refused (a form this emitter does not handle; the reason is on stderr); 1 malformed.
#
# The emitter covers the subset of the IR the Lean lowering produces, not the whole of it. The data model:
#   - an integer register (long, int, bool) is an int64_t holding the value sign-extended; a pointer register is a void *;
#   - a slot is an array of int64_t big enough for its bytes, so it is aligned for every access the lowering makes;
#   - load, store and copy are typed accesses through casts and memmove, wrapping arithmetic goes through uint64_t;
#   - the runtime's functions are called through the prototypes of tests/lean-pathb/runtime/leanrt.h, which the C
#     includes, so every argument and result is converted to the runtime's own types on every target. The module's own
#     functions get prototypes from their IR signatures; a parameter of type (ptr (struct "LO")) is an `LO *`, as in the
#     header's `leanf_0`.

class Refused < StandardError; end
def refuse(msg) raise Refused, msg end

# --- S-expressions: lists, strings ([:str, raw text between the quotes]) and atoms (Ruby strings) ---
def parse_all(src)
  out = []
  stack = [out]
  i = 0
  n = src.bytesize
  while i < n
    c = src.getbyte(i)
    if c == 40 # (
      l = []
      stack[-1] << l
      stack << l
      i += 1
    elsif c == 41 # )
      stack.pop
      raise 'unbalanced )' if stack.empty?
      i += 1
    elsif c == 34 # "
      j = i + 1
      j += (src.getbyte(j) == 92 ? 2 : 1) while src.getbyte(j) != 34
      stack[-1] << [:str, src.byteslice(i + 1, j - i - 1)]
      i = j + 1
    elsif c == 32 || c == 10 || c == 9 || c == 13
      i += 1
    else
      j = i
      j += 1 while j < n && !(b = src.getbyte(j)).nil? && b != 32 && b != 10 && b != 40 && b != 41 && b != 34 && b != 9
      atom = src.byteslice(i, j - i)
      # $"x", @"x", &"x": a sigil directly before a string
      if j < n && src.getbyte(j) == 34 && %w[$ @ &].include?(atom)
        k = j + 1
        k += (src.getbyte(k) == 92 ? 2 : 1) while src.getbyte(k) != 34
        stack[-1] << [atom.to_sym, src.byteslice(j + 1, k - j - 1)]
        i = k + 1
      else
        stack[-1] << atom
        i = j
      end
    end
  end
  raise 'unbalanced (' unless stack.size == 1
  out
end

def str?(x) x.is_a?(Array) && x[0] == :str end
def cident(name) name.gsub(/[^A-Za-z0-9_]/) { |ch| format('_%02x', ch.ord) } end

INT_TYPES = %w[long int bool unsigned_long unsigned_int long_long char short].freeze
def ptr_type?(t) t.is_a?(Array) && t[0] == 'ptr' end
def int_type?(t) t.is_a?(String) && INT_TYPES.include?(t) end
def lo_ptr?(t) ptr_type?(t) && t[1].is_a?(Array) && t[1][0] == 'struct' && str?(t[1][1]) && t[1][1][1] == 'LO' end

# The C type of a load or store through a pointer.
def access_type(t)
  return 'void *' if ptr_type?(t)
  case t
  when 'long', 'long_long' then 'int64_t'
  when 'unsigned_long' then 'uint64_t'
  when 'int' then 'int32_t'
  when 'unsigned_int' then 'uint32_t'
  when 'char' then 'char'
  when 'bool' then 'unsigned char'
  else refuse("access of type #{t.inspect}")
  end
end

def reg_ctype(t)
  return 'void *' if ptr_type?(t)
  return 'int64_t' if int_type?(t)
  refuse("register of type #{t.inspect}")
end

def sig_ctype(t)
  return 'void' if t == 'void'
  return 'LO *' if lo_ptr?(t)
  return 'void *' if ptr_type?(t)
  return 'int' if t == 'int'
  return 'int64_t' if int_type?(t)
  refuse("signature type #{t.inspect}")
end

def const_text(v)
  n = Integer(v)
  return '(-INT64_C(9223372036854775807) - 1)' if n == -9223372036854775808
  n.negative? ? "(-INT64_C(#{-n}))" : "INT64_C(#{n})"
end

class Emitter
  def initialize(forms)
    @forms = forms
    @functions = {}   # name -> [ret type, [param types]]
    @globals = {}     # name -> :array64 | :int32 | :fntab | :extern | :data
    @out = []
  end

  def run
    @forms.each do |f|
      next unless f.is_a?(Array)
      case f[0]
      when 'function'
        ret = f[2][1]
        params = f[3][1..].map { |p| p[0] == 'param' ? p[3] : refuse("parameter #{p[0]}") }
        @functions[f[1][1]] = [ret, params]
      end
    end
    @out << '/* Written by nfcxx scripts/lean-pathb-c-emit.rb from a lowered Lean module. Do not edit. */'
    @out << '#include <stdint.h>'
    @out << '#include <stdlib.h>'
    @out << '#include <string.h>'
    @out << '#include "leanrt.h"'
    @out << ''
    @functions.each do |name, (ret, params)|
      next if name == 'leanf_0' # declared by leanrt.h
      @out << "#{@static_fns&.include?(name) ? 'static ' : ''}#{sig_ctype(ret)} #{cident(name)}(#{params.map { |t| sig_ctype(t) }.join(', ')});"
    end
    @out << ''
    @forms.each { |f| top(f) }
    @out.join("\n") + "\n"
  end

  def top(f)
    case f[0]
    when 'ir-module'
      layout = f[2]
      sizes = layout[1..].to_h { |x| [x[0], x[1].to_i] }
      refuse('the IR is not LP64') unless sizes['long'] == 8 && sizes['pointer'] == 8 && sizes['int'] == 4
    when 'producer', 'abi-type' then nil
    when 'declare' then nil
    when 'data' then data(f)
    when 'global' then global(f)
    when 'function' then function(f)
    else refuse("top-level form #{f[0]}")
    end
  end

  def data(f)
    name = f[1][1]
    type = f[2]
    size = type[0] == 'const' ? type[1][1].to_i : refuse("data type #{type.inspect}")
    lit = f[3]
    refuse("data #{name}: not a string") unless lit[0] == 'string'
    @globals[name] = :data
    @out << "static const char #{cident(name)}[#{size}] = \"#{lit[1][1]}\";"
  end

  def global(f)
    name = f[1][1]
    bytes = f[3].to_i
    rest = f[5..]
    init = rest.find { |x| x.is_a?(Array) && %w[init extern].include?(x[0]) }
    static = rest.any? { |x| x == ['static'] }
    if init.nil? || init[0] == 'extern'
      @globals[name] = :extern # declared by leanrt.h
      return
    end
    items = init[1..]
    if !items.empty? && items.all? { |it| it[0] == 'addr' && it[3].is_a?(Array) && it[3][0] == :& && it[4] == '0' }
      # A table of this module's functions, read by the runtime as an array of function pointers (leanrt.c declares
      # it so): pointers of the target's own size, in the order of their offsets.
      items.each_with_index { |it, i| refuse("#{name}: entry #{i} is not at offset #{8 * i}") unless it[1].to_i == 8 * i }
      refuse("#{name}: a function table that is not leanf_apply_tab") unless name == 'leanf_apply_tab'
      @globals[name] = :fntab
      @out << "void (*const #{cident(name)}[])(LO *, LO *) = {"
      @out << items.map { |it| "  #{cident(it[3][1])}," }.join("\n")
      @out << '};'
      return
    end
    kind = f[2]
    if kind == 'int' && bytes == 4 && items.size == 1 && items[0][0] == 'scalar'
      @globals[name] = :plain
      @out << "#{static ? 'static ' : ''}int32_t #{cident(name)}[1] = { #{const_text(items[0][3][2])} };"
      return
    end
    refuse("global #{name}: #{bytes} bytes") unless (bytes % 8).zero?
    words = Array.new(bytes / 8, '0')
    items.each do |it|
      case it[0]
      when 'scalar'
        refuse("global #{name}: a scalar that is not a long") unless it[2] == 'long' && (it[1].to_i % 8).zero?
        words[it[1].to_i / 8] = const_text(it[3][2])
      when 'zero' then nil
      else refuse("global #{name}: initializer #{it[0]}")
      end
    end
    @globals[name] = :plain
    @out << "#{static ? 'static ' : ''}int64_t #{cident(name)}[#{words.size}] = { #{words.join(', ')} };"
  end

  # --- functions ---
  def function(f)
    name = f[1][1]
    ret, ptypes = @functions[name]
    params = f[3][1..]
    body = f[4..]
    static = body.any? { |x| x == ['static'] }
    @regs = {}
    @slots = {}
    collect(body)
    plist = params.each_with_index.map { |p, i| "#{sig_ctype(ptypes[i])} p#{i}" }
    head = "#{static ? 'static ' : ''}#{sig_ctype(ret)} #{cident(name)}(#{plist.empty? ? 'void' : plist.join(', ')})"
    @out << "#{head} {"
    @slots.each { |sn, bytes| @out << "  int64_t #{slot_ident(sn)}[#{[(bytes + 7) / 8, 1].max}];" }
    params.each_with_index do |p, i|
      @regs[p[1]] = ptypes[i]
    end
    @regs.each { |r, t| @out << "  #{reg_ctype(t)} #{reg_ident(r)};" }
    params.each_with_index do |p, i|
      @out << "  #{reg_ident(p[1])} = #{ptr_type?(ptypes[i]) ? '(void *)' : '(int64_t)'}p#{i};"
    end
    @ret = ret
    stmts(body, 1)
    @out << '}'
    @out << ''
  end

  def collect(stmts)
    stmts.each do |s|
      next unless s.is_a?(Array)
      case s[0]
      when 'slot' then @slots[s[1][1]] = s[3].to_i
      when 'let' then @regs[s[1]] = s[2]
      when 'if' then s[2..].each { |arm| collect(arm[1..]) }
      when 'loop' then s[1..].each { |part| collect(part[1..]) }
      when 'switch' then collect(s[2][1..])
      when 'block' then collect(s[1..])
      end
    end
  end

  def reg_ident(r) "r#{r[1..]}" end
  def slot_ident(n) "slot_#{cident(n)}" end

  def pad(d) '  ' * d end

  def stmts(list, d)
    list.each { |s| stmt(s, d) if s.is_a?(Array) }
  end

  def stmt(s, d)
    case s[0]
    when 'slot', 'static' then nil
    when 'let'
      @out << "#{pad(d)}#{reg_ident(s[1])} = #{rvalue(s[3], s[2])};"
    when 'set'
      @out << "#{pad(d)}#{reg_ident(s[1])} = #{operand(s[2])};"
    when 'store'
      t = access_type(s[1])
      @out << "#{pad(d)}*(#{t} *)#{operand(s[2])} = (#{t})#{operand(s[3])};"
    when 'copy'
      refuse('copy of a run-time length') unless s[1] =~ /\A\d+\z/
      @out << "#{pad(d)}memmove(#{operand(s[2])}, #{operand(s[3])}, #{s[1]});"
    when 'eval'
      @out << "#{pad(d)}#{rvalue(s[1], 'void')};"
    when 'if'
      @out << "#{pad(d)}if (#{operand(s[1])}) {"
      stmts(s[2][1..], d + 1)
      if s[3]
        @out << "#{pad(d)}} else {"
        stmts(s[3][1..], d + 1)
      end
      @out << "#{pad(d)}}"
    when 'loop'
      body = s[1..].find { |x| x[0] == 'body' }
      step = s[1..].find { |x| x[0] == 'step' }
      @out << "#{pad(d)}for (;;) {"
      stmts(body[1..], d + 1)
      stmts(step[1..], d + 1) if step
      @out << "#{pad(d)}}"
    when 'switch'
      @out << "#{pad(d)}switch (#{operand(s[1])}) {"
      stmts(s[2][1..], d + 1)
      @out << "#{pad(d)}}"
    when 'case'
      @out << "#{pad(d)}case #{operand(s[1])}: ;"
    when 'default'
      @out << "#{pad(d)}default: ;"
    when 'break' then @out << "#{pad(d)}break;"
    when 'goto' then @out << "#{pad(d)}goto L_#{cident(s[1][1])};"
    when 'label' then @out << "#{pad(d)}L_#{cident(s[1][1])}: ;"
    when 'return'
      if s[1]
        cast = @ret == 'int' ? '(int)' : ptr_type?(@ret) ? "(#{sig_ctype(@ret)})" : ''
        @out << "#{pad(d)}return #{cast}#{operand(s[1])};"
      else
        @out << "#{pad(d)}return;"
      end
    when 'unreachable' then @out << "#{pad(d)}abort();"
    when 'block' then stmts(s[1..], d)
    else refuse("statement #{s[0]}")
    end
  end

  def operand(o)
    if o.is_a?(String)
      return reg_ident(o) if o.start_with?('%')
      refuse("operand #{o}")
    end
    case o[0]
    when :'$' then "((void *)#{slot_ident(o[1])})"
    when :'@' then "((void *)#{cident(o[1])})"
    when :& then "((int64_t)(intptr_t)&#{cident(o[1])})"
    when 'const' then const_text(o[2])
    when 'null' then '((void *)0)'
    else
      # An operand can be a whole expression (an address computed in place).
      return rvalue(o, nil) if o[0].is_a?(String)
      refuse("operand #{o.inspect[0, 60]}")
    end
  end

  # Whether an operand is a pointer in C.
  def pointer?(o)
    return ptr_type?(@regs[o]) if o.is_a?(String)
    return true if %i[$ @].include?(o[0]) || %w[offset i2p null].include?(o[0])
    return ptr_type?(o[1]) if o[0] == 'load' || o[0] == 'call'
    false
  end

  def iop(o) # an operand as an integer
    pointer?(o) ? "((int64_t)(intptr_t)#{operand(o)})" : operand(o)
  end

  def narrow(t, e)
    case t
    when 'int' then "((int64_t)(int32_t)#{e})"
    when 'unsigned_int' then "((int64_t)(uint32_t)#{e})"
    when 'bool' then "((int64_t)((#{e}) != 0))"
    else e
    end
  end

  def rvalue(r, type)
    return ptr_type?(type) && r.is_a?(String) && !ptr_type?(@regs[r]) ? "(void *)(intptr_t)#{operand(r)}" : operand(r) unless r.is_a?(Array) && r[0].is_a?(String)
    case r[0]
    when 'const', 'null' then operand(r)
    when 'load'
      t = access_type(r[1])
      e = "*(#{t} *)#{operand(r[2])}"
      ptr_type?(r[1]) ? e : "((int64_t)#{e})"
    when 'offset'
      "((void *)((char *)#{operand(r[1])} + #{r[2] =~ /\A-?\d+\z/ ? r[2] : operand(r[2])}))"
    when 'i2p' then "((void *)(intptr_t)#{iop(r[2])})"
    when 'p2i' then "((int64_t)(intptr_t)#{operand(r[2])})"
    when 'iconv', 'bitcast' then narrow(r[1], iop(r[2]))
    when 'wadd' then narrow(r[1], "((int64_t)((uint64_t)#{iop(r[2])} + (uint64_t)#{iop(r[3])}))")
    when 'wsub' then narrow(r[1], "((int64_t)((uint64_t)#{iop(r[2])} - (uint64_t)#{iop(r[3])}))")
    when 'wmul' then narrow(r[1], "((int64_t)((uint64_t)#{iop(r[2])} * (uint64_t)#{iop(r[3])}))")
    when 'cadd' then "(#{iop(r[2])} + #{iop(r[3])})"
    when 'csub' then "(#{iop(r[2])} - #{iop(r[3])})"
    when 'cmul' then "(#{iop(r[2])} * #{iop(r[3])})"
    when 'cdiv' then "(#{iop(r[2])} / #{iop(r[3])})"
    when 'crem' then "(#{iop(r[2])} % #{iop(r[3])})"
    when 'cshr' then "(#{iop(r[2])} >> #{iop(r[3])})"
    when 'cshl' then "((int64_t)((uint64_t)#{iop(r[2])} << #{iop(r[3])}))"
    when 'and' then "(#{iop(r[2])} & #{iop(r[3])})"
    when 'or' then "(#{iop(r[2])} | #{iop(r[3])})"
    when 'xor' then "(#{iop(r[2])} ^ #{iop(r[3])})"
    when 'eq' then "((int64_t)(#{cmp(r[2])} == #{cmp(r[3])}))"
    when 'ne' then "((int64_t)(#{cmp(r[2])} != #{cmp(r[3])}))"
    when 'lt.s' then "((int64_t)(#{iop(r[2])} < #{iop(r[3])}))"
    when 'le.s' then "((int64_t)(#{iop(r[2])} <= #{iop(r[3])}))"
    when 'lt.u' then "((int64_t)((uint64_t)#{iop(r[2])} < (uint64_t)#{iop(r[3])}))"
    when 'le.u' then "((int64_t)((uint64_t)#{iop(r[2])} <= (uint64_t)#{iop(r[3])}))"
    when 'call'
      callee = r[2]
      refuse('a call through a pointer') unless callee.is_a?(Array) && callee[0] == :&
      args = r[3..].map { |a| operand(a) }
      "#{cident(callee[1])}(#{args.join(', ')})"
    else refuse("operation #{r[0]}")
    end
  end

  def cmp(o) iop(o) end
end

begin
  src = ARGV[0] ? File.binread(ARGV[0]) : $stdin.binmode.read
  forms = parse_all(src)
  $stdout.binmode.write(Emitter.new(forms).run)
rescue Refused => e
  warn "refused: #{e.message}"
  exit 3
rescue StandardError => e
  warn "error: #{e.message}"
  exit 1
end
