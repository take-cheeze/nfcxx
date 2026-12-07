# frozen_string_literal: true

require 'set'
require_relative 'core_defs'
require_relative 'core_hierarchy_sigs'
require_relative 'outside_ruby_owners'

# CLOSED_WORLD_CONSTANT_OBJECT: a send whose receiver is a stable
# class/module constant resolves to the singleton method mruby's lookup finds
# for that class object, instead of dispatching by name.
class CodeGen
  # The code for `Const.name(*argv)`, or nil when only dispatch is safe. The
  # receiver is exactly the constant's class object (constant_object_owner
  # proved its identity), so its singleton lookup is the class's own singleton,
  # then its superclasses' singletons (ClosedWorld#class_parent).
  def constant_object_send_code(name, n, d, recv, argv, constant_owner)
    return nil if devirt_blocked_name?(name) || constant_object_name_rebound?(name)

    candidate = constant_object_singleton_def(name, constant_owner)
    # A core candidate with a literal block takes the root-context form too: the direct call below carries no block.
    return constant_object_core_block_code(name, n, d, recv, argv, constant_owner) if candidate.nil? || (@call_block_expr && candidate.core)
    return nil unless candidate&.visibility == :public

    singleton_owner = candidate.owner
    return constant_object_accessor_code(candidate, n, d, recv, argv) if candidate.irep.nil? && candidate.kind == :ivar_accessor

    copied = candidate.kind == :module_function
    label = candidate.irep || (candidate.copy_irep if copied)
    return nil unless label

    irep = @ireps.fetch(label)
    target = copied ? @registry[name]&.find { |md| md.owner == candidate.copy_owner && md.irep == candidate.copy_irep } : candidate
    return nil unless target

    argc_error = static_argc_error_code(candidate, irep, n, d)
    return argc_error if argc_error

    return nil unless pure_mandatory_or_optional_arity?(irep) && n.between?(mandatory_arity(irep), mandatory_arity(irep) + optional_arity(irep))
    return nil unless constant_object_candidate_clean?(label)
    return nil if copied && !module_function_copy_self_safe?(irep, candidate.copy_owner)
    return nil unless !@only_owners || @only_owners.include?(singleton_owner) || @other_owners&.include?(singleton_owner)

    impl = cpp_name(target.owner, target.name) + '_impl'
    call_argv, native_note = direct_call_args(target, argv, impl)
    via = copied ? "module_function copy of #{target.owner}##{target.name}" : "#{candidate.owner}##{candidate.name}"
    inherited = singleton_owner == "#{constant_owner}.singleton" ? '' : ", inherited from #{singleton_owner.delete_suffix('.singleton')}"
    note = "  // CLOSED_WORLD_CONSTANT_OBJECT :#{name} -> #{via} " \
           "(stable class/module constant, unique public singleton definition#{inherited}), direct C++ call " \
           "without by-name send#{native_note}.\n"
    "#{note}  r#{d} = #{impl}(M, #{([recv] + call_argv).join(', ')});\n"
  end

  # CONSTANT_OBJECT_CORE_BLOCK: a literal-block send whose stable class constant receiver reaches a compiled core
  # class method (`File.open(path) { |f| ... }` is IO.open, mruby-io's io.rb) calls that body. A core body needs the
  # root context (its yields cross no Fiber), so the by-name send stays the else, as BLOCK_CORE_DIRECT's arms do.
  def constant_object_core_block_code(name, n, d, recv, argv, constant_owner)
    return nil unless @call_block_expr && block_core_direct_enabled? && block_core_world && @native_name_sources

    target = constant_object_core_def(name, constant_owner)
    return nil unless target && block_core_callable(target, n, "#{constant_owner}.singleton", name)

    impl = "#{cpp_name(target.owner, target.name)}_impl"
    call_argv, = direct_call_args(target, argv, impl)
    note = "  // CONSTANT_OBJECT_CORE_BLOCK :#{name} -> #{target.owner}##{target.name} (stable class constant, compiled core " \
           'class method)'
    call = "r#{d} = #{impl}(M, #{([recv] + call_argv).join(', ')});"
    return "#{note}, root context only (ROOT_CONTEXT_ONLY)\n  #{call}\n" if root_context_only?

    "#{note} at the root context with the block\n" \
      "  if (M->c == M->root_c) {\n" \
      "    #{call}\n" \
      "  } else {\n" \
      "  #{dynamic_dispatch_line(d, recv, name, argv)}" \
      "  }\n"
  end

  # The compiled core class method `constant_owner`'s singleton lookup reaches for `name`, or nil. Nothing on the way
  # may answer first or replace it: a program definition, a mixin on a singleton, a definition in Ruby outside mruby's
  # core (OutsideRubyOwners names `def self.x` owners), or a native registration on any singleton of the chain
  # (NATIVE_OWNER_MAP, which tells a class method from an instance method).
  def constant_object_core_def(name, constant_owner)
    return nil if native_owner_map.nil? || @closed_world.nil?

    outside = OutsideRubyOwners.scan(Array(@closed_world.ruby_paths).reject { |path| CoreDefs.core_source?(path) })
    return nil if outside.unknown.include?(name) || outside.unknown.include?(:all)

    outside_owners = outside.names.fetch(name, Set.new) | outside.wild
    klass = constant_owner
    chain = []
    seen = Set.new
    while klass.is_a?(String) && seen.add?(klass)
      singleton = "#{klass}.singleton"
      return nil if @unknown_mixins.include?(singleton) || !Array(@included_modules[singleton]).empty? ||
                    !Array(@prepended_modules[singleton]).empty?
      defs = block_core_index[[singleton, name]]
      # A registration on this singleton refuses the walk unless it is the one core definition the walk would call:
      # a core body the registry keeps (IO.open in mruby-io's io.rb, not a native name) is that target, not a program's
      # replacement. Anything else registered here, or a second core body, refuses.
      registered = @registry.fetch(name, []).select { |md| md.owner == singleton }
      if registered.any?
        return nil unless registered.one? && registered.first.core && registered.first.irep
        return nil if defs && !(defs.one? && defs.first.irep == registered.first.irep)

        defs = registered
      end
      return nil if outside_owners.include?(singleton)

      chain << singleton
      if defs
        return nil unless defs.one?

        verdict = NativeOwnerMap.verdict(native_owner_map, name, chain, core_dynamic_trusted: native_owner_map_mode == :trusted)
        return verdict == [:proven] ? defs.first : nil
      end
      klass = @closed_world.class_parent(klass) || core_superclass(klass)
    end
    nil
  end

  # A core class's superclass (declarations.rbs#core_hierarchy), which the closed world does not declare.
  def core_superclass(klass)
    CoreHierarchySigs.declared_class?(klass) ? CoreHierarchySigs.hierarchy[0][klass] : nil
  end

  # The CLOSED_WORLD_CONSTANT_OBJECT or NATIVE_SINGLETON_CALL form of a send whose receiver is a stable
  # class/module constant, or nil: an explicit receiver register that reads the constant, or the implicit self of a
  # module's own `def self.x` (ClosedWorld#module_object_self?: nothing but the module runs those bodies).
  def constant_receiver_send_code(name, n, d, recv, argv, irep, site_idx, reg, owner_def, self_implicit: false)
    return nil unless @closed_world && irep && site_idx

    op = BytecodeIR.for(irep).source_at(site_idx).op
    return nil unless %i[SEND0 SEND SSEND0 SSEND].include?(op)

    if self_implicit
      base = owner_def&.owner&.end_with?('.singleton') && owner_def.owner.delete_suffix('.singleton')
      return nil unless base && @closed_world.module_object_self?(base)

      constant_owner = base
    else
      constant_owner = constant_object_owner(irep, site_idx, reg, owner_def&.owner)
    end
    code = constant_owner && constant_object_send_code(name, n, d, recv, argv, constant_owner)
    return code if code
    # A bare send is SSEND: the helper's lookup takes only a public method, and anything else goes through the
    # slot's own checked dispatch, so the self-call check level is kept.
    return nil unless self_implicit || %i[SEND0 SEND].include?(op)

    native_singleton_call_code(name, n, d, recv, argv, irep, site_idx, reg, owner_def&.owner, constant_owner)
  end

  # An `alias`/`undef` (including one inside `class << Const`) can give the name a
  # body the registry does not list, and a world with a dynamic installer or mixin
  # (a refused ClosedWorld) can prepend to a singleton at run time.
  def constant_object_name_rebound?(name)
    @closed_world.global_refusal || symbol_installed_names.nil? || symbol_installed_names.include?(name)
  end

  # The one singleton definition of `name` mruby's lookup reaches from
  # `constant_owner`'s class object, or nil. Every singleton class on the way
  # must be free of mixins (an included or prepended module could answer
  # first), and the superclass chain must be fully resolved up to the definer.
  def constant_object_singleton_def(name, constant_owner)
    klass = constant_owner
    seen = Set.new
    while klass.is_a?(String) && seen.add?(klass)
      singleton = "#{klass}.singleton"
      return nil if @unknown_mixins.include?(singleton) || !Array(@included_modules[singleton]).empty? ||
                    !Array(@prepended_modules[singleton]).empty?

      defs = @registry.fetch(name, []).select { |md| md.owner == singleton }
      return (defs.one? ? defs.first : nil) unless defs.empty?
      # Past the constant's own singleton, native code or a runtime install could
      # have put the name on a subclass's singleton ahead of the definer.
      return nil unless @closed_world.inherited_lookup_safe?(name, constant_owner)

      klass = @closed_world.class_parent(klass)
    end
    nil
  end

  # `attr_accessor` inside `class << self`: a bare ivar access on the class
  # object, which never embeds its ivars.
  def constant_object_accessor_code(candidate, n, d, recv, argv)
    return nil unless n == (candidate.name.end_with?('=') ? 1 : 0)

    code = ivar_accessor_call_code(candidate.owner, recv, candidate.name, d, argv)
    return nil unless code

    "  // CLOSED_WORLD_CONSTANT_OBJECT :#{candidate.name} -> #{candidate.owner}##{candidate.name} " \
      "(stable class/module constant, singleton attr accessor), direct ivar access without by-name send.\n" \
      "  #{code}\n"
  end

  # STATIC_ARGC_ERROR: `candidate` is the definition a send provably reaches (a
  # constant object's singleton, or self's own method). OP_ENTER (3rd/mruby/src/vm.c) raises ArgumentError when a plain positional
  # call is outside [mandatory, mandatory + optional]; only a callee with no
  # rest, post, keyword or block parameter has that exact rule. Its message
  # names the mandatory count alone, which is what mrb_argnum_error(min, min)
  # formats. nil otherwise.
  def static_argc_error_code(candidate, irep, n, d)
    return nil unless pure_mandatory_or_optional_arity?(irep)

    min = mandatory_arity(irep)
    max = min + optional_arity(irep)
    return nil if n.between?(min, max)

    "  // STATIC_ARGC_ERROR :#{candidate.name} -> #{candidate.owner}##{candidate.name} " \
      "takes #{min == max ? min : "#{min}..#{max}"} argument(s), called with #{n}: the ArgumentError its " \
      "ENTER raises, no dispatch.\n" \
      "  mrb_argnum_error(M, #{n}, #{min}, #{min});\n" \
      "  r#{d} = mrb_nil_value();\n"
  end
  # NATIVE_SINGLETON_DIRECT: a zero-argument send `Const.m` on a constant whose bare name has one binding
  # (UniqueClassNames), where no program defines m on Const's singleton and sig/bc2cpp/core.rbs declares m there with
  # a C function (NativeSingletons.c_function). The constant is still read first, so a missing constant raises
  # NameError as before. Returns the C function's name, or nil.
  def native_singleton_direct_fn(name, n, self_implicit, irep, idx, reg)
    return nil unless n.zero? && !self_implicit && irep && idx
    return nil unless %i[SEND0 SSEND0].include?(BytecodeIR.for(irep).source_at(idx).op)

    class_name = straight_line_constant_name(irep, idx, reg)
    return nil unless class_name && UniqueClassNames.table&.value?(class_name)
    return nil if (@registry[name] || []).any? { |definition| definition.owner == "#{class_name}.singleton" }
    # FIBER_FREE_PLAIN: Fiber's functions are the fiber runtime's, which is not emitted.
    return nil if class_name == 'Fiber' && fiber_free_plain?

    NativeSingletons.c_function(class_name, name)
  end
end
