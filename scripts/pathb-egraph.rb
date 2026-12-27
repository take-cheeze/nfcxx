#!/usr/bin/env ruby
# frozen_string_literal: true
#
# Path B e-graph pass over the SSA form (docs/notes/pathb-egraph.md). It reads the text printed by
# scripts/pathb-ssa.rb. Each basic block gets an e-graph of its pure `let`s: rewrite rules add equal forms
# (equality saturation with an iteration and a node budget), and a cost model picks the cheapest form of every
# value that is in scope. The output is the same SSA text, verified again: single definitions, dominance of every
# use, phi arity.
#
#   scripts/pathb-egraph.rb [--iters N] [--nodes N] [--cost nodes|weighted] [--stats] FILE.ssa   optimized SSA on stdout (- reads stdin)
#   scripts/pathb-egraph.rb --check FILE.ssa                             verify only (exit 1 on a failed check)
#
# Reuses the reader, printer, PURE_OPS, Phi and the interpreter (Machine) of pathb-ssa.rb.

require_relative 'pathb-ssa'

Machine.function_parser = ->(form) { PathbEgraph.parse_fn(form) }

module PathbEgraph
  INF = Float::INFINITY
  TERMINATORS = %w[br condbr switch ret unreachable eh-entry].freeze
  TYPE_HEADS = %w[ptr struct union array fn].freeze
  TYPE_HEAD_SET = TYPE_HEADS.to_h { |h| [h, true] }.freeze
  # Checked operators: they may trap, so they are never removed while they can trap. A node of one is built only
  # when its operands are pure values; it is never merged with another node of the same operator (each one keeps
  # its own site, see build_checked), and it is folded only where it cannot trap (fold_checked).
  CHECKED_OPS = %w[cdiv crem cshl cshr wshl].freeze
  # The set above as a hash, for the lookups made per let
  CHECKED_OP = {}
  CHECKED_OPS.each { |o| CHECKED_OP[o] = true }
  NOT_CSE_OP = { "load" => true, "const" => true, "null" => true }.freeze   # (pure, but not a node of the e-graph)
  EFn = Struct.new(:name, :ret, :params, :header, :blocks)   # blocks: id => { phis:, instrs:, term: }

  # The operators and types of the e-graph's nodes as numbers. The order of the operators is used: ranges of them have the same
  # rules (Optimizer#apply_rules), and those after OP_LAST_RULE have none.
  OP_NAMES = %w[leaf opaque const wadd wmul and or xor eq ne wsub wneg not iconv lt.s le.s lt.u le.u cdiv crem cshl cshr wshl
                fadd fsub fmul fdiv fneg fconv i2f u2f lt.f le.f offset]
  OP_LEAF = 0
  OP_OPAQUE = 1   # (to here: a value that is no operation, like no other node)
  OP_CONST = 2
  OP_WADD = 3   # (to OP_NE: commutative)
  OP_WMUL = 4
  OP_AND = 5
  OP_OR = 6
  OP_XOR = 7
  OP_EQ = 8
  OP_NE = 9
  OP_WSUB = 10
  OP_WNEG = 11
  OP_NOT = 12
  OP_ICONV = 13
  OP_LT_S = 14
  OP_LE_S = 15
  OP_LT_U = 16
  OP_LE_U = 17
  OP_CDIV = 18   # (to OP_WSHL: checked)
  OP_CREM = 19
  OP_CSHL = 20
  OP_CSHR = 21
  OP_WSHL = 22
  OP_FADD = 23   # (to OP_LE_F: float operators, only folded)
  OP_FSUB = 24
  OP_FMUL = 25
  OP_FDIV = 26
  OP_FNEG = 27
  OP_FCONV = 28
  OP_I2F = 29
  OP_U2F = 30
  OP_LT_F = 31
  OP_LE_F = 32
  OP_OFFSET = 33
  OP_LAST_RULE = 33
  OP_IDS = {}
  OP_NAMES.each { |o| OP_IDS[o] = OP_IDS.size }

  def self.op_id(name)
    id = OP_IDS[name]
    return id if id

    OP_NAMES << name
    OP_IDS[name] = OP_NAMES.size - 1
  end

  TYPE_IDS = {}      # a type's form, or its text => its number (two forms with the same text are one type)
  TYPE_FORM = []
  TYPE_INT = []      # whether it is an integer type (INT_TYPES)
  TYPE_WIDTH = []    # bits, of an integer or a pointer; else nil
  TYPE_SIGNED = []
  TYPE_MASK = []     # for an integer of at most 32 bits, all its bits and its bounds; else nil
  TYPE_LO = []
  TYPE_HI = []
  TYPE_PTR = []
  TYPE_FLOAT = []

  def self.type_id(t)
    id = TYPE_IDS[t]
    return id if id

    text = sx(t)
    id = TYPE_IDS[text]
    unless id
      id = TYPE_FORM.size
      TYPE_FORM << t
      int = t.is_a?(String) ? INT_TYPES[t] : nil
      ptr = t.is_a?(Array) && t[0] == "ptr"
      w = int ? int[0] : ptr ? 64 : nil
      signed = int ? int[1] : false
      TYPE_INT << !int.nil?
      TYPE_WIDTH << w
      TYPE_SIGNED << signed
      narrow = int && w <= 32
      TYPE_MASK << (narrow ? (1 << w) - 1 : nil)
      TYPE_LO << (narrow ? (signed ? -(1 << (w - 1)) : 0) : nil)
      TYPE_HI << (narrow ? (signed ? (1 << (w - 1)) - 1 : (1 << w) - 1) : nil)
      TYPE_PTR << ptr
      TYPE_FLOAT << float_type?(t)
      TYPE_IDS[text] = id
    end
    TYPE_IDS[t] = id
  end

  TYPE_BOOL = 0
  type_id("bool")

  # canon of pathb-ssa.rb for the type with number T
  def self.wrap(v, t)
    lo = TYPE_LO[t]
    if lo.nil?
      return v if v >= 0 && v < 0x4000_0000 || v < 0 && v > -0x4000_0000 && TYPE_SIGNED[t]   # (no wide integer to make)
    elsif v >= lo && v <= TYPE_HI[t]
      return v
    end
    canon(v, TYPE_FORM[t])
  end

  # ---- reader, printer and verifier ----------------------------------------------------------------------------

  def self.parse_fn(form)
    header = []
    blocks = {}
    form[2..].each do |x|
      if head(x) == "bb"
        blocks[Integer(x[1], 10)] = parse_block(x[2..])
      else
        header << x
      end
    end
    EFn.new(form[1], header.find { |x| head(x) == "ret" }, header.find { |x| head(x) == "params" }, header, blocks)
  end

  def self.parse_block(items)
    phis = []
    instrs = []
    term = nil
    items.each do |x|
      if head(x) == "phi"
        phis << Phi.new(nil, x[1], x[2], x[3..].to_h { |p| [Integer(p[0], 10), p[1]] })
      elsif TERMINATORS.include?(head(x))
        term = parse_term(x)
      else
        instrs << x
      end
    end
    raise Fail, "block without a terminator" unless term

    { phis: phis, instrs: instrs, term: term }
  end

  # In memory a switch is ["switch", OP, [[V, B]...], D] with V and B integers; the text has `(case V B)` markers
  # and a final `(default B)`.
  def self.parse_term(x)
    case x[0]
    when "br" then ["br", Integer(x[1], 10)]
    when "eh-entry" then ["eh-entry", *x[1..].map { |y| Integer(y, 10) }]
    when "condbr" then ["condbr", x[1], Integer(x[2], 10), Integer(x[3], 10)]
    when "switch" then parse_switch(x)
    else x.dup
    end
  end

  def self.parse_switch(x)
    cases = x[2...-1].map do |c|
      raise Fail, "switch arm #{sx(c)}" unless head(c) == "case" && c.size == 3

      [Integer(c[1], 10), Integer(c[2], 10)]
    end
    dflt = x[-1]
    raise Fail, "switch without a default arm" unless head(dflt) == "default" && dflt.size == 2

    ["switch", x[1], cases, Integer(dflt[1], 10)]
  end

  def self.term_sx(t)
    return sx(t) unless t[0] == "switch"

    arms = t[2].map { |v, b| "(case #{v} #{b})" } + ["(default #{t[3]})"]
    "(switch #{sx(t[1])} #{arms.join(' ')})"
  end

  def self.render(fn)
    lines = ["(ssa-function #{sx(fn.name)}"]
    fn.header.each { |x| lines << "  #{sx(x)}" }
    fn.blocks.keys.sort.each do |b|
      blk = fn.blocks[b]
      lines << "  (bb #{b}"
      blk[:phis].each do |ph|
        incs = ph.inc.keys.sort.map { |p| sx([p, ph.inc[p]]) }.join(" ")
        lines << "    (phi #{ph.name} #{sx(ph.type)} #{incs})"
      end
      blk[:instrs].each { |i| lines << "    #{sx(i)}" }
      lines << "    #{term_sx(blk[:term])})"
    end
    lines << ")"
    lines.join("\n")
  end

  # The same function as a form: the tokens of render's text, before the reader's own work (as Converter#render_form in
  # pathb-ssa.rb, for scripts/pathb-ssa-build). Keep the two in step (PATHB_SSA_REFORM_CHECK=1 compares them).
  def self.render_form(fn)
    form = ["ssa-function", fn.name] + fn.header
    fn.blocks.keys.sort.each do |b|
      blk = fn.blocks[b]
      bb = ["bb", b]
      blk[:phis].each { |ph| bb << ["phi", ph.name, ph.type] + ph.inc.keys.sort.map { |p| [p, ph.inc[p]] } }
      blk[:instrs].each { |i| bb << i }
      t = blk[:term]
      bb << (t[0] == "switch" ? ["switch", t[1]] + t[2].map { |v, c| ["case", v, c] } + [["default", t[3]]] : t)
      form << bb
    end
    form
  end

  def self.atoms(x, out = [])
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

  def self.reverse_postorder(fn)
    seen = {}
    post = []
    stack = [0]   # (block, expanded) pairs, flat: no array per entry
    stack.push(false)
    until stack.empty?
      expanded = stack.pop
      b = stack.pop
      if expanded
        post << b
        next
      end
      next if seen[b]

      seen[b] = true
      stack.push(b)
      stack.push(true)
      succs(fn.blocks.fetch(b)[:term]).reverse_each do |s|
        next if seen[s]

        stack.push(s)
        stack.push(false)
      end
    end
    post.reverse
  end

  # Cooper, Harvey and Kennedy's iterative dominators over the reachable blocks.
  def self.idoms(fn, rpo)
    idx = {}
    i = 0
    while i < rpo.size
      idx[rpo[i]] = i
      i += 1
    end
    preds = Hash.new { |h, k| h[k] = [] }
    rpo.each { |b| succs(fn.blocks[b][:term]).uniq.each { |s| preds[s] << b } }
    idom = { 0 => 0 }
    intersect = lambda do |a, b|
      while a != b
        a = idom[a] while idx[a] > idx[b]
        b = idom[b] while idx[b] > idx[a]
      end
      a
    end
    changed = true
    while changed
      changed = false
      j = 1
      while j < rpo.size
        b = rpo[j]
        j += 1
        new_idom = nil
        preds[b].each do |p|
          next unless idom.key?(p)

          new_idom = new_idom.nil? ? p : intersect.(p, new_idom)
        end
        next if idom[b] == new_idom

        idom[b] = new_idom
        changed = true
      end
    end
    [preds, idom]
  end

  # Raises Fail unless every reachable block is well formed: each name defined once, each use dominated by its
  # definition (a phi argument by the end of its predecessor), phi arguments exactly one per predecessor.
  def self.verify(fn)
    rpo = reverse_postorder(fn)
    preds, idom = idoms(fn, rpo)
    # (a while loop: a return inside a block inside a lambda is not taken as the lambda's return by the compiled world)
    dominates = lambda do |a, b|
      found = nil
      while found.nil?
        if a == b then found = true
        elsif b.zero? then found = false
        else b = idom[b]
        end
      end
      found
    end
    params = fn.params[1..].filter_map { |p| p[1] if p.is_a?(Array) && reg?(p[1]) }
    defs = {}
    define = lambda do |name, b, k|
      raise Fail, "#{name} is defined twice" if defs.key?(name)

      defs[name] = [b, k]
    end
    rpo.each do |b|
      fn.blocks[b][:phis].each { |ph| define.(ph.name, b, -1) }
      fn.blocks[b][:instrs].each_with_index { |i, k| define.(i[1], b, k) if head(i) == "let" }
    end
    check = lambda do |a, b, k|
      next if params.include?(a)
      raise Fail, "#{a} is used in B#{b} but never defined" unless defs.key?(a)

      db, di = defs[a]
      ok = db == b ? di < k : dominates.(db, b)
      raise Fail, "#{a} (defined in B#{db}) does not dominate its use in B#{b}" unless ok
    end
    rpo.each do |b|
      blk = fn.blocks[b]
      sorted_preds = nil
      blk[:phis].each do |ph|
        sorted_preds ||= preds[b].sort
        unless ph.inc.keys.sort == sorted_preds
          raise Fail, "phi #{ph.name} in B#{b}: arguments from #{ph.inc.keys.sort}, predecessors #{preds[b].sort}"
        end

        ph.inc.each do |p, v|
          if v.is_a?(String)
            check.(v, p, INF) if v.start_with?("%")
          else
            atoms(v).each { |a| check.(a, p, INF) }
          end
        end
      end
      blk[:instrs].each_with_index do |i, k|
        atoms(head(i) == "let" ? i[2..] : i[1..]).each { |a| check.(a, b, k) }
      end
      atoms(blk[:term][1..]).each { |a| check.(a, b, blk[:instrs].size) }
    end
    fn
  end

  # ---- driver --------------------------------------------------------------------------------------------------

  def self.optimize_fn(fn, iters: 8, nodes: 2000, cost: :nodes, passes: Optimizer::PASSES, check: false)
    do_verify = check || ENV["PATHB_EGRAPH_VERIFY"] == "1"
    verify(fn) if do_verify
    opt = Optimizer.new(fn, iters: iters, nodes: nodes, cost: cost)
    out = opt.run(passes: passes, check: check)
    verify(out) if do_verify
    [out, opt.stats]
  end

  # Optimizes every ssa-function of a module text; other forms are printed unchanged.
  def self.optimize_module(text, dispatch: false, **opts)
    optimize_forms(read_forms(text), dispatch: dispatch, **opts)
  end

  # The same for the module's forms, already read (scripts/pathb-ssa-build holds them: no second read of the text).
  def self.optimize_forms(forms, dispatch: false, **opts)
    stats = Hash.new(0)
    lines = forms.map do |form|
      next sx(form) unless head(form) == "ssa-function"

      out, st = optimize_fn(parse_fn(form), **opts)
      out = dispatch_structurize(out) || out if dispatch # nil: the function has no dispatch form, keep it
      st.each { |k, v| stats[k] += v }
      render(out)
    end
    [lines.join("\n"), stats]
  end

  # The interpreter of pathb-ssa.rb, with the shifts added here: pathb-ssa.rb's Machine does not model cshl and
  # cshr (docs/notes/pathb-stage2.md section 4). cshl and cshr trap unless 0 <= count < the bit width of the type;
  # cshl shifts the two's complement pattern and wraps to the type, cshr is arithmetic for signed types and logical
  # for unsigned ones (a canonical unsigned value is never negative, so Ruby's >> is the logical shift).
  class CheckedMachine < Machine
    private

    def eval_rv(f)
      return super unless %w[cshl cshr].include?(head(f))

      w, = int_info(f[1])
      a = val(f[2])
      n = val(f[3])
      raise Trap, "shift count #{n} of #{w} bits" unless n >= 0 && n < w

      canon(head(f) == "cshl" ? a << n : a >> n, f[1])
    end
  end

  # Runs `main`-like function fn on integer arguments in the interpreter; returns the value or "trap". budget: nil, or
  # the step budget of the run (Machine#initialize); a run over it raises StepLimit (an Unsupported).
  def self.run(efn, args, budget: nil)
    fn = Fn.new(efn.name, efn.ret, efn.params, efn.header, [])
    CheckedMachine.new(fn, args, nil, budget: budget).run_ssa(efn.blocks)
  rescue Trap
    "trap"
  end

  # Number of `let`s in a function, and how many of them are pure (removable when unused).
  def self.let_counts(efn)
    n = 0
    pure_n = 0
    efn.blocks.each_value do |b|
      b[:instrs].each do |i|
        next unless head(i) == "let"

        n += 1
        pure_n += 1 if pure_rv?(i[3])
      end
    end
    [n, pure_n]
  end

  # ---- the optimizer: one e-graph per basic block --------------------------------------------------------------

  class Optimizer
    attr_reader :stats

    # The cost model of extraction (docs/notes/pathb-egraph.md, "Cost model"): :nodes counts every operation as 1 and a
    # constant as 0; :weighted charges the operations in WEIGHTS their weight, and a constant that does not fit a 12-bit
    # immediate 1. Ties still go to the node created first, under either model.
    COST_MODELS = %i[nodes weighted].freeze
    WEIGHTS = { "wmul" => 3, "fmul" => 3, "fdiv" => 8 }.freeze

    def initialize(fn, iters:, nodes:, cost: :nodes)
      raise ArgumentError, "cost model #{cost.inspect} (one of #{COST_MODELS.join(', ')})" unless COST_MODELS.include?(cost)
      @fn = fn
      @cost = cost
      @max_iters = iters
      @max_nodes = nodes
      @types = {}
      fn.params[1..].each { |p| @types[p[1]] = p[3] }
      @subst = {}      # a dropped let => the operand that replaces it (global; registers are unique)
      @subst_applied = 0   # the size of @subst when apply_subst last ran
      @fresh = 0
      @stats = Hash.new(0)
      @read_slots = {}  # slot keys that some instruction reads or takes the address of (see dead_stores)
      @safe_checked = {} # checked let registers proven non-trapping by interval analysis
      @def_expr = {}    # register => RHS of its defining let (for cross-block branch fact extraction)
      fn.blocks.each_value do |blk|
        blk[:phis].each { |ph| @types[ph.name] = ph.type }
        blk[:instrs].each do |i|
          collect_slot_reads(i, @read_slots)
          if head(i) == "let"
            @types[i[1]] = i[2]
            @def_expr[i[1]] = i[3]
          end
        end
      end
      analyze_addresses
      reset_egraph
    end

    def reset_egraph
      @n = 0        # nodes, and so classes: node N is made with class N
      @nop = []     # node => its operator's number (OP_IDS)
      @nty = []     # its type's number (TYPE_IDS); a class has the type of its nodes
      @nkn = []     # how many operands it has: @nk0, @nk1, and all of them in @nkids when there are more than two
      @nk0 = []
      @nk1 = []
      @nkids = []
      @na0 = []     # the type its first literal names, or -1
      @nargs = []   # its literals and operands in order (an operand is its index), or nil: the type @na0, then the operands
      @noff = []    # an `offset`'s constant, or nil
      @nsite = []   # a checked operation's site (build_checked), or nil
      @nstat = []   # the number of the part of its key that does not change: operator, type, literals (stat_id)
      @mnext = []   # the next node of its class, or -1. The first node of class C is node C (a merge keeps the lower number)
      @parent = []
      @mtail = []   # class => its last node
      @cval = []    # class => its constant value, or nil
      @ivlo = []    # class => its interval, or nil
      @ivhi = []
      @kbz = []     # class => its bits known to be zero, and one; or nil
      @kbo = []
      @nonnull = []
      @bound = []   # class => the register that holds its value here, or nil
      @bgen = []    # class => the generation (@gen) of the two below (best)
      @bcost = []
      @bnode = []
      @gen = 0
      @stat_ids ||= {}
      @const_ids ||= {}
      @text_ids ||= {}
      @nstats ||= 0
      @memo = {}    # key (kids_key) => node
      @rc = {}      # register => class
      @opaque = {}
      @checked = {}
      @trail = []   # what to undo at the end of a scope: a kind and three values each (pop_scope)
      @scope_node_mark = 0
      @merged_old = false
      @dirty = false         # whether this scope merged classes since its last rebuild
      @outer_dirty = false   # whether an enclosing one did (a rebuild of this scope's nodes alone leaves that)
      @rc_new = nil          # the registers set_rc added since block_inner's facts, or nil
    end

    def push_scope
      mark = [@n, @trail.size, @scope_node_mark, @merged_old, @dirty, @outer_dirty]
      @scope_node_mark = @n
      @merged_old = false
      @outer_dirty = true if @dirty
      @dirty = false
      mark
    end

    UNDO_PARENT = 0
    UNDO_MEMBERS = 1
    UNDO_CVAL = 2
    UNDO_IV = 3
    UNDO_KB = 4
    UNDO_NONNULL = 5
    UNDO_BOUND = 6
    UNDO_RC = 7
    UNDO_MEMO_KEY = 8
    UNDO_MEMO = 9

    def undo(kind, a, b, c)
      @trail << kind
      @trail << a
      @trail << b
      @trail << c
    end

    # The classes made since the mark need no undoing: a new node sets all of its columns (new_node).
    def pop_scope(mark)
      trail_mark = mark[1]
      i = @trail.size
      while i > trail_mark
        i -= 4
        kind = @trail[i]
        a = @trail[i + 1]
        b = @trail[i + 2]
        if kind == UNDO_MEMO_KEY then @memo.delete(a)
        elsif kind == UNDO_RC
          if b then @rc[a] = b
          else @rc.delete(a)
          end
        elsif kind == UNDO_BOUND then @bound[a] = b
        elsif kind == UNDO_PARENT then @parent[a] = b
        elsif kind == UNDO_MEMBERS
          @mtail[a] = b
          @mnext[b] = -1
        elsif kind == UNDO_IV
          @ivlo[a] = b
          @ivhi[a] = @trail[i + 3]
        elsif kind == UNDO_KB
          @kbz[a] = b
          @kbo[a] = @trail[i + 3]
        elsif kind == UNDO_CVAL then @cval[a] = nil
        elsif kind == UNDO_NONNULL then @nonnull[a] = b
        else @memo = a
        end
      end
      @trail.slice!(trail_mark..-1) if @trail.size > trail_mark
      @n = mark[0]
      @scope_node_mark = mark[2]
      @merged_old = mark[3]
      @dirty = mark[4]
      @outer_dirty = mark[5]
    end

    def set_rc(r, c)
      old = @rc[r]
      return if old == c

      undo(UNDO_RC, r, old, nil)
      @rc_new[r] = true if @rc_new && old.nil?
      @rc[r] = c
    end

    def set_bound(c, r)
      undo(UNDO_BOUND, c, @bound[c], nil) if c < @scope_node_mark && @bound[c] != r
      @bound[c] = r
    end

    # The global passes that run after the per-block e-graphs, in this order. Each one takes the blocks and changes them
    # in place. PathbEgraph.optimize_fn can run another list (passes:), and can verify the form after each pass (check:).
    PASSES = %i[cse_dominator apply_subst hoist_invariants fold_control dce].freeze
    KEEPS_LETS = { cse_dominator: true, apply_subst: true, hoist_invariants: true }.freeze

    def run(passes: PASSES, check: false)
      before = PathbEgraph.let_counts(@fn)
      out = {}
      # Reverse postorder: a dominator is processed before the blocks it dominates, so a register it replaced
      # is already known (see reg_class).
      rpo = PathbEgraph.reverse_postorder(@fn)
      preds, idom = PathbEgraph.idoms(@fn, rpo)
      children = Hash.new { |h, k| h[k] = [] }
      rpo.drop(1).each { |b| children[idom[b]] << b }
      @cfg = [rpo, preds, idom, children]
      reset_egraph
      @mem_out = {}
      @block_facts = { 0 => [] }
      @edge_facts = {}
      @block_ivs = { 0 => {} }
      @edge_ivs = {}
      @block_nonnull = { 0 => [] }
      @edge_nonnull = {}
      @edge_local_subst = {}
      @pred_state = {}
      @need_snapshot = {}
      @seeded = {}   # block => whether the e-graph holds its facts (@block_facts, @block_ivs and @block_nonnull) at its end
      # Only a join whose predecessors all come before it can use their states (visit_dom).
      order = {}
      stack = [0]
      until stack.empty?
        b = stack.pop
        order[b] = order.size
        children[b].reverse_each { |c| stack << c }
      end
      preds.each do |b, plist|
        next if plist.size < 2 || plist.size > 8 || !order.key?(b)
        next unless plist.all? { |p| order.key?(p) && order[p] < order[b] }

        plist.each { |p| @need_snapshot[p] = true }
      end
      visit_dom(0, preds, idom, children, out)
      unless @edge_local_subst.empty?
        out.each_value do |blk|
          blk[:phis].each do |ph|
            ph.inc.each do |p, v|
              lsub = @edge_local_subst[p]
              next unless lsub && !lsub.empty?

              nv = v.is_a?(String) ? lsub.fetch(v, v) : subst_with(v, lsub)
              ph.inc[p] = nv unless nv.equal?(v)
            end
          end
        end
      end
      lets = lets_of(out)
      passes.each do |name|
        send(name, out)
        # Lets a pass removed, per pass: the statistics say what each one does.
        left = KEEPS_LETS.key?(name) ? lets : lets_of(out)
        @stats[:"removed_#{name}"] += lets - left
        lets = left
        verify_after(name, out) if check
      end
      efn = EFn.new(@fn.name, @fn.ret, @fn.params, @fn.header, out)
      after = PathbEgraph.let_counts(efn)
      @stats[:functions] += 1
      @stats[:blocks] += out.size
      @stats[:lets_before] += before[0]
      @stats[:pure_before] += before[1]
      @stats[:lets_after] += after[0]
      @stats[:pure_after] += after[1]
      efn
    end

    private

    def lets_of(out) = PathbEgraph.let_counts(EFn.new(@fn.name, @fn.ret, @fn.params, @fn.header, out))[0]

    # The form after a pass must be well formed (PathbEgraph.verify). A failure names the pass that made it. cse_dominator
    # only records its replacements (@subst), and the uses are rewritten by apply_subst: its output is not a form yet,
    # so it is checked from apply_subst on.
    def verify_after(name, out)
      return if name == :cse_dominator

      PathbEgraph.verify(EFn.new(@fn.name, @fn.ret, @fn.params, @fn.header, out))
    rescue Fail => e
      raise Fail, "after pass #{name}: #{e.message}"
    end

    # The walk over the dominator tree from ROOT: each block before its children, in order, with the scope of what it learned
    # open while they are visited. An explicit stack rather than a recursion: the tree of a long straight-line function is
    # thousands of blocks deep, past the interpreter's call limit.
    def visit_dom(root, preds, idom, children, out)
      blocks = [root]
      marks = [enter_block(root, preds, idom, out)]
      nexts = [0]
      until blocks.empty?
        c = children[blocks.last][nexts.last]
        if c
          nexts[-1] += 1
          blocks << c
          marks << enter_block(c, preds, idom, out)
          nexts << 0
        else
          blocks.pop
          nexts.pop
          pop_scope(marks.pop)
        end
      end
    end

    # Block B of the walk; the mark of the scope that it opens.
    def enter_block(b, preds, idom, out)
      mark = push_scope
      inherited = preds[b].size == 1 ? @mem_out[preds[b][0]] : merged_memory(preds[b])
      facts = if b == 0
                []
              elsif preds[b].size == 1
                p = preds[b][0]
                (@block_facts[p] || []) + (@edge_facts[[p, b]] || [])
              else
                @block_facts[idom[b]] || []
              end
      ivs = if b == 0
              {}
            elsif preds[b].size == 1
              p = preds[b][0]
              merge_iv_maps(@block_ivs[p], @edge_ivs[[p, b]])
            else
              @block_ivs[idom[b]] || {}
            end
      @block_facts[b] = facts
      @block_ivs[b] = ivs
      nn = if b == 0
             []
           elsif preds[b].size == 1
             p = preds[b][0]
             (@block_nonnull[p] || []) + (@edge_nonnull[[p, b]] || [])
           else
             @block_nonnull[idom[b]] || []
           end
      @block_nonnull[b] = nn
      join_preds_list = preds[b].size > 1 && preds[b].size <= 8 && @rc.size <= 256 &&
                        preds[b].all? { |p| @pred_state.key?(p) } ? preds[b] : nil
      # The scope of the block whose facts these begin with encloses this one: what it did with them still holds.
      from = b == 0 ? nil : (preds[b].size == 1 ? preds[b][0] : idom[b])
      from = nil unless @seeded[from]
      out[b] = block(@fn.blocks[b], inherited, facts, ivs, nn, b, join_preds_list, from)
      @mem_out[b] = @mem
      record_edge_facts(b, out[b][:term])
      snapshot_pred(b) if @need_snapshot[b] && @rc.size <= 256
      mark
    end

    # What the blocks after a join need of predecessor B: the class of each register known at its end, and the classes' columns
    # up to there (copies of whole arrays, much cheaper than a row for each register).
    PRED_RC = 0
    PRED_PARENT = 1
    PRED_TYPE = 2
    PRED_VALUE = 3
    PRED_LO = 4
    PRED_HI = 5
    PRED_ZERO = 6
    PRED_ONE = 7
    PRED_NONNULL = 8

    def snapshot_pred(b)
      n = @n
      @pred_state[b] = [@rc.dup, @parent[0, n], @nty[0, n], @cval[0, n], @ivlo[0, n], @ivhi[0, n], @kbz[0, n], @kbo[0, n],
                        @nonnull[0, n]]
    end

    # The class of register R in the state S of a predecessor, or nil.
    def pred_class(s, r)
      c = s[PRED_RC][r]
      return nil unless c

      up = s[PRED_PARENT]
      p = up[c]
      while p != c
        c = p
        p = up[c]
      end
      c
    end

    def join_preds(plist)
      states = plist.map { |p| @pred_state[p] }
      first = states[0]
      np = states.size
      merged = false
      values = first[PRED_VALUE]
      first[PRED_RC].each_key do |r|
        next unless @rc.key?(r)

        i = pred_class(first, r)
        v = values[i]
        next if v.nil?

        t = first[PRED_TYPE][i]
        same = true
        p = 1
        while p < np
          s = states[p]
          j = pred_class(s, r)
          unless j && s[PRED_TYPE][j] == t && s[PRED_VALUE][j] == v
            same = false
            break
          end
          p += 1
        end
        next unless same

        c1 = find(@rc[r])
        c2 = find(const_class(t, v))
        next if c1 == c2 || (!@cval[c1].nil? && @cval[c1] != v)

        merged = true if merge(c1, c2)
      end
      # the registers known here and in every predecessor, each with its class in each of them
      regs = []
      rows = []
      groups = {}   # the classes in the predecessors => the registers that have them
      @rc.each_key do |r|
        sig = []
        states.each do |s|
          j = pred_class(s, r)
          break unless j

          sig << j
        end
        next if sig.size < np

        regs << r
        p = 0
        while p < np
          rows << sig[p]
          p += 1
        end
        key = np == 2 && sig[0] < 1_048_576 && sig[1] < 1_048_576 ? sig[0] * 1_048_576 + sig[1] : sig
        g = groups[key]
        if g then g << r
        else groups[key] = [r]
        end
      end
      groups.each_value do |rs|
        next if rs.size < 2

        c0 = find(@rc[rs[0]])
        k = 1
        while k < rs.size
          cr = find(@rc[rs[k]])
          k += 1
          next if cr == c0
          next unless @nty[c0] == @nty[cr]
          next if !@cval[c0].nil? && !@cval[cr].nil? && @cval[c0] != @cval[cr]

          merged = true if merge(c0, cr)
        end
      end
      n = regs.size
      k = 0
      while k < n
        lo = first[PRED_LO][rows[k * np]]
        unless lo.nil?
          hi = first[PRED_HI][rows[k * np]]
          p = 1
          while p < np
            s = states[p]
            j = rows[k * np + p]
            l = s[PRED_LO][j]
            break if l.nil?

            lo = l if l < lo
            h = s[PRED_HI][j]
            hi = h if h > hi
            p += 1
          end
          refine_iv(find(@rc[regs[k]]), lo, hi) if p == np
        end
        k += 1
      end
      k = 0
      while k < n
        z = first[PRED_ZERO][rows[k * np]]
        unless z.nil?
          o = first[PRED_ONE][rows[k * np]]
          p = 1
          while p < np
            s = states[p]
            j = rows[k * np + p]
            z1 = s[PRED_ZERO][j]
            break if z1.nil?

            z &= z1
            o &= s[PRED_ONE][j]
            break if z == 0 && o == 0

            p += 1
          end
          refine_kb(find(@rc[regs[k]]), z, o) if p == np
        end
        k += 1
      end
      k = 0
      while k < n
        p = 0
        while p < np
          break unless states[p][PRED_NONNULL][rows[k * np + p]]

          p += 1
        end
        mark_nonnull(@rc[regs[k]]) if p == np
        k += 1
      end
      rebuild if merged
    end

    # ---- per block ---------------------------------------------------------------------------------------------

    class Contradiction < StandardError; end

    def block(blk, inherited = nil, facts = [], ivs = {}, nn = [], blk_id = nil, join_plist = nil, from = nil)
      mark = push_scope
      begin
        @in_contextual_scope = !facts.empty? || !ivs.empty? || !nn.empty? || !join_plist.nil?
        res = block_inner(blk, inherited, facts, ivs, nn, blk_id, join_plist, from)
        @in_contextual_scope = false
        @seeded[blk_id] = true
        res
      rescue Contradiction
        @in_contextual_scope = false
        pop_scope(mark)
        block_inner(blk, inherited, [], {}, [], blk_id, nil, nil)
      end
    end

    def block_inner(blk, inherited, facts, ivs, nn, blk_id, join_plist, from)
      @out = []
      @cap = nil
      @mem = {}        # slot key => the value the slot holds here (MEM_TYPE and the rest, see "Memory")
      inherit_memory(inherited) if inherited
      dead = dead_stores(blk[:instrs])
      @stats[:stores_removed] += dead.size
      blk[:phis].each { |ph| set_rc(ph.name, leaf(ph.name)) }
      join_preds(join_plist) if join_plist
      # FROM: the block whose facts these begin with, when the e-graph has those already
      seed_facts(facts, from ? @block_facts[from].size : 0) unless facts.empty?
      seed_ivs(ivs, from ? @block_ivs[from] : nil) unless ivs.empty?
      seed_nonnull(nn, from ? @block_nonnull[from].size : 0) unless nn.empty?
      @rc_new = facts.empty? ? nil : {}
      blk[:instrs].each do |i|
        memory_step(i)
        classify(i) if head(i) == "let"
      end
      saturate
      local_subst = build_local_subst(facts)
      @rc_new = nil
      @gen += 1
      local_nonnull = {}
      local_bounds = {}
      post_nonnull = []
      post_bounds = []
      blk[:instrs].each_with_index do |ins, idx|
        next if dead[idx]

        unless head(ins) == "let"
          rew = subst_with(subst_deep(ins), local_subst)
          if head(rew) == "nonnull" && rew.size == 2
            op = rew[1]
            c = reg?(op) && @rc.key?(op) ? find(@rc[op]) : nil
            if always_nonnull_op?(op) || (c && (@nonnull[c] || local_nonnull[c]))
              @stats[:nonnull_removed] += 1
              next
            end
            @out << rew
            if reg?(op) && @types.key?(op)
              c ||= find(operand_class(op))
              local_nonnull[c] = true
              post_nonnull << c
            end
            next
          elsif head(rew) == "bounds" && rew.size == 3
            idx_op = rew[1]
            lim = literal_int(rew[2].to_s)
            if lim && lim > 0
              cv = const_int(idx_op)
              if cv && cv >= 0 && cv < lim
                @stats[:bounds_removed] += 1
                next
              elsif reg?(idx_op) && @types.key?(idx_op)
                c = find(operand_class(idx_op))
                lb = local_bounds[c]
                if (class_iv?(c) && @lo >= 0 && @hi < lim) || (lb && lb <= lim)
                  @stats[:bounds_removed] += 1
                  next
                end
                @out << rew
                local_bounds[c] = lim if !lb || lim < lb
                post_bounds << [c, lim - 1]
                next
              end
            end
          end
          @out << rew
          next
        end
        r, t, rv = ins[1], ins[2], ins[3]
        c = find(@rc[r])
        # A checked let that is neither folded nor available here is emitted as it was written: it stays where it
        # is, and only its operands are rewritten.
        if @opaque[r] || (@checked[r] && @cval[c].nil? && !@bound[c])
          @out << ["let", r, t, subst_with(subst_deep(rv), local_subst)]
          set_bound(c, r)
        else
          ensure_let(r, c)
        end
      end
      post_nonnull.each do |c|
        fc = find(c)
        mark_nonnull(fc) unless @cval[fc] == 0
      end
      post_bounds.each { |c, hi| refine_iv(find(c), 0, hi) }
      term = subst_with(subst_deep(blk[:term]), local_subst)
      @edge_local_subst[blk_id] = local_subst if blk_id && !local_subst.empty?
      # The phis are copies: the control-flow pass changes them, and the input function may be optimized again.
      { phis: blk[:phis].map { |ph| Phi.new(ph.var, ph.name, ph.type, ph.inc.dup) }, instrs: @out, term: term }
    end

    def always_nonnull_op?(op)
      return true if op.is_a?(Ref) && op.sigil == "$"
      return true if reg?(op) && addr_root(op)
      return false unless op.is_a?(Array)

      case head(op)
      when "addr" then op[1].is_a?(Ref) && op[1].sigil == "$"
      when "offset", "index" then always_nonnull_op?(op[1])
      when "bitcast" then always_nonnull_op?(op[2])
      else false
      end
    end

    def mark_nonnull(c)
      c = find(c)
      return if @nonnull[c]

      if @cval[c] == 0
        raise Contradiction if @in_contextual_scope

        return
      end
      undo(UNDO_NONNULL, c, false, nil) if c < @scope_node_mark
      @nonnull[c] = true
      @changed = true
    end

    def seed_nonnull(nn, i)
      while i < nn.size
        r = nn[i]
        i += 1
        next unless reg?(r) && @types.key?(r)

        mark_nonnull(operand_class(r))
      end
    end

    def seed_facts(facts, i)
      merged = false
      while i < facts.size
        lhs, rhs = facts[i]
        i += 1
        next unless reg?(lhs) && @types.key?(lhs)

        c1 = find(operand_class(lhs))
        c2 = if rhs.is_a?(Array)
               find(const_class(PathbEgraph.type_id(rhs[0]), rhs[1]))
             elsif reg?(rhs) && @types.key?(rhs)
               find(operand_class(rhs))
             end
        next unless c2 && c1 != c2
        next unless @nty[c1] == @nty[c2]
        next if !@cval[c1].nil? && !@cval[c2].nil? && @cval[c1] != @cval[c2]

        merged = true if merge(c1, c2)
      end
      rebuild if merged
    end

    # (A register can stand for another only when it was known before the block's instructions: @rc_new has the others.)
    def build_local_subst(facts)
      return {} if facts.empty?

      lsub = {}
      facts.each do |lhs, rhs|
        [lhs, rhs].each do |r|
          next unless r.is_a?(String) && reg?(r) && @rc.key?(r)

          c = find(@rc[r])
          if !@cval[c].nil?
            lsub[r] = const_op(TYPE_FORM[@nty[c]], @cval[c])
          elsif @bound[c] && @bound[c] != r && @rc.key?(@bound[c]) && !@rc_new.key?(@bound[c])
            lsub[r] = @bound[c]
          end
        end
      end
      lsub
    end

    # x with lsub applied; x itself (not a copy) when nothing in it is replaced.
    def subst_with(x, lsub)
      return x if lsub.empty?

      case x
      when Array
        y = nil
        k = 0
        while k < x.size
          e = x[k]
          m = subst_with(e, lsub)
          unless m.equal?(e)
            y ||= x.dup
            y[k] = m
          end
          k += 1
        end
        y || x
      when String then lsub.fetch(x, x)
      else x
      end
    end

    def record_edge_facts(b, term)
      case term[0]
      when "condbr"
        cond, t_arm, f_arm = term[1], term[2], term[3]
        return if t_arm == f_arm || !reg?(cond)

        t_facts = []
        f_facts = []
        t_nn = []
        f_nn = []
        cty = @types[cond]
        t_facts << [cond, ["bool", 1]] if cty == "bool"
        f_facts << [cond, [cty, 0]] if cty == "bool" || int_ty?(cty)
        if ptr_ty?(cty)
          t_nn << cond
          f_facts << [cond, [cty, 0]]
        end
        if (def_rv = @def_expr[cond]) && def_rv.is_a?(Array)
          op = head(def_rv)
          if (op == "eq" || op == "ne") && def_rv.size == 4 && (int_ty?(def_rv[1]) || def_rv[1] == "bool")
            eq_fact = extract_eq_fact(def_rv[1], resolve(def_rv[2]), resolve(def_rv[3]))
            if eq_fact
              (op == "eq" ? t_facts : f_facts) << eq_fact
            end
          elsif (op == "eq" || op == "ne") && def_rv.size == 4 && ptr_ty?(def_rv[1])
            pty = def_rv[1]
            pa = resolve(def_rv[2])
            pb = resolve(def_rv[3])
            p_reg = if reg?(pa) && const_value(pty, pb) == [pty, 0]
                      pa
                    elsif reg?(pb) && const_value(pty, pa) == [pty, 0]
                      pb
                    end
            if p_reg
              if op == "eq"
                t_facts << [p_reg, [pty, 0]]
                f_nn << p_reg
              else
                t_nn << p_reg
                f_facts << [p_reg, [pty, 0]]
              end
            end
          elsif %w[lt.s le.s lt.u le.u].include?(op) && def_rv.size == 4 && int_ty?(def_rv[1])
            record_cmp_ivs(b, op, def_rv[1], resolve(def_rv[2]), resolve(def_rv[3]), t_arm, f_arm)
          end
        end
        @edge_facts[[b, t_arm]] = t_facts unless t_facts.empty?
        @edge_facts[[b, f_arm]] = f_facts unless f_facts.empty?
        @edge_nonnull[[b, t_arm]] = t_nn unless t_nn.empty?
        @edge_nonnull[[b, f_arm]] = f_nn unless f_nn.empty?
      when "switch"
        op, cases, dflt = term[1], term[2], term[3]
        return unless reg?(op) && (int_ty?(@types[op]) || @types[op] == "bool")

        counts = Hash.new(0)
        cases.each { |_v, tgt| counts[tgt] += 1 }
        counts[dflt] += 1
        ty = @types[op]
        cases.each do |v, tgt|
          next unless counts[tgt] == 1 && tgt != dflt

          @edge_facts[[b, tgt]] = [[op, [ty, canon(v, ty)]]]
        end
      end
    end

    def extract_eq_fact(ty, a, b)
      if reg?(a) && reg?(b)
        [a, b]
      elsif reg?(a) && (cv = const_value(ty, b))
        [a, cv]
      elsif reg?(b) && (cv = const_value(ty, a))
        [b, cv]
      end
    end

    def int_bounds(ty)
      return nil unless int_ty?(ty)

      w, signed = INT_TYPES[ty]
      return nil if w > 32

      if signed
        h = 1 << (w - 1)
        [-h, h - 1]
      else
        [0, (1 << w) - 1]
      end
    end

    def merge_iv_maps(base, extra)
      out = base ? base.dup : {}
      return out unless extra

      extra.each do |r, pair|
        if out.key?(r)
          lo = out[r][0] > pair[0] ? out[r][0] : pair[0]
          hi = out[r][1] < pair[1] ? out[r][1] : pair[1]
          out[r] = [lo, hi] if lo <= hi
        else
          out[r] = pair
        end
      end
      out
    end

    def operand_iv_in_block(ty, x)
      if (cv = const_value(ty, x))
        [cv[1], cv[1]]
      elsif reg?(x) && @rc.key?(x) && class_iv?(@rc[x])
        [@lo, @hi]
      end
    end

    def record_cmp_ivs(b, op, ty, a, b_op, t_arm, f_arm)
      signed_op = op == "lt.s" || op == "le.s"
      return unless INT_TYPES[ty][1] == signed_op

      bnds = int_bounds(ty)
      return unless bnds

      t_ivs = {}
      f_ivs = {}
      strict = op == "lt.s" || op == "lt.u"
      if reg?(a) && (biv = operand_iv_in_block(ty, b_op))
        t_hi = strict ? biv[1] - 1 : biv[1]
        f_lo = strict ? biv[0] : biv[0] + 1
        t_ivs[a] = [bnds[0], t_hi] if t_hi >= bnds[0] && t_hi < bnds[1]
        f_ivs[a] = [f_lo, bnds[1]] if f_lo > bnds[0] && f_lo <= bnds[1]
      end
      if reg?(b_op) && (aiv = operand_iv_in_block(ty, a))
        t_lo = strict ? aiv[0] + 1 : aiv[0]
        f_hi = strict ? aiv[1] : aiv[1] - 1
        t_ivs[b_op] = [t_lo, bnds[1]] if t_lo > bnds[0] && t_lo <= bnds[1]
        f_ivs[b_op] = [bnds[0], f_hi] if f_hi >= bnds[0] && f_hi < bnds[1]
      end
      @edge_ivs[[b, t_arm]] = merge_iv_maps(@edge_ivs[[b, t_arm]], t_ivs) unless t_ivs.empty?
      @edge_ivs[[b, f_arm]] = merge_iv_maps(@edge_ivs[[b, f_arm]], f_ivs) unless f_ivs.empty?
    end

    # DONE: the intervals the e-graph has already, or nil
    def seed_ivs(ivs, done)
      ivs.each do |r, pair|
        next if done && done[r].equal?(pair)
        next unless reg?(r) && @types.key?(r)

        c = find(operand_class(r))
        refine_iv(c, pair[0], pair[1])
      end
      rebuild
    end

    # Whether an interval is known for class C (its constant, a refined one, or its type's): @lo and @hi are it.
    def class_iv?(c)
      c = find(c)
      v = @cval[c]
      unless v.nil?
        @lo = v
        @hi = v
        return true
      end
      @lo = @ivlo[c]
      if @lo.nil?
        t = @nty[c]
        @lo = TYPE_LO[t]
        @hi = TYPE_HI[t]
        return !@lo.nil?
      end
      @hi = @ivhi[c]
      true
    end

    def refine_iv(c, lo, hi)
      c = find(c)
      t = @nty[c]
      tlo = TYPE_LO[t]
      return if tlo.nil?

      lo = tlo if lo < tlo
      hi = TYPE_HI[t] if hi > TYPE_HI[t]
      return if lo > hi

      old_lo = @ivlo[c]
      unless old_lo.nil?
        old_hi = @ivhi[c]
        lo = old_lo if old_lo > lo
        hi = old_hi if old_hi < hi
        return if lo > hi
        return if old_lo == lo && old_hi == hi
      end
      undo(UNDO_IV, c, old_lo, old_hi) if c < @scope_node_mark
      @ivlo[c] = lo
      @ivhi[c] = hi
      @changed = true
      @merged_old = true if c < @scope_node_mark
      merge_const(c, t, lo) if lo == hi && @cval[c].nil?
    end

    # Adds the let's value to the e-graph: a register copy shares its operand's class, a constant or a pure
    # operation becomes a node, anything else (loads, calls, checked ops) is an opaque class of its own.
    def classify(ins)
      r, t, rv = ins[1], ins[2], ins[3]
      k = plain_slot_load(rv)
      return classify_slot_load(r, t, k) if k

      c = nil
      if reg?(rv)
        c = operand_class(rv)
      elsif (cv = const_value(t, rv))
        c = const_class(PathbEgraph.type_id(cv[0]), cv[1])
      elsif rv.is_a?(Array) && PURE_OP.key?(head(rv)) && !NOT_CSE_OP.key?(head(rv))
        c = build_node(t, rv)
      elsif (c = build_checked(r, t, rv))
        @checked[r] = true
      end
      unless c
        c = new_node(OP_OPAQUE, PathbEgraph.type_id(t))
        @opaque[r] = true
      end
      set_rc(r, c)
      mark_nonnull(c) if always_nonnull_op?(r) || always_nonnull_op?(rv)
    end

    # The class of an operand that a node can have, a register or a constant, or nil.
    def kid_class(x)
      return x.start_with?("%") ? operand_class(x) : nil if x.is_a?(String)
      return nil unless x.is_a?(Array) && (x[0] == "const" || x[0] == "null")

      cv = const_value(x[1], x)
      cv && const_class(PathbEgraph.type_id(cv[0]), cv[1])
    end

    def build_node(t, rv)
      n_rv = rv.size
      if (n_rv == 4 || n_rv == 3) && (t1 = rv[1]) && (t1.is_a?(String) || (t1.is_a?(Array) && TYPE_HEAD_SET.key?(head(t1))))
        k0 = kid_class(rv[2])
        if k0
          if n_rv == 3
            op = PathbEgraph.op_id(rv[0])
            tid = PathbEgraph.type_id(t)
            a0 = PathbEgraph.type_id(t1)
            return hashcons(op, tid, 1, k0, 0, nil, a0, nil, stat_id(op, tid, a0 * 8 + 1))
          elsif (k1 = kid_class(rv[3]))
            op = PathbEgraph.op_id(rv[0])
            tid = PathbEgraph.type_id(t)
            a0 = PathbEgraph.type_id(t1)
            return hashcons(op, tid, 2, k0, k1, nil, a0, nil, stat_id(op, tid, a0 * 8 + 2))
          end
        end
      end
      args = []
      kids = []
      i = 1
      while i < n_rv
        x = rv[i]
        i += 1
        k = kid_class(x)
        if k
          args << kids.size
          kids << k
        elsif x.is_a?(String) || (x.is_a?(Array) && TYPE_HEAD_SET.key?(head(x)))
          args << x
        else
          return nil
        end
      end
      op = PathbEgraph.op_id(rv[0])
      tid = PathbEgraph.type_id(t)
      n = kids.size
      a0 = args.empty? || args[0].is_a?(Integer) ? -1 : PathbEgraph.type_id(args[0])
      if a0 >= 0 && args.size == n + 1 && n <= 3
        args = nil
        shape = a0 * 8 + n
      elsif (n == 1 || n == 2) && args.size == n + 1 && args[n].is_a?(String)   # (offset P K), (index P I SIZE)
        shape = text_id(args[n]) * 8 + 7 - n
      else
        shape = text_id(args.map { |a| a.is_a?(Integer) ? "#k#{a}" : sx(a) }.join(" ")) * 8 + 7
      end
      hashcons(op, tid, n, n > 0 ? kids[0] : 0, n > 1 ? kids[1] : 0, n > 2 ? kids : nil, a0, args, stat_id(op, tid, shape))
    end

    def text_id(s) = @text_ids[s] ||= @text_ids.size

    # A node for a checked operation `(OP T A B)` on integer type T with register or constant operands. The site
    # (the let's register) is part of the node, so two checked lets never share a class by hash-consing: a trap is then
    # never moved to, or shared with, another place. Returns nil when not applicable.
    def build_checked(r, t, rv)
      return nil unless rv.is_a?(Array) && CHECKED_OP.key?(head(rv)) && rv.size == 4 && rv[1] == t
      return nil unless int_ty?(t) && t != "bool"
      return nil unless rv[2..3].all? { |x| reg?(x) || const_operand?(x) }

      k0 = operand_class(rv[2])
      k1 = operand_class(rv[3])
      tid = PathbEgraph.type_id(t)
      c = new_node(PathbEgraph.op_id(rv[0]), tid)
      @nkn[c] = 2
      @nk0[c] = k0
      @nk1[c] = k1
      @na0[c] = tid
      @nsite[c] = r
      c
    end

    def operand_class(x)
      if reg?(x)
        c = @rc[x]
        return c if c

        c = reg_class(x)
        set_rc(x, c)
        return c
      end

      cv = const_value(x[1], x)
      const_class(PathbEgraph.type_id(cv[0]), cv[1])
    end

    # A register from another block is a leaf. If a dominating block replaced it by a constant or by another
    # register (@subst), the leaf is that constant or register, so its identities are seen here too.
    def reg_class(x)
      s = resolve(x)
      return leaf(x) if s == x
      return operand_class(s) if reg?(s)

      cv = const_value(s[1], s)
      const_class(PathbEgraph.type_id(cv[0]), cv[1])
    end

    def resolve(x)
      x = @subst[x] while x.is_a?(String) && @subst.key?(x)
      x
    end

    def leaf(reg)
      t = @types.fetch(reg) { raise Fail, "#{reg} is used but never defined" }
      c = new_node(OP_LEAF, PathbEgraph.type_id(t))
      set_bound(c, reg)
      mark_nonnull(c) if always_nonnull_op?(reg)
      c
    end

    # [type, canonical value] of a constant `let` right-hand side, or nil.
    def const_value(t, rv)
      return nil unless rv.is_a?(Array)

      if rv[0] == "const" && rv.size == 3 && rv[1] == t && rv[2].is_a?(String) && (int_ty?(t) || ptr_ty?(t)) &&
         (v = literal_int(rv[2]))
        [t, canon(v, t)]
      elsif rv[0] == "const" && rv.size == 3 && rv[1] == t && float_type?(t) && rv[2].is_a?(String) &&
            float_literal?(rv[2])
        v = round_float(Float(rv[2]), t)
        [t, v] if finite_float?(v)
      elsif rv[0] == "null" && rv.size == 2 && rv[1] == t && ptr_ty?(t)
        [t, 0]
      end
    end

    def finite_float?(v) = v.is_a?(Float) && (v - v) == 0.0

    # A float constant's text: the shortest that reads back to the same value of its type (a `float` is read back
    # as single precision). Infinities have no text, so they are never constants.
    def float_text(v, _t) = v.to_s

    def const_operand?(x)
      x.is_a?(Array) && %w[const null].include?(head(x)) && !const_value(x[1], x).nil?
    end

    def int_ty?(t) = t.is_a?(String) && INT_TYPES.key?(t)
    def ptr_ty?(t) = t.is_a?(Array) && t[0] == "ptr"

    def const_op(t, v)
      return ["null", t] if ptr_ty?(t) && v.zero?
      return ["const", t, float_text(v, t)] if v.is_a?(Float)

      ["const", t, v.to_s]
    end

    # ---- the e-graph: classes, nodes, hash-consing, union-find ---------------------------------------------------

    def find(c)
      p = @parent[c]
      while p != c
        c = p
        p = @parent[c]
      end
      c
    end

    def cval(k) = @cval[find(k)]
    def cty(k) = @nty[find(k)]

    # A node with no operands and no literals, and its class.
    def new_node(op, tid)
      c = @n
      @n = c + 1
      @nop[c] = op
      @nty[c] = tid
      @nkn[c] = 0
      @nkids[c] = nil
      @na0[c] = -1
      @nargs[c] = nil
      @noff[c] = nil
      @nsite[c] = nil
      @mnext[c] = -1
      @parent[c] = c
      @mtail[c] = c
      @cval[c] = nil
      @ivlo[c] = nil
      @kbz[c] = nil
      @nonnull[c] = false
      @bound[c] = nil
      @bgen[c] = -1
      c
    end

    # The class of a node, reusing an existing node with the same operator, type, operands (N of them: K0, K1, and all in KIDS
    # when more than two) and literals (A0, ARGS; STAT stands for them, the operator and the type).
    def hashcons(op, tid, n, k0, k1, kids, a0, args, stat)
      k0 = find(k0) if n > 0
      k1 = find(k1) if n > 1
      kids = kids.map { |k| find(k) } if kids
      key = kids_key(stat, n, k0, k1, kids)
      m = @memo[key]
      return find(m) if m
      return nil if @cap && @n >= @cap

      c = new_node(op, tid)
      @nkn[c] = n
      @nk0[c] = k0
      @nk1[c] = k1
      @nkids[c] = kids
      @na0[c] = a0
      @nargs[c] = args
      @noff[c] = literal_int(args[1]) if op == OP_OFFSET && n == 1 && args && args.size == 2
      @nstat[c] = stat
      undo(UNDO_MEMO_KEY, key, nil, nil)
      @memo[key] = c
      @changed = true
      c
    end

    # The class of the constant V of type TID. (Ruby hashes 0.0 and -0.0 alike, and IEEE does not: a float's key has its sign.)
    def const_class(tid, v)
      ids = (@const_ids[tid] ||= {})
      k = v.is_a?(Float) ? [v, v.zero? ? (1.0 / v).negative? : v.negative?] : v
      stat = ids[k]
      unless stat
        stat = @nstats
        @nstats += 1
        ids[k] = stat
      end
      key = kids_key(stat, 0, 0, 0, nil)
      m = @memo[key]
      return find(m) if m
      return nil if @cap && @n >= @cap

      c = new_node(OP_CONST, tid)
      @cval[c] = v
      @nstat[c] = stat
      undo(UNDO_MEMO_KEY, key, nil, nil)
      @memo[key] = c
      @changed = true
      c
    end

    def add_equal(c, other) = (merge(c, other) if other)

    def merge_const(c, tid, v) = add_equal(c, const_class(tid, v))

    def forward(c, x, tid)
      merge(c, x) if cty(x) == tid
    end

    # Class B's own columns stay as they are: they are read again only when the merge is undone.
    def merge(a, b)
      a = find(a)
      b = find(b)
      return false if a == b
      unless @nty[a] == @nty[b]
        raise Fail, "classes of types #{sx(TYPE_FORM[@nty[a]])} and #{sx(TYPE_FORM[@nty[b]])} merged"
      end

      a, b = b, a if b < a
      old_a = a < @scope_node_mark
      undo(UNDO_PARENT, b, b, nil) if b < @scope_node_mark
      @parent[b] = a
      tail = @mtail[a]
      undo(UNDO_MEMBERS, a, tail, nil) if old_a
      @mnext[tail] = b
      @mtail[a] = @mtail[b]
      vb = @cval[b]
      unless vb.nil?
        va = @cval[a]
        if va.nil?
          undo(UNDO_CVAL, a, nil, nil) if old_a
        elsif va != vb
          raise Contradiction if @in_contextual_scope
          raise Fail, "constants #{va} and #{vb} merged"
        end
        @cval[a] = vb
      end
      if @bound[b] && !@bound[a]
        undo(UNDO_BOUND, a, nil, nil) if old_a
        @bound[a] = @bound[b]
      end
      lb = @ivlo[b]
      unless lb.nil?
        hb = @ivhi[b]
        la = @ivlo[a]
        if la.nil?
          undo(UNDO_IV, a, nil, nil) if old_a
          @ivlo[a] = lb
          @ivhi[a] = hb
        else
          ha = @ivhi[a]
          lo = la > lb ? la : lb
          hi = ha < hb ? ha : hb
          if lo <= hi
            undo(UNDO_IV, a, la, ha) if old_a
            @ivlo[a] = lo
            @ivhi[a] = hi
          end
        end
      end
      zb = @kbz[b]
      unless zb.nil?
        za = @kbz[a]
        if za.nil?
          undo(UNDO_KB, a, nil, nil) if old_a
          @kbz[a] = zb
          @kbo[a] = @kbo[b]
        else
          oa = @kbo[a]
          z = za | zb
          o = oa | @kbo[b]
          if (z & o) != 0
            raise Contradiction if @in_contextual_scope
          else
            undo(UNDO_KB, a, za, oa) if old_a
            @kbz[a] = z
            @kbo[a] = o
          end
        end
      end
      if @nonnull[b]
        @nonnull[b] = false   # (pointer_null_step may still read it)
        undo(UNDO_NONNULL, b, true, nil) if b < @scope_node_mark
        if @cval[a] == 0
          raise Contradiction if @in_contextual_scope
        elsif !@nonnull[a]
          undo(UNDO_NONNULL, a, false, nil) if old_a
          @nonnull[a] = true
        end
      elsif @nonnull[a] && vb == 0
        raise Contradiction if @in_contextual_scope
      end
      @stats[:merges] += 1
      @changed = true
      @dirty = true
      @merged_old = true if b < @scope_node_mark
      true
    end

    # Congruence closure: nodes with equal operators and canonical operands are merged, until nothing changes.
    # (A checked node with a site is like no other.)
    # Without a merge since the last time there is nothing to do: hashcons makes no node that is equal to another.
    def rebuild
      if !@merged_old || @n > 512
        return unless @dirty

        loop do
          progressed = false
          nid = @scope_node_mark
          n = @n
          while nid < n
            if @nop[nid] > OP_OPAQUE && !@nsite[nid]
              key = node_key(nid)
              m = @memo[key]
              if m
                progressed = true if m != nid && merge(nid, m)
              else
                undo(UNDO_MEMO_KEY, key, nil, nil)
                @memo[key] = nid
              end
            end
            nid += 1
          end
          break unless progressed
        end
        @dirty = false
        return
      end
      return unless @dirty || @outer_dirty

      loop do
        memo = {}
        progressed = false
        nid = 0
        n = @n
        while nid < n
          if @nop[nid] > OP_OPAQUE && !@nsite[nid]
            key = node_key(nid)
            m = memo[key]
            if m
              progressed = true if merge(nid, m)
            else
              memo[key] = nid
            end
          end
          nid += 1
        end
        undo(UNDO_MEMO, @memo, nil, nil)
        @memo = memo
        break unless progressed
      end
      @dirty = false
      @outer_dirty = false
    end

    # A number for a node's operator, type and literals (SHAPE, see build_node; under 2**50 an exact integer in any Ruby)
    def stat_id(op, tid, shape)
      k = tid < 65_536 && shape < 16_777_216 ? (shape * 65_536 + tid) * 256 + op : [op, tid, shape]
      s = @stat_ids[k]
      return s if s

      @stat_ids[k] = @nstats
      @nstats += 1
      @nstats - 1
    end

    # The key of a node with canonical operands: for up to two and small numbers (most nodes) one integer.
    def kids_key(s, n, k0, k1, kids)
      return [s, kids] if n > 2

      k0 = 0 if n == 0
      k1 = 0 if n < 2
      return ((s * 4 + n) * 65_536 + k0) * 65_536 + k1 if s < 65_536 && k0 < 65_536 && k1 < 65_536

      [s, n, k0, k1]
    end

    def node_key(nid)
      n = @nkn[nid]
      return [@nstat[nid], @nkids[nid].map { |k| find(k) }] if n > 2

      kids_key(@nstat[nid], n, n > 0 ? find(@nk0[nid]) : 0, n > 1 ? find(@nk1[nid]) : 0, nil)
    end

    # ---- equality saturation -----------------------------------------------------------------------------------

    def saturate
      input = @n
      @cap = input + @max_nodes
      iters = 0
      status = :saturated
      loop do
        @changed = false
        nid = @merged_old && @n <= 512 ? 0 : @scope_node_mark
        n_nodes = @n
        while nid < n_nodes
          op = @nop[nid]
          apply_rules(nid, op) if op > OP_CONST && op <= OP_LAST_RULE
          nid += 1
        end
        rebuild
        iters += 1
        break unless @changed

        if iters >= @max_iters
          status = :cut_iters
          break
        end
        if @n >= @cap
          status = :cut_nodes
          break
        end
      end
      @stats[status] += 1
      @stats[:iterations] += iters
      @stats[:enodes_input] += input
      @stats[:enodes_added] += @n - input
    end

    # NID: a node whose operator has rules (OP_IDS: up to OP_LAST_RULE). K0 and K1 are its operands' classes as they were before
    # the first of them, 0 where it has none.
    def apply_rules(nid, op)
      c = find(nid)
      checked = op >= OP_CDIV && op <= OP_WSHL
      return if !checked && !@cval[c].nil?

      n = @nkn[nid]
      return if n == 0 || n > 2

      k0 = find(@nk0[nid])
      k1 = n > 1 ? find(@nk1[nid]) : 0
      t = @nty[nid]
      if !@cval[k0].nil? && (n == 1 || !@cval[k1].nil?)
        v = fold_value(op, t, @na0[nid], n, k0, k1)
        unless v.nil?
          merge_const(c, t, v)
          return unless checked
        end
      end
      if op <= OP_NE && n == 2 && k0 != k1
        add_equal(c, hashcons(op, t, 2, k1, k0, nil, @na0[nid], @nargs[nid], @nstat[nid]))
      end
      if op == OP_OFFSET
        offset_algebra(nid, c, t, k0) if n == 1
        return
      end
      return if op >= OP_FADD   # (the float operators are only folded)

      a0 = @na0[nid]
      same = a0 == t && TYPE_INT[t]   # an integer operation on operands of its own type
      identities(op, c, t, a0, same, k0, k1, n)
      if checked
        checked_identities(op, c, t, k0, k1) if same && t != TYPE_BOOL
      elsif n == 2 && same
        if op == OP_WADD || op == OP_WSUB then reassoc(op, c, t, k0, k1)
        elsif op == OP_WMUL then multiply_to_shift(c, t, k0, k1)
        end
      end
      interval_step(nid, op, c, t, a0, same, k0, k1) if n == 2
      kb_step(op, c, t, a0, same, k0, k1, n)
      pointer_null_step(op, c, t, a0, k0, k1) if n == 2 && (op == OP_EQ || op == OP_NE)
    end

    def offset_algebra(nid, c, t, base)
      k2 = @noff[nid]
      return unless k2

      if k2 == 0
        forward(c, base, t)
        return
      end
      last = @mtail[base]
      m = base
      loop do
        k1 = @noff[m]
        if k1
          sum = k1 + k2
          b = find(@nk0[m])
          if sum == 0
            forward(c, b, t)
          else
            text = sum.to_s
            add_equal(c, hashcons(OP_OFFSET, t, 1, b, 0, nil, -1, [0, text], stat_id(OP_OFFSET, t, text_id(text) * 8 + 6)))
          end
        end
        break if m == last

        m = @mnext[m]
      end
    end

    def pointer_null_step(op, c, t, a0, k0, k1)
      return unless t == TYPE_BOOL && a0 >= 0 && TYPE_PTR[a0]

      if (@nonnull[k0] && cval(k1) == 0) || (@nonnull[k1] && cval(k0) == 0)
        merge_const(c, TYPE_BOOL, op == OP_EQ ? 0 : 1)
      end
    end

    # Whether the known bits of class C are tracked (its type is an integer of at most 32 bits): @zeros and @ones are them.
    def class_kb?(c)
      c = find(c)
      t = @nty[c]
      mask = TYPE_MASK[t]
      return false if mask.nil?

      v = @cval[c]
      unless v.nil?
        @ones = v & mask
        @zeros = mask ^ @ones
        return true
      end
      z = @kbz[c]
      if z.nil?
        z = 0
        o = 0
      else
        o = @kbo[c]
      end
      lo = @ivlo[c]
      if !lo.nil? && lo >= 0
        z |= 1 << (TYPE_WIDTH[t] - 1) if TYPE_SIGNED[t]
        # Any bit strictly above the upper bound is known 0.
        top = 0
        tmp = @ivhi[c]
        while tmp > 0
          top = (top << 1) | 1
          tmp >>= 1
        end
        z |= mask ^ top
      end
      @zeros = z & mask
      @ones = o & mask
      true
    end

    def refine_kb(c, z, o)
      c = find(c)
      t = @nty[c]
      mask = TYPE_MASK[t]
      return if mask.nil?

      z &= mask
      o &= mask
      return if z == 0 && o == 0

      old_z = @kbz[c]
      old_o = nil
      unless old_z.nil?
        old_o = @kbo[c]
        z |= old_z
        o |= old_o
      end
      if (z & o) != 0
        raise Contradiction if @in_contextual_scope

        return
      end
      return if old_z == z && old_o == o

      undo(UNDO_KB, c, old_z, old_o) if c < @scope_node_mark
      @kbz[c] = z
      @kbo[c] = o
      @changed = true
      merge_const(c, t, PathbEgraph.wrap(o, t)) if (z | o) == mask && @cval[c].nil?
    end

    def kb_step(op, c, t, a0, same, k0, k1, n)
      if op == OP_AND || op == OP_OR || op == OP_XOR
        return unless n == 2 && same && cty(k0) == t && cty(k1) == t
        return unless class_kb?(k0)

        z0 = @zeros
        o0 = @ones
        return unless class_kb?(k1)

        z1 = @zeros
        o1 = @ones
        if op == OP_AND then refine_kb(c, z0 | z1, o0 & o1)
        elsif op == OP_OR then refine_kb(c, z0 & z1, o0 | o1)
        else refine_kb(c, (z0 & z1) | (o0 & o1), (z0 & o1) | (o0 & z1))
        end
      elsif op == OP_NOT
        return unless n == 1 && same && cty(k0) == t

        refine_kb(c, @ones, @zeros) if class_kb?(k0)
      elsif op == OP_EQ || op == OP_NE
        return unless n == 2 && t == TYPE_BOOL && a0 >= 0 && TYPE_INT[a0] && cty(k0) == a0 && cty(k1) == a0
        return unless class_kb?(k0)

        z0 = @zeros
        o0 = @ones
        return unless class_kb?(k1)

        merge_const(c, TYPE_BOOL, op == OP_EQ ? 0 : 1) if ((z0 & @ones) | (o0 & @zeros)) != 0
      end
    end

    def interval_step(nid, op, c, t, a0, same, k0, k1)
      if op >= OP_CDIV && op <= OP_WSHL
        return unless TYPE_INT[t] && cty(k1) == t && class_iv?(k1)

        l1 = @lo
        h1 = @hi
        safe = if op == OP_CSHL || op == OP_CSHR then l1 >= 0 && h1 < TYPE_WIDTH[t]
               elsif op == OP_CDIV || op == OP_CREM then l1 > 0 || (TYPE_SIGNED[t] && h1 < -1)
               else false
               end
        @safe_checked[@nsite[nid]] = true if safe && nid >= @scope_node_mark && @nsite[nid]
        if op == OP_CSHR && cty(k0) == t && class_iv?(k0) && @lo >= 0 && l1 >= 0 && h1 < TYPE_WIDTH[t]
          refine_iv(c, @lo >> h1, @hi >> l1)
        end
        return
      end

      if op == OP_WADD || op == OP_WSUB
        return unless same && !TYPE_LO[t].nil? && cty(k0) == t && cty(k1) == t && class_iv?(k0)

        l0 = @lo
        h0 = @hi
        return unless class_iv?(k1)

        lo = op == OP_WADD ? l0 + @lo : l0 - @hi
        hi = op == OP_WADD ? h0 + @hi : h0 - @lo
        refine_iv(c, lo, hi) if lo >= TYPE_LO[t] && hi <= TYPE_HI[t]
      elsif op == OP_AND
        return unless same && cty(k0) == t && cty(k1) == t

        h0 = nil
        h0 = @hi if class_iv?(k0) && @lo >= 0
        if h0 && class_iv?(k1) && @lo >= 0
          refine_iv(c, 0, h0 < @hi ? h0 : @hi)
        elsif (c0 = cval(k0)) && c0 >= 0
          refine_iv(c, 0, c0)
        elsif (c1 = cval(k1)) && c1 >= 0
          refine_iv(c, 0, c1)
        end
      elsif op >= OP_LT_S && op <= OP_LE_U
        return unless t == TYPE_BOOL && a0 >= 0 && TYPE_INT[a0] && cty(k0) == a0 && cty(k1) == a0
        return unless (op == OP_LT_S || op == OP_LE_S) == TYPE_SIGNED[a0] && class_iv?(k0)

        l0 = @lo
        h0 = @hi
        return unless class_iv?(k1)

        l1 = @lo
        h1 = @hi
        if op == OP_LT_S || op == OP_LT_U
          merge_const(c, TYPE_BOOL, 1) if h0 < l1
          merge_const(c, TYPE_BOOL, 0) if l0 >= h1
        else
          merge_const(c, TYPE_BOOL, 1) if h0 <= l1
          merge_const(c, TYPE_BOOL, 0) if l0 > h1
        end
      elsif op == OP_EQ || op == OP_NE
        return unless t == TYPE_BOOL && a0 >= 0 && TYPE_INT[a0] && cty(k0) == a0 && cty(k1) == a0 && class_iv?(k0)

        l0 = @lo
        h0 = @hi
        return unless class_iv?(k1)

        merge_const(c, TYPE_BOOL, op == OP_EQ ? 0 : 1) if h0 < @lo || @hi < l0
      end
    end

    # The value of a node whose operands (K0, and K1 when it has two) are all constants, with the interpreter's semantics (wrap
    # wraps to the type); nil when it is not folded. Compares fold only when the signedness matches the operator.
    def fold_value(op, t, a0, n, k0, k1)
      a = @cval[k0]
      b = n > 1 ? @cval[k1] : nil
      if op >= OP_CDIV && op <= OP_WSHL
        return n == 2 && TYPE_INT[t] && t != TYPE_BOOL && a0 == t ? fold_checked(op, t, a, b) : nil
      end
      if (op >= OP_FADD && op <= OP_LE_F) || ((op == OP_EQ || op == OP_NE) && a0 >= 0 && TYPE_FLOAT[a0])
        return fold_float(op, t, a0, n, a, b, k0)
      end

      if op == OP_WADD || op == OP_WSUB || op == OP_WMUL || op == OP_AND || op == OP_OR || op == OP_XOR
        return nil unless n == 2 && TYPE_INT[t] && a0 == t

        PathbEgraph.wrap(if op == OP_WADD then a + b
                         elsif op == OP_WSUB then a - b
                         elsif op == OP_WMUL then a * b
                         elsif op == OP_AND then a & b
                         elsif op == OP_OR then a | b
                         else a ^ b
                         end, t)
      elsif op == OP_WNEG
        n == 1 && TYPE_INT[t] && a0 == t ? PathbEgraph.wrap(-a, t) : nil
      elsif op == OP_NOT
        return nil unless n == 1 && TYPE_INT[t] && a0 == t

        PathbEgraph.wrap(t == TYPE_BOOL ? (a == 0 ? 1 : 0) : ~a, t)
      elsif op == OP_ICONV
        n == 1 && TYPE_INT[t] && a0 == t && TYPE_INT[@nty[k0]] ? PathbEgraph.wrap(a, t) : nil
      elsif op == OP_EQ || op == OP_NE || (op >= OP_LT_S && op <= OP_LE_U)
        return nil unless n == 2 && t == TYPE_BOOL && a0 >= 0 && TYPE_INT[a0]

        res = if op == OP_EQ then a == b
              elsif op == OP_NE then a != b
              elsif (op == OP_LT_S || op == OP_LE_S) != TYPE_SIGNED[a0] then return nil
              elsif op == OP_LT_S || op == OP_LT_U then a < b
              else a <= b
              end
        res ? 1 : 0
      end
    end

    # The value of a checked node whose operands are constants, or nil when it may trap (then it is kept).
    # cdiv and crem: the divisor is nonzero and, for a signed type, not -1 (INT_MIN / -1 traps); the value is the
    # interpreter's: truncation toward zero, crem with the sign of the dividend (a - q*b). cshl and cshr: the count
    # is in [0, bit width); cshl wraps to the type, cshr is arithmetic for signed and logical for unsigned types.
    def fold_checked(op, t, a, b)
      if op == OP_CDIV || op == OP_CREM
        return nil if b == 0 || (TYPE_SIGNED[t] && b == -1)

        q = a.abs / b.abs
        q = -q if a.negative? ^ b.negative?
        return PathbEgraph.wrap(op == OP_CDIV ? q : a - q * b, t)
      end
      return nil unless b >= 0 && b < TYPE_WIDTH[t]

      PathbEgraph.wrap(op == OP_CSHR ? a >> b : a << b, t)
    end

    # Float operations on constants, with the interpreter's semantics: a float result is rounded to its type after the
    # operation, and the comparisons are IEEE's (NaN is unordered: lt.f, le.f, eq are false and ne is true). A result
    # that is not finite is not folded, since an infinity has no constant text; i2f beyond 2**53 is not folded, since
    # the interpreter does not model that conversion (see int_to_float).
    def fold_float(op, t, a0, n, a, b, k0)
      if op == OP_EQ || op == OP_NE || op == OP_LT_F || op == OP_LE_F
        return nil unless n == 2 && t == TYPE_BOOL && a0 >= 0 && TYPE_FLOAT[a0] && a.is_a?(Float) && b.is_a?(Float)

        res = if op == OP_LT_F then a < b
              elsif op == OP_LE_F then a <= b
              elsif op == OP_EQ then a == b
              else a != b
              end
        return res ? 1 : 0
      end
      return nil unless TYPE_FLOAT[t]

      r = nil
      if op == OP_FNEG
        return n == 1 && a0 == t && a.is_a?(Float) ? -a : nil
      elsif op == OP_FCONV
        return nil unless n == 1 && a.is_a?(Float)

        r = a
      elsif op == OP_I2F || op == OP_U2F
        return nil unless n == 1 && TYPE_INT[@nty[k0]] && a.is_a?(Integer)
        return nil if a.abs > 2**53

        r = a
      else
        return nil unless n == 2 && a0 == t && a.is_a?(Float) && b.is_a?(Float)

        r = if op == OP_FADD then a + b
            elsif op == OP_FSUB then a - b
            elsif op == OP_FMUL then a * b
            else a / b
            end
      end
      r = round_float(r, TYPE_FORM[t])
      r if finite_float?(r)
    end

    # Identities of checked nodes that cannot trap: x << 0 = x and x >> 0 = x (the count is in range), and x / 1 = x
    # (the divisor is not zero and not -1). A division by a variable or by -1 is left alone.
    def checked_identities(op, c, t, a, b)
      if op == OP_CDIV then forward(c, a, t) if cval(b) == 1
      elsif op != OP_CREM then forward(c, a, t) if cval(b) == 0
      end
    end

    # Identities that hold for every integer value (bit-exact under wrapping): x+0, x-0, x-x, x*1, x*0, x&all-ones,
    # x&0, x&x, x|0, x|all-ones, x|x, x^0, x^x, iconv to the same type, and eq/ne of a value with itself.
    def identities(op, c, t, a0, same, a, b, n)
      if op == OP_EQ || op == OP_NE
        merge_const(c, t, op == OP_EQ ? 1 : 0) if n == 2 && a == b && a0 >= 0 && TYPE_INT[a0] && t == TYPE_BOOL
        return
      end
      return unless same
      return (forward(c, a, t) if op == OP_ICONV) if n == 1

      if op == OP_WADD
        forward(c, a, t) if cval(b) == 0
        forward(c, b, t) if cval(a) == 0
      elsif op == OP_WSUB
        forward(c, a, t) if cval(b) == 0
        merge_const(c, t, 0) if a == b
      elsif op == OP_WMUL
        forward(c, a, t) if cval(b) == 1
        forward(c, b, t) if cval(a) == 1
        merge_const(c, t, 0) if cval(a) == 0 || cval(b) == 0
      elsif op == OP_AND
        ones = PathbEgraph.wrap(-1, t)
        forward(c, a, t) if a == b || cval(b) == ones
        forward(c, b, t) if cval(a) == ones
        merge_const(c, t, 0) if cval(a) == 0 || cval(b) == 0
      elsif op == OP_OR
        ones = PathbEgraph.wrap(-1, t)
        forward(c, a, t) if a == b || cval(b) == 0
        forward(c, b, t) if cval(a) == 0
        merge_const(c, t, ones) if cval(a) == ones || cval(b) == ones
      elsif op == OP_XOR
        forward(c, a, t) if cval(b) == 0
        forward(c, b, t) if cval(a) == 0
        merge_const(c, t, 0) if a == b
      end
    end

    # The node `(OP T A B)`.
    def binary(op, t, a, b) = hashcons(op, t, 2, a, b, nil, t, nil, stat_id(op, t, t * 8 + 2))

    # Constant addends are reassociated: (x + c1) + c2 = x + (c1 + c2), and x - c = x + (-c), all wrapping.
    def reassoc(op, c, t, a, b)
      if op == OP_WSUB
        v = cval(b)
        return unless v

        n = const_class(t, PathbEgraph.wrap(-v, t))
        add_equal(c, binary(OP_WADD, t, a, n)) if n
        return
      end
      reassoc_side(c, t, a, b)
      reassoc_side(c, t, b, a)
    end

    def reassoc_side(c, t, base, addend)
      c2 = cval(addend)
      return if !c2 || cval(base)

      m = find(base)
      last = @mtail[m]
      loop do
        if @nop[m] == OP_WADD && @na0[m] == t && @nkn[m] == 2
          j = 0
          while j < 2
            inner = find(j == 0 ? @nk1[m] : @nk0[m])
            c1 = cval(j == 0 ? @nk0[m] : @nk1[m])
            if c1
              n = const_class(t, PathbEgraph.wrap(c1 + c2, t))
              add_equal(c, binary(OP_WADD, t, inner, n)) if n
            end
            j += 1
          end
        end
        break if m == last

        m = @mnext[m]
      end
    end

    # ---- equality saturation -----------------------------------------------------------------------------------

    # ---- memory: the slots of a block (docs/notes/pathb-egraph.md, "Memory") ---------------------------------------

    # An entry of @mem: the value's type (its number), its class or nil, whether a store put it there (else a load), the operand
    # that is it, or nil, and the slot of the location.
    MEM_TYPE = 0
    MEM_CLASS = 1
    MEM_STORED = 2
    MEM_OP = 3
    MEM_ROOT = 4

    # Operators that read or compute but never write memory; a `let` of one of them keeps the memory state.
    MEMORY_FREE = (PURE_OPS + %w[bitcast bfload cshl cshr wshl cdiv crem pdiff fconv cf2i p2i i2p lt.f le.f fadd fsub fmul
                                fdiv fneg i2f u2f]).freeze
    MEMORY_FREE_SET = MEMORY_FREE.to_h { |o| [o, true] }.freeze
    # Operators that read memory (a silent instruction neither reads nor writes it).
    READS_MEMORY = %w[load load.v bfload bfload.v call vaarg].freeze
    READS_MEMORY_SET = READS_MEMORY.to_h { |o| [o, true] }.freeze

    # The slot key of a plain load `(load T $"x")`, or nil.
    def plain_slot_load(rv) = head(rv) == "load" ? mem_key(rv[2]) : nil

    # True when x contains an operator that may write memory. Type forms carry no operations.
    def memory_write?(x)
      return false unless x.is_a?(Array)

      h = head(x)
      return false if TYPE_HEAD_SET.key?(h)
      return true if h && !MEMORY_FREE_SET.key?(h)

      i = 1
      n = x.size
      while i < n
        y = x[i]
        return true if y.is_a?(Array) && memory_write?(y)

        i += 1
      end
      false
    end

    # True when a statement may write memory other than by a store to a known location (a call, a copy, a volatile or
    # bit-field store, a store through an unknown pointer, a barrier). Any statement that is not a `let`, a store, a `set`,
    # `nonnull` or `bounds` is conservatively such a write. An address computation writes nothing: whether the slot it
    # names can be written through a pointer is decided by the escape analysis (analyze_addresses).
    def clobbers?(ins)
      case head(ins)
      when "let" then memory_write?(ins[3])
      when "store"
        return true unless slot_key(ins[2])

        memory_write?(ins[3])
      when "set" then memory_write?(ins[2])
      when "nonnull", "bounds", "life-start", "life-end", "loc" then false   # the lifetime facts and a source location (-g) neither read nor write memory
      else true
      end
    end

    # ---- addresses of the slots: derived pointers and escape analysis ---------------------------------------------
    # A register is a derived address of a slot when its let is `(offset P K)`, `(index P I SIZE)` or `(bitcast T P)`
    # with P a slot's address or another derived address. @roots maps the register to [slot key, byte offset], the
    # offset nil when an index is not a constant. A slot escapes when its address, or a derived address, is used other
    # than as the address of a load or store, as the base of a derivation, or as a nonnull check. Only an escaping slot
    # can be written through a pointer, or by a call that receives its address; a slot that does not escape is written
    # only by the stores that name it, and keeps its remembered values across calls and pointer writes.
    DERIVE_BASE = { "offset" => 1, "index" => 1, "bitcast" => 2 }.freeze

    def analyze_addresses
      @roots = {}
      @escaping = {}
      @all_escape = false
      derive_lets = []
      @fn.blocks.each_value do |blk|
        blk[:instrs].each do |i|
          @all_escape = true if !@all_escape && calls_setjmp?(i)
          if head(i) == "let"
            rv = i[3]
            derive_lets << [i[1], rv] if rv.is_a?(Array) && DERIVE_BASE.key?(head(rv))
          end
        end
      end
      unless derive_lets.empty?
        changed = true
        while changed
          changed = false
          derive_lets.each do |r, rv|
            next if @roots.key?(r)

            base, delta = derivation(rv)
            root = base && root_of(base)
            next unless root

            @roots[r] = [root[0], root[1] && delta ? root[1] + delta : nil]
            changed = true
          end
        end
      end
      return if @roots.empty? && @fn.header.none? { |h| head(h) == "slot" }

      @fn.blocks.each_value do |blk|
        blk[:instrs].each do |i|
          case head(i)
          when "let"
            rv = i[3]
            base, = derivation(rv)
            if base && root_of(base)
              escape_in(rv, rv[DERIVE_BASE[head(rv)]])
            elsif head(rv) == "load"
              escape_in(rv, rv[2])
            else
              escape_in(rv)
            end
          when "store" then escape_in(i, i[2])
          when "nonnull" then escape_in(i, i[1])
          when "life-start", "life-end" then nil   # a lifetime fact names a slot without taking its address
          else escape_in(i)
          end
        end
        blk[:phis].each { |ph| ph.inc.each_value { |v| escape_in(v) unless v.is_a?(String) && !@roots.key?(v) } }
        escape_in(blk[:term])
      end
    end

    def each_let
      @fn.blocks.each_value do |blk|
        blk[:instrs].each { |i| yield i[1], i[3] if head(i) == "let" }
      end
    end

    # The base operand and the byte offset of a derivation, or nil when rv is not one.
    def derivation(rv)
      return nil unless rv.is_a?(Array) && DERIVE_BASE.key?(head(rv))

      case head(rv)
      when "offset" then [rv[1], int_or_nil(rv[2])]
      when "index"
        i = rv[2].is_a?(Array) && head(rv[2]) == "const" ? int_or_nil(rv[2][2]) : nil
        size = int_or_nil(rv[3])
        [rv[1], i && size ? i * size : nil]
      else [rv[2], 0]
      end
    end

    def int_or_nil(x)
      return x if x.is_a?(Integer)

      s = x.is_a?(String) ? x : x.to_s
      b = s.getbyte(0)
      return nil unless b && ((b >= 48 && b <= 57) || b == 45 || b == 43)

      Integer(s, 10)
    rescue ArgumentError
      nil
    end

    # [slot key, offset] of an address operand: a slot's own address, or a derived address; nil otherwise.
    def root_of(op)
      if (k = slot_key(op))
        return [k, 0]
      end

      @roots[op] if reg?(op)
    end

    # Marks the slots that escape through the operands of x, other than the operand `allowed` (identity).
    def escape_in(x, allowed = nil)
      case x
      when Array
        i = 0
        n = x.size
        while i < n
          y = x[i]
          i += 1
          # a string that is not a derived address marks nothing (the String branch below)
          next if y.is_a?(String) && !@roots.key?(y)

          escape_in(y, allowed)
        end
      when Ref
        if x.sigil == "$" && !x.equal?(allowed)
          @escaping[slot_key(x)] = true
        end
      when String
        if reg?(x) && @roots.key?(x) && !x.equal?(allowed)
          @escaping[@roots[x][0]] = true
        end
      end
    end

    def calls_setjmp?(x)
      return false unless x.is_a?(Array)

      i = 0
      n = x.size
      while i < n
        y = x[i]
        i += 1
        if y.is_a?(Ref)
          return true if y.sigil == "&" && SETJMP_NAMES.key?(y.raw)
        elsif y.is_a?(Array)
          return true if calls_setjmp?(y)
        end
      end
      false
    end

    # The memory location of an address operand: a slot's own address (its key), or a derived address with a known
    # offset (the slot key and the offset). nil for an unknown location.
    def mem_key(op)
      if (k = slot_key(op))
        return k
      end
      return nil unless reg?(op) && (r = @roots[op]) && r[1]

      root, off = r
      off.zero? ? root : "#{root}\u0001#{off}"
    end

    # The slot an address operand names (its own key, or a derived address's), or nil.
    def addr_root(op)
      if (k = slot_key(op))
        return k
      end

      (r = @roots[op]) && r[0] if reg?(op)
    end

    def root_key(k) = k.split("\u0001", 2).first

    def kill_root(root, keep)
      @mem.delete_if { |k, v| k != keep && v[MEM_ROOT] == root }
    end

    # The slots that escape lose their remembered values (a call or a pointer write may write them).
    def forget_escaping
      return if @mem.empty?

      if @all_escape
        @mem.clear
      else
        @mem.delete_if { |_k, v| @escaping.key?(v[MEM_ROOT]) }
      end
    end

    # True when an instruction contains a read of memory (a load of any kind, a call).
    def reads_memory?(x)
      return false unless x.is_a?(Array)
      return true if READS_MEMORY_SET.key?(head(x))

      i = 1
      n = x.size
      while i < n
        y = x[i]
        return true if y.is_a?(Array) && reads_memory?(y)

        i += 1
      end
      false
    end

    # Runs before the instruction's own value is classified: a write that may touch any slot forgets every
    # remembered value, and a plain store records the value its slot now holds.
    def memory_step(ins)
      if head(ins) == "store" && (root = addr_root(ins[2]))
        forget_escaping if !@mem.empty? && memory_write?(ins[3])
        kill_root(root, mem_key(ins[2])) unless @mem.empty?
        note_store(ins)
        return
      end
      forget_escaping if !@mem.empty? && clobbers?(ins)
    end

    def forget_memory = (@mem = {})

    def merged_memory(preds)
      states = preds.map { |p| @mem_out[p] }
      return nil if preds.empty? || states.any?(&:nil?)

      first, *rest = states
      first.select do |k, e|
        e[MEM_OP] && rest.all? { |s| (f = s[k]) && f[MEM_OP] == e[MEM_OP] && f[MEM_TYPE] == e[MEM_TYPE] }
      end
    end

    # The slots a predecessor leaves hold their values here too. The class of a value is a node of the predecessor's
    # e-graph, so the value is re-resolved from its operand (a register of an earlier block is a leaf, see reg_class).
    def inherit_memory(from)
      from.each do |k, e|
        cls = nil
        if e[MEM_OP]
          c = operand_class(e[MEM_OP])
          cls = c if cty(c) == e[MEM_TYPE]
        end
        @mem[k] = [e[MEM_TYPE], cls, e[MEM_STORED], e[MEM_OP], e[MEM_ROOT]]
      end
    end

    # The slot holds the stored value. The value is remembered as a class only when it is a register or a constant
    # of the store's type; any other value (an expression) leaves the slot's value unknown.
    def note_store(ins)
      k = mem_key(ins[2])
      return unless k

      t, v = PathbEgraph.type_id(ins[1]), ins[3]
      cls = nil
      op = nil
      if reg?(v) || const_operand?(v)
        c = operand_class(v)
        cls = c if cty(c) == t
        op = v
      end
      @mem[k] = [t, cls, true, op, root_key(k)]
    end

    # A plain load of a slot. When the slot's value is known here with the same type, the load has that value:
    # it shares the class, and no let is emitted for it (ensure_let substitutes the register). Otherwise the load
    # is an opaque value, and the slot holds it from now on.
    def classify_slot_load(r, t, k)
      t = PathbEgraph.type_id(t)
      seen = @mem[k]
      if seen && seen[MEM_CLASS] && seen[MEM_TYPE] == t
        set_rc(r, seen[MEM_CLASS])
        @stats[seen[MEM_STORED] ? :stores_forwarded : :loads_merged] += 1
      else
        c = new_node(OP_OPAQUE, t)
        @opaque[r] = true
        set_rc(r, c)
        @mem[k] = [t, c, false, r, root_key(k)]
      end
    end

    # The stores that are dead: a plain store to a slot that no instruction of the function reads, followed in the
    # block by another store to that slot, with no instruction in between that reads memory or may write it. The
    # stored value must be a register or a constant, so the store cannot trap and nothing else depends on it.
    # Returns { index of the statement => true }.
    def dead_stores(instrs)
      dead = {}
      pending = {}   # slot key => index of a removable store with no read after it
      idx = 0
      n = instrs.size
      while idx < n
        ins = instrs[idx]
        if pending.empty?
          if head(ins) == "store" && (k = slot_key(ins[2])) && !@read_slots.include?(k)
            if !clobbers?(ins) && !reads_memory?(ins) && (reg?(ins[3]) || const_operand?(ins[3]))
              pending[k] = idx
            end
          end
        elsif clobbers?(ins) || reads_memory?(ins)
          pending.clear
        elsif head(ins) == "store" && (k = slot_key(ins[2])) && !@read_slots.include?(k)
          dead[pending[k]] = true if pending.key?(k)
          pending.delete(k)
          pending[k] = idx if reg?(ins[3]) || const_operand?(ins[3])
        end
        idx += 1
      end
      dead
    end

    # Slot keys that some instruction of the function reads or takes the address of: any `$"x"` except the address
    # of a plain store.
    def collect_slot_reads(x, out)
      case x
      when Ref then out[slot_key(x)] = true if x.sigil == "$"
      when Array
        if head(x) == "store" && slot_key(x[2])
          collect_slot_reads(x[3], out)
        elsif head(x) == "life-start" || head(x) == "life-end"
          nil   # a lifetime fact reads nothing
        else
          x.each { |y| collect_slot_reads(y, out) }
        end
      end
      out
    end

    # ---- extraction and emission -------------------------------------------------------------------------------

    def ensure_let(r, c)
      c = find(c)
      if !@cval[c].nil?
        @subst[r] = const_op(TYPE_FORM[@nty[c]], @cval[c])
      elsif @bound[c]
        @subst[r] = @bound[c]
      else
        @gen += 1
        materialize(c, r)
      end
    end

    # The cost of the cheapest form of class c whose operands are available here, -1 for none; @bnode[c] is its node. Constants
    # and values already in a register cost 0; an operation costs 1 plus its operands; an opaque value that is not yet bound
    # is unavailable. A checked node made by build_checked carries its site (its let's register) and is never extracted: its trap
    # stays where it was written. A site-free checked node (multiply_to_shift) has a constant count in range, so it cannot
    # trap, and extraction may choose it.
    def best(c)
      c = find(c)
      return const_cost(c) unless @cval[c].nil?
      return 0 if @bound[c]
      return @bcost[c] if @bgen[c] == @gen

      @bgen[c] = @gen
      @bcost[c] = -1
      cost = -1
      node = nil
      m = c
      while m >= 0
        op = @nop[m]
        if op > OP_OPAQUE && !@nsite[m]
          total = @cost == :weighted ? WEIGHTS.fetch(OP_NAMES[op], 1) : 1
          n = @nkn[m]
          i = 0
          while i < n
            k = best(n > 2 ? @nkids[m][i] : i == 0 ? @nk0[m] : @nk1[m])
            if k < 0
              total = -1
              break
            end
            total += k
            i += 1
          end
          if total >= 0 && (cost < 0 || total < cost)
            cost = total
            node = m
          end
        end
        m = @mnext[m]
      end
      @bcost[c] = cost
      @bnode[c] = node
      cost
    end

    # x * 2^k = x << k for a constant 2^k with 1 <= k <= w-2, wrapping in both. Only under the weighted cost model,
    # where a multiply costs 3 (WEIGHTS) and a shift 1. The count is a constant of type int in range, so the new wshl
    # cannot trap and has no site (see best).
    def multiply_to_shift(c, t, k0, k1)
      return unless @cost == :weighted && t != TYPE_BOOL

      i = 0
      while i < 2
        v = cval(i == 0 ? k0 : k1)
        i += 1
        next unless v.is_a?(Integer) && v.positive?

        k = -1
        tmp = v
        while tmp > 0
          tmp >>= 1
          k += 1
        end
        next unless v == (1 << k) && k >= 1 && k <= TYPE_WIDTH[t] - 2

        n = const_class(PathbEgraph.type_id("int"), k)
        add_equal(c, binary(OP_WSHL, t, i == 1 ? k1 : k0, n)) if n
        return
      end
    end

    # The cost of a constant, under the cost model.
    def const_cost(c)
      return 0 if @cost == :nodes
      v = @cval[c]
      v.is_a?(Integer) && v.abs < 4096 ? 0 : 1
    end

    def materialize(c, name = nil)
      c = find(c)
      return const_op(TYPE_FORM[@nty[c]], @cval[c]) unless @cval[c].nil?
      return @bound[c] if name.nil? && @bound[c]

      best(c)
      nid = @bnode[c]
      raise Fail, "no form of a value is available in its block" unless nid

      n = @nkn[nid]
      ops = []
      i = 0
      while i < n
        ops << materialize(n > 2 ? @nkids[nid][i] : i == 0 ? @nk0[nid] : @nk1[nid])
        i += 1
      end
      name ||= fresh
      rv = [OP_NAMES[@nop[nid]]]
      args = @nargs[nid]
      if args
        args.each { |a| rv << (a.is_a?(Integer) ? ops[a] : a) }
      else
        rv << TYPE_FORM[@na0[nid]] if @na0[nid] >= 0
        ops.each { |o| rv << o }
      end
      @out << ["let", name, TYPE_FORM[@nty[nid]], rv]
      set_bound(c, name)
      name
    end

    def fresh
      loop do
        @fresh += 1
        name = "%g#{@fresh}"
        return name unless @types.key?(name)
      end
    end

    # The reachable blocks in reverse postorder, their predecessors, dominators and children in the dominator tree. Only
    # fold_control changes an edge.
    def cfg_of(out)
      return @cfg if @cfg

      efn = EFn.new(@fn.name, @fn.ret, @fn.params, @fn.header, out)
      rpo = PathbEgraph.reverse_postorder(efn)
      preds, idom = PathbEgraph.idoms(efn, rpo)
      children = Hash.new { |h, k| h[k] = [] }
      rpo.drop(1).each { |b| children[idom[b]] << b }
      @cfg = [rpo, preds, idom, children]
    end

    # ---- common subexpressions across blocks (dominator tree) --------------------------------------------------

    # A pure `let` whose right-hand side (after the substitution so far) and type equal those of a `let` of a block
    # that dominates it is removed, and the later register takes the earlier one's value. The table of definitions
    # is scoped by the dominator tree: a block's definitions are pushed when it is entered and popped when it is
    # left, so the register found in the table is defined by a dominator of every use it replaces (a definition
    # earlier in the same block also qualifies). Only the whitelist of pure operations is keyed: loads, constants,
    # checked operations (division, shifts, bounds) and everything else are never merged. A phi is never a
    # replacement, and no operation is moved. The substitution itself is applied by run.
    def cse_dominator(out)
      children = cfg_of(out)[3]
      table = {}      # [type, right-hand side] => register defined by a dominating let
      pushed = {}     # block => keys it added to the table
      stack = [[0, true]]
      until stack.empty?
        b, entering = stack.pop
        unless entering
          (pushed.delete(b) || []).each { |key| table.delete(key) }
          next
        end

        keys = []
        out[b][:instrs].each do |ins|
          next unless head(ins) == "let" && (cse_operation?(ins[3]) || @safe_checked[ins[1]])

          key = [ins[2], subst_deep(ins[3])]
          if table.key?(key)
            @subst[ins[1]] = table[key]
            @stats[:cse] += 1
          else
            table[key] = ins[1]
            keys << key
          end
        end
        pushed[b] = keys
        stack << [b, false]
        children[b].each { |c| stack << [c, true] }
      end
    end

    # Operations that hoisting may move: pure, and they cannot trap or read memory (division, shifts and the checked
    # forms can, and load reads the memory), so running them on a path that would not have run them changes nothing.
    HOISTABLE = %w[const null iconv wadd wsub wmul wneg lt.s lt.u le.s le.u eq ne and or xor not index offset
                   fadd fsub fmul fdiv fneg fconv i2f u2f lt.f le.f].freeze

    # Loop-invariant code motion: a hoistable let in a loop whose operands are all defined outside the loop moves to the
    # loop's preheader (the one block outside the loop that is the header's only other predecessor, and ends in a br to
    # the header). The preheader dominates the loop, so the operands still dominate the moved let, and the moved let runs
    # once rather than once per iteration. Moved lets can make the next ones invariant, so the loop repeats until nothing
    # moves. A loop with no preheader is left as it is.
    def hoist_invariants(out)
      rpo, preds, idom = cfg_of(out)
      place = {}
      rpo.each_with_index { |b, i| place[b] = i }
      dominates = lambda do |a, b|
        return false if place[b] < place[a]   # (a block comes after its dominators; most edges go forward)

        x = b
        found = nil
        while found.nil?
          if x == a then found = true
          elsif x == 0 || !idom.key?(x) then found = false
          else x = idom[x]
          end
        end
        found
      end
      def_block = nil
      out.each_key do |h|
        latches = (preds[h] || []).select { |p| dominates.call(h, p) }
        next if latches.empty?

        unless def_block
          def_block = {}
          out.each do |id, blk|
            blk[:phis].each { |ph| def_block[ph.name] = id }
            blk[:instrs].each { |ins| def_block[ins[1]] = id if head(ins) == "let" }
          end
        end
        body = { h => true }
        stack = latches.dup
        until stack.empty?
          b = stack.pop
          next if body.key?(b)

          body[b] = true
          (preds[b] || []).each { |p| stack << p }
        end
        outside = (preds[h] || []).reject { |p| body.key?(p) }
        next unless outside.size == 1

        pre = outside[0]
        next unless out[pre][:term][0] == "br" && out[pre][:term][1] == h

        order = body.keys.sort
        loop do
          moved = false
          order.each do |b|
            keep = []
            out[b][:instrs].each do |ins|
              movable = head(ins) == "let" && HOISTABLE.include?(head(ins[3])) &&
                PathbEgraph.regs_of(ins[3]).all? { |r| !body.key?(def_block[r]) }
              if movable
                out[pre][:instrs] << ins
                def_block[ins[1]] = pre
                @stats[:hoisted] += 1
                moved = true
              else
                keep << ins
              end
            end
            out[b][:instrs] = keep
          end
          break unless moved
        end
      end
    end

    def cse_operation?(rv)
      rv.is_a?(Array) && PURE_OP.key?(head(rv)) && !NOT_CSE_OP.key?(head(rv))
    end

    # ---- substitution and dead code --------------------------------------------------------------------------

    # x with @subst applied; x itself (not a copy) when nothing in it is replaced (no pass changes a form in place).
    def subst_deep(x)
      return x if @subst.empty?

      case x
      when Array
        y = nil
        k = 0
        n = x.size
        while k < n
          e = x[k]
          m = if e.is_a?(String)
                @subst.key?(e) ? subst_deep(e) : e
              elsif e.is_a?(Array)
                subst_deep(e)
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
      when String
        x = @subst[x] while x.is_a?(String) && @subst.key?(x)
        x
      else x
      end
    end

    # The registers that form X reads, from its operand FROM on.
    def each_reg_from(x, from, out)
      n = x.size
      while from < n
        y = x[from]
        from += 1
        if y.is_a?(String)
          out << y if y.getbyte(0) == 37   # %
        elsif y.is_a?(Array)
          each_reg_from(y, 0, out)
        end
      end
    end

    # Removes pure lets with no use, and those only the removed ones used (the same rule as pathb-ssa.rb's cleanup).
    def dce(out)
      reads = []   # every read, once for each time
      defs = {}    # a register => the let that defines it, when that may be removed
      out.each_value do |blk|
        blk[:phis].each do |ph|
          ph.inc.each_value do |v|
            if v.is_a?(Array) then each_reg_from(v, 0, reads)
            elsif reg?(v) then reads << v
            end
          end
        end
        blk[:instrs].each do |i|
          if i[0] == "let"
            each_reg_from(i, 2, reads)
            defs[i[1]] = i if pure_rv?(i[3]) || @safe_checked[i[1]]
          else
            each_reg_from(i, 1, reads)
          end
        end
        each_reg_from(blk[:term], 1, reads)
      end
      uses = {}
      reads.each { |r| uses[r] = (uses[r] || 0) + 1 if defs.key?(r) }
      work = []
      defs.each_key { |r| work << r unless uses.key?(r) }
      return if work.empty?

      dead = {}
      until work.empty?
        r = work.pop
        dead[r] = true
        reads.clear
        each_reg_from(defs[r], 2, reads)
        reads.each do |a|
          next unless defs.key?(a)

          uses[a] -= 1
          work << a if uses[a].zero?
        end
      end
      out.each_value { |blk| blk[:instrs].reject! { |i| i[0] == "let" && dead.key?(i[1]) } }
    end

    # ---- control flow: constant branches, unreachable blocks, phis ----------------------------------------------

    # Applies @subst (the replaced registers) to every phi argument, instruction and terminator.
    def apply_subst(out)
      return if @subst.size == @subst_applied   # nothing was replaced since the last time

      @subst_applied = @subst.size
      out.each_value do |blk|
        blk[:phis].each do |ph|
          ph.inc.each do |p, v|
            nv = v.is_a?(String) && !@subst.key?(v) ? v : subst_deep(v)
            ph.inc[p] = nv unless nv.equal?(v)
          end
        end
        blk[:instrs] = blk[:instrs].map { |i| head(i) == "let" ? ["let", i[1], i[2], subst_deep(i[3])] : subst_deep(i) }
        blk[:term] = subst_deep(blk[:term])
      end
    end

    # Each round: a condbr or switch on a constant becomes a br to the arm it selects; blocks no longer reachable
    # are removed; phi arguments from removed edges are dropped; a phi whose arguments are all one operand (self
    # references ignored) is replaced by it; a phi nothing uses is removed. Repeats until nothing changes, because a
    # replaced phi can make a branch constant. Every edge removed takes its phi arguments with it, so each phi keeps
    # exactly one argument per predecessor.
    def fold_control(out)
      @cfg = nil
      first = true
      loop do
        changed = fold_branches(out)
        changed = true if remove_unreachable(out)
        changed = true if (first || changed) && prune_phi_args(out)   # (the same edges: nothing to drop)
        first = false
        changed = true if replace_phis(out)
        apply_subst(out)
        changed = true if remove_dead_phis(out)
        break unless changed
      end
    end

    # The value of a constant operand, canonical for its type (the interpreter's `val`), or nil for anything else.
    # The literal may be decimal or hexadecimal (`0x1`, the printer's form of many bool and unsigned constants).
    def const_int(op)
      return nil unless op.is_a?(Array) && (op[0] == "const" || op[0] == "null")
      return 0 if op[0] == "null" && op.size == 2 && ptr_ty?(op[1])
      return nil unless op[0] == "const" && op.size == 3 && (int_ty?(op[1]) || ptr_ty?(op[1]))

      v = literal_int(op[2])
      v.nil? ? nil : canon(v, op[1])
    end

    # /\A-?\d+\z/ and /\A-?0x\h+\z/i and the float literal /\A-?\d+(\.\d+)?([eE][-+]?\d+)?\z/ as character scans: the
    # script world has no Regexp. digits_from(s, i) is the index after the run of digits starting at i (i when none).
    # (on the bytes, with no string per character: the digits are ASCII, so a byte index is a character index up to there)
    def digits_from(s, i)
      n = s.bytesize
      while i < n
        c = s.getbyte(i)
        break unless c >= 48 && c <= 57

        i += 1
      end
      i
    end

    def decimal_literal?(s)
      i = s.start_with?("-") ? 1 : 0
      j = digits_from(s, i)
      j > i && j == s.size
    end

    def hex_literal?(s)
      i = s.start_with?("-") ? 1 : 0
      return false unless s.size > i + 2 && s[i] == "0" && (s[i + 1] == "x" || s[i + 1] == "X")

      i += 2
      n = s.bytesize
      while i < n
        c = s.getbyte(i)
        return false unless (c >= 48 && c <= 57) || (c >= 97 && c <= 102) || (c >= 65 && c <= 70)

        i += 1
      end
      true
    end

    # A float literal as printed in the IR: an integer or a decimal, with an optional exponent.
    def float_literal?(s)
      i = s.start_with?("-") ? 1 : 0
      j = digits_from(s, i)
      return false if j == i
      if s[j] == "."
        k = digits_from(s, j + 1)
        return false if k == j + 1
        j = k
      end
      if s[j] == "e" || s[j] == "E"
        j += 1
        j += 1 if s[j] == "-" || s[j] == "+"
        k = digits_from(s, j)
        return false if k == j
        j = k
      end
      j == s.size
    end

    def literal_int(s)
      return Integer(s, 10) if decimal_literal?(s)
      return nil unless hex_literal?(s)

      neg = s.start_with?("-")
      digits = neg ? s[3..] : s[2..]
      val = 0
      i = 0
      n = digits.bytesize
      while i < n
        b = digits.getbyte(i)
        d = if b >= 48 && b <= 57
              b - 48
            elsif b >= 97 && b <= 102
              b - 87
            else
              b - 55
            end
        val = (val << 4) | d
        i += 1
      end
      neg ? -val : val
    end

    # The br that a constant condbr or switch selects: a condbr takes its true arm when the value is nonzero; a
    # switch takes the first case equal to the value, else the default (the interpreter's rule).
    def selected_br(term)
      case term[0]
      when "condbr"
        c = const_int(term[1])
        ["br", c.zero? ? term[3] : term[2]] unless c.nil?
      when "switch"
        c = const_int(term[1])
        return nil if c.nil?

        hit = term[2].find { |v, _| v == c }
        ["br", hit ? hit[1] : term[3]]
      end
    end

    def fold_branches(out)
      changed = false
      out.each_value do |blk|
        br = selected_br(blk[:term])
        next unless br

        @stats[blk[:term][0] == "condbr" ? :condbr_folded : :switch_folded] += 1
        blk[:term] = br
        changed = true
      end
      changed
    end

    def remove_unreachable(out)
      seen = { 0 => true }
      stack = [0]
      until stack.empty?
        succs(out.fetch(stack.pop)[:term]).each do |s|
          next if seen[s]

          seen[s] = true
          stack << s
        end
      end
      dead = out.keys.reject { |b| seen[b] }
      dead.each { |b| out.delete(b) }
      @stats[:blocks_removed] += dead.size
      dead.any?
    end

    # The phi arguments of a block are exactly its predecessors (a predecessor is a block with an edge to it).
    def prune_phi_args(out)
      preds = {}   # of each block with phis
      out.each { |b, blk| preds[b] = {} unless blk[:phis].empty? }
      return false if preds.empty?

      out.each do |b, blk|
        succs(blk[:term]).each { |s| preds[s][b] = true if preds.key?(s) }
      end
      changed = false
      preds.each do |b, from|
        out[b][:phis].each do |ph|
          next if ph.inc.all? { |p, _v| from.key?(p) }

          ph.inc.keys.each { |p| ph.inc.delete(p) unless from.key?(p) }
          changed = true
        end
      end
      changed
    end

    # The one operand of the arguments of PH (as @subst has them) that are not PH itself, or nil when there are more, or none.
    def only_operand(ph)
      only = nil
      name = ph.name
      ph.inc.each_value do |v|
        v = subst_deep(v) if !v.is_a?(String) || @subst.key?(v)
        next if v == name || v.eql?(only)

        if only.nil?
          only = v
        elsif v.is_a?(String) && only.is_a?(String)
          return nil
        else   # two forms, or a form and a string: compared as printed
          others = ph.inc.values.map { |x| subst_deep(x) }.reject { |x| x == name }
          return one_operand?(others) ? others.first : nil
        end
      end
      only
    end

    def replace_phis(out)
      changed = false
      out.each_value do |blk|
        blk[:phis].reject! do |ph|
          only = only_operand(ph)
          next false if only.nil?

          @subst[ph.name] = only
          @stats[:phis_replaced] += 1
          changed = true
        end
      end
      changed
    end

    # Marks as live the phis that form X reads, from its operand FROM on.
    def mark_phis(x, from, by_name, live, work)
      n = x.is_a?(Array) ? x.size : 0
      while from < n
        y = x[from]
        from += 1
        if y.is_a?(String) then mark_phi(y, by_name, live, work)
        elsif y.is_a?(Array) then mark_phis(y, 0, by_name, live, work)
        end
      end
    end

    def mark_phi(r, by_name, live, work)
      return unless r.start_with?("%") && !live[r] && (ph = by_name[r])

      live[r] = true
      work << ph
    end

    # A phi with no use is removed, as the converter's cleanup does; a phi used only by itself is kept.
    # A phi is live when a live use reads it: a use by an instruction or a terminator, or by a live phi (its operand
    # from a predecessor). A phi that is live only through a cycle of phis that nothing else reads is dead, and is removed.
    def remove_dead_phis(out)
      by_name = {}
      out.each_value { |blk| blk[:phis].each { |ph| by_name[ph.name] = ph } }
      return false if by_name.empty?

      live = {}
      work = []   # live phis whose operands are still to be marked
      out.each_value do |blk|
        blk[:instrs].each { |i| mark_phis(i, head(i) == "let" ? 2 : 1, by_name, live, work) }
        mark_phis(blk[:term], 1, by_name, live, work)
      end
      until work.empty?
        work.pop.inc.each_value { |v| v.is_a?(String) ? mark_phi(v, by_name, live, work) : mark_phis(v, 0, by_name, live, work) }
      end
      changed = false
      out.each_value do |blk|
        blk[:phis].reject! do |ph|
          next false if live[ph.name]

          @stats[:phis_removed] += 1
          changed = true
        end
      end
      changed
    end
  end
  # ---- block chains ----------------------------------------------------------------------------------------------
  # A block whose only successor is a block that has no other predecessor and no phis is merged with it: the two are
  # one block, the one the dispatch loop runs without a transition between them. The entry (block 0) is never merged
  # into another block. Mutates fn.blocks and returns the function.
  def self.merge_chains(fn)
    blocks = fn.blocks
    succs = lambda do |t|
      case t[0]
      when "br" then [t[1]]
      when "condbr" then [t[2], t[3]]
      when "switch" then t[2].map { |_, x| x } + [t[3]]
      else []
      end
    end
    loop do
      preds = Hash.new { |h, k| h[k] = [] }
      blocks.each { |id, b| succs.call(b[:term]).uniq.each { |s| preds[s] << id } }
      merged = blocks.keys.sort.any? do |a|
        term = blocks[a][:term]
        next false unless term[0] == "br"
        b = term[1]
        next false if b == a || b == 0 || preds[b] != [a] || !blocks[b][:phis].empty?

        blocks[a][:instrs] += blocks[b][:instrs]
        blocks[a][:term] = blocks[b][:term]
        blocks.each_value do |sb|
          sb[:phis].each { |ph| ph.inc[a] = ph.inc.delete(b) if ph.inc.key?(b) }
        end
        blocks.delete(b)
        true
      end
      break unless merged
    end
    fn
  end

  # ---- the dispatch loop -----------------------------------------------------------------------------------------
  # The function as one loop. A dispatch block switches on a state slot to the block to run, and every edge goes through
  # a block that sets the state and returns to the dispatch (the unreachable block is the switch's default). A register
  # that crosses blocks, and every phi, becomes a slot: its value is stored where it is defined and loaded where it is
  # used, so no block depends on another's dominance. The result has no phis and every use is local to its block, so it
  # is valid SSA, and it runs the same as the input (the check compares them). A backend without arbitrary control flow
  # lowers it as one loop with a switch. The block 0 stays the entry: its code runs once, and a jump back to it is an arm.
  # Returns nil for a function this form does not take: a value that crosses blocks and is an aggregate (its slot would
  # need the struct layout, which the e-graph does not have). Such a function is left as it is.
  def self.dispatch_structurize(fn)
    blocks = fn.blocks
    defs = {}     # register => block that defines it (a parameter: block 0)
    types = {}    # register => IR type
    fn.params[1..].each { |p| defs[p[1]] = 0; types[p[1]] = p[3] }
    blocks.each do |id, blk|
      blk[:phis].each { |ph| defs[ph.name] = id; types[ph.name] = ph.type }
      blk[:instrs].each do |i|
        next unless head(i) == "let"

        defs[i[1]] = id
        types[i[1]] = i[2]
      end
    end
    # the uses of each register, by block: a use in a phi's operand is a use in the predecessor it comes from
    uses = Hash.new { |h, k| h[k] = [] }
    blocks.each do |id, blk|
      blk[:instrs].each { |i| regs_of(head(i) == "let" ? i[2..] : i[1..]).each { |r| uses[r] << id } }
      regs_of(blk[:term][1..]).each { |r| uses[r] << id }
    end
    blocks.each do |id, blk|
      blk[:phis].each { |ph| ph.inc.each { |pred, v| regs_of(v).each { |r| uses[r] << pred } } }
    end
    phi_names = blocks.values.flat_map { |b| b[:phis].map(&:name) }
    demoted = {}
    defs.each_key { |r| demoted[r] = true if phi_names.include?(r) || uses[r].any? { |u| u != defs[r] } }
    demoted.each_key { |r| dispatch_size(types[r]) }   # raises Unsupported for an aggregate
    # every register, not only the crossing ones: the emitter takes scalars only, so an aggregate value (a struct
    # local, which block merging can leave inside one block) refuses the function as before
    types.each_value { |t| dispatch_size(t) }

    slot = ->(r) { "__dsp#{r[1..]}" }                     # the slot of register r
    slot_ref = ->(r) { "$\"#{slot.call(r)}\"" }
    state = "$\"__dsp_state\""
    dispatch = blocks.keys.max + 1
    unreachable = dispatch + 1
    next_id = unreachable + 1
    counter = 0
    fresh = -> { counter += 1; "%dsp#{counter}" }
    edges = {}                                             # [from, to] => the block that sets the state for it

    out = {}
    blocks.each do |id, blk|
      loads = {}                                           # register => the load that gives it here
      rewrite = nil
      rewrite = lambda do |x|
        case x
        when Array then x.map { |y| rewrite.call(y) }
        when String
          if reg?(x) && demoted[x] && defs[x] != id
            loads[x] ||= begin
              name = fresh.call
              [F("(let #{name} #{sx(types[x])} (load #{sx(types[x])} #{slot_ref.call(x)}))"), name]
            end
            loads[x][1]
          else
            x
          end
        else x
        end
      end
      body = []
      blk[:instrs].each do |i|
        ri = rewrite.call(i)
        body << ri
        if head(i) == "let" && demoted[i[1]]
          body << F("(store #{sx(types[i[1]])} #{slot_ref.call(i[1])} #{i[1]})")
        end
      end
      prepend = []
      if id == 0
        fn.params[1..].each do |p|
          prepend << F("(store #{sx(p[3])} #{slot_ref.call(p[1])} #{p[1]})") if demoted[p[1]]
        end
      end
      blk[:phis].reverse_each do |ph|
        prepend << F("(let #{ph.name} #{sx(ph.type)} (load #{sx(ph.type)} #{slot_ref.call(ph.name)}))")
      end
      unless prepend.empty?
        body.each { |x| prepend << x }
        body = prepend
      end
      blocks.each_value do |succ|
        succ[:phis].each do |ph|
          next unless ph.inc.key?(id)

          body << F("(store #{sx(ph.type)} #{slot_ref.call(ph.name)} #{sx(rewrite.call(ph.inc[id]))})")
        end
      end
      term = rewrite.call(blk[:term])
      target = lambda do |t|
        edges[[id, t]] ||= next_id.tap { next_id += 1 }
        edges[[id, t]]
      end
      term = case term[0]
             when "br" then ["br", target.call(term[1])]
             when "condbr" then ["condbr", term[1], target.call(term[2]), target.call(term[3])]
             when "switch"
               ["switch", term[1], term[2].map { |v, t| [v, target.call(t)] }, target.call(term[3])]
             else term
             end
      out[id] = { phis: [], instrs: loads.values.map(&:first) + body, term: term }
    end

    # the dispatch, the unreachable default, and an edge block per edge: it sets the state and returns to the dispatch
    out[dispatch] = { phis: [], instrs: [F("(let %dstate int (load int #{state}))")],
                      term: ["switch", "%dstate", blocks.keys.sort.map { |k| [k, k] }, unreachable] }
    out[unreachable] = { phis: [], instrs: [], term: ["unreachable"] }
    edges.each do |(from, to), eb|
      out[eb] = { phis: [], instrs: [F("(store int #{state} (const int #{to}))")], term: ["br", dispatch] }
    end
    header = fn.header + [F("(slot \"__dsp_state\" int 4 4)")] +
             demoted.keys.map { |r| size = dispatch_size(types[r]); F("(slot \"#{slot.call(r)}\" #{sx(types[r])} #{size} #{size})") }
    EFn.new(fn.name, fn.ret, fn.params, header, out)
  rescue Unsupported
    nil
  end

  # The size of a scalar slot of type t (the layout of INT_TYPES, pointers and the floating types).
  def self.dispatch_size(t)
    return 8 if head(t) == "ptr"

    { "float" => 4, "double" => 8, "bool" => 1 }.fetch(t) { INT_TYPES.fetch(t) { raise Unsupported, "slot of type #{sx(t)}" }[0] / 8 }
  end

  # The dispatch form as flat IR, the structured form a backend that takes flat IR lowers (scripts/pathb-wasm-emit.rb):
  # one loop around a switch on the state slot. Each original block is an arm; a jump to a block stores its id in the state
  # and continues the loop. The edge blocks of dispatch_structurize are not arms: a jump through one does its store and
  # continues. Returns the function as a flat IR form, or nil when the form is not a dispatch form.
  def self.flat_from_dispatch(dfn)
    dispatch = dfn.blocks.keys.find do |id|
      t = dfn.blocks[id][:term]
      t[0] == "switch" && t[1] == "%dstate"
    end
    return nil unless dispatch

    unreachable = dfn.blocks[dispatch][:term][3]
    edge = lambda do |id|
      b = dfn.blocks[id]
      b && b[:term] == ["br", dispatch] && b[:instrs].all? { |i| head(i) == "store" }
    end
    types = {}
    dfn.params[1..].each { |p| types[p[1]] = p[3] }
    dfn.blocks.each_value do |b|
      b[:instrs].each { |i| types[i[1]] = i[2] if head(i) == "let" }
    end
    state = "$\"__dsp_state\""
    goto = lambda do |x|
      if x == dispatch
        [F("(continue)")]
      elsif edge.call(x)
        dfn.blocks[x][:instrs] + [F("(continue)")]
      else
        [F("(store int #{state} (const int #{x}))"), F("(continue)")]
      end
    end
    term = lambda do |t, op_type|
      case t[0]
      when "br" then goto.call(t[1])
      when "condbr"
        [["if", t[1], ["then", *goto.call(t[2])], ["else", *goto.call(t[3])]]]
      when "switch"
        arms = t[2].flat_map { |v, x| [F("(case (const #{sx(op_type)} #{v}))"), *goto.call(x)] }
        [["switch", t[1], ["body", ["block", *arms, F("(default)"), *goto.call(t[3])]]]]
      when "ret" then [t[1] ? ["return", t[1]] : ["return"]]
      when "unreachable" then [["unreachable"]]
      else raise Unsupported, "terminator #{head(t)}"
      end
    end
    arms = dfn.blocks.keys.reject { |id| id == dispatch || id == unreachable || edge.call(id) }.sort.flat_map do |id|
      b = dfn.blocks[id]
      sel_type = types.fetch(b[:term][1].is_a?(String) ? b[:term][1] : "", "int")
      [F("(case (const int #{id}))"), *b[:instrs], *term.call(b[:term], sel_type)]
    end
    arms << F("(default)") << ["unreachable"]
    # The slots of the dispatch form (the registers that cross blocks, and the state) are locals of the function: a
    # slot's stores and loads are sets and reads of its local. That is the same value (each register is defined before
    # its uses, so a load reads the last store on every path), without the memory traffic of a frame in the memory, which
    # made the form several times slower than the flat IR. The locals are declared before the loop, as lets.
    locals = {}     # the slot's reference (a $"name" form) => the local's name
    dispatch_slots = []   # the raw names of the dispatch slots (the function's own slots stay)
    decls = []
    dfn.header.each do |x|
      next unless head(x) == "slot" && x[1].raw.start_with?('"__dsp')   # the dispatch's slots, not the function's own

      name = x[1].raw[1..-2]                          # the name without its quotes
      dispatch_slots << x[1].raw
      reg = "%sl#{name[1..]}"                         # __dsp0 => %sl_dsp0
      locals[F("$\"#{name}\"")] = reg
      zero = head(x[2]) == "ptr" ? F("(null)") : F("(const #{sx(x[2])} 0)")
      decls << ["let", reg, x[2], zero]
    end
    local_rewrite = lambda do |x|
      return x unless x.is_a?(Array)
      if head(x) == "load" && x.length == 3 && locals.key?(x[2])
        locals[x[2]]
      elsif head(x) == "store" && x.length == 4 && locals.key?(x[2])
        ["set", locals[x[2]], local_rewrite.call(x[3])]
      else
        x.map { |y| local_rewrite.call(y) }
      end
    end
    header = dfn.header.reject do |x|
      %w[ssa-promoted ssa-function ret params].include?(head(x)) || (head(x) == "slot" && dispatch_slots.include?(x[1].raw))
    end
    state_local = locals.fetch(F("$\"__dsp_state\""))
    body = ["block", *decls, F("(set #{state_local} (const int 0))"),
            ["loop", ["body", F("(let %dstate int #{state_local})"),
                      ["switch", "%dstate", ["body", ["block", *arms]]]],
             ["step"]]]
    ["function", dfn.name, dfn.ret, dfn.params, *header, local_rewrite.call(body)]
  end

  # The registers named in x (strings that start with %).
  def self.regs_of(x)
    case x
    when Array then x.flat_map { |y| regs_of(y) }
    when String then reg?(x) ? [x] : []
    else []
    end
  end

  # One form read from SSA text: the parts of a rewritten function are built from text, so their objects are the reader's.
  def self.F(text) = read_forms(text).first

end

# ---- command line ---------------------------------------------------------------------------------------------

def egraph_cli(argv)
  opts = { iters: 8, nodes: 2000 }
  check = false
  stats = false
  file = nil
  until argv.empty?
    a = argv.shift
    case a
    when "--check" then check = true
    when "--stats" then stats = true
    when "--iters" then opts[:iters] = Integer(argv.shift, 10)
    when "--nodes" then opts[:nodes] = Integer(argv.shift, 10)
    when "--dispatch" then opts[:dispatch] = true
    when "--cost"
      model = argv.shift.to_s.to_sym
      unless PathbEgraph::Optimizer::COST_MODELS.include?(model)
        $stderr.write "pathb-egraph: --cost nodes or weighted\n"
        return 1
      end
      opts[:cost] = model
    else file = a
    end
  end
  unless file
    $stderr.write "usage: pathb-egraph.rb [--check] [--stats] [--iters N] [--nodes N] [--cost nodes|weighted] [--dispatch] FILE.ssa\n"
    return 1
  end

  text = file == "-" ? $stdin.read : File.read(file)
  if check
    fns = read_forms(text).select { |f| head(f) == "ssa-function" }
    fns.each { |f| PathbEgraph.verify(PathbEgraph.parse_fn(f)) }
    $stderr.write "pathb-egraph: #{fns.size} functions verified\n"
    return 0
  end
  out, st = PathbEgraph.optimize_module(text, **opts)
  puts out
  if stats
    $stderr.write "pathb-egraph: #{st[:functions]} functions, lets #{st[:lets_before]} -> #{st[:lets_after]} " \
         "(pure #{st[:pure_before]} -> #{st[:pure_after]}), e-nodes #{st[:enodes_input]} + #{st[:enodes_added]} added, " \
         "#{st[:iterations]} iterations, saturated #{st[:saturated]} blocks, cut by iterations #{st[:cut_iters]}, " \
         "cut by nodes #{st[:cut_nodes]}, folded #{st[:condbr_folded]} condbr and #{st[:switch_folded]} switch, " \
         "removed #{st[:blocks_removed]} blocks, #{st[:phis_replaced]} phis replaced, #{st[:phis_removed]} dead phis, " \
         "common subexpressions across blocks #{st[:cse]}, " \
         "loads merged #{st[:loads_merged]}, " \
         "stores forwarded #{st[:stores_forwarded]}, dead stores removed #{st[:stores_removed]}\n"
  end
  0
rescue Fail, Unsupported => e
  $stderr.write "pathb-egraph: #{e.message}\n"
  1
rescue SystemCallError => e
  $stderr.write "pathb-egraph: #{e.message}\n"
  1
end

def main(argv)
  egraph_cli(argv)
end

# pathb-structure.rb requires this file for its parser, so the command line runs only as the program.
if $0 == __FILE__
  rc = main(ARGV)
  exit(rc) if rc != 0
end
