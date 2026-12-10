# frozen_string_literal: true

require_relative 'world_root'
require_relative 'main_roots'
require_relative 'static_dispatch_registrations'
require_relative 'core_native_candidates'
require_relative 'world_dump'

module MainReachability
  # These expose bodies or dispatch from names not bounded by this name closure.
  REFLECTION = (MainRoots::REFLECTION | Set['const_get']).freeze
  # would_prune: with a world dump's trace not trusted (WorldDump.trust_trace?), the bodies trusting it would prune.
  Result = Struct.new(:labels, :dead_keys, :names, :refusals, :notes, :reasons, :would_prune, keyword_init: true)

  module_function

  # boot_world: a world dump (WorldDump) gives the roots, so a reflective site no method body holds (the top level and the
  # class bodies, which the boot ran) is a note rather than a refusal. As the dump's World (MainRoots.world; true stands for
  # one without a trace), its trace of the reflective sites in method bodies (WorldDump.sites) bounds a traced site by the
  # names it was called with, under trust_trace (default: BC2CPP_WORLD_TRUST_TRACE=1, WorldDump.trust_trace?) alone; without
  # it the site still refuses, and Result#would_prune says what trusting the trace would prune.
  # bytecode_kept (default: BC2CPP_BYTECODE_KEPT=1, bytecode_kept?): the build keeps every method's bytecode, so a body the
  # pass leaves out still runs, interpreted. A reflective site there is a note, not a refusal: what it calls stays callable
  # either way. A site the world dump traced adds the names it was called with as roots, any trace and without the opt-in
  # (a name the trace missed costs speed, not correctness), so the bodies it called are compiled.
  def analyze(ireps, definitions, roots, native_paths: [], prunable_keys: Set.new, aliases: {}, seed_named: true, trace: false,
              boot_world: false, trust_trace: nil, bytecode_kept: bytecode_kept?)
    traced = boot_world.respond_to?(:sites) ? WorldDump.sites(boot_world, ireps, definitions) : {}
    trust = trust_trace.nil? ? WorldDump.trust_trace? : trust_trace
    untrusted = 0
    methods = definitions.values.flatten.filter_map do |definition|
      label = definition.irep || definition.copy_irep
      next unless label

      definition.dup.tap { |copy| copy.irep = label }
    end
    body_names = Hash.new { |h, k| h[k] = Set.new }
    methods.each do |d|
      body_names[d.irep] << d.name.to_s
      body_names[d.irep].merge(aliases.fetch([d.owner, d.name.to_s], []))
    end
    parent = {}
    ireps.each_value { |irep| irep.reps.each { |child| parent[child] = irep.label } }
    groups = Hash.new { |h, k| h[k] = [] }
    ireps.each_value do |irep|
      owner = irep.label
      owner = parent[owner] while owner && !body_names.key?(owner)
      groups[owner] << irep
    end
    names = Set.new
    reasons = Hash.new { |h, k| h[k] = [] }
    cite = lambda do |values, kind, source|
      values.each do |name|
        names << name
        next unless trace

        reason = { kind: kind, source: source }
        reasons[name] << reason unless reasons[name].include?(reason)
      end
    end
    cite.call(roots.names, 'host', 'selected host AST')
    cite.call(StaticDispatchRegistrations::ALWAYS_DYNAMIC, 'protocol', 'implicit VM and reflection protocol')
    native_impls = roots.functions | roots.names
    # Existing named-call roots survive independently of the selected host. Only the
    # checked table-omission proof authorizes a body's removal by this pass.
    if seed_named
      methods.each do |d|
        cite.call([d.name.to_s], 'registered', "#{d.owner}##{d.name}") unless prunable_keys.include?("#{d.owner}##{d.name}")
      end
    end
    definitions.values.flatten.each { |d| cite.call([d.name.to_s], 'copy', "#{d.owner}##{d.name}") if d.copy_irep }
    native_refusals = []
    fragments = Set.new
    inventory = if ENV['BC2CPP_NATIVE_INVENTORY']
                  require_relative 'native_inventory'
                  NativeInventory.read(ENV['BC2CPP_NATIVE_INVENTORY'])
                end
    selected = inventory && inventory.fetch('units').to_h { |unit| [unit.fetch('source'), unit] }
    macros = inventory ? [] : StaticDispatchRegistrations.naming_macros(native_paths)
    native_paths.each do |path|
      unit = selected && selected[File.realpath(path)]
      next if selected && !unit

      if unit
        text = NativeInventory.clean(File.binread(unit.fetch('preprocessed')))
        native_impls.merge(unit.fetch('implementations'))
        cite.call(unit.fetch('names'), 'native_preprocessed', unit.fetch('source'))
        native_refusals.concat(unresolved_native_lookups(path, text)) unless roots.native_paths&.include?(File.realpath(path))
        next
      end
      text = File.binread(path).gsub(CoreNativeCandidates::ENTRY_NAME) { "#{Regexp.last_match(1)}#{' ' * Regexp.last_match(2).size}" }
      text.scan(/[\w$]+_impl\b/) { |symbol| native_impls << symbol }
      native_names = Set.new
      StaticDispatchRegistrations.native_name_tokens(text, native_names, macros)
      cite.call(native_names, 'native', path)
      native_refusals.concat(unresolved_native_lookups(path, text)) unless roots.native_paths&.include?(File.realpath(path))
    end
    names.each { |name| fragments << name if name.match?(StaticDispatchRegistrations::FRAGMENT) }
    # Direct entry wrappers can call an implementation without spelling its Ruby name.
    methods.each do |d|
      cite.call([d.name.to_s], 'native_impl', "#{d.owner}##{d.name}") if native_impls.include?("#{CoreNativeCandidates.cpp_name(d.owner, d.name)}_impl")
    end
    reached = Set.new
    refusals = roots.refusals + native_refusals
    notes = []
    scan = lambda do |body|
      groups.fetch(body, []).each do |irep|
        reached << irep.label
        own_names = body ? body_names.fetch(body) : [nil]
        ruby_names = Set.new
        own_names.each { |own| lookup_names(irep, own, ruby_names, fragments) }
        cite.call(ruby_names, 'ruby', "#{irep.file}:#{BytecodeIR.for(irep).source_at(0)&.lineno} (irep #{irep.label})")
        BytecodeIR.for(irep).each_source do |insn, index|
          if BytecodeIR::Ops::SEND.include?(insn.op) && REFLECTION.include?(insn.sym.to_s)
            literal_names = Set.new
            unsafe = StaticDispatchSymbolUses::INTROSPECTION_SENDS.include?(insn.sym) ||
                     %w[eval instance_eval instance_exec class_eval module_eval class_exec module_exec binding const_get].include?(insn.sym)
            block_eval = %w[instance_eval instance_exec class_eval module_eval class_exec module_exec].include?(insn.sym) &&
                         insn.argc.to_i.zero? && !insn.positional_splat? &&
                         StaticDispatchSymbolUses.literal_block(irep, BytecodeIR.for(irep), index, insn, Set.new)
            if block_eval || (!unsafe && finite_lookup?(irep, index, insn, literal_names))
              cite.call(literal_names, 'lookup', "#{irep.file}:#{insn.lineno}: #{insn.sym}")
            else
              reason = "#{irep.file}:#{insn.lineno}: #{insn.sym} requires named-call roots"
              site = traced[[irep.label, insn.addr]] if WorldDump::TRACED_REFLECTION.include?(insn.sym.to_s)
              why = site && WorldDump.untrusted_reason(boot_world, site)
              if boot_world && body.nil?
                notes << "#{reason} (boot code: bounded by the world dump)"
              elsif CoreDefs.core_source?(irep.file)
                notes << reason
              elsif bytecode_kept && site
                cite.call(site.fetch('names'), 'trace', "#{irep.file}:#{insn.lineno}: #{insn.sym} (world dump trace)")
                notes << "#{reason} (bytecode kept: what it calls stays callable, interpreted; the world dump's trace " \
                         "compiles #{site.fetch('names').join(' ')})"
              elsif bytecode_kept
                notes << "#{reason} (bytecode kept: what it calls stays callable, interpreted)"
              elsif site && !why && trust
                cite.call(site.fetch('names'), 'trace', "#{irep.file}:#{insn.lineno}: #{insn.sym} (world dump trace)")
                notes << "#{reason} (method body: bounded by the world dump's trace, #{site['calls']} calls of " \
                         "#{site.fetch('names').join(' ')}; trusted under #{WorldDump::TRUST_ENV}=1)"
              elsif site && !why
                untrusted += 1
                refusals << "#{reason} (traced: #{site.fetch('names').join(' ')}; #{WorldDump::TRUST_ENV}=1 would take " \
                            'them as its roots)'
              elsif site
                refusals << "#{reason} (traced: #{site.fetch('names').join(' ')}; not trusted: #{why})"
              else
                refusals << reason
              end
            end
          end
        end
      end
    end
    scan.call(nil)
    pending = body_names.keys.to_set
    loop do
      live = pending.select do |body|
        body_names[body].any? { |name| names.include?(name) }
      end
      break if live.empty?

      live.each { |body| pending.delete(body); scan.call(body) }
    end
    if refusals.any?
      would = Set.new
      if untrusted > 0
        trusting = analyze(ireps, definitions, roots, native_paths: native_paths, prunable_keys: prunable_keys, aliases: aliases,
                           seed_named: seed_named, boot_world: boot_world, trust_trace: true, bytecode_kept: bytecode_kept)
        would = trusting.dead_keys if trusting.refusals.empty?
      end
      return Result.new(labels: ireps.keys.to_set, dead_keys: Set.new, names: names, refusals: refusals.uniq, notes: notes.uniq,
                        reasons: reasons, would_prune: would)
    end

    dead = methods.reject { |d| reached.include?(d.irep) }.map { |d| "#{d.owner}##{d.name}" }.to_set & prunable_keys
    Result.new(labels: reached, dead_keys: dead, names: names, refusals: [], notes: notes.uniq, reasons: reasons,
               would_prune: Set.new)
  end

  # The keys (Owner#name) whose bodies the pass may leave uncompiled when nothing reaches them. In general only the ones
  # the build leaves out of its method tables (`unregistered`: CodeGen#unregistered_keys, the table-omission proof's): a
  # registered name stays callable by name, and its body must be there. BC2CPP_BYTECODE_KEPT=1 says the build keeps every
  # method's bytecode and installs the compiled entries over it (the script world, tools/script_world): a body left
  # uncompiled there still runs, interpreted, so every body of `definitions` may be left out.
  def prunable_keys(unregistered, definitions)
    return unregistered unless bytecode_kept?

    unregistered | definitions.values.flatten.to_set { |d| "#{d.owner}##{d.name}" }
  end

  # BC2CPP_BYTECODE_KEPT=1: the build keeps every method's bytecode and installs the compiled entries over it.
  def bytecode_kept?
    ENV['BC2CPP_BYTECODE_KEPT'] == '1'
  end

  def finite_lookup?(irep, index, insn, names)
    program = BytecodeIR.for(irep)
    if %w[to_enum enum_for].include?(insn.sym.to_s) && !insn.positional_splat? && !insn.keyword_splat?
      if insn.argc.to_i.zero?
        names << 'each'
        return true
      end
      writers = StaticDispatchSymbolUses.writers(irep, program, index, insn.reg.to_i + 1)
      return false unless writers && writers.all? { |op, _| StaticDispatchSymbolUses::LITERAL_OPS.include?(op) }

      writers.each { |op, name| names << name if op == :LOADSYM }
      true
    else
      StaticDispatchSymbolUses.literal_arguments(irep, program, index, insn, names)
    end
  end

  def lookup_names(irep, own, names, fragments)
    BytecodeIR.for(irep).each_source do |insn, _index|
      # Definitions and aliases store a body; executing it is a separate graph edge.
      next if CoreNativeCandidates::DEF_OPS.include?(insn.op) || insn.op == :ALIAS

      names << insn.sym.to_s if insn.sym
      names << own if own && insn.op == :SUPER
      implicit = IMPLICIT_DISPATCH_NAMES[insn.op]
      names << implicit if implicit
    end
    irep.pool.grep(String).each do |value|
      names << value if value.match?(StaticDispatchRegistrations::IDENT)
      fragments << value if value.match?(StaticDispatchRegistrations::FRAGMENT)
    end
  end

  # The pinned VM's primitive dispatch is modeled by ALWAYS_DYNAMIC and its presym uses.
  # Other native sources may not dispatch from a name this source inventory cannot bound.
  def unresolved_native_lookups(path, text)
    core = File.join(BC2CPP_WORLD_ROOT, "3rd/mruby")
    return [] if File.expand_path(path).start_with?("#{core}/")

    clean = StaticDispatchRegistrations.strip_c_comments(text)
    refusals = []
    bridge = /\b(?:#{MainRoots::BRIDGES.join('|')})\b/
    # `#define mrb_funcall_id mrb_funcall`: one bridge named as another, so each use is a bridge call checked where it is.
    alias_line = /^[ \t]*#[ \t]*define[ \t]+(?:#{MainRoots::BRIDGES.join('|')})[ \t]+(?:#{MainRoots::BRIDGES.join('|')})[ \t]*$/
    aliases = clean.to_enum(:scan, alias_line).map { Regexp.last_match.begin(0)...Regexp.last_match.end(0) }
    clean.to_enum(:scan, bridge).each do
      token = Regexp.last_match
      next if aliases.any? { |r| r.cover?(token.begin(0)) }

      opening = token.end(0)
      opening += 1 while clean[opening]&.match?(/\s/)
      call = clean[opening] == '(' && NativeOwnerMap.call_args(clean, opening)
      if call && NativeOwnerMap.definition?(clean, token.begin(0), call.last)
        next
      end
      name = call ? call.first[MainRoots::NAME_ARGUMENT.fetch(token[0], 2)] : nil
      literal = name && NativeOwnerMap.name_of(name)
      if !literal && name&.match?(/\Amrb_intern_(?:lit|cstr)\s*\(/)
        args = NativeOwnerMap.call_args(name, name.index('('))
        literal = args && NativeOwnerMap.name_of(args.first[1])
      end
      if literal && MainRoots::REFLECTION.include?(literal)
        refusals << "#{path}: native call to reflective method #{literal}"
      elsif !literal
        refusals << "#{path}: unresolved native lookup through #{token[0]}"
      end
    end
    refusals
  end
end
