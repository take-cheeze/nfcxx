#!/usr/bin/env ruby
# frozen_string_literal: true
#
# Path B SSA (docs/notes/pathb-ssa.md). Converts every function of a stage 2 IR module (tests/pathb-ir/*.ir) to an
# SSA control-flow graph. Structured control flow becomes basic blocks. A scalar slot whose address is never taken,
# and a register assigned with `set`, become SSA values; `phi` joins are placed on the iterated dominance frontier
# (Cytron et al.). Stores and loads of promoted slots disappear; the other slots stay in memory.
#
#   scripts/pathb-ssa.rb FILE.ir              print the module with its functions in SSA form
#   scripts/pathb-ssa.rb --check FILE.ir      verify only; summary on stderr (exit 1 on a failed check)
#   scripts/pathb-ssa.rb --run N... FILE.ir   run `main` on integer arguments, in the structured IR and in the
#                                             SSA form, and print both results (`structured=unsupported` when the
#                                             structured interpreter does not model a construct, e.g. goto)
#
# Every converted function is verified: each name is defined once, each use is dominated by its definition, and
# each phi has exactly one argument per predecessor. A function that the converter cannot model is left as it was
# (stderr says so).
#
# A switch becomes a dispatch terminator `(switch OP (case V B)... (default B))`: V is an integer canonical for the
# operand's type, and B is the block of a `case` or `default` marker. Fallthrough is a `br` from the block still open
# before a marker. Without a default marker the default target is the block after the switch.

Ref = Struct.new(:sigil, :raw)   # $"x", @"x", &"f": raw is the quoted name, quotes included
Str = Struct.new(:raw)           # a quoted string token, quotes included
Fn = Struct.new(:name, :ret, :params, :slots, :body, :attrs, :pads, :spec_pads)
Blk = Struct.new(:instrs, :term, :loc, :eh, :reached)  # loc: the (loc FILE LINE) statement the block's last instruction was given under
# eh (zero-cost exception tables, docs/notes/pathb-zero-cost-eh.md): the landing pad its calls unwind to (N of (eh-state N), 0
# none), or :term (a landing pad's own code: a throw calls std::terminate). reached: some reached block jumps to it.
Phi = Struct.new(:var, :name, :type, :inc)
class Unsupported < StandardError; end
# A run that takes more steps than its budget (Machine#initialize). An Unsupported, so a caller that does not budget
# a run sees the same outcome as for any other run it cannot model.
class StepLimit < Unsupported; end
class Fail < StandardError; end
class Trap < StandardError; end
# A longjmp: the jump buffer's address and the value. The frame that holds the matching _setjmp resumes there.
class LongJump < StandardError
  attr_reader :buf, :value

  def initialize(buf, value)
    @buf = buf
    @value = value
    super("longjmp")
  end
end

SETJMP_NAMES = { '"_setjmp"' => true, '"setjmp"' => true, '"sigsetjmp"' => true, '"__sigsetjmp"' => true }.freeze
AGG_HEADS = %w[struct union array fn].freeze
# Operations that cannot trap or have effects: a `let` of one with no use is removed.
PURE_OPS = %w[const null load iconv wadd wsub wmul wneg lt.s lt.u le.s le.u eq ne and or xor not index offset
              fadd fsub fmul fdiv fneg fconv i2f u2f lt.f le.f].freeze
PURE_OP = {}   # PURE_OPS as a set (pure_rv? runs for every let)
PURE_OPS.each { |o| PURE_OP[o] = true }

# ---- reader and printer ---------------------------------------------------------------------------------------------

def quoted_end(s, i)
  j = i + 1
  while j < s.size
    return j if s[j] == '"'

    j += s[j] == "\\" ? 2 : 1
  end
  raise Fail, "unterminated string at #{i}"
end

# The same tokens as a character loop: a parenthesis, a string, a $ @ or & prefixed string, or a run of other characters
# (which stops before a quote). One scan: the loop tested every character with a regex, which dominated the run time.
TOKEN_WS = " \t\r\n\f\v"

# The end (after the closing quote) of the string that starts at i, or nil: a backslash escapes the next character
# except a newline, as `.` does not match one.
def token_string_end(s, i)
  j = i + 1
  while j < s.size
    if s[j] == "\\"
      return nil unless j + 1 < s.size && s[j + 1] != "\n"

      j += 2
    elsif s[j] == '"'
      return j + 1
    else
      j += 1
    end
  end
  nil
end

def scan_tokens(s)
  out = []
  i = 0
  n = s.size
  while i < n
    c = s[i]
    if c == "(" || c == ")"
      out << c
      i += 1
    elsif c == '"' && (e = token_string_end(s, i))
      out << s[i...e]
      i = e
    elsif "$@&".include?(c) && i + 1 < n && s[i + 1] == '"' && (e = token_string_end(s, i + 1))
      out << s[i...e]
      i = e
    elsif c != '"' && !TOKEN_WS.include?(c)
      j = i + 1
      j += 1 while j < n && !TOKEN_WS.include?(s[j]) && s[j] != "(" && s[j] != ")" && s[j] != '"'
      out << s[i...j]
      i = j
    else
      i += 1
    end
  end
  out
end

def tokenize(s)
  out = scan_tokens(s)
  out.map do |t|
    if t.start_with?('"')
      Str.new(t)
    elsif t.length > 1 && t[1] == '"' && "$@&".include?(t[0])
      Ref.new(t[0], t[1..])
    else
      t
    end
  end
end

# A literal the IR writes in a form Integer() or Float() does not read: a hex integer (the value of its type, as canon
# gives it) and an infinity (1e999 is read by Float as the same value). NaN is left as written: Float() cannot read it.
def normalise_literals(x)
  return x unless x.is_a?(Array)

  x = x.map { |y| normalise_literals(y) }
  return x unless head(x) == "const" && x.size >= 3 && x[1].is_a?(String) && x[2].is_a?(String)

  type, val = x[1], x[2]
  if float_type?(type) || type == "std::float16_t" || type == "std::bfloat16_t"
    x[2] = "1e999" if val == "+Infinity"
    x[2] = "-1e999" if val == "-Infinity"
  elsif hex_literal?(val) && INT_TYPES.key?(type)
    x[2] = canon(Integer(val, 16), type).to_s
  elsif hex_literal?(val) && type == "bool"
    x[2] = canon(Integer(val, 16), type).to_s
  end
  x
end

def read_forms(text)
  stack = [[]]
  tokenize(text).each do |t|
    case t
    when "(" then stack.push([])
    when ")"
      raise Fail, "unbalanced parentheses" if stack.size < 2

      done = stack.pop
      stack.last << done
    else stack.last << t
    end
  end
  raise Fail, "unbalanced parentheses" unless stack.size == 1

  normalise_literals(stack[0])
end

def sx(x)
  case x
  when Array then "(#{x.map { |y| sx(y) }.join(' ')})"
  when Ref then x.sigil + x.raw
  when Str then x.raw
  else x.to_s
  end
end

def head(x)
  return nil unless x.is_a?(Array)
  h = x[0]
  h.is_a?(String) ? h : nil
end
def reg?(x) = x.is_a?(String) && x.start_with?("%")
SLOT_KEYS = {}
def slot_key(a)
  return nil unless a.is_a?(Ref) && a.sigil == "$"

  SLOT_KEYS[a.raw] ||= -"$#{a.raw}"
end
def scalar_type?(t) = !(AGG_HEADS.include?(head(t)) || t == "long_double" || t == "void")
def succs(term)
  case term[0]
  when "br" then [term[1]]
  # The entry of a function with landing pads (zero-cost exception tables): an empty block that jumps to the body. The
  # pads are its successors too, for every analysis: the unwinder enters them, mid-call, from the calls of the blocks
  # whose (eh-unwind B) names them, with no edge, so no value of the body reaches them (they read memory).
  when "eh-entry" then term[1..]
  when "condbr" then [term[2], term[3]]
  when "switch" then term[2].map { |_, b| b } + [term[3]]
  else []
  end
end

def clause(s, name)
  c = s.find { |x| head(x) == name }
  c ? c[1..] : []
end

# Linkage markers and constructor/destructor attributes follow the parameters; they have no runtime meaning in the body.
FN_ATTR_HEADS = %w[static weak constructor destructor noinline used section always-inline unchecked system eh-types eh-noexcept eh-spec].freeze
# (eh-spec-pad PAD ID...): a landing pad's own dynamic exception specification (an inlined copy's, scripts/pathb-ir-opt.rb)
PAD_SPEC_HEAD = "eh-spec-pad".freeze
# The heads above as sets, and those of the forms that are not the body (fn_of looks at every statement of a function).
FN_ATTR_HEAD = {}
FN_ATTR_HEADS.each { |h| FN_ATTR_HEAD[h] = true }
FN_NOT_BODY_HEAD = { "ret" => true, "params" => true, "slot" => true, "eh-pad" => true, PAD_SPEC_HEAD => true }
FN_ATTR_HEADS.each { |h| FN_NOT_BODY_HEAD[h] = true }

def fn_of(form)
  ret = nil
  params = nil
  slots = []
  body = []
  attrs = []
  pads = []
  spec_pads = {}
  i = 2
  n = form.size
  while i < n
    x = form[i]
    h = head(x)
    if h == "ret"
      ret ||= x
    elsif h == "params"
      params ||= x
    elsif h == "slot"
      slots << x
    elsif h == "eh-pad"
      pads << x
    elsif h == PAD_SPEC_HEAD
      (spec_pads[x[1].to_s] ||= []) << x[2..]
    elsif FN_ATTR_HEAD.key?(h)
      attrs << x
    else
      body << x
    end
    i += 1
  end
  Fn.new(form[1], ret, params, slots, body, attrs, pads, spec_pads)
end

# The caller's own dynamic exception specification as the tail of the action chains of an inlined copy's pads (see build):
# [its type ids, the type id of catch (...)], or nil. A function with a specification has no pads of its own that need it:
# QBE's ehspec filter ends their chains.
def fn_spec_tail(fn)
  spec = fn.attrs.find { |x| head(x) == "eh-spec" }
  return nil unless spec
  types = fn.attrs.find { |x| head(x) == "eh-types" }
  all = types ? types[1..].each_with_index.select { |t, _| !t.is_a?(Ref) && t.to_s == "0" }.map { |_, i| (i + 1).to_s }.first : nil
  [spec[1..], all]
end

# ---- structured IR to basic blocks ----------------------------------------------------------------------------------

class Cfg
  attr_reader :blocks

  def pad_block = (@pad_block || {})

  def initialize
    @blocks = []
    @labels = {}
    @defined_labels = {}
    @targets = []   # [break target, continue target or nil] for each enclosing loop and switch, innermost last
    @switches = []  # { cases: [[value, block]], default: block or nil } for each enclosing switch
  end

  def build(body, void, pads = [], spec_pads = {}, fn_spec = nil)
    entry = new_block
    @blocks[entry].eh = 0
    @blocks[entry].reached = true
    @eh_text = 0
    unless pads.empty?
      first = new_block
      set_term(entry, ["br", first])
      entry = first
    end
    cur = lower_list(body, entry)
    set_term(cur, void ? ["ret"] : ["unreachable"]) if @blocks[cur].term.nil?
    # (eh-pad N CLEANUP (TID...) [(eh-outer K)] STMT...): pad N's code. Its first block is the landing pad (no jump reaches
    # it); its code runs in the :term state; it ends in a handler's label, std::terminate, (eh-resume EXC) or, for a pad of
    # an inlined callee (eh-outer K: the copy K, scripts/pathb-ir-opt.rb), (eh-resume-outer K EXC).
    @pad_forms = pads.to_h { |p| [p[1], p] }
    @spec_pads = spec_pads
    @fn_spec = fn_spec
    @in_pads = true
    pads.each do |p|
      b = new_block
      @blocks[b].eh = :term
      @blocks[b].reached = true
      @blocks[b].instrs << ["eh-pad"]   # its action chain and specification lists: below, once every copy's entry state is known
      @eh_text = :term
      @pad_block ||= {}
      @pad_block[p[1]] = b
      c = lower_list(p[(head(p[4]) == "eh-outer" ? 5 : 4)..], b)
      set_term(c, ["unreachable"]) if @blocks[c].term.nil?
    end
    @in_pads = false
    # An inlined callee's resume, and the pads' action chains: a copy inlined into a pad's code is entered after the pads
    # lowered before that pad.
    (@deferred || []).each do |cur, k, exc, sel|
      o = outer_of(k)
      if o == :term
        @blocks[cur].instrs << ["eval", ["call", "void", Ref.new("&", '"_ZSt9terminatev"')]]
        set_term(cur, ["unreachable"])
      elsif o.is_a?(Integer) && o > 0
        # into that pad's chain as its stub goes there: the exception and the selector in the slots its stub stores to
        # (the pad of another inlined copy has that copy's slots)
        exc_st, sel_st = pad_stub_stores(o.to_s)
        @blocks[cur].instrs << [exc_st[0], exc_st[1], exc_st[2], exc] if exc_st
        @blocks[cur].instrs << [sel_st[0], sel_st[1], sel_st[2], sel] if sel_st && sel
        set_term(cur, ["br", label_block(pad_chain_label(o.to_s))])
      else
        nb = new_block
        @blocks[nb].eh = 0
        set_term(cur, ["br", nb])
        @blocks[nb].instrs << ["eval", ["call", "void", Ref.new("&", '"_Unwind_Resume"'), exc]]
        set_term(nb, ["unreachable"])
      end
    end
    (@pad_block || {}).each do |id, b|
      lists = []
      cl, types = pad_actions(id, {}, lists)
      # The caller's own specification (a function with one) is the last filter of a copy's chain, as QBE's ehspec is that of
      # the function's own pads. A pad with a list of its own has no ehspec of QBE's: its chain gets the filter here, unless it
      # ends in a terminate state (its outer state is one: an exception that leaves it calls std::terminate, so the chain's last
      # record is catch (...)).
      p = @pad_forms[id]
      if @fn_spec && head(p[4]) == "eh-outer"
        ids, catch_all = @fn_spec
        if outer_of(p[4][1]) == :term
          raise Fail, "a function with a dynamic exception specification has no catch (...) type" unless catch_all
          types << catch_all
        elsif !lists.empty?
          lists << ids
          types << -lists.size
        end
      end
      @blocks[b].instrs[0] = ["eh-pad", cl, *types]
      # (eh-spec-pad K ID...): the pad's list K, its filter is the chain's -K (qbe ehspecpad K)
      lists.each_with_index { |ids, i| @blocks[b].instrs.insert(1 + i, ["eh-spec-pad", i + 1, *ids]) }
    end
    @blocks[0].term = ["eh-entry", 1, *@pad_block.values] unless pads.empty?
    # a jump to a label no (label) statement defines would become an empty block that ends in unreachable
    undefined = @labels.keys.reject { |l| (@defined_labels || {})[l] }
    raise Fail, "goto to the undefined label #{undefined.first}" unless undefined.empty?
    @blocks.each { |b| b.term ||= ["unreachable"] }
    self
  end

  private

  def new_block
    @blocks << Blk.new([], nil)
    @blocks.size - 1
  end

  def set_term(b, t)
    raise Fail, "B#{b} terminated twice" if @blocks[b].term

    @blocks[b].term = t
    # A block begins in the exception state of the first reached block that jumps to it.
    if @blocks[b].reached
      succs(t).each do |s|
        @blocks[s].reached = true
        @blocks[s].eh = @blocks[b].eh if @blocks[s].eh.nil?
      end
    end
    true   # `set_term(...) && new_block`
  end

  # (eh-state N): the calls after it unwind to pad N. A block has one state: a change after an instruction begins a block.
  def eh_state(n, cur)
    blk = @blocks[cur]
    @eh_text = n
    return cur if blk.eh == n

    if blk.instrs.empty?
      blk.eh = n
      return cur
    end
    nb = new_block
    @blocks[nb].eh = n
    set_term(cur, ["br", nb])
    nb
  end

  def lower_list(stmts, cur)
    stmts.each { |s| cur = lower_stmt(s, cur) }
    cur
  end

  def label_block(name) = (@labels[name] ||= new_block)

  # The state an inlined copy K was entered in (eh-inline-begin K): its callee's state 0 and its pads' resume go there.
  def outer_of(k) = (@inline_outer || {})[k] || 0

  # Pad id's cleanup flag and action chain: its own clauses, then its own specification's filter (-K: its list K, appended to
  # lists), and for an inlined callee's pad what the pad of the state the copy was entered in adds after them (the exception
  # goes on there, past that pad's filter too).
  def pad_actions(id, seen, lists)
    p = @pad_forms.fetch(id) { raise Fail, "no landing pad #{id}" }
    cl = p[2]
    types = p[3].dup
    (@spec_pads[id.to_s] || []).each do |ids|
      lists << ids
      types << -lists.size
    end
    if head(p[4]) == "eh-outer" && !seen[id]
      seen[id] = true
      o = outer_of(p[4][1])
      if o == :term
        cl = "1"
      elsif o.is_a?(Integer) && o > 0
        ocl, otypes = pad_actions(o.to_s, seen, lists)
        types += otypes
        cl = "1" if ocl == "1"
      end
    end
    [cl, types]
  end

  # (eh-tid N) in a pad's code: the type id N as a long constant
  def eh_tids(x)
    return x unless x.is_a?(Array)
    return ["const", "long", x[1]] if head(x) == "eh-tid"

    x.map { |y| eh_tids(y) }
  end

  # The stores of pad id's stub, before its first jump: [the exception's, the selector's] (be/nfcxx_ir_eh.h writes them in
  # that order, of (eh-exc) and (eh-sel)).
  def pad_stub_stores(id)
    p = @pad_forms.fetch(id) { raise Fail, "no landing pad #{id}" }
    stub = p.drop(head(p[4]) == "eh-outer" ? 5 : 4).take_while { |x| head(x) != "goto" }
    stub.select { |x| head(x) == "store" }.first(2)
  end

  # The first jump of pad id's code: the node of its chain, past the stub that keeps the exception and the selector.
  def pad_chain_label(id)
    g = @pad_forms.fetch(id) { raise Fail, "no landing pad #{id}" }.find { |x| head(x) == "goto" }
    raise Fail, "landing pad #{id} has no chain" unless g

    g[1].raw
  end

  # Every case returns the block where control continues; that block is always open. After a jump the
  # continuation is a fresh block with no predecessor, which the converter drops.
  def lower_stmt(s, cur)
    @blocks[cur].eh = @eh_text if @blocks[cur].eh.nil?
    @eh_text = @blocks[cur].eh
    case head(s)
    when "block" then lower_list(s[1..], cur)
    when "eh-state" then eh_state(s[1].to_i, cur)
    # an inlined callee with exception tables (scripts/pathb-ir-opt.rb): its copy K begins in the caller's state, which its
    # state 0 means, and which holds again after it
    when "eh-inline-begin"
      (@inline_outer ||= {})[s[1]] = @blocks[cur].eh
      cur
    when "eh-state-outer", "eh-inline-end" then eh_state(outer_of(s[1]), cur)
    when "eh-resume-outer"
      (@deferred ||= []) << [cur, s[1], s[2], s[3]]   # (eh-resume-outer K EXC [SEL]): resolved after the pads (build)
      new_block
    when "eh-resume"
      # _Unwind_Resume in a block of the default state: its call site passes the exception on, out of this function.
      nb = new_block
      @blocks[nb].eh = 0
      set_term(cur, ["br", nb])
      @blocks[nb].instrs << ["eval", ["call", "void", Ref.new("&", '"_Unwind_Resume"'), s[1]]]
      set_term(nb, ["unreachable"])
      new_block
    when "if"
      t = new_block
      e = new_block
      j = new_block
      set_term(cur, ["condbr", s[1], t, e])
      set_term(lower_list(clause(s, "then"), t), ["br", j])
      set_term(lower_list(clause(s, "else"), e), ["br", j])
      j
    when "loop"
      h = new_block
      cont = new_block
      done = new_block
      set_term(cur, ["br", h])
      @targets.push([done, cont])
      set_term(lower_list(clause(s, "body"), h), ["br", cont])
      set_term(lower_list(clause(s, "step"), cont), ["br", h])
      @targets.pop
      done
    when "switch" then lower_switch(s, cur)
    # A case or default marker ends the open block with a fallthrough edge; the marker's block is the new open block.
    when "case", "default"
      raise Unsupported, "#{head(s)} outside a switch" if @switches.empty?

      b = new_block
      set_term(cur, ["br", b])
      sw = @switches.last
      if head(s) == "case"
        sw[:cases] << [case_value(s[1]), b]
      else
        raise Fail, "two default labels in one switch" if sw[:default]

        sw[:default] = b
      end
      b
    when "break" then set_term(cur, ["br", break_target]) && new_block
    when "continue" then set_term(cur, ["br", continue_target]) && new_block
    when "return" then set_term(cur, ["ret", *s[1..]]) && new_block
    when "unreachable" then set_term(cur, ["unreachable"]) && new_block
    when "goto" then set_term(cur, ["br", label_block(s[1].raw)]) && new_block
    when "label"
      l = label_block(s[1].raw)
      (@defined_labels ||= {})[s[1].raw] = true
      set_term(cur, ["br", l])
      l
    when "loc"
      # A source location (NFCXX_IR_LOC=1): the statements after it are at that location. It is written into a block
      # just before the first instruction that needs it (below), so each block says its own location.
      @loc_now = s
      cur
    else
      s = eh_tids(s) if @in_pads
      blk = @blocks[cur]
      if @loc_now && (blk.loc.nil? || blk.loc.object_id != @loc_now.object_id)
        blk.instrs << @loc_now
        blk.loc = @loc_now
      end
      blk.instrs << s
      cur
    end
  end

  # The body's first statements form a block that no jump reaches (C skips them unless a marker follows). The
  # dispatch goes in `cur` once the body is lowered; its default target is the exit when there is no default marker.
  def lower_switch(s, cur)
    done = new_block
    sw = { cases: [], default: nil }
    @switches.push(sw)
    @targets.push([done, nil])
    last = lower_list(clause(s, "body"), new_block)
    set_term(last, ["br", done])
    @targets.pop
    @switches.pop
    set_term(cur, ["switch", s[1], sw[:cases], sw[:default] || done])
    done
  end

  def case_value(c)
    raise Unsupported, "case label #{sx(c)}" unless head(c) == "const" && c[2].is_a?(String) && int_literal?(c[2])

    c[2].to_i
  end

  def break_target
    raise Unsupported, "break outside a loop or switch" if @targets.empty?

    @targets.last[0]
  end

  def continue_target
    t = @targets.reverse.find { |x| x[1] }
    raise Unsupported, "continue outside a loop" unless t

    t[1]
  end
end

# ---- SSA construction -----------------------------------------------------------------------------------------------

# A 4-byte struct that is only copied whole or read and written as one word (mrb_value, a handle class) is that word: its
# slot is retyped to it and its copies become a load and a store, so the slot is promoted like a scalar. An inlined call
# otherwise passes such a value through memory several times over.
WORD_TYPES = %w[int unsigned_int long unsigned_long].freeze

def word_slot_use(x, cands, regs, ok)
  return ok.call(x) if x.is_a?(Ref) && x.sigil == "$"
  return ok.call(regs[x]) if x.is_a?(String) && regs.key?(x)
  return unless x.is_a?(Array)

  h = head(x)
  if h == "let" && (s = x[3]).is_a?(Array) && head(s) == "offset" && s[2].to_i.zero? && s[1].is_a?(Ref) && s[1].sigil == "$"
    return
  end

  x.each_with_index do |y, i|
    slot = y.is_a?(Ref) && y.sigil == "$" ? "$#{y.raw}" : (y.is_a?(String) ? regs[y] : nil)
    unless slot && cands.key?(slot)
      word_slot_use(y, cands, regs, ok)
      next
    end
    if (h == "load" || h == "store") && i == 2 && (WORD_TYPES.include?(x[1]) || head(x[1]) == "ptr")
      cands[slot] << x[1]
    elsif h == "copy" && (i == 2 || i == 3) && x[1].to_i == 4 && x[4] && x[4].to_i >= 4
      # (the type comes from the slot's loads and stores)
    elsif !((h == "life-start" || h == "life-end" || h == "decl" || h == "scope-end") && i == 1 && y.is_a?(Ref))
      cands.delete(slot)
    end
  end
end

def scalarize_word_structs(fn)
  cands = {}
  fn.slots.each do |s|
    cands["$#{s[1].raw}"] = [] if head(s[2]) == "struct" && s[3].to_i == 4 && s[4].to_i >= 4
  end
  return if cands.empty?

  regs = {}   # a register bound to offset 0 of a candidate => the slot
  find = lambda do |x|
    next unless x.is_a?(Array)
    if head(x) == "let" && x[1].is_a?(String) && head(x[3]) == "offset" && x[3][2].to_i.zero?
      r = x[3][1]
      regs[x[1]] = "$#{r.raw}" if r.is_a?(Ref) && r.sigil == "$" && cands.key?("$#{r.raw}")
    end
    x.each { |y| find.call(y) }
  end
  code = fn.body + (fn.pads || [])
  code.each { |st| find.call(st) }
  drop = ->(y) { key = y.is_a?(Ref) ? "$#{y.raw}" : y; cands.delete(key) }
  code.each { |st| word_slot_use(st, cands, regs, drop) }
  types = {}
  cands.each do |k, used|
    u = used.uniq
    types[k] = u.empty? ? "unsigned_int" : u[0] if u.size <= 1
  end
  return if types.empty?

  fresh = 1_000_000
  addr = lambda do |y|
    key = y.is_a?(Ref) && y.sigil == "$" ? "$#{y.raw}" : regs[y]
    key && types.key?(key) ? [Ref.new("$", key[1..]), types[key]] : [y, nil]
  end
  rewrite = lambda do |x|
    next [x] unless x.is_a?(Array)

    h = head(x)
    next [] if h == "let" && regs.key?(x[1]) && types.key?(regs[x[1]])

    if h == "copy"
      d, dt = addr.call(x[2])
      s, st = addr.call(x[3])
      t = dt || st
      if t
        r = "%#{fresh += 1}"
        next [["let", r, t, ["load", t, s]], ["store", t, d, r]]
      end
    end
    out = []
    x.each_with_index do |y, i|
      if y.is_a?(String) && regs.key?(y) && types.key?(regs[y])
        out << addr.call(y)[0]
      elsif y.is_a?(Array)
        r = rewrite.call(y)
        out.concat(r)
      else
        out << y
      end
    end
    [out]
  end
  fn.body = fn.body.flat_map { |st| rewrite.call(st) }
  fn.pads = fn.pads.flat_map { |st| rewrite.call(st) } if fn.pads
  fn.slots = fn.slots.map do |s|
    t = types["$#{s[1].raw}"]
    t ? [s[0], s[1], t, *s[3..]] : s
  end
end

# Scalar slots that are used only as the address of a load or store of their own type. Returns "$name" => type.
# The second result is true when the code calls a function that returns twice (_setjmp: a try block of the C++ EH lowering): the
# slots in the first result are then only candidates (Converter#drop_live_across_setjmp keeps the ones live after the call).
def promotable_slots(fn)
  types = {}
  has_agg = false
  fn.slots.each do |s|
    t = s[2]
    types[s[1].raw] = t
    has_agg = true unless scalar_type?(t)
  end
  bad = {}
  @field_accesses = has_agg ? Hash.new { |h, k| h[k] = [] } : nil
  # the landing pads' code too (fn.pads): a slot whose address a pad takes stays in memory
  twice = false
  fn.body.each { |s| twice = true if scan_slot_uses(s, types, bad) }
  fn.pads&.each { |s| twice = true if scan_slot_uses(s, types, bad) }
  promoted = {}
  types.each { |k, t| promoted["$#{k}"] = t if !bad[k] && scalar_type?(t) }
  index = {}   # "$name" of a slot promoted leaf by leaf => its pseudo-slots
  # A slot never used bare but only through constant field paths is promoted leaf by leaf (see
  # docs/notes/pathb-ssa-sroa.md): each leaf is a scalar pseudo-slot "slotvar#NAME#PATH".
  @field_accesses&.each do |key, paths|
    next if bad[key[1..]] || promoted.key?(key)
    # Every access must be a whole access of one maximal path: a path that is also read or written
    # whole, or in part, cannot be split into independent scalars.
    leaves = paths.to_h { |path, _kind, t| [path, t] }
    next if leaves.empty?
    next if leaves.keys.any? { |path| leaves.keys.any? { |other| other.size > path.size && other[0, path.size] == path } }
    # All of the slot's leaves or none: a promoted leaf beside memory the slot still has could
    # read a stale value.
    next unless leaves.values.all? { |t| t && scalar_type?(t) }
    index[key] = leaves.map { |path, _t| "slotvar##{key[1..]}##{path.join('.')}" }
    leaves.each { |path, t| promoted["slotvar##{key[1..]}##{path.join('.')}"] = t }
  end
  [promoted, twice, index]
end

# The IR type at PATH (constant field indices) in the slot type T, or nil.
def slot_type_at(t, path)
  path.each do |idx|
    return nil unless t.is_a?(Array)
    case head(t)
    when "struct", "union" then t = t[idx + 2]
    when "array" then t = t[2]
    else return nil
    end
  end
  t
end

# A slot's constant field path in X: the slot's key, the field indices, and the type there. An access
# through a non-constant index, a loaded pointer or any other wrapper gives nil.
def slot_path(x, types, base = nil)
  return nil unless x.is_a?(Array)
  case head(x)
  when "load"
    p = slot_path(x[2], types, base)
    p && [p[0], p[1], p[2], :load]
  when "store"
    p = slot_path(x[2], types, base)
    p && [p[0], p[1], p[2], :store]
  when "field"
    p = slot_path(x[1], types, base)
    return nil unless p && p[2].is_a?(Array)
    t = head(p[2]) == "struct" || head(p[2]) == "union" ? p[2][x[2].to_i + 2] : (head(p[2]) == "array" ? p[2][2] : nil)
    p && [p[0], p[1] + [x[2].to_i], t, nil]
  when "offset"
    p = slot_path(x[1], types, base)
    return nil unless p && p[2].is_a?(Array) && x[2].is_a?(Integer)
    # an offset into a struct: the first field at that offset
    fields = head(p[2]) == "struct" ? p[2][3..] : []
    idx = fields.index { |f| f.is_a?(Integer) && f == x[2] }
    return nil if idx.nil?
    [p[0], p[1] + [idx], fields[idx + 1], nil]
  else
    k = slot_key(x)
    k && [k, [], types[k], nil]
  end
end

# Marks slots used any other way; returns true when the code calls a function that returns twice.
# A load or store of a slot has the slot's type up to a top-level const (a const pointer slot is read as its pointer).
def same_slot_type?(a, b)
  a = a[1] while head(a) == "const"
  b = b[1] while head(b) == "const"
  a == b
end

# types and bad are by the slot's quoted name.
def scan_slot_uses(x, types, bad)
  if x.is_a?(Ref)
    return x.sigil == "&" && SETJMP_NAMES.key?(x.raw)
  end
  return false unless x.is_a?(Array)

  h = head(x)
  access = h == "load" || h == "store"
  twice = false
  i = 0
  n = x.size
  while i < n   # (a loop, not each_with_index: this runs over every node of every function)
    y = x[i]
    if y.is_a?(Array)
      twice = true if scan_slot_uses(y, types, bad)   # (every use must be scanned, whatever was found before)
    elsif y.is_a?(Ref)
      if y.sigil == "$"
        t = types[y.raw]
        ok = access && i == 2 && t && same_slot_type?(x[1], t)
        # The scope facts (NFCXX_IR_SCOPES=1) name a slot without taking its address: they do not stop its promotion.
        ok ||= (h == "decl" || h == "scope-end" || h == "life-start" || h == "life-end") && i == 1
        bad[y.raw] = true unless ok
      elsif y.sigil == "&" && SETJMP_NAMES.key?(y.raw)
        twice = true
      end
    end
    i += 1
  end
  # A constant field path of a slot (a load or store of it) is recorded for field promotion; any
  # other use of the slot is marked bad above, and nothing is recorded for a slot that is bad already.
  if @field_accesses && access && (base = slot_base(x[2])) && !bad[base.raw] && !scalar_type?(types[base.raw] || "void") &&
     (sp = slot_path(x, { "$#{base.raw}" => types[base.raw] }))
    @field_accesses[sp[0]] << [sp[1], sp[3], sp[2]]
  end
  twice
end

# The slot that the address x is a field path of (see slot_path), or nil.
def slot_base(x)
  x = x[1] while x.is_a?(Array) && (x[0] == "field" || x[0] == "offset")
  x.is_a?(Ref) && x.sigil == "$" ? x : nil
end

def pure_rv?(rv) = rv.is_a?(String) || (rv.is_a?(Array) && PURE_OP.key?(head(rv)))

# Whether the operands are all one value as printed (`ops.map { |v| sx(v) }.uniq.size == 1`), without printing them when
# they are equal or all registers.
def one_operand?(ops)
  first = ops[0]
  i = 1
  while i < ops.size
    v = ops[i]
    i += 1
    next if v.eql?(first)
    # Printed differently for sure: two strings that differ, or a string and a form (a string that does not start with a
    # parenthesis does not print as a form).
    return false if v.is_a?(String) && first.is_a?(String)
    return false if v.is_a?(String) && first.is_a?(Array) && !v.start_with?("(")
    return false if first.is_a?(String) && v.is_a?(Array) && !first.start_with?("(")

    return ops.map { |x| sx(x) }.uniq.size == 1
  end
  true
end

def zero_of(t) = head(t) == "ptr" ? ["null", t] : ["const", t, "0"]

class Converter
  attr_reader :out, :rpo, :promoted
  SETJMP_PROMOTE_BUDGET = 1_000_000

  def initialize(fn)
    @fn = fn
    @pad_loads = 0
    @void = fn.ret[1] == "void"
    scalarize_word_structs(fn) if $word_structs
    @promoted, twice, @leaf_index = promotable_slots(fn)
    cfg = Cfg.new.build(fn.body, @void, fn.pads || [], fn.spec_pads || {}, fn_spec_tail(fn))
    @cfg = cfg.blocks
    @succ = @cfg.map { |b| succs(b.term) }
    # The landing pads: the unwinder enters them from the calls of the blocks whose state names them. There is no edge from
    # a call to its pad, so for the analysis each pad is a successor of the entry (it is dominated by it, and no value of the
    # body reaches it), and a promoted slot that is live into a pad stays in memory, as across a setjmp.
    @pad_of = cfg.pad_block
    @cfg.each do |b|
      raise Unsupported, "no landing pad #{b.eh}" if b.eh.is_a?(Integer) && b.eh > 0 && !@pad_of.key?(b.eh.to_s)
    end
    unless @pad_of.empty?
      store_registers_into_pads
      drop_live_into_pads
    end
    if twice
      # A huge function that calls _setjmp (mruby's mrb_vm_exec: thousands of blocks, over a thousand candidate slots) keeps all its slots in
      # memory, as every function with a setjmp did: promoting them made its SSA text 2.3 times larger and the SSA stage take more than
      # pathb-cc's 300 s. The liveness analysis and the phis of the promoted slots cost blocks times slots.
      if @cfg.size * @promoted.size > SETJMP_PROMOTE_BUDGET
        @promoted = {}
      else
        drop_live_across_setjmp
      end
    end
    @copied = {}  # registers whose let the jump threading copied: assigned more than once, as by a set
    # Not for scripts/pathb-veryl-emit.rb (PATHB_SSA_NO_THREADING=1): it makes a multiplexer of an `a && b`, which costs no cycle, and
    # a state of each block that the threading leaves.
    thread_jumps unless twice || ENV["PATHB_SSA_NO_THREADING"] == "1"
    # The variables (registers assigned with set, then the promoted slots) are numbered, and the tables of the renaming are
    # arrays by that number or by the block's.
    @var_types = []
    @reg_val = {}    # a register => its variable's number, or the operand it stands for (one bound to a promoted load)
    @slot_var = {}   # a promoted slot's quoted name => its variable's number
    @leaf_var = {}   # a leaf of a split aggregate ("slotvar#NAME#PATH") => its variable's number
    @fresh = 0
  end

  def run
    reachable_order
    dominators
    place_phis(collect_vars)
    @stacks = @var_types.map { |t| [zero_of(t)] }
    rename(0)
    simplify
    direct_dispatch
    verify
    self
  end

  def render
    lines = ["(ssa-function #{sx(@fn.name)}", "  #{sx(@fn.ret)}", "  #{sx(@fn.params)}"]
    (@fn.attrs || []).each { |a| lines << "  #{sx(a)}" }
    @fn.slots.each { |s| lines << "  #{sx(s)}" unless @promoted.key?("$#{s[1].raw}") }
    lines << "  (ssa-promoted #{@promoted.keys.map { |k| k[1..] }.join(' ')})"
    @rpo.sort.each do |b|
      blk = @out[b]
      lines << "  (bb #{b}"
      blk[:phis].each { |ph| lines << "    (phi #{ph.name} #{sx(ph.type)} #{ph.inc.keys.sort.map { |p| sx([p, ph.inc[p]]) }.join(' ')})" }
      eh = @cfg[b].eh
      if eh == :term
        lines << "    (eh-unwind 0)"
      elsif eh.is_a?(Integer) && eh > 0
        lines << "    (eh-unwind #{@pad_of.fetch(eh.to_s) { raise Unsupported, "no landing pad #{eh}" }})"
      end
      blk[:instrs].each { |i| lines << "    #{sx(i)}" }
      lines << "    #{term_text(blk[:term])})"
    end
    lines << ")"
    lines.join("\n")
  end

  # The same function as a form, for scripts/pathb-ssa-build (which would otherwise read render's text back): the
  # tokens of render's text, before the reader's own work (integers are still integers, literals not normalised; the
  # driver's reform does that). Keep the two in step: pathb-ssa-build with PATHB_SSA_REFORM_CHECK=1 compares them.
  def render_form
    form = ["ssa-function", @fn.name, @fn.ret, @fn.params]
    (@fn.attrs || []).each { |a| form << a }
    @fn.slots.each { |s| form << s unless @promoted.key?("$#{s[1].raw}") }
    form << ["ssa-promoted"] + @promoted.keys.map { |k| Str.new(k[1..]) }
    @rpo.sort.each do |b|
      blk = @out[b]
      bb = ["bb", b]
      blk[:phis].each { |ph| bb << ["phi", ph.name, ph.type] + ph.inc.keys.sort.map { |p| [p, ph.inc[p]] } }
      eh = @cfg[b].eh
      if eh == :term
        bb << ["eh-unwind", 0]
      elsif eh.is_a?(Integer) && eh > 0
        bb << ["eh-unwind", @pad_of.fetch(eh.to_s) { raise Unsupported, "no landing pad #{eh}" }]
      end
      blk[:instrs].each { |i| bb << i }
      t = blk[:term]
      bb << (t[0] == "switch" ? ["switch", t[1]] + t[2].map { |v, c| ["case", v, c] } + [["default", t[3]]] : t)
      form << bb
    end
    form
  end

  # The same function as the e-graph's parts, the header forms and the blocks (PathbEgraph.parse_fn of render_form, with no form
  # made or read): each block's phis with their arguments in the order of the predecessors, and its unwind line, which has the
  # number of a block as text, as the reader gives it.
  def parts
    header = [@fn.ret, @fn.params]
    (@fn.attrs || []).each { |a| header << a }
    @fn.slots.each { |s| header << s unless @promoted.key?("$#{s[1].raw}") }
    header << ["ssa-promoted"] + @promoted.keys.map { |k| Str.new(k[1..]) }
    blocks = {}
    @rpo.sort.each do |b|
      blk = @out[b]
      # (verify: each phi has an argument for each predecessor and no other)
      order = blk[:phis].empty? || @preds[b].size < 2 ? nil : @preds[b].sort
      if order
        blk[:phis].each do |ph|
          inc = {}
          order.each { |p| inc[p] = ph.inc[p] }
          ph.inc = inc
        end
      end
      eh = @cfg[b].eh
      if eh == :term
        blk[:instrs].unshift(["eh-unwind", "0"])
      elsif eh.is_a?(Integer) && eh > 0
        blk[:instrs].unshift(["eh-unwind", @pad_of.fetch(eh.to_s) { raise Unsupported, "no landing pad #{eh}" }.to_s])
      end
      blocks[b] = blk
    end
    [header, blocks]
  end

  private

  # A function that calls _setjmp (every try block of the C++ EH lowering) used to keep all its slots in memory, because the code
  # after the call runs again when a throw lands there, and a promoted slot would hold the value of the first return. Only a slot
  # that is live after a call (read, on some path from it, before it is written) can show that: the handler's path starts at the
  # call, so a slot that every path writes before it reads has nothing to restore. The others are promoted as in any function.
  # A promoted slot live into a landing pad would need the value it had at the call that threw: it stays in memory.
  def drop_live_into_pads
    return if @promoted.empty?

    @cand = candidates
    live_in = slot_liveness
    @pad_of.each_value { |p| live_in[p].each_key { |k| @promoted.delete(k) } }
  end

  # The same for the registers. The front end's own handlers read slots, but an inlined callee's handler goes on into the caller's code
  # after the call, and in `f(1) + g(n)` (g has the try block) that code reads the register of f(1). Such a register gets a slot,
  # stored where the register is set: one that is set more than once is read from it everywhere, one with a single let in the blocks
  # that a pad reaches.
  def store_registers_into_pads
    reached = Array.new(@cfg.size, false)
    work = @pad_of.values
    until work.empty?
      b = work.pop
      next if reached[b]

      reached[b] = true
      work.concat(@succ[b])
    end
    types = {}
    set = {}
    @cfg.each do |blk|
      blk.instrs.each do |i|
        if i[0] == "let"
          set[i[1]] = true if types.key?(i[1])
          types[i[1]] = i[2]
        elsif i[0] == "set"
          set[i[1]] = true
        end
      end
    end
    uses = {}    # a register => the blocks that read it before they set it
    defs = {}    # a register that the blocks a pad reaches read so => the blocks that set it
    @cfg.each_with_index do |blk, b|
      next unless reached[b]

      own = {}
      blk.instrs.each do |i|
        exposed_registers(i, instr_reads(i), own, types, uses, b)
        own[i[1]] = true if i[0] == "let" || i[0] == "set"
      end
      exposed_registers(blk.term, 1, own, types, uses, b) if blk.term.is_a?(Array)
    end
    return if uses.empty?

    preds = Array.new(@cfg.size) { [] }
    @cfg.each_with_index do |blk, b|
      @succ[b].each { |s| preds[s] << b }
      blk.instrs.each { |i| (defs[i[1]] ||= {})[b] = true if (i[0] == "let" || i[0] == "set") && uses.key?(i[1]) }
    end
    pads = {}
    @pad_of.each_value { |b| pads[b] = true }
    slots = {}
    uses.each do |r, blocks|
      next unless live_into_pad?(blocks, defs[r], preds, pads)

      slots[r] = Ref.new("$", "\"eh.reg.#{r[1..]}\"")
      @fn.slots << ["slot", slots[r], types[r]]
    end
    read_from_slots(slots, set, types, reached) unless slots.empty?
  end

  # The index of the first element of a statement that it reads.
  def instr_reads(i) = i[0] == "let" ? 3 : i[0] == "set" ? 2 : 1

  def exposed_registers(x, k, own, types, uses, b)
    n = x.size
    while k < n
      y = x[k]
      if y.is_a?(String)
        if y.getbyte(0) == 37 && !own.key?(y) && types.key?(y)   # %
          at = (uses[y] ||= [])
          at << b unless at.last == b
        end
      elsif y.is_a?(Array)
        exposed_registers(y, 0, own, types, uses, b)
      end
      k += 1
    end
  end

  # Whether a register that the blocks read before they set it is live at the start of a pad.
  def live_into_pad?(blocks, defs, preds, pads)
    seen = {}
    work = blocks.dup
    until work.empty?
      b = work.pop
      next if seen[b]
      return true if pads[b]

      seen[b] = true
      preds[b].each { |p| work << p unless defs.key?(p) }
    end
    false
  end

  def read_from_slots(slots, set, types, reached)
    @cfg.each_with_index do |blk, b|
      out = []
      own = {}   # the registers with a single let that this block has set: read as they are
      blk.instrs.each do |i|
        i = load_registers(i, instr_reads(i), slots, set, types, reached[b], own, out)
        slot = i[0] == "let" || i[0] == "set" ? slots[i[1]] : nil
        if slot.nil?
          out << i
        elsif i[0] == "set"
          out << ["store", types[i[1]], slot, i[2]]
        elsif set[i[1]]
          r = "%p#{@pad_loads += 1}"
          i = i.dup
          i[1] = r
          out << i << ["store", i[2], slot, r]
        else
          own[i[1]] = true
          out << i << ["store", i[2], slot, i[1]]
        end
      end
      blk.term = load_registers(blk.term, 1, slots, set, types, reached[b], own, out) if blk.term.is_a?(Array)
      blk.instrs = out
    end
  end

  # x with a load, put in out before it, for each register that is read from its slot here.
  def load_registers(x, k, slots, set, types, reached, own, out)
    y = nil
    n = x.size
    while k < n
      e = x[k]
      m = e
      if e.is_a?(String)
        if e.getbyte(0) == 37 && slots.key?(e) && (set[e] || reached && !own[e])   # %
          m = "%p#{@pad_loads += 1}"
          out << ["let", m, types[e], ["load", types[e], slots[e]]]
        end
      elsif e.is_a?(Array)
        m = load_registers(e, 0, slots, set, types, reached, own, out)
      end
      unless m.equal?(e)
        y ||= x.dup
        y[k] = m
      end
      k += 1
    end
    y || x
  end

  # The promotion candidates by their quoted names: a use of a slot is looked up with no string made.
  def candidates
    out = {}
    @promoted.each_key { |k| out[k[1..]] = k if k.start_with?("$") }
    out
  end

  def candidate(a) = a.is_a?(Ref) && a.sigil == "$" ? @cand[a.raw] : nil

  # The promotion candidates live at the start of each block. A block's statements are summarised once, as the slots
  # they read before writing (gen) and those they write whole (kill): live in = gen + (live out - kill), what stepping
  # through the statements (step_liveness) gives, without walking them again in every round.
  def slot_liveness
    summary = Array.new(@cfg.size) do |b|
      gen = {}
      kill = {}
      @cfg[b].instrs.reverse_each do |i|
        if head(i) == "store" && (k = candidate(i[2]))
          gen.delete(k)
          kill[k] = true
          loaded_slots(i[3], gen)
        else
          loaded_slots(i, gen)
        end
      end
      [gen, kill]
    end
    live_in = Array.new(@cfg.size) { {} }
    changed = true
    while changed
      changed = false
      (@cfg.size - 1).downto(0) do |b|
        live = live_out_of(b, live_in)
        gen, kill = summary[b]
        kill.each_key { |k| live.delete(k) }
        live.merge!(gen)
        next if live.size == live_in[b].size

        live_in[b] = live
        changed = true
      end
    end
    live_in
  end

  def drop_live_across_setjmp
    return if @promoted.empty?

    @cand = candidates
    live_in = slot_liveness
    unsafe = {}
    @cfg.each_index do |b|
      live = live_out_of(b, live_in)
      @cfg[b].instrs.reverse_each do |i|
        unsafe.merge!(live) if calls_setjmp?(i)
        step_liveness(i, live)
      end
    end
    unsafe.each_key { |k| @promoted.delete(k) }
  end

  # The promotion candidates live at the end of block b: those live at the start of a successor, and those its terminator reads.
  def live_out_of(b, live_in)
    live = {}
    @succ[b].each { |s| live.merge!(live_in[s]) }
    loaded_slots(@cfg[b].term, live)
    live
  end

  # The liveness before statement i, from the one after it: a whole-slot store ends the slot's life, a load of it starts it.
  def step_liveness(i, live)
    if head(i) == "store" && (k = candidate(i[2]))
      live.delete(k)
      loaded_slots(i[3], live)
    else
      loaded_slots(i, live)
    end
  end

  def loaded_slots(x, live)
    return unless x.is_a?(Array)

    if head(x) == "load" && x.size == 3 && (k = candidate(x[2]))
      live[k] = true
    else
      x.each { |y| loaded_slots(y, live) if y.is_a?(Array) }
    end
  end

  def calls_setjmp?(x)
    return x.sigil == "&" && SETJMP_NAMES.key?(x.raw) if x.is_a?(Ref)

    x.is_a?(Array) && x.any? { |y| calls_setjmp?(y) }
  end

  # Jump threading, before the variables are renamed. `a && b` and an expression macro that says whether it set its result
  # (Lua's luaV_tonumber_) come as a variable set to a constant in each arm and tested after the arms join. An arm that jumps to
  # a block where what it set decides the test jumps to the decided target instead, with a copy of the few statements it
  # passes: the converter gives what is then assigned twice its phis, as for any variable.
  # A block that a back edge reaches is never passed, so each loop keeps its one entry and its shape.
  THREAD_HOPS = 8
  THREAD_COPIES = 4   # statements copied that are not constants

  def thread_jumps
    reachable_order
    header = {}
    @tpreds = Hash.new { |h, k| h[k] = [] }
    @rpo.each do |b|
      @succ[b].each do |s|
        header[s] = true if @rpo_idx[s] <= @rpo_idx[b]
        @tpreds[s] << b
      end
    end
    @rpo.each { |b| thread_from(b, header) if @cfg[b].term[0] == "br" }
  end

  def thread_from(b, header)
    known = {}     # variable => the constant it holds on this path, or nil
    copies = []
    cost = 0
    at = @cfg[b].term[1]
    target = nil   # the block of the last decided test, and the copies made up to it
    taken = 0
    hops = 0
    while hops < THREAD_HOPS
      hops += 1
      blk = @cfg[at]
      break if header[at] || blk.eh != @cfg[b].eh

      ok = blk.instrs.all? do |i|
        r = thread_def(i)
        if r.nil?
          head(i) == "loc"
        else
          v = thread_value(i, known, b)
          known[r] = v
          copies << i
          cost += 1 unless v
          cost <= THREAD_COPIES
        end
      end
      break unless ok

      t = blk.term
      if t[0] == "br"
        at = t[1]
      elsif t[0] == "condbr" && (v = thread_operand(t[1], known, b))
        at = int_lit(v[2]).zero? ? t[3] : t[2]
        target = at
        taken = copies.size
      else
        break
      end
    end
    return unless target

    copies[0, taken].each do |i|
      @copied[i[1]] = true if head(i) == "let"
      @cfg[b].instrs << i
    end
    @tpreds[@cfg[b].term[1]].delete(b)
    @tpreds[target] << b
    @cfg[b].term = ["br", target]
    @succ[b] = [target]
  end

  # The variable that statement i assigns with a value that can be computed again: a register, or a promoted slot. Else nil.
  def thread_def(i)
    case head(i)
    when "let"
      return nil unless pure_rv?(i[3]) && scalar_type?(i[2])
      return nil if head(i[3]) == "load" && !(i[3].size == 3 && (k = slot_key(i[3][2])) && @promoted.key?(k))

      i[1]
    when "set" then i[1]
    when "store"
      k = slot_key(i[2])
      k && @promoted.key?(k) ? k : nil
    end
  end

  # The integer constant that statement i assigns, given the constants known on the path that begins at the end of block b.
  def thread_value(i, known, b)
    t = head(i) == "let" || head(i) == "store" ? (head(i) == "let" ? i[2] : i[1]) : nil
    x = head(i) == "set" ? i[2] : i[3]
    case head(x)
    when "eq", "ne"
      l = thread_operand(x[2], known, b)
      r = l && thread_operand(x[3], known, b)
      return nil unless r && thread_int?(x[1])

      same = canon(int_lit(l[2]), strip_const(x[1])) == canon(int_lit(r[2]), strip_const(x[1]))
      ["const", "bool", (head(x) == "eq") == same ? "1" : "0"]
    when "iconv"
      v = thread_operand(x[2], known, b)
      v && thread_int?(t) ? ["const", t, canon(int_lit(v[2]), strip_const(t)).to_s] : nil
    else thread_operand(x, known, b)
    end
  end

  def thread_int?(t) = (t = strip_const(t)).is_a?(String) && INT_TYPES.key?(t)

  # The integer constant that the operand x holds on the path, or nil.
  def thread_operand(x, known, b)
    if head(x) == "const"
      return thread_int?(x[1]) && int_literal?(x[2].to_s) ? x : nil
    end
    x = slot_key(x[2]) if head(x) == "load" && x.size == 3
    return nil unless x.is_a?(String)
    return known[x] if known.key?(x)

    thread_reaching(x, b)
  end

  # The constant that x has at the end of block b, looked for in b and up its chain of single predecessors.
  def thread_reaching(x, b)
    4.times do
      @cfg[b].instrs.reverse_each do |i|
        k = head(i) == "let" || head(i) == "set" ? i[1] : (head(i) == "store" ? slot_key(i[2]) : nil)
        if head(i) == "life-start"
          return nil if fresh_vars(i).include?(x)
        end
        next unless k == x

        c = head(i) == "set" ? i[2] : i[3]
        return head(c) == "const" ? thread_operand(c, {}, b) : nil
      end
      ps = @tpreds[b]
      return nil unless ps.size == 1 && ps[0] != b

      b = ps[0]
    end
    nil
  end

  def reachable_order
    seen = Array.new(@cfg.size, false)
    post = []
    stack = [0]   # a block, or -1 - b once b's successors are done
    until stack.empty?
      b = stack.pop
      if b < 0
        post << -1 - b
        next
      end
      next if seen[b]

      seen[b] = true
      stack << -1 - b
      @succ[b].reverse_each { |s| stack << s unless seen[s] }
    end
    @rpo = post.reverse
    @rpo_idx = Array.new(@cfg.size, -1)
    @rpo.each_with_index { |b, i| @rpo_idx[b] = i }
  end

  # Cooper, Harvey and Kennedy's iterative dominators, dominance frontiers and the dominator tree: arrays by block.
  def dominators
    n = @cfg.size
    @preds = Array.new(n) { [] }
    @rpo.each { |b| @succ[b].each { |s| @preds[s] << b unless @preds[s].last == b } }
    @idom = Array.new(n, -1)
    @idom[0] = 0
    changed = true
    while changed
      changed = false
      @rpo.each do |b|
        next if b == 0

        new_idom = -1
        @preds[b].each do |p|
          next if @idom[p] < 0

          new_idom = new_idom < 0 ? p : intersect(p, new_idom)
        end
        next if @idom[b] == new_idom

        @idom[b] = new_idom
        changed = true
      end
    end
    @df = Array.new(n)
    @rpo.each do |b|
      next if @preds[b].size < 2

      @preds[b].each do |p|
        runner = p
        while runner != @idom[b]
          df = (@df[runner] ||= [])
          df << b unless df.last == b   # (b's own turn: what is in the list already is last)
          runner = @idom[runner]
        end
      end
    end
    @children = Array.new(n)
    @rpo.each { |b| (@children[@idom[b]] ||= []) << b unless b == 0 }
  end

  def intersect(a, b)
    while a != b
      a = @idom[a] while @rpo_idx[a] > @rpo_idx[b]
      b = @idom[b] while @rpo_idx[b] > @rpo_idx[a]
    end
    a
  end

  # Numbers the variables. The blocks that assign each (by its number), or nil for one that only its start gives a value.
  def collect_vars
    reg_sites = {}
    slot_sites = {}
    fresh_sites = {}   # a leaf of a split aggregate => the blocks where its slot starts anew
    @promoted.each_key { |k| slot_sites[k[1..]] = [] if k.start_with?("$") }
    @rpo.each do |b|
      @cfg[b].instrs.each do |i|
        h = i[0]
        if h == "set"
          (reg_sites[i[1]] ||= []) << b
        elsif h == "store"
          a = i[2]
          slot_sites[a.raw]&.push(b) if a.is_a?(Ref) && a.sigil == "$"
        elsif h == "life-start"
          a = i[1]
          if a.is_a?(Ref) && a.sigil == "$"
            if (ss = slot_sites[a.raw])
              ss << b
            elsif !@leaf_index.empty?
              fresh_vars(i).each { |k| (fresh_sites[k] ||= []) << b }
            end
          end
        end
      end
    end
    @copied.each_key { |r| reg_sites[r] ||= [] }
    undominated_lets.each { |r| reg_sites[r] ||= [] }
    sites = []
    unless reg_sites.empty?
      @rpo.each do |b|
        @cfg[b].instrs.each do |i|
          next unless i[0] == "let" && (at = reg_sites[i[1]])

          at << b
          v = @reg_val[i[1]]
          if v.nil?
            v = @reg_val[i[1]] = @var_types.size
            sites << at
          end
          @var_types[v] = i[2]
        end
      end
      # (a copied let that no block reached has any more is no variable: every path to it was threaded past it)
      reg_sites.each { |r, at| raise Unsupported, "register #{r} is assigned but never declared" unless at.empty? || @reg_val.key?(r) }
    end
    @promoted.each do |k, t|
      if k.start_with?("$")
        @slot_var[k[1..]] = @var_types.size
        sites << slot_sites[k[1..]]
      else
        @leaf_var[k] = @var_types.size
        sites << fresh_sites[k]
      end
      @var_types << t
    end
    sites
  end

  # The variables that (life-start $"x") gives a new, indeterminate value: x, or the leaves of a split aggregate. The front end
  # writes it at the declaration of a scalar with no initializer (be/nfcxx_ir.c ir_decl_fresh), the inliner where it enters a
  # copied frame: what the variable held before, in an earlier round of a loop around it, is not read after it.
  def fresh_vars(i)
    k = slot_key(i[1])
    return [] unless k
    @promoted.key?(k) ? [k] : (@leaf_index[k] || []).select { |v| @promoted.key?(v) }
  end

  # @phis: the phis of each block (nil: none), in the order of their variables.
  def place_phis(sites)
    n = @cfg.size
    @phis = Array.new(n)
    placed = Array.new(n, -1)    # the last variable that got a phi in the block, and the last one it assigns
    assigns = Array.new(n, -1)
    sites.each_with_index do |defs, v|
      assigns[0] = v
      work = [0]
      defs&.each do |b|
        next if assigns[b] == v

        assigns[b] = v
        work << b
      end
      until work.empty?
        @df[work.pop]&.each do |y|
          next if placed[y] == v

          placed[y] = v
          (@phis[y] ||= []) << Phi.new(v, nil, @var_types[v], {})
          work << y unless assigns[y] == v
        end
      end
    end
  end

  def fresh = "%s#{@fresh += 1}"

  def push(v, val, pushed)
    @stacks[v].push(val)
    pushed << v
  end

  # Operands: a register that is a variable is replaced by its current value; a load result by what it loaded. A form in
  # which nothing is replaced is x itself, not a copy.
  def rw(x)
    if x.is_a?(Array)
      return x if @reg_val.empty?

      y = nil
      k = 0
      n = x.size
      while k < n
        e = x[k]
        if e.is_a?(String)
          m = e.getbyte(0) == 37 ? rw_reg(e) : e   # %
        elsif e.is_a?(Array)
          m = rw(e)
        else
          m = e
        end
        unless m.equal?(e)
          y ||= x.dup
          y[k] = m
        end
        k += 1
      end
      y || x
    elsif x.is_a?(String) && x.getbyte(0) == 37
      rw_reg(x)
    else
      x
    end
  end

  def rw_reg(r)
    v = @reg_val[r]
    return r if v.nil?

    v.is_a?(Integer) ? @stacks[v].last : v
  end

  # The registers that a statement reads where their one let does not dominate it. mrbbc's lowering has them, behind a flag that says
  # whether the path defined the register (a Float's box, made only where the value was unboxed): each is a variable, as an assigned
  # register is, whose value on the other paths is zero.
  def undominated_lets
    n = @cfg.size
    enter = Array.new(n, -1)
    leave = Array.new(n, -1)
    count = 0
    work = [[0, 0]]
    enter[0] = 0
    until work.empty?
      b, k = work.last
      kids = @children[b]
      if kids && k < kids.size
        work.last[1] = k + 1
        enter[kids[k]] = (count += 1)
        work << [kids[k], 0]
      else
        leave[b] = count + 1
        work.pop
      end
    end
    @ul_enter = enter
    @ul_leave = leave
    @ul_block = {}
    @ul_index = {}
    @ul_twice = {}
    @rpo.each do |b|
      @cfg[b].instrs.each_with_index do |i, k|
        next unless i[0] == "let"

        @ul_twice[i[1]] = true if @ul_block.key?(i[1])
        @ul_block[i[1]] = b
        @ul_index[i[1]] = k
      end
    end
    @ul_found = {}
    @rpo.each do |b|
      @cfg[b].instrs.each_with_index { |i, k| undominated_uses(i, i[0] == "let" ? 3 : i[0] == "set" ? 2 : 1, b, k) }
      t = @cfg[b].term
      undominated_uses(t, 1, b, @cfg[b].instrs.size) if t.is_a?(Array)
    end
    found = @ul_found.keys
    @ul_enter = @ul_leave = @ul_block = @ul_index = @ul_twice = @ul_found = nil
    found
  end

  # The registers in x's elements from the k-th on are read in block b, at index at.
  def undominated_uses(x, k, b, at)
    n = x.size
    while k < n
      y = x[k]
      if y.is_a?(String)
        if y.getbyte(0) == 37 && (db = @ul_block[y]) && !@ul_twice[y] && !@ul_found[y]   # %
          ok = db == b ? @ul_index[y] < at : @ul_enter[db] <= @ul_enter[b] && @ul_enter[b] < @ul_leave[db]
          @ul_found[y] = true unless ok
        end
      elsif y.is_a?(Array)
        undominated_uses(y, 0, b, at)
      end
      k += 1
    end
  end

  # The variable that the access x (a load or a store) reads or writes whole, or nil.
  def accessed_var(x)
    a = x[2]
    if a.is_a?(Ref) && a.sigil == "$"
      v = @slot_var[a.raw]
      return v if v
    end
    return nil if @leaf_var.empty?

    # a leaf of a split aggregate
    @slot_types ||= @fn.slots.to_h { |s| ["$#{s[1].raw}", s[2]] }
    sp = slot_path(x, @slot_types)
    sp && @leaf_var["slotvar##{sp[0][1..]}##{sp[1].join('.')}"]
  end

  # The renaming walk over the dominator tree from b: a block's statements are renamed before its children, in order, and
  # the names it pushed are popped after them. An explicit stack of blocks (each with the variables it pushed and its next child
  # in arrays by block) rather than a recursion, since the tree of a long straight-line function is hundreds of blocks deep, past
  # the interpreter's call limit. @enter and @leave number the blocks: a dominates b when b's number is in a's range.
  def rename(root)
    n = @cfg.size
    @out = {}
    @enter = Array.new(n, -1)
    @leave = Array.new(n, -1)
    pushes = Array.new(n)
    next_child = Array.new(n, 0)
    entered = 0
    work = [root]
    until work.empty?
      b = work.last
      pushed = pushes[b]
      if pushed.nil?
        pushed = pushes[b] = []
        @enter[b] = entered
        entered += 1
        phis = @phis[b] || []
        phis.each do |ph|
          ph.name = fresh
          push(ph.var, ph.name, pushed)
        end
        instrs = []
        @cfg[b].instrs.each { |i| visit(i, instrs, pushed) }
        @out[b] = { phis: phis, instrs: instrs, term: terminator(@cfg[b].term) }
        @succ[b].each { |s| @phis[s]&.each { |ph| ph.inc[b] = @stacks[ph.var].last } }
      end
      kids = @children[b]
      k = next_child[b]
      if kids && k < kids.size
        next_child[b] = k + 1
        work << kids[k]
      else
        pushed.each { |v| @stacks[v].pop }
        @leave[b] = entered
        work.pop
      end
    end
  end

  def visit(i, out, pushed)
    case i[0]
    when "let"
      reg, t, rv = i[1], i[2], i[3]
      src = rv.is_a?(Array) && rv[0] == "load" ? accessed_var(rv) : nil
      v = @reg_val[reg]
      if v.is_a?(Integer)
        if src
          push(v, @stacks[src].last, pushed)
        else
          name = fresh
          out << ["let", name, t, rw(rv)]
          push(v, name, pushed)
        end
      elsif src
        @reg_val[reg] = @stacks[src].last
      else
        nrv = rw(rv)
        out << (nrv.equal?(rv) && i.size == 4 ? i : ["let", reg, t, nrv])
      end
    when "set" then push(@reg_val[i[1]], rw(i[2]), pushed)
    when "decl", "scope-end", "life-start", "life-end"
      # (decl $"x" val|ref) at a local's declaration and (scope-end $"x") where its scope ends (NFCXX_IR_SCOPES=1): about a slot in
      # memory, for AddressSanitizer's use after scope (pathb-ssa-qbe.rb); a promoted slot has no memory, so its facts are dropped.
      a = i[1]
      if i[0] == "life-start" && a.is_a?(Ref) && a.sigil == "$"
        if (v = @slot_var[a.raw])
          push(v, zero_of(@var_types[v]), pushed)
        elsif !@leaf_index.empty?
          fresh_vars(i).each do |k|
            v = @leaf_var[k]
            push(v, zero_of(@var_types[v]), pushed)
          end
        end
      end
      out << rw(i) unless a.is_a?(Ref) && a.sigil == "$" && @slot_var.key?(a.raw)
    when "store"
      v = accessed_var(i)
      if v
        push(v, rw(i[3]), pushed)
      else
        out << rw(i)
      end
    else out << rw(i)
    end
  end

  def terminator(t)
    case t[0]
    when "condbr"
      c = rw(t[1])
      c.equal?(t[1]) ? t : ["condbr", c, t[2], t[3]]
    when "ret" then t.size > 1 ? ["ret", rw(t[1])] : ["ret"]
    when "switch" then switch_term(t)
    else t
    end
  end

  # ["switch", OP, [[V, B]...], D] with each V canonical for the operand's integer type.
  def switch_term(t)
    ty = operand_type(t[1])
    seen = {}
    cases = t[2].map do |v, b|
      v = canon(v, ty)
      seen[v] = true
      [v, b]
    end
    if seen.size < cases.size
      raise Fail, "duplicate case #{cases.map(&:first).tally.find { |_, n| n > 1 }[0]} in a switch"
    end

    ["switch", rw(t[1]), cases, t[3]]
  end

  def operand_type(op)
    return op[1] if head(op) == "const"
    raise Unsupported, "switch operand #{sx(op)}" unless reg?(op)

    reg_types.fetch(op) { raise Unsupported, "switch operand #{op} has no declared type" }
  end

  # Every parameter and register declared with let: the type a switch operand compares as (made at the first switch).
  def reg_types
    @reg_types ||= begin
      types = {}
      @fn.params[1..].each { |p| types[p[1]] = p[3] if head(p) == "param" }
      @cfg.each { |b| b.instrs.each { |i| types[i[1]] = i[2] if i[0] == "let" } }
      types
    end
  end

  def term_text(t)
    return sx(t) unless t[0] == "switch"

    arms = t[2].map { |v, b| "(case #{v} #{b})" } + ["(default #{t[3]})"]
    "(switch #{sx(t[1])} #{arms.join(' ')})"
  end

  # Replaces phis whose arguments are all one value (or themselves), then drops phis nothing uses.
  def simplify
    repl = {}
    while true
      changed = false
      @out.each_value do |blk|
        blk[:phis].reject! do |ph|
          only = only_value(ph, repl)
          next false if only.nil?

          repl[ph.name] = only
          changed = true
        end
      end
      break unless changed
    end
    unless repl.empty?   # (map_atoms with no replacement returns every form as it is)
      @out.each_value do |blk|
        blk[:instrs] = blk[:instrs].map { |i| map_atoms(i, repl) }
        blk[:term] = map_atoms(blk[:term], repl)
        blk[:phis].each do |ph|
          ph.inc.each do |p, v|
            nv = v.is_a?(String) && !repl.key?(v) ? v : map_atoms(v, repl)
            ph.inc[p] = nv unless nv.equal?(v)
          end
        end
      end
    end
    retested_bools
    checked_pointers
    # A phi or a pure let is kept when a statement with an effect or a terminator needs it, directly or through others: phis
    # that only feed each other around a loop go too.
    defs = {}   # a name => the phi or the pure let that defines it
    more = {}   # a name defined twice (verify refuses it if it is used) => its other definitions
    work = []
    @out.each_value do |blk|
      blk[:instrs].each do |i|
        if i[0] != "let"
          atoms(i, work)
        elsif pure_rv?(i[3])
          defs.key?(i[1]) ? (more[i[1]] ||= []) << i : defs[i[1]] = i
        else
          atoms(i[3], work)
        end
      end
      atoms(blk[:term], work)
      blk[:phis].each { |ph| defs.key?(ph.name) ? (more[ph.name] ||= []) << ph : defs[ph.name] = ph }
    end
    live = {}
    until work.empty?
      n = work.pop
      next if live[n] || !defs.key?(n)

      live[n] = true
      operand_atoms(defs[n], work)
      more[n]&.each { |d| operand_atoms(d, work) }
    end
    dead = {}
    defs.each_key { |n| dead[n] = true unless live[n] }
    return if dead.empty?

    @out.each_value do |blk|
      blk[:phis].reject! { |ph| dead[ph.name] }
      blk[:instrs].reject! { |i| head(i) == "let" && dead[i[1]] && pure_rv?(i[3]) }
    end
  end

  # A truth value tested again: `(ne T (iconv T B) 0)` is B, and so is `(ne bool B 0)` (what __builtin_expect and a condition kept
  # in an int leave); a branch on `(eq T B 0)` is a branch on B with its targets exchanged. The lets nothing uses then go.
  def retested_bools
    lets = {}
    @out.each_value { |blk| blk[:instrs].each { |i| lets[i[1]] = i if head(i) == "let" && BOOL_STEP.key?(head(i[3])) } }
    return if lets.empty?

    bools = {}
    @fn.params[1..].each { |p| bools[p[1]] = true if head(p) == "param" && p[3] == "bool" }
    @out.each_value do |blk|
      blk[:phis].each { |ph| bools[ph.name] = true if ph.type == "bool" }
      blk[:instrs].each { |i| bools[i[1]] = true if head(i) == "let" && i[2] == "bool" }
    end
    @bool_regs = bools
    repl = {}
    has_eq = false
    lets.each do |r, i|
      h = head(i[3])
      if h == "eq"
        has_eq = true
      elsif h == "ne" && i[2] == "bool"
        b = truth_of(i, lets)
        repl[r] = b if b
      end
    end
    return if repl.empty? && !has_eq
    @out.each_value do |blk|
      blk[:instrs] = blk[:instrs].reject { |i| head(i) == "let" && repl.key?(i[1]) }.map { |i| map_atoms(i, repl) } unless repl.empty?
      blk[:term] = map_atoms(blk[:term], repl) unless repl.empty?
      blk[:phis].each { |ph| ph.inc.each { |p, v| ph.inc[p] = resolve(v, repl) if v.is_a?(String) && repl.key?(v) } }
      while blk[:term][0] == "condbr" && (i = lets[blk[:term][1]]) && head(i[3]) == "eq" && (b = truth_of(i, lets))
        blk[:term] = ["condbr", resolve(b, repl), blk[:term][3], blk[:term][2]]
      end
    end
  end

  BOOL_STEP = { "ne" => true, "eq" => true, "iconv" => true }.freeze

  # The bool register that the comparison i compares with 0, itself or converted to an integer type; nil for any other.
  def truth_of(i, lets)
    rv = i[3]
    return nil unless thread_int?(rv[1]) && rv[2].is_a?(String) && head(rv[3]) == "const" && zero_lit?(rv[3][2])

    x = rv[2]
    d = lets[x]
    if d && head(d[3]) == "iconv" && d[3][2].is_a?(String)
      return nil unless thread_int?(d[2])
      x = d[3][2]
    end
    x if @bool_regs[x]
  end

  def zero_lit?(v) = int_literal?(v.to_s) && int_lit(v).zero?

  # (nonnull P) goes where P is known not to be null: a check of P dominates it, or P is an address computed from a pointer whose
  # own check does (P = Q + i). A pointer plus a constant other than 0 is not null either: were the pointer null, the
  # sum would not be, so that check cannot fail and the one that can is on the pointer itself.
  # A phi is not null when no value that reaches it is.
  # The dispatch of an interpreter with a table of label addresses, `goto *table[op]`: a label's address is its number
  # (docs/notes/pathb-computed-goto.md), so this is a load of the number and a switch on it. When every way to the switch loads
  # from the same constant table, the switch is on the index: one jump table, not two.
  def direct_dispatch
    return if LABEL_TABLES.empty?

    lets = nil
    @out.each_value do |blk|
      t = blk[:term]
      next unless head(t) == "switch" && t[1].is_a?(String) && t[2].size >= 5

      if lets.nil?
        lets = {}
        @out.each_value { |b| b[:instrs].each { |i| lets[i[1]] = i if head(i) == "let" } }
      end
      v = t[1]
      v = lets[v][3][2] if lets.key?(v) && head(lets[v][3]) == "iconv" && lets[v][2] == "unsigned_int"
      ph = blk[:phis].find { |x| x.name == v }
      next if ph && (uses_of(v) != 1 || uses_of(t[1]) != 1)

      table = nil
      type = nil
      inc = {}
      (ph ? ph.inc : { 0 => v }).each do |p, x|
        name, index, itype = table_load(x, lets)
        break if name.nil? || (table && (table != name || type != itype))

        table = name
        type = itype
        inc[p] = index
      end
      next if inc.size != (ph ? ph.inc.size : 1) || !INDEX_TYPES.key?(type)

      targets = {}
      t[2].each { |id, b| targets[id] = b }
      cases = []
      LABEL_TABLES[table].each { |at, id| cases << [at, targets[id]] if targets.key?(id) }
      # (a label that the table does not have keeps the switch as it is: its block would have no way in)
      next unless t[2].all? { |_, b| cases.any? { |_, c| c == b } }

      if ph
        ph.inc = inc
        ph.type = type
        blk[:instrs] = blk[:instrs].reject { |i| i.equal?(lets[t[1]]) }
      end
      r = fresh
      blk[:instrs] << (lets[r] = ["let", r, "unsigned_int", ["iconv", "unsigned_int", ph ? v : inc[0]]])
      blk[:term] = ["switch", r, cases, t[3]]
    end
  end
  INDEX_TYPES = %w[int unsigned_int short unsigned_short char signed_char unsigned_char].to_h { |t| [t, true] }

  # The number of places that read register r.
  def uses_of(r)
    n = 0
    @out.each_value do |blk|
      list = []
      blk[:instrs].each { |i| atoms(head(i) == "let" ? i[3] : i, list) }
      atoms(blk[:term], list)
      blk[:phis].each { |ph| ph.inc.each_value { |v| atoms(v, list) } }
      n += list.count { |x| x == r }
    end
    n
  end

  # v as a load of an element of a table of labels: [the table, the index, the index's type], or nil.
  def table_load(v, lets)
    rv = nil
    while v.is_a?(String) && (i = lets[v])
      rv = i[3]
      break unless %w[bitcast p2i].include?(head(rv))

      v = rv[2]
    end
    return nil unless head(rv) == "load" && rv[2].is_a?(String) && (i = lets[rv[2]]) && head(i[3]) == "index"

    index = i[3][2]
    base = i[3][1]
    base = lets[base][3][2] while base.is_a?(String) && lets[base] && head(lets[base][3]) == "bitcast"
    return nil unless base.is_a?(Ref) && base.sigil == "@" && LABEL_SIZES[base.raw] == int_lit(i[3][3]) && index.is_a?(String) && lets[index]

    [base.raw, index, lets[index][2]]
  end

  def checked_pointers
    checks = {}    # register => the blocks that check it
    lets = {}
    phis = {}
    @rpo.each do |b|
      blk = @out[b]
      blk[:phis].each { |ph| phis[ph.name] = ph if head(strip_const(ph.type)) == "ptr" }
      blk[:instrs].each do |i|
        if head(i) == "nonnull" then (checks[i[1]] ||= []) << b if i[1].is_a?(String)
        elsif head(i) == "let" && ADDR_STEP.key?(head(i[3])) then lets[i[1]] = i[3]
        elsif head(i) == "let" && head(i[3]) == "wneg" && nonzero_const?(i[3][2]) then lets[i[1]] = i[3]   # p - 1
        end
      end
    end
    return if checks.empty?

    @nn_checks = checks
    @nn_lets = lets
    @nn_phis = phis.dup
    changed = true
    while changed
      changed = false
      phis.each do |name, ph|
        next unless @nn_phis.key?(name)
        next if ph.inc.all? { |p, v| nonnull_at?(v, p, 0) }

        @nn_phis.delete(name)
        changed = true
      end
      phis = @nn_phis.dup
    end
    @rpo.each do |b|
      seen = {}
      @out[b][:instrs].reject! do |i|
        next false unless head(i) == "nonnull" && i[1].is_a?(String)

        here = nonnull_at?(i[1], b, 0, seen)
        seen[i[1]] = true
        here
      end
    end
  end

  ADDR_STEP = { "offset" => true, "index" => true, "bitcast" => true }.freeze

  def nonzero_const?(x) = head(x) == "const" && int_literal?(x[2].to_s) && !int_lit(x[2]).zero?

  # Whether v is not null in block b: at its end, or with seen, after the checks of b in seen.
  def nonnull_at?(v, b, depth, seen = nil)
    return v.is_a?(Ref) && v.sigil == "$" unless v.is_a?(String)
    return false if depth > 8
    return true if @nn_phis.key?(v)
    return true if seen ? seen[v] : false

    at = @nn_checks[v]
    return true if at&.any? { |c| (seen.nil? || c != b) && @enter[c] <= @enter[b] && @enter[b] < @leave[c] }

    rv = @nn_lets[v]
    case head(rv)
    when "offset"
      return true if int_literal?(rv[2].to_s) && !int_lit(rv[2]).zero?

      nonnull_at?(rv[1], b, depth + 1, seen)
    when "index"   # (an element of no size, GNU C's empty struct, stays where P is)
      return true if !int_lit(rv[3]).zero? && nonzero_const?(rv[2])
      return true if !int_lit(rv[3]).zero? && rv[2].is_a?(String) && head(@nn_lets[rv[2]]) == "wneg"

      nonnull_at?(rv[1], b, depth + 1, seen)
    when "bitcast" then nonnull_at?(rv[2], b, depth + 1, seen)
    else false
    end
  end

  # The one value of the arguments of phi ph that are not ph itself, or nil when there are more, or none.
  def only_value(ph, repl)
    only = nil
    ph.inc.each_value do |v|
      v = resolve(v, repl)
      next if v == ph.name || v.eql?(only)

      if only.nil?
        only = v
      elsif v.is_a?(String) && only.is_a?(String)
        return nil
      else   # two forms, or a form and a string: compared as printed
        others = ph.inc.values.map { |x| resolve(x, repl) }.reject { |x| x == ph.name }
        return one_operand?(others) ? others.first : nil
      end
    end
    only
  end

  # The registers that a definition (a phi or a let) reads.
  def operand_atoms(d, out)
    if d.is_a?(Phi)
      d.inc.each_value { |v| atoms(v, out) }
    else
      atoms(d[3], out)
    end
  end

  def resolve(a, repl)
    return a unless a.is_a?(String) && repl.key?(a)

    resolve(repl[a], repl)
  end

  # x with its registers replaced; x itself (not a copy) when none is.
  def map_atoms(x, repl)
    case x
    when Array
      y = nil
      k = 0
      n = x.size
      while k < n
        e = x[k]
        m = if e.is_a?(String)
              repl.key?(e) && e.start_with?("%") ? resolve(e, repl) : e
            elsif e.is_a?(Array)
              map_atoms(e, repl)
            else
              e
            end
        unless m.equal?(e)
          y ||= x.dup
          y[k] = m
        end
        k += 1
      end
      y || x
    when String then reg?(x) ? resolve(x, repl) : x
    else x
    end
  end

  def atoms(x, out = [])
    case x
    when Array
      x.each do |y|
        if y.is_a?(String)
          out << y if y.start_with?("%")
        elsif y.is_a?(Array)
          atoms(y, out)
        end
      end
    when String then out << x if reg?(x)
    end
    out
  end

  # Verification: single definitions, dominance of every use, and phi arguments per predecessor.
  def verify
    @is_param = {}
    @fn.params[1..].each { |p| @is_param[p[1]] = true if p.is_a?(Array) && reg?(p[1]) }
    @def_block = {}   # a name => the block that defines it, and its index there (-1: a phi)
    @def_index = {}
    @rpo.each do |b|
      @out[b][:phis].each { |ph| define(ph.name, b, -1) }
      @out[b][:instrs].each_with_index { |i, k| define(i[1], b, k) if i[0] == "let" }
    end
    @rpo.each do |b|
      blk = @out[b]
      preds = @preds[b]
      blk[:phis].each do |ph|
        unless ph.inc.size == preds.size && preds.all? { |p| ph.inc.key?(p) }
          raise Fail, "phi #{ph.name} in B#{b}: arguments from #{ph.inc.keys.sort}, predecessors #{preds.sort}"
        end
        ph.inc.each do |p, v|
          if v.is_a?(Array)
            check_uses(v, 0, p, @out[p][:instrs].size)
          elsif reg?(v)
            check_use(v, p, @out[p][:instrs].size)
          end
        end
      end
      blk[:instrs].each_with_index { |i, k| check_uses(i, i[0] == "let" ? 2 : 1, b, k) }
      check_uses(blk[:term], 1, b, blk[:instrs].size)
    end
  end

  def define(name, b, idx)
    raise Fail, "#{name} is defined twice" if @def_block.key?(name)

    @def_block[name] = b
    @def_index[name] = idx
  end

  # The registers in x's elements from the k-th on are used in block b, at index at.
  def check_uses(x, k, b, at)
    n = x.size
    while k < n
      y = x[k]
      if y.is_a?(String)
        check_use(y, b, at) if y.getbyte(0) == 37   # %
      elsif y.is_a?(Array)
        check_uses(y, 0, b, at)
      end
      k += 1
    end
  end

  def check_use(a, b, at)
    db = @def_block[a]
    if db == b
      return if @def_index[a] < at
    elsif db && @enter[db] <= @enter[b] && @enter[b] < @leave[db]
      return
    end
    return if @is_param.key?(a)
    raise Fail, "#{a} is used in B#{b} but never defined" if db.nil?

    raise Fail, "#{a} (defined in B#{db}) does not dominate its use in B#{b}"
  end
end

# ---- interpreter (differential check) -------------------------------------------------------------------------------

INT_TYPES = {
  "bool" => [1, false], "char" => [8, true], "signed_char" => [8, true], "unsigned_char" => [8, false],
  "short" => [16, true], "unsigned_short" => [16, false], "int" => [32, true], "unsigned_int" => [32, false],
  "long" => [64, true], "long_long" => [64, true], "unsigned_long" => [64, false],
  "unsigned_long_long" => [64, false]
}.freeze

# A qualifier does not change a value: `(const T)` is T for the interpreter.
def strip_const(t) = head(t) == "const" ? strip_const(t[1]) : t

def int_info(t)
  t = strip_const(t)
  return [64, false] if head(t) == "ptr"

  INT_TYPES.fetch(t) { raise Unsupported, "type #{sx(t)} in the interpreter" }
end

# A literal operand: an integer as read from the IR (a string) or already an Integer.
def int_lit(x) = x.is_a?(Integer) ? x : Integer(x.to_s, 10)

def canon(v, t)
  w, signed = int_info(t)
  return(v.zero? ? 0 : 1) if t == "bool"

  m = v & ((1 << w) - 1)
  signed && m >= (1 << (w - 1)) ? m - (1 << w) : m
end

# Floats. A `double` is a Ruby Float (IEEE binary64). A `float` is rounded to single precision after every operation,
# which is exact for + - * / and conversions: a double has enough bits that rounding twice is the same as rounding
# once. Overflow gives an infinity, as IEEE does. NaN payloads and the sign of a NaN are not modelled.
FLOAT_TYPES = { "float" => 32, "double" => 64 }.freeze

def float_type?(t) = (t = strip_const(t)).is_a?(String) && FLOAT_TYPES.key?(t)

def round_float(v, t)
  raise Unsupported, "float type #{sx(t)} in the interpreter" unless float_type?(t)

  f = v.to_f
  t == "float" ? to_float32(f) : f
end

# The float nearest to the double f (ties to even). pack("f") gives an infinity for any double above FLT_MAX, but IEEE
# rounds the doubles below FLT_MAX + half an ulp (2**128 - 2**103) down to FLT_MAX: the front end prints FLT_MAX as the
# float literal 3.4028235E38, which is one of them.
FLT_MAX_VALUE = 3.4028234663852886e+38
FLT_OVERFLOW_AT = 3.4028235677973366e+38

def to_float32(f)
  r = [f].pack("f").unpack1("f")
  return r unless r.infinite? && !f.infinite? && f.abs < FLT_OVERFLOW_AT

  f.positive? ? FLT_MAX_VALUE : -FLT_MAX_VALUE
end

# An integer converted to a float is exact up to 2**53. Beyond that, rounding through a double before the float
# is not the IEEE conversion, so it is not modelled.
def int_to_float(a, t)
  raise Unsupported, "integer to float beyond 2**53" if a.abs > 2**53

  round_float(a, t)
end

# A float converted to an integer truncates toward zero. NaN, infinities and values outside the target type trap
# (docs/notes/pathb-stage2.md, cf2i).
def float_to_int(x, t)
  raise Trap, "float to integer of NaN or infinity" if x.nan? || x.infinite?

  v = x.truncate
  w, signed = int_info(t)
  lo = signed ? -(1 << (w - 1)) : 0
  hi = signed ? (1 << (w - 1)) - 1 : (1 << w) - 1
  raise Trap, "float to integer out of range" unless v.between?(lo, hi)

  canon(v, t)
end

# The globals of the module being interpreted (install_module). A global is an object at an address above the slots.
# Its initial cells come from its initialiser. A global with no definition here (extern), a thread-local one, or an
# initialiser the interpreter does not model (bytes, bitfield, a function address) is unsupported: any access raises.
GLOBAL_TABLE = Struct.new(:addr, :init, :unsupported).new({}, [], {})
FUNCTION_FORMS = {}   # name (quoted) => ssa-function form of the module
FUNCTION_BLOCKS = {}  # name => the blocks of that function, parsed on first call
EH_TLS_GLOBALS = %w[__curr_eh_stack_entry __eh_curr_region __caught_object_address __catch_clause_number].map { |n| "\"#{n}\"" }.freeze

# The value of a literal operand of an initialiser: a constant of an integer or float type, or a null pointer.
def literal(v, type)
  return 0 if head(v) == "null"
  raise Unsupported, "initialiser #{sx(v)}" unless head(v) == "const"

  if float_type?(v[1])
    # NaN is written as text that Float() cannot read (normalise_literals). Its value here is the positive quiet NaN, as
    # the QBE emitter spells it (Qbe.float_lit).
    return Float::NAN if v[2].is_a?(String) && v[2].downcase.include?("nan")

    round_float(Float(v[2]), v[1])
  else
    canon(int_lit(v[2]), v[1])
  end
end

# The constant arrays of label addresses (or of null pointers) of the module, `static const void *const t[] = { &&a, ... }`: the
# name => { the index of an element => the label's number } (Converter#direct_dispatch), and the size of an element.
LABEL_TABLES = {}
LABEL_SIZES = {}
def label_table(g)
  t = g[2]
  return unless head(t) == "array" && head(t[2]) == "const" && head(t[2][1]) == "ptr" && g.any? { |x| head(x) == "static" }
  return if g.any? { |x| head(x) == "thread" } || !(init = g.find { |x| head(x) == "init" })

  size = int_lit(g[3]) / int_lit(t[1])
  return if size.zero?

  ids = {}
  init[1..].each do |x|
    return nil unless head(x) == "scalar" && head(x[3]) == "const" && int_literal?(x[3][2].to_s) && (int_lit(x[1]) % size).zero?

    ids[int_lit(x[1]) / size] = int_lit(x[3][2])
  end
  return if ids.empty?

  LABEL_TABLES[g[1].raw] = ids
  LABEL_SIZES[g[1].raw] = size
  nil
end

def install_module(forms)
  FUNCTION_FORMS.clear
  FUNCTION_BLOCKS.clear
  forms.each { |f| FUNCTION_FORMS[f[1].raw] = f if head(f) == "ssa-function" }
  GLOBAL_TABLE.addr.clear
  GLOBAL_TABLE.init.clear
  GLOBAL_TABLE.unsupported.clear
  LABEL_TABLES.clear
  gs = forms.select { |g| head(g) == "global" }
  gs.each { |g| label_table(g) }
  top = 1 << 32
  gs.each do |g|
    size = int_lit(g[3])
    align = [int_lit(g[4]), 1].max
    top = (top + align - 1) / align * align
    GLOBAL_TABLE.addr[g[1].raw] = top
    top += size
  end
  gs.each do |g|
    name = g[1].raw
    base = GLOBAL_TABLE.addr[name]
    begin
    init = g.find { |x| head(x) == "init" }
    flags = g.map { |x| x.is_a?(Array) ? head(x) : x }
    # The exception runtime's thread-local state (EDG's libC) starts at zero in a fresh process, as any thread-local
    # object does. A run of the interpreter is a fresh process, so these four are zero-initialised. Their runtime
    # functions (__throw, _setjmp, ...) are still unsupported.
    if init.nil? && flags.include?("thread") && flags.include?("extern") && EH_TLS_GLOBALS.include?(name)
      GLOBAL_TABLE.init << [base, sx(strip_const(g[2])), 0]
      next
    end
    if init.nil? || flags.include?("extern") || flags.include?("thread") || init.size == 1
      GLOBAL_TABLE.unsupported[name] = true
      next
    end
    init[1..].each do |item|
      case head(item)
      when "zero" then nil
      when "scalar"
        off, type, v = item[1..]
        GLOBAL_TABLE.init << [base + int_lit(off), sx(strip_const(type)), literal(v, type)]
      when "addr"
        off, type, target, add = item[1..]
        if target.is_a?(Ref) && target.sigil == "@" && GLOBAL_TABLE.addr.key?(target.raw)
          GLOBAL_TABLE.init << [base + int_lit(off), sx(strip_const(type)), GLOBAL_TABLE.addr[target.raw] + int_lit(add)]
        else
          GLOBAL_TABLE.unsupported[name] = true
        end
      else
        GLOBAL_TABLE.unsupported[name] = true
      end
    end
    rescue Unsupported, ArgumentError, TypeError, NoMethodError
      GLOBAL_TABLE.unsupported[name] = true
    end
  end
end

# A structured statement's way out of the statement list it ran in: break, continue or return. exec and exec_list hand one
# back to their caller (nil when the statement falls through); a throw across the native each of a compiled build is an
# error there, so the exits are values.
class Flow
  attr_reader :kind, :value

  def initialize(kind, value = nil)
    @kind = kind
    @value = value
  end
end
FLOW_BREAK = Flow.new(:break)
FLOW_CONTINUE = Flow.new(:continue)

class Machine
  class << self
    # Parses an ssa-function form into an object with blocks (pathb-egraph sets it).
    attr_accessor :function_parser
  end

  BIN = { "wadd" => :+, "wsub" => :-, "wmul" => :*, "and" => :&, "or" => :|, "xor" => :^ }.freeze
  CMP = { "lt.s" => :<, "lt.u" => :<, "le.s" => :<=, "le.u" => :<=, "eq" => :==, "ne" => :!=,
          "lt.f" => :<, "le.f" => :<= }.freeze
  FBIN = { "fadd" => :+, "fsub" => :-, "fmul" => :*, "fdiv" => :/ }.freeze

  # budget: nil, or the number of steps a run may take (one per block entered and one per instruction executed, all
  # frames of the run together). Exceeding it raises StepLimit. Steps are counted in the heap, which the frames of a
  # run share, so the count depends only on the program and its input, never on the machine's speed.
  def initialize(fn, args, heap = nil, budget: nil)
    @env = {}
    @jmps = {}      # the _setjmp sites of this frame: jump buffer address => where to resume
    @heap = heap || { cells: {}, next: 4096, depth: 0, steps: 0, budget: budget }
    @cells = @heap[:cells]  # address => [type, value]: a scalar object at an address (no byte-level aliasing)
    GLOBAL_TABLE.init.each { |a, t, v| @cells[a] = [t, v] } unless heap
    @addr = {}      # slot key => address of the slot's object
    @slot_type = {} # slot key => its type
    layout_slots(fn)
    raise Unsupported, "main takes only plain parameters" unless fn.params[1..].all? { |p| head(p) == "param" }

    params = fn.params[1..]
    raise Unsupported, "main takes #{params.size} arguments" unless params.size == args.size

    # An index loop, not zip: the zip of a compiled build walks its arguments with Enumerator#next, a Fiber a compiled
    # build does not run.
    pi = 0
    while pi < params.size
      p = params[pi]
      a = args[pi]
      @env[p[1]] = float_type?(p[3]) ? round_float(a, p[3]) : canon(a, p[3])
      pi += 1
    end
  end

  def run_structured(body)
    r = exec_list(body)
    return nil unless r
    return r.value if r.kind == :ret

    raise ArgumentError, "uncaught throw :#{r.kind == :break ? 'brk' : 'cont'}"
  end

  def run_ssa(out)
    b = 0
    prev = nil
    steps = 0
    start = 0
    # A while, not loop: the return and the next below leave a block that a native loop calls, which a compiled build
    # cannot cross.
    while true
      raise Unsupported, "step limit" if (steps += 1) > 1_000_000

      blk = out.fetch(b)
      tick
      # A resumed block (start > 0) has its phis already evaluated; they are not evaluated again.
      blk[:phis].map { |ph| [ph.name, val(ph.inc.fetch(prev))] }.each { |n, v| @env[n] = v } if start.zero?
      begin
        idx = start
        while idx < blk[:instrs].size
          ins = blk[:instrs][idx]
          tick
          if setjmp_site?(ins)
            @jmps[addr_of(ins[3][3])] = { name: ins[1], block: b, index: idx + 1 }
            @env[ins[1]] = 0
          else
            exec(ins)
          end
          idx += 1
        end
      rescue LongJump => e
        entry = @jmps[e.buf]
        # No frame of this run holds a _setjmp for the buffer: the jump leaves the run, which is not modelled.
        raise Unsupported, "longjmp to a buffer not set in this run" if entry.nil? && @heap[:depth].zero?
        raise unless entry
        @env[entry[:name]] = e.value.zero? ? 1 : e.value
        b = entry[:block]
        start = entry[:index]
        next
      end
      start = 0
      t = blk[:term]
      case t[0]
      when "br" then prev, b = b, t[1]
      when "condbr"
        c = val(t[1]) != 0
        prev = b
        b = c ? t[2] : t[3]
      when "switch"
        c = val(t[1])
        hit = t[2].find { |v, _| v == c }
        prev, b = b, (hit ? hit[1] : t[3])
      when "ret" then return t.size > 1 ? val(t[1]) : nil
      when "unreachable" then raise Trap, "unreachable"
      end
    end
  end
  private

  # Runs the statements in order; stops at the first one that exits (a Flow) and hands that exit back.
  # A while loop, not each: a return from the block of a native each is a throw across a C function in a compiled build.
  def exec_list(stmts)
    i = 0
    n = stmts.size
    while i < n
      r = exec(stmts[i])
      return r if r.is_a?(Flow)

      i += 1
    end
    nil
  end

  # Counts one step of the run's budget (see initialize).
  def tick
    h = @heap
    h[:steps] += 1
    raise StepLimit, "step budget #{h[:budget]} exhausted" if h[:budget] && h[:steps] > h[:budget]
  end

  # The call of a _setjmp: `(let R int (call int &"_setjmp" BUF))`.
  def setjmp_site?(ins)
    head(ins) == "let" && head(ins[3]) == "call" && ins[3][2].is_a?(Ref) && ins[3][2].raw == '"_setjmp"'
  end

  # A call. A longjmp raises LongJump. A function of the module runs in a new frame that shares this run's heap.
  # Any other callee is not modelled.
  def call_fn(f)
    raise Unsupported, "indirect call" unless f[2].is_a?(Ref) && f[2].sigil == "&"

    name = f[2].raw
    args = f[3..]
    if %w["longjmp" "_longjmp" "siglongjmp"].include?(name)
      raise LongJump.new(args[0].is_a?(Ref) ? addr_of(args[0]) : val(args[0]), val(args[1]))
    end
    form = FUNCTION_FORMS.fetch(name) { raise Unsupported, "call of #{name}" }
    raise Unsupported, "call depth" if @heap[:depth] >= 200

    fn = fn_of(form)
    blocks = (FUNCTION_BLOCKS[name] ||= Machine.function_parser.call(form).blocks)
    values = args.map { |a| a.is_a?(Ref) ? addr_of(a) : val(a) }
    @heap[:depth] += 1
    begin
      Machine.new(fn, values, @heap).run_ssa(blocks)
    ensure
      @heap[:depth] -= 1
    end
  end

  # Each slot is an object at an address; the addresses are assigned in declaration order, aligned, from 4096.
  def layout_slots(fn)
    top = @heap[:next]
    fn.slots.select { |s| head(s) == "slot" }.each do |s|
      size, align = s[3] ? [int_lit(s[3]), [int_lit(s[4]), 1].max] : scalar_size(s[2])
      top = (top + align - 1) / align * align
      @addr["$#{s[1].raw}"] = top
      @slot_type["$#{s[1].raw}"] = s[2]
      top += size
    end
    @heap[:next] = top
  end

# Size and alignment of a scalar type of the LP64 layout (the slot headers of an optimized function carry none).
def scalar_size(t)
  t = strip_const(t)
  return [8, 8] if head(t) == "ptr"

  size = { "bool" => 1, "char" => 1, "signed_char" => 1, "unsigned_char" => 1, "short" => 2, "unsigned_short" => 2,
           "int" => 4, "unsigned_int" => 4, "float" => 4, "long" => 8, "long_long" => 8, "unsigned_long" => 8,
           "unsigned_long_long" => 8, "double" => 8 }[t] or raise Unsupported, "slot of type #{sx(t)}"
  [size, size]
end

  # The address an address operand names: a slot, or a pointer value.
  def addr_of(x)
    return val(x) unless x.is_a?(Ref)
    if x.sigil == "@"
      raise Unsupported, "global #{x.raw}" if GLOBAL_TABLE.unsupported.key?(x.raw)

      return GLOBAL_TABLE.addr.fetch(x.raw) { raise Unsupported, "global #{x.raw}" }
    end
    raise Unsupported, "address #{sx(x)}" unless x.sigil == "$"

    @addr.fetch("$#{x.raw}") { raise Unsupported, "slot #{x.raw}" }
  end

  # A load reads the object at the address. An object never stored reads as zero. A load of another type than the
  # object's (a type-punned access) is not modelled.
  def load_cell(t, a)
    return(float_type?(t) ? 0.0 : 0) unless @cells.key?(a)

    type, v = @cells[a]
    raise Unsupported, "a #{sx(t)} access of a #{sx(type)} object" unless sx(strip_const(type)) == sx(strip_const(t))

    v
  end

  def store_cell(t, a, v) = @cells[a] = [sx(strip_const(t)), v]

  # Copies the n bytes at src to dst: the cells of the source range move (each keeps its type) and the destination
  # range's cells are replaced; a destination cell with no source cell becomes zero.
  def copy_cells(dst, src, n)
    moved = @cells.select { |a, _| a >= src && a < src + n }
    (dst...dst + n).each { |a| @cells.delete(a) }
    moved.each { |a, c| @cells[dst + (a - src)] = c }
  end

  # The slot whose object starts at the address, or nil.
  def slot_at(a) = @addr.key(a)

  # The matching marker is found first; the body then runs from it, so statements after it fall through. A switch
  # with no matching marker and no default runs nothing. `break` leaves the switch (its catch is the innermost).
  def exec_switch(s)
    v = val(s[1])
    stmts = clause(s, "body")
    markers = switch_markers(stmts)
    hit = markers.find { |m| head(m) == "case" && val(m[1]) == v } || markers.find { |m| head(m) == "default" }
    return unless hit

    saved = [@hit, @entered]
    @hit = hit
    @entered = false
    r = nil
    begin
      r = exec_switch_body(stmts)
    ensure
      @hit, @entered = saved
    end
    # `break` leaves the switch; a continue or a return goes on to the enclosing loop or function.
    r.equal?(FLOW_BREAK) ? nil : r
  end

  # Statements before the entry marker are skipped; blocks are entered so that a marker inside one is reached.
  def exec_switch_body(stmts)
    i = 0
    n = stmts.size
    while i < n
      st = stmts[i]
      i += 1
      case head(st)
      when "case", "default" then @entered ||= st.equal?(@hit)
      when "block"
        r = exec_switch_body(st[1..])
        return r if r.is_a?(Flow)
      else
        if @entered
          r = exec(st)
          return r if r.is_a?(Flow)
        end
      end
    end
    nil
  end

  # Markers are interpreted only at block level in the switch body (inside nested blocks, not in if or loop).
  def switch_markers(stmts, out = [])
    stmts.each do |st|
      case head(st)
      when "case", "default" then out << st
      when "block" then switch_markers(st[1..], out)
      else raise Unsupported, "case label inside #{head(st) || 'a statement'}" if contains_marker?(st)
      end
    end
    out
  end

  def contains_marker?(x)
    return false unless x.is_a?(Array) && head(x) != "switch"
    return true if %w[case default].include?(head(x))

    x.any? { |y| contains_marker?(y) }
  end

  # A loop: the body, then the step, until a break. A continue in the body goes on to the step; a continue in the step, and
  # a return anywhere, leave the loop for the enclosing one.
  def exec_loop(s)
    while true
      r = exec_list(clause(s, "body"))
      if r
        return nil if r.equal?(FLOW_BREAK)
        return r unless r.equal?(FLOW_CONTINUE)
      end
      r = exec_list(clause(s, "step"))
      if r
        return nil if r.equal?(FLOW_BREAK)

        return r
      end
    end
  end

  def exec(s)
    case head(s)
    when "let" then @env[s[1]] = val(s[3])
    when "set" then @env[s[1]] = val(s[2])
    when "store" then store_cell(s[1], addr_of(s[2]), val(s[3]))
    when "copy" then copy_cells(addr_of(s[2]), addr_of(s[3]), int_lit(s[1]))
    when "nonnull"
      raise Trap, "null pointer" if val(s[1]).zero?
    when "bounds"
      i = val(s[1])
      raise Trap, "index #{i} out of bounds" unless i >= 0 && i < int_lit(s[2])
    when "block" then exec_list(s[1..])
    when "if" then exec_list(val(s[1]) != 0 ? clause(s, "then") : clause(s, "else"))
    when "switch" then exec_switch(s)
    when "loop" then exec_loop(s)
    when "break" then FLOW_BREAK
    when "continue" then FLOW_CONTINUE
    when "return" then Flow.new(:ret, s.size > 1 ? val(s[1]) : nil)
    when "eval" then call_fn(s[1])
    when "unreachable" then raise Trap, "unreachable"
    else raise Unsupported, "statement #{head(s) || sx(s)}"
    end
  end

  def val(x)
    case x
    when String
      @env.fetch(x) { raise Unsupported, "unbound #{x}" }
    when Array
      case head(x)
      when "const"
        if float_type?(x[1])
          raise Unsupported, "float constant #{sx(x)}" unless float_literal?(x[2])

          return round_float(Float(x[2]), x[1])
        end
        raise Unsupported, "constant #{sx(x)}" unless int_literal?(x[2])

        canon(x[2].to_i, x[1])
      when "null" then 0
      else eval_rv(x)
      end
    when Ref then addr_of(x)
    else raise Unsupported, sx(x)
    end
  end

  def eval_rv(f)
    case head(f)
    when "load" then load_cell(f[1], addr_of(f[2]))
    when "call" then call_fn(f)
    when "addr" then addr_of(f[1])
    when "offset" then addr_of(f[1]) + int_lit(f[2])
    when "index" then addr_of(f[1]) + val(f[2]) * int_lit(f[3])
    when "bitcast"
      # Only a pointer-to-pointer cast keeps the value; any other cast reinterprets bits, which is not modelled.
      raise Unsupported, "bitcast to #{sx(f[1])}" unless head(f[1]) == "ptr" && (head(f[2]) == "ptr" || f[2].is_a?(Ref))

      addr_of(f[2])
    when "iconv" then canon(val(f[2]), f[1])
    when "fadd" then round_float(val(f[2]) + val(f[3]), f[1])
    when "fsub" then round_float(val(f[2]) - val(f[3]), f[1])
    when "fmul" then round_float(val(f[2]) * val(f[3]), f[1])
    when "fdiv" then round_float(val(f[2]) / val(f[3]), f[1])
    when "fneg" then -val(f[2])
    # A wrapping negation, and `not`: a complement of an integer's bits, a logical negation of a bool (the emitter's rule).
    when "wneg" then canon(-val(f[2]), f[1])
    when "not" then f[1] == "bool" ? (val(f[2]).zero? ? 1 : 0) : canon(~val(f[2]), f[1])
    when "i2f", "u2f" then int_to_float(val(f[2]), f[1])
    when "cf2i" then float_to_int(val(f[2]), f[1])
    when "fconv" then round_float(val(f[2]), f[1])
    # (the bitwise operators by name, not by send: the native build, scripts/pathb-ssa-main.rb, runs a send of + - * but
    # not of & | ^)
    when "and" then canon(val(f[2]) & val(f[3]), f[1])
    when "or" then canon(val(f[2]) | val(f[3]), f[1])
    when "xor" then canon(val(f[2]) ^ val(f[3]), f[1])
    when "wadd" then canon(val(f[2]) + val(f[3]), f[1])
    when "wsub" then canon(val(f[2]) - val(f[3]), f[1])
    when "wmul" then canon(val(f[2]) * val(f[3]), f[1])
    when "lt.s", "lt.u", "lt.f" then val(f[2]) < val(f[3]) ? 1 : 0
    when "le.s", "le.u", "le.f" then val(f[2]) <= val(f[3]) ? 1 : 0
    when "eq" then val(f[2]) == val(f[3]) ? 1 : 0
    when "ne" then val(f[2]) != val(f[3]) ? 1 : 0
    when "cdiv", "crem"
      a = val(f[2])
      b = val(f[3])
      raise Trap, "division by zero" if b.zero?

      w, signed = int_info(f[1])
      raise Trap, "overflow" if signed && a == -(1 << (w - 1)) && b == -1

      q = a.abs / b.abs
      q = -q if (a.negative? ^ b.negative?)
      head(f) == "cdiv" ? canon(q, f[1]) : canon(a - q * b, f[1])
    when "wshl"
      # A left shift of the two's complement pattern, wrapped to the type (no overflow check). A count that is negative
      # or not below the bit width traps, as cshl's does.
      w, = int_info(f[1])
      n = val(f[3])
      raise Trap, "shift count #{n} of #{w} bits" unless n >= 0 && n < w

      canon(val(f[2]) << n, f[1])
    else raise Unsupported, "operator #{head(f) || sx(f)}"
    end
  end
end

# ---- driver ---------------------------------------------------------------------------------------------------------

# Literal shapes the converter reads, as character scans (the script-world build has no Regexp). A non-string is not a
# literal, as `=~` on it would not match.

# (The two below look at the bytes, with no string made per character: they run for most tokens of a module.)
def hex_literal?(s)
  return false unless s.is_a?(String)

  n = s.bytesize
  c = s.getbyte(0)
  i = c == 43 || c == 45 ? 1 : 0   # + -
  return false unless n - i >= 3 && s.getbyte(i) == 48 && ((c = s.getbyte(i + 1)) == 120 || c == 88)   # 0x 0X

  i += 2
  while i < n
    c = s.getbyte(i)
    return false unless (c >= 48 && c <= 57) || (c >= 97 && c <= 102) || (c >= 65 && c <= 70)

    i += 1
  end
  true
end

def int_literal?(s)
  return false unless s.is_a?(String)

  n = s.bytesize
  i = s.getbyte(0) == 45 ? 1 : 0   # -
  return false if i >= n

  while i < n
    c = s.getbyte(i)
    return false unless c >= 48 && c <= 57

    i += 1
  end
  true
end

def float_literal?(s)
  return false unless s.is_a?(String)

  t = s.start_with?("-") ? s[1..] : s
  n = t.length
  digits = ->(j) { k = j; k += 1 while k < n && t[k] >= "0" && t[k] <= "9"; k }
  j = digits.(0)
  return false if j == 0
  if j < n && t[j] == "."
    k = digits.(j + 1)
    return false if k == j + 1
    j = k
  end
  if j < n && (t[j] == "e" || t[j] == "E")
    j += 1
    j += 1 if j < n && (t[j] == "+" || t[j] == "-")
    k = digits.(j)
    return false if k == j
    j = k
  end
  j == n
end

# Converts the functions of a module (the forms of an IR file) to SSA: the printed forms in order (the other forms
# unchanged), then the counts of functions seen, converted and promoted slots, and `main`'s structured and SSA forms; nil
# when a converted function does not verify (the message is on stderr already).
# live: a Hash of the names a caller keeps ({ "name" => true }): a function outside it is skipped, not converted (its
# conversion would be dropped afterwards; scripts/pathb-ssa-build's prune). nil converts every function.
# emit: nil (the output is text: each form printed), or a lambda called with each form and its Converter (nil for a form
# printed as it is), whose results are the output (scripts/pathb-ssa-build: forms, so that it does not read the text back).
# release: a converted function's form is cut to its name in forms, as nothing reads its body again.
# later: a lambda called once live's functions are converted, which returns all that is live: the functions that live did not
# have are converted then. The output has the module's order either way.
def convert_module(forms, live = nil, emit = nil, release = false, later = nil)
  install_module(forms)
  converted = 0
  functions = 0
  promoted_total = 0
  main_fn = nil
  main_out = nil
  output = []   # (by the forms' numbers, with a nil for each function that is not live)
  work = (0...forms.size).to_a
  left = []
  wi = 0
  while wi < work.size || (later && !left.empty?)
    if wi == work.size
      live = later.call
      later = nil
      work = left
      wi = 0
    end
    fi = work[wi]
    form = forms[fi]
    wi += 1
    unless head(form) == "function"
      output[fi] = emit ? emit.call(form, nil) : sx(form)
      next
    end
    if live && !live.key?(form[1].raw.delete('"'))
      left << fi if later
      next
    end

    functions += 1
    fn = fn_of(form)
    begin
      conv = Converter.new(fn).run
    rescue Unsupported => e
      $stderr.write(("pathb-ssa: #{sx(fn.name)}: #{e.message}; left unconverted") + "\n")
      output[fi] = emit ? emit.call(form, nil) : sx(form)
      next
    rescue Fail => e
      $stderr.write(("pathb-ssa: VERIFY FAILED in #{sx(fn.name)}: #{e.message}") + "\n")
      return nil
    end
    converted += 1
    promoted_total += conv.promoted.size
    if fn.name.raw == '"main"'
      main_fn = fn
      main_out = conv.out
    end
    output[fi] = emit ? emit.call(form, conv) : conv.render
    forms[fi] = ["function", form[1]] if release
  end
  [output.compact, functions, converted, promoted_total, main_fn, main_out]
end

def main(argv)
  mode = :print
  run_args = []
  if argv.first == "--check"
    mode = :check
    argv.shift
  elsif argv.first == "--run"
    mode = :run
    argv.shift
    run_args = argv[0..-2].map { |a| Integer(a, 10) }
    argv = argv[-1..]
  end
  file = argv.last
  unless file
    $stderr.write(("usage: pathb-ssa.rb [--check | --run N...] FILE.ir") + "\n")
    return 1
  end

  forms = read_forms(File.read(file))
  result = convert_module(forms)
  return 1 if result.nil?

  output, functions, converted, promoted_total, main_fn, main_out = result

  case mode
  when :check
    $stderr.write(("pathb-ssa: #{functions} functions, #{converted} converted, #{promoted_total} slots promoted") + "\n")
  when :run
    raise Fail, "no main function" unless main_fn

    structured = begin
      Machine.new(main_fn, run_args).run_structured(main_fn.body)
    rescue Unsupported
      "unsupported"
    rescue Trap
      "trap"
    end
    ssa = begin
      Machine.new(main_fn, run_args).run_ssa(main_out)
    rescue Trap
      "trap"
    end
    puts "structured=#{structured} ssa=#{ssa}"
    return 1 if structured != "unsupported" && structured != ssa
  else
    puts output
  end
  0
rescue Unsupported => e
  $stderr.write(("pathb-ssa: #{e.message}") + "\n")
  2
rescue Fail => e
  $stderr.write(("pathb-ssa: #{e.message}") + "\n")
  1
end

# pathb-ssa-qbe.rb requires this file for its converter, so the command line runs only as the program.
if $0 == __FILE__
  rc = main(ARGV)
  exit(rc) if rc != 0
end
