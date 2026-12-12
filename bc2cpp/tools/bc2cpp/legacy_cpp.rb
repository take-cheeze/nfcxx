#!/usr/bin/env ruby
# frozen_string_literal: true

# A small mruby bytecode -> C++ AOT compiler.
#
# Compiles method-body IREPs only; top-level and class-body IREPs stay on the
# interpreter (mrb_load_irep), which defines the classes and installs the
# compiled bodies via mrb_define_method. A method using an unsupported opcode
# or argument shape gets a loud `#error` marker, never a silently wrong
# translation, and keeps running interpreted.
#
# The core analysis is closed-world: a method name defined by exactly one class
# anywhere in the program is provably monomorphic, so its call sites compile to
# a direct C++ call instead of mrb_funcall; names with several definitions keep
# dynamic dispatch.
#
# Input is mrbc's RITE binary (`-g`): irep.rb builds every Irep (tree, pool,
# symbols, lv, instructions) from it.

require_relative 'world_root'
require_relative 'probe_stats'
require 'shellwords'
require 'set'
require 'fileutils'
require_relative 'type_check_variants'
type_check_variants = TypeCheckVariants.parse_argv(ARGV) if $PROGRAM_NAME == __FILE__
TypeCheckVariants.arm_guard if type_check_variants
require_relative 'compact_output'
require_relative 'owner_call_arity'
require_relative 'owner_set_share'
require_relative 'label_table'
require_relative 'foreign_core_units'
require_relative 'shard_output'
require_relative 'proc_spec_chunk'
require_relative 'runtime_header'
require_relative 'cross_gem_share'
require_relative 'shared_generation'
require_relative 'core_c_facts'
require_relative 'embed_init_guard'
require_relative 'inframe_placement'
require_relative 'file_identity'

# Parts split out by scripts/bc2cpp/split.rb, loaded in original definition order.
require_relative 'irep'
require_relative 'bytecode_ir'
require_relative 'bytecode_ir_constants'
require_relative 'register_flow'
require_relative 'element_read_roots'
require_relative 'element_read_body_roots'
require_relative 'keep_old_batch'
require_relative 'keep_fuse'
require_relative 'registry'
require_relative 'native_return_classes'
require_relative 'lint_crosscheck'
require_relative 'native_names'
require_relative 'native_ivar_scopes'
require_relative 'outside_ruby_ivar_scopes'

require_relative 'native_expression_devirt'
require_relative 'branch_hints'
require_relative 'tagged_fixnum'
require_relative 'cmp_num_outline'
require_relative 'int_box_outline'
require_relative 'symbol_cache'
require_relative 'class_test_fuse'
require_relative 'const_site_cache'
require_relative 'static_dispatch_lists'
require_relative 'native_frame_use'
require_relative 'unique_class_names'
require_relative 'construct_class_names'
require_relative 'annotation_contradictions'
require_relative 'class_arg_types'
require_relative 'closed_world'
require_relative 'nomethod_reviewed'
require_relative 'proven_miss_reviewed'
require_relative 'strict_hints'
require_relative 'predicate_returns'
require_relative 'conversion_returns'
require_relative 'core_methods'
require_relative 'core_fact_sigs'
require_relative 'enumerator_model'

require_relative 'integer_constants'
require_relative 'const_def_elide'
require_relative 'const_conditional'
require_relative 'loop_records'
require_relative 'const_binding_drop'
require_relative 'const_def_table'
require_relative 'integer_constant_ranges'
require_relative 'native_construct_schema'
require_relative 'dynamic_names'
require_relative 'ivar_layout'
require_relative 'annotations'
require_relative 'rbs_signatures'
require_relative 'declared_returns'
require_relative 'declared_constants'
require_relative 'rbs_param_check'
require_relative 'class_layout'
require_relative 'element_layouts'
require_relative 'record_hash'
require_relative 'rbs_record_types'
require_relative 'diagnostics'
require_relative 'dispatch_targets'
require_relative 'irep_arity'
require_relative 'codegen'
require_relative 'codegen_ivar_poly'
require_relative 'codegen_native_send'
require_relative 'codegen_exact_receiver'
require_relative 'codegen_outside_owner_call'
require_relative 'codegen_static_owner_arms'
require_relative 'codegen_leaf_owner_else'
require_relative 'codegen_owner_set_direct'
require_relative 'codegen_arms_complete_else'
require_relative 'codegen_native_direct'
require_relative 'codegen_native_exact_direct'
require_relative 'codegen_native_singleton'
require_relative 'codegen_exact_native_wrappers'
require_relative 'codegen_native_core_direct'
require_relative 'codegen_native_owner_map'
require_relative 'codegen_owner_native_chain'
require_relative 'codegen_numeric_native_direct'
require_relative 'codegen_core_methods'
require_relative 'core_compare'
require_relative 'codegen_receiver_facts'
require_relative 'codegen_record_hash'
require_relative 'codegen_lcf_rows'
require_relative 'codegen_frozen_tables'
require_relative 'codegen_emit'
require_relative 'codegen_method'
require_relative 'codegen_rescue'
require_relative 'codegen_loop_regions'
require_relative 'codegen_array_new_inline'
require_relative 'codegen_fixnum_proof'
require_relative 'codegen_numeric_proof'
require_relative 'codegen_numeric_args'
require_relative 'codegen_param_fold'
require_relative 'codegen_numeric_ivars'
require_relative 'ivar_slot_assured'
require_relative 'ivar_slot_assured_args'
require_relative 'ivar_unset_nil'
require_relative 'codegen_numeric_returns'
require_relative 'codegen_class_pools'
require_relative 'codegen_declared_callsites'
require_relative 'codegen_entry_specialize'
require_relative 'codegen_constructor_pools'
require_relative 'codegen_entry_seeds'
require_relative 'codegen_class_object_args'
require_relative 'codegen_return_classes'
require_relative 'codegen_block_returns'
require_relative 'codegen_core_ruby_results'
require_relative 'codegen_return_accessors'
require_relative 'codegen_exact_core_arms'
require_relative 'codegen_captured_locals'
require_relative 'codegen_block_self'
require_relative 'block_self_world'
require_relative 'codegen_native_results'
require_relative 'codegen_instance_receivers'
require_relative 'codegen_class_narrowing'
require_relative 'codegen_guard_hoist'
require_relative 'codegen_freeze_fold'
require_relative 'codegen_decided_branch'
require_relative 'codegen_arm_prune'
require_relative 'codegen_call_facts'
require_relative 'codegen_nilable_receiver'
require_relative 'receiver_survives'
require_relative 'codegen_mono_receiver'
require_relative 'codegen_setter_pools'
require_relative 'codegen_self_new'
require_relative 'codegen_class_object_new'
require_relative 'codegen_overloaded_construct'
require_relative 'codegen_checked_send'
require_relative 'lexical_consts'
require_relative 'codegen_numeric_consts'
require_relative 'codegen_numeric_slow'
require_relative 'codegen_exception_init'
require_relative 'codegen_numeric_slow_zero'
require_relative 'codegen_index_closed'
require_relative 'codegen_integer_tag_else'
require_relative 'codegen_collection_ops'
require_relative 'codegen_numeric_roots'
require_relative 'codegen_native_int_args'
require_relative 'codegen_native_param_unbox'
require_relative 'codegen_fixnum_ranges'
require_relative 'codegen_fixnum_guard_bounds'
require_relative 'codegen_fixnum_interval_fits'
require_relative 'codegen_tuple_returns'
require_relative 'codegen_fixed_tuples'
require_relative 'codegen_return_analysis'
require_relative 'codegen_loop_inline'
require_relative 'hash_inplace_iter'
require_relative 'codegen_sort_array_cmp'
require_relative 'codegen_step_loop'
require_relative 'codegen_kernel_loop'
require_relative 'codegen_resumable'
require_relative 'codegen_enum_step'
require_relative 'codegen_block_fallback'
require_relative 'codegen_yield_free'
require_relative 'codegen_runtime_def'
require_relative 'codegen_insn'
require_relative 'codegen_class_body'
require_relative 'codegen_sealed_int16'
require_relative 'codegen_keyword_send'
require_relative 'codegen_send'
require_relative 'codegen_const_tables'
require_relative 'codegen_eqq'
require_relative 'codegen_literal_eq'
require_relative 'codegen_constant_object'
require_relative 'codegen_unlisted_class_call'
require_relative 'codegen_arg_shapes'
require_relative 'codegen_computed_send'
require_relative 'codegen_block_core_direct'
require_relative 'codegen_collect_direct'
require_relative 'codegen_transpose_direct'
require_relative 'codegen_integer_bit_aref'
require_relative 'codegen_array_hash'
require_relative 'codegen_guarded_block_inline'
require_relative 'codegen_core_exact_direct'
require_relative 'codegen_core_self_native'
require_relative 'codegen_entry_header'
require_relative 'codegen_core_compiled_cmp'
require_relative 'codegen_interface_tables'
require_relative 'codegen_subtree_dispatch'
require_relative 'codegen_block_param_call'
require_relative 'escape_analysis'
require_relative 'codegen_escape'
require_relative 'escape_report' if ENV['BC2CPP_ESCAPE_REPORT']
require_relative 'cha_self_report' if ENV['BC2CPP_CHA_REPORT']
require_relative 'guard_hint_report' if ENV['BC2CPP_GUARD_HINT_REPORT']
require_relative 'interface_table_report' if ENV['BC2CPP_ITAB_REPORT']
require_relative 'send_root_report' if ENV['BC2CPP_SEND_ROOT_REPORT'] || ENV['BC2CPP_POOL_DROP_REPORT']
require_relative 'site_origin_table' if ENV['BC2CPP_SITE_ORIGIN_TABLE']
require_relative 'refine_report' if ENV['BC2CPP_REFINE_REPORT']
require_relative 'native_arms_report' if ENV['BC2CPP_NATIVE_ARMS_REPORT']
require_relative 'provable_error_report' if ENV['BC2CPP_PROVABLE_ERROR_REPORT']
require_relative 'element_site_report' if ENV['BC2CPP_ELEMENT_REPORT']
require_relative 'receiver_proof_report' if ENV['BC2CPP_RECEIVER_PROOF_REPORT']
require_relative 'codegen_exact_native_slot'
require_relative 'owner_call_proof_note' if ENV['BC2CPP_OWNER_CALL_PROOF_NOTE']
# Last: its compile_method and compile_insn prepends must be outermost.
require_relative 'codegen_stack_tuples'
require_relative 'codegen_string_eq'
require_relative 'codegen_chr_append'
require_relative 'codegen_kwarg_no_hash'
require_relative 'codegen_strcat_literal'
require_relative 'codegen_call_inline'
require_relative 'codegen_respond_to_fold'
require_relative 'owner_call_direct'
require_relative 'codegen_multi_return'
require_relative 'callee_arena'
require_relative 'entry_glue'
require_relative 'loop_arena'
require_relative 'codegen_literal_minmax'
# Last: its compile_insn wrapper reads the text every other wrapper settled on.
require_relative 'codegen_stack_strings'
# After STACK_STRINGS: its compile_insn wrapper rewrites the settled text of the Rect sites and their draws.
require_relative 'codegen_stack_rect'
# After STACK_RECT: its compile_insn wrapper puts the pre-arm around the text every other wrapper settled on.
require_relative 'codegen_float_shadow'

# The main block is a lambda: its ~250 locals do not fit the one irep a top-level block gets when every file is compiled as
# one program (docs/bc2cpp-self-compile.md). A host that wants to register compiled code between loading the sources and
# running the command defines BC2CPP_DEFER_MAIN before the load and calls BC2CPP_MAIN itself.
# COMPILED_METHOD_REPORT (a method, not a lambda: BC2CPP_MAIN has a limit on its locals): one JSON line per compiled
# entry, written at exit because the shard split decides each entry's tier only then. tier is the shard tier the method is
# compiled at ("default": the main file, or no tier); compile_seconds is set under BC2CPP_PROFILE_TIMINGS=1 and null otherwise.
def bc2cpp_method_report(compiled, tiers)
  raise "bc2cpp: #{tiers.size} shard units for #{compiled.size} compiled methods" if tiers && tiers.size != compiled.size

  warn ''
  warn '== compiled method report =='
  compiled.each_with_index do |m, i|
    seconds = m[:compile_seconds]
    fields = [
      ['entry', m[:entry].to_s],
      ['owner', m[:owner].to_s],
      ['name', m[:name].to_s],
      ['tier', tiers ? tiers[i] : ShardOutput::DEFAULT_TIER]
    ].map { |key, value| "\"#{key}\": \"#{value.gsub(/["\\]/) { |c| "\\#{c}" }}\"" }
    fields << "\"compile_seconds\": #{seconds ? format('%.9f', seconds) : 'null'}"
    warn "  {#{fields.join(', ')}}"
  end
end

require_relative 'profile_timings'

# The files a gem run's class units stand for (compile_top_class_units' `own_file`): the core run's are mruby's own Ruby,
# an engine gem's its own mrblib. Nil for any other run (a probe or fixture world), where every file counts.
def bc2cpp_own_unit_file(symbol, own_mrblib)
  return ->(file) { CoreDefs.core_source?(file) } if symbol == 'core_compiled'
  return nil unless BC2CPP_COMPILED_GEMS.values.any? { |gem| gem[:out_symbol] == symbol }

  ->(file) { file.match?(own_mrblib) }
end

# BC2CPP_ANNOTATIONS=PATH: each compiled method's owner, name, irep label and C symbols as data. A constant rather than a local of
# BC2CPP_MAIN below: mrbc (this file is compiled by it for the bootstrap) allows a lambda 255 locals, and a local there overflowed.
BC2CPP_WRITE_ANNOTATIONS = lambda do |compiled, path|
  require 'json'
  File.write(path, JSON.generate(compiled.map { |m| m.slice(:owner, :name, :label, :entry, :impl, :unsupported) }))
end

BC2CPP_MAIN = lambda do
  next unless $PROGRAM_NAME == __FILE__

  InFramePlacement.refuse_if_requested!
  FileIdentity.sources_fixed!
  # --annotated keeps the generated C++'s `//` proof and dispatch comments (the checks that read them pass it);
  # without it they are stripped from stdout, the only default.
  annotated = !ARGV.delete(ANNOTATED_FLAG).nil?
  # --shard-cold-opt=LEVEL and --shard-hot-owners=FILE (shard_output.rb): the shard tier, taken out of ARGV here.
  shard_tier = ShardOutput.take_argv!(ARGV)
  type_check_only = ENV['BC2CPP_TYPE_CHECK_ONLY'] == '1'
  abort 'bc2cpp: --type-check-variants requires report-only mode' if type_check_variants && !type_check_only
  if type_check_only && ENV['BC2CPP_TYPE_FACTS'].to_s.empty?
    abort 'bc2cpp: BC2CPP_TYPE_CHECK_ONLY requires BC2CPP_TYPE_FACTS'
  end
  # SHARED_GENERATION: `--units PLAN` runs the analysis once and forks one generation per unit.
  shared_units, srcs = SharedGeneration.parse_argv(ARGV)
  abort 'bc2cpp: BC2CPP_TYPE_CHECK_ONLY cannot emit shared units' if type_check_only && shared_units
  abort 'bc2cpp: cannot combine --units and --type-check-variants' if shared_units && type_check_variants
  if srcs.empty?
    raise "usage: legacy_cpp.rb [#{ANNOTATED_FLAG}] [#{SharedGeneration::FLAG} PLAN] file1.rb [file2.rb ...]  " \
          '(env: MRBC, OUT_SYMBOL, OUT_DIR, ONLY_OWNERS)'
  end
  # Closed world only: checked before any work.
  missing_inputs = %w[BC2CPP_BUILD_NAME BC2CPP_BUILD_GEMS NATIVE_SRCS FOREIGN_RUBY_SRCS].reject { |key| ENV[key] }
  unless missing_inputs.empty?
    abort "bc2cpp: missing #{missing_inputs.join(', ')}: bc2cpp compiles closed-world programs only " \
          '(docs/adr/0466) and needs the build name, its gem list and every outside native and Ruby source'
  end

  shared_prefix, shared_stderr = SharedGeneration.start(shared_units) if shared_units
  symbol = ENV['OUT_SYMBOL'] || File.basename(srcs.first, '.rb').gsub(/[^a-zA-Z0-9_]/, '_')
  out_dir = ENV['OUT_DIR'] || File.dirname(srcs.first)
  SharedGeneration.arm_guard(SharedGeneration::UNIT_KEYS | shared_units.flat_map { |unit| unit.env.keys }) if shared_units
  profile_phase, profile_call, profile_reset = Bc2cppTimings.callbacks

  # CONVERSION_RETURNS: to_s, to_str, to_int, to_ary and to_hash take only optional positional parameters; their returns
  # are runtime-checked hints, declared in a generated signature file that joins the program's signatures.
  ConversionReturns.enforce!(srcs.select { |path| path.end_with?('.rb') })
  # Mruby's own Ruby defining a native-named method (File#inspect) is hidden from the registry, so it gets no hint.
  conversion_sigs = ConversionReturns.write_sigs(srcs.select { |path| path.end_with?('.rb') && !CoreDefs.core_source?(path) })
  ireps, root_label = profile_call.call('compile_ireps') { compile_ireps(srcs, symbol, out_dir) }
  dfs_order(ireps, root_label)
  # LOOP_RECORDS: an emitter loop or block-send record its own bytecode contradicts is an emitter bug (loop_records.rb).
  profile_call.call('LoopRecords.check') { LoopRecords.enforce!(ireps) }
  registry, superclass_of, container_constants, included_modules, prepended_modules, unknown_mixins,
    struct_member_lists, class_decls, walked_ireps, module_body_ivar_labels, constant_assignment_sites,
    declared_modules, alias_sites = profile_call.call('build_registry') { build_registry(ireps, root_label) }
  # ESCAPE_ANALYSIS: callees are every definition of a name, so the registry is copied before
  # the core filtering below drops the methods the build keeps interpreted.
  escape_registry = EscapeAnalysis.enabled? ? registry.transform_values(&:dup) : nil
  # BLOCK_SELF: every bytecode definition of a name, the interpreted core ones the filtering below drops
  # included, since a block handed to one of them runs under whatever self that body chooses.
  CodeGen.block_self_bodies = registry.transform_values { |defs| defs.select(&:irep) }
  # CORE_DEFS: a core-source definition a later one replaces is not the
  # method the interpreter ends up with, so it must not make the name POLY nor be
  # emitted. Dropped before anything reads the registry.
  CodeGen.module_names = declared_modules
  core_shadowed = profile_call.call('CoreDefs.shadowed_labels') { CoreDefs.shadowed_labels(registry, ireps) }
  # CORE_LOOP_ALIASES: a core alias loop (mruby-onig-regexp's String#gsub) replaces the definitions before it.
  alias_sites.each { |site| core_shadowed.merge(site[:replaces]) if site[:replaces] }
  # CORE_OUTSIDE_REDEFINED: so does a linked Ruby source this build does not compile (mruby-require's Hash#to_h).
  linked_ruby = Shellwords.split(ENV.fetch('BC2CPP_LINKED_RUBY_SRCS', ''))
  core_shadowed.merge(profile_call.call('CoreDefs.outside_redefined_labels') do
    CoreDefs.outside_redefined_labels(registry, ireps, linked_ruby, symbol, out_dir)
  end)
  CodeGen.shadowed_labels = core_shadowed
  core_shadowed_pairs = registry.values.flatten.select { |d| d.irep && core_shadowed.include?(d.irep) }
                                .to_set { |d| [d.owner, d.name] }
  registry.each_value { |defs| defs.reject! { |d| d.irep && core_shadowed.include?(d.irep) } }
  registry.each_value do |defs|
    defs.each { |d| d.core = true if d.irep && CoreDefs.core_source?(ireps.fetch(d.irep).file) }
  end
  CodeGen.core_aliases = CoreDefs.alias_map(alias_sites, registry, ireps, core_shadowed_pairs)
  # CORE_METHODS: what mruby's own Ruby must keep interpreted is no registry definition either.
  core_ineligible = profile_call.call('CoreMethods.excluded_labels') { CoreMethods.excluded_labels(registry, ireps) }
  # An interpreted core replacement still intercepts inherited lookup.
  CodeGen.core_result_opaque_defs = profile_call.call('CoreRubyResults.opaque_definitions') do
    CoreRubyResults.opaque_definitions(registry, core_ineligible, ireps, alias_sites, CodeGen.core_aliases)
  end
  CodeGen.core_result_installed_names = CoreRubyResults.installed_names(ireps)
  # ENUMERATOR_MODEL: read before the core filtering below drops the interpreted Kernel#to_enum.
  CodeGen.enumerator_model = profile_call.call('EnumeratorModel.analyze') { EnumeratorModel.analyze(registry, ireps, alias_sites) }
  core_bytecode = registry.values.flatten.count { |d| d.irep && CoreDefs.core_source?(ireps.fetch(d.irep).file) }
  core_all_defs = registry.values.flatten.select { |d| d.irep && d.core }
  # A core attr_* accessor or module_function copy has no body to compile: it stays the interpreter's.
  registry.each_value { |defs| defs.reject! { |d| d.irep ? core_ineligible.include?(d.irep) : d.core } }
  registry.delete_if { |_, defs| defs.empty? }
  profile_phase.call('mrbc + parse + registry')

  # CLOSED_WORLD: bc2cpp compiles closed-world programs only. A build that loads
  # or defines Ruby at runtime uses the plain mruby build instead. The build's name, its gem list and the
  # outside native and Ruby sources are required inputs (checked above); without them there is no closed world.
  # Constructed before return/element analysis, which uses its method-lookup proof for inherited return classes.
    repo_root = BC2CPP_WORLD_ROOT
  build_name = ENV['BC2CPP_BUILD_NAME']
  build_gems = Shellwords.split(ENV['BC2CPP_BUILD_GEMS']).to_h { |kv| kv.split('=', 2) }
    CodeGen.build_gem_names = build_gems.keys.to_set
    errors = bc2cpp_closed_world_violations(build_name, build_gems, repo_root, compiled_srcs: srcs)
  abort "bc2cpp: build '#{build_name}' is not a closed world:\n  #{errors.join("\n  ")}" unless errors.empty?
  profile_phase.call('closed world: build check')

    outside_native, outside_ruby = bc2cpp_closed_world_outside_srcs(build_name, build_gems, repo_root,
      native_paths: Shellwords.split(ENV.fetch('BC2CPP_LINKED_NATIVE_SRCS', '')),
      ruby_paths: Shellwords.split(ENV.fetch('BC2CPP_LINKED_RUBY_SRCS', '')),
      compiled_srcs: srcs)
  profile_phase.call('closed world: outside sources')
    # Core Ruby is compiled input here but stays an OUTSIDE source for these proofs: the
    # closed world is the engine's own Ruby, and a name mruby's own Ruby defines is one
    # the engine's proofs cannot enumerate (core_or_native), exactly as before.
    engine_ireps = ireps.reject { |label, irep| label != root_label && CoreDefs.core_source?(irep.file) }
    engine_registry = registry.transform_values { |defs| defs.reject(&:core) }.reject { |_, defs| defs.empty? }
    closed_world = ClosedWorld.new(ireps: engine_ireps, registry: engine_registry, class_decls: class_decls,
                                   walked: walked_ireps & engine_ireps.keys,
                                   native_paths: outside_native, ruby_paths: outside_ruby,
                                   module_names: declared_modules, root_label: root_label,
                                   struct_classes: struct_member_lists.keys, included: included_modules,
                                   prepended: prepended_modules, unknown_mixins: unknown_mixins,
                                   constant_writes: constant_assignment_sites)
    profile_phase.call('closed world: ClosedWorld.new')
    warn "== closed world (#{build_name}: #{build_gems.size} gems, #{outside_native.size} native + " \
         "#{outside_ruby.size} Ruby outside sources) =="
    warn "  global refusal: #{closed_world.global_refusal || 'none'}"
    warn "  method_missing classes: #{closed_world.method_missing_classes.to_a.sort.join(', ')}"
    # INSTANCE_SINGLETON_TAINT: the classes whose instances may get a singleton class, and what it may answer. One line
    # and no local here: BC2CPP_MAIN is at mruby's limit of local variables.
    warn "  instance singletons: #{closed_world.instance_singleton_report}"
    warn ''
    LintCrosscheck.enforce!(repo_root, closed_world)
    profile_phase.call('closed world: lint cross-check')

  # DEFINE_METHOD_SITES: the class-body `define_method(:x) { }` candidates the registry
  # collected stay definitions only in a closed world that trusts `define_method` itself.
  define_method_kept, define_method_dropped =
    DefineMethodSites.settle(registry, trusted: closed_world.method(:define_method_name_trusted?))
  if define_method_kept + define_method_dropped > 0
    warn "== define_method sites (#{define_method_kept} registered as definitions, " \
         "#{define_method_dropped} left as installers) =="
  end
  # ALIAS_SITES: class-body aliases with literal names, as definitions of the new name.
  alias_kept, alias_dropped = AliasSites.settle(registry, ireps, closed: !closed_world.nil?,
                                                          method_trusted: closed_world&.alias_method_trusted? || false)
  if alias_kept + alias_dropped > 0
    warn "== alias sites (#{alias_kept} registered as definitions, #{alias_dropped} left as installers) =="
  end
  # DEFINE_METHOD_LOOPS: a settled loop send names only the methods it was expanded into.
  DynamicNames.settled_sends = DefineMethodSites.loop_sites(registry)

  # NATIVE_SRCS: C/C++ sources to scan for mrb_define_method-family calls (see
  # extract_native_method_names). A required input (CLOSED_WORLD).
    native_paths = Shellwords.split(ENV['NATIVE_SRCS'])
    # NATIVE_OWNER_MAP: every native source, not only those with a literal name registration.
    CodeGen.native_source_paths = native_paths
    # NATIVE_RETURN_CLASSES (option B): empty unless BC2CPP_NATIVE_FN_KINDS names the native function kinds.
    CodeGen.native_return_classes = NativeReturnClasses.table_for_env(native_paths)
    native_expression_devirt = NativeExpressionDevirt.analyze(native_paths)
    native_registered_expressions = NativeExpressionDevirt.analyze_exact_class_expressions(native_paths)
    warn "== generated native C-expression devirtualizations (#{native_expression_devirt.size}) =="
    native_expression_devirt.sort.each { |name, expression| warn "  C_EXPR :#{name}  (#{expression})" }
    native_registered_expressions.sort.each do |name, entries|
      entries.each do |entry|
        owner = entry[:owner]
        warn "  C_EXPR :#{name}  (#{owner[:class_name]}##{name}: #{entry[:expression]})"
      end
    end
    warn ''
    # NATIVE_NAME_SOURCES: the flat name set is derived from the per-name source
    # map, so NATIVE_SRCS is read once and the two agree.
    native_name_sources = extract_native_method_sources(native_paths)
    native_names = native_name_sources.keys.to_set
    flipped = native_names.select { |n| registry.key?(n) && registry[n].size == 1 }
    native_names.each do |name|
      registry[name] << MethodDef.new(name: name, owner: '<native>', irep: nil, visibility: :public)
    end
    warn "== native method names (#{native_names.size} from NATIVE_SRCS, #{flipped.size} flipped a MONO name to POLY) =="
    flipped.sort.each { |n| warn "  FLIP :#{n}" }
    warn ''
  # NATIVE_CONSTRUCT_SCHEMA_AUDIT: audit only.
    warn '== native construct schema audit (row vs scraped mrb_get_args) =='
    NATIVE_CONSTRUCT_TARGETS.sort.each do |klass, row|
      verdict, detail = NativeConstructSchema.audit(native_paths, klass, row)
      warn "  #{verdict.to_s.upcase}  #{klass}  (#{detail})"
    end
    warn ''
  profile_phase.call('closed world + native scans')

  # The closed world enumerates callees; a global refusal or a method_missing class leaves the analysis
  # uninstalled and every consumer keeps its earlier gate. Ruby the build interprets (an outside source this
  # run did not compile) may define any name it spells; the compiled core Ruby is in the ireps.
  if escape_registry && closed_world.global_refusal.nil? && closed_world.method_missing_classes.empty?
    escape_aliases = Hash.new { |h, k| h[k] = [] }
    alias_sites.each { |site| escape_aliases[site[:new]] << site[:old] }
    compiled_files = ireps.each_value.to_set(&:file)
    hidden_ruby = foreign_method_owners(outside_ruby.reject { |path| compiled_files.include?(path) })
    hidden_ruby_names = hidden_ruby.names
    warn "== escape analysis: #{ireps.size} ireps, #{hidden_ruby_names.size} method names defined by " \
         "Ruby this run does not compile (#{hidden_ruby.owners.size} owner-scoped) =="
    EscapeAnalysis.install(EscapeAnalysis::World.new(ireps: ireps, defs: escape_registry, aliases: escape_aliases,
                                                     native_names: native_names, native_files: native_name_sources,
                                                     native_owners: CodeGen::NATIVE_OWNER_MAP_CACHE[native_paths] ||=
                                                       NativeOwnerMap.build(native_paths),
                                                     superclass_of: superclass_of, included: included_modules,
                                                     prepended: prepended_modules, unknown_mixins: unknown_mixins,
                                                     modules: declared_modules, struct_classes: struct_member_lists.keys,
                                                     hidden_owners: hidden_ruby,
                                                     invisible: lambda { |name|
                                                       # A name only plain class-body defs make is judged per receiver class (hidden_owners).
                                                       hidden_ruby.global ||
                                                         (hidden_ruby_names.include?(name) && !hidden_ruby.owners.key?(name)) ||
                                                         closed_world.unknown_definer?(name)
                                                     }))
  end

  # CORE_VISIBILITY: a core method is compiled and registered whenever it is
  # eligible, but only one whose name no native method shares (and no fast-path
  # operator, and no guard) is a registry definition, i.e. a dispatch target. Every name-keyed
  # proof and inline path in the compiler models mruby's own method for the names
  # natives define, on the premise that its Ruby definitions cannot be seen; a
  # core definition there would switch them off (FIXNUM_COMPARE, LITERAL ===,
  # ELEM_HINT through `compact`, ...). The others are emitted from CodeGen's
  # `core_hidden_defs`, without becoming candidates.
  # A guarded method is never a direct-call target either, so a
  # registry definition of it would only turn every `each`/`map`/`select` proof off.
  core_hidden_defs = []
  registry.each do |name, defs|
    next unless defs.any?(&:core)

    if native_names.include?(name) || CoreMethods::OPERATOR_NAMES.include?(name)
      core_hidden_defs.concat(defs.select(&:core))
      defs.reject!(&:core)
    else
    end
  end
  registry.delete_if { |_, defs| defs.empty? }
  CodeGen.core_hidden_defs = core_hidden_defs
  compiled_ruby = ireps.each_value.to_set { |irep| File.expand_path(irep.file.to_s) }
  # Every linked core gem's mrblib too: outside_ruby leaves out the core gems a build compiles, which a world that
  # does not compile them still runs.
  linked_mrblib = build_gems.values.flat_map { |dir| Dir["#{dir}/mrblib/**/*.rb"] }.select { |path| CoreDefs.core_source?(path) }
  unread_ruby = (Shellwords.split(ENV['FOREIGN_RUBY_SRCS']) + outside_ruby + linked_mrblib)
                .map { |path| File.expand_path(path) }.uniq
  # UNREAD_RUBY_OWNERS: the outside owner sets (OutsideOwnerCall) read these too. A linked core gem's mrblib that this
  # build does not compile (bc2cpp-self runs mruby's own gems as Ruby) is in neither outside_ruby nor the program's
  # core, and its `module Kernel; alias enum_for to_enum` was missing from the enum_for owner set.
  CodeGen.unread_ruby_paths = unread_ruby.reject { |path| compiled_ruby.include?(path) }.sort
  unseen_flipped = CoreDefs.add_unseen_placeholders!(
    registry, ireps, core_all_defs, alias_sites,
    foreign_method_names(unread_ruby.reject { |path| compiled_ruby.include?(path) }.sort)
  )
  warn "== Ruby definers outside the registry (#{unseen_flipped.size} flipped a MONO name to POLY) =="
  unseen_flipped.sort.each { |n| warn "  FLIP :#{n}" }
  warn ''

  warn '== whole-program method registry =='
  registry.sort.each do |name, defs|
    mono = defs.size == 1
    owners = defs.map(&:owner).join(', ')
    warn "  #{mono ? 'MONO' : 'POLY'}  :#{name}  (#{defs.size} def#{'s' unless defs.size == 1}: #{owners})"
  end

  # CORE_METHODS: what the core mrblib did to the registry, once. Keyed on the
  # definition's source file, so a fixture that reopens a core class is not affected.
  if core_bytecode.positive? || !core_shadowed.empty?
    warn ''
    warn "== core methods: #{core_bytecode} core-source bytecode methods, #{core_shadowed.size} shadowed by a " \
         "later definition, #{core_ineligible.size} kept interpreted (Fiber, lambda, mruby-enumerator, conditional, refused), " \
         "#{core_hidden_defs.size} compiled without being registry definitions (native or operator name) =="
    core_hidden_defs.map { |d| "#{d.owner}##{d.name}" }.sort.each { |k| warn "  HIDDEN #{k}" }
  end

  call_sites = profile_call.call('CallSiteIndex.build') { CallSiteIndex.build(ireps) }
  arg_types = profile_call.call('ArgTypes.analyze') do
    ArgTypes.analyze(ireps, registry, call_sites: call_sites)
  end
  warn ''
  warn '== call-site argument-type inference (MONO names only) =='
  inferred_any = false
  arg_types.each do |name, types|
    types.each_with_index do |t, i|
      next unless t

      inferred_any = true
      warn "  ARG  :#{name}, position #{i + 1}  (#{t})"
    end
  end
  warn '  (none inferred)' unless inferred_any

  annotations = profile_call.call('Annotations.extract') { Annotations.extract(ireps, registry) }
  # RBS_SIGNATURES: signature files feed the same three annotation tables. With no .rbs file nothing
  # here runs and nothing is printed.
  sig_applied = nil
  sig_class_annotations = nil
  sig_element_annotations = nil
  sig_root = ENV['BC2CPP_SIG_ROOT'] || BC2CPP_WORLD_ROOT
  sig_dirs = RbsSignatures.dirs_from_env(BC2CPP_WORLD_ROOT) + [conversion_sigs].compact
  if (sig_loaded = RbsSignatures.load(sig_dirs, display_root: sig_root))
    sig_owners = registry.values.flatten.map(&:owner).uniq
    sig_class_annotations = ClassAnnotations.extract(ireps, registry, sig_owners)
    sig_element_annotations = ElementAnnotations.extract(ireps, registry, sig_owners)
    sig_comment_class_args = sig_class_annotations.transform_values { |ann| ann.args.dup } # RBS_CHECKED_PARAMS
    sig_applied = RbsSignatures.apply(sig_loaded, ireps, registry, annotations, sig_class_annotations,
                                      sig_element_annotations, class_decls: class_decls)
    # RBS_BLOCK_PARAM_HINT: the declared block types, read by block_fallback_rbs_param_class.
    CodeGen.rbs_block_signatures = sig_applied.ir_block_signatures
    # DECLARED_RETURN_CHECK: return declarations every body is checked against.
    CodeGen.declared_returns = DeclaredReturns.from_signatures(sig_loaded, ireps, registry)
    CodeGen.declared_return_root = sig_root
    # DECLARED_RETURN_GUARD: a runtime-checked declaration (%a{bc2cpp:hint}) is a fact only because its compiled body
    # checks every return, and one no body can carry is an error.
    CodeGen.declared_return_hint_refusals = DeclaredReturns.hint_refusals(sig_loaded, ireps, registry)
    # BLOCK_RETURNS: `[T] ... { ... -> T } -> T` and `{ ... } -> self` declarations, checked with them.
    CodeGen.block_returns = BlockReturns.from_signatures(sig_loaded)
    warn '== signature files (RBS_SIGNATURES) =='
    sig_loaded.files.each { |f| warn "  SIG_FILE #{f}" }
    sig_applied.diagnostics.each { |d| warn "  #{d.file}:#{d.line}:#{d.col}: #{d.severity}: #{d.message} [#{d.code}]" }
    if sig_applied.diagnostics.any? { |d| d.severity == 'error' } && !ENV['BC2CPP_TYPE_FACTS'].to_s.then { |v| !v.empty? }
      abort "\n[bc2cpp] RBS_SIGNATURES: #{sig_applied.diagnostics.count { |d| d.severity == 'error' }} unusable signature(s) (see above)."
    end
  end
  warn ''
  warn '== magic-comment annotations (# bc2cpp: (T, ...) -> T) =='
  if annotations.empty?
    warn '  (none found)'
  else
    annotations.each do |label, ann|
      d = registry.values.flatten.find { |md| md.irep == label }
      name = d ? "#{d.owner}##{d.name}" : label
      warn "  ANNOTATED  #{name}  (#{ann.args.inspect} -> #{ann.ret.inspect})"
    end
  end

  # INTEGER_CONST_EMBED_SUPPORT / ARRAY_RETURN_IVAR_HINT: foreign sources,
  # foreign method names and integer constants are computed before
  # IvarLayout.analyze (which embeds `@x = SOME_INT_CONST`) and ClassLayout's
  # probing pass (ARRAY_RETURN_PROOF needs foreign_methods). NATIVE_SRCS and
  # FOREIGN_RUBY_SRCS are required inputs (CLOSED_WORLD). Diagnostic consumers find
  # sections by header text, not position.
  foreign_ruby_srcs = Shellwords.split(ENV['FOREIGN_RUBY_SRCS'])
  foreign_methods = profile_call.call('foreign_method_names') { foreign_method_names(foreign_ruby_srcs) }
  # BLOCK_SELF: names an outside Ruby source this build does not compile may define (a body it cannot read).
  compiled_files = ireps.each_value.to_set { |irep| File.expand_path(irep.file.to_s) }
  CodeGen.block_self_unread_names =
    foreign_method_names(foreign_ruby_srcs.reject { |path| compiled_files.include?(File.expand_path(path)) })
  # BLOCK_SELF_WORLD: which blocks a rebinder may run under another self, and whether the world lets any
  # other Proc reach a rebinder. Every Ruby source of the closed world is read as bytecode: the outside ones this
  # build does not compile are compiled here for the analysis alone.
  # The Ruby sources this build does not compile, as bytecode. BlockSelfWorld and UniqueClassNames both read them.
  unread = (foreign_ruby_srcs + outside_ruby).map { |path| File.expand_path(path) }.uniq.sort
                                            .reject { |path| compiled_files.include?(path) }
  outside_ireps = {}
  outside_root = nil
  refusal = nil
  unless unread.empty?
    begin
      outside_ireps, outside_root = profile_call.call('CoreDefs.outside_compile') { CoreDefs.outside_compile(unread, symbol, out_dir) }
    rescue StandardError => e
      refusal = "an outside Ruby source does not compile (#{e.message.lines.first&.strip})"
    end
  end
  CodeGen.block_self_world = profile_call.call('BlockSelfWorld.analyze') do
    method_labels = {}
    CodeGen.block_self_bodies.each { |name, defs| defs.each { |d| method_labels[d.irep] = [d.owner, name] } }
    BlockSelfWorld.analyze(ireps: ireps, outside_ireps: outside_ireps, native_paths: (native_paths + outside_native).uniq,
                           method_labels: method_labels, superclass_of: superclass_of, root: repo_root, refusal: refusal)
  end
  closed_world.block_self_world = CodeGen.block_self_world
  warn "== block self world (ADR 0477): #{CodeGen.block_self_world.holds? ? 'holds' : "may rebind: #{CodeGen.block_self_world.why}"}; " \
       "#{CodeGen.block_self_world.sites.size} literal rebinder site(s), #{CodeGen.block_self_world.rebound.size} rebound block(s) =="
  CodeGen.block_self_world.failures.drop(1).each { |why| warn "  also: #{why}" }
  # UNIQUE_CLASS_NAME: set before RBS_CHECKED_PARAMS and the first ClassLayout pass, since every
  # trace_new_target caller reads it (and ClosedWorld#stable_constant_identity?, which BLOCK_RETURNS needs).
  UniqueClassNames.table = profile_call.call('UniqueClassNames.analyze') do
    UniqueClassNames.analyze(ireps, root_label, native_paths, foreign_ruby_srcs,
                             superclass_of: superclass_of, included: included_modules,
                             prepended: prepended_modules, unknown_mixins: unknown_mixins,
                             ruby_sources: refusal ? nil : { ireps: outside_ireps, root: outside_root })
  end
  UniqueClassNames.object_mixins = Array(included_modules['Object'])
  if (dump = ENV['BC2CPP_LEXICAL_DUMP']) # for scripts/bc2cpp checks of the constant lookup: the facts as JSON
    require 'json'
    facts = UniqueClassNames.lexical&.transform_values { |v| v.is_a?(Set) ? v.to_a : v }
    File.write(dump, JSON.generate(table: UniqueClassNames.table, lexical: facts, object_mixins: UniqueClassNames.object_mixins))
  end
  warn '== bare class names with one definition (UNIQUE_CLASS_NAME) =='
  UniqueClassNames.table.sort.each { |name, full| warn "  UNIQUE_CLASS  #{name}  (#{full})" }

  # LEXICAL_CONSTRUCT_RESOLUTION: the class/module names the closed world
  # DEFINES, so `lexically_resolve_construct_target` can resolve a bare
  # `Window.new` inside `class RPG2k` to RPG2k::Window (a fact about the
  # program) without that resolving to an admission (which stays with
  # compile_send's four live gates). Set next to UniqueClassNames because both
  # read the same CLASS/MODULE walk and must agree on what the bytecode defines.
  ConstructClassNames.table = profile_call.call('ConstructClassNames.analyze') do
    ConstructClassNames.analyze(ireps, root_label, UniqueClassNames.table.values)
  end
  warn "== defined class/module names (LEXICAL_CONSTRUCT_RESOLUTION): #{ConstructClassNames.table.size} =="

  # outside_world_tokens: its readers below only call include?, so the first call's Set is reused rather than
  # reloaded from ScanCache at each use.
  outside_tokens = nil
  # RBS_CHECKED_PARAMS: a class parameter type is kept only when every caller is proven to pass it.
  if sig_applied
    param_outside = RbsParamCheck.outside_call_names(native_paths, foreign_ruby_srcs, ireps.values.to_set(&:file))
    # The `new` / `super` sites of each initialize, from a CodeGen built only that far.
    param_constructors = CodeGen.new(ireps, registry, {}, {}, {}, {}, superclass_of, {}, {}, {}, {}, Set.new,
                                     foreign_methods, (outside_tokens ||= outside_world_tokens(native_paths + foreign_ruby_srcs)),
                                     native_name_sources, included_modules, prepended_modules, unknown_mixins,
                                     analysis_only: :constructor_sites, closed_world: closed_world,
                                     outside_ivar_names: outside_ivar_names(native_paths + foreign_ruby_srcs))
    param_diags, _trusted, param_guards = RbsParamCheck.check(sig_loaded, ireps, registry, sig_class_annotations,
                                                              comment_class_args: sig_comment_class_args, call_sites: call_sites,
                                                              outside_names: param_outside, constructor_entries: param_constructors,
                                                              superclass_of: superclass_of, display_root: sig_root, applied: sig_applied,
                                                              declared_returns: CodeGen.declared_returns)
    CodeGen.declared_params = DeclaredReturns.guard? ? RbsParamCheck.closed_union_params(param_guards, closed_world) : {}
    # DECLARED_KEYWORD_PARAM: a typed keyword is checked where its KARG writes it.
    CodeGen.declared_keywords = if DeclaredReturns.guard?
                                  RbsParamCheck.keyword_guards(sig_loaded, ireps, registry, superclass_of,
                                                               comment_class_args: sig_comment_class_args)
                                else {}
                                end
    # DECLARED_IVAR_GUARD: an `@x: T` declaration of Integer, Float, Symbol, a program or a native class is checked on
    # every store.
    CodeGen.declared_ivars = if DeclaredReturns.guard?
                               RbsParamCheck.closed_union_ivars(
                                 RbsParamCheck.ivar_guards(sig_loaded, superclass_of, closed_world: closed_world), closed_world
                               )
                             else {}
                             end
    CodeGen.declared_ivar_elements = DeclaredReturns.guard? ? CodeGen.declared_element_table(sig_applied) : {}
    CodeGen.declared_arg_elements = DeclaredReturns.guard? ? CodeGen.declared_arg_element_table(sig_applied) : {}
    CodeGen.declared_arg_records = DeclaredReturns.guard? ? CodeGen.declared_arg_record_table(sig_applied) : {}
    sig_applied.diagnostics.concat(param_diags)
    param_diags.each { |d| warn "  #{d.file}:#{d.line}:#{d.col}: #{d.severity}: #{d.message} [#{d.code}]" }
    # An unproven parameter type is not trusted, so its argument stays `any` (an mrb_value): it is reported, not fatal.
    unproven = param_diags.count { |d| d.severity == 'error' }
    warn "[bc2cpp] RBS_CHECKED_PARAMS: #{unproven} unproven parameter type(s) kept as any" if unproven.positive?
  end

  # CLOSED_WORLD_VALUE_CONSTANT: a single class-constructor assignment is a
  # guarded receiver hint, not an unconditional claim about the constant value.
  inferred_constant_classes = profile_call.call('single-assignment value constants') do
    infer_constructed_constant_classes(ireps, constant_assignment_sites, registry, container_constants, closed_world,
                                       native_name_sources: native_name_sources, included_modules: included_modules,
                                       prepended_modules: prepended_modules, unknown_mixins: unknown_mixins,
                                       class_decls: class_decls)
  end
  container_constants.merge!(inferred_constant_classes)
  warn "== single-assignment constructed constants (CLOSED_WORLD_VALUE_CONSTANT): #{inferred_constant_classes.size} =="
  inferred_constant_classes.sort.each { |name, klass| warn "  CONST_CLASS  #{name}  (#{klass})" }

  # The operator precondition both integer proofs share (IntegerConstantRanges.integer_ops_safe?): no Ruby
  # Integer#+ - * / == anywhere in the program.
  operators_safe = IntegerConstantRanges.integer_ops_safe?(registry, included_modules, prepended_modules, unknown_mixins)
  # INTEGER_CONSTANT_PROOF: a proven name lets GETCONST feed an unchecked mrb_fixnum, so the proof holds
  # only where the closed world shows every constant binding static, and its poison scan covers the closed world's
  # outside sources (the target's host, every linked gem) as well as NATIVE_SRCS and FOREIGN_RUBY_SRCS.
  # BYTECODE_CONSTANT_FACTS: the class, value and Fixnum interval of every constant binding, derived on the
  # bytecode IR. It decides the constant sets below: the Fixnum-admitted names, the folded values and the intervals.
  freeze_safe = DeclaredConstants.stock_method?('freeze', 'Integer', registry, included_modules, prepended_modules,
                                                unknown_mixins)
  # Frozen literal containers: a stock Array, Hash or String freeze answers its receiver too.
  freeze_classes = %w[Array Hash String].select do |klass|
    DeclaredConstants.stock_method?('freeze', klass, registry, included_modules, prepended_modules, unknown_mixins)
  end.to_set
  constant_facts = profile_call.call('BytecodeIR::ConstantFacts.analyze') do
    BytecodeIR::ConstantFacts.analyze(
      ireps, sites: constant_assignment_sites,
             poisoned: IntegerConstants.native_defined_const_names((native_paths + outside_native).uniq) |
                       IntegerConstants.foreign_const_names((foreign_ruby_srcs + outside_ruby).uniq),
             operators_safe: operators_safe, freeze_safe: freeze_safe, freeze_classes: freeze_classes.map(&:to_sym).to_set
    )
  end
  # Report only (CLASS_INTEGER_PROOF): the class rows get their own run, whose poison leaves out the foreign literal
  # definitions and the bit-operator definitions the IR already binds (IntegerConstants.foreign_class_poison). The value
  # run above keeps foreign_const_names, so codegen reads only what it read before.
  ir_paths = ireps.each_value.filter_map { |irep| irep.file && File.expand_path(irep.file) }.to_set
  # HASH_LOOKUP (report only, class run): Hash#[] must be stock, no non-core native `[]` on a Hash ancestor (an
  # unresolved owner refuses, as CallFacts reads owners), and no instance singleton (the merge proof's gate). Integer
  # keys need no eql?/hash proof: mruby hashes and compares a fixnum key without dispatch (3rd/mruby/src/hash.c).
  hash_ancestors = CoreHierarchySigs.ancestors('Hash')
  aref_regs, aref_opaque = NativeExpressionDevirt.class_registrations(native_name_sources.values.flatten.uniq)
  aref_owners = aref_regs.to_h.fetch('[]', []).reject { |e| e[:path].match?(ClosedWorld::NATIVE_CORE) }
                         .map { |e| e[:owner]&.fetch(:class_name, nil) } + aref_opaque.to_h.fetch('[]', [])
  hash_lookup_safe = DeclaredConstants.stock_method?('[]', 'Hash', registry, included_modules, prepended_modules,
                                                    unknown_mixins) &&
                     aref_owners.none? { |owner| owner.nil? || hash_ancestors.include?(owner) } &&
                     closed_world.exact_instances_singleton_free?
  class_facts = profile_call.call('BytecodeIR::ConstantFacts.analyze (class)') do
    BytecodeIR::ConstantFacts.analyze(
      ireps, sites: constant_assignment_sites,
             poisoned: IntegerConstants.native_defined_const_names((native_paths + outside_native).uniq) |
                       IntegerConstants.foreign_class_poison((foreign_ruby_srcs + outside_ruby).uniq, ir_paths),
             operators_safe: operators_safe, freeze_safe: freeze_safe, freeze_classes: freeze_classes.map(&:to_sym).to_set,
             hash_lookup_safe: hash_lookup_safe,
             lookup_poisoned: IntegerConstants.native_defined_const_names((native_paths + outside_native).uniq) |
                              IntegerConstants.foreign_const_names((foreign_ruby_srcs + outside_ruby).uniq)
    )
  end
  # CONST_RESOLVE: the constant names the class-body compile resolves against. The bytecode IR's constant table alone (every
  # SETCONST binding, as BytecodeIR::ConstantFacts groups them). The desktop bytecode build evaluates the rest exactly.
  # Class and module definitions bind their name too; the constant table records SETCONST bindings only.
  defined_names = ireps.each_value.flat_map do |irep|
    BytecodeIR.for(irep).each_source.filter_map { |insn, _| insn.sym.to_s if %i[CLASS MODULE].include?(insn.op) }
  end
  # Names the native sources define (mrb_define_class / mrb_define_const ...) are bindings too, imported the same way.
  native_names = IntegerConstants.native_defined_const_names((native_paths + outside_native).uniq)
  known_names = constant_facts.groups.keys.map(&:to_s) | defined_names | native_names.to_a
  # bc2cpp-self: the program is loaded (required by name) after every gem has run its own mrblib, so the constants those Ruby
  # sources bind (ENV, Regexp, the generated prism and rbs nodes) exist before a class body reads them. A game build runs
  # its compiled gems' units among the others', where that order is not fixed: it keeps the narrower set. The optcarrot
  # probe's benchmark is run from main() after mrb_open, so it is ordered like bc2cpp-self.
  if ENV['BC2CPP_BUILD_NAME'] == 'bc2cpp-self' || BC2CPP_PROBE_BUILDS.key?(ENV['BC2CPP_BUILD_NAME'])
    known_names |= IntegerConstants.foreign_const_names((foreign_ruby_srcs + outside_ruby).uniq).to_a
  end
  CodeGen.known_const_names = known_names.to_set
  CodeGen.const_unresolved = []
  integer_constants =
    if closed_world.constants_static?
      constant_facts.fixnum_names
    else
      warn "== INTEGER_CONSTANT_PROOF off: constant bindings are not static (#{closed_world.global_refusal || 'dynamic constant mutation'}) =="
      Set.new
    end
  outside_bound = IntegerConstants.native_defined_const_names(native_paths) |
                  IntegerConstants.foreign_const_names(foreign_ruby_srcs)
  # PROMOTE_PROOF: the TC1011 verdict DECLARED_CONSTANT_CHECK would give each constant of a candidate directory if it
  # were declared (scripts/bc2cpp/promote_candidates.rb --proofs). Read before the declared containers below are merged,
  # as the check itself reads them. Only the verdict file is written; the program's own diagnostics are unchanged.
  if (candidate_dir = ENV['BC2CPP_CONSTANT_PROOF_CANDIDATES']) && !candidate_dir.empty?
    proof_out = ENV['BC2CPP_CONSTANT_PROOF_OUT'].to_s
    abort 'bc2cpp: BC2CPP_CONSTANT_PROOF_CANDIDATES needs BC2CPP_CONSTANT_PROOF_OUT' if proof_out.empty?

    require 'json'
    candidate_files = Dir.glob(File.join(candidate_dir, '**', '*.rbs')).sort
    verdicts = DeclaredConstants.verdicts(
      DeclaredConstants.load(candidate_files, candidate_dir, registry.values.flatten.map(&:owner).to_set),
      ireps, registry, constant_assignment_sites, outside_bound, container_constants, candidate_dir,
      plus_safe: DeclaredConstants.array_sum_safe?(registry, superclass_of, prepended_modules, unknown_mixins),
      range_safe: DeclaredConstants.range_to_a_safe?(registry, included_modules, prepended_modules, unknown_mixins)
    )
    File.write(proof_out, "#{JSON.pretty_generate('version' => 1, 'candidates' => File.basename(File.expand_path(candidate_dir)),
                                                  'verdicts' => verdicts)}\n")
    warn "== PROMOTE_PROOF: #{verdicts.size} candidate constant(s) -> #{proof_out} =="
  end
  # DECLARED_CONSTANT_CHECK: RBS constant declarations, checked at every assignment, add the facts the two
  # constant proofs give (INTEGER_CONSTANT_PROOF, CONST_CONTAINER).
  if sig_loaded
    declared_constants = DeclaredConstants.check(
      DeclaredConstants.load(sig_loaded.files, sig_root, registry.values.flatten.map(&:owner).to_set),
      ireps, registry, constant_assignment_sites, integer_constants, outside_bound, container_constants, sig_root,
      plus_safe: DeclaredConstants.array_sum_safe?(registry, superclass_of, prepended_modules, unknown_mixins),
      range_safe: DeclaredConstants.range_to_a_safe?(registry, included_modules, prepended_modules, unknown_mixins)
    )
    integer_constants |= declared_constants.integer_names
    # The registry and LEXICAL_CONST qualify scopes separately; a key is used only where both name the same SETCONST.
    lexical_sites = LexicalConsts.analyze(ireps, static: true).site_keys
    integer_constant_keys = declared_constants.integer_keys.select { |key, insn| lexical_sites[insn] == key }.keys.to_set
    declared_constants.containers.each { |name, klass| container_constants[name] ||= klass }
    sig_applied.ir_const_elements = declared_constants.elements if sig_applied
    DeclaredConstants.report(declared_constants, sig_applied,
                             abort_on_error: !ENV['BC2CPP_TYPE_FACTS'].to_s.then { |v| !v.empty? })
  end
  warn "== integer-valued constants (BYTECODE_CONSTANT_FACTS) =="
  if integer_constants.empty?
    warn '  (none)'
  else
    integer_constants.sort.each { |n| warn "  CONST #{n}" }
  end

  # The values of the admitted names, folded at GETCONST/GETMCNST (CodeGen.integer_constant_values). A name with a write that
  # may not run is never folded: its read may raise NameError (CONST_CONDITIONAL).
  integer_constant_values = ConstConditional.names(ireps).then do |conditional|
    constant_facts.values.select { |name, _| integer_constants.include?(name) && !conditional.include?(name.to_s) }
  end
  profile_phase.call('global facts + annotations')
  warn "== integer constant literal values (BYTECODE_CONSTANT_FACTS): #{integer_constant_values.size} of #{integer_constants.size} =="
  integer_constant_values.sort.each { |n, v| warn "  CONST #{n} = #{v}" }
  warn "== BYTECODE_CONSTANT_FACTS: #{constant_facts.paths.size} paths, #{constant_facts.groups.size} names =="
  constant_facts.paths.sort.each do |path, fact|
    warn "  IR_CONST #{path} #{BytecodeIR::ConstantFacts.report_fields(fact).join(' ')}"
  end
  constant_facts.groups.sort.each do |name, fact|
    warn "  IR_GROUP #{name} #{BytecodeIR::ConstantFacts.report_fields(fact).join(' ')}"
  end

  # RECORD_HASH_PROOF: needs the same outside-source picture as
  # IntegerConstants and the closed world, which sees every writer.
  # The trusted tier classifies a writer with the tripwire-backed Array scan
  # the block recognizers already rely on; the default consumer tier is strict.
  record_hash = profile_call.call('RecordHash.analyze') do
    RecordHash.analyze(ireps, registry, native_paths: native_paths, foreign_paths: foreign_ruby_srcs,
                                        closed_world: closed_world,
                                        outside_tokens: (outside_tokens ||= outside_world_tokens(native_paths + foreign_ruby_srcs)),
                                        trusted: ->(irep, idx, reg) { proven_array_source_scan(irep, idx, reg, registry) == 'Array' })
  end
  RecordHash.table = record_hash.table
  RecordHash.readers = record_hash.readers
  warn '== record hash slots (RECORD_HASH_PROOF) =='
  warn "  global refusal: #{record_hash.global_refusal}" if record_hash.global_refusal
  record_hash.slots.sort.each do |name, slot|
    arrays = slot.keys.count { |_, t| t[:strict] == Set['Array'] }
    trusted = slot.keys.count { |_, t| t[:trusted] == Set['Array'] }
    warn "  RECORD_HASH  @#{name}  (#{slot.literals} literal#{'s' unless slot.literals == 1}, #{slot.keys.size} keys, " \
         "#{slot.reads} reads, #{slot.stores} stores; non-nil Array keys: #{arrays} strict, #{trusted} trusted)"
  end
  record_hash.refused.sort.each { |name, why| warn "  RECORD_HASH_REFUSED  @#{name}  (#{why})" }
  warn ''
  # RBS_RECORD_TYPES: checked record declarations join the RECORD_HASH_PROOF table.
  if sig_loaded
    RbsRecordTypes.drive(sig_loaded.files, sig_applied.diagnostics, ireps, registry, display_root: sig_root,
                         closed_world: closed_world, native_paths: native_paths, foreign_paths: foreign_ruby_srcs,
                         superclass_of: superclass_of, container_constants: container_constants)
  end

  # FIXNUM_NIL_DECLARATION: a reviewed "Owner#@ivar" list for the nullable
  # embedding (NILABLE_EMBED_SUPPORT). Opt-in per field, never inferred --
  # see IvarLayout's own comment for the Array-concatenation hole that makes
  # inference unsound. Passed to BOTH IvarLayout passes below.
  fixnum_nil_ivars = ENV['FIXNUM_NIL_IVARS'].to_s
  unless fixnum_nil_ivars.empty?
    warn ''
    warn "== nullable Integer-or-nil ivars declared (FIXNUM_NIL_DECLARATION): #{fixnum_nil_ivars} =="
  end

  # FIXNUM_RETURN_IVAR_HINT: Level 0 IvarLayout (no FIXNUM_RETURN_PROOF evidence).
  # The `== ivar embedding ==` diagnostic is printed later from the final
  # (Level 2) table, so this call is silent.
  ivar_layout = profile_call.call('IvarLayout.analyze initial') do
    IvarLayout.analyze(ireps, registry, arg_types, annotations, integer_constants, nil,
                       fixnum_nil_ivars)
  end
  profile_phase.call('initial ivar layout')

  # Emission controls can also affect embedding probes in CodeGen.new. Give
  # each variant its own inference state, sharing only the immutable input setup.
  if shared_units && SharedGeneration.emission_variants?(shared_units)
    SharedGeneration.fork_units(shared_units, shared_prefix, shared_stderr, [symbol, out_dir])
    shared_units = nil
    symbol = ENV['OUT_SYMBOL'] || File.basename(srcs.first, '.rb').gsub(/[^a-zA-Z0-9_]/, '_')
    out_dir = ENV['OUT_DIR'] || File.dirname(srcs.first)
    profile_reset.call
  end

  if type_check_variants
    TypeCheckVariants.fork_variants(type_check_variants)
    # A child's phase timings exclude time spent waiting for earlier variants.
    profile_reset.call
  end

  known_owners = registry.values.flatten.map(&:owner).uniq
  class_annotations = sig_class_annotations || profile_call.call('ClassAnnotations.extract') do
    ClassAnnotations.extract(ireps, registry, known_owners)
  end
  warn ''
  warn '== magic-comment class annotations (# bc2cpp: (ClassName, ...)) =='
  if class_annotations.empty?
    warn '  (none found)'
  else
    class_annotations.each do |label, ann|
      d = registry.values.flatten.find { |md| md.irep == label }
      name = d ? "#{d.owner}##{d.name}" : label
      warn "  CLASS_ANNOTATED  #{name}  (#{ann.args.inspect})"
    end
  end

  warn ''
  warn '== known constant value classes (whole program) =='
  if container_constants.empty?
    warn '  (none)'
  else
    container_constants.sort.each { |name, cls| warn "  CONST_HINT  #{name}  (#{cls})" }
  end

  # ANNOTATED_ARRAY_RETURN_THREADING: CodeGen#annotated_array_return's MONO-keyed
  # lookup, as a lambda because CodeGen does not exist yet at this point.
  annotated_array_return = lambda do |name|
    defs = registry[name]
    next false unless defs && defs.size == 1 && defs.first.irep

    annotations[defs.first.irep]&.ret == :array
  end
  # ANY_OPAQUE_SUPPORT: owner -> {ivar => :any | :opaque}, filled by
  # ClassLayout.analyze (see `poison_reason`) and reported as extra breakdowns of
  # the same candidate list.
  # FIXNUM_RETURN_PROOF / ARRAY_RETURN_PROOF: the foreign poison set, computed
  # here because the probing pass below needs ARRAY_RETURN_PROOF.

  # ---------------------------------------------------------------------------
  # ARRAY_RETURN_IVAR_HINT: ClassLayout and ARRAY_RETURN_PROOF depend on each
  # other (compute_array_return_names reads ClassLayout through
  # trace_new_target's GETIV terminal, and ClassLayout's SETIV arm consumes the
  # proof). Naively that admits circular facts:
  #
  #     def initialize; @queue = turn_order; end
  #     def turn_order; @queue; end          # @queue is really nil
  #
  # Stratified: Level 0 = ClassLayout without the proof; Level 1 =
  # ARRAY_RETURN_PROOF against Level 0; Level 2 = ClassLayout with Level 1. Each
  # level uses only the level below, so derivations are well-founded (here
  # @queue stays UNKNOWN). Level 1 is sound given Level 0 (its argument only
  # assumes the ClassLayout facts are true), and Level 2 only adds evidence;
  # disagreeing sites still poison. Monotone: the new evidence only turns
  # UNKNOWN into 'Array', so Level 2 is a superset of Level 0, and everything
  # downstream uses Level 2.
  # Not iterated to a joint fixpoint: sound but a bigger change; stopping early
  # proves less. The real CodeGen still recomputes ARRAY_RETURN_PROOF against
  # Level 2.
  # ---------------------------------------------------------------------------
  class_layout_probe = profile_call.call('ClassLayout.analyze probe') do
    ClassLayout.known(
      ClassLayout.analyze(ireps, registry, class_annotations, container_constants, annotated_array_return,
                          module_body_ivar_labels: module_body_ivar_labels)
    )
  end
  # Built just far enough to answer array_return_names (see CodeGen#initialize's
  # `analysis_only`); the inputs it is not given are never read by
  # compute_array_return_names.
  require_relative 'compiled_gems'
  # BC2CPP_SELF_REGISTERING: a caller that compiles another program and installs its own registrations
  # (tools/optcarrot_probe/compiled_run.rb) sets it; an engine build registers each owner on its own.
  CodeGen.engine_registrations = true unless ENV['BC2CPP_SELF_REGISTERING'] == '1'
  CodeGen.core_compare = profile_call.call('CoreCompare.verified') do
    CoreCompare.verified(foreign_ruby_srcs | core_mrbgem_mrblib_srcs(BC2CPP_WORLD_ROOT), native_name_sources)
  end
  warn "== Comparable comparison operators verified against the build's sources (CORE_COMPARE): #{CodeGen.core_compare.to_a.sort.join(', ')} =="
  return_names_probe = profile_call.call('CodeGen.new probe') do
    CodeGen.new(ireps, registry, ivar_layout, class_layout_probe, class_annotations,
                annotations, superclass_of, {}, {}, container_constants, {},
                Set.new, foreign_methods, nil, nil,
                analysis_only: true,
                native_expression_devirt: native_expression_devirt,
                native_registered_expressions: native_registered_expressions)
  end
  array_return_probe = profile_call.call('CodeGen.array_return_names probe') { return_names_probe.array_return_names }
  # RETCLASS_SELF_CALL_SUPPORT: from the same Level-0 probe as
  # array_return_probe (see ClassLayout.analyze's `ret_class_proof`).
  class_poison_reason = {}
  # IVAR_POISON_CAUSES: the stores ClassLayout read, kept to classify the unresolved ones after the fixed point.
  ivar_store_log = {}
  class_layout_raw = profile_call.call('ClassLayout.analyze final') do
    ClassLayout.analyze(ireps, registry, class_annotations, container_constants,
                        annotated_array_return, poison_reason: class_poison_reason, store_log: ivar_store_log,
                        array_ret_proof: ->(n) { array_return_probe.include?(n) },
                        ret_class_proof: ->(n, o) { return_names_probe.class_return_for_self_call(n, o) },
                        module_body_ivar_labels: module_body_ivar_labels)
  end
  class_layout = ClassLayout.known(class_layout_raw)
  # RBS_SIGNATURES: a declared ivar class fills an ivar the analysis left unknown (guarded hint, like CLASS_HINT); an
  # inferred class is kept and a disagreement is a contradiction in the type check.
  RbsSignatures.seed_table(class_layout, sig_applied.ivar_classes) if sig_applied
  # SUBTREE_DISPATCH: "C or a descendant" receiver facts, read only by the send devirtualization.
  CodeGen.subtree_facts = nil
  if SubtreeFacts.enabled?
    subtree_labels = {}
    registry.each_value { |defs| defs.each { |d| subtree_labels[d.irep] = "#{d.owner}##{d.name}" if d.irep } }
    CodeGen.subtree_facts = SubtreeFacts.build(raw: class_layout_raw, store_log: ivar_store_log, world: closed_world,
                                               exact_layout: class_layout, applied: sig_applied, labels: subtree_labels)
    warn ''
    warn "== subtree receiver facts (SUBTREE_DISPATCH, ADR 0453): #{CodeGen.subtree_facts.sources.size} =="
    CodeGen.subtree_facts.sources.each { |line| warn "  SUBTREE_FACT #{line}" }
  end
  profile_phase.call('class layout fixed-point passes')
  # Step 6c-bis: the same call-site inference ArgTypes does, for the class-name
  # lattice. Its only consumer is RBS_SEED_CONTRADICTION below -- a class
  # annotation is otherwise consumed purely as a SEED into ClassLayout above, so
  # a wrong one silently becomes the fact it seeded. This is deliberately NOT
  # fed back into ClassLayout or IvarLayout: those are fixed points whose
  # order-independence argument must not grow a new input.
  owner_of_registry = {}
  registry.each_value { |defs| defs.each { |d| owner_of_registry[d.irep] = d.owner if d.irep } }
  class_arg_types = profile_call.call('ClassArgTypes.analyze') do
    ClassArgTypes.analyze(ireps, registry, owner_of_registry, class_layout, container_constants,
                          call_sites: call_sites)
  end
  warn ''
  warn '== call-site CLASS inference (MONO names only) =='
  if class_arg_types.empty?
    warn '  (none)'
  else
    class_arg_types.sort.each do |name, classes|
      classes.each_with_index do |c, i|
        next unless c

        warn "  CARG  :#{name}, position #{i + 1}  (#{c})"
      end
    end
  end
  warn ''
  warn '== known-ivar-class hints (devirtualization only, never embedded) =='
  if class_layout.empty?
    warn '  (none)'
  else
    class_layout.each do |klass, ivars|
      ivars.each { |name, cls| warn "  CLASS_HINT  #{klass}#@#{name}  (#{cls})" }
    end
  end

  class_layout_unknowns = ClassLayout.unknowns(class_layout_raw)
  warn ''
  warn '== ivar-class candidates (real SETIV evidence found, but poisoned to unknown) =='
  if class_layout_unknowns.empty?
    warn '  (none)'
  else
    class_layout_unknowns.sort.each { |n| warn "  CLASS_CANDIDATE  #{n}" }
  end

  # ANY_OPAQUE_SUPPORT: :any = two traced sites disagree (not worth annotating);
  # :opaque = some site could not be traced (an annotation candidate).
  warn ''
  warn '== ivar-class candidates split: ANY (proven heterogeneous, not fixable) =='
  any = ClassLayout.unknowns_by_reason(class_layout_raw, class_poison_reason, :any)
  if any.empty?
    warn '  (none)'
  else
    any.sort.each { |n| warn "  CLASS_CANDIDATE_ANY  #{n}" }
  end

  warn ''
  warn '== ivar-class candidates split: OPAQUE (unresolved, may be fixable) =='
  opaque = ClassLayout.unknowns_by_reason(class_layout_raw, class_poison_reason, :opaque)
  if opaque.empty?
    warn '  (none)'
  else
    opaque.sort.each { |n| warn "  CLASS_CANDIDATE_OPAQUE  #{n}" }
  end

  # IVAR_POISON_CAUSES: the same OPAQUE list bucketed by what the unresolved stores are.
  warn ''
  warn '== ivar-class OPAQUE causes (an ivar counts once, in its first bucket; atoms count it once each) =='
  poison_lines, poison_buckets = IvarPoisonCauses.report(ivar_store_log, opaque, registry)
  poison_lines.each { |l| warn l }
  if ENV['BC2CPP_IVAR_POISON_REPORT']
    File.write(ENV['BC2CPP_IVAR_POISON_REPORT'],
               "#{poison_buckets.flat_map { |bucket, names| names.map { |n| "#{bucket}\t#{n}" } }.join("\n")}\n")
  end

  # ELEMENT_CLASS_SUPPORT: after ClassLayout (only proven-Array ivars are swept)
  # and ClassAnnotations (argument class hints are terminals).
  element_annotations = sig_element_annotations || profile_call.call('ElementAnnotations.extract') do
    ElementAnnotations.extract(ireps, registry, known_owners)
  end
  warn ''
  warn '== magic-comment element annotations (# bc2cpp: ... -> Array<Klass> / -> Klass) =='
  if element_annotations.empty?
    warn '  (none found)'
  else
    element_annotations.each do |label, ann|
      d = registry.values.flatten.find { |md| md.irep == label }
      name = d ? "#{d.owner}##{d.name}" : label
      claim = ann.element ? "Array<#{ann.element}>" : ann.ret_class
      warn "  ELEM_ANNOTATED  #{name}  (-> #{claim})"
    end
  end

  # ANY_OPAQUE_SUPPORT: as class_poison_reason.
  element_poison_reason = {}
  # ELEMENT_SIGNATURE_CHECK: the classes traced sites wrote, checked against `@x: Array[C]` seeds below.
  element_site_classes = {}
  element_raw = profile_call.call('ArrayElementLayout.analyze') do
    ArrayElementLayout.analyze(ireps, registry, class_layout, class_annotations,
                               element_annotations, superclass_of,
                               poison_reason: element_poison_reason, site_classes: element_site_classes,
                               closed_world: closed_world, included_modules: included_modules,
                               prepended_modules: prepended_modules, unknown_mixins: unknown_mixins)
  end
  element_layout = ArrayElementLayout.known(element_raw)
  RbsSignatures.seed_table(element_layout, sig_applied.ivar_elements) if sig_applied
  warn ''
  warn '== known-array-element-class hints (guarded devirtualization only) =='
  if element_layout.empty?
    warn '  (none)'
  else
    element_layout.each do |klass, ivars|
      ivars.each { |name, cls| warn "  ELEM_HINT  #{klass}#@#{name}  (Array<#{cls}>)" }
    end
  end

  # PRIMITIVE_ELEMENT_SUPPORT: ivars whose elements are primitive tags;
  # informational, excluded from element_layout/ELEM_HINT (see
  # ArrayElementLayout.primitives).
  element_primitives = ArrayElementLayout.primitives(element_raw)
  warn ''
  warn '== known-array-element PRIMITIVE hints (informational only, never embedded) =='
  if element_primitives.empty?
    warn '  (none)'
  else
    element_primitives.each do |klass, ivars|
      ivars.each { |name, cls| warn "  ELEM_HINT_PRIMITIVE  #{klass}#@#{name}  (Array<#{cls}>)" }
    end
  end

  element_unknowns = ArrayElementLayout.unknowns(element_raw)
  warn ''
  warn '== array-element candidates (proven-Array ivar, element class poisoned to unknown) =='
  if element_unknowns.empty?
    warn '  (none)'
  else
    element_unknowns.each { |n| warn "  ELEM_CANDIDATE  #{n}" }
  end

  warn ''
  warn '== array-element candidates split: ANY (proven heterogeneous, not fixable) =='
  elem_any = ArrayElementLayout.unknowns_by_reason(element_raw, element_poison_reason, :any)
  if elem_any.empty?
    warn '  (none)'
  else
    elem_any.sort.each { |n| warn "  ELEM_CANDIDATE_ANY  #{n}" }
  end

  warn ''
  warn '== array-element candidates split: OPAQUE (unresolved, may be fixable) =='
  elem_opaque = ArrayElementLayout.unknowns_by_reason(element_raw, element_poison_reason, :opaque)
  if elem_opaque.empty?
    warn '  (none)'
  else
    elem_opaque.sort.each { |n| warn "  ELEM_CANDIDATE_OPAQUE  #{n}" }
  end

  # HASH_ELEMENT_SUPPORT: after ArrayElementLayout, so values chained through a
  # known-element array resolve (see HashElementLayout.analyze).
  # ANY_OPAQUE_SUPPORT: as class_poison_reason.
  hash_poison_reason = {}
  hash_element_site_classes = {}
  hash_element_raw = profile_call.call('HashElementLayout.analyze') do
    HashElementLayout.analyze(ireps, registry, class_layout, class_annotations,
                              element_annotations, element_raw, superclass_of,
                              poison_reason: hash_poison_reason, site_classes: hash_element_site_classes,
                              closed_world: closed_world, included_modules: included_modules,
                              prepended_modules: prepended_modules, unknown_mixins: unknown_mixins)
  end
  hash_element_layout = HashElementLayout.known(hash_element_raw)
  RbsSignatures.seed_table(hash_element_layout, sig_applied.ivar_hash_elements) if sig_applied
  profile_phase.call('array/hash element layouts')
  warn ''
  warn '== known-hash-element-class hints (guarded devirtualization only) =='
  if hash_element_layout.empty?
    warn '  (none)'
  else
    hash_element_layout.each do |klass, ivars|
      ivars.each { |name, cls| warn "  HASH_ELEM_HINT  #{klass}#@#{name}  (Hash<#{cls}>)" }
    end
  end

  # PRIMITIVE_ELEMENT_SUPPORT: as element_primitives.
  hash_element_primitives = HashElementLayout.primitives(hash_element_raw)
  warn ''
  warn '== known-hash-element PRIMITIVE hints (informational only, never embedded) =='
  if hash_element_primitives.empty?
    warn '  (none)'
  else
    hash_element_primitives.each do |klass, ivars|
      ivars.each { |name, cls| warn "  HASH_ELEM_HINT_PRIMITIVE  #{klass}#@#{name}  (Hash<#{cls}>)" }
    end
  end

  hash_element_unknowns = HashElementLayout.unknowns(hash_element_raw)
  warn ''
  warn '== hash-element candidates (proven-Hash ivar, value class poisoned to unknown) =='
  if hash_element_unknowns.empty?
    warn '  (none)'
  else
    hash_element_unknowns.each { |n| warn "  HASH_ELEM_CANDIDATE  #{n}" }
  end

  warn ''
  warn '== hash-element candidates split: ANY (proven heterogeneous, not fixable) =='
  hash_any = HashElementLayout.unknowns_by_reason(hash_element_raw, hash_poison_reason, :any)
  if hash_any.empty?
    warn '  (none)'
  else
    hash_any.sort.each { |n| warn "  HASH_ELEM_CANDIDATE_ANY  #{n}" }
  end

  warn ''
  warn '== hash-element candidates split: OPAQUE (unresolved, may be fixable) =='
  hash_opaque = HashElementLayout.unknowns_by_reason(hash_element_raw, hash_poison_reason, :opaque)
  if hash_opaque.empty?
    warn '  (none)'
  else
    hash_opaque.sort.each { |n| warn "  HASH_ELEM_CANDIDATE_OPAQUE  #{n}" }
  end

  candidates = report_annotation_candidates(ireps, registry, arg_types, annotations)
  warn ''
  warn '== annotation candidates (opaque incoming argument, unresolved) =='
  if candidates.empty?
    warn '  (none)'
  else
    candidates.each do |c|
      target = c[:ivar] ? "-> @#{c[:ivar]}" : "-> (used in #{c[:via]})"
      warn "  CANDIDATE  #{c[:owner]}##{c[:name]}, arg #{c[:pos]}/#{c[:mand]} #{target}"
    end
  end

  # `annotations` also drives NATIVE_ARGS (native_arg_types).
  # FIXNUM_RETURN_PROOF / ENTRY_ARG_CALLSITE_PROOF: every identifier token of the
  # outside native and Ruby sources (see outside_world_tokens).
  outside_tokens ||= outside_world_tokens(native_paths + foreign_ruby_srcs)
  # NUMERIC_OPERAND_PROOF: the same two outside inputs, as ivar names they spell
  # and operators they define on NilClass.
  outside_ivars = outside_ivar_names(native_paths + foreign_ruby_srcs)
    # A core mrbgem the build does not link never runs, so its Ruby cannot spell a scoped name: FOREIGN_RUBY_SRCS globs
    # every 3rd/mruby/mrbgems mrblib (mruby-benchmark's Report spells @width), and that spelling would drop a scope
    # for nothing. Every other foreign file still counts.
    gems_dir = File.join(BC2CPP_WORLD_ROOT, '3rd/mruby/mrbgems/')
    linked_ruby = foreign_ruby_srcs.reject do |path|
      full = File.expand_path(path)
      full.start_with?(gems_dir) && !build_gems.key?(full.delete_prefix(gems_dir).split('/').first)
    end
    native_ivar_scopes, refusal = NativeIvarScopes.analyze(native_paths + outside_native, linked_ruby + outside_ruby)
    warn "== native ivar scopes (ADR 0332): #{refusal || native_ivar_scopes.inspect} =="
    # OUTSIDE_RUBY_IVAR_SCOPES: a name only foreign Ruby spells, and only inside instance methods of known classes,
    # poisons just those classes' families rather than every class (outside_ruby_ivar_scopes.rb).
    _, ruby_scoped = OutsideRubyIvarScopes.analyze(foreign_ruby_srcs)
    native_spelled = outside_ivar_names(native_paths)
    ruby_scopes = ruby_scoped.reject { |name, _| native_spelled.include?(name) || native_ivar_scopes.key?(name) }
                             .select { |name, _| outside_ivars.include?(name) }.transform_values(&:sort)
    native_ivar_scopes = native_ivar_scopes.merge(ruby_scopes)
    warn "== outside Ruby ivar scopes: #{ruby_scopes.sort.to_h.inspect} =="
  # NIL_NATIVE_ANSWERS: per native registration owner, not per file (a file defining nil.to_r and Rational#+).
  nil_native = NativeOwnerMap.nil_native_answers(CodeGen::NATIVE_OWNER_MAP_CACHE[native_paths] ||= NativeOwnerMap.build(native_paths))
  warn "== nil native answers: #{nil_native.reason || nil_native.names.select { |n| n.match?(/\A[^A-Za-z_]/) }.sort.join(' ')} =="
  outside_consts = IntegerConstants.native_defined_const_names(native_paths) |
                       IntegerConstants.foreign_const_names(foreign_ruby_srcs)
  warn ''
  # BC2CPP_SELF_REGISTERING: same guard as for the probing CodeGen above.
  CodeGen.engine_registrations = true unless ENV['BC2CPP_SELF_REGISTERING'] == '1'
  CodeGen.stable_class_constants = profile_call.call('StableClassConstants.analyze') do
    ruby = StableClassConstants.analyze(ireps, native_paths, foreign_ruby_srcs, root_label)
    # ROM_CLASS_CELLS (codegen_const_tables.rb): a stable class constant's one path, which its cell is. Set in the block,
    # since BC2CPP_MAIN is at mrbc's local variable limit.
    CodeGen.stable_class_paths = ProgramClassSlots.cells? && root_label ? StableClassConstants.paths(ireps, ruby, root_label) : {}
    ruby | StableClassConstants.analyze_native(ireps, native_paths, foreign_ruby_srcs)
  end
  warn "== stable class constants (CONST_SITE_CACHE): #{CodeGen.stable_class_constants.size} =="
  CodeGen.stable_value_constants = profile_call.call('StableValueConstants.analyze') do
    StableValueConstants.analyze(ireps, native_paths, foreign_ruby_srcs)
  end
  warn "== stable value constants (CONST_VALUE_CACHE): #{CodeGen.stable_value_constants.size} =="
  CodeGen.stable_value_constants.sort.each { |n| warn "  STABLE_VALUE #{n}" }
  CodeGen.const_bindings = profile_call.call('ConstBindings.analyze') do
    ConstBindings.analyze(ireps, root_label, native_paths, foreign_ruby_srcs, static: closed_world.constants_static?,
                          included: included_modules, prepended: prepended_modules, unknown_mixins: unknown_mixins)
  end
  warn "== const bindings (CONST_BINDING_CACHE): #{CodeGen.const_bindings.size} =="
  # ENUMERATOR_MODEL: the `Enumerator` constant Kernel#to_enum reads, proven apart from StableClassConstants (mruby's
  # chain/lazy gems reopen the class, which that analysis counts as a second definition).
  if CodeGen.enumerator_model
    unstable = EnumeratorModel.constant_unstable_reason(ireps, root_label, native_paths, foreign_ruby_srcs)
    CodeGen.enumerator_model.constant_stable = unstable.nil?
    CodeGen.enumerator_model.reason ||= unstable
  end
  warn "== enumerator model (ADR 0418): to_enum direct #{CodeGen.enumerator_model&.to_enum_direct ? 'proven' : 'refused'}" \
       "#{CodeGen.enumerator_model&.reason ? " (#{CodeGen.enumerator_model.reason})" : ''}, Enumerator constant " \
       "#{CodeGen.enumerator_model&.constant_stable ? 'stable' : 'not stable'} =="
  # NATIVE_SINGLETON_CALL: the native and outside-Ruby sources the proof must account for.
  CodeGen.native_singleton_inputs = { native: native_paths, ruby: foreign_ruby_srcs }
  # COMPUTED_SEND_EXPANSION: frozen Symbol tables a computed-name send may index.
  CodeGen.computed_send_tables = profile_call.call('ComputedSendNames::SymbolTables.analyze') do
    ComputedSendNames::SymbolTables.analyze(ireps, native_paths, foreign_ruby_srcs)
  end
  warn "== frozen Symbol tables (COMPUTED_SEND_EXPANSION): #{CodeGen.computed_send_tables.size} =="
  CodeGen.computed_send_tables.sort.each { |n, names| warn "  SYMBOL_TABLE #{n}  (#{names.size} names)" }
  CodeGen.struct_members = struct_member_lists
  warn "== Struct.new owners with a known member list (STRUCT_INDEX_CACHE): #{CodeGen.struct_members.size} =="
  CodeGen.integer_constant_values = integer_constant_values
  # CONST_DEF_ELIDE: no local (BC2CPP_MAIN is at mruby's limit of local variables per scope).
  CodeGen.const_def_elide = ConstDefElide.analyze(
    ireps: ireps, folded: integer_constant_values, facts: constant_facts.groups,
    site_keys: LexicalConsts.analyze(ireps, static: true).site_keys, closed_world: closed_world,
    linked_native: outside_native, spelled_native: (native_paths + outside_native).uniq,
    mixins: { superclass_of: superclass_of, included: included_modules, prepended: prepended_modules,
              unknown: unknown_mixins, modules: declared_modules }
  )
  ConstDefElide.report(CodeGen.const_def_elide)
  # CONST_BINDING_DROP: no local either.
  CodeGen.const_binding_drop = ConstBindingDrop.analyze(
    ireps: ireps, root_label: root_label, stable_values: CodeGen.stable_value_constants,
    elided: CodeGen.const_def_elide.names, lexical: LexicalConsts.analyze(ireps, static: true), facts: constant_facts.groups,
    closed_world: closed_world, linked_native: outside_native, spelled_native: (native_paths + outside_native).uniq,
    mixins: { superclass_of: superclass_of, included: included_modules, prepended: prepended_modules,
              unknown: unknown_mixins, modules: declared_modules }
  )
  ConstBindingDrop.report(CodeGen.const_binding_drop)
  CodeGen.integer_constant_keys = integer_constant_keys || Set.new
  warn "== declared Integer constants proven per definition (LEXICAL_CONST): #{CodeGen.integer_constant_keys.size} =="
  # Constants whose every writer is one frozen-or-literal container class: a read is that class.
  CodeGen.constant_value_classes = constant_facts.groups.filter_map do |name, fact|
    next unless fact.classes && fact.classes.size == 1 && %i[Array Hash String].include?(fact.classes.first)

    [name, fact.classes.first]
  end.to_h.freeze
  # NUMERIC_CONSTANT_RANGES on the IR: the interval of each name (BYTECODE_CONSTANT_FACTS). The kill switch
  # BC2CPP_NUMERIC_CONSTANTS=0 computes nothing, so the output is master's.
  integer_constant_ranges = IntegerConstantRanges.enabled? ? constant_facts.intervals : nil
  CodeGen.integer_constant_ranges = integer_constant_ranges
  warn "== constants with a proven Fixnum interval (NUMERIC_CONSTANT_RANGES): #{CodeGen.integer_constant_ranges&.size.to_i} =="
  (CodeGen.integer_constant_ranges || {}).sort.each { |n, (lo, hi)| warn "  CONST_RANGE #{n} #{lo} #{hi}" }
  CodeGen.stable_class_constants.sort.each { |n| warn "  STABLE_CLASS #{n}" }

  # ---------------------------------------------------------------------------
  # FIXNUM_RETURN_IVAR_HINT: IvarLayout and FIXNUM_RETURN_PROOF depend on each
  # other (trace_type's SEND case trusts a proven Fixnum return, and that proof's
  # source 3 reads @ivar_layout), e.g. optcarrot's `@_pc =
  # peek16(RESET_VECTOR)` where peek16 is proven only through ivar reads.
  # Stratified like ARRAY_RETURN_IVAR_HINT: Level 0 = `ivar_layout` as computed
  # above; Level 1 = FIXNUM_RETURN_PROOF from a probing CodeGen that embeds no
  # ivars (`analysis_only: :fixnum_return`), with every other table already final
  # (none of them take ivar_layout); Level 2 = IvarLayout.analyze with Level 1
  # available to trace_type's SEND arm, passed to the real CodeGen.
  # Sound: Level 1 is the unchanged proof run with no embedded ivar facts, a
  # subset of the final ones (never more permissive). Level 2 only turns UNKNOWN SEND sites into
  # :fixnum (guarded by MONO uniqueness), so it is a superset of Level 0. Not
  # iterated further, for the reasons given for ARRAY_RETURN_IVAR_HINT; the real
  # CodeGen recomputes FIXNUM_RETURN_PROOF against Level 2.
  # ---------------------------------------------------------------------------
  fixnum_return_probe = profile_call.call('CodeGen.fixnum_return_names probe') do
    CodeGen.new(ireps, registry, ivar_layout, class_layout, class_annotations, annotations,
                superclass_of, element_layout, element_annotations, container_constants,
                hash_element_layout, integer_constants, foreign_methods, outside_tokens,
                native_name_sources, included_modules, prepended_modules, unknown_mixins,
                analysis_only: :fixnum_return,
                native_expression_devirt: native_expression_devirt,
                native_registered_expressions: native_registered_expressions).fixnum_return_names
  end
  all_ivars = profile_call.call('IvarLayout.all final') { IvarLayout.all(ireps, registry) }
  typed_ivars = profile_call.call('IvarLayout.analyze final') do
    IvarLayout.analyze(ireps, registry, arg_types, annotations, integer_constants,
                       fixnum_return_probe, fixnum_nil_ivars)
  end
  ivar_layout = {}
  all_ivars.each do |klass, ivars|
    ivar_layout[klass] = ivars.to_h do |name, fallback_type|
      [name, typed_ivars.dig(klass, name) || fallback_type]
    end
  end
  profile_phase.call('return/fixnum proofs + final ivars')
  warn ''
  warn '== ivar embedding =='
  if ivar_layout.empty?
    warn '  (none embeddable)'
  else
    ivar_layout.each do |klass, ivars|
      ivars.each { |name, type| warn "  EMBED  #{klass}#@#{name}  (#{type})" }
    end
  end

  gen = CodeGen.new(ireps, registry, ivar_layout, class_layout, class_annotations, annotations, superclass_of,
                    element_layout, element_annotations, container_constants, hash_element_layout,
                    integer_constants, foreign_methods, outside_tokens, native_name_sources,
                    included_modules, prepended_modules, unknown_mixins,
                    native_expression_devirt: native_expression_devirt,
                    native_registered_expressions: native_registered_expressions,
                    closed_world: closed_world, outside_ivar_names: outside_ivars,
                    native_ivar_scopes: native_ivar_scopes,
                    nil_native_answers: nil_native, outside_const_names: outside_consts)
  # DECLARED_RETURN_CHECK: a declaration with an unproven path aborts like RBS_SEED_CONTRADICTION; the
  # type check reports it (TC1010) with the signature diagnostics.
  DeclaredReturns.report(gen, sig_applied, abort_on_error: !ENV['BC2CPP_TYPE_FACTS'].to_s.then { |v| !v.empty? })
  warn '== typed slots demoted to boxed slots (foreign writers, ADR 0279) =='
  if gen.typed_demotions.empty?
    warn '  (none)'
  else
    gen.typed_demotions.sort.each { |(owner, name), why| warn "  BOXED  #{owner}#@#{name}  (#{why})" }
  end
  warn ''
  warn '== methods proven Fixnum-returning (FIXNUM_RETURN_PROOF) =='
  if gen.fixnum_return_names.empty?
    warn '  (none)'
  else
    gen.fixnum_return_names.sort.each { |n| warn "  RET #{n}" }
  end
  warn ''
  # RBS_SEED_CONTRADICTION: a hand-written `# bc2cpp:` annotation that disagrees
  # with a type the analysis PROVED is a build error, Spinel's rule for a
  # representable RBS signature ("an assertion, not a hint"). Without it a typo
  # in an annotation costs an optimization in silence, which is the same class
  # of failure as a stale registration. Only a concrete inferred type can
  # contradict: UNKNOWN is an absent fact, not a conflicting one, so an
  # annotation that merely failed to apply still passes.
  contradictions = AnnotationContradictions.find(ireps, registry, annotations, arg_types,
                                                gen.fixnum_return_names, class_annotations,
                                                class_arg_types)
  # IVAR_SIGNATURE_CONTRADICTION: an RBS ivar declaration that disagrees with the class or slot the analysis
  # settled is the same build error (TypeFacts reports these rows itself, so they stay out of `contradictions`).
  ivar_contradictions = if sig_applied
                          AnnotationContradictions.ivar_conflicts(sig_applied.ivar_sigs, class_layout_raw,
                                                                  ivar_layout, ClassLayout::UNKNOWN) +
                            AnnotationContradictions.ivar_element_conflicts(sig_applied.ivar_sigs, element_site_classes,
                                                                            hash_element_site_classes)
                        else
                          []
                        end
  # TYPE_CHECK: the report front-end reads the settled types as data; a build never sets this.
  type_facts_path = ENV['BC2CPP_TYPE_FACTS']
  type_facts_path = nil if type_facts_path&.empty?
  if type_facts_path
    require_relative 'type_facts'
    TypeFacts.write(type_facts_path, TypeFacts.collect(TypeFacts::Ctx.new(
      ireps: ireps, registry: registry, annotations: annotations, class_annotations: class_annotations,
      element_annotations: element_annotations, arg_types: arg_types, class_arg_types: class_arg_types,
      class_layout_raw: class_layout_raw, class_poison_reason: class_poison_reason, store_log: ivar_store_log,
      poison_buckets: poison_buckets, ivar_layout: ivar_layout, element_raw: element_raw,
      element_poison_reason: element_poison_reason, hash_element_raw: hash_element_raw,
      hash_poison_reason: hash_poison_reason, container_constants: container_constants, gen: gen,
      contradictions: contradictions, dynamic_names: DynamicNames.universe(ireps), call_sites: call_sites,
      root: ENV['BC2CPP_TYPE_FACTS_ROOT'], signature_origins: sig_applied&.origins, signature_locs: sig_applied&.locs,
      signature_diagnostics: sig_applied&.diagnostics&.map(&:to_h), signature_ivars: sig_applied&.ivar_sigs,
      signature_arg_types: sig_applied&.ir_arg_types, signature_contracts: sig_applied,
      included_modules: included_modules, prepended_modules: prepended_modules, unknown_mixins: unknown_mixins,
      constant_sites: constant_assignment_sites, modules: declared_modules, superclass_of: superclass_of,
      integer_constants: integer_constants, element_site_classes: element_site_classes,
      hash_element_site_classes: hash_element_site_classes, integer_constant_ranges: integer_constant_ranges,
      # Report only: codegen never reads it, so a build without BC2CPP_TYPE_FACTS is
      # unchanged. IntegerConstants.class_admitted is the oracle the constant typing check compares against.
      integer_class_constants: if closed_world.constants_static?
                                 class_facts.integer_class_names
                               else
                                 Set.new
                               end
    )))
  end
  warn '== annotation/proof contradictions (RBS_SEED_CONTRADICTION) =='
  if contradictions.empty? && ivar_contradictions.empty?
    warn '  (none)'
  else
    contradictions.each do |owner, name, pos, declared, got|
      where = pos == :return ? 'return' : "position #{pos + 1}"
      warn "  CONTRADICTION #{owner}##{name} #{where}: annotation says #{declared.inspect}, " \
           "inference proved #{got.inspect}"
    end
    ivar_contradictions.each do |sig, declared, got|
      warn "  CONTRADICTION #{sig.owner}#{sig.name} ivar (#{sig.loc.file}:#{sig.loc.line}): signature says " \
           "#{declared}, inference proved #{got}"
    end
    # The type check reports them (with file:line) instead of stopping the run that collects them.
    total = contradictions.size + ivar_contradictions.size
    abort "\n[bc2cpp] RBS_SEED_CONTRADICTION: #{total} declaration(s) disagree with a " \
          "proved type (see above). Fix the declaration, or the code it claims to describe." unless type_facts_path
  end
  warn ''
  # ARRAY_RETURN_PROOF listing, one line per name like the one above, so the
  # coverage report can count it. See CodeGen#compute_array_return_names.
  warn '== methods proven Array-returning (ARRAY_RETURN_PROOF) =='
  if gen.array_return_names.empty?
    warn '  (none)'
  else
    gen.array_return_names.sort.each { |n| warn "  ARET #{n}" }
  end
  warn ''
  # ENTRY_ARG_CALLSITE_PROOF: one line per (method, position), by owner/name.
  warn '== entry arguments proven Fixnum by call-site enumeration (ENTRY_ARG_CALLSITE_PROOF) =='
  entry_arg_facts = gen.entry_arg_fixnum_facts
  if entry_arg_facts.empty?
    warn '  (none)'
  else
    owner_by_irep = {}
    registry.each_value { |defs| defs.each { |d| owner_by_irep[d.irep] = d if d.irep } }
    entry_arg_facts.map do |(label, k)|
      d = owner_by_irep[label]
      d ? "  ARG #{d.owner}##{d.name} arg#{k}" : "  ARG <irep #{label}> arg#{k}"
    end.sort.each { |l| warn l }
  end
  warn ''
  # NUMERIC_OPERAND_PROOF: the whole-program facts behind the
  # dynamic-send-free arithmetic/compare arms.
  warn '== numeric operand facts (NUMERIC_OPERAND_PROOF) =='
  gen.numeric_facts_report.each { |l| warn l }
  warn ''
  # LCF_ROW_FLOW: whether the LCF object-kind proof is on, and why not.
  warn '== LCF row flow (LCF_ROW_FLOW) =='
  warn(gen.lcf_rows_model ? "  on (#{gen.lcf_rows_model.kinds.size} kinds)" : "  off: #{gen.lcf_rows_refusal}")
  warn ''
  # FROZEN_TABLES: frozen Array/Hash literals whose slot classes are tracked.
  warn '== frozen tables (FROZEN_TABLES) =='
  warn(gen.frozen_tables_model ? "  on (#{gen.frozen_tables_model.shapes.size} shapes)" : "  off: #{gen.frozen_tables_refusal}")
  gen.frozen_tables_report.each { |l| warn l }
  warn ''
  # RETURN_CLASS_TABLE: names whose every definition returns one exact class.
  warn '== return class table (RETURN_CLASS_TABLE) =='
  gen.return_class_report.each { |l| warn l }
  warn ''
  # CLASS_POOLS: ivar and argument class sets pooled across methods.
  warn '== class pools (CLASS_POOLS) =='
  gen.class_pool_report.each { |l| warn l }
  warn ''
  # POOL_DROP_REPORT: why the ivar pools that are not there are not there.
  if ENV['BC2CPP_POOL_DROP_REPORT']
    warn '== class pools dropped: causes (POOL_DROP_REPORT) =='
    gen.pool_drop_report.each { |l| warn l }
    warn ''
  end
  # CONSTRUCTOR_POOLS: initialize arguments joined over every constructor site.
  warn '== constructor pools (CONSTRUCTOR_POOLS) =='
  gen.constructor_pool_report.each { |l| warn l }
  warn ''
  require_relative 'initializer_tables'
  gen.initializer_table_plan unless type_check_only
  main_reach = nil
  require_relative 'main_roots'
  main_ast = MainRoots.env_path('BC2CPP_MAIN_AST')
  if (main_ast || MainRoots.env_path('BC2CPP_WORLD_DUMP')) && !type_check_only
    require_relative 'main_reachability'
    definitions = CodeGen.block_self_bodies.merge(registry) { |_name, original, settled| (original + settled).uniq }
    main_reach = MainReachability.analyze(ireps, definitions, MainRoots.selected, native_paths: native_paths || [],
                                         prunable_keys: MainReachability.prunable_keys(gen.unregistered_keys(lists: StaticDispatchLists.current), definitions),
                                         aliases: CodeGen.core_aliases || {},
                                         boot_world: MainRoots.world)
    warn "== main-root reachability: #{main_reach.labels.size}/#{ireps.size} instruction sequences retained =="
    main_reach.refusals.each { |reason| warn "  retain all: #{reason}" }
    main_reach.notes.each { |reason| warn "  retain named roots: #{reason}" }
    main_reach.dead_keys.sort.each { |key| warn "  unreachable: #{key}" }
    main_reach.would_prune.sort.each { |key| warn "  unreachable if the world dump's trace is trusted: #{key}" }
  end
  # SHARED_GENERATION: everything above is the same for every unit; each continues from here in its own fork.
  if shared_units
    SharedGeneration.fork_units(shared_units, shared_prefix, shared_stderr, [symbol, out_dir])
    symbol = ENV['OUT_SYMBOL'] || File.basename(srcs.first, '.rb').gsub(/[^a-zA-Z0-9_]/, '_')
    out_dir = ENV['OUT_DIR'] || File.dirname(srcs.first)
  end
  # ONLY_OWNERS narrows emitted code (e.g. "LCF::File,LCF::Database"), not the
  # registry: srcs must still be the whole program (see compile_all).
  only_owners = ENV['ONLY_OWNERS']&.split(',')
  # OTHER_OWNERS: classes another gem's run compiles and exposes (with
  # OTHER_DECLS_HEADER); see compile_send.
  other_owners = ENV['OTHER_OWNERS']&.split(',')
  # Set before codegen: LITERAL_TABLES (codegen_literal_tables.rb) spells its Symbols with the same macros.
  # PRESYM_SYMBOL (symbol_cache.rb): the names mruby's presym table has, as the build's id.h enum spells them.
  if (presym_header = ENV['BC2CPP_PRESYM_HEADER']) && File.file?(presym_header)
    SymbolCache.presym_names = File.read(presym_header).scan(/^\s*MRB_SYM__([A-Za-z_]\w*) = \d+,?$/).flatten.to_set
  end
  # PRESYM_ALL (symbol_cache.rb): a real gem build's presym scan reads this output. BC2CPP_PRESYM_ALL=0 keeps the table.
  SymbolCache.presym_all = ENV['BC2CPP_PRESYM_ALL'] != '0' && BC2CPP_COMPILED_GEMS.values.any? { |gem| gem[:out_symbol] == symbol }
  compiled = profile_call.call('CodeGen.compile_all') do
    gen.compile_all(only_owners: only_owners, other_owners: other_owners, live_labels: main_reach&.labels)
  end
  compiled += gen.emit_synthesized_accessors(only_owners: only_owners)
  profile_phase.call('compile all methods')
  # DECLARED_RETURN_GUARD: the analysis trusted every runtime-checked declaration; abort unless this
  # run compiled each one it owns with its guard (before SKIP_UNSUPPORTED could leave one interpreted and unchecked).
  live_hints = gen.declared_return_hints.reject { |entry| main_reach&.dead_keys&.include?(entry.key) }
  guard_failures = DeclaredReturns.guard_failures(live_hints, compiled, only_owners, other_owners)
  unless guard_failures.empty?
    abort "\n[bc2cpp] DECLARED_RETURN_GUARD: #{guard_failures.size} runtime-checked return declaration(s) " \
          "without their compiled check:\n  #{guard_failures.join("\n  ")}"
  end
  param_failures = DeclaredReturns.optional_param_guard_failures(gen.declared_params_kept, compiled)
  unless param_failures.empty?
    abort "\n[bc2cpp] DECLARED_PARAM_GUARD: #{param_failures.size} seeded optional parameter declaration(s) without " \
          "their compiled check:\n  #{param_failures.join("\n  ")}"
  end
  DeclaredReturns.check_traced_params!(compiled, only_owners, other_owners)
  keyword_guards = (CodeGen.declared_keywords || {}).each_key.to_h { |label| [label, gen.declared_keyword_guards(label)] }
  keyword_failures = DeclaredReturns.keyword_guard_failures(keyword_guards, compiled)
  unless keyword_failures.empty?
    abort "\n[bc2cpp] DECLARED_KEYWORD_GUARD: #{keyword_failures.size} typed keyword declaration(s) without their " \
          "compiled check:\n  #{keyword_failures.join("\n  ")}"
  end
  # DECLARED_IVAR_PROOF: a declared slot seeded as its declared kind is trusted only because every store to it is
  # checked; abort unless each method that stores to one compiled with its guard.
  ivar_failures = gen.declared_ivar_writer_failures(compiled, only_owners, other_owners, live: main_reach&.labels)
  unless ivar_failures.empty?
    abort "\n[bc2cpp] DECLARED_IVAR_PROOF: #{ivar_failures.size} declared instance variable(s) with an unchecked store " \
          "(BC2CPP_DECLARED_IVAR_PROOF=0 keeps the store checks and drops the proof):\n  #{ivar_failures.join("\n  ")}"
  end
  # EMBED_INIT_GUARD: an embedding owner this run emits must get the compiled #initialize that builds its storage.
  embed_failures = EmbedInitGuard.failures(gen.embedding_initializers, compiled, only_owners)
  unless embed_failures.empty?
    abort "\n[bc2cpp] EMBED_INIT_GUARD: #{embed_failures.size} embedded ivar layout(s) without their storage:\n  " \
          "#{embed_failures.join("\n  ")}"
  end
  # TC1005: index ops on a receiver no nil check dominates, collected while the methods compiled.
  if type_facts_path
    require_relative 'type_facts'
    TypeFacts.append_nilable_index(type_facts_path, gen.unguarded_index_sites, ENV['BC2CPP_TYPE_FACTS_ROOT'])
    # TC1018: a declared parameter a call site provably contradicts (DECLARED_CALLSITE_CONTRADICTION).
    sig_at = (sig_loaded&.methods || {}).each_value.to_h { |sig| ["#{sig.owner}##{sig.name}", [sig.loc.file, sig.loc.line]] }
    TypeFacts.append_declared_callsites(type_facts_path, gen, ENV['BC2CPP_TYPE_FACTS_ROOT'], ->(key) { sig_at[key] })
  end

  # Report diagnostics depend on real method compilation, guard checks and TC1005 above,
  # but not translation-unit assembly or its sidecars. Report writers run at exit.
  if type_check_only
    profile_phase.call('type-check report complete')
    exit 0
  end

  # SKIP_UNSUPPORTED=1 drops methods containing `#error` from the output; they
  # stay interpreted. CLI exploration keeps the markers visible; real builds
  # (mrbgem.rake) set this, since a `#error` stops the C++ build.
  unsupported_core_codes = compiled.select { |m| m[:code].include?('#error') && m[:label] && CoreDefs.core_source?(ireps[m[:label]]&.file) }
  skipped_entries = []
  if ENV['SKIP_UNSUPPORTED'] == '1'
    skipped, compiled = compiled.partition { |m| m[:code].include?('#error') }
    unless skipped.empty?
      warn ''
      warn '== skipped (unsupported, left on the interpreter) =='
      skipped.each { |m| warn "  #{m[:owner]}##{m[:name]}: #{m[:code][/^\s*#error (.*)$/, 1]}" }
    end
    skipped_entries = skipped.map { |m| m[:entry] }.compact
  end
  # MULTI_RETURN: the callees a destructuring caller names get their `X_mr` (codegen_multi_return.rb).
  compiled = gen.multi_return_link!(compiled)
  # BC2CPP_ANNOTATIONS=PATH: see BC2CPP_WRITE_ANNOTATIONS. A check reads these rather than the `// Owner#name (compiled from
  # irep` comment, which only --annotated keeps in the output.
  BC2CPP_WRITE_ANNOTATIONS.call(compiled, ENV['BC2CPP_ANNOTATIONS']) if ENV['BC2CPP_ANNOTATIONS']
  # RESCUE_SHARED_HANDLER (rescue_shared_handler.rb): each helper defined ahead of its first site, before any pass reads
  # the methods' text.
  warn RescueSharedHandler.summary(RescueSharedHandler.place(compiled, symbol))

  # CORE_INTERPRETED_REPORT: every core-source bytecode method this run leaves
  # interpreted, with the reason and the language features it uses.
  if core_bytecode.positive?
    unsupported = unsupported_core_codes.to_h do |m|
      key = "#{m[:owner]}##{m[:name]}"
      [key, m[:code][/^\s*#error (.*?) -- not in this/, 1].to_s.delete_prefix("#{key} ")]
    end
    report = CoreMethods.interpreted_report(core_all_defs, ireps, unsupported)
    warn ''
    warn "== core-source methods left interpreted (#{report.size}) =="
    report.each { |l| warn "  #{l}" }
  end

  # BC2CPP_SHARDS (shard_output.rb, docs/bc2cpp-shards.md): registered first, so it splits the text every rewriter
  # below leaves. The traces instrument the one text they see, so a traced run is one unit and comment-only shards.
  shards = ShardOutput.count
  if shards > 1 && %w[BC2CPP_TRACE_TYPES BC2CPP_TRACE_ELSE BC2CPP_TRACE_RECV].any? { |k| ENV[k] == '1' }
    warn "bc2cpp: BC2CPP_SHARDS=#{shards} with a BC2CPP_TRACE_* instrumenter: writing one translation unit"
    (1...shards).each { |k| File.write(ShardOutput.shard_path(out_dir, symbol, k), ShardOutput.empty_shard(symbol, k, shards)) }
    shards = 1
  end
  # PROC_SPEC_CHUNK (proc_spec_chunk.rb): registered first of all, so it reads each translation unit as written.
  ProcSpecChunk.capture_stdout(out_dir, symbol, shards) if ProcSpecChunk.enabled?
  # IMPLICIT_STATE (implicit_state.rb): registered before ShardOutput, so it rewrites the files the split leaves.
  ImplicitState.capture_stdout(out_dir, symbol, shards) if ImplicitState.enabled?
  if shards > 1
    ShardOutput.capture_stdout(symbol, out_dir, shards, shard_tier[:tier], shard_tier[:hot],
                               ->(tiers) { bc2cpp_method_report(compiled, tiers) })
  else
    at_exit { bc2cpp_method_report(compiled, nil) unless $! }
  end
  # CROSS_GEM_SHARE (cross_gem_share.rb): after RUNTIME_HEADER, before the split; it reads the tail mark that leaves.
  CrossGemShare.capture_stdout(ENV[RuntimeHeader::DIR_KEY], File.join(out_dir, "#{symbol}_entry.h")) if CrossGemShare.enabled?
  # RUNTIME_HEADER (runtime_header.rb): between the two, so it moves the compacted runtime text ShardOutput then splits.
  RuntimeHeader.capture_stdout(ENV[RuntimeHeader::DIR_KEY], tail_mark: CrossGemShare.enabled?)
  CompactOutput.capture_stdout unless annotated
  # CLASS_TEST_FUSE (class_test_fuse.rb): reads the text the passes registered after it leave.
  ClassTestFuse.capture_stdout if ClassTestFuse.enabled?
  # OWNER_CALL_ARITY (owner_call_arity.rb): registered before OWNER_SET_SHARE, so it rewrites that pass's text.
  # OWNER_SET_SHARE (owner_set_share.rb): before the split, so shards of one gem share a set too.
  # Both inline, not through a local: BC2CPP_MAIN is at mruby's limit of local variables (see owner_rewrite below).
  OwnerCallArity.capture_stdout if OwnerCallArity.enabled?(BC2CPP_COMPILED_GEMS.values.any? { |gem| gem[:out_symbol] == symbol })
  OwnerSetShare.capture_stdout(symbol) if OwnerSetShare.enabled?(BC2CPP_COMPILED_GEMS.values.any? { |gem| gem[:out_symbol] == symbol })
  # COMPACT_LABELS (label_table.rb): registered last of these, so it reads the text as printed.
  LabelTable.capture_stdout(LabelTable.enabled?(BC2CPP_COMPILED_GEMS.values.any? { |gem| gem[:out_symbol] == symbol }))
  # ELEMENT_READ_SUMMARY (keep_summary.rb): registered last of these, so it reads the unit as printed, markers included.
  # KEEP_FUSE (keep_fuse.rb): registered just before KeepSummary, so it reads the roots that pass leaves.
  KeepFuse.capture_stdout if KeepFuse.enabled?
  KeepSummary.capture_stdout if ElementReadRoots.summary_on?

  # PARAM_TRACE (tools/bc2cpp/param_trace.rb): opt-in runtime classes of compiled method and block
  # parameters; unset (or any value but 1) leaves stdout untouched. Registered BEFORE ELSE_TRACE so the
  # else trace instruments the plain text first (at_exit runs last-in first-out).
  if ENV['BC2CPP_TRACE_TYPES'] == '1'
    require_relative 'param_trace'
    ParamTrace.capture_stdout(
      symbol,
      ParamTrace.method_infos(compiled, ireps: ireps, registry: registry, arg_types: arg_types,
                                        class_arg_types: class_arg_types, annotations: annotations, gen: gen),
      BlockYielders.table(gen)
    )
  end

  # ELSE_TRACE (tools/bc2cpp/else_trace.rb): opt-in counters on the else arm of a core class-tag chain;
  # unset (or any value but 1) leaves stdout untouched.
  if ENV['BC2CPP_TRACE_ELSE'] == '1'
    require_relative 'else_trace'
    ElseTrace.capture_stdout(symbol, compiled.to_h { |m| [m[:impl], "#{m[:owner]}##{m[:name]}"] })
  end

  # RECV_TRACE (tools/bc2cpp/recv_trace.rb): opt-in receiver counters on every by-name send and block call of
  # the generated methods; unset (or any value but 1) leaves stdout untouched. Registered after ELSE_TRACE so it
  # instruments the plain text first (at_exit runs last-in first-out). Both rewrite bc2cpp_send, so not together.
  if ENV['BC2CPP_TRACE_RECV'] == '1'
    abort 'bc2cpp: BC2CPP_TRACE_RECV and BC2CPP_TRACE_ELSE both rewrite bc2cpp_send; set one' if ENV['BC2CPP_TRACE_ELSE'] == '1'
    require_relative 'recv_trace'
    RecvTrace.capture_stdout(symbol, compiled.to_h { |m| [m[:impl], "#{m[:owner]}##{m[:name]}"] })
  end

  # RUNTIME_HEADER: from here to END_MARK the text depends on the build only, never on the unit's owners.
  print RuntimeHeader::BEGIN_MARK
  puts '#include <mruby.h>'
  puts '#include <stddef.h>'
  puts '#include <initializer_list>'
  puts '#include <string>'
  puts '#include <string.h>'
  # isnan/isinf/floor/ceil for to_i's Float case (TO_I_TYPE_TAG_DISPATCH).
  puts '#include <math.h>'
  puts '#include <mruby/numeric.h>'
  puts '#include <mruby/string.h>'
  puts '#include <mruby/variable.h>'
  puts '#include <mruby/data.h>'
  puts '#include <mruby/hash.h>'
  puts '#include <mruby/array.h>'
  # SEALED_INT16 (sealed_int16_locals.rb): std::vector<int16_t> locals, only when the switch is on.
  if SealedInt16Locals.enabled?
    puts '#include <cstdint>'
    puts '#include <vector>'
  end
  puts '#include "mrb_array_access.hxx"'
  puts '#include <mruby/class.h>'
  # ROM_METHOD_TABLES (codegen_emit.rb): the install helper the registrations and the fiber runtime use.
  if gen.rom_method_tables?
    puts '#define BC2CPP_ROM_METHOD_TABLES 1'
    puts CodeGen::ROM_INSTALL_HELPER
    puts CodeGen::CONST_PATH_WALK_HELPER if gen.const_path_walk?
  end
  # CLASS_READ_INLINE (docs/bc2cpp-class-read-inline.md): mrb_obj_class is mrb_class_real(mrb_class(v)), out of
  # line in src/class.c, and class_real returns its argument unless it is a singleton class or an iclass. So a heap
  # object whose class pointer is a plain class already holds the answer; anything else takes the real call.
  # bc2cpp_class_is's first test needs `cls` to be a plain class (or null): see CodeGen#exact_class_guard.
  if ENV['BC2CPP_CLASS_READ_INLINE'] == '0'
    puts <<~'CPP'
      static inline struct RClass* bc2cpp_obj_class(mrb_state* M, mrb_value v) { return mrb_obj_class(M, v); }
      static inline bool bc2cpp_class_is(mrb_state* M, mrb_value v, struct RClass* cls) { return cls == mrb_obj_class(M, v); }
    CPP
  else
    puts <<~'CPP'
      static inline struct RClass* bc2cpp_obj_class(mrb_state* M, mrb_value v) {
        if (!mrb_immediate_p(v)) {
          struct RClass* c = mrb_obj_ptr(v)->c;
          if (c->tt == MRB_TT_CLASS) return c;
        }
        return mrb_obj_class(M, v);
      }
      static inline bool bc2cpp_class_is(mrb_state* M, mrb_value v, struct RClass* cls) {
        if (!mrb_immediate_p(v) && mrb_obj_ptr(v)->c == cls) return true;
        return cls == bc2cpp_obj_class(M, v);
      }
    CPP
  end
  # MONO_RECEIVER_PROOF (codegen_mono_receiver.rb): an owner-class getter yields nullptr for an undefined constant.
  puts <<~'CPP'
    static inline bool bc2cpp_kind_of_owner(mrb_state* M, mrb_value v, struct RClass* cls) { return cls && mrb_obj_is_kind_of(M, v, cls); }
  CPP
  # mrb_state has no float_class without Float; the Float class test is then false (an object's class is never NULL).
  puts <<~'CPP'
    #ifndef MRB_NO_FLOAT
    static inline struct RClass* bc2cpp_float_class(mrb_state* M) { return M->float_class; }
    #else
    static inline struct RClass* bc2cpp_float_class(mrb_state* M) { (void)M; return NULL; }
    #endif
  CPP
  # The one method-table lookup in generated code: a closed-world table (class, symbol -> entry) replaces this body.
  puts <<~'CPP'
    #ifndef BC2CPP_FIND_METHOD
    #define BC2CPP_FIND_METHOD 1
    static inline mrb_method_t bc2cpp_find_method(mrb_state* M, struct RClass** c, mrb_sym mid) { return mrb_method_search_vm(M, c, mid); }
    #endif
    #ifndef BC2CPP_FIND_PROVEN
    #define BC2CPP_FIND_PROVEN 1
    // CORE_ROWS: a call whose receiver the compiler proved also finds a row (MRB_MT_CTOR_ROW), where a full table would.
    #ifdef MRB_MT_ROWS
    static inline mrb_method_t bc2cpp_find_proven(mrb_state* M, struct RClass** c, mrb_sym mid) { return mrb_method_search_rows(M, c, mid); }
    #else
    static inline mrb_method_t bc2cpp_find_proven(mrb_state* M, struct RClass** c, mrb_sym mid) { return bc2cpp_find_method(M, c, mid); }
    #endif
    #endif
  CPP
  # ROM_CLASS_BODY_DEFS' verify looks methods up through bc2cpp_find_method, the generated code's one lookup.
  puts CodeGen::ROM_DEF_CHECK_HELPER if gen.rom_class_body_defs?
  # mrb_range_new for RANGE_INC/RANGE_EXC.
  puts '#include <mruby/range.h>'
  # mruby/error.h: the exception helpers (core API, not the mruby-error gem).
  puts '#include <mruby/error.h>'
  # mruby/io.h is a mrbgem-only include path. The optional helper declaration
  # stays in generated code so core-only fixtures do not need that header.
  puts '#ifdef HAVE_MRUBY_IO_GEM'
  puts 'extern "C" mrb_bool mrb_io_puts_direct(mrb_state*, mrb_value, mrb_int, const mrb_value*, mrb_value*);'
  puts '#endif'
  # mrb_proc_new_cfunc for BLOCK_CFUNC_FALLBACK_SUPPORT; this header has a
  # C-linkage guard, so a plain #include is fine.
  puts '#include <mruby/proc.h>'
  # GC_KEEP_REMOVED: a compiled register is a C local, which the GC does not scan, where the interpreter's register is
  # a VM stack slot it does. A value an mruby API has just unlinked from its container (Array#pop / #shift,
  # Hash#delete) is referenced by nothing else, so the next allocation's GC step could sweep it while the compiled
  # code still holds it -- LRUBitmapCache#[]'s `v = @entries.delete(key); @entries[key] = v` re-inserted a swept
  # Bitmap once mrb_hash_set's String-key copy ran a GC. Each such API is renamed to a wrapper that roots its result
  # in the GC arena, as a new object is rooted, so it lives until the enclosing arena restore, as long as the VM's
  # register would keep it.
  puts <<~'CPP'
    // The runtime's one arena root: every other root (the keeps below, a numeric slow path's result) goes through it.
    static inline void bc2cpp_root(mrb_state* M, mrb_value v) {
      if (mrb_immediate_p(v)) return;
      // Persistent ROM objects need no arena entry (mrb_gc_protect's own
      // fast path). Keep it inline for compiled constant-table reads.
      #ifdef MRB_GC_RED
      if (mrb_basic_ptr(v)->gc_color == MRB_GC_RED) return;
      #endif
      // A consecutive keep needs no second slot. Read the current arena, so a
      // restore (including one in a nested call) cannot leave a stale hit.
      int ai = M->gc.arena_idx;
      if (ai > 0 && M->gc.arena[ai - 1] == mrb_basic_ptr(v)) return;
      // The common case of mrb_gc_protect only appends to the arena. Leave
      // growth and fixed-arena overflow handling to mruby's API.
      #ifdef MRB_GC_RED
      #ifdef MRB_GC_FIXED_ARENA
      if (ai < MRB_GC_ARENA_SIZE) {
      #else
      if (ai < M->gc.arena_capa) {
      #endif
        M->gc.arena[ai] = mrb_basic_ptr(v);
        M->gc.arena_idx = ai + 1;
        return;
      }
      #endif
      mrb_gc_protect(M, v);
    }
  CPP
  print CalleeArena.runtime
  puts <<~'CPP'
    // Drop the arena entries a body made, then root its result: what the by-name call leaves.
    static inline mrb_value bc2cpp_arena_keep(mrb_state* M, int ai, mrb_value v) {
      mrb_gc_arena_restore(M, ai);
      bc2cpp_root(M, v);
      return v;
    }
    // A by-name call's result, rooted. mruby's funcall restores the arena before it returns, so a bare result is
    // unprotected until something stores it: the next allocation can collect it (tests/bc2cpp/run_pathb_borrowck.sh).
    template <class F> static inline mrb_value bc2cpp_keep_call(mrb_state* M, F call) {
      int ai = mrb_gc_arena_save(M);
      return bc2cpp_arena_keep(M, ai, call());
    }
    #define bc2cpp_funcall_keep(M, ...) bc2cpp_keep_call(M, [&] { return mrb_funcall(M, __VA_ARGS__); })
    // STACK_TUPLES promotion: a placed array's buffer becomes a heap Array at the instruction where it escapes. Rooted
    // like any new object, since the escaping store or return holds it only in a C local until then.
    static inline mrb_value bc2cpp_promote_array(mrb_state* M, const mrb_value* v, mrb_int n) {
      mrb_value a = mrb_ary_new_from_values(M, n, v);
      bc2cpp_root(M, a);
      return a;
    }
    // NUMERIC_SLOW: the Float arms of a binary operator, shared by every site of that operator (one copy per link).
    // Returns mrb_undef when the pair has no Float arm, and the caller sends. Values in and out, so no register is
    // address-taken (a step function keeps its registers local).
    [[gnu::noinline]] inline mrb_value bc2cpp_num_add_float(mrb_state* M, mrb_value d, mrb_value s) {
    #ifndef MRB_NO_FLOAT
          if (mrb_float_p(d) && mrb_integer_p(s)) return mrb_float_value(M, mrb_float(d) + mrb_integer(s));
          if (mrb_integer_p(d) && mrb_float_p(s)) return mrb_float_value(M, mrb_integer(d) + mrb_float(s));
          if (mrb_float_p(d) && mrb_float_p(s)) return mrb_float_value(M, mrb_float(d) + mrb_float(s));
    #else
      (void)M; (void)d; (void)s;
    #endif
      return mrb_undef_value();
    }
    // NUMERIC_SLOW: the Float arms of a binary operator, shared by every site of that operator (one copy per link).
    // Returns mrb_undef when the pair has no Float arm, and the caller sends. Values in and out, so no register is
    // address-taken (a step function keeps its registers local).
    [[gnu::noinline]] inline mrb_value bc2cpp_num_sub_float(mrb_state* M, mrb_value d, mrb_value s) {
    #ifndef MRB_NO_FLOAT
          if (mrb_float_p(d) && mrb_integer_p(s)) return mrb_float_value(M, mrb_float(d) - mrb_integer(s));
          if (mrb_integer_p(d) && mrb_float_p(s)) return mrb_float_value(M, mrb_integer(d) - mrb_float(s));
          if (mrb_float_p(d) && mrb_float_p(s)) return mrb_float_value(M, mrb_float(d) - mrb_float(s));
    #else
      (void)M; (void)d; (void)s;
    #endif
      return mrb_undef_value();
    }
    // NUMERIC_SLOW: the Float arms of a binary operator, shared by every site of that operator (one copy per link).
    // Returns mrb_undef when the pair has no Float arm, and the caller sends. Values in and out, so no register is
    // address-taken (a step function keeps its registers local).
    [[gnu::noinline]] inline mrb_value bc2cpp_num_mul_float(mrb_state* M, mrb_value d, mrb_value s) {
    #ifndef MRB_NO_FLOAT
          if (mrb_float_p(d) && mrb_integer_p(s)) return mrb_float_value(M, mrb_float(d) * mrb_integer(s));
          if (mrb_integer_p(d) && mrb_float_p(s)) return mrb_float_value(M, mrb_integer(d) * mrb_float(s));
          if (mrb_float_p(d) && mrb_float_p(s)) return mrb_float_value(M, mrb_float(d) * mrb_float(s));
    #else
      (void)M; (void)d; (void)s;
    #endif
      return mrb_undef_value();
    }
    // NUMERIC_SLOW: the Float arms of a binary operator, shared by every site of that operator (one copy per link).
    // Returns mrb_undef when the pair has no Float arm, and the caller sends. Values in and out, so no register is
    // address-taken (a step function keeps its registers local).
    [[gnu::noinline]] inline mrb_value bc2cpp_num_div_float(mrb_state* M, mrb_value d, mrb_value s) {
    #ifndef MRB_NO_FLOAT
          if (mrb_integer_p(d) && mrb_float_p(s)) return mrb_float_value(M, mrb_div_float((mrb_float)mrb_integer(d), mrb_float(s)));
          if (mrb_float_p(d) && mrb_integer_p(s)) return mrb_float_value(M, mrb_div_float(mrb_float(d), (mrb_float)mrb_integer(s)));
          if (mrb_float_p(d) && mrb_float_p(s)) return mrb_float_value(M, mrb_div_float(mrb_float(d), mrb_float(s)));
    #else
      (void)M; (void)d; (void)s;
    #endif
      return mrb_undef_value();
    }
    #ifndef MRB_NO_FLOAT
    // FLOAT_SHADOW (codegen_float_shadow.rb): an operand whose mask bit is set may be the mrb_undef marker of a value
    // kept unboxed in f. Takes OP_MATH's / OP_DIV's / OP_CMP's Float arm (both operands Integer or Float, one a Float):
    // the result in *out (op 0..3: + - * /) or 1 + the comparison (op 4..7: < <= > >=). 0: no Float arm.
    [[gnu::noinline]] inline int bc2cpp_flo_bin(int op, int mask, mrb_value a, mrb_float fa, mrb_value b, mrb_float fb,
                                                mrb_float* out) {
      bool flo = true;
      mrb_float x, y;
      if ((mask & 1) && mrb_undef_p(a)) x = fa;
      else if (mrb_float_p(a)) x = mrb_float(a);
      else if (mrb_integer_p(a)) { x = (mrb_float)mrb_integer(a); flo = false; }
      else return 0;
      if ((mask & 2) && mrb_undef_p(b)) y = fb;
      else if (mrb_float_p(b)) y = mrb_float(b);
      else if (mrb_integer_p(b)) { if (!flo) return 0; y = (mrb_float)mrb_integer(b); }
      else return 0;
      switch (op) {
      case 0: *out = x + y; return 1;
      case 1: *out = x - y; return 1;
      case 2: *out = x * y; return 1;
      case 3: *out = mrb_div_float(x, y); return 1;
      case 4: return 1 + (x < y);
      case 5: return 1 + (x <= y);
      case 6: return 1 + (x > y);
      default: return 1 + (x >= y);
      }
    }
    // FLOAT_SHADOW: OP_ADDI / OP_SUBI's Float arm (step is the signed immediate).
    [[gnu::noinline]] inline int bc2cpp_flo_imm(int mask, mrb_value a, mrb_float fa, mrb_int step, mrb_float* out) {
      if ((mask & 1) && mrb_undef_p(a)) *out = fa + step;
      else if (mrb_float_p(a)) *out = mrb_float(a) + step;
      else return 0;
      return 1;
    }
    // FLOAT_SHADOW: the boxed value of an operand that may hold the marker, before an instruction's own text reads it.
    static inline mrb_value bc2cpp_flo_box(mrb_state* M, mrb_value v, mrb_float f) {
      return mrb_undef_p(v) ? mrb_float_value(M, f) : v;
    }
    #endif
    static inline mrb_value bc2cpp_keep_removed(mrb_state* M, mrb_value v) {
      bc2cpp_root_kept(v, M);
      return v;
    }
    static inline mrb_value bc2cpp_mrb_ary_pop(mrb_state* M, mrb_value a) { return bc2cpp_keep_removed(M, mrb_ary_pop(M, a)); }
    static inline mrb_value bc2cpp_mrb_ary_shift(mrb_state* M, mrb_value a) { return bc2cpp_keep_removed(M, mrb_ary_shift(M, a)); }
    static inline mrb_value bc2cpp_mrb_hash_delete_key(mrb_state* M, mrb_value h, mrb_value k) {
      return bc2cpp_keep_removed(M, mrb_hash_delete_key(M, h, k));
    }
    #define mrb_ary_pop bc2cpp_mrb_ary_pop
    #define mrb_ary_shift bc2cpp_mrb_ary_shift
    #define mrb_hash_delete_key bc2cpp_mrb_hash_delete_key
  CPP
  print CmpNumOutline::RUNTIME if CmpNumOutline.on?
  print IntBoxOutline::RUNTIME if IntBoxOutline.upvar_on? || IntBoxOutline.size_on? || IntBoxOutline.pair_on?
  print IntBoxOutline.as_int_runtime if IntBoxOutline.pair_on?
  # GC_KEEP_OVERWRITTEN: the same hole from the other side. A compiled register that read a slot (an ivar, a global,
  # an element) still holds the value after the slot is overwritten or emptied, and by then that register is the only
  # thing referencing it: `r = @a; @a = []; r` (Interpreter#take_move_route_requests) returns an Array nothing else
  # holds, and the next GC step in the caller's loop sweeps it. The VM keeps the old value in a stack slot the
  # collector scans. Every store compiled code makes into an existing slot therefore roots the value it replaces, in
  # the arena, before it is unlinked (an immediate costs one tag test). That covers the stores the generator emits;
  # a store a bytecode method or a core native makes by name (a VM SETIV, Hash#clear) is not seen here.
  # BC2CPP_GC_KEEP_OVERWRITTEN=0 builds without it: scripts/bc2cpp/gc_root_check.rb proves the check fails then.
  if ENV['BC2CPP_GC_KEEP_OVERWRITTEN'] == '0'
    puts <<~'CPP'
      #define BC2CPP_NO_GC_KEEP_OVERWRITTEN 1
      static inline void bc2cpp_keep(mrb_state*, mrb_value) {}
      static inline void bc2cpp_keep_old(mrb_state*, mrb_value) {}
      static inline void bc2cpp_keep_old_range(mrb_state*, mrb_value, mrb_int, mrb_int) {}
      static inline void bc2cpp_keep_olds2(mrb_value, mrb_value, mrb_state*) {}
      static inline void bc2cpp_keep_olds3(mrb_value, mrb_value, mrb_value, mrb_state*) {}
    CPP
  else
    # ROOT_VALUE_FIRST: a keep's value is mostly the result of the call just before it, already in the first argument
    # register, and the state is in a callee-saved one; value first saves the register move each site would make.
    # BC2CPP_ROOT_VALUE_FIRST=0 calls bc2cpp_root directly.
    if ENV['BC2CPP_ROOT_VALUE_FIRST'] == '0'
      puts <<~'CPP'
        // ELEMENT_READ_ROOTS: the caller side. An element a compiled read keeps in a local, while a call may unlink it.
        static inline void bc2cpp_keep(mrb_state* M, mrb_value v) { bc2cpp_root(M, v); }
        // An immediate old value is never freed, so rooting it is a no-op (bc2cpp_root's own first test);
        // testing here avoids the root call for the common immediate old value.
        static inline void bc2cpp_keep_old(mrb_state* M, mrb_value old) {
          if (!mrb_immediate_p(old)) bc2cpp_root_kept(old, M);
        }
      CPP
    else
      puts <<~'CPP'
        // ELEMENT_READ_ROOTS: the caller side. An element a compiled read keeps in a local, while a call may unlink it.
        [[gnu::noinline]] inline void bc2cpp_root_value_first(mrb_value v, mrb_state* M) { bc2cpp_root(M, v); }
        // KEEP_IMMEDIATE_INLINE: most kept element reads are Integers; where flash is not the limit the site tests
        // for an immediate itself rather than call to find out.
        static inline void bc2cpp_keep(mrb_state* M, mrb_value v) {
        #if defined(__GNUC__) && !defined(__OPTIMIZE_SIZE__)
          if (mrb_immediate_p(v)) return;
        #endif
          bc2cpp_root_value_first(v, M);
        }
        // An immediate old value is never freed, so rooting it is a no-op (bc2cpp_root's own first test);
        // testing here avoids the noinline root call for the common immediate old value.
        static inline void bc2cpp_keep_old(mrb_state* M, mrb_value old) {
          if (!mrb_immediate_p(old)) bc2cpp_root_kept(old, M);
        }
      CPP
    end
    puts <<~'CPP'
      // KEEP_OLD_BATCH (keep_old_batch.rb): the roots of a run of slot stores, in one call.
      [[gnu::noinline]] inline void bc2cpp_keep_olds2(mrb_value a, mrb_value b, mrb_state* M) {
        bc2cpp_root_kept(a, M);
        bc2cpp_root_kept(b, M);
      }
      [[gnu::noinline]] inline void bc2cpp_keep_olds3(mrb_value a, mrb_value b, mrb_value c, mrb_state* M) {
        bc2cpp_root_kept(a, M);
        bc2cpp_root_kept(b, M);
        bc2cpp_root_kept(c, M);
      }
      // The elements ary[head, len) an Array store is about to drop, with mrb_ary_splice's own clamping.
      static inline void bc2cpp_keep_old_range(mrb_state* M, mrb_value ary, mrb_int head, mrb_int len) {
        if (!mrb_array_p(ary)) return;
        mrb_int alen = RARRAY_LEN(ary);
        if (head < 0) head += alen;
        if (head < 0 || head >= alen || len <= 0) return;
        if (len > alen - head) len = alen - head;
        const mrb_value* p = RARRAY_PTR(ary) + head;
        for (mrb_int i = 0; i < len; i++) bc2cpp_keep_old(M, p[i]);
      }
    CPP
  end
  print HashInplaceIter::RUNTIME if HashInplaceIter.on?
  print HashInplaceIter::VERIFY_RUNTIME if HashInplaceIter.on? && HashInplaceIter.verify?
  puts <<~'CPP'
    // Stores that look the old value up first. mrb_hash_fetch, not mrb_hash_get: a default proc must not run.
    static inline void bc2cpp_iv_set(mrb_state* M, mrb_value obj, mrb_sym id, mrb_value v) {
    #ifndef BC2CPP_NO_GC_KEEP_OVERWRITTEN
      bc2cpp_keep_old(M, mrb_iv_get(M, obj, id));
    #endif
      mrb_iv_set(M, obj, id, v);
    }
    // EMBED_STORE_OUTLINED (codegen_ivar_poly.rb ivar_set_code, and the synthesized attr writers of codegen_emit.rb):
    // an embedded mrb_value slot's store, the same frozen test, keep of the old value, store and write barrier as the
    // inline form, in one out-of-line copy. It returns the stored value, so a writer returns through it.
  CPP
  puts '#define BC2CPP_NO_EMBED_STORE_IMMEDIATE 1' if ENV['BC2CPP_EMBED_STORE_IMMEDIATE'] == '0'
  puts <<~'CPP'
    // EMBED_STORE_IMMEDIATE: an immediate over an immediate has no old value to keep and no barrier, so that store
    // (most of them: counters, flags, pixels) returns before the full form's register saves. The full form is its
    // own function, so the test runs without a frame. BC2CPP_EMBED_STORE_IMMEDIATE=0 drops the test.
    [[maybe_unused, gnu::noinline]] static mrb_value bc2cpp_embed_store_full(mrb_state* M, mrb_value obj, mrb_value* slot, mrb_value v) {
      if (!bc2cpp_stores_itself(*slot, v)) bc2cpp_keep_old(M, *slot);
      *slot = v;
      mrb_field_write_barrier_value(M, (struct RBasic*)mrb_obj_ptr(obj), v);
      return v;
    }
    [[maybe_unused, gnu::noinline]] static mrb_value bc2cpp_embed_store_unfrozen(mrb_state* M, mrb_value obj, mrb_value* slot, mrb_value v) {
    #ifndef BC2CPP_NO_EMBED_STORE_IMMEDIATE
      if (mrb_immediate_p(*slot) && mrb_immediate_p(v)) { *slot = v; return v; }
    #endif
      return bc2cpp_embed_store_full(M, obj, slot, v);
    }
    [[maybe_unused, gnu::noinline]] static mrb_value bc2cpp_embed_store(mrb_state* M, mrb_value obj, mrb_value* slot, mrb_value v) {
      if (mrb_unlikely(mrb_frozen_p(mrb_obj_ptr(obj)))) mrb_check_frozen(M, mrb_obj_ptr(obj));
      return bc2cpp_embed_store_unfrozen(M, obj, slot, v);
    }
    // EMBED_STORE_AT: the slot as obj's struct offset in alignof(mrb_value) units, value first (mostly the result of
    // the call just before, in the first argument register), so a site neither loads DATA_PTR nor moves the value.
    // Where flash is not the limit (as HOT_INLINE), the immediate test is the site's own and only the rest is a call.
    #if defined(__GNUC__) && !defined(__OPTIMIZE_SIZE__) && !defined(BC2CPP_NO_EMBED_STORE_IMMEDIATE)
    [[maybe_unused, gnu::noinline]] static void bc2cpp_embed_store_at_full(mrb_state* M, mrb_value v, mrb_value obj, uint32_t at) {
      bc2cpp_embed_store_full(M, obj, (mrb_value*)((char*)DATA_PTR(obj) + at * alignof(mrb_value)), v);
    }
    [[maybe_unused]] static inline void bc2cpp_embed_store_at_unfrozen(mrb_state* M, mrb_value v, mrb_value obj, uint32_t at) {
      mrb_value* slot = (mrb_value*)((char*)DATA_PTR(obj) + at * alignof(mrb_value));
      if (mrb_immediate_p(*slot) && mrb_immediate_p(v)) { *slot = v; return; }
      bc2cpp_embed_store_at_full(M, v, obj, at);
    }
    #else
    [[maybe_unused, gnu::noinline]] static void bc2cpp_embed_store_at_unfrozen(mrb_state* M, mrb_value v, mrb_value obj, uint32_t at) {
      mrb_value* slot = (mrb_value*)((char*)DATA_PTR(obj) + at * alignof(mrb_value));
    #ifndef BC2CPP_NO_EMBED_STORE_IMMEDIATE
      if (mrb_immediate_p(*slot) && mrb_immediate_p(v)) { *slot = v; return; }
    #endif
      bc2cpp_embed_store_full(M, obj, slot, v);
    }
    #endif
    [[maybe_unused, gnu::noinline]] static void bc2cpp_embed_store_at(mrb_state* M, mrb_value v, mrb_value obj, uint32_t at) {
      if (mrb_unlikely(mrb_frozen_p(mrb_obj_ptr(obj)))) mrb_check_frozen(M, mrb_obj_ptr(obj));
      bc2cpp_embed_store_at_unfrozen(M, v, obj, at);
    }
    static inline void bc2cpp_gv_set(mrb_state* M, mrb_sym id, mrb_value v) {
    #ifndef BC2CPP_NO_GC_KEEP_OVERWRITTEN
      bc2cpp_keep_old(M, mrb_gv_get(M, id));
    #endif
      mrb_gv_set(M, id, v);
    }
    static inline void bc2cpp_hash_aset(mrb_state* M, mrb_value h, mrb_value k, mrb_value v) {
    #ifndef BC2CPP_NO_GC_KEEP_OVERWRITTEN
      if (mrb_hash_size(M, h) > 0) bc2cpp_keep_old(M, mrb_hash_fetch(M, h, k, mrb_nil_value()));
    #endif
      mrb_hash_set(M, h, k, v);
    }
    // mrb_ary_set without the root, for stores that only move values around inside a fresh temporary.
    static inline void bc2cpp_raw_ary_set(mrb_state* M, mrb_value ary, mrb_int n, mrb_value v) { mrb_ary_set(M, ary, n, v); }
    static inline void bc2cpp_mrb_ary_set(mrb_state* M, mrb_value ary, mrb_int n, mrb_value v) {
      if (!bc2cpp_stores_itself(mrb_ary_entry(ary, n), v)) bc2cpp_keep_old(M, mrb_ary_entry(ary, n));
      mrb_ary_set(M, ary, n, v);
    }
    static inline mrb_value bc2cpp_mrb_ary_splice(mrb_state* M, mrb_value ary, mrb_int head, mrb_int len, mrb_value rpl) {
      bc2cpp_keep_old_range(M, ary, head, len);
      return mrb_ary_splice(M, ary, head, len, rpl);
    }
    static inline mrb_value bc2cpp_mrb_ary_clear(mrb_state* M, mrb_value ary) {
      bc2cpp_keep_old_range(M, ary, 0, RARRAY_LEN(ary));
      return mrb_ary_clear(M, ary);
    }
    static inline void bc2cpp_mrb_ary_replace(mrb_state* M, mrb_value ary, mrb_value other) {
      bc2cpp_keep_old_range(M, ary, 0, RARRAY_LEN(ary));
      mrb_ary_replace(M, ary, other);
    }
    #ifndef BC2CPP_NO_GC_KEEP_OVERWRITTEN
    #define mrb_ary_set bc2cpp_mrb_ary_set
    #define mrb_ary_splice bc2cpp_mrb_ary_splice
    #define mrb_ary_clear bc2cpp_mrb_ary_clear
    #define mrb_ary_replace bc2cpp_mrb_ary_replace
    #endif
  CPP
  # HOT_INLINE: the per-element Array helpers (bc2cpp_ary_entry/push/set, bc2cpp_getidx's front) are a few
  # instructions, but GCC's -O3 inliner drops them from large callers and pays a call per element. -Os builds
  # (the flash-bound boards) keep the compiler's choice. See docs/bc2cpp-hot-inline.md.
  puts <<~'CPP'
    #if defined(__GNUC__) && !defined(__OPTIMIZE_SIZE__)
    #define BC2CPP_HOT_INLINE __attribute__((always_inline))
    #else
    #define BC2CPP_HOT_INLINE
    #endif
  CPP
  # KEEP_FUSE (keep_fuse.rb): a read's `_kept` form is one shared call where flash is the limit, inline elsewhere.
  if KeepFuse.enabled?
    puts <<~'CPP'
      #if defined(__GNUC__) && defined(__OPTIMIZE_SIZE__)
      #define BC2CPP_KEPT_FN __attribute__((noinline))
      #elif defined(__GNUC__)
      #define BC2CPP_KEPT_FN __attribute__((always_inline))
      #else
      #define BC2CPP_KEPT_FN
      #endif
    CPP
    print KeepFuse.wrapper('mrb_hash_get', 'mrb_value h, mrb_value k', 'h, k')
  end
  # TAGGED_FIXNUM (tagged_fixnum.rb): the Fixnum pair test and the word-level arithmetic and compares.
  print TaggedFixnum::PRELUDE
  print CodeGen::EQQ_PRELUDE
  # RESPOND_TO_PHANTOM (closed build): see CodeGen#respond_to_phantom_runtime.
  if StaticDispatchLists.closed_build? || !ENV.fetch('BC2CPP_UNREGISTERED_EXTRA', '').empty?
    puts CodeGen.respond_to_phantom_runtime
  end
  # EXCEPTION_BREAK_SUPPORT: the exception a BLOCK_FALLBACK BREAK throws and the
  # call-site glue catches (mruby is built with MRB_USE_CXX_EXCEPTION). Always
  # emitted: a header-only struct with nothing to link.
  # BLOCK_SEMANTICS: each carries the token of the frame it unwinds
  # to, so a catch takes only its own.
  puts 'struct bc2cpp_block_break { mrb_value value; mrb_int token; };'
  # EXCEPTION_RETURN_SUPPORT: a DIFFERENT type from bc2cpp_block_break, so the
  # method-level catch and the per-call-site catch never catch each other's
  # exception (exact C++ catch matching).
  puts 'struct bc2cpp_method_return { mrb_value value; mrb_int token; };'
  # A `break` or `return` of a strict proc (Kernel#lambda over a block) only
  # leaves the proc; caught by its entry function.
  puts 'struct bc2cpp_proc_exit { mrb_value value; };'
  # VM_UNWIND_RESTORE: bc2cpp_block_break / bc2cpp_method_return are foreign
  # C++ exceptions, which mruby's own MRB_TRY/MRB_CATCH (`catch (mrb_jmpbuf*)`)
  # does not intercept. When one unwinds through real VM frames (a compiled block
  # that returns or breaks out of a Ruby-defined iterator such as `each`),
  # mrb_vm_exec/mrb_funcall_with_block never run their cleanup: mrb->jmp points
  # at a dead frame and the callinfo stack keeps every frame pushed since, which
  # trips mrb_vm_run's `c->ci == c->cibase || ...` assertion. Every catch site
  # takes a mark before its `try` and restores it here, as bc2cpp_protect does
  # for an mruby exception: reset mrb->jmp and pop the leftover callinfos,
  # unsharing each popped frame's env as the VM's cipop does.
  # FRAME_FREE: which found natives a call runs without a frame (native_frame_use.rb).
  # SYM_TABLES: the runtime's name tables below are symbols (SymbolCache.sym_tables?).
  puts "#ifndef BC2CPP_SYM_NAMES\n#define BC2CPP_SYM_NAMES #{SymbolCache.sym_tables? ? 1 : 0}\n#endif"
  puts NativeFrameUse.cpp_source(StaticDispatchLists.current(required: false).frame_free,
                                 ram: StaticDispatchLists.current(required: false).frame_free_ram)
  puts <<~'CPP'.sub("// ENTRY_GLUE_CFUNC_RESULT\n") { EntryGlue.cfunc_result_runtime + EntryGlue.args_runtime }
    struct Bc2cppVmMark { struct mrb_jmpbuf* jmp; ptrdiff_t ci_index; };
    static inline Bc2cppVmMark bc2cpp_vm_mark(mrb_state* M) {
      return { M->jmp, M->c->ci - M->c->cibase };
    }
    // A frame-local block (Bc2cppBlock) dies with its C++ frame, but the callinfo naming it stays until a catch site pops it, and
    // popping a frame allocates (env unshare). GC stays off from the catch's start until the stale frames are gone, so
    // mark_context never reads a dead ci->proc.
    struct Bc2cppGcPause {
      mrb_state* M;
      mrb_bool was;
      explicit Bc2cppGcPause(mrb_state* m) : M(m), was(m->gc.disabled) { m->gc.disabled = TRUE; }
      ~Bc2cppGcPause() { M->gc.disabled = was; }
      Bc2cppGcPause(const Bc2cppGcPause&) = delete;
      Bc2cppGcPause& operator=(const Bc2cppGcPause&) = delete;
    };
    // The VM's cipop: unshare the frame's env, orphan its block, drop the frame.
    static void bc2cpp_ci_pop(mrb_state* M) {
      struct mrb_context* c = M->c;
      mrb_callinfo* ci = c->ci;
      mrb_vm_ci_env_clear(M, ci);
      struct RProc* blk = ci->blk;
      if (blk && !MRB_PROC_STRICT_P(blk) && MRB_PROC_ENV(blk) == mrb_vm_ci_env(&ci[-1])) {
        blk->flags |= MRB_PROC_ORPHAN;
      }
      c->ci--;
    }
    static void bc2cpp_vm_restore(mrb_state* M, const Bc2cppVmMark& mark) {
      M->jmp = mark.jmp;
      struct mrb_context* c = M->c;
      {
        Bc2cppGcPause pause(M);
        while (c->ci - c->cibase > mark.ci_index) bc2cpp_ci_pop(M);
      }
      if (M->errinfo && (c->ci - c->cibase) < M->errinfo_ci_depth) M->errinfo = NULL;
    }
    // ADR 0266: a break or return may only unwind to a frame still on the C++
    // stack; the frames that can be one are chained, each with a token that a
    // block keeps in its env. A block outliving its frame (a stored or returned
    // proc) finds no live token and raises LocalJumpError, as the VM does.
    // Tokens are 30-bit serials, so a stale one matches a live frame only after
    // 2^30 frames.
    struct Bc2cppFrame { mrb_int token; Bc2cppFrame* parent; };
    static Bc2cppFrame* bc2cpp_break_frames = nullptr;
    static Bc2cppFrame* bc2cpp_return_frames = nullptr;
    static mrb_int bc2cpp_frame_serial = 0;
    struct Bc2cppFrameGuard {
      Bc2cppFrame frame;
      Bc2cppFrame** head;
      explicit Bc2cppFrameGuard(Bc2cppFrame** h) : head(h) {
        bc2cpp_frame_serial = bc2cpp_frame_serial % 0x3fffffff + 1;
        frame.token = bc2cpp_frame_serial;
        frame.parent = *h;
        *h = &frame;
      }
      ~Bc2cppFrameGuard() { *head = frame.parent; }
      Bc2cppFrameGuard(const Bc2cppFrameGuard&) = delete;
      Bc2cppFrameGuard& operator=(const Bc2cppFrameGuard&) = delete;
    };
    static bool bc2cpp_frame_live(const Bc2cppFrame* head, mrb_value token) {
      if (!mrb_integer_p(token)) return false;
      for (const Bc2cppFrame* f = head; f; f = f->parent) if (f->token == mrb_integer(token)) return true;
      return false;
    }
    // The method frame a block built right now returns to; 0 (never live) if none.
    static inline mrb_value bc2cpp_return_token(mrb_state* M) {
      return mrb_int_value(M, bc2cpp_return_frames ? bc2cpp_return_frames->token : 0);
    }
    [[noreturn]] static void bc2cpp_break(mrb_state* M, mrb_value value, mrb_value token) {
      if (!bc2cpp_frame_live(bc2cpp_break_frames, token)) {
        mrb_raise(M, mrb_exc_get_id(M, mrb_intern_lit(M, "LocalJumpError")), "break from proc-closure");
      }
      throw bc2cpp_block_break{ value, mrb_integer(token) };
    }
    [[noreturn, maybe_unused]] static void bc2cpp_return_from_block(mrb_state* M, mrb_value value, mrb_value token) {
      if (!bc2cpp_frame_live(bc2cpp_return_frames, token)) {
        mrb_raise(M, mrb_exc_get_id(M, mrb_intern_lit(M, "LocalJumpError")), "unexpected return");
      }
      throw bc2cpp_method_return{ value, mrb_integer(token) };
    }
    // ADR 0266: OP_ENTER reports every positional arity error as `expected
    // <mandatory>` (vm.c argnum_error); mrb_get_args would say `1+` or `1..2`.
    // A call carrying keywords is left to mrb_get_args, which folds them in.
    static inline void bc2cpp_check_argc(mrb_state* M, mrb_int min, mrb_int max) {
      mrb_int argc = mrb_get_argc(M);
      if (M->c->ci->nk == 0 && (argc < min || (max >= 0 && argc > max))) mrb_argnum_error(M, argc, min, min);
    }
    // CFUNC_RESULT_ROOT: the VM's cfunc epilogue drops the arena to its saved index and, if the arena grew, reallocs it
    // (a quarter per call) before storing the result; a GC there (MRB_GC_STRESS) would free a fresh result, and the later
    // steps would free the result of an unrelated cfunc. So a grown arena is dropped to the entry index and shrunk to its
    // floor here, with the result rooted in a global meanwhile; the VM's epilogue then has nothing left to realloc.
    // The global is cleared once the reallocs are done, or it would keep the last such result alive for good.
    // ENTRY_GLUE_CFUNC_RESULT
    // STEP_KEYWORDS: the same check for a method that takes keywords, whose keyword Hash is never a positional argument.
    // vm.c argnum_error counts a lone keyword Hash as the one argument given.
    static inline void bc2cpp_check_argc_kw(mrb_state* M, mrb_int min, mrb_int max) {
      mrb_int argc = mrb_get_argc(M);
      if (argc >= min && (max < 0 || argc <= max)) return;
      mrb_callinfo* ci = M->c->ci;
      if (argc == 0 && ci->nk != 0 && mrb_hash_p(ci->stack[1]) && !mrb_hash_empty_p(M, ci->stack[1])) argc++;
      mrb_argnum_error(M, argc, min, min);
    }
    // DECLARED_RETURN_GUARD (ADR 0455): a declared return or parameter type was trusted as a fact, and the value is
    // another type. Log, then raise BC2cppDeclarationViolation < StandardError (not a NoMethodError, so a program's
    // `rescue NoMethodError` cannot hide it). Never dispatches. -DBC2CPP_NOMETHOD_VERIFY aborts instead.
    #ifdef BC2CPP_NOMETHOD_VERIFY
    #include <stdio.h>
    #include <stdlib.h>
    #endif
    // STDERR_REPORT: the one place a failure report is printed, as `$stderr.puts prefix + msg`. An IO whose #puts is the
    // gem's own is written directly; any other $stderr (a StringIO, a user object) is sent `puts` by name, once, here.
    [[maybe_unused, gnu::cold, gnu::noinline]] static void bc2cpp_stderr_report(mrb_state* M, const char* prefix, mrb_value msg) {
      mrb_value err = mrb_gv_get(M, mrb_intern_lit(M, "$stderr"));
      mrb_value line = mrb_str_plus(M, mrb_str_new_cstr(M, prefix), msg);
      mrb_gc_protect(M, line);
    #ifdef HAVE_MRUBY_IO_GEM
      mrb_value written;
      if (mrb_io_puts_direct(M, err, 1, &line, &written)) return;
    #endif
      mrb_sym puts_id = mrb_intern_lit(M, "puts");
      if (mrb_respond_to(M, err, puts_id)) mrb_funcall_id(M, err, puts_id, 1, line);
    }
    [[maybe_unused, noreturn, gnu::cold, gnu::noinline]] static void bc2cpp_declaration_violation(mrb_state* M, mrb_value msg) {
      bc2cpp_stderr_report(M, "[RPG2k] ", msg);
      struct RClass* klass = mrb_define_class(M, "BC2cppDeclarationViolation", M->eStandardError_class);
      mrb_exc_raise(M, mrb_exc_new_str(M, klass, msg));
    }
    [[maybe_unused, noreturn, gnu::cold, gnu::noinline]] static void bc2cpp_declared_return_violation(mrb_state* M, mrb_value value, const char* method, const char* declared) {
    #ifdef BC2CPP_NOMETHOD_VERIFY
      fprintf(stderr, "bc2cpp: NOMETHOD_VERIFY: declared return violated: %s returned %s, declared -> %s\n", method, mrb_obj_classname(M, value), declared);
      fflush(stderr);
      abort();
    #endif
      bc2cpp_declaration_violation(M, mrb_format(M, "declaration violation: %s returned %T, declared -> %s", method, value, declared));
    }
    [[maybe_unused, noreturn, gnu::cold, gnu::noinline]] static void bc2cpp_declared_param_violation(mrb_state* M, mrb_value value, const char* method, int position, const char* declared) {
    #ifdef BC2CPP_NOMETHOD_VERIFY
      fprintf(stderr, "bc2cpp: NOMETHOD_VERIFY: declared parameter violated: %s argument %d is %s, declared %s\n", method, position, mrb_obj_classname(M, value), declared);
      fflush(stderr);
      abort();
    #endif
      bc2cpp_declaration_violation(M, mrb_format(M, "declaration violation: %s argument %d is %T, declared %s", method, position, value, declared));
    }
    [[maybe_unused, noreturn, gnu::cold, gnu::noinline]] static void bc2cpp_declared_keyword_violation(mrb_state* M, mrb_value value, const char* method, const char* declared) {
    #ifdef BC2CPP_NOMETHOD_VERIFY
      fprintf(stderr, "bc2cpp: NOMETHOD_VERIFY: declared keyword violated: %s keyword is %s, declared %s\n", method, mrb_obj_classname(M, value), declared);
      fflush(stderr);
      abort();
    #endif
      bc2cpp_declaration_violation(M, mrb_format(M, "declaration violation: %s keyword is %T, declared %s", method, value, declared));
    }
    [[maybe_unused, noreturn, gnu::cold, gnu::noinline]] static void bc2cpp_declared_ivar_violation(mrb_state* M, mrb_value value, const char* ivar, const char* declared) {
    #ifdef BC2CPP_NOMETHOD_VERIFY
      fprintf(stderr, "bc2cpp: NOMETHOD_VERIFY: declared instance variable violated: %s was assigned %s, declared %s\n", ivar, mrb_obj_classname(M, value), declared);
      fflush(stderr);
      abort();
    #endif
      bc2cpp_declaration_violation(M, mrb_format(M, "declaration violation: %s was assigned %T, declared %s", ivar, value, declared));
    }
    [[maybe_unused, gnu::noinline]] static bool bc2cpp_ary_all_kind_p(mrb_state* M, mrb_value v, int kind, bool nil_ok) {
      if (!mrb_array_p(v)) return false;
      mrb_int n = RARRAY_LEN(v);
      for (mrb_int i = 0; i < n; ++i) {
        mrb_value e = mrb_ary_ref(M, v, i);
        if (nil_ok && mrb_nil_p(e)) continue;
        bool ok = false;
        switch (kind) {
          case 0: ok = mrb_fixnum_p(e); break;
          case 1: ok = mrb_float_p(e); break;
          case 2: ok = mrb_symbol_p(e); break;
          case 3: ok = mrb_string_p(e); break;
          case 4: ok = mrb_array_p(e); break;
          case 5: ok = mrb_hash_p(e); break;
          case 6: ok = (mrb_true_p(e) || mrb_false_p(e)); break;
          default: break;
        }
        if (!ok) return false;
      }
      return true;
    }
    [[maybe_unused, gnu::noinline]] static bool bc2cpp_ary_all_class_p(mrb_state* M, mrb_value v, struct RClass* cls, bool nil_ok) {
      if (!mrb_array_p(v)) return false;
      mrb_int n = RARRAY_LEN(v);
      for (mrb_int i = 0; i < n; ++i) {
        mrb_value e = mrb_ary_ref(M, v, i);
        if (nil_ok && mrb_nil_p(e)) continue;
        if (!bc2cpp_class_is(M, e, cls)) return false;
      }
      return true;
    }
    [[maybe_unused, gnu::cold, gnu::noinline]] static void bc2cpp_declared_ivar_nil_violation(mrb_state* M, mrb_value value, const char* ivar, const char* declared) {
      if (mrb_nil_p(value)) return;
      bc2cpp_declared_ivar_violation(M, value, ivar, declared);
    }
    // TRUST_DECLARED (BC2CPP_TRUST_DECLARED): a build that trusts its declarations takes each violation as one that
    // cannot happen, so the guard is an assumption the compiler may use, not a check: a wrong declaration is undefined
    // behaviour there, not this error.
    #ifdef BC2CPP_TRUST_DECLARED
    #define bc2cpp_declared_return_violation(...) __builtin_unreachable()
    #define bc2cpp_declared_param_violation(...) __builtin_unreachable()
    #define bc2cpp_declared_keyword_violation(...) __builtin_unreachable()
    #define bc2cpp_declared_ivar_violation(...) __builtin_unreachable()
    #endif
    [[maybe_unused, gnu::cold, gnu::noinline]] static void bc2cpp_declared_ivar_int_violation(mrb_state* M, mrb_value value, const char* ivar, const char* declared) {
      if (mrb_bigint_p(value)) return;
      bc2cpp_declared_ivar_violation(M, value, ivar, declared);
    }
    [[maybe_unused, gnu::cold, gnu::noinline]] static void bc2cpp_declared_ivar_int_nil_violation(mrb_state* M, mrb_value value, const char* ivar, const char* declared) {
      if (mrb_nil_p(value) || mrb_bigint_p(value)) return;
      bc2cpp_declared_ivar_violation(M, value, ivar, declared);
    }
    // TRUST_DECLARED: these forms return for nil or a Bignum alone; any other value is a violation too.
    #ifdef BC2CPP_TRUST_DECLARED
    #define bc2cpp_declared_ivar_nil_violation(m, v, ...) (mrb_nil_p(v) ? (void)0 : __builtin_unreachable())
    #define bc2cpp_declared_ivar_int_violation(m, v, ...) (mrb_bigint_p(v) ? (void)0 : __builtin_unreachable())
    #define bc2cpp_declared_ivar_int_nil_violation(m, v, ...) \
      ((mrb_nil_p(v) || mrb_bigint_p(v)) ? (void)0 : __builtin_unreachable())
    #endif
    // Kernel#lambda flags a copy of the RProc strict after the block was built.
    static inline bool bc2cpp_proc_strict_p(mrb_state* M) {
      const struct RProc* p = M->c->ci->proc;
      return p && MRB_PROC_STRICT_P(p);
    }
    // BLOCK_DIRECT_ENTRY (ADR 0271): a compiled block without break or return has a direct entry
    // taking its captured environment and arguments. Its proc is a cfunc proc over this one
    // function (inline: one address in every translation unit of the link) with the entry as the
    // second-to-last env slot, so a yield from compiled code calls the entry without a VM frame, and
    // anything else (an interpreted iterator, a Fiber) reaches it through the VM like any cfunc.
    typedef mrb_value (*Bc2cppBlockEntry)(mrb_state*, struct REnv*, bool, mrb_int, const mrb_value*);
    static inline Bc2cppBlockEntry bc2cpp_block_entry(struct REnv* e) {
      return reinterpret_cast<Bc2cppBlockEntry>(static_cast<uintptr_t>(mrb_integer(e->stack[MRB_ENV_LEN(e) - 2])));
    }
    // BLOCK_SELF_WORLD (ADR 0477): a compiled block body reads `self` from its env (slot 0, the self of the frame
    // that built it), whatever self the VM passes the cfunc. The VM passes, for a cfunc proc:
    //   * a yield (mrb_yield/mrb_yield_argv via mrb_proc_get_self): nil, with Object as the target class;
    //   * Proc#call (OP_CALL) and OP_BLKCALL: the proc itself, with the proc's own target class;
    //   * a rebinder (mrb_yield_with_class: instance_eval/exec, class_eval/exec, Class.new, Struct.new, ...): the new
    //     self, with its singleton class or the module (nil's is NilClass, never Object);
    //   * a method dispatch of a define_method body: the receiver, with the method's owner; the body is a strict
    //     copy of the proc, which only the method table holds.
    // The last two run the body under another object, which the compiled body cannot honour: a closed-world
    // violation, raised before the body runs. A nil receiver of a method defined on Object looks like a yield, so a
    // strict proc there is told apart by the method table. Emitted only where the world does not prove that no
    // rebinder ever receives a compiled block (BlockSelfWorld).
    [[maybe_unused, noreturn, gnu::cold, gnu::noinline]] static void bc2cpp_block_self_violation(mrb_state* M, mrb_value self, const struct RProc* p, const char* block) {
      const struct REnv* e = MRB_PROC_ENV(p);
      const char* where = block ? block : mrb_sym_name(M, e->mid);
    #ifdef BC2CPP_NOMETHOD_VERIFY
      fprintf(stderr, "bc2cpp: NOMETHOD_VERIFY: compiled block of %s run under another self (%s)\n", where ? where : "?", mrb_obj_classname(M, self));
      fflush(stderr);
      abort();
    #endif
      mrb_value msg = mrb_format(M, "closed-world guard violation: compiled block of %s run under %T instead of its creator's self (BLOCK_SELF_WORLD)", where ? where : "?", self);
      bc2cpp_stderr_report(M, "[RPG2k] ", msg);
      struct RClass* klass = mrb_define_class(M, "BC2cppGuardViolation", mrb_exc_get_id(M, mrb_intern_lit(M, "NoMethodError")));
      mrb_exc_raise(M, mrb_exc_new_str(M, klass, msg));
    }
    static inline bool bc2cpp_proc_method_body_p(mrb_state* M, mrb_value self, mrb_sym mid, const struct RProc* p) {
      struct RClass* c = mrb_class(M, self);
      mrb_method_t m = bc2cpp_find_method(M, &c, mid);
      return !MRB_METHOD_UNDEF_P(m) && MRB_METHOD_PROC_P(m) && MRB_METHOD_PROC(m) == p;
    }
    static inline void bc2cpp_block_self_check(mrb_state* M, mrb_value self, const char* block) {
      const mrb_callinfo* ci = M->c->ci;
      const struct RProc* p = ci->proc;
      if (mrb_obj_eq(M, self, MRB_PROC_ENV(p)->stack[0])) return;
      struct RClass* tc = mrb_vm_ci_target_class(ci);
      if (mrb_nil_p(self) && tc == M->object_class &&
          (!MRB_PROC_STRICT_P(p) || !bc2cpp_proc_method_body_p(M, self, ci->mid, p))) return;
      if (mrb_proc_p(self) && mrb_proc_ptr(self) == p && tc == MRB_PROC_TARGET_CLASS(p)) return;
      bc2cpp_block_self_violation(M, self, p, block);
    }
    // The last env slot of a direct-entry block: bit 0 YIELD_FREE (ADR 0283), bit 1 the BLOCK_SELF_WORLD check.
    static const mrb_int BC2CPP_BLOCK_YIELD_FREE = 1;
    static const mrb_int BC2CPP_BLOCK_SELF_CHECK = 2;
    // STRICT_ARITY_FLAG: bits 4..15 of the flag word are 1 + the mandatory count of an entry that leaves the strict
    // (lambda) arity check to its caller; only this thunk and bc2cpp_yield_argv call an entry with strict possibly true.
    [[gnu::noinline]] static void bc2cpp_block_strict_arity(mrb_state* M, const struct REnv* e, mrb_int argc) {
      const mrb_int a = (mrb_integer(e->stack[MRB_ENV_LEN(e) - 1]) >> 4) & 0xfff;
      if (a && argc != a - 1) mrb_argnum_error(M, argc, a - 1, a - 1);
    }
    inline mrb_value bc2cpp_block_thunk(mrb_state* M, mrb_value self) {
      const struct RProc* p = M->c->ci->proc;
      const struct REnv* e = MRB_PROC_ENV(p);
      if (mrb_integer(e->stack[MRB_ENV_LEN(e) - 1]) & BC2CPP_BLOCK_SELF_CHECK) bc2cpp_block_self_check(M, self, nullptr);
      // Plain positional args stay on the VM stack for the call, which keeps them alive; a C copy survives the stack
      // moving, so they need no Array (mrb_get_args "*" makes one a yield).
      const mrb_callinfo* ci = M->c->ci;
      if (!M->direct_call && ci->nk == 0 && ci->n <= 8) {
        mrb_value args[8];
        const mrb_int n = ci->n;
        for (mrb_int i = 0; i < n; ++i) args[i] = ci->stack[1 + i];
        if (MRB_PROC_STRICT_P(p)) bc2cpp_block_strict_arity(M, e, n);
        return bc2cpp_block_entry(MRB_PROC_ENV(p))(M, MRB_PROC_ENV(p), MRB_PROC_STRICT_P(p), n, args);
      }
      mrb_value* argv;
      mrb_int argc;
      mrb_get_args(M, "*", &argv, &argc);
      if (MRB_PROC_STRICT_P(p)) bc2cpp_block_strict_arity(M, e, argc);
      return bc2cpp_block_entry(MRB_PROC_ENV(p))(M, MRB_PROC_ENV(p), MRB_PROC_STRICT_P(p), argc, argv);
    }
    // The one place a compiled block site makes a heap RProc (an escaping block; Bc2cppBlock::proc is the lazy form).
    static inline struct RProc* bc2cpp_heap_proc(mrb_state* M, mrb_func_t fn, mrb_int len, const mrb_value* env) {
      return mrb_proc_new_cfunc_with_env(M, fn, len, env);
    }
    // Bc2cppBlock (docs/bc2cpp-stack-blocks.md, "The C++ block"): a direct-entry block as a C++ value, a red RProc and
    // REnv laid out as mrb_proc_new_cfunc_with_env builds them, over the env array of the site (entry, self and captured
    // slots), in the caller's frame: no allocation. A callee that only calls its block takes value(). The RProc
    // wrapper is made on demand, where the block is handed to code that may keep it: proc(). Red, so the GC never
    // marks, gray-lists or sweeps it. Under ASan (or BC2CPP_STACK_BLOCK_MALLOC) the storage is malloc'd and freed at the
    // end of the scope, so a reference that outlives it is a heap-use-after-free that ASan reports with the free site.
#if defined(BC2CPP_STACK_BLOCK_MALLOC) || defined(__SANITIZE_ADDRESS__)
#define BC2CPP_BLOCK_MALLOC 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define BC2CPP_BLOCK_MALLOC 1
#endif
#endif
    static mrb_value bc2cpp_env_block(mrb_state* M, mrb_value blk);
    struct Bc2cppBlock {
      mrb_state* M_;
      mrb_func_t fn_;
      mrb_int len_;
      const mrb_value* env_vals_;
#ifdef BC2CPP_BLOCK_MALLOC
      struct RProc* proc_;
      struct REnv* env_;
      mrb_value* vals_;
      Bc2cppBlock(mrb_state* M, mrb_func_t fn, mrb_int len, mrb_value* stack) : M_(M), fn_(fn), len_(len), env_vals_(stack) {
        proc_ = static_cast<struct RProc*>(calloc(1, sizeof(struct RProc)));
        env_ = static_cast<struct REnv*>(calloc(1, sizeof(struct REnv)));
        vals_ = static_cast<mrb_value*>(malloc(sizeof(mrb_value) * (len > 0 ? len : 1)));
        if (len > 0) memcpy(static_cast<void*>(vals_), static_cast<const void*>(stack), sizeof(mrb_value) * len);
        init(M, *proc_, *env_, vals_, len, fn);
      }
      ~Bc2cppBlock() { free(proc_); free(env_); free(vals_); }
      mrb_value value() { return mrb_obj_value(proc_); }
#else
      struct RProc proc_;
      struct REnv env_;
      Bc2cppBlock(mrb_state* M, mrb_func_t fn, mrb_int len, mrb_value* stack) : M_(M), fn_(fn), len_(len), env_vals_(stack) {
        memset(static_cast<void*>(&proc_), 0, sizeof(proc_));
        memset(static_cast<void*>(&env_), 0, sizeof(env_));
        init(M, proc_, env_, stack, len, fn);
      }
      mrb_value value() { return mrb_obj_value(&proc_); }
#endif
      // A direct-entry block runs through bc2cpp_block_thunk; a block that breaks or returns is a plain cfunc over the same env.
      Bc2cppBlock(mrb_state* M, mrb_int len, mrb_value* stack) : Bc2cppBlock(M, bc2cpp_block_thunk, len, stack) {}
      static void init(mrb_state* M, struct RProc& proc, struct REnv& env, mrb_value* stack, mrb_int len, mrb_func_t fn) {
        env.tt = MRB_TT_ENV;
        env.gc_color = MRB_GC_RED;
        env.c = mrb_vm_ci_target_class(M->c->ci);
        env.mid = M->c->ci->mid;
        env.stack = stack;
        MRB_ENV_SET_LEN(&env, len);
        MRB_ENV_CLOSE(&env);
        proc.tt = MRB_TT_PROC;
        proc.gc_color = MRB_GC_RED;
        proc.c = M->proc_class;
        proc.flags = MRB_PROC_CFUNC_FL | MRB_PROC_ENVSET;
        proc.body.func = fn;
        proc.e.env = &env;
      }
      // The wrapper for code that may keep the block or run it by name: a heap RProc over a copy of the env values.
      mrb_value proc() {
        struct RProc* p = bc2cpp_heap_proc(M_, fn_, len_, env_vals_);
        mrb_value v = mrb_obj_value(p);
        struct REnv* e = MRB_PROC_ENV(p);
        for (mrb_int i = 0; i < len_; i++) e->stack[i] = bc2cpp_env_block(M_, e->stack[i]);
        return v;
      }
      Bc2cppBlock(const Bc2cppBlock&) = delete;
      Bc2cppBlock& operator=(const Bc2cppBlock&) = delete;
    };
    // STACK_STRINGS (codegen_stack_strings.rb): a frame-local String, red like a Bc2cppBlock, over a pool literal's
    // static bytes (MRB_STR_NOFREE, as str_new makes one over read-only data). BC2CPP_BLOCK_MALLOC: malloc'd storage
    // freed with the frame, so ASan reports a reference that outlives it.
    struct Bc2cppStackStr {
#ifdef BC2CPP_BLOCK_MALLOC
      struct RString* s_ = static_cast<struct RString*>(calloc(1, sizeof(struct RString)));
      ~Bc2cppStackStr() { free(s_); }
      struct RString* get() { return s_; }
#else
      struct RString s_;
      struct RString* get() { return &s_; }
#endif
      Bc2cppStackStr() = default;
      Bc2cppStackStr(const Bc2cppStackStr&) = delete;
      Bc2cppStackStr& operator=(const Bc2cppStackStr&) = delete;
    };
    template<size_t N> [[maybe_unused]] static inline mrb_value bc2cpp_stack_str(mrb_state* M, Bc2cppStackStr& slot, const char (&p)[N]) {
      struct RString* s = slot.get();
      s->c = M->string_class;
      s->tt = MRB_TT_STRING;
      s->gc_color = MRB_GC_RED;
      s->frozen = 0;
      s->flags = 0;
      s->as.heap.ptr = const_cast<char*>(p);
      s->as.heap.len = N - 1;
      s->as.heap.aux.capa = 0;
      RSTR_SET_TYPE(s, NOFREE);
      return mrb_obj_value(s);
    }
    // A frame-local block (a Bc2cppBlock, red) must not go into a heap env: the frame ends with the call, but the
    // env can outlive it (the arena keeps the heap RProc that holds it), and mrb_gc_mark would read the dead frame. A
    // frame-local block is copied to a heap RProc with the same entry and env values; a heap block is returned as is.
    static mrb_value bc2cpp_env_block(mrb_state* M, mrb_value blk) {
      if (mrb_type(blk) != MRB_TT_PROC) return blk;
      const struct RProc* p = mrb_proc_ptr(blk);
      if (p->gc_color != MRB_GC_RED || !MRB_PROC_CFUNC_P(p) || !MRB_PROC_ENV_P(p)) return blk;
      const struct REnv* e = MRB_PROC_ENV(p);
      struct RProc* copy = bc2cpp_heap_proc(M, p->body.func, MRB_ENV_LEN(e), e->stack);
      if (MRB_PROC_STRICT_P(p)) copy->flags |= MRB_PROC_STRICT;
      mrb_value copy_v = mrb_obj_value(copy);
      struct REnv* ce = MRB_PROC_ENV(copy);
      for (mrb_int i = 0; i < MRB_ENV_LEN(ce); i++) ce->stack[i] = bc2cpp_env_block(M, ce->stack[i]);
      return copy_v;
    }
    // YIELD_REACH (ADR 0283): the last env slot of a direct-entry block says its body, and everything
    // it can call, provably never suspends a Fiber. A compiled core iterator running such a block
    // may then stay compiled under a Fiber (its frame cannot be crossed by a yield).
    static inline bool bc2cpp_block_yield_free(mrb_value blk) {
      if (mrb_type(blk) != MRB_TT_PROC) return false;
      const struct RProc* p = mrb_proc_ptr(blk);
      if (!MRB_PROC_CFUNC_P(p) || MRB_PROC_CFUNC(p) != bc2cpp_block_thunk) return false;
      const struct REnv* e = MRB_PROC_ENV(p);
      return (mrb_integer(e->stack[MRB_ENV_LEN(e) - 1]) & BC2CPP_BLOCK_YIELD_FREE) != 0;
    }
    // PROC_SPEC: a compiled block is a C function proc, so Proc#arity would answer -1 and Proc#parameters []. Each compiled
    // block registers its ENTER word and local names under its entry (bc2cpp_proc_spec_register); the two methods answer for a
    // registered block from a stand-in irep proc that holds them, and for any other proc as mruby does.
    // PROC_SPEC_ROWS: each spec is a constant row of the image; registering keeps its address only, so the table costs
    // one pointer per block where a hash node per block cost about 30 bytes of heap.
    #include <vector>
    #include <mruby/irep.h>
    #include <mruby/opcode.h>
    // SYM_TABLES (BC2CPP_SYM_NAMES): a proc's local names are symbols, so making its stand-in interns none.
    #if BC2CPP_SYM_NAMES
    typedef mrb_sym bc2cpp_proc_name;
    #define BC2CPP_PROC_NAME_SYM(M, n) (n)
    #else
    typedef const char* bc2cpp_proc_name;
    #define BC2CPP_PROC_NAME_SYM(M, n) mrb_intern_cstr(M, n)
    #endif
    struct Bc2cppProcSpec {
      const void* key;
      const mrb_code* iseq;
      uint16_t ilen;
      uint16_t nlocals;
      const bc2cpp_proc_name* names;  // nlocals - 1 local names, then a 0
    };
    extern "C" mrb_int mrb_proc_arity(const struct RProc* p);
    // PROC_SPEC_CHUNK (proc_spec_chunk.rb): a translation unit's static rows, linked in by one registration that reads
    // none of them, so the rows may sit where static init cannot read (the Wio's QSPI flash).
    struct Bc2cppProcSpecChunk {
      const Bc2cppProcSpec* const* rows;
      uint32_t n;
      Bc2cppProcSpecChunk* next;
    };
    struct Bc2cppProcSpecs {
      std::vector<const Bc2cppProcSpec*> rows;
      Bc2cppProcSpecChunk* chunks = nullptr;  // the latest first
      bool empty() const { return rows.empty() && !chunks; }
    };
    inline Bc2cppProcSpecs& bc2cpp_proc_specs() {
      static Bc2cppProcSpecs specs;
      return specs;
    }
    [[maybe_unused]] static int bc2cpp_proc_spec_register(const Bc2cppProcSpec* row) {
      bc2cpp_proc_specs().rows.push_back(row);
      return 0;
    }
    [[maybe_unused]] static int bc2cpp_proc_spec_register(Bc2cppProcSpecChunk* chunk) {
      Bc2cppProcSpecs& specs = bc2cpp_proc_specs();
      chunk->next = specs.chunks;
      specs.chunks = chunk;
      return 0;
    }
    // BC2CPP_PROC_SPEC_ROWS=0: the row is built at static init on the heap, as before the rows.
    [[maybe_unused]] static int bc2cpp_proc_spec_register(const void* key, const mrb_code* iseq, uint16_t ilen,
                                                          uint16_t nlocals, const bc2cpp_proc_name* names) {
      return bc2cpp_proc_spec_register(new Bc2cppProcSpec{key, iseq, ilen, nlocals, names});
    }
    static const Bc2cppProcSpec* bc2cpp_proc_spec_of(const struct RProc* p) {
      if (!MRB_PROC_CFUNC_P(p) || bc2cpp_proc_specs().empty()) return nullptr;
      const void* key = (const void*)MRB_PROC_CFUNC(p);
      if (MRB_PROC_CFUNC(p) == bc2cpp_block_thunk) {
        const struct REnv* e = MRB_PROC_ENV(p);
        if (!e || MRB_ENV_LEN(e) < 3) return nullptr;
        key = (const void*)bc2cpp_block_entry(const_cast<struct REnv*>(e));
      }
      // Rows of one key describe the one block that key names, so which of them is found first cannot change an answer.
      const Bc2cppProcSpecs& specs = bc2cpp_proc_specs();
      for (auto it = specs.rows.rbegin(); it != specs.rows.rend(); ++it) {
        if ((*it)->key == key) return *it;
      }
      for (const Bc2cppProcSpecChunk* c = specs.chunks; c; c = c->next) {
        for (uint32_t i = c->n; i-- > 0;) {
          if (c->rows[i]->key == key) return c->rows[i];
        }
      }
      return nullptr;
    }
    static mrb_value bc2cpp_proc_spec_stand_in(mrb_state* M, const struct RProc* p, const Bc2cppProcSpec& spec) {
      mrb_irep* irep = mrb_add_irep(M);
      irep->iseq = spec.iseq;
      irep->ilen = spec.ilen;
      irep->nlocals = spec.nlocals;
      irep->nregs = spec.nlocals + 1;
      irep->flags |= MRB_ISEQ_NO_FREE;
      mrb_int named = 0;
      while (spec.names[named]) ++named;
      if (named > 0) {
        mrb_sym* lv = (mrb_sym*)mrb_malloc(M, sizeof(mrb_sym) * named);
        for (mrb_int i = 0; i < named; ++i) lv[i] = BC2CPP_PROC_NAME_SYM(M, spec.names[i]);
        irep->lv = lv;
      }
      struct RProc* stand_in = mrb_proc_new(M, irep);
      mrb_irep_decref(M, irep);
      if (MRB_PROC_STRICT_P(p)) stand_in->flags |= MRB_PROC_STRICT;
      return mrb_obj_value(stand_in);
    }
    static mrb_value bc2cpp_proc_arity_m(mrb_state* M, mrb_value self) {
      const Bc2cppProcSpec* spec = bc2cpp_proc_spec_of(mrb_proc_ptr(self));
      // The stand-in is a plain irep Proc: Proc#arity of it is mrb_proc_arity, so no by-name send.
      const struct RProc* p = spec ? mrb_proc_ptr(bc2cpp_proc_spec_stand_in(M, mrb_proc_ptr(self), *spec)) : mrb_proc_ptr(self);
      return mrb_int_value(M, mrb_proc_arity(p));
    }
    static mrb_func_t bc2cpp_orig_proc_parameters;
    static mrb_value bc2cpp_proc_parameters_m(mrb_state* M, mrb_value self) {
      const Bc2cppProcSpec* spec = bc2cpp_proc_spec_of(mrb_proc_ptr(self));
      if (!spec) return bc2cpp_orig_proc_parameters(M, self);
      mrb_value* argv; mrb_int argc;
      mrb_get_args(M, "*!", &argv, &argc);
      (void)argv; (void)argc;
      // The stand-in has no spec, so Proc#parameters on it is the original cfunc; call it directly.
      return bc2cpp_orig_proc_parameters(M, bc2cpp_proc_spec_stand_in(M, mrb_proc_ptr(self), *spec));
    }
    // Called once per state from the owner registration, before any compiled block runs.
    static void bc2cpp_proc_specs_install(mrb_state* M) {
      if (bc2cpp_proc_specs().empty()) return;
      mrb_sym done = mrb_intern_lit(M, "$__bc2cpp_proc_specs");
      if (mrb_test(mrb_gv_get(M, done))) return;
      mrb_gv_set(M, done, mrb_true_value());
    #ifdef BC2CPP_ROM_METHOD_TABLES
      static const mrb_mt_entry arity_rom[] = {
        MRB_MT_ENTRY(bc2cpp_proc_arity_m, MRB_SYM(arity), MRB_ARGS_NONE())
      };
      static const mrb_mt_entry parameters_rom[] = {
        MRB_MT_ENTRY(bc2cpp_proc_parameters_m, MRB_SYM(parameters), MRB_ARGS_OPT(1))
      };
      bc2cpp_mt_install(M, M->proc_class, arity_rom, 1, false);
    #else
      mrb_define_method(M, M->proc_class, "arity", bc2cpp_proc_arity_m, MRB_ARGS_NONE());
    #endif
      struct RClass* found = M->proc_class;
      mrb_method_t method = bc2cpp_find_method(M, &found, mrb_intern_lit(M, "parameters"));
      if (!MRB_METHOD_UNDEF_P(method) && MRB_METHOD_CFUNC_P(method)) {
        bc2cpp_orig_proc_parameters = MRB_METHOD_CFUNC(method);
    #ifdef BC2CPP_ROM_METHOD_TABLES
        bc2cpp_mt_install(M, M->proc_class, parameters_rom, 1, false);
    #else
        mrb_define_method(M, M->proc_class, "parameters", bc2cpp_proc_parameters_m, MRB_ARGS_OPT(1));
    #endif
      }
    }
    // STEP_CLOSURES: a function whose captured registers live in a cells Array re-grays the Array whenever it exits, so a
    // value written through a raw pointer after the Array was marked is scanned again (no write barrier sits at those stores).
    struct Bc2cppCellsGuard {
      mrb_state* M;
      mrb_value ary;
      ~Bc2cppCellsGuard() { mrb_write_barrier(M, mrb_basic_ptr(ary)); }
    };
    // SETUPVAR writes into the enclosing compiled frame, which the GC cannot see; the arena that
    // held the value is restored when the block returns (ADR 0272). Roots stay per slot address.
    static inline void bc2cpp_upvar_root(mrb_state* M, mrb_value* slot, mrb_value v) {
      if (mrb_immediate_p(v)) return;
      mrb_sym id = mrb_intern_lit(M, "$__bc2cpp_upvar_roots");
      mrb_value roots = mrb_gv_get(M, id);
      if (!mrb_hash_p(roots)) {
        roots = mrb_hash_new(M);
        mrb_gv_set(M, id, roots);
      }
      mrb_hash_set(M, roots, mrb_int_value(M, (mrb_int)((uintptr_t)slot >> 2)), v);
    }
    // The one VM entry for a proc that is not a compiled block (a native cfunc proc, a Symbol#to_proc, an irep proc).
    static inline mrb_value bc2cpp_yield_foreign(mrb_state* M, mrb_value blk, mrb_int argc, const mrb_value* argv) {
      return mrb_yield_argv(M, blk, argc, argv);
    }
    // PROC_CALL_DIRECT: one table for the whole link (C linkage, so the per-gem namespaces do not split it). Slot 0 is the
    // cfunc behind the builtin Proc#call (proc_call, static in proc.c); the rest are each gem's bc2cpp_block_thunk, since a
    // block built by one gem is called from another's code. Filled at registration, before user code can redefine `call`.
    extern "C" inline mrb_func_t* bc2cpp_proc_call_slots() {
      static mrb_func_t slots[16];
      return slots;
    }
    static void bc2cpp_proc_call_capture(mrb_state* M) {
      mrb_func_t* slots = bc2cpp_proc_call_slots();
      if (!slots[0]) {
        struct RClass* found = M->proc_class;
        mrb_method_t m = bc2cpp_find_method(M, &found, mrb_intern_lit(M, "call"));
        if (!MRB_METHOD_UNDEF_P(m) && MRB_METHOD_FUNC_P(m) && found == M->proc_class) slots[0] = MRB_METHOD_FUNC(m);
      }
      int i = 1;
      while (i < 15 && slots[i] && slots[i] != bc2cpp_block_thunk) ++i;
      if (!slots[i] && i < 15) slots[i] = bc2cpp_block_thunk;
    }
    // A direct-entry block of any compiled gem (the entry sits in its env, whichever gem built it).
    static inline bool bc2cpp_compiled_block_p(const struct RProc* p) {
      if (!MRB_PROC_CFUNC_P(p)) return false;
      const mrb_func_t* slots = bc2cpp_proc_call_slots();
      for (int i = 1; i < 16 && slots[i]; ++i) {
        if (slots[i] == MRB_PROC_CFUNC(p)) return true;
      }
      return false;
    }
    // bc2cpp_yield_foreign, minus the frame when `blk` is a compiled block with a direct entry (a lambda's arity is checked
    // here or by its entry, as in the thunk). The arena is restored and the result protected as mrb_yield_with_class does.
    static inline mrb_value bc2cpp_yield_argv(mrb_state* M, mrb_value blk, mrb_int argc, const mrb_value* argv) {
      if (mrb_type(blk) == MRB_TT_PROC) {
        struct RProc* p = mrb_proc_ptr(blk);
        if (bc2cpp_compiled_block_p(p)) {
          struct REnv* e = MRB_PROC_ENV(p);
          if (MRB_PROC_STRICT_P(p)) bc2cpp_block_strict_arity(M, e, argc);
          int ai = mrb_gc_arena_save(M);
          return bc2cpp_arena_keep(M, ai, bc2cpp_block_entry(e)(M, e, MRB_PROC_STRICT_P(p), argc, argv));
        }
      }
      // mrb_yield_argv leaves its result in no root (no arena slot, past the live stack): restore the arena and root it.
      int ai = mrb_gc_arena_save(M);
      return bc2cpp_arena_keep(M, ai, bc2cpp_yield_foreign(M, blk, argc, argv));
    }
    // True when `recv.mid` is the builtin Proc#call (or its alias `[]`) on a compiled block with a direct entry, so the
    // call is that entry. An override (Ruby-level, singleton, prepended), a private builtin or any other proc kind
    // (Method#to_proc, Symbol#to_proc, curry, a block or lambda that breaks or returns) takes the generic route.
    static inline bool bc2cpp_cfunc_proc_call_p(mrb_state* M, mrb_value recv, mrb_sym mid) {
      const struct RProc* p = mrb_proc_ptr(recv);
      mrb_func_t builtin = bc2cpp_proc_call_slots()[0];
      if (!builtin || !bc2cpp_compiled_block_p(p)) return false;
      struct RClass* c = mrb_class(M, recv);
      mrb_method_t m = bc2cpp_find_method(M, &c, mid);
      return !MRB_METHOD_UNDEF_P(m) && MRB_METHOD_FUNC_P(m) && MRB_METHOD_FUNC(m) == builtin &&
             !(m.flags & (MRB_METHOD_PRIVATE_FL | MRB_METHOD_PROTECTED_FL));
    }
    #ifdef BC2CPP_SEND_COUNT
    // SEND_COUNT (diagnostic, off by default): by-name sends tallied per (translation unit, call kind, method name) over a
    // run and appended to $BC2CPP_SEND_COUNT_FILE (stderr when unset) at exit, to rank what still dispatches by name.
    // One table for the link (C linkage), like the proc-call slots. Kinds: `send` (a dynamic call site) and `argv` (every
    // other by-name helper caller: self sends, include hooks, splat sends, ...).
    #include <stdio.h>
    #include <stdlib.h>
    #include <unordered_map>
    extern "C" inline void bc2cpp_send_counts_dump();
    // The dump is registered here, once for the link and after the table is built, so it runs before the table is destroyed.
    extern "C" inline std::unordered_map<std::string, unsigned long long>& bc2cpp_send_counts() {
      static std::unordered_map<std::string, unsigned long long> counts;
      static const bool registered = (atexit(bc2cpp_send_counts_dump), true);
      (void)registered;
      return counts;
    }
    extern "C" inline bool& bc2cpp_send_counting_inner() {
      static bool inner;
      return inner;
    }
    extern "C" inline void bc2cpp_send_counts_dump() {
      FILE* out = stderr;
      if (const char* path = getenv("BC2CPP_SEND_COUNT_FILE")) {
        if (FILE* f = fopen(path, "a")) out = f;
      }
      for (const auto& kv : bc2cpp_send_counts()) fprintf(out, "%llu\t%s\n", kv.second, kv.first.c_str());
      if (out != stderr) fclose(out);
    }
    static void bc2cpp_send_hit(mrb_state* M, const char* unit, const char* kind, mrb_sym mid) {
      mrb_int len = 0;
      const char* name = mrb_sym_name_len(M, mid, &len);
      bc2cpp_send_counts()[std::string(unit) + "\t" + kind + "\t" + std::string(name ? name : "?", name ? (size_t)len : 1)]++;
    }
    #define BC2CPP_SEND_HIT(M, kind, mid) bc2cpp_send_hit((M), __FILE__, (kind), (mid))
    #else
    #define BC2CPP_SEND_HIT(M, kind, mid) ((void)0)
    #endif
    // `explicit_recv`: CHECKED_SEND for a splat send, which OP_SEND refuses a private method (and a protected one unless
    // `caller_self` is a kind_of its class or module) that the by-name funcall would run.
    static inline mrb_value bc2cpp_funcall_argv(mrb_state* M, mrb_value recv, mrb_sym mid, mrb_int argc, const mrb_value* argv,
                                                bool explicit_recv = false, mrb_value caller_self = mrb_nil_value()) {
      #ifdef BC2CPP_SEND_COUNT
      if (!bc2cpp_send_counting_inner()) BC2CPP_SEND_HIT(M, "argv", mid);
      #endif
      if (mrb_type(recv) == MRB_TT_PROC && bc2cpp_cfunc_proc_call_p(M, recv, mid)) return bc2cpp_yield_argv(M, recv, argc, argv);
      if (explicit_recv) {
        struct RClass* c = mrb_class(M, recv);
        mrb_method_t m = bc2cpp_find_method(M, &c, mid);
        if (!MRB_METHOD_UNDEF_P(m) && (m.flags & MRB_METHOD_PRIVATE_FL)) {
          mrb_no_method_error(M, mid, mrb_ary_new_from_values(M, argc, argv), "%s method '%n' called for %T", "private", mid, recv);
        }
        if (!MRB_METHOD_UNDEF_P(m) && (m.flags & MRB_METHOD_PROTECTED_FL) && !mrb_obj_is_kind_of(M, caller_self, c)) {
          mrb_no_method_error(M, mid, mrb_ary_new_from_values(M, argc, argv), "%s method '%n' called for %T", "protected", mid, recv);
        }
      }
      return bc2cpp_keep_call(M, [&] { return mrb_funcall_argv(M, recv, mid, argc, argv); });
    }
    // SSEND_HELPER: a class body's other by-name self send (extend, ...): visibility is ignored, as mrb_funcall does.
    [[maybe_unused]] static mrb_value bc2cpp_ssend(mrb_state* M, mrb_value self, mrb_sym mid, std::initializer_list<mrb_value> args) {
      return bc2cpp_funcall_argv(M, self, mid, (mrb_int)args.size(), args.begin());
    }
    // CLASS_BODY_INCLUDE: Module#include (class.c mrb_mod_include) without the by-name send of `include`. Last module
    // first; each module is then sent its `included` hook (a Ruby method, possibly compiled) unless that is still
    // class.c's default no-op, as mrb_mod_include tests it. Returns the class.
    extern "C" mrb_value mrb_do_nothing(mrb_state*, mrb_value);
    [[maybe_unused]] static mrb_value bc2cpp_mod_include(mrb_state* M, mrb_value self, std::initializer_list<mrb_value> args) {
      struct RClass* c = mrb_class_ptr(self);
      mrb_sym included = mrb_intern_lit(M, "included");
      for (mrb_int i = (mrb_int)args.size(); i-- > 0;) {
        mrb_value m = args.begin()[i];
        mrb_check_type(M, m, MRB_TT_MODULE);
        mrb_include_module(M, c, mrb_class_ptr(m));
        if (!mrb_func_basic_p(M, m, included, mrb_do_nothing)) bc2cpp_funcall_argv(M, m, included, 1, &self);
      }
      return self;
    }
    // CLASS_BODY_ATTR: Module#attr_reader / attr_writer (class.c mod_attr_define): a public cfunc method over the ivar name
    // in its env, as mruby builds it (visibility is not applied to it there either). Returns nil.
    static mrb_value bc2cpp_attr_get(mrb_state* M, mrb_value obj) {
      return mrb_iv_get(M, obj, mrb_obj_to_sym(M, mrb_proc_cfunc_env_get(M, 0)));
    }
    static mrb_value bc2cpp_attr_set(mrb_state* M, mrb_value obj) {
      mrb_value val = mrb_get_arg1(M);
      mrb_iv_set(M, obj, mrb_obj_to_sym(M, mrb_proc_cfunc_env_get(M, 0)), val);
      return val;
    }
    [[maybe_unused]] static mrb_value bc2cpp_mod_attr(mrb_state* M, mrb_value self, bool reader, bool writer, std::initializer_list<mrb_value> args) {
      struct RClass* c = mrb_class_ptr(self);
      // The root context gets its frame stack with the first send, and the env of a cfunc proc needs `ci`: a class body
      // can run this before any send (the default `included` is no longer one).
      if (!M->c->ci) mrb_funcall_argv(M, mrb_nil_value(), mrb_intern_lit(M, "nil?"), 0, nullptr);
      int ai = mrb_gc_arena_save(M);
      for (int pass = 0; pass < 2; pass++) {
        if (!(pass == 0 ? reader : writer)) continue;
        for (const mrb_value* a = args.begin(); a != args.end(); a++) {
          mrb_sym method = mrb_obj_to_sym(M, *a);
          mrb_int len;
          // The name is only copied: mrb_sym_name_tmp keeps a compact presym table from caching it.
        #ifdef MRB_SYM_TMP_LEN
          char nmbuf[MRB_SYM_TMP_LEN];
          const char* nm = mrb_sym_name_tmp(M, method, nmbuf, &len);
        #else
          const char* nm = mrb_sym_name_len(M, method, &len);
        #endif
          std::string ivar = "@" + std::string(nm, (size_t)len);
          mrb_sym ivsym = mrb_intern(M, ivar.data(), (mrb_int)ivar.size());
          mrb_iv_name_sym_check(M, ivsym);
          mrb_value name = mrb_symbol_value(ivsym);
          if (pass == 1) method = mrb_intern(M, (std::string(nm, (size_t)len) + "=").c_str(), len + 1);
          struct RProc* p = bc2cpp_heap_proc(M, pass == 0 ? bc2cpp_attr_get : bc2cpp_attr_set, 1, &name);
          p->flags |= pass == 0 ? MRB_PROC_NOARG : 0;
          mrb_method_t m;
          MRB_METHOD_FROM_PROC(m, p);
          mrb_define_method_raw(M, c, method, m);
          mrb_gc_arena_restore(M, ai);
        }
      }
      return mrb_nil_value();
    }
    [[maybe_unused]] static void bc2cpp_mod_attr_sym(mrb_state* M, mrb_value self, bool writer, mrb_sym method, mrb_sym ivsym) {
      if (!M->c->ci) mrb_funcall_argv(M, mrb_nil_value(), mrb_intern_lit(M, "nil?"), 0, nullptr);
      int ai = mrb_gc_arena_save(M);
      mrb_value name = mrb_symbol_value(ivsym);
      struct RProc* p = bc2cpp_heap_proc(M, writer ? bc2cpp_attr_set : bc2cpp_attr_get, 1, &name);
      p->flags |= writer ? 0 : MRB_PROC_NOARG;
      mrb_method_t m;
      MRB_METHOD_FROM_PROC(m, p);
      mrb_define_method_raw(M, mrb_class_ptr(self), method, m);
      mrb_gc_arena_restore(M, ai);
    }
    // PROC_CALL_HELPER: `x.call(*args)` in a core body. A plain Proc is yielded to; any other receiver has `call` looked
    // up once and the found method run with no second lookup (visibility as OP_SEND checks it; a missing method goes
    // through method_missing / the NoMethodError of mrb_funcall_with_method).
    extern "C" mrb_value mrb_funcall_with_method(mrb_state*, mrb_value, mrb_sym, const mrb_method_t*, struct RClass*, mrb_int, const mrb_value*, mrb_value);
    [[maybe_unused]] static mrb_value bc2cpp_proc_call_argv(mrb_state* M, mrb_value caller_self, mrb_value recv, mrb_int argc, const mrb_value* argv) {
      if (mrb_proc_p(recv) && mrb_class(M, recv) == M->proc_class) return bc2cpp_yield_argv(M, recv, argc, argv);
      // Interned by name: a presym id is only valid in the library the header came from (fixture builds mix them).
      mrb_sym call_id = mrb_intern_lit(M, "call");
      struct RClass* c = mrb_class(M, recv);
      mrb_method_t m = bc2cpp_find_method(M, &c, call_id);
      if (!MRB_METHOD_UNDEF_P(m)) {
        if (m.flags & MRB_METHOD_PRIVATE_FL) {
          mrb_no_method_error(M, call_id, mrb_ary_new_from_values(M, argc, argv), "%s method '%n' called for %T", "private", call_id, recv);
        }
        if ((m.flags & MRB_METHOD_PROTECTED_FL) && !mrb_obj_is_kind_of(M, caller_self, c)) {
          mrb_no_method_error(M, call_id, mrb_ary_new_from_values(M, argc, argv), "%s method '%n' called for %T", "protected", call_id, recv);
        }
      }
      return bc2cpp_keep_call(M, [&] { return bc2cpp_call_found(M, recv, call_id, &m, c, argc, argv, mrb_nil_value()); });
    }
    // KEYWORD_SPLAT_DYNAMIC: a `**v` value as a Hash. nil means no keywords; anything else converts with to_hash, as
    // a Ruby call does, and a value that does not convert raises TypeError.
    static inline mrb_value bc2cpp_kwsplat_hash(mrb_state* M, mrb_value v) {
      if (mrb_nil_p(v) || mrb_hash_p(v)) return v;
      mrb_value h = mrb_check_hash_type(M, v);
      if (mrb_nil_p(h)) mrb_raise(M, mrb_class_get(M, "TypeError"), "no implicit conversion into Hash");
      return h;
    }
  CPP
  print SharedEntry.runtime if SharedEntry.on?
  # IO_PUTS_MODEL: one shared body for every explicit-receiver `puts`, so the
  # by-name fallback exists once instead of once per site.
  puts <<~'IO_PUTS'
    // The site is an explicit-receiver OP_SEND, so the by-name fallback makes its visibility check: Kernel#puts is
    // private, and `"s".puts` raises NoMethodError (caller_self decides a protected one).
    static inline mrb_value bc2cpp_io_puts(mrb_state* M, mrb_value recv, mrb_sym mid, mrb_int argc, const mrb_value* argv,
                                           mrb_value caller_self) {
    #ifdef HAVE_MRUBY_IO_GEM
      mrb_value result;
      if (mrb_io_puts_direct(M, recv, argc, argv, &result)) return result;
    #endif
      struct RClass* c = mrb_class(M, recv);
      mrb_method_t m = bc2cpp_find_method(M, &c, mid);
      if (!MRB_METHOD_UNDEF_P(m) && (m.flags & (MRB_METHOD_PRIVATE_FL | MRB_METHOD_PROTECTED_FL))) {
        bool priv = (m.flags & MRB_METHOD_PRIVATE_FL) != 0;
        if (priv || !mrb_obj_is_kind_of(M, caller_self, c)) {
          mrb_no_method_error(M, mid, mrb_ary_new_from_values(M, argc, argv), "%s method '%n' called for %T",
                              priv ? "private" : "protected", mid, recv);
        }
      }
      return bc2cpp_funcall_argv(M, recv, mid, argc, argv);
    }
  IO_PUTS
  # ENSURE_RAII_SUPPORT: the runtime guard for a recognized `ensure`
  # (recognize_ensure_region / emit_ensure_guard_open). A C++ destructor runs on
  # every exit:
  #   - fall-through and `return` (the operand is evaluated first, so a plain
  #     ensure cannot change the returned value, as in Ruby);
  #   - this file's bc2cpp_block_break / bc2cpp_method_return unwinding;
  #   - a Ruby `raise`: only because mruby is built with MRB_USE_CXX_EXCEPTION,
  #     so MRB_THROW is a real C++ `throw (mrb_jmpbuf*)` (mruby/throw.h). With
  #     setjmp/longjmp the destructor would not run. build_config.rb's closed
  #     stanza says why that configuration is required.
  # Nothing may escape the destructor (std::terminate during unwinding), so the
  # ensure body runs under bc2cpp_protect, which also pops the callinfo stack
  # back (vm.c MRB_CATCH arm) and restores the GC arena. Registers live before
  # the guard were allocated below that arena index, so they stay protected.
  # MRB_THROW needs mruby/throw.h, which <mruby.h> does not include.
  puts '#include <mruby/throw.h>'
  # std::uncaught_exceptions(): the guard's "is an unwind in flight" test (see
  # the guard).
  puts '#include <exception>'
  puts '#include <type_traits>'
  # PROTECT_CXX (docs/bc2cpp-vm-free-runtime-plan.md, Phase 3): every rescue/ensure boundary is this one typed C++
  # catch, not a call into the VM. mruby raises with `throw (mrb_jmpbuf*)` (MRB_USE_CXX_EXCEPTION), so the boundary
  # installs its own jmpbuf and catches that pointer, then does the VM protect call's unwinding: reset M->jmp, take the
  # exception out of M->exc, pop the frames the raise left, restore the arena and root the result. Any other C++
  # exception (bc2cpp_block_break, bc2cpp_method_return) passes through, as before.
  puts <<~'CPP'
    [[maybe_unused]] static mrb_value bc2cpp_protect(mrb_state* M, mrb_value (*body)(mrb_state*, void*), void* ud,
                                                     mrb_bool* error) {
      struct mrb_jmpbuf* prev_jmp = M->jmp;
      struct mrb_jmpbuf c_jmp;
      mrb_value result;
      int ai = mrb_gc_arena_save(M);
      struct mrb_context* c = M->c;
      ptrdiff_t ci_index = c->ci - c->cibase;
      if (error) *error = FALSE;
      try {
        M->jmp = &c_jmp;
        result = body(M, ud);
        M->jmp = prev_jmp;
      } catch (mrb_jmpbuf* e) {
        if (e != &c_jmp) throw;
        Bc2cppGcPause pause(M);
        M->jmp = prev_jmp;
        result = mrb_obj_value(M->exc);
        M->exc = NULL;
        bc2cpp_root(M, result);  // M->exc no longer holds it, and popping a frame can allocate
        if (error) *error = TRUE;
        if (M->c == c) {
          while (c->ci - c->cibase > ci_index) bc2cpp_ci_pop(M);
        } else {
          // The context was switched under the raise: drop the frames C code called directly (vm.c CINFO_DIRECT).
          c = M->c;
          while (c->ci > c->cibase && c->ci->cci == 2) bc2cpp_ci_pop(M);
        }
      }
      return bc2cpp_arena_keep(M, ai, result);
    }
    // The same boundary around a callable (a lambda or functor returning an mrb_value, or void for nil).
    template <class Body>
    [[maybe_unused]] static mrb_value bc2cpp_protect_call(mrb_state* M, Body& body, mrb_bool* error) {
      return bc2cpp_protect(M, [](mrb_state*, void* ud) -> mrb_value {
        if constexpr (std::is_void_v<decltype((*(Body*)ud)())>) {
          (*(Body*)ud)();
          return mrb_nil_value();
        } else {
          return (*(Body*)ud)();
        }
      }, &body, error);
    }
  CPP
  # KERNEL_LOOP_INLINE (codegen_kernel_loop.rb): an inlined Kernel#loop runs its body under its own mrb_jmpbuf.
  # The guard puts M->jmp back on every way out of the loop. The rescue answers a StopIteration with its result,
  # after popping the callinfo frames the raise left (as bc2cpp_protect does); anything else, a break object
  # included, is thrown on to the jmpbuf the loop found, untouched, as if the loop had not caught it.
  puts <<~'KERNEL_LOOP'
    struct bc2cpp_jmp_restore {
      mrb_state* M;
      struct mrb_jmpbuf* prev;
      ~bc2cpp_jmp_restore() { M->jmp = prev; }
    };
    [[maybe_unused]] static mrb_value bc2cpp_loop_rescue(mrb_state* M, const Bc2cppVmMark& mark) {
      M->jmp = mark.jmp;
      mrb_value exc = M->exc ? mrb_obj_value(M->exc) : mrb_nil_value();
      if (mrb_nil_p(exc) || mrb_break_p(exc) ||
          !mrb_obj_is_kind_of(M, exc, mrb_class_get(M, "StopIteration"))) {
        if (!M->jmp) { mrb_print_error(M); abort(); }
        MRB_THROW(M->jmp);
      }
      bc2cpp_vm_restore(M, mark);
      M->exc = NULL;
      return bc2cpp_funcall_argv(M, exc, mrb_intern_lit(M, "result"), 0, nullptr);
    }
  KERNEL_LOOP
  puts <<~'ENSURE_GUARD'
    template <class F>
    struct bc2cpp_ensure_guard {
      mrb_state* M;
      F fn;
      mrb_int depth = M->c->ci - M->c->cibase;
      struct mrb_context* ctx = M->c;
      ~bc2cpp_ensure_guard() noexcept(false) {
        /* A C++ unwind leaves the callinfo of every VM frame it crossed (a cfunc block's yield) on the stack, and a
           frame-local block's RProc that such a frame names is already dead: the ensure body's VM calls (mrb_ci_nregs)
           must not see it. Pop back to the guard's own frame, as the catch site would. */
        {
          Bc2cppGcPause pause(M);
          while (M->c == ctx && M->c->ci - M->c->cibase > depth) bc2cpp_ci_pop(M);
        }
        struct RObject* saved = M->exc;
        M->exc = NULL;
        /* OP_EXCEPT's `$!`. The frame depth is the guard's own: a C++ unwind
           has not popped the raiser's callinfo yet. */
        if (saved && saved->tt == MRB_TT_EXCEPTION) {
          M->errinfo = saved;
          M->errinfo_ci_depth = depth;
        }
        /* M->exc is itself a GC root (src/gc.c's own mrb_gc_mark of it in
           both mark phases). Clearing it just above therefore removed the
           ONLY root keeping the in-flight exception alive -- the object
           may long since have been dropped from the GC arena by the
           ordinary mrb_gc_arena_restore every VM send already does. The
           ensure body allocates and so can trigger a real GC, which would
           then collect the very exception this guard is about to put
           back. Re-root it in the arena for the duration, BELOW the index
           bc2cpp_protect saves and restores internally, so its own
           restore cannot drop this entry either.

           Found by the differential test, not by reading: it shows up
           only once enough allocation has happened to make a GC actually
           fire inside the ensure body, which is exactly the kind of
           silent, load-dependent corruption a wrong `ensure` translation
           produces. */
        int bc2cpp_ai = mrb_gc_arena_save(M);
        if (saved) bc2cpp_root(M, mrb_obj_value(saved));
        mrb_bool err = FALSE;
        mrb_value raised = bc2cpp_protect_call(M, fn, &err);
        if (!err) {
          /* Restore the real root FIRST, then drop our arena entry. */
          M->exc = saved;
          mrb_gc_arena_restore(M, bc2cpp_ai);
          return;
        }
        /* The ensure body itself raised. Real Ruby semantics: that
           exception SUPERSEDES whatever was already propagating. */
        M->exc = mrb_obj_ptr(raised);
        mrb_gc_arena_restore(M, bc2cpp_ai);
        if (std::uncaught_exceptions() == 0 && M->jmp != NULL) {
          /* Nothing was unwinding yet (normal or `return` exit), so
             nothing will carry this exception outward unless we start
             the unwind ourselves. Throwing here is safe for exactly
             that reason -- hence noexcept(false).

             The test is std::uncaught_exceptions(), NOT "was M->exc
             set": this file's OWN bc2cpp_block_break/
             bc2cpp_method_return unwind the C++ stack while M->exc
             stays NULL, so keying off M->exc would throw straight into
             an in-flight exception and std::terminate -- the classic
             throwing-destructor hazard, and a real one here rather than
             a hypothetical, since those two types cross exactly these
             frames. */
          MRB_THROW(M->jmp);
        }
        /* Otherwise an unwind is already in progress and simply
           continues, now carrying the superseding exception in M->exc. */
      }
    };
  ENSURE_GUARD
  # RESCUE_ERRINFO: OP_EXCEPT's `$!` (mrb->errinfo) for a compiled rescue, and cipop's
  # scoping of it for a compiled function. A direct `_impl` call pushes no callinfo, so
  # the scope object stands in for the frame pop that would clear it.
  puts <<~'ERRINFO'
    static inline void bc2cpp_set_errinfo(mrb_state* M, mrb_value exc) {
      if (mrb_type(exc) == MRB_TT_EXCEPTION) {
        M->errinfo = mrb_obj_ptr(exc);
        M->errinfo_ci_depth = M->c->ci - M->c->cibase;
      }
    }
    struct Bc2cppErrinfoScope {
      mrb_state* M;
      struct RObject* prev;
      mrb_int prev_depth;
      explicit Bc2cppErrinfoScope(mrb_state* m) : M(m), prev(m->errinfo), prev_depth(m->errinfo_ci_depth) {}
      ~Bc2cppErrinfoScope() {
        if (M->errinfo != prev || M->errinfo_ci_depth != prev_depth) M->errinfo = NULL;
      }
      Bc2cppErrinfoScope(const Bc2cppErrinfoScope&) = delete;
      Bc2cppErrinfoScope& operator=(const Bc2cppErrinfoScope&) = delete;
    };
    // RESCUE_PROTECT_FOLD: a rescue glue's protect and its OP_EXCEPT `$!` in one shared call (emit_rescue_glue).
    [[gnu::noinline, maybe_unused]] static mrb_value bc2cpp_rescue_protect(mrb_state* M, mrb_value (*body)(mrb_state*, void*),
                                                                          void* ud, mrb_bool* error) {
      mrb_value result = bc2cpp_protect(M, body, ud, error);
      if (*error) bc2cpp_set_errinfo(M, result);
      return result;
    }
  ERRINFO
  # GETIDX's String arm calls mrb_str_aref (src/string.c, non-static), declared
  # only in mruby/internal.h, which has no C-linkage guard; including it would
  # give it C++ linkage and fail to link. So it is declared `extern "C"` here
  # with internal.h's signature.
  puts 'extern "C" mrb_value mrb_str_aref(mrb_state*, mrb_value, mrb_value, mrb_value);'
  # INTEGER_LSHIFT's kernel: exported by numeric.c but declared in no public header.
  puts 'extern "C" mrb_bool mrb_num_shift(mrb_state*, mrb_int, mrb_int, mrb_int*);'
  # DIV_FASTPATH_SUPPORT: same internal.h situation as mrb_str_aref.
  puts 'extern "C" mrb_value mrb_div_int_value(mrb_state*, mrb_int, mrb_int);'
  # LOADL_BIGINT: same internal.h situation; only where mruby-bigint is built.
  puts '#ifdef MRB_USE_BIGINT'
  puts 'extern "C" mrb_value mrb_bint_new_str(mrb_state*, const char*, mrb_int, mrb_int);'
  puts '#endif'
  # SUPER_LOOKUP's no-method path: same internal.h situation. Declared as internal.h does, `mrb_noreturn`
  # included, so g++ treats what follows as unreachable.
  puts 'extern "C" mrb_noreturn void mrb_method_missing(mrb_state*, mrb_sym, mrb_value, mrb_value);'
  # SUPER_LOOKUP (codegen_receiver_facts.rb, super_lookup_call): OP_SUPER's lookup, from the superclass of the
  # class the method is defined on (its origin when prepended), then the call mrb_funcall would make once found.
  # No method there is NoMethodError through method_missing, as prepare_missing does.
  # KEYWORD_SPLAT_STATIC: the keyword helpers of a `**h` call (compile_keyword_call). Keys are read by symbol from the
  # Hash; the callee is already resolved statically, so nothing here dispatches by method name.
  puts <<~CPP
    static inline bool bc2cpp_kwsplat_has(mrb_state* M, mrb_value h, mrb_sym name) {
      return mrb_hash_key_p(M, h, mrb_symbol_value(name));
    }
    static inline mrb_value bc2cpp_kwsplat_value(mrb_state* M, mrb_value h, mrb_sym name, bool required) {
      mrb_value key = mrb_symbol_value(name);
      if (mrb_hash_key_p(M, h, key)) return mrb_hash_get(M, h, key);
      if (required) mrb_raisef(M, mrb_class_get(M, "ArgumentError"), "missing keyword: :%n", name);
      return mrb_nil_value();
    }
    static inline void bc2cpp_kwsplat_check(mrb_state* M, mrb_value h, const mrb_sym* names, mrb_int count) {
      mrb_value keys = mrb_hash_keys(M, h);
      for (mrb_int i = 0; i < RARRAY_LEN(keys); i++) {
        mrb_value k = mrb_ary_ref(M, keys, i);
        bool known = false;
        for (mrb_int j = 0; j < count && !known; j++) {
          known = mrb_symbol_p(k) && mrb_symbol(k) == names[j];
        }
        if (!known) mrb_raisef(M, mrb_class_get(M, "ArgumentError"), "unknown keyword: %S", k);
      }
    }
  CPP
  puts <<~CPP
    [[maybe_unused]] static mrb_value bc2cpp_super_call(mrb_state* M, mrb_value self, struct RClass* owner, mrb_sym mid,
                                                        mrb_int argc, const mrb_value* argv, mrb_value blk) {
      struct RClass* c = owner;
      MRB_CLASS_ORIGIN(c);
      // A module has no superclass: OP_SUPER continues after the module's include-class in self's chain.
      if (c->tt == MRB_TT_MODULE) {
        for (struct RClass* k = mrb_class(M, self); k; k = k->super) {
          if (k->tt == MRB_TT_ICLASS && k->c == c) { c = k; break; }
        }
      }
      c = c->super;
      mrb_method_t m = bc2cpp_find_method(M, &c, mid);
      if (MRB_METHOD_UNDEF_P(m)) mrb_method_missing(M, mid, self, mrb_ary_new_from_values(M, argc, argv));
      return bc2cpp_keep_call(M, [&] { return mrb_funcall_with_method(M, self, mid, &m, c, argc, argv, blk); });
    }
  CPP
  # SUPER_KEYWORD_LOOKUP: a by-name `super` whose arguments include keywords (kdict, a Hash of the caller's keyword locals,
  # forwarded as keywords). The target is found as bc2cpp_super_call finds it, then called with the keywords through
  # mrb_funcall_send_with_method (mruby's keyword-aware call of an already-found method, as OP_SUPER makes it).
  puts 'extern "C" mrb_value mrb_funcall_send_with_method(mrb_state*, mrb_value, mrb_sym, const mrb_method_t*, struct RClass*, mrb_int, const mrb_value*, mrb_value, mrb_value);'
  puts <<~CPP
    [[maybe_unused]] static mrb_value bc2cpp_super_call_kw(mrb_state* M, mrb_value self, struct RClass* owner, mrb_sym mid,
                                                           mrb_int argc, const mrb_value* argv, mrb_value kdict, mrb_value blk) {
      struct RClass* c = owner;
      MRB_CLASS_ORIGIN(c);
      if (c->tt == MRB_TT_MODULE) {
        for (struct RClass* k = mrb_class(M, self); k; k = k->super) {
          if (k->tt == MRB_TT_ICLASS && k->c == c) { c = k; break; }
        }
      }
      c = c->super;
      mrb_method_t m = bc2cpp_find_method(M, &c, mid);
      if (MRB_METHOD_UNDEF_P(m)) mrb_method_missing(M, mid, self, mrb_ary_new_from_values(M, argc, argv));
      return bc2cpp_keep_call(M, [&] { return mrb_funcall_send_with_method(M, self, mid, &m, c, argc, argv, kdict, blk); });
    }
  CPP
  # BLOCK_KEYWORD_CALL: a by-name call with a keyword Hash and a block (mrb_funcall_with_block carries no keywords).
  puts 'extern "C" mrb_value mrb_funcall_send(mrb_state*, mrb_value, mrb_sym, mrb_int, const mrb_value*, mrb_value, mrb_value);'
  puts <<~CPP
    [[maybe_unused]] static mrb_value bc2cpp_funcall_kw(mrb_state* M, mrb_value self, mrb_sym mid, mrb_int argc,
                                                        const mrb_value* argv, mrb_value kdict, mrb_value blk) {
      if (mrb_hash_p(kdict) && !mrb_hash_empty_p(M, kdict)) return bc2cpp_keep_call(M, [&] { return mrb_funcall_send(M, self, mid, argc, argv, kdict, blk); });
      return bc2cpp_keep_call(M, [&] { return mrb_funcall_with_block(M, self, mid, argc, argv, blk); });
    }
  CPP
  # KEYWORD_DYNAMIC_SEND (codegen_keyword_send.rb, keyword_dynamic_send): a blockless OP_SEND / OP_SSEND with literal
  # keyword pairs whose callee no static proof names. `kdict` is the Hash OP_SEND packs (hash_new_from_regs), never
  # empty. mrb_funcall_send lays out the frame as OP_SEND does (n positionals, kdict, nil block, nk = 15), checks the
  # callee's argument count (check_argc), and reaches method_missing with the keywords, as prepare_missing does for
  # OP_SEND. What it skips is OP_SEND's visibility check for an explicit receiver, done here first as vm.c does it:
  # only when the method is found; private raises, protected raises unless the caller's self is a kind_of the class
  # the method was found on. The error's argument list is the positionals only, as vis_error's (ci->n).
  puts <<~CPP
    [[maybe_unused]] static mrb_value bc2cpp_send_kw(mrb_state* M, mrb_value self, mrb_sym mid, mrb_int argc,
                                                     const mrb_value* argv, mrb_value kdict, bool explicit_receiver,
                                                     mrb_value caller_self) {
      if (explicit_receiver) {
        struct RClass* c = mrb_class(M, self);
        mrb_method_t m = bc2cpp_find_method(M, &c, mid);
        if (!MRB_METHOD_UNDEF_P(m)) {
          bool priv = (m.flags & MRB_METHOD_PRIVATE_FL) != 0;
          if (priv || ((m.flags & MRB_METHOD_PROTECTED_FL) && !mrb_obj_is_kind_of(M, caller_self, c))) {
            mrb_no_method_error(M, mid, mrb_ary_new_from_values(M, argc, argv), "%s method '%n' called for %T",
                                priv ? "private" : "protected", mid, self);
          }
        }
      }
      return bc2cpp_keep_call(M, [&] { return mrb_funcall_send(M, self, mid, argc, argv, kdict, mrb_nil_value()); });
    }
  CPP
  print RuntimeHeader::END_MARK
  # PROFILER_SECTION_SUPPORT: emit_profiler_section_inline calls the native
  # profiling primitives directly (profiler_section_begin/_end, frame_begin/
  # _end) instead of building an RProc for RGSS::Profiler.section/frame and
  # dispatching mrb_funcall_with_block to them. Those primitives are this
  # project's own public C++ API, declared in include/profiler.hxx -- which
  # deliberately does not include <mruby.h>, so it can be pulled in here without
  # pulling mruby twice. The include is emitted ONLY when some compiled body
  # actually inlined a section/frame, so a gem with no such site (every non-rpg2k
  # gem) keeps byte-identical output and pays nothing.
  if compiled.any? { |m| m[:code].include?('profiler_section_begin()') ||
                          m[:code].include?('profiler_frame_begin()') }
    puts '#include "profiler.hxx"'
  end
  # OTHER_DECLS_HEADER: other gems' *_decls.h paths to #include, so calls to
  # OTHER_OWNERS targets are declared.
  if ENV['OTHER_DECLS_HEADER']
    Shellwords.split(ENV['OTHER_DECLS_HEADER']).each { |path| puts "#include \"#{path}\"" }
  end
  puts ''
  # No class unit is emitted: the VM runs every class body, and a compiled copy would run it a second time.
  # compile_top_class_units stays for its checks; the gem_init call is not emitted.
  gen.compiled_methods = compiled.to_h { |m| [m[:label], m] }
  gen.registration_removed = gen.registration_removed_keys(compiled, bc2cpp_registration_owners(compiled.map { |m| m[:owner] }).first)
  # CLASS_UNITS: the top-level class and module bodies that compile are emitted as units and run from gem_init in place of
  # the VM's run (UNIT_BLANK removes them from the residual mrblib). The phase fails at its end on an unresolved constant.
  # A class this gem's own mrblib reopens is the gem's too, even when it compiles no method of it (mruby-rpg2k's
  # `class Object; include RGSS; end`): the statements run only from this gem's units. The root holds every linked
  # engine mrblib, so only this gem's own directories count: mrblib/, and mrblib_rom/ (mruby-lcf's ROM schema).
  own_mrblib = %r{/mruby-#{Regexp.escape(symbol.to_s.delete_suffix('_compiled'))}/mrblib(?:_rom)?/}
  all_class_units = gen.compile_top_class_units(ireps.fetch(root_label), own_file: bc2cpp_own_unit_file(symbol, own_mrblib))
  own_reopened = all_class_units.select { |unit| unit[:file].to_s.match?(own_mrblib) }.map { |unit| unit[:path] }
  class_units = gen.owned_class_units(all_class_units, only_owners && (only_owners + own_reopened))
  # FOREIGN_CORE_UNITS: the excluded core file's classes (10error.rb) run first, as mrb_init_mrblib would load them.
  if symbol == 'core_compiled'
    class_units = ForeignCoreUnits.units(ForeignCoreUnits.files(BC2CPP_WORLD_ROOT), lambda { |owner, name|
      registry.fetch(name, []).any? { |d| d.owner == owner && d.irep }
    }) + class_units
  end
  File.write(File.join(out_dir, "#{symbol}_units.txt"), class_units.map { |u| "#{u[:path]}\n" }.uniq.join)
  # BC2CPP_DUMP_UNITS: the units this gem emits (the dump of every attempt, in CodeGen#dump_class_unit, also has the
  # units of other gems' owners that owned_class_units drops).
  if (dump_dir = ENV['BC2CPP_DUMP_UNITS']) && !dump_dir.empty?
    FileUtils.mkdir_p(dump_dir)
    File.write(File.join(dump_dir, 'emitted.txt'), "#{symbol} owners=#{only_owners.inspect}\n#{class_units.map { |u| u[:path] }.join("\n")}\n", mode: 'a')
  end
  # SYMBOL_CACHE: rewrite every function first, so the table is complete before
  # it is printed ahead of the code that uses it.
  symbol_table = SymbolCache::Table.new
  print gen.emit_structs
  warn InitializerTables::PREFIX + JSON.generate(gen.initializer_table_evidence(compiled, InitializerTables.direct_candidate_keys(compiled, ireps, registry)))
  helper_codes = compiled
  print gen.emit_ary_entry_helper(helper_codes)
  print gen.emit_fixed_tuple_helper(helper_codes)
  print gen.emit_ary_write_helpers(helper_codes)
  print gen.emit_collect_direct_helper(compiled)
  print gen.emit_transpose_direct_helper(compiled)
  print gen.emit_array_hash_helper(compiled)
  print gen.emit_bool_check_helper(compiled)
  print gen.emit_native_core_helpers(compiled)
  print gen.emit_numeric_proof_helpers(compiled)
  print gen.emit_sort_array_cmp_helper(compiled)
  print gen.emit_const_lookup_helper
  print gen.emit_native_construct_decls
  print gen.emit_direct_construct_decls
  print gen.emit_forward_decls(compiled)
  print gen.emit_literal_minmax_helpers(compiled)
  print gen.emit_resumable_helpers(compiled)
  print gen.emit_instance_tt_setup(compiled)
  # TOP_LEVEL_STATEMENTS: compiled before any owner-class slot is numbered and printed, since a statement
  # such as a constant set registers its owner's slot. Its helpers are chosen below, after this.
  top_level_code = gen.compile_top_level_statements(ireps.fetch(root_label))
  # OUTLINED_INDEX_OPS: built before the owner-class slots are numbered and printed.
  # helper_codes, not compiled: a helper only the load names must be built
  # before reserve_poly_table_slots too (building allocates OWNER_CLASS_CACHE
  # slots), not when emit_index_helpers below re-runs the prepare.
  gen.prepare_index_helpers(helper_codes)
  gen.reserve_poly_table_slots(compiled)
  gen.reserve_numeric_slow_ruby_arm_slots
  print gen.emit_owner_class_cache
  print gen.emit_direct_construct_accessors(compiled)
  # OWNER_METHOD_REGISTRATION: every owner this gem compiles an entry for. No registration is written by hand.
  registration_owners, core_owners = bc2cpp_registration_owners(compiled.map { |m| m[:owner] })
  if main_reach && (report_dir = ENV['BC2CPP_MAIN_REPORT'])
    keys = definitions.values.flatten.to_set { |d| "#{d.owner}##{d.name}" }
    evidence = MainReachability.analyze(ireps, definitions, MainRoots.selected, native_paths: native_paths || [],
                                        prunable_keys: keys, aliases: CodeGen.core_aliases || {}, seed_named: false, trace: true,
                                        boot_world: MainRoots.world)
    entries = gen.named_registration_entries(compiled, registration_owners).map do |row|
      why = evidence.reasons.fetch(row[:name], [])
      row.merge(reasons: why, bounded_name_reached: evidence.names.include?(row[:name]))
    end
    FileUtils.mkdir_p(report_dir)
    report = { format: 1, symbol: symbol, build_name: ENV['BC2CPP_BUILD_NAME'], host_manifest: main_ast && File.expand_path(main_ast),
               host_digest: main_ast && Digest::SHA256.file(main_ast).hexdigest,
               world_dump: MainRoots.env_path('BC2CPP_WORLD_DUMP')&.then { |path| File.expand_path(path) },
               world_digest: MainRoots.env_path('BC2CPP_WORLD_DUMP')&.then { |path| Digest::SHA256.file(path).hexdigest }, omission_digest: StaticDispatchLists.current.digest,
               native_inventory: ENV['BC2CPP_NATIVE_INVENTORY'],
               entries: entries, unresolved: evidence.notes, refusals: evidence.refusals,
               world_trace: MainRoots.world&.trace, world_trust_trace: WorldDump.trust_trace?,
               would_prune_if_trace_trusted: evidence.would_prune.sort,
               notice: 'Unreached entries are diagnostic candidates, not an omission proof.' }
    File.write(File.join(report_dir, "#{symbol}_named_reachability.json"), JSON.pretty_generate(report) + "\n")
  end
  print gen.emit_owner_registrations(compiled, registration_owners, core_owners: core_owners)
  # SKIPPED_ENTRY_MACROS: the entries this run refused (SKIP_UNSUPPORTED), e.g. a method that compiles only when the
  # closed world proves a fact a desktop build lacks, as `#define BC2CPP_SKIPPED_<entry>` markers.
  print gen.emit_skipped_entry_macros(skipped_entries)
  # OWNER_CALL_DIRECT (owner_call_direct.rb): an owner call its listed owners' entries complete carries them.
  owner_call_direct = OwnerCallDirect.entries(compiled + gen.module_function_copies(compiled), registration_owners)
  owner_call_direct = owner_call_direct.merge(OwnerCallDirect.native_entries) if ENV['BC2CPP_OWNER_CALL_DIRECT'] != '0'
  # Two locals for OwnerCallDirect.rewrite's tables and options: BC2CPP_MAIN is at mruby's limit of local variables per scope (a
  # self-compiled bc2cpp is built from this file by mrbc, which refuses "too many local variables").
  owner_rewrite = [owner_call_direct, gen.owner_class_slots, gen.program_superclasses, gen.unregistered_keys]
  # CROSS_UNIT_ROW (CodeGen#other_unit_direct_entry): a row for a method another gem of this link compiles.
  owner_rewrite_opts = { other: ENV['BC2CPP_CROSS_UNIT_ROW'] == '0' ? nil : gen.method(:other_unit_direct_entry),
                         trim: gen.owner_rows_trim?,
                         entry_flags: ->(m) { NativeFrameUse.entry_flags(m, StaticDispatchLists.current(required: false).frame_free) } }
  # GUARD_VIOLATION: name the method a violation site sits in.
  # Fuse the three per-method rewrite passes (@@SITE@@ substitution, DIRECT_RAISE, SymbolCache.rewrite) into one.
  compiled.each do |m|
    code = m[:code].gsub('@@SITE@@') { "#{m[:owner]}##{m[:name]}".gsub(/["\\]/) { |c| "\\#{c}" } }
    code = OwnerCallDirect.rewrite(code, *owner_rewrite, **owner_rewrite_opts)
    m[:code] = SymbolCache.rewrite(code, symbol_table)
  end
  # The class units' text takes the same passes as the compiled methods (a unit's helper calls are named the same way).
  class_units = class_units.map do |unit|
    code = gen.rom_class_body_defs(unit[:code]).gsub('@@SITE@@') { unit[:path].to_s.gsub(/["\\]/) { |c| "\\#{c}" } }
    code = OwnerCallDirect.rewrite(code, *owner_rewrite, **owner_rewrite_opts)
    unit.merge(code: ConstDefTable.rewrite(SymbolCache.rewrite(code, symbol_table)))
  end
  # TOP_LEVEL_STATEMENTS takes the same passes: its sends are named calls too (a `Class.new(Base)` constant write is an owner call).
  unless top_level_code.empty?
    code = top_level_code.gsub('@@SITE@@', 'top-level')
    code = OwnerCallDirect.rewrite(code, *owner_rewrite, **owner_rewrite_opts)
    top_level_code = ConstDefTable.rewrite(SymbolCache.rewrite(code, symbol_table))
  end
  # Fused single pass over the compiled methods: all of these closed-world diagnostic counts used to
  # live in separate `.each`/`.sum` scans of the same code strings.
  kept = Hash.new(0)
  converted = 0
  dropped = 0
  violation_families = Hash.new(0)
  owner_call = 0
  nilable_receiver = 0
  compiled.each do |m|
    code = m[:code]
    code.scan(%r{/\* CLOSED_WORLD kept: (\w+) \*/}) { |(r)| kept[r] += 1 }
    converted += code.scan(/\bbc2cpp_nomethod\(M,/).size
    dropped += code.scan(%r{^\s*// CLOSED_WORLD_SELF :}).size
    code.scan(/"[^"\n]* \((NEW_IDENTITY|CLASS_ARGUMENT|CLASS_EQQ|CLASS_NARROWING|COMPUTED_SEND|CORE_BODY_EXACT|CHECKED_POOL_EXACT|SELF_NEW_LEAF)\)"/) { |(f)| violation_families[f] += 1 }
    owner_call += code.scan('/* CLOSED_WORLD owner-call: ').size
    nilable_receiver += code.scan(%r{^\s*// NILABLE_RECEIVER :}).size
  end
  warn "== closed world fallbacks: #{dropped} guards dropped, #{converted} bc2cpp_nomethod, " \
       "#{kept.values.sum} kept dispatching =="
  warn "== closed world guard violations: #{violation_families.values.sum} bc2cpp_guard_violation =="
  violation_families.sort.each { |f, n| warn "  GUARD_VIOLATION #{f}: #{n}" }
  NomethodReviewed.violation_sites(compiled).uniq.sort.each { |k| warn "  GUARD_VIOLATION_SITE #{k}" }
  kept.sort_by { |r, n| [-n, r] }.each { |r, n| warn "  KEPT #{r}: #{n}" }
  warn "  OWNER_CALL: #{owner_call}"
  warn ''
  nil_sites = NomethodReviewed.nil_receiver_sites(compiled)
  warn "== closed world nil receivers: #{nil_sites.size} bc2cpp_nil_receiver =="
  warn "  NILABLE_RECEIVER sites: #{nilable_receiver}"
  nil_sites.uniq.sort.each { |k| warn "  NIL_RECEIVER_SITE #{k}" }
  warn ''
  # NOMETHOD and PROVEN_MISS sites are listed on stderr; no review gate judges them. The update scripts read the listings
  # of a run that fails only here (NomethodReviewedProbe.review_abort?).
  review_scope = ReviewScope.for_build(ENV['BC2CPP_BUILD_NAME'].to_s)
  leaked = ReviewScope.leaks(review_scope, only_owners, compiled)
  unless leaked.empty?
    abort "bc2cpp: an engine-owner run compiled owner(s) outside the reviewed scope (tools/bc2cpp/review_scope.rb): " \
          "#{leaked.join(', ')}"
  end
  nomethod_sites = NomethodReviewed.sites(compiled)
  warn "== closed world nomethod sites: #{nomethod_sites.size} =="
  nomethod_sites.each { |s| warn "  NOMETHOD #{s[:key]}#{' [self]' if s[:self_receiver]}" }
  warn ''
  hint_sites = []
  unless StrictHints.families.empty?
    hint_sites = StrictHints.sites(compiled)
    warn "== strict hints (#{StrictHints.families.join(',')}): #{hint_sites.size} bc2cpp_hint_violation =="
    StrictHints.family_counts(compiled).sort.each { |f, n| warn "  STRICT_HINT #{f}: #{n}" }
    hint_sites.map { |s| s[:key] }.uniq.sort.each { |k| warn "  STRICT_HINT_SITE #{k}" }
    warn ''
  end
  # DECLARED_RETURN_GUARD: one forced check per exit wrapper of a runtime-checked return declaration.
  guard_sites = DeclaredReturns.guard_sites(compiled)
  warn "== declared return guards (DECLARED_RETURN_GUARD): #{guard_sites.size} bc2cpp_declared_return_violation =="
  guard_sites.uniq.sort.each { |k| warn "  DECLARED_RETURN_GUARD_SITE #{k}" }
  warn ''
  # DECLARED_IVAR_GUARD: the declared slots, and the checked (or proven-away) stores in this run's compiled code.
  ivar_report = gen.declared_ivar_report
  unless ivar_report.empty?
    ivar_marks = compiled.flat_map { |m| m[:code].to_s.scan(%r{/\* DECLARED_IVAR_(GUARD|PROVEN) (\S+) \*/}) }
    warn "== declared instance variables (DECLARED_IVAR_GUARD): #{ivar_report.size}, " \
         "#{ivar_marks.count { |kind, _| kind == 'GUARD' }} checked stores, #{ivar_marks.count { |kind, _| kind == 'PROVEN' }} proven stores =="
    ivar_report.each { |line| warn line }
    warn ''
  end
  CoreCFacts.report(gen)
  miss_sites = ProvenMiss.sites(compiled)
  warn "== closed world proven-class miss sites: #{miss_sites.size} =="
  miss_sites.each { |s| warn "  PROVEN_MISS #{s[:key]}" }
  warn ''
  unless review_scope == ReviewScope::ALL
    outside = [nomethod_sites, hint_sites, miss_sites].sum { |l| l.size - ReviewScope.select(review_scope, l).size }
    warn "== review scope: engine owners; #{outside} listed site(s) outside the reviewed program ==" if outside.positive?
  end
  # OUTLINED_INDEX_OPS: after the symbol cache (their fallbacks become
  # bc2cpp_send too), ahead of every function that calls them, and ahead of
  # the class-body load code below, which names them too.
  index_helpers_code = SymbolCache.rewrite(gen.emit_index_helpers(helper_codes), symbol_table)
  # NUMERIC_SLOW_PATH: the by-name calls of the numeric arms' else live here once per helper.
  # The helper scans read the text of every unit printed below, class bodies included: a class body's `a | b` (a
  # constant fold of a numeric arm) calls the slow helper too.
  # COLD_COMPACT (cold_compact.rb): its helpers call the numeric slow-path helpers, so they are scanned with the units.
  # Kept on gen, not in a local: BC2CPP_MAIN is at mruby's limit of local variables.
  numeric_slow_code = SymbolCache.rewrite(gen.emit_numeric_slow_helpers(compiled + class_units + [gen.cold_compact_code(compiled + class_units)]),
                                          symbol_table)
  # EXCEPTION_INIT: the file-scope declaration and helper of a `super` that reaches Exception#initialize.
  exception_init_code = gen.emit_exception_init_helpers(compiled)
  warn gen.cold_compact_summary
  warn gen.guard_hoist_summary
  warn "== numeric slow-path helpers: #{gen.numeric_slow_site_counts(compiled).map { |k, n| "#{k} #{n}" }.join(', ').then { |s| s.empty? ? 'none' : s }} sites =="
  warn ''
  warn "== outlined index ops: #{gen.index_helper_site_counts(compiled).map { |k, n| "#{k} #{n}" }.join(', ')} sites =="
  warn "== index helpers closed (INDEX_CLOSED, ADR 0365): #{gen.index_closed_summary(compiled)} =="
  warn "== integer-tag else (INTEGER_TAG_ELSE, ADR 0394): #{gen.integer_tag_else_summary} ==" if gen.integer_tag_else_enabled?
  warn ''
  eqq_helper_code = SymbolCache.rewrite(gen.emit_eqq_helper(compiled + class_units), symbol_table)
  warn "== shared === helper (EQQ_DIRECT): #{gen.eqq_helper_site_count(compiled)} sites =="
  warn ''
  native_args = gen.native_arg_summary
  warn "== native arguments (NATIVE_ARGS): #{native_args.size} methods =="
  native_args.sort.each { |key, positions| warn "  NATIVE_ARG #{key} #{positions.join(',')}" }
  warn ''
  if CodeGen.subtree_facts
    subtree_sites = gen.subtree_site_counts(compiled)
    warn "== subtree dispatch (SUBTREE_DISPATCH, ADR 0453): #{subtree_sites.sum(&:last)} sites =="
    subtree_sites.each { |(kind, name, root), count| warn "  #{kind} :#{name} on #{root}: #{count}" }
    warn ''
  end
  poly_table_sites = gen.poly_table_site_counts(compiled)
  warn "== poly table dispatch: #{poly_table_sites.map { |t, n| "#{t} #{n}" }.join(', ').then { |s| s.empty? ? 'none' : s }} sites =="
  warn ''
  poly_tables_code = gen.emit_poly_tables(compiled)
  # A constant helper is emitted only when the printed text calls it: a body compiled and then discarded
  # registers its helpers too. The site-cache helpers call the scope helpers, so they are counted first. The load
  # code holds no constants, so `used` stays what the compiled entries name.
  # TOP_LEVEL_STATEMENTS is compiled before the helper sets are chosen, so the helpers its statements use are emitted.
  used = [index_helpers_code, eqq_helper_code, numeric_slow_code, gen.cold_compact_code, exception_init_code, poly_tables_code, *compiled.map { |m| m[:code] },
          *class_units.map { |unit| unit[:code] }, top_level_code].join
  const_site_cache_code = SymbolCache.rewrite(gen.emit_const_site_cache(used), symbol_table)
  const_scope_code = SymbolCache.rewrite(gen.emit_const_scope_helpers(used + const_site_cache_code), symbol_table)
  ConstDefElide.assert_unnamed!(CodeGen.const_def_elide, [used, const_site_cache_code, const_scope_code],
                                symbol_table.literals)
  ConstDefElide.assert_unnamed!(CodeGen.const_binding_drop && ConstDefElide::Result.new(names: CodeGen.const_binding_drop.names.keys.to_set),
                                [used, const_scope_code], symbol_table.literals,
                                label: 'CONST_BINDING_DROP', switch: 'BC2CPP_DROP_CONST_BINDINGS=0')
  print OwnerCallDirect.native_prototypes
  print NativeFrameUse.wrappers_source(StaticDispatchLists.current(required: false).frame_free,
                                       NativeFrameUse.reader_entries(compiled))
  print SymbolCache.emit(symbol_table)
  print LabelTable::AT
  print SymbolCache.rewrite(gen.emit_to_enum_helper(compiled), symbol_table)
  print const_scope_code
  print const_site_cache_code
  print index_helpers_code
  print eqq_helper_code
  print numeric_slow_code
  print gen.cold_compact_code
  print exception_init_code
  print poly_tables_code
  warn "== constant definition tables (CONST_DEF_TABLE): #{ConstDefTable.count} writes =="
  print ConstDefTable::HELPER if ConstDefTable.count.positive?
  # COLD_COMPACT_CALLS (cold_compact_calls.rb): last, on the finished text, so every helper scan above read the sites
  # in their methods and every helper they name is printed above.
  print ColdCompactCalls.apply(compiled)
  warn ColdCompactCalls.summary
  # CALLEE_ARENA (callee_arena.rb): each `X_impl` gives back its arena on return. On the finished text, after the `X_mr`
  # split and every pass that reads a body's statements; the shard copies are made from the printed text.
  CalleeArena.wrap!(compiled)
  class_units.each { |unit| print unit[:code] }
  compiled.each do |m|
    print ShardOutput.unit_mark(m[:owner]) if shards > 1
    print m[:code]
    print gen.cross_unit_thunk(m)
  end
  print ShardOutput::HOOKS_MARK if shards > 1
  print top_level_code
  print gen.emit_gem_hooks(class_units: class_units, top_level: !top_level_code.empty?)
  # CORE_CLASS_UNITS: the core's units are what mrb_init_mrblib runs when MRB_CORE_CLASS_UNITS is defined.
  if symbol == 'core_compiled'
    # CORE_CLASS_UNITS: with MRB_CORE_CLASS_UNITS the core mrblib is not loaded, so every top-level statement of it must be a unit.
    require_relative 'unit_blank'
    unit_paths = class_units.map { |unit| unit[:path] }.to_set
    residual = Dir[File.join(BC2CPP_WORLD_ROOT, "3rd/mruby/mrblib/*.rb")].sort.flat_map do |file|
      kept = Prism.parse(UnitBlank.blank(File.binread(file), unit_paths)).value.statements&.body || []
      kept.map { |stmt| "#{File.basename(file)}: #{stmt.class.name.split('::').last}" }
    end
    # Reported, not fatal: a statement that is not a unit stays unsupported (it is not run from the units).
    warn "[bc2cpp] core mrblib statements that are not units (MRB_CORE_CLASS_UNITS): #{residual.join(', ')}" unless residual.empty?

    print gen.emit_core_class_units(class_units.select { |unit| CoreDefs::INIT_SOURCE.match?(unit[:file].to_s) })
  end

  # This run's cross-TU declarations header, for other gems'
  # OTHER_DECLS_HEADER (see emit_decls_header). Always written.
  File.write(File.join(out_dir, "#{symbol}_decls.h"), gen.emit_decls_header(compiled))
  # BC2CPP_ENTRY: the host-callable entry header (codegen_entry_header.rb), beside the declarations and, when
  # BC2CPP_ENTRY_INCLUDE_DIR names it, in the build's include directory, where every host's `__has_include` finds it.
  entry_header = gen.emit_entry_header(compiled, symbol)
  # SHARD_COLOCATE (shard_colocate.rb): the hosts call these bodies directly, so no copy of them saves code.
  ShardColocate.keep = entry_header.scan(/(?<![\w$])[A-Za-z_][\w$]*_impl(?![\w$])/)
  ShardColocate.proven_guards = gen.site_proven_param_guards if ShardColocate.enabled? && ShardColocate.guards_enabled?
  File.write(File.join(out_dir, "#{symbol}_entry.h"), entry_header)
  if (entry_dir = ENV['BC2CPP_ENTRY_INCLUDE_DIR'])
    FileUtils.mkdir_p(entry_dir)
    File.write(File.join(entry_dir, "#{symbol}_entry.h"), entry_header)
  end
  profile_phase.call('C++ emission + symbol rewrite')

  warn ''
  warn '== compiled entry points =='
  compiled.each do |m|
    # A hand-written registration via plain mrb_define_method would make a
    # private/protected method public, so the listing flags visibility.
    vis =
      case m[:visibility]
      when :public then ''
      when :private then '  [private -- use mrb_define_private_method, not mrb_define_method]'
      when :protected then '  [protected -- mruby has no mrb_define_protected_method; ' \
                            'registering this with mrb_define_method makes it public, a real behavior change]'
      end
    # A ".singleton" owner (`def self.x` / `class << self`) must be registered with
    # mrb_define_class_method (onto the singleton class), not mrb_define_method.
    # Such entries are always :public (singleton privacy is not modelled), so the
    # note is appended independently of `vis`.
    singleton_note = m[:owner].end_with?('.singleton') ? '  [class method -- use mrb_define_class_method, ' \
                                                          'not mrb_define_method]' : ''
    warn "  #{m[:entry]} / #{m[:impl]}  (#{m[:owner]}##{m[:name]}, arity #{m[:arity]})#{vis}#{singleton_note}"
  end

  # CORE_DEFS: which of those bodies come from mruby's own Ruby, for the
  # coverage report's engine/core split.
  core_entries = compiled.select { |m| m[:label] && CoreDefs.core_source?(ireps[m[:label]]&.file) }
  warn ''
  warn "== core-source compiled entry points (#{core_entries.size}) =="
  core_entries.each { |m| warn "  #{m[:owner]}##{m[:name]}" }

  # ARRAY_NEW_BLOCK: `Array.new(n) { }` sites the closed world inlined, and why the others kept the call.
  warn ''
  warn '== Array.new block inlining (ARRAY_NEW_BLOCK) =='
  gen.array_new_report.sort.each { |reason, count| warn "  #{reason}: #{count}" }

  # YIELD_REACH: what the yield-free proof gave this build.
  yf = gen.yield_free_report(compiled.filter_map { |m| m[:label] })
  warn ''
  warn '== yield-free proof (YIELD_REACH) =='
  warn "  world: #{yf[:sound] ? 'closed, proof in force' : 'not a closed world, nothing is proved yield-free'}" \
       "#{yf[:seal] == true ? '' : " (Enumerator machinery not sealed: #{yf[:seal].inspect})"}"
  warn "  compiled methods: #{yf[:methods]}: #{yf[:methods_free]} yield-free, #{yf[:methods] - yf[:methods_free]} may yield " \
       "(#{yf[:methods_body_free]} have a body that cannot suspend a Fiber given a yield-free block)"
  warn "  compiled blocks with a direct entry: #{yf[:blocks]}: #{yf[:blocks_free]} yield-free, #{yf[:blocks] - yf[:blocks_free]} may yield"
  warn "  block-taking core methods with a run-time guard: #{yf[:guarded_core]}, #{yf[:guarded_core_relaxable]} stay compiled under a " \
       'Fiber when the block is yield-free'
  warn "  BLOCK_CORE_DIRECT sites: #{yf[:arm_sites]}, #{yf[:arm_sites_free]} with a yield-free block; " \
       "arms: #{yf[:arms]}, #{yf[:arms_unguarded]} with the root-context test dropped"
  warn "  methods refused as crossable under a Fiber (FIBER_REACHABILITY_UNSAFE): #{yf[:unsafe_methods]}"

  warn ''
  warn '== classes needing MRB_SET_INSTANCE_TT(..., MRB_TT_DATA) =='
  gen.embedding_classes.each { |k| warn "  #{k}" }

  # Step 6h's diagnostic: compiled entry points whose name is never a bytecode
  # call target (collect_static_call_target_names) nor a literal mrb_funcall
  # name in NATIVE_SRCS (extract_native_call_names): deletion candidates, not
  # proof. RGSS classes are the public API of per-game scripts this tool cannot
  # see (docs/rpgxp-rgss-api-gap.md), so names there are expected;
  # mruby-rpg2k/mruby-lcf have no external script layer, so their names are
  # stronger evidence.
  static_call_names = collect_static_call_target_names(ireps)
  native_call_names = extract_native_call_names(native_paths)
  # Methods mruby's C core calls through a `mrb_sym mid = MRB_SYM(...)` local
  # rather than a literal, invisible to extract_native_call_names' forward
  # lookahead, each with a verified call site in 3rd/mruby/src: initialize /
  # initialize_copy (class.c), method_missing / respond_to_missing? (vm.c,
  # kernel.c, class.c), to_s / inspect (kernel.c, array.c), == / eql? / <=> /
  # hash (object.c, array.c, kernel.c, numeric.c, hash.c), call (hash.c default
  # proc). coerce/each/to_ary/to_str/to_int/to_hash/[] were checked and are not
  # called this way in this core.
  always_reachable = %w[
    initialize initialize_copy
    method_missing respond_to_missing?
    to_s inspect
    == eql? <=> hash
    call
  ].to_set
  reachable_names = static_call_names | native_call_names | always_reachable
  never_called = compiled.reject { |m| reachable_names.include?(m[:name]) }
  warn ''
  warn "== never called (#{never_called.size} of #{compiled.size} compiled entry points -- " \
       "zero evidence in this program's own bytecode or NATIVE_SRCS; see Step 6h's own comment) =="
  if never_called.empty?
    warn '  (none)'
  else
    never_called.each { |m| warn "  #{m[:owner]}##{m[:name]}" }
  end
  profile_phase.call('diagnostics + sidecar writes')
  ProbeStats.report
end
BC2CPP_MAIN.call unless defined?(BC2CPP_DEFER_MAIN)
