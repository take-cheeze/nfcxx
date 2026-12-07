# frozen_string_literal: true

require_relative 'branch_hints'
require_relative 'tagged_fixnum'
require_relative 'fixpoint'
require_relative 'numeric_flow'
require_relative 'bytecode_ir'
require_relative 'bytecode_ir_regions'

# CodeGen: NUMERIC_OPERAND_PROOF.
#
# FIXNUM_OPERAND_PROOF answers "is this register a small Integer", which is what
# a bare `mrb_fixnum()` needs. This answers the weaker "is it an Integer (fixnum
# or bigint) or a Float", which is all mruby's own numeric helpers need: with
# both operands proven, a guarded arm keeps its inline tiers but its last-resort
# else calls the core body (mrb_num_add/sub/mul, bc2cpp_num_div, bc2cpp_num_cmp)
# instead of a dynamic send. Overflow to a bigint stays inside those helpers,
# never in a C `mrb_int`.
#
# The sources live in NumericFlow (a forward dataflow, so loops and joins are
# handled); this file wires the whole-program facts it consumes and emits the
# arms. Every fact is an unguarded proof: a hint or a runtime guard never counts.
# Files: codegen_numeric_args.rb (pooled arguments), _ivars.rb, _returns.rb (also
# the core-send result rules) and _consts.rb.
class CodeGen
  NUMERIC_PROOF_NOTE = '  // NUMERIC_OPERAND_PROOF %s -- both operands proven Integer/Float; core body, no dynamic send'

  # Classes whose Integer/Float bodies the numeric arms may call directly.
  NUMERIC_OP_OWNERS = %w[Integer Float Numeric].freeze
  NUMERIC_MASK_NAMES = NumericFlow.mask_names

  # NumericFlow's view of this CodeGen's facts.
  class NumericOracle
    def initialize(codegen)
      @cg = codegen
    end

    def entry_mask(irep, reg)
      @cg.numeric_entry_mask(irep, reg)
    end

    def const_mask(insn)
      @cg.numeric_const_mask(insn)
    end

    def ivar_slots(irep)
      @cg.numeric_ivar_slots(irep)
    end

    def ivar_entry_mask(irep, name)
      @cg.numeric_ivar_entry_mask(irep, name)
    end

    def ivar_fact_mask(irep, name)
      @cg.numeric_ivar_fact_mask(irep, name)
    end

    def nil_raises?(sym)
      @cg.numeric_nil_raises?(sym)
    end

    def send_mask(irep, index, insn, state)
      @cg.numeric_send_mask(irep, index, insn, state)
    end

    def class_test(irep, index, insn, _state) = @cg.class_test_for(irep, index, insn)
    def noreturn_call?(irep, index, insn) = @cg.class_narrowing_noreturn_call?(irep, index, insn)
    def class_narrowing_active? = @cg.class_narrowing_enabled?
    def const_lookup_quiet? = @cg.const_missing_free?
    def class_eq_test(irep, index, insn, marker) = @cg.class_eq_test(irep, index, insn, marker)
    def note_class_test(irep, index, codes, slots, pred) = @cg.note_class_test(irep, index, codes, slots, pred)

    def index_mask(irep, index, insn, state)
      @cg.element_index_mask(irep, index, insn, state)
    end

    def aref_mask(irep, index, insn, _state)
      @cg.tuple_aref_mask(irep, index, insn)
    end

    def upvar_mask(irep, insn)
      @cg.numeric_upvar_mask(irep, insn)
    end

    # A Symbol literal in a register carries the Symbol bit, as it does in the exact-class run; the
    # consumers of the numeric masks are audited in docs/bc2cpp-symbol-class.md. TrueClass and FalseClass stay OTHER.
    def literal_class_mask(insn)
      %i[LOADSYM SYMBOL INTERN].include?(insn.op) ? @cg.numeric_loadsym_bit : nil
    end

    def pool_mask(irep, insn)
      entry = insn.pool_index && irep.pool[insn.pool_index.to_i]
      return NumericFlow::OTHER unless entry.is_a?(Hash)

      case entry[:type]
      when :float then NumericFlow::FLT
      when :int32, :int64, :bigint then NumericFlow::INT
      else NumericFlow::OTHER
      end
    end

    def op_native?(sym)
      @cg.numeric_op_native?(sym)
    end

    def false_class_bit = @cg.numeric_false_class_bit
  end

  # Drop every memoized flow. Called once the proofs the flow reads are final
  # (compile probes run earlier with weaker facts).
  def reset_numeric_flow!
    @numeric_states = {}
    @numeric_writes = {}
    @numeric_oracle = NumericOracle.new(self)
    @numeric_op_native = {}
  end

  def numeric_op_native?(sym)
    @numeric_op_native ||= {}
    return @numeric_op_native[sym] if @numeric_op_native.key?(sym)

    @numeric_op_native[sym] = builtin_class_send_safe?(sym, NUMERIC_OP_OWNERS) ? true : false
  end

  # The MethodDef whose body (blocks included) contains +irep+, nil for a class
  # body or the root.
  def numeric_owner_of(irep)
    entry_arg_body_owner[irep.label]
  end

  # nil answers +sym+ only by raising NoMethodError: no method_missing anywhere that could see nil, and no
  # definition on nil's lookup path -- native (NativeOwnerMap.nil_native_answers), program, foreign Ruby or dynamic,
  # including on a module a native or program include adds to it.
  def numeric_nil_raises?(sym)
    # Not memoized for a core body, which compiles with the closed world withheld (see lexical_const_info).
    return false if @closed_world.nil?

    @numeric_nil_raises ||= {}
    return @numeric_nil_raises[sym] if @numeric_nil_raises.key?(sym)

    answers = @nil_native_answers
    @numeric_nil_raises[sym] =
      !answers.nil? && !answers.names.nil? && !answers.names.include?(sym) && @closed_world.global_refusal.nil? &&
      @closed_world.method_missing_classes.empty? && numeric_nil_ruby_free?(sym, answers.modules)
  end

  def numeric_nil_ruby_free?(sym, native_modules)
    modules = mixin_closure(nil_ancestor_modules | native_modules)
    modules.none? { |mod| @unknown_mixins.include?(mod) } &&
      (@registry[sym] || []).none? { |d| modules.include?(d.owner) } &&
      @closed_world.nil_foreign_definition_free?(sym, modules.to_a)
  end

  # The facts that feed each other -- pooled entry arguments, ivar classes, return
  # classes and constants -- as one least fixpoint of may-sets: every fact starts
  # empty and only grows, and a fact that reaches an unmodelled class is dropped
  # for good. Any post-fixpoint is sound (each value stored, passed or returned
  # has its class in the set, by induction over the events of one run) and the
  # sets only grow, so it terminates. Flows are re-run for exactly the ireps
  # whose inputs changed.
  def compute_numeric_facts
    reset_numeric_flow!
    setup_numeric_entry_args
    setup_numeric_ivar_groups
    setup_lcf_rows
    setup_frozen_tables
    setup_numeric_returns
    setup_tuple_returns
    setup_numeric_consts
    # The numeric flow reads the exact-class flow, which reads
    # none of the numeric pools, so it is final before the first numeric pass.
    compute_return_classes
    reset_numeric_flow!
    Fixpoint.iterate('CodeGen numeric facts (entry args, ivar groups, returns, tuples, constants)', Fixpoint::GROWTH_LIMIT) do
      changed = grow_entry_arg_numeric
      changed |= grow_numeric_ivar_groups
      changed |= grow_numeric_returns
      changed |= grow_tuple_returns
      changed |= grow_numeric_consts
      changed
    end
  end

  def numeric_states_for(irep)
    reset_numeric_flow! unless @numeric_states
    return @numeric_states[irep.label] if @numeric_states.key?(irep.label)

    writes = {}
    @numeric_writes[irep.label] = writes
    @numeric_states[irep.label] = BytecodeIR::NumericClasses.states(irep, @numeric_oracle, fixnum_proof_ctx(irep)[:upvars], writes)
  end

  # Forget the flow of +label+ and of every block nested in it: those read its
  # registers through GETUPVAR (numeric_upvar_mask).
  def numeric_invalidate(label)
    stack = [label]
    until stack.empty?
      cur = stack.pop
      @numeric_states.delete(cur)
      @numeric_writes.delete(cur)
      stack.concat(Array(@ireps[cur]&.reps))
    end
  end

  # child irep label -> [parent irep, index of the BLOCK/LAMBDA creating it].
  def numeric_block_parents
    @numeric_block_parents ||= begin
      map = {}
      @ireps.each_value do |parent|
        BytecodeIR.for(parent).each_with_op(*BytecodeIR::Ops::LITERAL_PROC) do |insn, idx|
          child = parent.reps[insn.block_index.to_i]
          map[child] = [parent, idx] if child
        end
      end
      map
    end
  end

  # A local of an enclosing method, read by a block through GETUPVAR. The block
  # runs after the closure is created and sees the local as it was then or as any
  # later write of the defining frame left it, so the class set is the defining
  # irep's state at the creating BLOCK joined with everything ever stored into the
  # register there. A register a nested block writes (SETUPVAR) is unknown.
  def numeric_upvar_mask(irep, insn)
    index, level = insn.upvar_ref
    return NumericFlow::OTHER unless index

    cur = irep
    ancestor = nil
    creation = nil
    (level + 1).times do
      link = numeric_block_parents[cur.label]
      return NumericFlow::OTHER unless link

      ancestor, creation = link
      cur = ancestor
    end
    return NumericFlow::OTHER if fixnum_proof_ctx(ancestor)[:upvars].include?(index)

    states = numeric_states_for(ancestor)
    state = states && states[creation]
    return NumericFlow::OTHER unless state && index < ancestor.nregs.to_i

    state[index] | (@numeric_writes[ancestor.label][index] || 0)
  end

  # Class set of register +reg+ as read by the instruction at +idx+: 0 when the
  # instruction is unreached, nil when the irep is not modelled or a nested block
  # may write the register.
  def numeric_raw_mask(irep, idx, reg, owner_def)
    return nil unless irep && idx && reg && owner_def

    states = numeric_states_for(irep)
    return nil unless states

    state = states[idx]
    return 0 unless state

    r = reg.to_i
    return nil if r >= irep.nregs.to_i || fixnum_proof_ctx(irep)[:upvars].include?(r)

    state[r]
  end

  # numeric_raw_mask restricted to a provably Integer/Float register, else nil.
  def numeric_operand_mask(irep, idx, reg, owner_def)
    mask = numeric_raw_mask(irep, idx, reg, owner_def)
    NumericFlow.numeric?(mask) ? mask : nil
  end

  # Class-set names for the diagnostic and the report, e.g. "INT|NIL".
  def numeric_mask_name(mask)
    found = numeric_mask_classes(mask)
    found.empty? ? 'NONE' : found.join('|')
  end

  # Class-name collection behind numeric_mask_name, without the display join.
  def numeric_mask_classes(mask)
    found = NUMERIC_MASK_NAMES.filter_map { |position, name| name if mask[position] == 1 }
    @lcf_rows&.kinds&.each { |k| found << @lcf_rows.name(k.bit) if mask[k.bit.bit_length - 1] == 1 }
    @frozen_tables&.each_shape_in(mask) { |s| found << @frozen_tables.name(s.bit) }
    found << 'SYM' if frozen_symbol_bit && mask.anybits?(frozen_symbol_bit)
    found
  end

  # One line per fact, sorted, for the bc2cpp.rb diagnostic (and the coverage
  # report, which counts them).
  def numeric_facts_report
    lines = []
    (@entry_arg_numeric || {}).each do |(label, k), mask|
      d = @owner_of[label]
      lines << "  NUMARG #{d ? "#{d.owner}##{d.name}" : "<irep #{label}>"} arg#{k} (#{numeric_mask_name(mask)})"
    end
    (@numeric_ivar_groups || {}).each_value do |g|
      lines << "  NUMIVAR #{g.family}#@#{g.name} (#{numeric_mask_name(g.mask)})" unless g.failed
    end
    (@numeric_return || {}).each { |name, mask| lines << "  NUMRET #{name} (#{numeric_mask_name(mask)})" }
    (@numeric_const_groups || {}).each_value do |g|
      lines << "  NUMCONST #{g.name} (#{numeric_mask_name(g.mask)})" unless g.failed
    end
    lines.concat(tuple_facts_report)
    lines.sort
  end

  # The Fixnum tier of every ADD/SUB/MUL-family arm: the result is stored as an immediate only when it is
  # FIXABLE, else mrb_num_* runs Integer#+ etc. and builds the heap Integer or bigint (TAGGED_FIXNUM,
  # tagged_fixnum.rb). The operands must be immediates, hence the callers' Fixnum pair test.
  # +fits+: the result is proven FIXABLE (FIXNUM_GUARD_BOUNDS), so the tier has no overflow arm.
  def fixnum_exact_tier(name, dest, rhs, fits: false)
    # Integer rhs is a bare literal; String rhs is either a register ref ("rN") or literal text.
    register = rhs.is_a?(String) && rhs.start_with?('r')
    rhs = register ? rhs : "mrb_fixnum_value(#{rhs})"
    fits ? TaggedFixnum.tier_fits(name, dest, rhs) : TaggedFixnum.tier(name, dest, rhs)
  end

  # INTEGER_OPERAND_PROOF: with both operands proven Integer (fixnum or bigint, never a Float) the Float arms are
  # dead, so a site keeps its Fixnum tier and calls mruby's Integer body (mrb_num_*, bc2cpp_num_cmp/div) for the rest,
  # which computes a heap Integer, a bigint and an overflow as OP_ADD & co. do. BC2CPP_INTEGER_OPERAND_PROOF=0 keeps them.
  def integer_operand_proof_enabled?
    ENV['BC2CPP_INTEGER_OPERAND_PROOF'] != '0'
  end

  # Both operands of +name+ are proven Integer and +name+ is the core body (a bigint operand sends it in vm.c).
  # +arg_reg+ nil: an immediate (a Fixnum) is the right operand.
  def integer_operand_pair?(name, dest_reg, arg_reg, irep, idx, owner_def, reg_offset)
    return false unless integer_operand_proof_enabled? && numeric_op_native?(name)

    [dest_reg, arg_reg].compact.all? do |reg|
      mask = numeric_operand_mask(irep, idx, unshift_proof_reg(reg, reg_offset), owner_def)
      mask && (mask & ~NumericFlow::INT).zero?
    end
  end

  # A NUMERIC_OPERAND_PROOF arm too: the note keeps that tag, which the site counts and checks read.
  INTEGER_PROOF_NOTE = '  // NUMERIC_OPERAND_PROOF %s INTEGER_OPERAND_PROOF -- operands proven Integer; no Float arm'

  # `d = d op rhs` for + - *: the Fixnum tier, and every other operand pair (a heap Integer, a bigint, an
  # overflow) in one mrb_num_* call. bc2cpp_fixnum_* leaves +d+ untouched when it reports overflow.
  def integer_arith_tier(name, dest, rhs, fixnum_test, fits: false)
    helper, slow = TaggedFixnum::OPS.fetch(name)
    reg = RegName[dest]
    if fits
      return "#{format(INTEGER_PROOF_NOTE, ":#{name}")}\n" \
             "  if (#{BranchHints.likely(fixnum_test)}) { #{TaggedFixnum.tier_fits(name, dest, rhs)} } " \
             "else { #{reg} = #{slow}(M, #{reg}, #{rhs}); }\n"
    end
    "#{format(INTEGER_PROOF_NOTE, ":#{name}")}\n" \
      "  if (#{BranchHints.unlikely("!(#{fixnum_test}) || #{helper}(#{reg}, #{rhs}, #{reg})")}) " \
      "{ #{reg} = #{slow}(M, #{reg}, #{rhs}); }\n"
  end

  # The ordering compare of two proven Integers: tagged words, else mrb_cmp (cmpnum, as Integer#< runs it).
  def integer_compare_tier(sym, dest, src)
    d = RegName[dest]
    s = RegName[src]
    "#{format(INTEGER_PROOF_NOTE, ":#{sym}")}\n" \
      "  if (#{BranchHints.likely(TaggedFixnum.pair(d, s))}) {\n" \
      "    #{d} = mrb_bool_value(#{TaggedFixnum.compare(d, sym, s)});\n" \
      "  } else {\n" \
      "    #{d} = mrb_bool_value(bc2cpp_num_cmp(M, #{d}, #{s}) #{sym} 0);\n" \
      "  }\n"
  end

  # `d = d / s` for two proven Integers: Integer#/ on a Fixnum or heap Integer pair, else (a bigint) its core
  # body, bc2cpp_num_div.
  def integer_div_tier(dest, src)
    d = RegName[dest]
    s = RegName[src]
    "#{format(INTEGER_PROOF_NOTE, ':/')}\n" \
      "  if (#{BranchHints.likely("mrb_integer_p(#{d}) && mrb_integer_p(#{s})")}) {\n" \
      "    #{d} = mrb_div_int_value(M, mrb_integer(#{d}), mrb_integer(#{s}));\n" \
      "  } else {\n" \
      "    #{d} = bc2cpp_num_div(M, #{d}, #{s});\n" \
      "  }\n"
  end

  # The C++ that finishes an operator whose operands are both proven numeric, or
  # nil to keep the guarded send. +arg_reg+/+arg_expr+ as compile_operator_fallback.
  def numeric_operator_fallback(name, dest_reg, arg_reg, arg_expr, irep, idx, owner_def, reg_offset)
    return nil unless numeric_op_native?(name)

    left = numeric_operand_mask(irep, idx, unshift_proof_reg(dest_reg, reg_offset), owner_def)
    return nil unless left

    right = arg_reg ? numeric_operand_mask(irep, idx, unshift_proof_reg(arg_reg, reg_offset), owner_def) : NumericFlow::INT
    return nil unless right

    argument = arg_reg ? "r#{arg_reg}" : arg_expr
    call = case name
           when '+' then "mrb_num_add(M, r#{dest_reg}, #{argument})"
           when '-' then "mrb_num_sub(M, r#{dest_reg}, #{argument})"
           when '*' then "mrb_num_mul(M, r#{dest_reg}, #{argument})"
           when '/' then "bc2cpp_num_div(M, r#{dest_reg}, #{argument})"
           when '<', '<=', '>', '>=' then "mrb_bool_value(bc2cpp_num_cmp(M, r#{dest_reg}, #{argument}) #{name} 0)"
           end
    return nil unless call

    "#{format(NUMERIC_PROOF_NOTE, ":#{name}")}\n  r#{dest_reg} = #{call};\n"
  end
end
