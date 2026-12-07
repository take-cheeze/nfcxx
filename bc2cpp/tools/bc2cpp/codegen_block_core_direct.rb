# frozen_string_literal: true

require 'set'
require_relative 'probe_stats'
require_relative 'block_self'
require_relative 'core_defs'
require_relative 'foreign_definers'
require_relative 'native_expression_devirt'

# BLOCK_CORE_DIRECT: exact-builtin-class arms that call the compiled body of a
# block-taking core method (Array#each, Hash#select, Integer#times, Enumerable#collect, ...)
# directly, in front of the dynamic send of a literal-block site. The block is the RProc the
# site already built; every receiver an arm does not name dispatches exactly as before.
#
# These bodies are not direct-call targets for the compiler at large: the guard that
# hands a Fiber's frames to the bytecode lives in the registered entry, which a direct `_impl`
# call skips. Each arm therefore repeats the entry's condition, `M->c == M->root_c`; the
# `each_is_builtin` test of an Enumerable entry is a fact of the exact classes named here.
#
# Prepended to CodeGen like NativeCoreDirectFallback, so it wraps
# native_direct_dynamic_line (a site with no guard chain) and guarded_fallback_line (a chain's
# else) without editing them.
module BlockCoreDirectFallback
  # guard: the exact-class test (an instance whose class is a subclass or has a singleton
  # class fails it); chain: the lookup order of that class among the owners with block
  # methods in mruby's own Ruby.
  RECEIVERS = {
    'Array' => { guard: 'mrb_array_p(%<r>s) && mrb_obj_ptr(%<r>s)->c == M->array_class', chain: %w[Array Enumerable] },
    'Hash' => { guard: 'mrb_hash_p(%<r>s) && mrb_obj_ptr(%<r>s)->c == M->hash_class', chain: %w[Hash Enumerable] },
    'Range' => { guard: 'mrb_range_p(%<r>s) && mrb_obj_ptr(%<r>s)->c == M->range_class', chain: %w[Range Enumerable] },
    'Integer' => { guard: 'mrb_integer_p(%<r>s)', chain: %w[Integer Numeric Comparable] }
  }.freeze
  # BLOCK_ITERATOR_DIRECT: the receivers a literal-block send gets arms for. String is a block
  # receiver only (each_char, each_line, each_byte, ...): RECEIVERS also feeds the block-less exact-receiver and
  # result proofs, which are left unchanged.
  BLOCK_RECEIVERS = RECEIVERS.merge(
    'String' => { guard: 'mrb_string_p(%<r>s) && mrb_obj_ptr(%<r>s)->c == M->string_class', chain: %w[String Comparable] }
  ).freeze

  def native_direct_dynamic_line(d, recv, name, argv)
    block_core_direct_wrap(d, recv, name, argv, super)
  end

  def guarded_fallback_line(d, recv, name, argv, listed, site)
    block_core_direct_wrap(d, recv, name, argv, super)
  end

  # A literal-block site in a closed world: engine code, or a core body of the same program (the
  # core compile hides the world from its own static-binding proofs but the outside-definer and
  # installer facts below are about the whole program).
  def block_core_world
    @closed_world || @core_program_world
  end

  def block_core_direct_wrap(d, recv, name, argv, tail)
    return tail unless block_core_direct_enabled? && @call_block_expr && block_core_world && @native_name_sources
    return tail if tail.include?('bc2cpp_nomethod')

    arms = block_core_arms(name, argv.size)
    if arms.empty?
      kernel = block_core_kernel_line(d, recv, name, argv, tail)
      return kernel if kernel

      return tail
    end

    # EXACT_CORE_RECEIVER: a proven exact class leaves one arm and no class test. The
    # else stays: a Fiber's frames need a real callinfo to reach the bytecode.
    site = exact_core_site_for(recv, name)
    exact = site ? arms.select { |arm| arm[:class] == site[:klass] } : []
    # Read the original block registers when the enclosing send has no site proof.
    literal_class = exact.empty? && block_core_literal_class
    literal = literal_class && arms.any? { |arm| arm[:class] == literal_class }
    exact = arms.select { |arm| arm[:class] == literal_class } if literal
    exact_class = !exact.empty?
    arms = exact if exact_class
    sole_call = sole_why = nil
    branches = arms.map do |arm|
      args, = direct_call_args(arm[:target], argv, arm[:impl])
      args = stack_block_args(args, arm[:target])
      # YIELD_REACH: with a yield-free block and a body that cannot suspend a Fiber on its
      # own, no yield can cross the callee's frame, so the root-context test is not needed.
      # ROOT_CONTEXT_ONLY: no Fiber, so the test always holds.
      yield_free = block_core_arm_unguarded?(arm)
      unguarded = yield_free || root_context_only?
      tests = []
      tests << 'M->c == M->root_c' unless unguarded
      tests << format(arm[:guard], r: recv) unless exact_class
      call = block_core_collect_call(arm, d, recv, args) || "r#{d} = #{arm[:impl]}(M, #{([recv] + args).join(', ')});"
      if tests.empty? && exact_class && arms.size == 1 && block_arm_reach?
        sole_call = call
        sole_why = yield_free ? 'yield-free block' : 'root context only'
      end
      "if (#{tests.empty? ? 'true' : tests.join(' && ')}) {\n" \
        "    #{call}\n" \
        '  } else '
    end.join
    # BLOCK_ARM_REACH: a proven class and a block that cannot reach a yield leave nothing
    # for the dynamic else to answer.
    if sole_call
      return "// BLOCK_CORE_DIRECT :#{name} -- #{literal ? 'literal' : 'proven'} #{arms.first[:class]} receiver, #{sole_why}: " \
             "calls the compiled core body, no dynamic send\n  #{sole_call}\n"
    end

    proof = if literal then 'literal'
            elsif exact_class then 'proven'
            else 'exact'
            end
    "// BLOCK_CORE_DIRECT :#{name} -- #{proof} #{arms.map { |arm| arm[:class] }.join('/')} receiver at the root " \
      "context calls the compiled core body with the block\n" \
      "  #{branches}{\n" \
      "    #{tail.chomp}\n" \
      "  }\n"
  end

  # BLOCK_ITERATOR_DIRECT: is the receiver of the literal-block send being compiled a core literal on
  # every reaching path? The registers are the send's own irep's (the parent irep of a block nested in an inlined
  # loop body, read unshifted).
  def block_core_literal_class
    region = @call_block_region
    irep = region && region[:parent_irep]
    return false unless irep && region[:dest_reg] && !region[:self_implicit]

    idx = irep.index_of_addr(region[:sendb_addr])
    return false unless idx&.positive?

    klass = exact_literal(irep, idx, region[:dest_reg])&.klass&.to_s
    return 'Integer' if klass == 'Integer'

    # Heap literals can acquire singleton methods; the whole-program gate excludes that.
    klass if block_core_world.exact_instances_singleton_free?
  end

  # BLOCK_ITERATOR_DIRECT: an implicit-self literal-block send (`loop { }`) whose only definition in the
  # program is mruby's own Kernel body calls that compiled body. The proof is the whole world's, not the receiver's:
  # no Ruby, native or outside definition of the name anywhere and no installer (so no class answers it before
  # Kernel), and no BasicObject subclass (so every self includes Kernel). A yield-free block over a relaxable body
  # leaves no else; otherwise the root-context test keeps the dynamic send for a Fiber's frames.
  def block_core_kernel_line(d, recv, name, argv, tail)
    return nil unless recv == 'self' && @call_block_region&.dig(:self_implicit) && !@self_class_unknown

    arm = block_core_kernel_arm(name, argv.size)
    return nil unless arm

    args, = direct_call_args(arm[:target], argv, arm[:impl])
    args = stack_block_args(args, arm[:target])
    call = "r#{d} = #{arm[:impl]}(M, #{([recv] + args).join(', ')});"
    note = "// BLOCK_CORE_DIRECT :#{name} -- implicit-self Kernel##{name} is the program's only definition"
    yield_free = block_core_arm_unguarded?(arm)
    if (yield_free || root_context_only?) && block_arm_reach?
      return "#{note}, #{yield_free ? 'yield-free block' : 'root context only'}: calls the compiled core body, " \
             "no dynamic send\n  #{call}\n"
    end

    "#{note}: at the root context calls the compiled core body with the block\n" \
      "  if (M->c == M->root_c) {\n    #{call}\n  } else {\n    #{tail.chomp}\n  }\n"
  end

  def block_core_kernel_arm(name, arity)
    @block_core_kernel_arms ||= {}
    @block_core_kernel_arms.fetch([name, arity]) do
      target = block_core_kernel_target(name, arity)
      @block_core_kernel_arms[[name, arity]] =
        target && { class: 'Kernel', target: target, impl: "#{cpp_name(target.owner, target.name)}_impl" }
    end
  end

  def block_core_kernel_target(name, arity)
    definition = block_core_kernel_definition(name, arity)
    definition && block_core_callable(definition, arity, 'Kernel', name)
  end

  # mruby's compiled Kernel body of +name+ when it is the program's only definition (block_core_kernel_line's proof),
  # else nil. KERNEL_LOOP_INLINE reads it too.
  def block_core_kernel_definition(name, arity)
    why = ->(reason) { block_core_refuse('Kernel', name, arity, reason) }
    return why.call('a dynamic installer names it') if symbol_installed_names.nil? || symbol_installed_names.include?(name)
    return why.call('a program definition of the name') unless (@registry[name] || []).all?(&:core)

    registrations, opaque = block_core_registrations
    return why.call('a native registration of the name') if registrations.key?(name) || opaque.key?(name)
    return why.call('Kernel is not plain (prepend, mixin or outside definer)') unless block_core_owner_plain?('Kernel', name)

    defs = block_core_index[['Kernel', name]]
    return why.call('no compiled core definition on Kernel') unless defs&.one?
    if block_core_index.any? { |(owner, other), list| other == name && owner != 'Kernel' && !list.empty? }
      return why.call('a core definition on another owner')
    end
    unless block_core_world.kernel_ruby_dispatch_safe?(name, @ireps.fetch(defs.first.irep).file)
      return why.call('an outside definer, or a BasicObject subclass')
    end

    defs.first
  end

  # Is the site's literal block proved yield-free and the arm's body relaxable? Recorded for the
  # build-time table (once per site).
  def block_core_arm_unguarded?(arm)
    region = @call_block_region
    block_free = !!(region && region[:direct_entry] && region[:yield_free])
    unguarded = block_free && core_body_relaxable?(arm[:target].irep)
    # An `&expr` site (EXPLICIT_BLOCK_ARG_DIRECT) has no BLOCK instruction: its SENDB names it.
    key = [region && region[:parent_irep]&.label, region && (region[:block_addr] || region[:sendb_addr])]
    site = (@yf_arm_sites ||= {})[key] ||= { block_free: false, arms: Set.new, unguarded: Set.new }
    site[:block_free] = block_free
    site[:arms] << arm[:class]
    site[:unguarded] << arm[:class] if unguarded
    unguarded
  end

  # A class that gets no arm for a name. The reason is not recorded: nothing reads the record.
  def block_core_refuse(_klass, _name, _arity, _reason)
    nil
  end

  # STACK_BLOCK: an arm whose compiled callee only calls its block (BlockSelf.plain_yielder_why) takes the
  # frame-local RProc. Such a callee can only hand the Proc to bc2cpp_yield_argv, or to a `&blk` send that
  # passes bc2cpp_env_block of it (explicit_block_forward?), so the VM never sees it and nothing keeps it past the call.
  def stack_block_args(args, target)
    return args unless @call_block_stack_expr && stack_block_callee?(target.irep)

    args.map { |arg| arg == @call_block_expr ? @call_block_stack_expr : arg }
  end

  def stack_block_callee?(label)
    (@stack_block_callees ||= {}).fetch(label) do
      irep = @ireps[label]
      forwards = stack_blocks? ? method(:explicit_block_forward?) : nil
      @stack_block_callees[label] = BlockSelf.plain_yielder_why(irep, @ireps, forwards: forwards).nil? && !keeps_captured_block?(irep)
    end
  end

  # A nested block that may outlive the call (its registers are boxed into a heap cells Array, or copied for a Fiber
  # body) holds the callee's block among them, and BlockSelf only proves how the callee uses it. Such a callee gets a
  # heap block: `def mk(&b); Enumerator.new { |y| y << b.call }; end` would keep a dead frame-local one.
  def keeps_captured_block?(irep, upvars = [], blk_available = true, levels = [])
    recognize_block_fallback_regions(irep, available_upvars: upvars, blk_available: blk_available, cell_levels: levels).any? do |region|
      region[:boxed] || region[:by_value] ||
        keeps_captured_block?(region[:block_irep], region[:upvars], region[:needs_blk], region_cell_levels(region))
    end
  end

  # BC2CPP_BLOCK_CORE_DIRECT=0 turns the arms off, to measure them against the plain send.
  def block_core_direct_enabled?
    ENV['BC2CPP_BLOCK_CORE_DIRECT'] != '0'
  end

  # [{class:, guard:, target:, impl:}] for `name` called with `arity` arguments and a block.
  def block_core_arms(name, arity)
    @block_core_arms ||= {}
    @block_core_arms.fetch([name, arity]) do
      @block_core_arms[[name, arity]] =
        block_core_receivers(name).filter_map do |klass, spec|
          target = block_core_target(klass, spec[:chain], name, arity)
          next unless target

          { class: klass, guard: spec[:guard], target: target, impl: "#{cpp_name(target.owner, target.name)}_impl" }
        end
    end
  end

  # The receivers a literal-block send of +name+ gets arms for: the classes that own a core definition of the name, and
  # the core collections with their exact-class guards. No fixed list: a class with a core body gets an arm, and its
  # guard is a kind_of test on that class (a subclass instance passes it, so a program definition of the name anywhere
  # withdraws the kind_of arms). A failed guard takes the send's by-name else arm.
  def block_core_receivers(name)
    owners = block_core_index.keys.select { |_owner, method| method == name }.map(&:first).uniq
    # The exact-class collections keep their own arms first (they must not be shadowed by a kind_of arm, e.g. one for
    # Enumerable, which an Array also passes); the other owners follow.
    fixed = BLOCK_RECEIVERS.keys
    # A kind_of arm (Enumerable, Enumerator, ...) answers every subclass instance and every includer of the module, so a
    # program definition of the name on any owner (an Array subclass, a module it includes, a class including Enumerable)
    # would be skipped by it. The exact-class arms above test the class itself and are not affected.
    generic = (owners - fixed).sort
    generic = [] if (@registry[name] || []).any? { |definition| !definition.core && definition.owner != '<native>' }
    (fixed + generic).to_h do |klass|
      spec = BLOCK_RECEIVERS[klass] || {
        guard: "mrb_obj_is_kind_of(M, %<r>s, #{owner_class_ptr_expr(klass)})",
        chain: block_core_chain(klass)
      }
      [klass, spec]
    end
  end

  # [klass, superclass, ...] up the closed world's hierarchy, or the core's, ending where it stops.
  def block_core_chain(klass)
    chain = [klass]
    current = klass
    while current.is_a?(String) && chain.size < 16
      current = @closed_world&.class_parent(current) || core_superclass(current)
      break unless current.is_a?(String) && !chain.include?(current)

      chain << current
    end
    chain
  end

  # The compiled core definition that `klass` answers `name` with, or nil when anything else
  # could: a native or engine definition on the way, a prepend or unattributed mixin, an
  # outside definer, a dynamic installer.
  def block_core_target(klass, chain, name, arity, blockless: false)
    return block_core_refuse(klass, name, arity, 'a dynamic installer names it') if symbol_installed_names.nil? || symbol_installed_names.include?(name)
    # A program definition on the chain may replace the core one, so it refuses. A core definition is the target the walk
    # below finds in block_core_index (its own registry entry, which the index also lists), for the collection receivers
    # whose iterators the registry keeps (Array#each, Hash#each, Range#each). Kernel and String keep the refusal: their
    # world proofs (a BasicObject subclass, a dynamic installer) withdraw the arm through it.
    if (@registry[name] || []).any? { |definition| chain.include?(definition.owner) && !definition.core }
      return block_core_refuse(klass, name, arity, 'a project definition on the chain')
    end

    chain.each do |owner|
      return block_core_refuse(klass, name, arity, "#{owner} is not plain (native, prepend, mixin or outside definer)") unless block_core_owner_plain?(owner, name)

      defs = block_core_index[[owner, name]]
      return block_core_callable(defs.first, arity, klass, name, blockless: blockless) if defs&.one?
      return block_core_refuse(klass, name, arity, "#{defs.size} compiled definitions on #{owner}") if defs
    end
    block_core_refuse(klass, name, arity, 'no compiled core definition on the chain')
  end

  # Nothing on `owner` could take `name` from the compiled core definition (or hide it from
  # the chain walk): no native registration, no prepend, no outside Ruby definer.
  def block_core_owner_plain?(owner, name)
    return false if Array(@prepended_modules[owner]).any? || @unknown_mixins.include?(owner)
    return false if block_core_native_registered?(owner, name)

    block_core_world.core_ruby_arm_safe?(name, owner)
  end

  def block_core_native_registered?(owner, name)
    registrations, opaque = block_core_registrations
    return true if opaque.fetch(name, []).any? { |o| o.nil? || o == owner }

    registrations.fetch(name, []).any? { |registration| registration[:owner] && registration[:owner][:class_name] == owner }
  end

  def block_core_registrations
    @block_core_registrations ||= NativeExpressionDevirt.class_registrations(@native_name_sources.values.flatten.uniq)
  end

  # [owner, name] => the compiled core definitions of that name, aliases included.
  def block_core_index
    @block_core_index ||= begin
      index = Hash.new { |hash, key| hash[key] = [] }
      # The hidden core definitions, and the core definitions the registry keeps (an Array or Range body that is a
      # registry entry, not a native name): both are compiled core bodies a block call can reach.
      core_defs = (self.class.core_hidden_defs || []) + @registry.each_value.flat_map { |defs| defs.select(&:core) }
      core_defs.each do |definition|
        next unless definition.irep

        index[[definition.owner, definition.name]] << definition
        (self.class.core_aliases&.dig([definition.owner, definition.name]) || []).each do |alias_name|
          index[[definition.owner, alias_name]] << definition
        end
      end
      index.default_proc = nil
      index
    end
  end

  # `definition` when a call with `arity` arguments and a block can be a plain `_impl` call:
  # the callee takes the block, the arity is one its signature models, its body reads nothing
  # of the caller's frame, it compiles clean and its owner is emitted by this link.
  def block_core_callable(definition, arity, klass = nil, name = nil, blockless: false)
    irep = @ireps.fetch(definition.irep)
    why = ->(reason) { block_core_refuse(klass, name, arity, "#{definition.owner}##{definition.name}: #{reason}") }
    return why.call('does not take a block') unless blockless || takes_block_param?(irep)
    return why.call('signature or frame use not modelled by direct calls') unless pure_mandatory_or_optional_arity?(irep)

    mand = mandatory_arity(irep)
    unless arity >= mand && arity <= mand + optional_arity(irep)
      return why.call("arity #{arity} outside #{mand}..#{mand + optional_arity(irep)}")
    end
    unless !@only_owners || @only_owners.include?(definition.owner) || @other_owners&.include?(definition.owner)
      return why.call('owner not emitted by this link')
    end
    return why.call('does not compile clean') unless block_core_clean?(definition.irep)

    definition
  end

  # compiles_clean? for a body whose entry carries the root-context guard: the guard is why that
  # predicate says no, and the arms above supply it.
  def block_core_clean?(label)
    if @clean_cache.key?(label)
      ProbeStats.count(:clean_hit)
      return @clean_cache[label]
    end
    return false if @probing.include?(label)

    probe_clean(label) do
      # Only #error is read, as in compiles_clean?: the probe skips the register-flow cleanup the same way.
      @clean_probe = ENV['BC2CPP_PROBE_REGISTER_FLOW'] != '0' && !entry_specialize_enabled?
      ProbeStats.count(:probe_compile)
      ProbeStats.note_probe_label(label)
      compile_method(label)
    end
  end
end

CodeGen.prepend(BlockCoreDirectFallback)
