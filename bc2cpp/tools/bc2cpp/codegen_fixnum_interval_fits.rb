# frozen_string_literal: true

require_relative 'bytecode_ir'

# CodeGen: FIXNUM_INTERVAL_FITS.
#
# The Fixnum tier of + - * checks for overflow. It cannot overflow when both operands have a known interval
# (fixnum_interval: literals, constants with a proven interval, sealed int16 reads and + - * / of those) whose
# combination fits the narrowest target Fixnum range (IntegerConstantRanges.combine), so the tier stores the word
# result with no overflow arm. The tier still runs only on Fixnum operands. BC2CPP_FIXNUM_INTERVAL_FITS=0 keeps
# every check.
class CodeGen
  def fixnum_interval_fits_on?
    ENV['BC2CPP_FIXNUM_INTERVAL_FITS'] != '0'
  end

  # Does `left op right` (+op+ :ADD/:SUB/:MUL; +right+ a register or an Integer immediate) provably fit when both
  # operands are Fixnums at +idx+?
  def fixnum_interval_fits?(irep, idx, op, left, right, owner_def)
    return false unless fixnum_interval_fits_on? && irep && idx && left && owner_def && fixnum_intervals_on?

    l = fixnum_operand_interval(irep, idx, left, owner_def)
    return false unless l

    r = right.is_a?(Integer) ? [right, right] : fixnum_operand_interval(irep, idx, right, owner_def)
    !r.nil? && !IntegerConstantRanges.combine(op, l, r).nil?
  end

  # `reg op lit` for an immediate step (op :ADD or :SUB): FIXNUM_GUARD_BOUNDS, else FIXNUM_INTERVAL_FITS.
  def fixnum_step_fits?(irep, idx, op, reg, lit, owner_def)
    fixnum_guard_fits?(irep, idx, reg, op == :ADD ? lit : -lit, owner_def) ||
      fixnum_interval_fits?(irep, idx, op, reg, lit, owner_def)
  end

  # fixnum_interval, or else the hull of every reaching definition's interval (a join of literal or constant arms).
  # The barriers are proven_fixnum_operand?'s: an unaudited or protected use, a register a nested block writes, the
  # method entry and the state cap refuse.
  def fixnum_operand_interval(irep, idx, reg, owner_def)
    single = fixnum_interval(irep, idx, reg, owner_def)
    return single if single

    ctx = fixnum_proof_ctx(irep)
    return nil if ctx[:upvars].include?(reg)

    program = BytecodeIR.for(irep)
    use = program.source_at(idx)
    return nil unless use && !ctx[:protected].include?(use.addr) &&
                      (FIXNUM_PROOF_STEP_OVER_OPS.include?(use.op) || BytecodeIR::Ops::LOADI_OPS.include?(use.op))

    defs = BytecodeIR.reaching_definitions(irep, idx, reg, opaque_regs: ctx[:upvars],
                                                          max_states: fixnum_proof_max_states(irep), shared: true)
    return nil if defs.nil? || defs.empty?

    defs.reduce(nil) do |acc, definition|
      return nil if definition.entry?

      insn = program.source_at(definition.index)
      return nil unless insn && !ctx[:protected].include?(insn.addr)

      one = fixnum_interval_source(irep, definition.index, insn, definition.reg, owner_def, 0, nil)
      return nil unless one

      acc ? [[acc[0], one[0]].min, [acc[1], one[1]].max] : one
    end
  end
end
