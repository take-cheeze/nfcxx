# frozen_string_literal: true

require_relative 'bytecode_ir'
require_relative 'bytecode_ir_containers'
require_relative 'fixpoint'
require_relative 'numeric_flow'
require_relative 'ir_argument_types'
require_relative 'ir_call_graph_types'
require_relative 'ir_native_expression_types'
require_relative 'readonly_call_effects'
require_relative 'call_context_arguments'
require_relative 'bytecode_ir_ops'
require_relative 'bytecode_ir_returns'
require_relative 'block_yield_types'
require_relative 'rbs_signatures'

# CodeGen: RETURN_CLASS_TABLE.
#
# A second run of NumericFlow whose oracle knows nothing outside the method except the class pools,
# so an exact class never rests on the numeric pools or a hint. Sources: literals, a provably fresh `Klass.new`
# (exact_new_class_at) and calls of names in the return table, admitted as NUMERIC_RETURN_PROOF admits
# them. Everything needs ClosedWorld#exact_instances_singleton_free?.
class CodeGen
  CLASS_MEMBER_CACHE_LIMIT = 2048
  RETURN_CALL_OPS = %i[SEND SEND0 SSEND SSEND0].freeze
  # Classes with bits of their own in NumericFlow: a `Klass.new` of one of them gets no class bit.
  RETURN_CORE_CLASS = NumericFlow.class_bits('Array', 'Hash', 'String', 'Range')
  RETURN_CORE_MASK = RETURN_CORE_CLASS.keys.reduce(0, :|)
  RETURN_BITLESS_CLASSES = %w[Array Hash String Range Integer Float NilClass Symbol TrueClass FalseClass].freeze

  # NumericFlow's oracle for the exact-class run: captured locals and literals pool nothing; arguments,
  # ivars and constants know only what the class pools prove.
  class ExactOracle
    def initialize(codegen)
      @cg = codegen
    end

    def entry_mask(irep, reg) = @cg.class_pool_entry_mask(irep, reg)
    def const_mask(insn) = @cg.class_pool_const_mask(insn)
    def ivar_entry_mask(irep, name) = @cg.class_pool_ivar_entry_mask(irep, name)
    def ivar_fact_mask(irep, name) = @cg.class_pool_ivar_fact_mask(irep, name)
    def upvar_mask(irep, insn) = @cg.class_upvar_mask(irep, insn)
    def index_mask(irep, index, insn, state)
      mask = @cg.record_index_mask(irep, index, insn) || @cg.exact_lcf_index_mask(irep, index, insn, state)
      return mask unless mask == NumericFlow::OTHER

      @cg.declared_element_index_mask(irep, index, insn, state) || mask
    end
    # ELEMENT (generic step 2): the element class mask of a map/collect result, or nil (unknown).
    def block_element_mask(irep, index, insn, _state) = @cg.block_element_class_mask(irep, index, insn)
    def pool_mask(_irep, _insn) = NumericFlow::OTHER
    # The class bit of a true, false or Symbol literal (exactly TrueClass, FalseClass or Symbol: each has one instance
    # or is a Symbol, and its mrb_class is that class, see the mrb_class immediate cases in mruby's class.h).
    LITERAL_CLASSES = { :LOADTRUE => 'TrueClass', :LOADFALSE => 'FalseClass', :LOADSYM => 'Symbol', :SYMBOL => 'Symbol', :INTERN => 'Symbol' }.freeze
    def literal_class_mask(insn)
      klass = LITERAL_CLASSES[insn.op]
      return nil unless klass && @cg.immediate_class_bits_enabled?

      @cg.numeric_class_bit(klass)
    end
    def keyword_mask(irep, insn) = @cg.declared_keyword_mask(irep, insn)
    def keyword_presence(_insn)
      return NumericFlow::OTHER unless @cg.immediate_class_bits_enabled?

      @cg.numeric_class_bit('TrueClass') | @cg.numeric_class_bit('FalseClass')
    end
    def false_class_bit = @cg.numeric_false_class_bit
    # EXACT_ARITH: `+ - * /` on numbers are the core Integer/Float bodies under the numeric flow's own gates, so an
    # Integer or Float result keeps its class here too. BC2CPP_EXACT_ARITH=0 leaves every result OTHER.
    def op_native?(sym) = @cg.exact_arith? && @cg.numeric_op_native?(sym)
    def nil_raises?(sym) = @cg.exact_arith? && @cg.numeric_nil_raises?(sym)

    def ivar_slots(irep)
      BytecodeIR.for(irep).instructions_with_op(:GETIV, :SETIV).filter_map(&:ivar).uniq.sort
    end

    def send_mask(irep, index, insn, state)
      @cg.return_class_send_mask(irep, index, insn, state)
    end

    def operator_mask(irep, index, insn, sym, state) = @cg.return_class_operator_mask(irep, index, insn, sym, state)

    def preserves_ivar_slots?(irep, _index, insn, state)
      @cg.readonly_class_call?(irep, insn, state)
    end

    def block_send_mask(irep, index, insn, state)
      @cg.block_return_class_result(irep, index, insn, state) || @cg.core_ruby_class_result(irep, index, insn, state) ||
        @cg.block_collection_result_mask(insn) || @cg.bottom_block_receiver_mask(insn, state) || NumericFlow::OTHER
    end

    def class_test(irep, index, insn, _state) = @cg.class_test_for(irep, index, insn)
    def receiver_survives?(name) = @cg.receiver_survives?(name)
    def note_receiver_survives(irep, index, before, after, nregs) = @cg.note_receiver_survives(irep, index, before, after, nregs)
    def noreturn_call?(irep, index, insn) = @cg.class_narrowing_noreturn_call?(irep, index, insn)
    def class_narrowing_active? = @cg.class_narrowing_enabled?
    def const_lookup_quiet? = @cg.const_missing_free?
    def class_eq_test(irep, index, insn, marker) = @cg.class_eq_test(irep, index, insn, marker)
    def note_class_test(irep, index, codes, slots, pred) = @cg.note_class_test(irep, index, codes, slots, pred)
  end

  # Receiver facts belong to this flow, not to the method's global pools.
  class ReceiverOracle < ExactOracle
    def initialize(codegen, receiver)
      super(codegen)
      @receiver = receiver
    end

    def send_mask(irep, index, insn, state)
      return super unless %i[SSEND SSEND0].include?(insn.op)

      # SSEND reads self, not the previous contents of its result register.
      explicit = insn.dup
      explicit.op = BytecodeIR::Ops::SELF_SEND_TO_EXPLICIT.fetch(insn.op, insn.op)
      inputs = state.dup
      inputs[insn.reg.to_i] = @receiver
      @cg.return_class_send_mask(irep, index, explicit, inputs)
    end

    def preserves_ivar_slots?(irep, index, insn, state)
      return super unless %i[SSEND SSEND0].include?(insn.op)

      explicit = insn.dup
      explicit.op = BytecodeIR::Ops::SELF_SEND_TO_EXPLICIT.fetch(insn.op, insn.op)
      inputs = state.dup
      inputs[insn.reg.to_i] = @receiver
      super(irep, index, explicit, inputs)
    end

    def self_mask = @receiver
    def loadself_mask = @receiver
  end

  # POOL_SELF_CLASS: the generic oracle plus the class set of `self` for LOADSELF only.
  class LoadSelfOracle < ExactOracle
    def initialize(codegen, receiver)
      super(codegen)
      @receiver = receiver
    end

    def loadself_mask = @receiver
  end

  class ContextOracle < ReceiverOracle
    attr_reader :context_enter_edges

    def initialize(codegen, receiver, binding)
      super(codegen, receiver)
      @arguments = binding.masks
      @context_enter_edges = binding.enter_edges
    end

    def entry_mask(_irep, reg) = @arguments.fetch(reg - 1, NumericFlow::OTHER)
  end

  class ContextBlockOracle < ExactOracle
    def initialize(codegen, contexts)
      super(codegen)
      @contexts = contexts
    end

    def upvar_mask(irep, insn)
      @cg.return_class_context_upvar_mask(irep, insn, @contexts)
    end
  end

  # The bit standing for "exactly +klass+", allocated on first use.
  # The return-mask bit of the class the join proved for +name+ (class_return_names), or nil. Only a send, and only a
  # class with a NumericFlow bit: an Integer, Float, String, Array, Hash or Range result.
  def joined_send_class_bit(name, insn)
    return nil if ENV['BC2CPP_JOINED_RETURN_MASKS'] == '0'
    return nil unless %i[SEND SEND0 SSEND SSEND0].include?(insn.op)

    klass = class_return_names[name]
    entry = klass && NumericFlow::BIT_TABLE.find { |_bit, (_const, cname)| cname == klass }
    entry&.first
  end

  def numeric_class_bit(klass)
    @numeric_class_bits ||= {}
    @numeric_class_bits[klass] ||= begin
      bit = NumericFlow::CLASS_BIT_BASE + @numeric_class_bits.size
      raise 'numeric class bits reached NumericFlow::ENUMERATOR_BIT' if bit >= NumericFlow::ENUMERATOR_BIT

      1 << bit
    end
  end

  def class_member_index_enabled?
    return @class_member_index_enabled if defined?(@class_member_index_enabled)

    @class_member_index_enabled = ENV['BC2CPP_CLASS_MEMBER_INDEX'] != '0'
  end

  # Identity separates tables restored by probes; numeric class allocation only appends.
  def numeric_class_member_index
    table = @numeric_class_bits
    size = table&.size.to_i
    cached = @numeric_class_member_index
    return cached if cached && cached[0].equal?(table) && cached[1] == size

    @numeric_class_member_index = [table, size, (table || {}).invert.freeze, {}]
  end

  def return_class_name_of_bit(bit)
    return @numeric_class_bits&.key(bit) unless class_member_index_enabled?

    numeric_class_member_index[2][bit]
  end

  # A bounded receiver union contains only registered class bits, in allocation order.
  def numeric_receiver_class_bits(receiver)
    return nil unless receiver.is_a?(Integer) && receiver.positive?
    unless class_member_index_enabled?
      bits = (@numeric_class_bits || {}).values.select { |bit| receiver.anybits?(bit) }
      return (1..8).cover?(bits.size) && bits.reduce(0, :|) == receiver ? bits.freeze : nil
    end

    _table, _size, names, cache = numeric_class_member_index
    return cache[receiver] if cache.key?(receiver)

    bits = []
    rest = receiver
    until rest.zero?
      bit = rest & -rest
      unless names.key?(bit) && bits.size < 8
        bits = nil
        break
      end
      bits << bit
      rest ^= bit
    end
    result = bits&.freeze
    cache[receiver] = result if cache.size < CLASS_MEMBER_CACHE_LIMIT
    result
  end

  # BC2CPP_IMMEDIATE_CLASS_BITS=0 turns off the TrueClass, FalseClass and Symbol bits of true, false and Symbol literals.
  def immediate_class_bits_enabled?
    ENV.fetch('BC2CPP_IMMEDIATE_CLASS_BITS', '1') != '0'
  end

  # FalseClass's bit, or 0 when disabled. Allocated on every call, not on the first LOADFALSE: a flow may narrow on
  # a falsy edge before the method that loads false is analysed, and every flow must narrow with the same bit.
  def numeric_false_class_bit
    immediate_class_bits_enabled? ? numeric_class_bit('FalseClass') : 0
  end

  # Build the table. Runs once the facts `exact_new_class_at` reads (ClassLayout, class_return_names) are final.
  def compute_return_classes
    @native_results_ready = false
    @rc_states = {}
    @rc_writes = {}
    @rc_return = {}
    @rc_send_ireps = Hash.new { |h, k| h[k] = Set.new }
    @rc_new_class = {}
    @rc_scoped_return_cache = {}
    @rc_scoped_return_active = Set.new
    @rc_scoped_ready = false
    @rc_oracle = ExactOracle.new(self)
    return unless @foreign_method_names && @closed_world&.exact_instances_singleton_free?

    setup_block_return_dependencies
    setup_class_pools
    numeric_return_candidates.each do |name|
      next if bytecode_ir_name_removed?(name)

      @rc_return[name] = 0
      @rc_send_ireps[name].merge(return_call_labels(name))
    end
    @rc_checked_alias_names = checked_alias_name_candidates
    @rc_admitted_alias_names = Set.new
    @rc_narrowing = true
    Fixpoint.iterate('CodeGen return classes and class pools', Fixpoint::GROWTH_LIMIT) do
      changed = grow_return_classes
      changed |= grow_class_pools
      changed |= admit_checked_alias_names
      changed
    end
    # Receiver-specific summaries read the settled name-wide and class-pool facts.
    @rc_scoped_ready = true
    @rc_scoped_states = {}
    @rc_reader_states = {}
    @rc_scoped_writes = {}
    @rc_scoped_active_labels = Set.new
    # Every answer cut short by a query already on the stack (a recursive cycle) bumps this. A scoped answer that
    # saw no cut while it was computed is a function of the settled tables alone, so its negative is kept too.
    @rc_scoped_cuts = 0
    # The numeric flow and the Fixnum proof ask for a register's class set; mid-fixpoint that would
    # recurse into the flow still being built.
    @native_results_ready = true
  end

  # SETTER_POOLS: names the irep-wide alias rule withdraws although no aliasing operation spells them.
  def checked_alias_name_candidates
    return Set.new unless @checked_pools_used

    Set.new(numeric_return_candidates(alias_mode: :operands) - numeric_return_candidates)
  end

  # A name of checked_alias_name_candidates joins the table once every definition is an attr_reader whose pool
  # carries CHECKED, once (a name the table later drops stays dropped). True when one was admitted.
  def admit_checked_alias_names
    admitted = false
    @rc_checked_alias_names.each do |name|
      next if @rc_return.key?(name) || @rc_admitted_alias_names.include?(name) || !checked_accessor_name?(name)
      next if bytecode_ir_name_removed?(name)

      @rc_admitted_alias_names << name
      @rc_return[name] = 0
      @rc_send_ireps[name].merge(return_call_labels(name))
      @rc_send_ireps[name].each { |label| return_class_invalidate(label) }
      admitted = true
    end
    admitted
  end

  # Labels of the bodies with a RETURN_CALL_OPS send of +name+: the flows a change of its set invalidates.
  def return_call_labels(name)
    @rc_call_labels ||= @ireps.each_with_object(Hash.new { |h, k| h[k] = Set.new }) do |(label, irep), index|
      BytecodeIR.for(irep).each_with_op(*RETURN_CALL_OPS) { |insn, _| index[insn.sym] << label }
    end
    @rc_call_labels.fetch(name, Set.new)
  end

  # One growth pass; true when a name's set grew or the name was dropped (it may return an unmodelled class).
  def grow_return_classes
    changed = false
    @rc_return.keys.each do |name|
      current = @rc_return[name]
      joined = 0
      return_table_definitions(name).each { |d| joined |= return_class_def_mask(d) }
      if (joined & NumericFlow::OTHER) != 0
        @rc_return.delete(name)
      elsif (joined | current) == current
        next
      else
        @rc_return[name] = current | joined
      end
      @rc_send_ireps[name].each { |label| return_class_invalidate(label) }
      changed = true
    end
    changed
  end

  def return_class_invalidate(label)
    stack = [label]
    seen = Set.new
    until stack.empty?
      cur = stack.pop
      next unless seen.add?(cur)

      @rc_states.delete(cur)
      @rc_writes.delete(cur)
      stack.concat(Array(@ireps[cur]&.reps))
      stack.concat(Array(@block_return_parents&.fetch(cur, nil)))
    end
  end

  def return_class_states(irep)
    return @rc_states[irep.label] if @rc_states.key?(irep.label)

    writes = {}
    @rc_writes[irep.label] = writes
    @rc_states[irep.label] = BytecodeIR::NumericClasses.states(irep, return_class_table_oracle(irep), fixnum_proof_ctx(irep)[:upvars], writes)
  end

  # POOL_SELF_CLASS: the oracle of the table-building and pool-growth flow. A method body whose `self` is a fixed class
  # set (return_class_self_receiver) reads LOADSELF as that set, so `Menu.new(self, state)` passes the class of the
  # method's own receiver into the argument pool. Everything else about the flow is the generic oracle's: the register 0
  # and every implicit-receiver call still answer OTHER, which keeps this a pure refinement of LOADSELF.
  def return_class_table_oracle(irep)
    receiver = pool_self_class_enabled? ? return_class_self_receiver(irep) : nil
    return @rc_oracle unless receiver

    @rc_load_self_oracles ||= {}
    @rc_load_self_oracles[receiver] ||= LoadSelfOracle.new(self, receiver)
  end

  # Sends that run a method body with a receiver other than the one it was found on. A body reached through an
  # UnboundMethod, or defined from a Method object, is not owned by one class any more.
  POOL_SELF_REBINDING_SENDS = %w[instance_method bind bind_call unbind define_method].freeze

  def pool_self_class_enabled?
    pool_self_class_refusal.nil?
  end

  # Why LOADSELF stays unknown in the table-building flow, or nil. BC2CPP_POOL_SELF_CLASS=0 turns it off; a program that
  # rebinds method bodies (POOL_SELF_REBINDING_SENDS, `define_method` with a block excepted: a block body is not a method
  # irep and keeps the generic oracle) withdraws it, and so does Ruby outside the closed world that spells one of them.
  def pool_self_class_refusal
    return @pool_self_class_refusal if defined?(@pool_self_class_refusal)

    @pool_self_class_refusal = compute_pool_self_class_refusal
  end

  def compute_pool_self_class_refusal
    return 'BC2CPP_POOL_SELF_CLASS=0' if ENV.fetch('BC2CPP_POOL_SELF_CLASS', '1') == '0'
    return 'no closed world' unless @closed_world

    POOL_SELF_REBINDING_SENDS.each do |name|
      return "outside Ruby spells #{name}" if @closed_world.outside_ruby_token?(name)
    end
    @ireps.each_value do |irep|
      BytecodeIR.for(irep).each_with_op(*POOL_SELF_SEND_OPS) do |insn, _|
        next unless POOL_SELF_REBINDING_SENDS.include?(insn.sym)
        next if insn.sym == 'define_method' && BytecodeIR::Ops::BLOCK_SEND_FAMILY.include?(insn.op)

        return "#{insn.sym} at #{irep.label}"
      end
    end
    nil
  end

  POOL_SELF_SEND_OPS = %i[SEND SEND0 SENDB SSEND SSEND0 SSENDB].freeze

  # On-demand counterpart to the table-building flow. It can use stable scoped
  # return facts without changing the global name summaries or class pools.
  def return_class_scoped_states(irep)
    return nil unless @rc_scoped_ready
    return @rc_scoped_states[irep.label] if @rc_scoped_states.key?(irep.label)
    if @rc_scoped_active_labels.include?(irep.label)
      @rc_scoped_cuts += 1
      return nil
    end

    writes = {}
    @rc_scoped_writes[irep.label] = writes
    @rc_scoped_active_labels << irep.label
    building = true
    @rc_scoped_states[irep.label] = BytecodeIR::NumericClasses.states(irep, return_class_method_oracle(irep), fixnum_proof_ctx(irep)[:upvars], writes)
  ensure
    @rc_scoped_active_labels&.delete(irep.label) if building
  end

  # Only a uniquely owned instance method frame has this lexical self fact.
  # A shared body, a module body or a nested closure may run with another self.
  def return_class_method_oracle(irep)
    return @rc_oracle if ENV['BC2CPP_CALL_CONTEXT_RESULTS'] == '0'

    receiver = return_class_self_receiver(irep)
    receiver ? ReceiverOracle.new(self, receiver) : @rc_oracle
  end

  # The class set `self` holds in the instance method whose body is +irep+ (the declared class and its descendants, or
  # the class alone when it has none), or nil when the body is shared, is not an instance method of a declared class,
  # or the hierarchy is not fully visible.
  # The seeded receiver (ENTRY_SEEDS) must agree with the closed-world model below, or the answer is refused.
  def return_class_self_receiver(irep)
    model = return_class_self_receiver_model(irep)
    definition = @owner_of[irep.label]
    seeded = definition && bytecode_ir_entry_seed_self_class(definition)
    return model unless seeded
    return nil unless model == numeric_class_bit(seeded)

    model
  end

  def return_class_self_receiver_model(irep)
    definition = @owner_of[irep.label]
    owner = definition&.owner
    return nil unless definition && !definition.core && @closed_world.class_declared?(owner) &&
                      @closed_world.instance_class?(owner)

    @rc_body_owners ||= (@registry.values.flatten + Array(self.class.core_hidden_defs))
                       .flat_map { |d| [d.irep, d.copy_irep].compact.uniq.map { |label| [label, d.owner] } }
                       .group_by(&:first).transform_values { |entries| entries.to_set(&:last) }
    return nil unless @rc_body_owners[irep.label] == Set[owner]

    if @closed_world.exact_class?(owner)
      numeric_class_bit(owner)
    else
      return nil if ENV['BC2CPP_USER_RECEIVER_UNIONS'] == '0'

      hierarchy = @closed_world.class_hierarchy(owner)
      return nil unless hierarchy && hierarchy[:wild].empty?

      classes = [owner] + hierarchy[:descendants].to_a
      return nil unless classes.size <= 8 && classes.all? { |klass| @closed_world.class_declared?(klass) && @closed_world.instance_class?(klass) }

      classes.reduce(0) { |mask, klass| mask | numeric_class_bit(klass) }
    end
  end

  # Class set one definition returns: its own return sites and the `return`s of blocks nested in it.
  def return_class_def_mask(d, scoped: false)
    return native_result_def_mask(d, classes: true) if d.owner == '<native>'
    return return_class_accessor_mask(d) unless d.irep

    irep = @ireps[d.irep]
    states = scoped ? return_class_scoped_states(irep) : return_class_states(irep)
    return NumericFlow::OTHER unless states

    joined = return_class_block_returns(irep, scoped: scoped)
    return NumericFlow::OTHER if joined.nil?

    BytecodeIR::NumericClasses.returned_mask(irep, states, joined)
  end

  # The value a `return` inside a block nested in +irep+ hands back from the method (RETURN_BLK, at
  # any depth); nil when such a block is not modelled. A `break` is the result of the call that took
  # the block, which a SENDB never reads. A lambda's own RETURN_BLK is counted as well: only ever a
  # superset.
  def return_class_block_returns(irep, scoped: false)
    BytecodeIR.nested_bodies(irep).reduce(0) do |joined, child|
      next joined unless BytecodeIR::NumericClasses.block_returns?(child)

      states = scoped ? return_class_scoped_states(child) : return_class_states(child)
      return nil unless states

      joined | BytecodeIR::NumericClasses.block_return_mask(child, states)
    end
  end

  # OPERATOR_SENDS: an ADD/SUB/MUL whose receiver can be no number runs no native arithmetic; it is the one-argument
  # send codegen compiles it as (compile_operator_fallback), R[a] the receiver and R[a+1] the argument, so its class
  # is that send's. BC2CPP_OPERATOR_SENDS=0 leaves it OTHER.
  def return_class_operator_mask(irep, index, insn, sym, state)
    recv = state[insn.reg.to_i]
    # 0 is a receiver no path has reached yet; answering OTHER would drop a pool the fixpoint is still growing.
    return 0 if recv == 0 && operator_sends?
    return NumericFlow::OTHER unless operator_sends? && recv.is_a?(Integer) && recv.positive? &&
                                     (recv & (NumericFlow::NUM | NumericFlow::OTHER | NumericFlow::EXC)).zero?

    @operator_send_insns ||= {}
    send = @operator_send_insns[[sym, insn.reg]] ||= Insn.synthetic(:SEND, "R#{insn.reg} :#{sym} n=1")
    return_class_send_mask(irep, index, send, state)
  end

  # EXACT_ARITH: a send whose receiver is only Integer or Float gets the numeric flow's answer (`%`, `abs`, `to_i`,
  # the bit operators; numeric_send_on_class and its gates), or nil when that answer is not a class.
  def exact_numeric_send_mask(insn, state)
    return nil unless exact_arith? && %i[SEND SEND0].include?(insn.op)

    recv = state[insn.reg.to_i]
    argc = insn.op == :SEND0 ? 0 : (insn.plain_fixed_argc? ? insn.argc : nil)
    # A receiver no path has reached yet (0) gives no value either, so a pool still growing is not dropped.
    if recv == 0
      answered = !numeric_send_on_class(NumericFlow::INT, insn.sym, argc, insn, state).anybits?(NumericFlow::OTHER)
      return answered ? 0 : nil
    end
    return nil unless recv.is_a?(Integer) && recv.positive? && (recv & ~NumericFlow::NUM).zero?

    mask = [NumericFlow::INT, NumericFlow::FLT].reduce(0) do |acc, bit|
      recv.anybits?(bit) ? acc | numeric_send_on_class(bit, insn.sym, argc, insn, state) : acc
    end
    mask.anybits?(NumericFlow::OTHER) ? nil : mask
  end

  def exact_arith?
    return @exact_arith if defined?(@exact_arith)

    @exact_arith = ENV['BC2CPP_EXACT_ARITH'] != '0'
  end

  def operator_sends?
    return @operator_sends if defined?(@operator_sends)

    @operator_sends = ENV['BC2CPP_OPERATOR_SENDS'] != '0'
  end

  # Class set of a SEND-family result: a tracked name's set, the receiver's own set for `freeze`, a native
  # result fact, or the class bit of a stable `Klass.new`.
  def return_class_send_mask(irep, index, insn, state = nil)
    name = insn.sym
    return NumericFlow::OTHER unless name

    # ARRAY_TIMES_RESULT holds for a removed Array#* too (native_array_times_result).
    times = state && ENV['BC2CPP_NATIVE_CLASS_RESULTS'] != '0' && native_array_times_result(insn, state)
    return times if times
    # A removed name's body may not be the one that runs: the same refusal as bytecode_ir_call_result_classes.
    return NumericFlow::OTHER if @closed_world && bytecode_ir_name_removed?(name)

    slice = state && native_array_slice2_result(insn, state)
    return slice if slice

    numeric = state && exact_numeric_send_mask(insn, state)
    return numeric if numeric

    ruby_result = state && core_ruby_class_result(irep, index, insn, state)
    return ruby_result if ruby_result

    core_result = state && native_core_class_result(insn, state)
    return core_result if core_result

    vetted = state && vetted_fresh_array_mask(insn, state)
    return vetted if vetted

    if name == 'dup' && insn.op == :SEND0 && state && native_dup_result_safe?
      mask = state[insn.reg.to_i]
      allowed = RETURN_CORE_CLASS.keys.reduce(NumericFlow::NIL, :|) | (@numeric_class_bits || {}).values.reduce(0, :|)
      return mask if mask.is_a?(Integer) && (mask & ~allowed).zero?
    end

    tracked = @rc_return[name]
    return tracked if tracked && return_class_of_mask(tracked)
    scoped = state && @rc_scoped_ready && return_class_scoped_send_mask(name, insn, state)
    return scoped if scoped
    # A harness that builds only the return-class table (no declared-return model) has no declared returns to read.
    declared = %i[SEND SEND0 SSEND SSEND0].include?(insn.op) && respond_to?(:declared_exact_return_mask, true) &&
               declared_exact_return_mask(name)
    return declared if declared && (tracked.nil? || !tracked.is_a?(Integer) || tracked.anybits?(NumericFlow::OTHER))
    return tracked if tracked
    return return_class_freeze_mask(insn, state) if state && name == 'freeze' && insn.op == :SEND0

    native = state && %i[SEND SEND0].include?(insn.op) && native_result_flow_mask(name, state[insn.reg.to_i])
    return native if native
    # NATIVE_RETURN_CLASSES: a name the join proves returns one class returns it for every receiver, so an unknown
    # receiver's send has that class too.
    joined = joined_send_class_bit(name, insn)
    return joined if joined
    return NumericFlow::OTHER unless name == 'new' && %i[SEND SEND0].include?(insn.op)

    # Read the constructor input before its result joins another CFG path.
    if ENV['BC2CPP_USER_RECEIVER_UNIONS'] != '0'
      klass = constant_object_owner(irep, index, insn.reg, numeric_owner_of(irep)&.owner)
      if klass && !RETURN_BITLESS_CLASSES.include?(klass) && stable_standard_constructor_class?(klass)
        return numeric_class_bit(klass)
      end
    end

    key = [irep.label, index]
    @rc_new_class[key] = exact_new_class_at(irep, index + 1, insn.reg, numeric_owner_of(irep)) unless @rc_new_class.key?(key)
    klass = @rc_new_class[key]
    return numeric_class_bit(klass) if klass && !RETURN_BITLESS_CLASSES.include?(klass)

    # CORE_NEW_EXACT: `Array.new(n)`, `Hash.new(0)`, `String.new(s)` on the proven core class object is a fresh
    # instance of exactly that class (Class#new allocates from its receiver, whatever #initialize does), so it is
    # the class's own bit, as a literal is.
    core_bit = klass && RETURN_CORE_CLASS.key(klass)
    core_bit && core_new_exact?(klass) ? core_bit : NumericFlow::OTHER
  end

  # The construction of +klass+ (a core class with its own bit) is Class#new on exactly that class: the constant
  # cannot be rebound, and the lookup of `new` and `allocate` up its chain is the standard one
  # (stable_standard_constructor_class?, the proof GENERIC_OBJECT_CONSTRUCTION builds by).
  def core_new_exact?(klass)
    @core_new_exact ||= {}
    return @core_new_exact[klass] if @core_new_exact.key?(klass)

    @core_new_exact[klass] = stable_standard_constructor_class?(klass) ? true : false
  end

  # The removed-name scan (ClosedWorld#method_removed?) that refuses a self-call's declared contract
  # (RbsSignatures.ir_types). A body-inferred result is no proof either: the body may not be the one that runs.
  def bytecode_ir_name_removed?(name) = @closed_world.method_removed?(name.to_s)

  # IR callers consume only complete, unguarded facts from the settled oracles.
  def bytecode_ir_call_result_classes(irep, index)
    return nil unless @foreign_method_names && @closed_world&.exact_instances_singleton_free? && @native_results_ready && @rc_scoped_ready

    insn = BytecodeIR.for(irep).source_at(index)
    return nil unless BytecodeIR::Ops::SEND.include?(insn.op)
    return nil if bytecode_ir_name_removed?(insn.sym)

    state = return_class_states(irep)&.[](index)
    return nil unless state

    oracle = return_class_table_oracle(irep)
    mask = BytecodeIR::Ops::BLOCK_SEND_FAMILY.include?(insn.op) ? oracle.block_send_mask(irep, index, insn, state) : oracle.send_mask(irep, index, insn, state)
    if (!mask.is_a?(Integer) || mask.anybits?(NumericFlow::OTHER)) && %i[SEND SEND0].include?(insn.op)
      receiver = state[insn.reg.to_i]
      known = NUMERIC_SEND_OWNERS.keys.sum
      if receiver.is_a?(Integer) && receiver.positive? && (receiver & ~known).zero?
        argc = insn.op == :SEND0 ? 0 : (insn.plain_fixed_argc? ? insn.argc : nil)
        mask = NUMERIC_SEND_OWNERS.keys.reduce(0) do |joined, bit|
          receiver.anybits?(bit) ? joined | numeric_send_on_class(bit, insn.sym, argc, insn, state) : joined
        end
      end
    end
    classes = bytecode_ir_mask_classes(mask)
    return classes if classes
    return nil unless %i[SEND SEND0].include?(insn.op) && (argc = insn.op == :SEND0 ? 0 : insn.plain_fixed_argc? && insn.argc)

    receivers = bytecode_ir_mask_classes(state[insn.reg.to_i])
    return nil unless receivers

    results = receivers.map { |klass| bytecode_ir_native_expression_classes(insn.sym, RbsSignatures.ir_class_name(klass), argc) }
    results.any?(&:nil?) ? nil : results.reduce(Set.new, :|).freeze
  end

  # Exhaustive entry admission is retained; only the single-definition rule
  # is replaced by stable receiver-specific lookup. These facts never seed codegen.
  def bytecode_ir_argument_classes(definition, position, read: nil)
    argument_classes_at_sites(definition, position, read: read, optional: false)
  end

  # Optional positionals (R[mandatory + 1 .. mandatory + optional]). Refused unless every reaching call passes the
  # position: a call that omits it binds the default, so the call-site join says nothing about the parameter.
  def bytecode_ir_optional_argument_classes(definition, position)
    argument_classes_at_sites(definition, position, read: nil, optional: true)
  end

  def argument_classes_at_sites(definition, position, read:, optional:)
    irep = @ireps[definition.irep]
    return nil unless irep && (optional ? optional_positionals_only?(irep) : pure_mandatory_arity?(irep))

    mandatory = mandatory_arity(irep)
    accepted = mandatory..(optional ? mandatory + optional_arity(irep) : mandatory)
    return nil unless position.between?(1, accepted.end)

    sites = reaching_call_sites(definition)
    return nil unless sites

    IrArgumentTypes.classes(definition, position, sites, arity: accepted, **call_site_lookups(read),
                            argument: ->(body, index, register) { read ? read.call(body, index, register) : bytecode_ir_source_classes(body, index, register) })
  end

  # Every call site of the name, or nil when the name is dynamic, foreign, outside-referenced or poisoned: the
  # precondition of every call-site join. A def's name is never a call site of its own (ENTRY_ARG_DEF_OPS).
  def reaching_call_sites(definition)
    return nil if ENV['BC2CPP_IR_ARGUMENT_TYPES'] == '0'
    return nil unless @foreign_method_names && @outside_tokens && @closed_world&.exact_instances_singleton_free?
    return nil unless @native_results_ready && @rc_scoped_ready

    name = definition.name
    return nil if @foreign_method_names.include?(name) || @outside_tokens.include?(name)
    return nil unless name.match?(/\A[A-Za-z_]/) && name != 'initialize'
    return nil if numeric_dynamically_named?(name)

    sites, poisoned = entry_arg_call_index
    return nil if poisoned.include?(name) || sites[name].empty?

    sites[name]
  end

  def call_site_lookups(read)
    { receiver: ->(body, index, register) {
        implicit = read && %i[SSEND SSEND0 SSENDB].include?(BytecodeIR.for(body).source_at(index).op)
        read && !implicit ? read.call(body, index, register) : bytecode_ir_argument_receiver_classes(body, index, register)
      },
      target: ->(method, klass) { closed_world_exact_target(method, klass) } }
  end

  # Rest parameter element type (`*rest`). A keyword-carrying site is refused: its pairs sit in the positional slots
  # the join reads, so the element values would not be the positionals the def binds.
  def bytecode_ir_rest_argument_classes(definition)
    irep = @ireps[definition.irep]
    return nil unless irep && rest_positional_shape?(irep)

    sites = reaching_call_sites(definition)
    return nil unless sites

    IrArgumentTypes.rest_classes(definition, sites, **call_site_lookups(nil), fixed: mandatory_arity(irep) + optional_arity(irep),
                                 minimum: mandatory_arity(irep),
                                 argument: ->(body, index, register) { bytecode_ir_source_classes(body, index, register) },
                                 admit: ->(body, index) { !BytecodeIR.for(body).source_at(index).keyword_arguments? })
  end

  # Block parameter: Set[:Proc] when every reaching call passes a literal block or lambda. A site that passes no
  # block binds nil; a SENDB whose keyword pairs are dynamic (`nk=*`) has no fixed block slot, so it refuses.
  def bytecode_ir_block_proc_classes(definition)
    irep = @ireps[definition.irep]
    return nil unless irep && block_param_shape?(irep)

    sites = reaching_call_sites(definition)
    return nil unless sites

    IrArgumentTypes.block_proc(definition, sites, **call_site_lookups(nil),
                               proc_value: ->(body, index, register, argc) {
                                 insn = BytecodeIR.for(body).source_at(index)
                                 nk = insn.keyword_argc
                                 next false unless %i[SENDB SSENDB].include?(insn.op) && !insn.keyword_splat?

                                 # Keyword pairs (key, value) follow the positionals; the block is the slot after them.
                                 block = register + argc + 2 * nk.to_i + 1
                                 BytecodeIR.all_writers_reaching?(body, index, block) { |_, writer| %i[LAMBDA BLOCK].include?(writer.op) }
                               })
  end

  # BLOCK_YIELD_TYPES: the classes a Ruby yielder passes to its block at its yield sites (nil when it yields nothing,
  # { reason: } when it is not typed). +param_classes+ maps a required position to the classes its inferred parameter
  # row proves (type_facts.rb); a yielded value that is still that parameter's entry value takes them.
  def bytecode_ir_yield_block_types(definition, param_classes = {})
    irep = @ireps[definition.irep]
    return nil unless irep

    BlockYieldTypes.proven(irep, @ireps, value_class: lambda do |body, index, register|
      yielded_param_classes(body, index, register, param_classes) || bytecode_ir_source_classes(body, index, register)
    end)
  end

  # The classes of a required positional that the value at +index+ still is (only its entry value reaches it), else nil.
  def yielded_param_classes(irep, index, register, param_classes)
    defs = BytecodeIR.for(irep).reaching_definitions(index, register, through_handlers: true, shared: true)
    return nil unless defs && !defs.empty? && defs.all?(&:entry?)

    positions = defs.map { |df| df.reg.to_i }.uniq
    return nil unless positions.one?

    param_classes[positions.first]
  end

  # Keyword `name`: the value at every reaching call. Keyword pairs are flat registers after the positionals
  # (compile_keyword_send), so the key is read as a LOADSYM and the value at the send itself. An optional keyword
  # joins the class of its literal default, which an omitting call binds; a non-literal default refuses the join.
  def bytecode_ir_keyword_argument_classes(definition, name)
    irep = @ireps[definition.irep]
    return nil unless irep && keyword_join_shape?(irep, name)

    sites = reaching_call_sites(definition)
    return nil unless sites

    program = BytecodeIR.for(irep)
    karg = program.each_source.find { |insn, _index| insn.op == :KARG && insn.sym.to_s == name }&.last
    optional = program.instructions_with_op(:KEY_P).any? { |insn| insn.sym.to_s == name }
    default = optional ? BytecodeIR::Types.optional_keyword_default_class(irep, karg, program.source_at(karg).reg) : nil
    return nil if optional && !default

    IrArgumentTypes.keyword_classes(definition, sites, **call_site_lookups(nil), default: default && Set[default],
                                    value: ->(body, index, register, argc) {
                                      insn = BytecodeIR.for(body).source_at(index)
                                      nk = insn.keyword_argc
                                      # No keyword token passes no keyword when the positional count is fixed,
                                      # or absent (SEND0); a splatted count may carry a keyword hash, so it refuses.
                                      if !insn.keyword_arguments? && (insn.argc_operand.nil? || insn.argc.is_a?(Integer))
                                        next optional ? Set[] : nil
                                      end
                                      next nil unless nk.is_a?(Integer)

                                      pairs = (0...nk.to_i).map do |k|
                                        [literal_symbol_write(body, index, register + argc + 1 + 2 * k), register + argc + 2 + 2 * k]
                                      end
                                      next nil if pairs.any? { |key, _| key.nil? }

                                      matches = pairs.select { |key, _| key == name }
                                      next Set[] if matches.empty? && optional
                                      next nil unless matches.size == 1

                                      bytecode_ir_source_classes(body, index, matches.first.last)
                                    })
  end

  def bytecode_ir_call_graph_argument_classes(definition, position)
    return nil if ENV['BC2CPP_IR_CALL_GRAPH_TYPES'] == '0' || ENV['BC2CPP_IR_ARGUMENT_TYPES'] == '0'
    return nil unless @native_results_ready && @rc_scoped_ready

    @ir_call_graph_arguments ||= IrCallGraphTypes.collect(self, @registry.values.flatten, @ireps)
    @ir_call_graph_arguments.dig(definition.irep, position)
  end

  def numeric_oracle_pool_mask(irep, insn)
    NumericOracle.new(self).pool_mask(irep, insn)
  end

  def bytecode_ir_context_results
    return nil if ENV['BC2CPP_IR_CONTEXT_RESULTS'] == '0'
    return nil unless @foreign_method_names && @closed_world&.exact_instances_singleton_free? && @native_results_ready && @rc_scoped_ready

    @ir_context_results ||= IrContextResults.new(self, @ireps,
                                               max_contexts: Integer(ENV.fetch('BC2CPP_IR_CONTEXT_MAX_CONTEXTS', IrContextResults::MAX_CONTEXTS.to_s)),
                                               max_rounds: Integer(ENV.fetch('BC2CPP_IR_CONTEXT_MAX_ROUNDS', IrContextResults::MAX_ROUNDS.to_s)))
  end

  def bytecode_ir_argument_receiver_classes(irep, index, register)
    if %i[SSEND SSEND0 SSENDB].include?(BytecodeIR.for(irep).source_at(index).op)
      bytecode_ir_mask_classes(return_class_self_receiver(irep))
    else
      bytecode_ir_source_classes(irep, index, register)
    end
  end

  # Read-point facts retain slot invalidation and incoming-argument proofs.
  def bytecode_ir_source_classes(irep, index, reg)
    return nil unless @foreign_method_names && @closed_world&.exact_instances_singleton_free? && @native_results_ready && @rc_scoped_ready
    return nil unless reg.is_a?(Integer) && reg < irep.nregs

    bytecode_ir_mask_classes(return_class_states(irep)&.[](index)&.[](reg))
  end

  def bytecode_ir_mask_classes(mask)
    return nil unless mask.is_a?(Integer) && mask.positive?
    return nil if mask.anybits?(NumericFlow::OTHER | NumericFlow::EXC | NumericFlow::CHECKED)

    primitive = { NumericFlow::INT => :Integer, NumericFlow::FLT => :Float, NumericFlow::ARR => :Array,
                  NumericFlow::HSH => :Hash, NumericFlow::STR => :String, NumericFlow::NIL => :NilClass, NumericFlow::RNG => :Range }
    # LCF object kinds (LcfRowFlow) are exactly one class each, named by the row-flow model, so they are admitted
    # only while that model is on: a kind bit without it names nothing.
    kinds = mask & ~((1 << NumericFlow::OBJECT_KIND_BASE) - 1)
    allowed = primitive.keys.reduce(NumericFlow::CLASS_BITS, :|)
    return nil unless ((mask & ~kinds) & ~allowed).zero?

    classes = primitive.filter_map { |bit, klass| klass if mask.anybits?(bit) }.to_set
    remaining = mask & NumericFlow::CLASS_BITS
    until remaining.zero?
      bit = remaining & -remaining
      klass = return_class_name_of_bit(bit)
      return nil unless klass

      classes << klass.to_sym
      remaining &= ~bit
    end
    until kinds.zero?
      bit = kinds & -kinds
      kind = lcf_rows_model&.kind(bit)
      return nil unless kind

      classes << (kind.file_class || kind.owner).to_sym
      kinds &= ~bit
    end
    classes.freeze
  end

  # NILABLE_SCOPED_RECEIVER: a send whose name nil does not answer (nil_unanswerable?) raises on a nil receiver and
  # writes nothing, so the value it does return comes from the receiver's other classes. The receiver mask without
  # NIL, or nil when there is nothing to strip. BC2CPP_NILABLE_SCOPED_RECEIVER=0 keeps nil-or-K receivers unscoped.
  def nilable_scoped_receiver(name, receiver)
    return nil unless receiver.is_a?(Integer) && receiver.anybits?(NumericFlow::NIL)

    rest = receiver & ~NumericFlow::NIL
    return nil if rest.zero? || rest.anybits?(NumericFlow::OTHER)
    return nil if ENV['BC2CPP_NILABLE_SCOPED_RECEIVER'] == '0' || !nil_unanswerable?(name)

    rest
  end

  # A name-wide summary can be ambiguous even when this exact receiver selects one
  # body. Analyze that body with the CFG-aware flow; the element tracer's linear
  # writer scan is only suitable for guarded hints.
  def return_class_scoped_send_mask(name, insn, state)
    return nil unless %i[SEND SEND0].include?(insn.op)

    receiver = state[insn.reg.to_i]
    stripped = nilable_scoped_receiver(name, receiver)
    if stripped
      state = state.dup
      state[insn.reg.to_i] = receiver = stripped
    end
    receiver_class = return_class_of_mask(receiver)
    return return_class_union_send_mask(name, insn, state, receiver) unless receiver_class
    return nil unless receiver_class && !RETURN_CORE_CLASS.value?(receiver_class)

    argc = insn.op == :SEND0 ? 0 : (insn.plain_fixed_argc? ? insn.argc : nil)
    arguments = argc && (1..argc).map { |arg| state[insn.reg.to_i + arg] || NumericFlow::OTHER }
    contextual = arguments && ENV['BC2CPP_CALL_CONTEXT_RESULTS'] != '0'
    key = [receiver_class, name, contextual ? arguments : nil]
    return @rc_scoped_return_cache[key] if @rc_scoped_return_cache.key?(key)
    if @rc_scoped_return_active.include?(key)
      @rc_scoped_cuts += 1
      return nil
    end

    definition = closed_world_exact_target(name, receiver_class, accessor: argc == 0)
    return return_class_scoped_accessor_mask(definition, key) if definition && definition.irep.nil?
    return nil unless definition&.irep
    if @rc_scoped_active_labels.include?(definition.irep)
      @rc_scoped_cuts += 1
      return nil
    end

    @rc_scoped_return_active << key
    acquired = true
    cuts = @rc_scoped_cuts
    mask = contextual && return_class_context_def_mask(definition, state[insn.reg.to_i], arguments)
    mask ||= return_class_scoped_def_mask(definition)
    # DECLARED_DEF_RETURN: a body the flow cannot type answers its own checked declaration.
    unless mask.is_a?(Integer) && mask.positive? && (mask & NumericFlow::OTHER).zero?
      mask = respond_to?(:declared_def_return_mask, true) && declared_def_return_mask(definition) || mask
    end
    unless mask.is_a?(Integer) && mask.positive? && (mask & NumericFlow::OTHER).zero?
      # SCOPED_NEGATIVE_MEMO: no cycle was cut while this was computed, so asking again gives the same nil.
      @rc_scoped_return_cache[key] = nil if @rc_scoped_cuts == cuts
      return nil
    end

    klass = return_class_of_mask(mask) || scoped_nilable_result_class(mask)
    valid = klass && (contextual || !RETURN_CORE_CLASS.value?(klass))
    result = valid ? mask : nil
    @rc_scoped_return_cache[key] = result
  ensure
    @rc_scoped_return_active.delete(key) if acquired
  end

  # VETTED_FRESH_ARRAY: on an exact Array, a name whose every definition is native, mruby's own Ruby or a vetted
  # fresh-Array override (core_array_return?, `# bc2cpp-vetted: fresh-array`) answers a copy, an exact Array too.
  # BC2CPP_VETTED_FRESH_ARRAY=0 leaves it unknown.
  def vetted_fresh_array_mask(insn, state)
    return nil unless ENV['BC2CPP_VETTED_FRESH_ARRAY'] != '0' && %i[SEND SEND0].include?(insn.op) && state[insn.reg.to_i] == NumericFlow::ARR

    name = insn.sym
    @vetted_fresh_array ||= {}
    return @vetted_fresh_array[name] if @vetted_fresh_array.key?(name)

    @vetted_fresh_array[name] = vetted_fresh_array_name?(name) ? NumericFlow::ARR : nil
  end

  def vetted_fresh_array_name?(name)
    return false unless defined?(VETTED_ARRAY_RETURN_OVERRIDES) && VETTED_ARRAY_RETURN_OVERRIDES.include?("Array##{name}")
    return false unless @closed_world&.exact_instances_singleton_free? && @closed_world.method_missing_classes.empty?
    return false if @closed_world.unknown_def?(name) || Array(@prepended_modules['Array']).any? || @unknown_mixins.include?('Array')

    installed = symbol_installed_names
    return false unless installed && !installed.include?(name) && !numeric_aliased_names.include?(name)
    return false if bytecode_ir_name_removed?(name) || singleton_tainted_for?('Array', [name])
    return false unless @closed_world.outside_ruby_paths_defining(name).all? { |path| CoreDefs.core_source?(path) }
    return false unless @native_name_sources && !block_core_native_registered?('Array', name)

    # mruby's own Ruby bodies (MethodDef#core) are among those core_array_return? vouches for, as RbsRecordValues reads it.
    core_array_return?(name, { name => (@registry[name] || []).reject(&:core) })
  end

  SCOPED_SCALAR_CLASSES = { NumericFlow::INT => 'Integer', NumericFlow::FLT => 'Float' }.freeze

  # SCOPED_NILABLE_RESULT: the one class of a resolved body's result that may also be nil (`C?`, `Array?`), or an
  # Integer or Float result, which have no class bit. The mask is the body's whole result set either way, so it is
  # passed on as is. BC2CPP_SCOPED_NILABLE_RESULTS=0 keeps one class bit only.
  def scoped_nilable_result_class(mask)
    return nil unless scoped_nilable_results? && mask.is_a?(Integer) && mask.positive?

    base = mask & ~NumericFlow::NIL
    return nil if base.zero?

    SCOPED_SCALAR_CLASSES[base] || return_class_of_mask(base)
  end

  def scoped_nilable_results?
    return @scoped_nilable_results if defined?(@scoped_nilable_results)

    @scoped_nilable_results = ENV['BC2CPP_SCOPED_NILABLE_RESULTS'] != '0'
  end

  # BOTTOM_BLOCK_RECEIVER: the receiver of a literal-block send is a name the table has not given a class yet (its
  # mask is 0, the optimistic start of the growth loop, not a class nobody can name), so the send has no result yet
  # either; the loop re-runs it when the name grows. Answering OTHER there dropped `x.keys.select { }` and
  # `@slot = @slot.select { }` for good, since a dropped name never returns to the table.
  def bottom_block_receiver_mask(insn, state)
    return nil unless bottom_block_receivers_enabled? && insn.op == :SENDB && !@rc_scoped_ready

    state[insn.reg.to_i] == 0 ? 0 : nil
  end

  # BC2CPP_BOTTOM_BLOCK_RECEIVERS=0 turns the bottom receiver of a literal-block send back into an unknown result.
  def bottom_block_receivers_enabled?
    ENV.fetch('BC2CPP_BOTTOM_BLOCK_RECEIVERS', '1') != '0'
  end

  # SCOPED_ACCESSOR_RETURN: the exact class selects one attr_reader, so the send answers that slot's class set
  # (return_class_accessor_mask) even when the name has another, unmodelled definition elsewhere and so is not in
  # the name-wide table. The receiver is exactly this class (singleton-free), so only this class's reader runs.
  def return_class_scoped_accessor_mask(definition, key)
    return nil unless scoped_accessor_return_enabled?

    mask = return_class_accessor_mask(definition)
    result = mask.positive? && (mask & NumericFlow::OTHER).zero? ? mask : nil
    @rc_scoped_return_cache[key] = result
  end

  # BC2CPP_SCOPED_ACCESSOR_RETURNS=0 turns the exact-receiver accessor fact off.
  def scoped_accessor_return_enabled?
    ENV.fetch('BC2CPP_SCOPED_ACCESSOR_RETURNS', '1') != '0'
  end

  # Every possible exact user receiver must select a stable Ruby body and agree
  # on one result class; unknown, nil and core receiver bits cannot be dropped.
  def return_class_union_send_mask(name, insn, state, receiver)
    return nil if ENV['BC2CPP_USER_RECEIVER_UNIONS'] == '0'
    return nil unless receiver.is_a?(Integer) && receiver.positive?

    bits = numeric_receiver_class_bits(receiver)
    return nil unless bits && bits.size >= 2

    result = nil
    bits.each do |bit|
      inputs = state.dup
      inputs[insn.reg.to_i] = bit
      mask = return_class_scoped_send_mask(name, insn, inputs)
      return nil unless mask && return_class_of_mask(mask)
      return nil if result && result != mask

      result = mask
    end
    result
  end

  def exact_flow_user_union_plan(irep, index, reg, name, argc)
    return nil if ENV['BC2CPP_USER_RECEIVER_UNIONS'] == '0'

    receiver = exact_flow_mask(irep, index, reg)
    return nil unless receiver.is_a?(Integer) && receiver.positive?

    # NILABLE_UNION: inside the non-nil arm of a nil-or-union receiver the tested register is not nil.
    receiver = exact_flow_strip_nil(irep, index, reg.to_i, receiver)
    bits = numeric_receiver_class_bits(receiver)
    return nil unless bits && bits.size >= 2

    bits.map do |bit|
      klass = return_class_name_of_bit(bit)
      candidate = closed_world_exact_target(name, klass) ||
                  closed_world_inherited_target(name, klass) ||
                  class_world_exact_target(name, klass)
      return nil unless direct_callable?(candidate, argc)
      return nil if @only_owners && !@only_owners.include?(candidate.owner) && !@other_owners&.include?(candidate.owner)

      [klass, candidate]
    end
  end

  # The final arm is exhaustive because the flow contains only these class bits.
  def user_receiver_union_code(plan, name, dest, recv, argv)
    groups = plan.group_by(&:last).map { |target, entries| [target, entries.map(&:first)] }
    calls = groups.map do |target, classes|
      impl = cpp_name(target.owner, target.name) + '_impl'
      args, = direct_call_args(target, argv, impl)
      call = "r#{dest} = #{impl}(M, #{([recv] + args).join(', ')});"
      check = classes.map { |klass| "#{owner_class_ptr_expr(klass)} == bc2cpp_union_class" }.join(' || ')
      [check, call]
    end
    last = calls.pop.last
    branches = calls.map { |check, call| "if (#{check}) {\n    #{call}\n  } else " }.join
    "  // USER_RECEIVER_CASES :#{name}, exhaustive exact class set, direct C++ calls with no dynamic fallback\n" \
      "  {\n  struct RClass* bc2cpp_union_class = #{obj_class_expr(recv)};\n  #{branches}{\n    #{last}\n  }\n  }\n"
  end

  # Nested returns use independent block flows; caller masks belong only to the
  # method frame. Captured writes remain opaque.
  def return_class_context_def_mask(definition, receiver, arguments)
    body = @ireps.fetch(definition.irep)
    binding = CallContextArguments.bind(body, arguments)
    return nil unless binding
    unless Array(body.reps).empty?
      return nil if ENV['BC2CPP_BLOCK_CONTEXT_RESULTS'] == '0'
      return nil unless captured_local_class_enabled?
    end

    oracle = ContextOracle.new(self, receiver, binding)
    writes = {}
    states = BytecodeIR::NumericClasses.states(body, oracle, fixnum_proof_ctx(body)[:upvars], writes)
    return nil unless states

    block_returns = return_class_context_block_returns(body, states, writes)
    return nil if block_returns.nil?

    BytecodeIR::NumericClasses.exit_mask(body, states, block_returns) do |exit, state|
      case exit.op
      when :RETURN then state[exit.reg] || NumericFlow::OTHER
      when :RETSELF then receiver
      when :RETNIL then NumericFlow::NIL
      else NumericFlow::OTHER
      end
    end
  end

  # Captures include every later store; aliases never gain the captured slot's fact.
  def return_class_context_upvar_mask(irep, insn, contexts)
    index, level = insn.upvar_ref
    return NumericFlow::OTHER unless index

    ancestor, creation = captured_local_frame(irep, level)
    return NumericFlow::OTHER unless ancestor && index < ancestor.nregs.to_i
    return NumericFlow::OTHER if fixnum_proof_ctx(ancestor)[:upvars].include?(index)

    frame = contexts[ancestor.label]
    state = frame && frame[:states]&.[](creation)
    return NumericFlow::OTHER unless state

    (state[index] || NumericFlow::OTHER) | (frame[:writes][index] || 0)
  end

  def return_class_context_block_returns(body, states, writes)
    contexts = { body.label => { states: states, writes: writes } }
    oracle = ContextBlockOracle.new(self, contexts)
    # Depth first, so a child's frame is in +contexts+ before its own children read their captures from it.
    BytecodeIR.nested_bodies(body).reduce(0) do |joined, child|
      child_writes = {}
      child_states = BytecodeIR::NumericClasses.states(child, oracle, fixnum_proof_ctx(child)[:upvars], child_writes)
      contexts[child.label] = { states: child_states, writes: child_writes }
      next joined unless BytecodeIR::NumericClasses.block_returns?(child)
      return nil unless child_states

      joined | BytecodeIR::NumericClasses.block_return_mask(child, child_states)
    end
  end

  def return_class_scoped_def_mask(definition)
    return NumericFlow::OTHER unless definition&.irep

    return_class_def_mask(definition, scoped: true)
  end

  # initialize_copy's answer is discarded; only a fresh object's class survives.
  def native_dup_result_safe?
    return @native_dup_result_safe if defined?(@native_dup_result_safe)

    @native_dup_result_safe = audit_native_dup_result
  end

  def audit_native_dup_result
    return false if ENV['BC2CPP_NATIVE_COLLECTION_RESULTS'] == '0'
    return false unless @closed_world&.exact_instances_singleton_free? && @native_name_sources && ownerless_native_dispatch_safe?('dup')

    paths = @closed_world.native_paths_spelling('dup')
    allowed = %w[3rd/mruby/src/class.c 3rd/mruby/src/kernel.c]
    !paths.empty? && paths.all? do |path|
      relative = allowed.find { |suffix| path.end_with?("/#{suffix}") }
      relative && NativeClassResults.source_matches?(path, relative)
    end && allowed.all? { |relative| paths.any? { |path| path.end_with?("/#{relative}") } }
  end

  # `x.freeze` is x when the only `freeze` in the build is Kernel#freeze.
  def return_class_freeze_mask(insn, state)
    mask = kernel_freeze_only? && state[insn.reg.to_i]
    mask.is_a?(Integer) ? mask : NumericFlow::OTHER
  end

  KERNEL_FREEZE_BODY = /MRB_API mrb_value\s+mrb_obj_freeze\(mrb_state \*mrb, mrb_value self\)\s*\{.*?\n  return self;\n\}/m

  # No Ruby definition, alias or installer of `freeze` reaches an instance (Graphics.freeze is a singleton
  # method), and every native registration of it is kernel.c's mrb_obj_freeze, whose body answers its
  # receiver (checked against the source on every run).
  def kernel_freeze_only?
    return @kernel_freeze_only if defined?(@kernel_freeze_only)

    @kernel_freeze_only = kernel_freeze_audit
  end

  def kernel_freeze_audit
    world = block_core_world
    installed = symbol_installed_names
    return false unless world && @native_name_sources && world.instance_native_dispatch_safe?('freeze') && installed &&
                        !installed.include?('freeze') && !devirt_blocked_name?('freeze')

    paths = world.native_paths_spelling('freeze')
    registrations, opaque = NativeExpressionDevirt.class_registrations(paths)
    entries = registrations.fetch('freeze', [])
    kernel = paths.find { |path| File.basename(path) == 'kernel.c' }
    !entries.empty? && opaque.fetch('freeze', []).empty? && entries.all? { |entry| entry[:function] == 'mrb_obj_freeze' } &&
      !kernel.nil? && File.read(kernel).match?(KERNEL_FREEZE_BODY)
  end

  # The one class +mask+ names, or nil when it is empty, mixed (nil, another class) or unmodelled.
  def return_class_of_mask(mask)
    return nil unless mask.is_a?(Integer) && mask.positive?

    RETURN_CORE_CLASS[mask] || return_class_name_of_bit(mask)
  end

  # The exact class of register +reg+ as read by the instruction at +idx+, or nil.
  def exact_flow_class(irep, idx, reg)
    return nil unless @rc_states && irep && idx && reg && @closed_world&.exact_instances_singleton_free?

    r = reg.to_i
    return nil if r >= irep.nregs.to_i || fixnum_proof_ctx(irep)[:upvars].include?(reg)

    # The one register CHECKED_POOL_EXACT is compiling under its class test.
    return @checked_pool_override[:klass] if @checked_pool_override && @checked_pool_override[:key] == [irep.label, idx, r]
    # DECLARED_LOOP_ELEMENT: an inlined loop's parameter under its element guard.
    loop_class = declared_loop_element_class(irep, idx, reg)
    return loop_class if loop_class

    states = return_class_scoped_states(irep)
    state = states && states[idx]
    state && return_class_of_mask(exact_flow_strip_nil(irep, idx, r, state[r]))
  end

  # The raw class set of a register at an instruction (NIL included), nil when unproven.
  def exact_flow_mask(irep, idx, reg)
    return nil unless @rc_states && irep && idx && reg && @closed_world&.exact_instances_singleton_free?

    r = reg.to_i
    return nil if r >= irep.nregs.to_i || fixnum_proof_ctx(irep)[:upvars].include?(reg)

    # DECLARED_LOOP_ELEMENT: the same override as exact_flow_class, as the class's flow bits.
    loop_bits = declared_loop_element_bits(irep, idx, reg)
    return loop_bits if loop_bits

    states = return_class_scoped_states(irep)
    state = states && states[idx]
    state && state[r]
  end

  # Inside a NILABLE_RECEIVER non-nil arm the one receiver register the arm tested is not nil.
  def exact_flow_strip_nil(irep, idx, reg, mask)
    # `key == [irep.label, idx, reg]` without building the Array on every query.
    key = @nonnil_receiver
    key && key.size == 3 && key[0] == irep.label && key[1] == idx && key[2] == reg ? mask & ~NumericFlow::NIL : mask
  end

  def with_nonnil_receiver(key)
    previous = @nonnil_receiver
    @nonnil_receiver = key
    yield
  ensure
    @nonnil_receiver = previous
  end

  # 'Array' | 'Hash' | 'String' | 'Range', or nil.
  def exact_flow_core_class(irep, idx, reg)
    klass = exact_flow_class(irep, idx, reg)
    klass if RETURN_CORE_CLASS.value?(klass)
  end

  # A closed-world class (never a core class) for the `.new`-style direct call of compile_send.
  def exact_flow_user_class(irep, idx, reg)
    klass = exact_flow_class(irep, idx, reg)
    klass unless RETURN_CORE_CLASS.value?(klass)
  end

  # RUBY_EXACT_PAST_NATIVE_ARMS: the flow proves the receiver exactly one class the program defines and no RGSS native
  # wrapper serves. BC2CPP_RUBY_EXACT_PAST_NATIVE=0 keeps the native arms first.
  def ruby_exact_receiver?(irep, idx, reg)
    return false if ENV['BC2CPP_RUBY_EXACT_PAST_NATIVE'] == '0'

    klass = exact_flow_user_class(irep, idx, reg)
    @ruby_exact_owners ||= @registry.each_value.flat_map { |defs| defs.map(&:owner) }.to_set
    !klass.nil? && !CodeGen::NATIVE_WRAPPER_CLASS_ACCESSORS.key?(klass) && @ruby_exact_owners.include?(klass)
  end

  # Names with an exact class: for the diagnostic and the coverage report.
  def return_class_report
    (@rc_return || {}).filter_map do |name, mask|
      klass = return_class_of_mask(mask)
      "  RETCLASS #{name} (#{klass})" if klass
    end.sort
  end
end

require_relative 'ir_context_results'
