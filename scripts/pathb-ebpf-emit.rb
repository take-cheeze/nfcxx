#!/usr/bin/env ruby
# frozen_string_literal: false
#
# Path B IR to eBPF, a prototype: emits C99 for `clang -target bpf -O2 -c`.
#
# Usage: ruby scripts/pathb-ebpf-emit.rb [--entry=NAME] [FILE.ir | -] > prog.c
#
# The entry function (default "main") takes no parameters and returns an integer. It becomes
# `int prog(void *ctx)` in section "prog". Every function it reaches is emitted as a static
# always_inline function, so the object has no calls and no relocations and can be loaded as one program.
#
# Exit status:
#   0  the C was written
#   3  refused: the IR has a form, type or operand this emitter does not handle (reason on stderr)
#   1  error: malformed IR text
#
# Subset (see docs/notes/pathb-ebpf.md): integer scalars of 1 to 8 bytes and bool; registers; slots on the
# stack; const; wadd wsub wmul wneg and or xor not eq ne lt.s lt.u le.s le.u iconv load store set let; if, block,
# goto, label, return, eval; direct calls to functions of the module, without recursion. Pointers, floats,
# aggregates, checked arithmetic, division, shifts, globals, traps and indirect or variadic calls are refused.
# Pointers: the entry's context, and packet pointers from it: offset (constant), index (constant), i2p of an integer
# read through a pointer (a context field such as tc's data and data_end), pointer eq ne lt.u le.u and nonnull.

require 'set'

class Refuse < StandardError; end
class Malformed < StandardError; end

Str = Struct.new(:text)
Ref = Struct.new(:kind, :name)

module Ty
  TABLE = {
    'bool' => [1, false],
    'char' => [1, true], 'signed_char' => [1, true], 'unsigned_char' => [1, false],
    'short' => [2, true], 'unsigned_short' => [2, false],
    'int' => [4, true], 'unsigned_int' => [4, false],
    'long' => [8, true], 'unsigned_long' => [8, false],
    'long_long' => [8, true], 'unsigned_long_long' => [8, false]
  }.freeze

  def self.of(x)
    raise Refuse, "type #{x.inspect[0, 40]} is not an integer scalar" unless x.is_a?(String) && TABLE.key?(x)
    bytes, signed = TABLE[x]
    bits = bytes * 8
    {
      name: x, bytes: bytes, signed: signed, bool: x == 'bool',
      c: x == 'bool' ? 'u8' : "#{signed ? 'i' : 'u'}#{bits}",
      u: "u#{bits}", s: "i#{bits}"
    }
  end

  # A pointer: the eBPF context of the entry, or a packet pointer derived from it (loads through it are the verifier's
  # checked context or packet reads).
  PTR = { name: 'ptr', bytes: 8, signed: false, bool: false, ptr: true, c: 'void *', u: 'u64', s: 'i64' }.freeze

  def self.ptr_type?(x)
    x.is_a?(Array) && x.first == 'ptr' && x.size == 2
  end

  # The type of a let, load or store: a pointer type, or an integer scalar.
  def self.of_type(x)
    return PTR if ptr_type?(x)
    of(x)
  end

  def self.regnum(x)
    x.is_a?(String) && x =~ /\A%(\d+)\z/ ? $1.to_i : nil
  end
end

def cast(t, e)
  t[:bool] ? "((#{e}) != 0)" : "((#{t[:c]})(#{e}))"
end

def tokenize(src)
  toks = []
  i = 0
  while i < src.size
    c = src[i]
    if c.match?(/\s/)
      i += 1
    elsif c == ';'
      i += 1 while i < src.size && src[i] != "\n"
    elsif c == '(' || c == ')'
      toks << c
      i += 1
    elsif c == '"'
      s, i = read_str(src, i)
      toks << Str.new(s)
    elsif '$&@'.include?(c) && src[i + 1] == '"'
      s, i = read_str(src, i + 1)
      toks << Ref.new({ '$' => :slot, '&' => :fn, '@' => :global }[c], s)
    else
      j = i
      j += 1 while j < src.size && !src[j].match?(/[\s()"]/)
      toks << src[i...j]
      i = j
    end
  end
  toks
end

def read_str(src, i)
  raise Malformed, 'string does not start with a quote' unless src[i] == '"'
  j = i + 1
  out = +''
  while j < src.size && src[j] != '"'
    if src[j] == '\\' && j + 1 < src.size
      out << src[j + 1]
      j += 2
    else
      out << src[j]
      j += 1
    end
  end
  raise Malformed, 'unterminated string' if j >= src.size
  [out, j + 1]
end

def parse(toks)
  stack = [[]]
  toks.each do |t|
    if t == '('
      stack.push([])
    elsif t == ')'
      raise Malformed, 'unbalanced ")"' if stack.size == 1
      done = stack.pop
      stack.last << done
    else
      stack.last << t
    end
  end
  raise Malformed, 'unbalanced "("' if stack.size != 1
  stack.first
end

def walk(x, &blk)
  return unless x.is_a?(Array)
  blk.call(x)
  x.each { |y| walk(y, &blk) }
end

class Func
  attr_reader :name, :ret, :params, :slots, :regs, :body, :defs

  def initialize(form)
    raise Malformed, 'function without a quoted name' unless form[1].is_a?(Str)
    @name = form[1].text
    @ret = nil
    @params = []
    @body = []
    @slots = {}
    @regs = {}
    @defs = Hash.new { |h, k| h[k] = [] }   # register number -> the rvalue forms assigned to it (let and set)
    form[2..].each do |s|
      raise Refuse, "function #{@name}: #{s.inspect[0, 50]}" unless s.is_a?(Array) && s.first.is_a?(String)
      case s.first
      when 'ret'
        raise Malformed, "function #{@name}: ret" unless s.size == 2
        @ret = s[1] == 'void' ? :void : Ty.of(s[1])
      when 'params'
        s[1..].each { |p| @params << parse_param(p) }
      when 'static', 'weak'
        nil  # linkage: the program is closed, so every function is local
      else
        @body << s
      end
    end
    raise Malformed, "function #{@name} has no return type" if @ret.nil?
    @params.each { |n, t| @regs[n] = t }
    collect_decls
  end

  private

  def parse_param(p)
    raise Refuse, "parameter #{p.inspect[0, 40]}" unless p.is_a?(Array) && p.first == 'param' && p.size == 4
    n = Ty.regnum(p[1])
    raise Refuse, "parameter #{p[1].inspect[0, 40]}" if n.nil?
    [n, Ty.of_type(p[3])]
  end

  def collect_decls
    @body.each do |s|
      walk(s) do |f|
        case f.first
        when 'let'
          declare(f[1], f[2])
          @defs[Ty.regnum(f[1])] << f[3] if f.size == 4 && Ty.regnum(f[1])
        when 'set'
          @defs[Ty.regnum(f[1])] << f[2] if f.size == 3 && Ty.regnum(f[1])
        when 'slot'
          raise Malformed, 'slot form' unless f.size == 5 && f[1].is_a?(Str)
          bytes = Integer(f[3], exception: false)
          align = Integer(f[4], exception: false)
          raise Malformed, 'slot size or alignment' if bytes.nil? || align.nil?
          raise Refuse, "slot #{f[1].text} of #{bytes} bytes (1 to 512 supported)" unless bytes.between?(1, 512)
          raise Refuse, "slot #{f[1].text} alignment #{align}" unless align.between?(1, 16) && (align & (align - 1)).zero?
          raise Refuse, "slot #{f[1].text} declared twice" if @slots.key?(f[1].text)
          ptr = f[2].is_a?(Array) && f[2].first == 'ptr'
          raise Refuse, "pointer slot #{f[1].text} of #{bytes} bytes" if ptr && bytes != 8
          @slots[f[1].text] = { bytes: bytes, align: align, cname: "s#{@slots.size}", ptr: ptr }
        end
      end
    end
  end

  def declare(r, tyx)
    n = Ty.regnum(r)
    raise Malformed, "let of #{r.inspect[0, 30]}" if n.nil?
    t = Ty.of_type(tyx)
    old = @regs[n]
    raise Refuse, "register %#{n} has two types" if old && old[:name] != t[:name]
    @regs[n] = t
  end
end

class IrModule
  attr_reader :funcs, :maps

  # (global "NAME" (array N T) BYTES ALIGN (section "maps") ...): an array map of N elements of scalar T. Key is u32
  # (an array map's index), value is T. Anything else is not a map (nil).
  def map_global(f)
    return nil unless f.size >= 6 && f[1].is_a?(Str) && f[2].is_a?(Array) && f[2].first == 'array'
    sect = f.find { |y| y.is_a?(Array) && y.first == 'section' && y[1].is_a?(Str) }
    return nil unless f[2].size == 3 && sect && %w[maps maps.hash].include?(sect[1].text)
    mtype = sect[1].text == 'maps.hash' ? 1 : 2  # BPF_MAP_TYPE_HASH, BPF_MAP_TYPE_ARRAY
    entries = Integer(f[2][1], exception: false)
    raise Malformed, 'map entries' if entries.nil? || entries < 1
    t = Ty.of(f[2][2])
    raise Refuse, "map #{f[1].text}: value type #{t[:name]} must be 1 to 8 bytes" unless t[:bytes] <= 8 && !t[:ptr]
    raise Refuse, "map name #{f[1].text.inspect} is not a C identifier" unless f[1].text.match?(/\A\w+\z/)
    { name: f[1].text, entries: entries, value_bytes: t[:bytes], mtype: mtype }
  end

  def initialize(forms)
    @funcs = {}
    @maps = {}
    forms.each do |f|
      raise Malformed, "top-level form #{f.inspect[0, 40]}" unless f.is_a?(Array) && f.first.is_a?(String)
      case f.first
      when 'ir-module', 'abi-type'
        # abi-type describes the ABI of an aggregate; the subset has none, so it is not needed
      when 'function'
        fn = Func.new(f)
        raise Malformed, "function #{fn.name} defined twice" if @funcs.key?(fn.name)
        @funcs[fn.name] = fn
      when 'global'
        m = map_global(f)
        name = f[1].is_a?(Str) ? f[1].text : f[1].inspect[0, 40]
        raise Refuse, "global #{name} (only arrays in section maps are maps)" if m.nil?
        raise Malformed, "map #{m[:name]} defined twice" if @maps.key?(m[:name])
        @maps[m[:name]] = m
      else
        raise Refuse, "top-level form #{f.first}"
      end
    end
  end
end

class Emitter
  # The kernel's helper functions the subset calls, by id (as libbpf does: a function pointer whose value is the id).
  # name => [id, IR return (a scalar type name, or :ptr for any pointer), C return type, argument kinds]. Argument kinds:
  # :map (the address of a map global), :ptr (a stack slot's address or a pointer register), :int (an integer).
  HELPERS = {
    'bpf_ktime_get_ns' => [5, 'unsigned_long_long', 'u64', []],
    'bpf_get_smp_processor_id' => [8, 'unsigned_int', 'u32', []],
    'bpf_map_lookup_elem' => [1, :ptr, 'void *', %i[map ptr]],
    'bpf_map_update_elem' => [2, 'int', 'long', %i[map ptr ptr int]],
    'bpf_map_delete_elem' => [3, 'int', 'long', %i[map ptr]],
  }.freeze

  HEADER = <<~C
    /* generated by scripts/pathb-ebpf-emit.rb from Path B IR (prototype, docs/notes/pathb-ebpf.md) */
    struct nfcx_map_def { unsigned int type, key_size, value_size, max_entries; };
    typedef unsigned char u8;
    typedef unsigned short u16;
    typedef unsigned int u32;
    typedef unsigned long long u64;
    typedef signed char i8;
    typedef short i16;
    typedef int i32;
    typedef long long i64;
  C

  BINOPS = { 'wadd' => '+', 'wsub' => '-', 'wmul' => '*', 'and' => '&', 'or' => '|', 'xor' => '^' }.freeze
  CMPS = {
    'eq' => ['u', '=='], 'ne' => ['u', '!='],
    'lt.s' => ['s', '<'], 'le.s' => ['s', '<='], 'lt.u' => ['u', '<'], 'le.u' => ['u', '<=']
  }.freeze

  def initialize(mod, entry)
    @mod = mod
    @entry = entry
    @cname = {}
    @labels = {}
    @loop_conts = []
    @loop_count = 0
  end

  def run
    fn = @mod.funcs[@entry] or raise Refuse, "no function #{@entry}"
    raise Refuse, "entry #{@entry} takes #{fn.params.size} parameters (at most one: a pointer, the context)" unless fn.params.size <= 1
    raise Refuse, "entry #{@entry}: its parameter is not a pointer" unless fn.params.empty? || fn.params[0][1][:ptr]
    raise Refuse, "entry #{@entry} returns void" if fn.ret == :void
    order = []
    visit(@entry, {}, order)
    order.each_with_index { |f, i| @cname[f.name] = "f#{i}_#{f.name.gsub(/\W/, '_')[0, 40]}" }
    @helpers_used = {}
    body = order.map { |f| function_c(f) }
    out = [HEADER]
    # An array map: BPF_MAP_TYPE_ARRAY (2), u32 keys, the value's size, N entries. The loader reads this definition
    # from the section and creates the map; the program refers to it by a relocation.
    @mod.maps.each_value do |m|
      out << "__attribute__((section(\"maps\"), used)) struct nfcx_map_def map_#{m[:name]} = { #{m[:mtype]}, 4, #{m[:value_bytes]}, #{m[:entries]} };"
    end
    @helpers_used.each do |name, (id, c_ret, kinds)|
      params = kinds.empty? ? 'void' : kinds.map { |k| k == :int ? 'u64' : 'void *' }.join(', ')
      out << "static #{c_ret} (*h_#{name})(#{params}) = (void *)#{id};"
    end
    out.concat(body)
    out << prog_c
    out.join("\n")
  end

  private

  def visit(name, state, order)
    return if HELPERS.key?(name)
    return if state[name] == :done
    raise Refuse, "recursive call through #{name}" if state[name] == :active
    fn = @mod.funcs[name] or raise Refuse, "call to undefined function #{name}"
    state[name] = :active
    callees(fn).each { |c| visit(c, state, order) }
    state[name] = :done
    order << fn
  end

  def callees(fn)
    names = []
    walk(fn.body) do |a|
      next unless a.first == 'call'
      raise Malformed, 'call form' if a.size < 3
      ref = a[2]
      raise Refuse, "#{fn.name}: indirect call" unless ref.is_a?(Ref) && ref.kind == :fn
      raise Refuse, "#{fn.name}: variadic call" if a[3].is_a?(Array) && a[3].first == 'variadic'
      names << ref.name
    end
    names.uniq
  end

  def prog_c
    entry = @mod.funcs[@entry]
    if entry.params.empty?
      <<~C
        __attribute__((section("prog"), used)) int nfcx_prog(void *ctx) {
          (void)ctx;
          return (int)#{@cname[@entry]}();
        }
      C
    else
      <<~C
        __attribute__((section("prog"), used)) int nfcx_prog(void *ctx) {
          return (int)#{@cname[@entry]}(ctx);
        }
      C
    end
  end

  def function_c(fn)
    @goto_targets = Set.new
    walk(fn.body) { |a| @goto_targets << a[1].text if a.first == 'goto' && a[1].is_a?(Str) }
    params = fn.params.map { |n, t| "#{t[:c]} r#{n}" }
    params = ['void'] if params.empty?
    rtype = fn.ret == :void ? 'void' : fn.ret[:c]
    lines = ["static __attribute__((always_inline)) #{rtype} #{@cname[fn.name]}(#{params.join(', ')}) {"]
    fn.slots.each_value do |s|
      if s[:ptr]
        lines << "  void * #{s[:cname]} = 0;"
      else
        lines << "  u8 #{s[:cname]}[#{s[:bytes]}] __attribute__((aligned(#{s[:align]})));"
      end
    end
    pnums = fn.params.map(&:first)
    fn.regs.each { |n, t| lines << "  #{t[:c]} r#{n} __attribute__((unused)) = 0;" unless pnums.include?(n) }
    fn.body.each { |s| lines.concat(stmt(fn, s, '  ')) }
    lines << '}'
    lines.join("\n")
  end

  def stmt(fn, x, ind)
    raise Malformed, "statement #{x.inspect[0, 60]}" unless x.is_a?(Array) && x.first.is_a?(String)
    case x.first
    when 'slot'
      []
    when 'let'
      raise Malformed, 'let form' unless x.size == 4
      assign(fn, x[1], x[3], ind)
    when 'set'
      raise Malformed, 'set form' unless x.size == 3
      assign(fn, x[1], x[2], ind)
    when 'store'
      raise Malformed, 'store form' unless x.size == 4
      t = Ty.of_type(x[1])
      if t[:ptr]
        return ["#{ind}#{ptr_slot(fn, x[2])} = #{pointer(fn, x[3])};"]
      end
      expr, avail = address(fn, x[2])
      raise Refuse, 'store through a pointer (the context is read-only here)' if avail.nil?
      raise Refuse, "store of #{t[:bytes]} bytes with #{avail} left in a slot" if t[:bytes] > avail
      v = operand(fn, x[3])
      ["#{ind}{ #{t[:c]} tmp = #{cast(t, v)}; __builtin_memcpy(#{expr}, &tmp, sizeof tmp); }"]
    when 'eval'
      raise Malformed, 'eval form' unless x.size == 2
      ["#{ind}(void)(#{rvalue(fn, x[1])});"]
    when 'unreachable'
      raise Malformed, 'unreachable form' unless x.size == 1
      ["#{ind}__builtin_unreachable();"]
    when 'nonnull'
      raise Malformed, 'nonnull form' unless x.size == 2
      pointer(fn, x[1])
      []
    when 'loop'
      loop_stmt(fn, x, ind)
    when 'break'
      raise Malformed, 'break outside a loop' if @loop_conts.empty?
      ["#{ind}break;"]
    when 'continue'
      raise Malformed, 'continue outside a loop' if @loop_conts.empty?
      ["#{ind}goto #{@loop_conts.last};"]
    when 'if'
      branches(fn, x, ind)
    when 'block'
      ["#{ind}{"] + x[1..].flat_map { |s| stmt(fn, s, ind + '  ') } + ["#{ind}}"]
    when 'goto'
      raise Malformed, 'goto form' unless x.size == 2 && x[1].is_a?(Str)
      ["#{ind}goto #{label(fn, x[1].text)};"]
    when 'label'
      raise Malformed, 'label form' unless x.size == 2 && x[1].is_a?(Str)
      # a label no goto reaches is dropped (clang's -Wunused-label is an error under -Werror)
      return [] unless @goto_targets.include?(x[1].text)
      ["#{label(fn, x[1].text)}: ;"]
    when 'return'
      if fn.ret == :void
        raise Malformed, 'return form' unless x.size == 1
        ["#{ind}return;"]
      else
        raise Malformed, 'return form' unless x.size == 2
        ["#{ind}return #{cast(fn.ret, operand(fn, x[1]))};"]
      end
    else
      raise Refuse, "statement form #{x.first}"
    end
  end

  # (loop (body S...) (step S...)): repeat { body; cont: step }. break leaves the C loop, continue jumps to cont.
  def loop_stmt(fn, x, ind)
    raise Malformed, 'loop form' unless x.size == 3
    body = x[1]
    step = x[2]
    raise Malformed, 'loop body' unless body.is_a?(Array) && body.first == 'body'
    raise Malformed, 'loop step' unless step.is_a?(Array) && step.first == 'step'
    @loop_count += 1
    cont = "cont#{@loop_count}"
    @loop_conts.push(cont)
    lines = ["#{ind}for (;;) {"]
    body[1..].each { |s| lines.concat(stmt(fn, s, ind + '  ')) }
    lines << "#{ind}  #{cont}: ;" if continues_to_here?(body)
    step[1..].each { |s| lines.concat(stmt(fn, s, ind + '  ')) }
    lines << "#{ind}}"
    @loop_conts.pop
    lines
  end

  # Does a continue in this body target the loop being emitted? A continue in a nested loop does not.
  def continues_to_here?(x)
    return false unless x.is_a?(Array)
    return true if x.first == 'continue'
    return false if x.first == 'loop'
    x.any? { |y| continues_to_here?(y) }
  end

  def branches(fn, x, ind)
    raise Malformed, 'if form' unless x.size >= 3 && x.size <= 4
    cond = operand(fn, x[1])
    then_b = x[2]
    else_b = x[3]
    raise Malformed, 'if then branch' unless then_b.is_a?(Array) && then_b.first == 'then'
    lines = ["#{ind}if (#{cond}) {"]
    then_b[1..].each { |s| lines.concat(stmt(fn, s, ind + '  ')) }
    if else_b
      raise Malformed, 'if else branch' unless else_b.is_a?(Array) && else_b.first == 'else'
      lines << "#{ind}} else {"
      else_b[1..].each { |s| lines.concat(stmt(fn, s, ind + '  ')) }
    end
    lines << "#{ind}}"
    lines
  end

  def label(fn, text)
    @labels[[fn.name, text]] ||= "L#{@labels.size}"
  end

  def assign(fn, rstr, rv, ind)
    n = Ty.regnum(rstr)
    raise Malformed, "assignment to #{rstr.inspect[0, 30]}" if n.nil?
    t = fn.regs[n] or raise Refuse, "register %#{n} is never declared"
    # A pointer register copied from another one (both are C locals).
    return ["#{ind}r#{n} = #{pointer(fn, rv)};"] if t[:ptr] && Ty.regnum(rv)
    ["#{ind}r#{n} = #{cast(t, rvalue(fn, rv))};"]
  end

  # An integer constant operand ((const T K) or a bare literal K in a form that takes one), or nil.
  def const_int(x)
    return nil unless x.is_a?(Array) && x.first == 'const' && x.size == 3 && x[2].is_a?(String)
    return nil unless x[2].match?(/\A-?(0x[0-9a-fA-F]+|\d+)\z/)
    Integer(x[2], exception: false)
  end

  # Is x an integer read from memory through a pointer: a register whose only definition is such a load, possibly
  # converted with iconv? Only such an integer may become a pointer (i2p): the context fields data and data_end are
  # read this way, and the verifier then types the result as a packet pointer. Any other integer is refused.
  def ctx_int?(fn, x, depth = 0)
    n = Ty.regnum(x)
    return false if n.nil? || depth > 8
    defs = fn.defs[n]
    return false unless defs.size == 1 && defs[0].is_a?(Array)
    d = defs[0]
    case d.first
    when 'iconv'
      d.size == 3 && ctx_int?(fn, d[2], depth + 1)
    when 'load'
      return false unless d.size == 3 && !Ty.ptr_type?(d[1])
      base = d[2]
      base = base[1] if base.is_a?(Array) && base.first == 'offset'
      b = Ty.regnum(base)
      !b.nil? && fn.regs[b] && fn.regs[b][:ptr]
    else
      false
    end
  end

  def slot_of(fn, x)
    raise Refuse, "address #{x.inspect[0, 40]} is not a slot" unless x.is_a?(Ref) && x.kind == :slot
    s = fn.slots[x.name] or raise Refuse, "unknown slot #{x.name}"
    [s[:cname], s[:bytes]]
  end

  def ptr_slot(fn, x)
    raise Refuse, "pointer value in #{x.inspect[0, 40]} (only pointer slots hold pointers)" unless x.is_a?(Ref) && x.kind == :slot
    s = fn.slots[x.name] or raise Refuse, "unknown slot #{x.name}"
    raise Refuse, "slot #{x.name} is not a pointer slot" unless s[:ptr]
    s[:cname]
  end

  # The pointer register x names. A pointer is only ever passed along or dereferenced; it is never a value.
  def pointer(fn, x)
    return '((void *)0)' if x.is_a?(Array) && x.first == 'null' && x.size == 2 && Ty.ptr_type?(x[1])
    n = Ty.regnum(x)
    t = n && fn.regs[n]
    raise Refuse, "#{x.inspect[0, 40]} is not a pointer register" unless t && t[:ptr]
    "r#{n}"
  end

  # The C address of a load or store: [expression, bytes available from it, or nil when it is a pointer].
  # A slot is a stack array; a pointer is the context (its bounds are the verifier's to check).
  def address(fn, addr)
    off = 0
    base = addr
    if addr.is_a?(Array) && addr.first == 'offset'
      raise Malformed, 'offset form' unless addr.size == 3
      raise Refuse, "offset #{addr[2].inspect[0, 30]} is not a constant" unless addr[2].is_a?(String) && addr[2].match?(/\A\d+\z/)
      off = addr[2].to_i
      base = addr[1]
    end
    if base.is_a?(Ref)
      cn, size = slot_of(fn, base)
      raise Refuse, "offset #{off} outside a slot of #{size} bytes" if off > size
      return ["((char *)#{cn} + #{off})", size - off]
    end
    ["((char *)#{pointer(fn, base)} + #{off})", nil]
  end

  def rvalue(fn, x)
    return operand(fn, x) unless x.is_a?(Array) && x.first.is_a?(String) && x.first != 'const'
    case x.first
    when 'load'
      raise Malformed, 'load form' unless x.size == 3
      t = Ty.of_type(x[1])
      return ptr_slot(fn, x[2]) if t[:ptr]
      expr, avail = address(fn, x[2])
      raise Refuse, "load of #{t[:bytes]} bytes with #{avail} left in a slot" if avail && t[:bytes] > avail
      # A slot is aligned (its declared alignment), so memcpy is one load. A context or packet address has no known
      # alignment: memcpy from it becomes byte loads the verifier sees at offsets that are no field. A typed load is one ldx.
      return "(*(const #{t[:c]} *)(#{expr}))" if avail.nil?
      "({ #{t[:c]} tmp; __builtin_memcpy(&tmp, #{expr}, sizeof tmp); tmp; })"
    when *BINOPS.keys
      raise Malformed, "#{x.first} form" unless x.size == 4
      t = Ty.of(x[1])
      refuse_bool_arith(x.first, t)
      a = operand(fn, x[2])
      b = operand(fn, x[3])
      cast(t, "((#{t[:u]})(#{a}) #{BINOPS[x.first]} (#{t[:u]})(#{b}))")
    when 'wneg', 'not'
      raise Malformed, "#{x.first} form" unless x.size == 3
      t = Ty.of(x[1])
      refuse_bool_arith(x.first, t)
      a = operand(fn, x[2])
      op = x.first == 'wneg' ? '-' : '~'
      cast(t, "(#{op}(#{t[:u]})(#{a}))")
    when 'offset'
      # A pointer into the context or a packet: base plus a constant byte offset.
      raise Malformed, 'offset form' unless x.size == 3
      raise Refuse, "offset #{x[2].inspect[0, 30]} is not a constant" unless x[2].is_a?(String) && x[2].match?(/\A\d+\z/)
      "((void *)((char *)#{pointer(fn, x[1])} + #{x[2].to_i}))"
    when 'index'
      # A pointer to element k (a constant) of an array of elements of esz bytes: base plus k * esz.
      raise Malformed, 'index form' unless x.size == 4
      k = const_int(x[2])
      esz = Integer(x[3], exception: false)
      raise Malformed, 'index element size' if esz.nil?
      raise Refuse, "index element size #{esz} (1 to 8 supported)" unless esz.between?(1, 8)
      if k.nil?
        # A register index: base plus idx * esz, signed 64-bit. No bounds check is emitted; the verifier proves the
        # access from the checks the program makes (e.g. d + i >= e before d[i]), or rejects it.
        idx = x[2]
        raise Refuse, "index #{idx.inspect[0, 30]} is a pointer" if Ty.regnum(idx) && fn.regs[Ty.regnum(idx)] && fn.regs[Ty.regnum(idx)][:ptr]
        return "((void *)((char *)#{pointer(fn, x[1])} + (long long)(#{operand(fn, idx)}) * #{esz}))"
      end
      "((void *)((char *)#{pointer(fn, x[1])} + #{k * esz}))"
    when 'i2p'
      raise Malformed, 'i2p form' unless x.size == 3
      raise Refuse, 'i2p to a type that is not a pointer' unless Ty.ptr_type?(x[1])
      unless ctx_int?(fn, x[2])
        raise Refuse, "i2p of #{x[2].inspect[0, 30]}: only an integer read through a pointer (a context field) can become a pointer"
      end
      "((void *)(u64)#{operand(fn, x[2])})"
    when *CMPS.keys
      raise Malformed, "#{x.first} form" unless x.size == 4
      if Ty.ptr_type?(x[1])
        # Pointer comparisons are unsigned, and only the equality and unsigned orders are meaningful.
        raise Refuse, "#{x.first} of pointers (only eq ne lt.u le.u)" unless %w[eq ne lt.u le.u].include?(x.first)
        return "((char *)#{pointer(fn, x[2])} #{CMPS[x.first][1]} (char *)#{pointer(fn, x[3])})"
      end
      t = Ty.of(x[1])
      kind, op = CMPS[x.first]
      ct = kind == 's' ? t[:s] : t[:u]
      a = operand(fn, x[2])
      b = operand(fn, x[3])
      "((#{ct})(#{a}) #{op} (#{ct})(#{b}))"
    when 'bitcast'
      raise Malformed, 'bitcast form' unless x.size == 3
      raise Refuse, 'bitcast to a non-pointer' unless Ty.ptr_type?(x[1])
      a = x[2]
      if a.is_a?(Ref) && a.kind == :slot
        s = fn.slots[a.name] or raise Refuse, "unknown slot #{a.name}"
        raise Refuse, 'bitcast of a pointer slot' if s[:ptr]
        "((void *)#{s[:cname]})"
      else
        "((void *)#{pointer(fn, a)})"
      end
    when 'iconv'
      raise Malformed, 'iconv form' unless x.size == 3
      t = Ty.of(x[1])
      cast(t, operand(fn, x[2]))
    when 'call'
      call_expr(fn, x)
    else
      raise Refuse, "form #{x.first} is not in the eBPF subset"
    end
  end

  def refuse_bool_arith(op, t)
    raise Refuse, "#{op} of bool" if t[:bool]
  end

  def call_expr(fn, x)
    raise Malformed, 'call form' if x.size < 3
    ref = x[2]
    raise Refuse, "#{fn.name}: indirect call" unless ref.is_a?(Ref) && ref.kind == :fn
    raise Refuse, "#{fn.name}: variadic call" if x[3].is_a?(Array) && x[3].first == 'variadic'
    if HELPERS.key?(ref.name)
      id, ir_ret, c_ret, kinds = HELPERS[ref.name]
      args = x[3..]
      raise Refuse, "helper #{ref.name} takes #{kinds.size} arguments, got #{args.size}" unless args.size == kinds.size
      ret_ok = ir_ret == :ptr ? x[1].is_a?(Array) && x[1].first == 'ptr' : x[1] == ir_ret
      raise Refuse, "call of helper #{ref.name} with return type #{x[1].inspect[0, 40]}" unless ret_ok
      cargs = args.each_with_index.map { |a, i| helper_arg(fn, kinds[i], a) }
      @helpers_used[ref.name] = [id, c_ret, kinds]
      return "h_#{ref.name}(#{cargs.join(', ')})"
    end
    callee = @mod.funcs[ref.name] or raise Refuse, "call to undefined function #{ref.name}"
    ret_ok = callee.ret == :void ? x[1] == 'void' : x[1] == callee.ret[:name]
    raise Refuse, "call of #{ref.name} with a different return type" unless ret_ok
    args = x[3..]
    raise Refuse, "call of #{ref.name} with #{args.size} arguments, expects #{callee.params.size}" unless args.size == callee.params.size
    cargs = args.each_with_index.map do |a, i|
      pt = callee.params[i][1]
      pt[:ptr] ? "((void *)#{pointer(fn, a)})" : cast(pt, operand(fn, a))
    end
    "#{@cname[callee.name]}(#{cargs.join(', ')})"
  end

  def helper_arg(fn, kind, a)
    case kind
    when :map
      raise Refuse, "map argument #{a.inspect[0, 40]} is not a map" unless a.is_a?(Ref) && a.kind == :global && @mod.maps.key?(a.name)
      "((void *)&map_#{a.name})"
    when :ptr
      if a.is_a?(Ref) && a.kind == :slot
        s = fn.slots[a.name] or raise Refuse, "unknown slot #{a.name}"
        raise Refuse, "a pointer slot's address as a helper argument" if s[:ptr]
        "((void *)#{s[:cname]})"
      else
        "((void *)#{pointer(fn, a)})"
      end
    when :int
      "((u64)(#{operand(fn, a)}))"
    end
  end

  def operand(fn, x)
    n = Ty.regnum(x)
    if n
      t = fn.regs[n] or raise Refuse, "register %#{n} is never declared"
      raise Refuse, "pointer %#{n} used as a value" if t[:ptr]
      return "r#{n}"
    end
    if x.is_a?(Array) && x.first == 'const' && x.size == 3
      t = Ty.of(x[1])
      v = x[2]
      raise Refuse, "constant #{v.inspect[0, 30]} (integers only)" unless v.is_a?(String) && v.match?(/\A-?(0x[0-9a-fA-F]+|\d+)\z/)
      i = Integer(v, 10, exception: false) || Integer(v, 16, exception: false) || Integer(v, exception: false)
      lit = i > 2**63 - 1 ? "#{i}ULL" : "#{i}LL"
      return "((#{t[:c]})(#{lit}))"
    end
    raise Refuse, "operand #{x.inspect[0, 60]} is not in the eBPF subset"
  end
end

def main(argv)
  entry = 'main'
  file = nil
  argv.each do |a|
    if a.start_with?('--entry=')
      entry = a.split('=', 2)[1]
    elsif a == '-' || !a.start_with?('--')
      file = a
    else
      warn "usage: pathb-ebpf-emit.rb [--entry=NAME] [FILE.ir | -]"
      return 1
    end
  end
  src = file.nil? || file == '-' ? $stdin.read : File.read(file)
  mod = IrModule.new(parse(tokenize(src)))
  $stdout.write(Emitter.new(mod, entry).run)
  0
rescue Refuse => e
  warn "refused: #{e.message}"
  3
rescue Malformed => e
  warn "error: malformed IR: #{e.message}"
  1
end

exit main(ARGV) if $PROGRAM_NAME == __FILE__
