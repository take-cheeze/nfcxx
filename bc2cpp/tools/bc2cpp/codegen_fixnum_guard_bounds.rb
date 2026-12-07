# frozen_string_literal: true

require 'set'
require_relative 'bytecode_ir'

# CodeGen: FIXNUM_GUARD_BOUNDS.
#
# The Fixnum tier of ADDI/SUBI/ADDILV/SUBILV (`x + k`) checks for overflow because a Fixnum plus k may leave the
# Fixnum range. It cannot when a compare guards x on every path to the site: `while i < n ... i += 1` with n a Fixnum
# gives i <= FIXNUM_MAX - 1 wherever i itself is a Fixnum, so the tier stores the word sum with no overflow arm. The
# operand's Fixnum test (or proof) stays: the bound speaks only of a Fixnum x.
#
# A bound is an offset from the target's own Fixnum limit: `hi` means x <= FIXNUM_MAX + hi, `lo` means
# x >= FIXNUM_MIN + lo. A literal c counts against the narrowest shipped range (LOADI_FIXNUM_MIN/MAX), which every
# target's range contains, so its offsets hold on every target. BC2CPP_FIXNUM_GUARD_BOUNDS=0 keeps every check.
class CodeGen
  GUARD_COMPARE_OPS = %i[LT LE GT GE].freeze
  # `n op x` read as `x op' n`.
  GUARD_FLIPPED = { LT: :GT, LE: :GE, GT: :LT, GE: :LE }.freeze
  # The relation a false edge proves: both operands are Fixnums there (see guard_edge_bound), which order totally.
  GUARD_NEGATED = { LT: :GE, LE: :GT, GT: :LE, GE: :LT }.freeze
  # Array#size and #length: the element buffer of an Array of 2**30 one-word values would fill a 32-bit address
  # space, so the length is below every target's FIXNUM_MAX (and a 64-bit target's limit is 2**62).
  GUARD_LENGTH_NAMES = %w[size length].freeze

  def fixnum_guard_bounds_on?
    ENV['BC2CPP_FIXNUM_GUARD_BOUNDS'] != '0'
  end

  # Does `reg + k` (k an Integer) stay a Fixnum at +idx+ whenever +reg+ is a Fixnum there?
  def fixnum_guard_fits?(irep, idx, reg, k, owner_def)
    return false unless fixnum_guard_bounds_on? && irep && idx && reg && k.is_a?(Integer) && owner_def
    return true if k.zero?

    side = k.positive? ? :hi : :lo
    bound = fixnum_guard_bound(irep, idx, reg, owner_def, side)
    return false if bound.nil?

    side == :hi ? bound + k <= 0 : bound + k >= 0
  end

  # The weakest +side+ offset that every path into +idx+ proves for +reg+, or nil. Walks the normal and handler
  # predecessor edges back from +idx+, following MOVEs into the register they copy, until each path leaves a
  # guarding compare's branch on the edge that proves the bound. A write of the register, an unaudited or protected
  # instruction, the method entry or the state cap on any path refuses.
  def fixnum_guard_bound(irep, idx, reg, owner_def, side)
    program = BytecodeIR.for(irep)
    preds = program.instruction_predecessors(include_handlers: true)
    ctx = fixnum_proof_ctx(irep)
    return nil unless preds && ctx && !ctx[:upvars].include?(reg)
    return nil unless guard_steppable?(program, ctx, idx)

    decoded = program.decoded
    budget = fixnum_proof_max_states(irep)
    seen = Set.new
    work = preds[idx].map { |p| [p, idx, reg] }
    best = nil
    until work.empty?
      p, s, cur = work.pop
      return nil if p == BytecodeIR::ENTRY || (budget -= 1).negative?

      if BytecodeIR::CONDITIONAL_BRANCHES_SET.include?(decoded[p].op)
        bound = guard_edge_bound(irep, program, preds, ctx, p, s, cur, owner_def, side)
        if bound
          best = best.nil? || (side == :hi ? bound > best : bound < best) ? bound : best
          next
        end
      end
      next unless seen.add?([p, cur])
      return nil unless guard_steppable?(program, ctx, p)

      if program.may_write_at?(p, cur)
        insn = program.source_at(p)
        src = insn.regs[1]
        return nil unless insn.op == :MOVE && insn.reg == cur && src && !ctx[:upvars].include?(src)

        cur = src
      end
      preds[p].each { |q| work << [q, p, cur] }
    end
    best
  end

  # An audited instruction (it writes at most its leading register) outside every protected range and catch target.
  def guard_steppable?(program, ctx, index)
    insn = program.source_at(index)
    return false unless insn
    return false if ctx[:protected].include?(insn.addr) || ctx[:catch_targets].include?(insn.addr)

    FIXNUM_PROOF_STEP_OVER_OPS.include?(insn.op) || BytecodeIR::Ops::LOADI_OPS.include?(insn.op)
  end

  # The +side+ offset for +cur+ that branch +p+ proves on its edge into +s+, or nil. The branch tests the result of
  # the LT/LE/GT/GE right before it, one of whose operands is a straight-line copy of +cur+ and the other a value
  # with proven bounds (guard_value_bounds), so both are Fixnums when +cur+ is one, and the compare is OP_LT &c.'s
  # Fixnum arm: the VM's and the generated code's, whatever Integer#< is.
  def guard_edge_bound(irep, program, preds, ctx, p, s, cur, owner_def, side)
    branch = program.decoded[p]
    target = branch.goto
    return nil unless target && target != p + 1 && [target, p + 1].include?(s) && %i[JMPIF JMPNOT].include?(branch.op)
    return nil unless p >= 1 && preds[p] == [p - 1]

    cmp_i = p - 1
    cmp = program.source_at(cmp_i)
    return nil unless GUARD_COMPARE_OPS.include?(cmp.op) && cmp.reg == branch.reg && guard_steppable?(program, ctx, cmp_i)

    left = cmp.reg
    right = cmp.paren_reg
    return nil unless right

    if guard_copy_of?(program, preds, ctx, cmp_i, left, p, cur)
      op = cmp.op
      other = right
    elsif guard_copy_of?(program, preds, ctx, cmp_i, right, p, cur)
      op = GUARD_FLIPPED.fetch(cmp.op)
      other = left
    else
      return nil
    end
    taken = branch.op == :JMPIF ? s == target : s != target
    op = GUARD_NEGATED.fetch(op) unless taken
    bounds = guard_value_bounds(irep, cmp_i, other, owner_def)
    return nil unless bounds

    hi, lo = bounds
    case [op, side]
    when %i[LT hi] then hi - 1
    when %i[LE hi] then hi
    when %i[GT lo] then lo + 1
    when %i[GE lo] then lo
    end
  end

  # Is +operand+ at the compare +cmp_i+ the value +cur+ holds at the branch +branch_i+? Its writer must be a
  # `MOVE operand cur` in the straight-line run ending at the branch, with neither register written after it.
  def guard_copy_of?(program, preds, ctx, cmp_i, operand, branch_i, cur)
    return false if operand == cur

    k = cmp_i - 1
    while k >= 0
      return false unless preds[k + 1] == [k] && guard_steppable?(program, ctx, k)

      if program.may_write_at?(k, operand)
        insn = program.source_at(k)
        return insn.op == :MOVE && insn.reg == operand && insn.regs[1] == cur &&
               ((k + 1)..branch_i).none? { |j| program.may_write_at?(j, cur) }
      end
      k -= 1
    end
    false
  end

  # [hi, lo] offsets for +reg+ read at +idx+: every reaching definition must be a literal or constant interval
  # (fixnum_interval_source) or an exact Array's native size/length.
  def guard_value_bounds(irep, idx, reg, owner_def)
    defs = BytecodeIR.reaching_definitions(irep, idx, reg, shared: true)
    return nil if defs.nil? || defs.empty?

    program = BytecodeIR.for(irep)
    defs.reduce(nil) do |acc, definition|
      return nil if definition.entry?

      insn = program.source_at(definition.index)
      one = guard_definition_bounds(irep, definition.index, insn, definition.reg, owner_def)
      return nil unless one

      acc ? [[acc[0], one[0]].max, [acc[1], one[1]].min] : one
    end
  end

  def guard_definition_bounds(irep, j, insn, reg, owner_def)
    if %i[SEND SEND0].include?(insn.op)
      return nil unless GUARD_LENGTH_NAMES.include?(insn.sym) && insn.reg == reg && guard_array_length?(irep, j, insn)

      # 0 <= length <= FIXNUM_MAX.
      return [0, -LOADI_FIXNUM_MIN]
    end
    return nil unless BytecodeIR::Ops::LOADI_OPS.include?(insn.op) || fixnum_intervals_on?

    range = fixnum_interval_source(irep, j, insn, reg, owner_def, 0, nil)
    range && [range[1] - LOADI_FIXNUM_MAX, range[0] - LOADI_FIXNUM_MIN]
  end

  def guard_array_length?(irep, j, insn)
    return false unless insn.op == :SEND0 || (insn.plain_fixed_argc? && insn.argc.zero?)

    exact_flow_mask(irep, j, insn.reg) == RETURN_CORE_CLASS.key('Array') && native_fixnum_result?(irep, j, insn)
  end
end
