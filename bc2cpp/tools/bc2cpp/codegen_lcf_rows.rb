# frozen_string_literal: true

require_relative 'world_root'
require_relative 'lcf_row_flow'

# CodeGen: LCF_ROW_FLOW. Feeds LcfRowFlow's object kinds into the NumericFlow fixpoint and
# reads them back as unguarded exact receiver classes.
#
# The proof is on only when the program is exactly what lcf_row_flow.rb models:
#   - a closed world with no global refusal, where LCF::Database, LCF::Array1D and LCF::Array2D have no
#     subclass and no outside file touches them, no per-instance singleton can exist, `new` is the standard
#     constructor and the class constants are stable, so a bit means "exactly that class";
#   - `LCF::File#[]`, `Array1D#[]`, `Array2D#[]` and `Array2D#[]=` are each defined once, so the bodies
#     the model describes are the ones a call runs;
#   - nothing can write the ivars the model relies on (`@root @data @decoded @schema @sym2idx`) behind the
#     compiler's back (reflection, a native or foreign spelling of the name).
class CodeGen
  LCF_ROW_MRBLIB = File.join(BC2CPP_WORLD_ROOT, "mruby-lcf/mrblib")
  LCF_ROW_OWNERS = %w[LCF::Database LCF::Array1D LCF::Array2D].freeze
  LCF_ROW_DEFS = { '[]' => %w[LCF::File LCF::Array1D LCF::Array2D], '[]=' => %w[LCF::Array2D] }.freeze
  LCF_ROW_IVARS = %w[root data decoded schema sym2idx].freeze

  attr_reader :lcf_rows_refusal

  # Builds @lcf_rows (an LcfRowFlow::Model) or leaves it nil with @lcf_rows_refusal saying why. Needs the
  # numeric ivar prerequisites, so it runs after setup_numeric_ivar_groups.
  def setup_lcf_rows
    @lcf_rows = nil
    @lcf_rows_refusal = lcf_rows_refusal_reason
    @lcf_rows = LcfRowFlow.model(LCF_ROW_MRBLIB) unless @lcf_rows_refusal
  end

  def lcf_rows_model
    @lcf_rows
  end

  # The result class set of GETIDX/GETIDX0: what LcfRowFlow says for a receiver carrying an LCF kind,
  # OTHER for anything else (the existing behaviour).
  def lcf_index_mask(irep, index, insn, state)
    return NumericFlow::OTHER unless @lcf_rows

    recv = state[insn.op == :GETIDX0 ? insn.regs[1].to_i : insn.reg.to_i]
    return NumericFlow::OTHER unless recv
    # No value yet (the fixpoint grows from empty): the result must not be OTHER, which never shrinks.
    return 0 if recv.zero?
    return NumericFlow::OTHER unless @lcf_rows.lcf_bits(recv).nonzero?

    key = insn.op == :GETIDX0 ? 0 : lcf_literal_key(irep, index, insn.reg.to_i + 1)
    @lcf_rows.index(recv, key, nil_raises: numeric_nil_raises?('[]'))
  end

  # EXACT_LCF_ROWS: the same transfer in the exact-class flow (RETURN_CLASS_TABLE's ExactOracle). That flow names
  # a file object by its class bit (`LCF::Database.new`, a class pool, a class test), so a receiver bit of an
  # LCF file class K reads as FILE(K) here. Both say "exactly an instance of K", and every instance went through
  # K#initialize: nothing in the program calls `allocate` (numeric_allocate_free?), K has no subclass and no
  # outside file touches it, and the setup_lcf_rows gate holds for the bodies `[]` runs. The kinds the reads
  # produce (tables, rows) then ride through the flow and its class pools like any other bit. A mask whose
  # completeness is only checked at run time (CHECKED) proves nothing here.
  def exact_lcf_index_mask(irep, index, insn, state)
    return NumericFlow::OTHER unless @lcf_rows

    recv = state[insn.op == :GETIDX0 ? insn.regs[1].to_i : insn.reg.to_i]
    return NumericFlow::OTHER unless recv
    # No value yet (the fixpoint grows from empty): the result must not be OTHER, which never shrinks.
    return 0 if recv.zero?
    return NumericFlow::OTHER if recv.anybits?(NumericFlow::CHECKED)

    kinds = exact_lcf_file_kinds(recv)
    return NumericFlow::OTHER unless @lcf_rows.lcf_bits(kinds).nonzero?

    key = insn.op == :GETIDX0 ? 0 : lcf_literal_key(irep, index, insn.reg.to_i + 1)
    @lcf_rows.index(kinds, key, nil_raises: numeric_nil_raises?('[]'))
  end

  # +mask+ with the class bit of each eligible LCF file class replaced by that class's FILE kind.
  def exact_lcf_file_kinds(mask)
    bits = @numeric_class_bits || {}
    exact_lcf_file_classes.each do |klass, kind_bit|
      class_bit = bits[klass]
      mask = (mask & ~class_bit) | kind_bit if class_bit && mask.anybits?(class_bit)
    end
    mask
  end

  # [[class name, FILE kind bit]] of the file classes whose exact instances are FILE objects.
  def exact_lcf_file_classes
    @exact_lcf_file_classes ||= begin
      cw = @closed_world
      if numeric_allocate_free?
        @lcf_rows.kinds.filter_map do |k|
          next unless k.role == :file && k.file_class
          next unless cw.exact_class?(k.file_class) && cw.untouched_class?(k.file_class) &&
                      cw.stable_class_constant?(k.file_class)

          [k.file_class, k.bit]
        end
      else
        []
      end
    end
  end

  # Compile error for `row[:name]` where +name+ is a literal Symbol that the schema of the row cannot
  # resolve. The row's kinds come from the flow (LcfRowFlow ROW(path): each one is an Array1D whose
  # elements are the table at that path), so the check is per schema, not over every schema at once.
  # It raises only when every kind the receiver may carry lacks the name, and only when the flow proves
  # the receiver is nothing but Array1D rows (no OTHER, no Database or table kind). Runs in the final
  # emission pass, where the proof is settled, so a partial mask in the fixpoint cannot raise early.
  def check_lcf_array1d_key(irep, index, insn, reg, owner_def)
    return unless @lcf_rows && insn.op == :GETIDX

    key = lcf_literal_key(irep, index, insn.reg.to_i + 1)
    return unless key.is_a?(Symbol)

    mask = numeric_raw_mask(irep, index, reg, owner_def)
    return unless mask.is_a?(Integer)

    rows = @lcf_rows.kinds.select { |k| mask[k.position] == 1 }
    return if rows.empty? || rows.any? { |k| k.role != :row }
    return unless (mask & ~NumericFlow::NIL & ~rows.sum(&:bit)).zero?

    names = rows.map { |k| @lcf_rows.field_names(k.path) }
    return if names.any?(&:nil?) || names.any? { |n| n.include?(key.to_s) }

    raise "bc2cpp: LCF::Array1D index :#{key} is not a field of the schema at #{rows.map(&:path).join(', ')}"
  end

  # The mask of `Klass.new(...)` for a file class, nil when the send is not one.
  def lcf_new_mask(irep, index, insn)
    return nil unless @lcf_rows && insn.sym == 'new'

    klass = record_new_class(irep, index, insn)
    klass && @lcf_rows.file_bit(klass)
  end

  # [class, nilable] when the flow proves +reg+ at +idx+ is exactly one LCF kind, or that kind or nil
  # where nil only raises for +name+ (the caller tests for it); else nil.
  def lcf_exact_receiver(irep, idx, reg, owner_def, name)
    return nil unless @lcf_rows && irep && idx && reg

    mask = numeric_raw_mask(irep, idx, reg, owner_def)
    return nil unless mask.is_a?(Integer)

    nilable = mask.anybits?(NumericFlow::NIL)
    return nil if nilable && !numeric_nil_raises?(name)

    klass = @lcf_rows.exact_owner(mask & ~NumericFlow::NIL)
    klass && [klass, nilable]
  end

  # The definition a call of +name+ on an exactly-+klass+ receiver runs, from the registry alone: the walk
  # up the superclass chain passes only classes no outside file can touch (closed_world_exact_target also
  # refuses a name spelled in any native source, which `[]` always is). nil when the answer is not one
  # bytecode definition.
  def lcf_exact_target(name, klass)
    cw = @closed_world
    return nil unless @lcf_rows && cw && !devirt_blocked_name?(name)
    return nil if symbol_installed_names.nil? || symbol_installed_names.include?(name)

    seen = Set.new
    current = klass
    loop do
      return nil unless seen.add?(current) && cw.untouched_class?(current) && cw.stable_class_constant?(current)
      return nil if @unknown_mixins.include?(current) || !Array(@prepended_modules[current]).empty?

      here = @registry.fetch(name, []).select { |d| d.owner == current }
      return (here.one? && here.first.irep ? here.first : nil) unless here.empty?

      mixed = Array(@included_modules[current])
      return nil if @registry.fetch(name, []).any? { |d| mixed.include?(d.owner) }

      current = @superclass_of[current]
      return nil unless current.is_a?(String)
    end
  end

  # DECLARED_LCF_ENTRY: a parameter declared (RBS) as an exact LCF file class holds that class's FILE kind on entry,
  # whatever its numeric pool says: DECLARED_PARAM_GUARD raises for anything else before the body runs, and such a
  # body is never inlined (see declared_numeric_entry). `T?` adds nil. An optional one is checked only when given and
  # holds nil until its default code runs (which the flow models), so it adds nil too. nil when the parameter has no
  # such declaration; BC2CPP_DECLARED_LCF_ENTRY=0 drops the rule.
  def declared_lcf_entry(irep, reg)
    return nil unless @lcf_rows && ENV['BC2CPP_DECLARED_LCF_ENTRY'] != '0'

    kept = declared_params_kept
    @declared_lcf_entries = [kept, declared_lcf_entries(kept)] unless @declared_lcf_entries&.first.equal?(kept)
    @declared_lcf_entries[1][[irep.label, reg.to_i]]
  end

  def declared_lcf_entries(kept)
    files = exact_lcf_file_classes.to_h
    kept.each_with_object({}) do |(label, guards), out|
      guards.each do |pos, cls, _key, _text, kind = :class, nilable = false, optional = nil|
        next unless kind == :class && files.key?(cls)

        out[[label, pos + 1]] = files[cls] | (nilable || optional ? NumericFlow::NIL : 0)
      end
    end
  end

  # LCF_FIELD_FLOW: the class set of `LCF.field(obj, :name[, default])`. Its body (pinned by LCF_FLOW_BODIES) is
  # `field?(obj, name) ? obj[name] : default`, so the result is what `obj[:name]` gives (the transfer GETIDX uses)
  # or the default. A nil obj takes the default: nil[] raises (or, when nil may answer `[]`, the model says OTHER).
  # nil when the send is not that call; BC2CPP_LCF_FIELD_FLOW=0 leaves it OTHER.
  def lcf_field_mask(irep, index, insn, state)
    return nil unless insn.op == :SEND && insn.plain_fixed_argc? && [2, 3].include?(insn.argc)
    return nil unless lcf_flow_body?('field') && lcf_field_receiver?(irep, index, insn)

    obj = state[insn.reg.to_i + 1]
    default = insn.argc == 3 ? state[insn.reg.to_i + 3] : NumericFlow::NIL
    return nil unless obj && default
    # No value yet (the fixpoint grows from empty): the result must not be OTHER, which never shrinks.
    return 0 if obj.zero?
    return nil unless @lcf_rows.lcf_bits(obj).nonzero?

    key = lcf_literal_key(irep, index, insn.reg.to_i + 2)
    @lcf_rows.index(obj, key, nil_raises: numeric_nil_raises?('[]')) | default
  end

  # LCF_EACH_ROWS: a block passed straight to `tbl.each` (`BLOCK Rb` then `SENDB Ra :each n=0`, b = a+1) where
  # the flow proves tbl is only LCF tables (or nil, whose `each` raises). Array2D#each (pinned) yields
  # `i, self[i]` for each non-nil row, so a block of one or two plain parameters receives an Integer and a ROW of
  # the table's path. Nothing else calls the block: it is a fresh literal handed to that one send. nil when the
  # block is not such a site; BC2CPP_LCF_EACH_ROWS=0 refuses every one.
  def lcf_each_block_entry(irep, reg)
    return nil unless @lcf_rows && ENV['BC2CPP_LCF_EACH_ROWS'] != '0' && [1, 2].include?(reg.to_i)

    fields = irep.enter&.enter_fields
    return nil unless fields && fields.size >= 7 && [1, 2].include?(fields[0].to_i) &&
                      fields[1..].all? { |f| f.to_i.zero? } && reg.to_i <= fields[0].to_i

    parent, block_idx = numeric_block_parents[irep.label]
    return nil unless parent

    program = BytecodeIR.for(parent)
    block = program.source_at(block_idx)
    send = program.source_at(block_idx + 1)
    return nil unless block&.op == :BLOCK && send&.op == :SENDB && send.sym == 'each' && send.argc.to_i.zero? &&
                      send.plain_fixed_argc? && send.reg.to_i + 1 == block.reg.to_i
    return nil unless lcf_flow_body?('each') && lcf_exact_target('each', LcfRowFlow::TABLE_OWNER)

    states = numeric_states_for(parent)
    recv = states && states[block_idx + 1] && states[block_idx + 1][send.reg.to_i]
    return nil unless recv
    return 0 if recv.zero?

    tables = @lcf_rows.kinds.select { |k| k.role == :table && recv[k.position] == 1 }
    nil_ok = numeric_nil_raises?('each')
    rest = recv & ~tables.sum(&:bit) & ~(nil_ok ? NumericFlow::NIL : 0)
    rest = 0 if rest == NumericFlow::ARR && lcf_each_empty_array_arm?(parent, block_idx + 1, send.reg.to_i, states)
    return nil if tables.empty? || rest.nonzero?
    return NumericFlow::INT if reg.to_i == 1

    @lcf_rows.index(tables.sum(&:bit), nil, nil_raises: true) & ~NumericFlow::NIL
  end

  # LCF_BLANK_RECORD_ROWS: `LCF::Array1D.blank_record(LCF::Schema::X)` is a fresh Array1D over X's elements (pinned
  # body: `Array1D.new '', { elements: elements }`), so it is ROW(X). The argument must read the one definition of X,
  # schema.rb's: its constant group has a single SETCONST site there and no outside definer. nil when the send is not
  # that call; BC2CPP_LCF_BLANK_RECORD_ROWS=0 leaves it OTHER.
  def lcf_blank_record_mask(irep, index, insn)
    return nil unless insn.op == :SEND && insn.plain_fixed_argc? && insn.argc == 1
    return nil unless lcf_flow_body?('blank_record')
    return nil if devirt_blocked_name?('blank_record') || constant_object_name_rebound?('blank_record')

    owner = numeric_owner_of(irep)&.owner
    recv = constant_object_owner(irep, index, insn.reg.to_i, owner, through_handlers: true)
    target = recv == LcfRowFlow::ROW_OWNER && constant_object_singleton_def('blank_record', recv)
    return nil unless target && target.owner == "#{recv}.singleton" && target.irep

    const = lcf_schema_constant(irep, index, insn.reg.to_i + 1)
    const && @lcf_rows.top_row_bit(const)
  end

  # The schema constant name X a register holds when its one reaching definition reads LCF::Schema::X and that
  # constant's only definition is schema.rb's, else nil.
  def lcf_schema_constant(irep, index, reg)
    defs = BytecodeIR.reaching_definitions(irep, index, reg, through_handlers: true, shared: true)
    return nil unless defs && defs.size == 1 && !defs.first.entry?

    read = BytecodeIR.for(irep).source_at(defs.first.index)
    return nil unless %i[GETCONST GETMCNST].include?(read.op)

    key = const_group_key(read)
    group = key && @numeric_const_groups && @numeric_const_groups[key]
    return nil unless group && !group.structural && group.sites.size == 1

    site_irep, = group.sites.first
    return nil unless site_irep.file.to_s.end_with?('/schema.rb')

    name = key.delete_prefix('LCF::Schema::')
    name if name.match?(/\A[A-Z][A-Z0-9_]*\z/) && (key.start_with?('LCF::Schema::') || !lexical_consts_enabled?)
  end

  # LCF_EACH_EMPTY_ARM: `(tbl || []).each { ... }`. The Array the receiver may be is a fresh empty literal with
  # nothing but jumps, moves and the BLOCK between it and the send, and core Array#each (array_each_core?) yields
  # nothing for it; every other definition of the receiver carries no Array. BC2CPP_LCF_EACH_EMPTY_ARM=0 refuses.
  def lcf_each_empty_array_arm?(parent, send_idx, reg, states)
    return false if ENV['BC2CPP_LCF_EACH_EMPTY_ARM'] == '0' || !array_each_core?

    defs = BytecodeIR.reaching_definitions(parent, send_idx, reg, shared: true)
    return false unless defs && !defs.empty? && defs.none?(&:entry?)

    program = BytecodeIR.for(parent)
    defs.all? do |d|
      insn = program.source_at(d.index)
      if insn.op == :ARRAY && insn.reg.to_i == d.reg.to_i
        three = insn.src_and_literal
        (three ? three[1].to_i : insn.uint_operand.to_i).zero? &&
          ((d.index + 1)...send_idx).all? { |k| %i[JMP MOVE BLOCK].include?(program.source_at(k)&.op) }
      else
        after = states[d.index + 1]
        mask = after && after[d.reg.to_i]
        !mask.nil? && !mask.anybits?(NumericFlow::ARR)
      end
    end
  end

  # LCF_FLOW_BODIES: the bodies LCF_FIELD_FLOW, LCF_EACH_ROWS and LCF_BLANK_RECORD_ROWS describe, as written in
  # lcf.rb. Each must be the one definition of its name on its owner and appear verbatim, or the rule is off.
  LCF_FLOW_BODIES = {
    'field' => ['LCF.singleton', "  def self.field obj, name, default = nil\n" \
                                 "    field?(obj, name) ? obj[name] : default\n  end\n"],
    'each' => ['LCF::Array2D', "    def each\n      expand\n      @data.size.times do |i|\n        v = self[i]\n" \
                               "        yield i, v unless v.nil?\n      end\n    end\n"],
    'blank_record' => ['LCF::Array1D.singleton',
                       "    def self.blank_record elements\n      Array1D.new '', { elements: elements }\n    end\n"]
  }.freeze
  LCF_FLOW_SWITCHES = { 'field' => 'BC2CPP_LCF_FIELD_FLOW', 'each' => 'BC2CPP_LCF_EACH_ROWS',
                        'blank_record' => 'BC2CPP_LCF_BLANK_RECORD_ROWS' }.freeze

  def lcf_flow_body?(name)
    @lcf_flow_bodies ||= {}
    return @lcf_flow_bodies[name] if @lcf_flow_bodies.key?(name)

    owner, text = LCF_FLOW_BODIES.fetch(name)
    defs = @registry.fetch(name, []).select { |d| d.owner == owner }
    irep = defs.one? && defs.first.irep
    irep = @ireps[irep] unless irep.nil? || irep == false || irep.respond_to?(:file)
    # The file the definition was compiled from (a build may compile a stripped copy of lcf.rb).
    path = irep.respond_to?(:file) && irep.file.to_s.end_with?('/lcf.rb') ? irep.file : nil
    ok = !@lcf_rows.nil? && ENV[LCF_FLOW_SWITCHES.fetch(name)] != '0' &&
         path && File.exist?(path) && File.read(path).include?(text) &&
         !symbol_installed_names.nil? && !symbol_installed_names.include?(name) && !devirt_blocked_name?(name)
    @lcf_flow_bodies[name] = ok ? true : false
  end

  # The receiver of a `field` send is the LCF module (a stable constant), and mruby's singleton lookup from it reaches
  # the one `def self.field` (CLOSED_WORLD_CONSTANT_OBJECT's walk: no mixin on the way, nothing installs the name).
  def lcf_field_receiver?(irep, index, insn)
    return false if @closed_world.nil? || devirt_blocked_name?('field') || constant_object_name_rebound?('field')

    owner = constant_object_owner(irep, index, insn.reg.to_i, numeric_owner_of(irep)&.owner, through_handlers: true)
    target = owner == 'LCF' && constant_object_singleton_def('field', 'LCF')
    target ? target.owner == 'LCF.singleton' && !target.irep.nil? : false
  end

  private

  def lcf_rows_refusal_reason
    cw = @closed_world
    return 'no closed world' unless cw
    return 'numeric ivar proof unavailable' if numeric_ivar_prerequisites_missing? || @numeric_ivar_disabled
    return 'closed world refused globally' unless cw.global_refusal.nil?
    return 'schema sources missing' unless File.exist?(File.join(LCF_ROW_MRBLIB, 'schema.rb'))

    missing = (LCF_ROW_OWNERS + ['LCF::File']).reject { |o| cw.class_declared?(o) }
    return "no #{missing.join(', ')} in the program" unless missing.empty?

    LCF_ROW_OWNERS.each do |o|
      return "#{o} has a subclass or is touched from outside" unless cw.exact_class?(o) && cw.untouched_class?(o)
      return "#{o} constant is not stable" unless cw.stable_class_constant?(o)
    end
    return 'LCF::File is touched from outside' unless cw.untouched_class?('LCF::File')
    return 'instances may gain singleton methods' unless cw.exact_instances_singleton_free?
    return 'new/allocate is redefined' unless cw.standard_constructor_lookup?

    LCF_ROW_DEFS.each do |name, owners|
      owners.each do |owner|
        found = (@registry[name] || []).count { |d| d.owner == owner && d.irep }
        return "#{owner}##{name} is not defined exactly once" unless found == 1
      end
    end
    bad = LCF_ROW_IVARS.select { |n| numeric_ivar_poisoned_names.include?(n) }
    return "ivar #{bad.join(', ')} is written by name outside the compiler's view" unless bad.empty?

    nil
  end

  # The literal Symbol a GETIDX key register holds, nil when there is not exactly one definition.
  # LCF_KEY_HANDLERS: the walk crosses handler edges (every value a raise can leave counts), so a read inside a
  # `rescue`-protected body keeps its key. BC2CPP_LCF_KEY_HANDLERS=0 refuses there again.
  # LCF_INT_KEYS: a non-negative Integer literal is a chunk id (`save[101]`), which the model reads like its name, as
  # it already does GETIDX0's 0. BC2CPP_LCF_INT_KEYS=0 leaves it unknown.
  def lcf_literal_key(irep, index, key_reg)
    through = ENV['BC2CPP_LCF_KEY_HANDLERS'] != '0'
    defs = BytecodeIR.reaching_definitions(irep, index, key_reg, through_handlers: through, shared: true)
    return nil unless defs && defs.size == 1 && !defs.first.entry?

    writer = BytecodeIR.for(irep).source_at(defs.first.index)
    return writer.sym&.to_sym if writer.op == :LOADSYM
    return nil if ENV['BC2CPP_LCF_INT_KEYS'] == '0'
    return BytecodeIR::Ops::LOADI_SLOT_VALUE[writer.op] if BytecodeIR::Ops::LOADI_SLOT.include?(writer.op)

    value = %i[LOADI8 LOADI16 LOADI32].include?(writer.op) ? writer.imm_operand : nil
    value.is_a?(Integer) && value >= 0 ? value : nil
  end
end
