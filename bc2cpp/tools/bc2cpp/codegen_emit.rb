# frozen_string_literal: true

require_relative 'branch_hints'
require_relative 'keep_fuse'
require_relative 'presym_spelling'
require_relative 'core_native_candidates'
require_relative 'native_frame_use'
require_relative 'probe_stats'

# CodeGen: per-method compile state and file-level emission.

class CodeGen
  # Does compile_method(label) come out without `#error`? A MONO target with the
  # right arity can still have an unsupported opcode in its body; SKIP_UNSUPPORTED
  # then drops its `_impl` and a direct call to it fails to link. Compiling for
  # real (memoized) is the only way to answer without duplicating compile_insn's
  # opcode list. A label already being probed reports "not known clean" (safe
  # direction), so mutually recursive MONO methods just keep mrb_funcall.
  def compiles_clean?(label)
    # CORE_BLOCK_GUARD: only the registered entry carries the guard, so no direct `_impl`
    # call may reach a guarded body.
    # RESUMABLE_ENTRY: `_impl` is the entry that hands over to the driver, not the body.
    return false if resumable_method?(label)
    if @clean_cache.key?(label)
      ProbeStats.count(:clean_hit)
      return @clean_cache[label]
    end
    return false if @probing.include?(label)

    probe_clean(label) do
      # Specialization caches emitted clone text, so its probes must keep final-code optimization.
      @clean_probe = ENV['BC2CPP_PROBE_REGISTER_FLOW'] != '0' && !entry_specialize_enabled?
      ProbeStats.count(:probe_compile)
      ProbeStats.note_probe_label(label)
      compile_method(label)
    end
  end

  PROBE_DEPTH_LIMIT = Integer(ENV.fetch('BC2CPP_PROBE_DEPTH', '32'))

  # One cleanliness probe of `label` (compiles_clean?, block_core_clean?). An answer a guard gave from an
  # in-progress probe is conditional on that probe's stack, not on this label alone, so it is not memoized in
  # @clean_cache. PROBE_CYCLE_CACHE: it is kept for the rest of the outermost probe instead, whose stack every
  # nested probe shares; without it a ring of methods whose `super` probes each other (optcarrot's
  # Oscillator#reset and its subclasses) recompiled each member for every site that reached the ring.
  def probe_clean(label)
    # PROBE_DEPTH: a probe compiles `label`, whose sends probe their targets in turn, so the nesting follows the program's
    # call chains. A program with a long chain (bc2cpp's own) nests deep enough to overflow the interpreter's stack, and
    # an mruby runner's call levels are fewer still. Past PROBE_DEPTH_LIMIT the answer is "not clean" (the safe direction,
    # as for a label already being probed): the call stays an mrb_funcall. Like a cycle's answer it depends on the stack,
    # so it is not memoized per label (@guard_cycles).
    if @probing.size >= PROBE_DEPTH_LIMIT
      @guard_cycles += 1
      ProbeStats.count(:depth_cutoff)
      return false
    end
    outermost = @probing.empty?
    if outermost
      @cycle_clean_cache = {}
      # A guarded answer cannot be reused at an arbitrary nested depth. The
      # empty-stack context is repeatable, however, while the unconditional
      # answers it reads have not changed. Only retain answers from probes
      # that did not discover any new unconditional answer themselves.
      unless @root_clean_cache_facts.equal?(@clean_cache)
        @root_clean_cache = {}
        @root_clean_cache_facts = @clean_cache
      end
      if ENV['BC2CPP_PROBE_ROOT_CACHE'] != '0' && @root_clean_cache.key?(label)
        @guard_cycles += 1
        ProbeStats.count(:root_hit)
        return @root_clean_cache[label]
      end
    end
    if @cycle_clean_cache&.key?(label) && ENV['BC2CPP_PROBE_CYCLE_CACHE'] != '0'
      ProbeStats.count(:cycle_hit)
      return @cycle_clean_cache[label]
    end

    @probing << label
    begin
      cycles = @guard_cycles
      result = with_fresh_method_state { yield }
      clean = !result[:code].include?('#error')
      # CROSS_UNIT_ROW: the registration aspec, from the same variables the wrapper is built from.
      (@probe_aspec ||= {})[label] = result[:aspec] if clean && result[:aspec]
      if cycles == @guard_cycles
        unless @clean_cache.key?(label) && @clean_cache[label] == clean
          @clean_cache = @clean_cache.merge(label => clean).freeze
        end
        ProbeStats.count(:clean_store)
      else
        (@cycle_clean_cache ||= {})[label] = clean
        ProbeStats.count(:cycle_store)
        if outermost && @root_clean_cache_facts.equal?(@clean_cache) && ENV['BC2CPP_PROBE_ROOT_CACHE'] != '0'
          @root_clean_cache[label] = clean
        end
      end
      clean
    ensure
      @probing.delete(label)
    end
  end

  def forget_root_probe_answers
    @root_clean_cache = @root_clean_cache_facts = nil
  end

  # Every ivar one compile_method call sets and clears for itself, with its
  # top-level value. A probe runs mid-way through another method's compile.
  METHOD_COMPILE_STATE = {
    :@clean_probe => false,
    :@ir_inline_remaining => 512,
    :@ir_inline_stack => nil,
    :@elem_class_hint => nil, :@block_hash_capture_hints => nil, :@block_fallback_upvars => nil,
    :@block_fallback_active => false, :@blk_param_name => nil, :@blk_param_level => 0,
    # NESTED_BLOCK_FORWARD: the BLOCK_FALLBACK body's nesting depth,
    # which @blk_param_level is derived from. Scoped like @blk_param_level (the
    # two are saved and restored together), so it resets per method too.
    :@block_fallback_depth => 0,
    :@block_ret_slot => nil, :@block_brk_slot => nil,
    # STEP_CLOSURES: the cell levels of the BLOCK_FALLBACK body being emitted. A probe run from inside one must not
    # see them: a block step it compiles reads SETUPVAR through its own frame's cells (@block_step_cell_levels) only.
    :@block_cell_levels => nil,
    :@inline_nested => nil, :@inline_nested_pre => nil, :@suppress_native_expression_send => nil,
    # LOOP_FLOW_POSITION: the enclosing inlined loop's SENDB. Saved and restored around each inlined
    # body, so a nested compile of a callee must start without the caller's loop parent.
    :@inline_loop_parent => nil,
    :@runtime_installed_names => nil, :@ensure_except_remaps => nil, :@self_class_unknown => nil,
    :@compiling_core => false, :@resumable => nil,
    :@exact_core_site => nil, :@nonnil_receiver => nil,
    # CHECKED_POOL_EXACT: the one register its arm is being compiled under a class test for.
    :@checked_pool_override => nil,
    # DECLARED_LOOP_ELEMENT: the inlined loop bodies being compiled under an element guard.
    :@declared_loop_elements => nil,
    # INDEX_CLOSED: set while a shared index helper builds its chain; a probe compiled meanwhile must not see it.
    :@index_closed_build => nil
  }.freeze

  METHOD_COMPILE_IVARS = METHOD_COMPILE_STATE.keys.freeze

  # Runs a nested compile against top-level state, then restores the caller's
  # state, so neither compile sees or clobbers the other's.
  def with_fresh_method_state
    saved = METHOD_COMPILE_IVARS.map { |ivar| instance_variable_get(ivar) }
    METHOD_COMPILE_STATE.each { |ivar, initial| instance_variable_set(ivar, initial) }
    yield
  ensure
    if saved
      METHOD_COMPILE_IVARS.each_with_index { |ivar, index| instance_variable_set(ivar, saved[index]) }
    end
  end

  def embed_type(owner, ivar)
    (@ivar_layout[embed_storage_owner(owner)] || {})[ivar]
  end

  def embedding_classes
    owners = @ivar_layout.keys.to_set
    @superclass_of.each do |klass, superclass|
      next unless superclass.is_a?(String) && !klass.end_with?('.singleton')

      seen = Set.new
      while superclass.is_a?(String) && !seen.include?(superclass)
        break if @ivar_layout.key?(superclass) && owners.add?(klass)

        seen << superclass
        superclass = @superclass_of[superclass]
      end
    end
    owners.to_a.sort
  end

  # INSTANCE_TT_SETUP: every class in embedding_classes stores ivars in an RData
  # payload, so its instances must be MRB_TT_DATA (GETIV/SETIV and mrb_data_init
  # assume it). This generates the MRB_SET_INSTANCE_TT setup for exactly those
  # classes instead of hand-kept register.cxx calls that drifted. A class whose
  # constant is not defined yet is skipped: each compiled gem calls this at its
  # gem_init, and a later gem's call picks it up. Idempotent.
  # OWNER_METHOD_REGISTRATION: generates the method registration for every
  # compiled entry of `owners` from the same :aspec data the entry wrapper's
  # mrb_get_args uses, so the two cannot drift (hand registration missed many
  # entries, leaving interpreted fallbacks reading nil from embedded ivars).
  # Idempotent with an identical hand registration: mrb_define_method overwrites.
  # :protected is skipped (mruby has no mrb_define_protected_method, and
  # mrb_define_method would make it public). A `.singleton` owner registers via
  # mrb_define_class_method; a private one via
  # bc2cpp_define_private_class_method (below).
  # STATIC_DISPATCH_UNREGISTRATION: entries in `unregistered` are
  # skipped: static_dispatch_registrations.rb proved no runtime lookup reaches
  # them, so the wrapper is dead, and with no dynamic lookup there is no
  # interpreted fallback to read iv_tbl.
  # BC2CPP_UNREGISTERED_EXTRA ("Owner#name,..."): more entries to leave unregistered, for a check fixture that has
  # no place in the committed lists (scripts/bc2cpp/unregistered_verify_check.rb).
  def emit_owner_registrations(compiled, owners, core_owners: owners, unregistered: unregistered_keys)
    by_owner, targets = registration_targets(compiled, owners)
    accessors = left_out_accessors(compiled, unregistered)
    natives = left_out_natives(compiled, unregistered)
    core_rom = left_out_core_rom
    core_ram = left_out_core_ram
    core_undef = left_out_core_undef
    engine_rom = left_out_engine_rom

    # PRIVATE_CLASS_METHOD_SUPPORT: mruby has no mrb_define_private_class_method.
    # mrb_define_method_raw (src/class.c) only forces a singleton-class method
    # public while its visibility is still the MT_VDEFAULT sentinel, so setting
    # MRB_METHOD_PRIVATE_FL first keeps it private -- public MRB_API only, no
    # submodule patch.
    needs_private_class_method = targets.any? do |o|
      o.end_with?('.singleton') && by_owner[o].any? { |m| m[:visibility] == :private }
    end

    # Always emitted, even empty, so every gem_init can call it unconditionally.
    out = +"// OWNER_METHOD_REGISTRATION -- see bc2cpp.rb's own emit_owner_registrations comment.\n"
    if needs_private_class_method
      out << <<~CPP
        [[maybe_unused]] static void bc2cpp_define_private_class_method_id(mrb_state* M, struct RClass* c, mrb_sym name, mrb_func_t func, mrb_aspec aspec) {
          int ai = mrb_gc_arena_save(M);
          struct RClass* sc = mrb_singleton_class_ptr(M, mrb_obj_value(c));
          mrb_method_t m;
          MRB_METHOD_FROM_FUNC(m, func);
          m.flags |= aspec;
          MRB_METHOD_SET_VISIBILITY(m, MRB_METHOD_PRIVATE_FL);
          mrb_define_method_raw(M, sc, name, m);
          mrb_gc_arena_restore(M, ai);
        }
        // NAME_LITERALS: a literal name is a symbol at the call (mrb_intern_lit: a constant without presym names).
        #define bc2cpp_define_private_class_method(M, c, name, func, aspec) \\
          bc2cpp_define_private_class_method_id(M, c, mrb_intern_lit(M, name), func, aspec)
      CPP
    end
    # LEFT_OUT: what stands in for an entry the build leaves out of the tables. A verify build registers the stub
    # under its name, so a lookup the proof missed aborts naming the method instead of raising a NoMethodError far
    # from its cause. Any other build removes what the gem's mrblib defined there (bytecode, or an attr accessor),
    # which the stub would have replaced, and a closed build records it for RESPOND_TO_PHANTOM (bc2cpp.rb).
    if [accessors, natives, core_rom, core_ram, core_undef, engine_rom].any?(&:any?) ||
       compiled.any? do |m|
         names = [m[:name], *Array(self.class.core_aliases&.dig([m[:owner], m[:name]]))]
         names.any? { |name| unregistered.include?("#{m[:owner]}##{name}") }
       end
      out << <<~CPP
        #ifdef BC2CPP_UNREGISTERED_VERIFY
        #include <stdio.h>
        #include <stdlib.h>
        // UNREGISTERED_VERIFY: what a by-name lookup of an unregistered (statically dispatched only) entry finds.
        static mrb_value bc2cpp_unregistered_stub(mrb_state* M, mrb_value self) {
          fprintf(stderr, "bc2cpp: UNREGISTERED_VERIFY: unregistered method looked up by name: %s#%s\\n",
                  mrb_obj_classname(M, self), mrb_sym_name(M, M->c->ci->mid));
          fflush(stderr);
          abort();
        }
        #endif
        // LEFT_OUT_NATIVES: the class at `path` under Object, or NULL when some segment is not defined.
        [[maybe_unused]] static struct RClass* bc2cpp_native_owner(mrb_state* M, const mrb_sym* path, int n) {
          mrb_value v = mrb_obj_value(M->object_class);
          for (int i = 0; i < n; i++) {
            mrb_sym id = path[i];
            if (!mrb_const_defined_at(M, v, id)) return NULL;
            v = mrb_const_get(M, v, id);
          }
          return mrb_class_ptr(v);
        }
        [[maybe_unused]] static void bc2cpp_left_out_id(mrb_state* M, struct RClass* c, mrb_sym id, mrb_bool singleton) {
        #if defined(BC2CPP_UNREGISTERED_VERIFY)
          if (singleton) mrb_define_class_method_id(M, c, id, bc2cpp_unregistered_stub, MRB_ARGS_ANY());
          else mrb_define_method_id(M, c, id, bc2cpp_unregistered_stub, MRB_ARGS_ANY());
        #else
          struct RClass* owner = singleton ? mrb_class_ptr(mrb_singleton_class(M, mrb_obj_value(c))) : c;
          // Only a definition on the owner itself: an inherited one belongs to another entry.
          struct RClass* definer = owner;
          mrb_method_t m = bc2cpp_find_method(M, &definer, id);
          if (!MRB_METHOD_UNDEF_P(m) && definer == owner) mrb_remove_method(M, owner, id);
        #if defined(BC2CPP_RESPOND_TO_PHANTOM)
          bc2cpp_phantom_add(M, owner, id);
        #endif
        #endif
        }
        #define bc2cpp_left_out(M, c, name, singleton) bc2cpp_left_out_id(M, c, mrb_intern_lit(M, name), singleton)
        // LEFT_OUT_TABLE (CodeGen#left_out_table): what the bc2cpp_left_out calls of one registration half did, as one
        // const stream. Per owner: {flags, n, n path syms, count, count name syms}; flags 1 a singleton entry, 2 an
        // owner the build may not define (a native's, as bc2cpp_native_owner); 0xffff ends it.
        [[maybe_unused]] static uint16_t bc2cpp_left_out_sym_too_wide(mrb_sym s) { return (uint16_t)s; }
        [[maybe_unused]] static constexpr uint16_t bc2cpp_lo_sym(mrb_sym s) {
          // Not a constant expression past 16 bits, so a table naming such a presym does not compile.
          return s < 0xffff ? (uint16_t)s : bc2cpp_left_out_sym_too_wide(s);
        }
        [[maybe_unused]] static void bc2cpp_left_out_walk(mrb_state* M, const uint16_t* rows) {
        #if defined(BC2CPP_RESPOND_TO_PHANTOM) && !defined(BC2CPP_UNREGISTERED_VERIFY)
          mrb_value owners = bc2cpp_phantom_add_stream(M, rows);
        #endif
          int ai = mrb_gc_arena_save(M);
          for (const uint16_t* p = rows; *p != 0xffff; mrb_gc_arena_restore(M, ai)) {
            unsigned flags = p[0], n = p[1];
            mrb_value v = mrb_obj_value(M->object_class);
            bool found = true;
            for (unsigned i = 0; i < n && found; i++) {
              mrb_sym seg = (mrb_sym)p[2 + i];
              found = !(flags & 2) || mrb_const_defined_at(M, v, seg);
              if (found) v = mrb_const_get(M, v, seg);
            }
            p += 2 + n;
            unsigned count = *p++;
            const uint16_t* names = p;
            p += count;
            struct RClass* c = found ? mrb_class_ptr(v) : NULL;
            bool singleton = flags & 1;
        #if defined(BC2CPP_UNREGISTERED_VERIFY)
            for (unsigned i = 0; c && i < count; i++) {
              if (singleton) mrb_define_class_method_id(M, c, (mrb_sym)names[i], bc2cpp_unregistered_stub, MRB_ARGS_ANY());
              else mrb_define_method_id(M, c, (mrb_sym)names[i], bc2cpp_unregistered_stub, MRB_ARGS_ANY());
            }
        #else
            struct RClass* owner = c && singleton ? mrb_class_ptr(mrb_singleton_class(M, mrb_obj_value(c))) : c;
            for (unsigned i = 0; owner && i < count; i++) {
              mrb_sym id = (mrb_sym)names[i];
              struct RClass* definer = owner;
              mrb_method_t m = bc2cpp_find_method(M, &definer, id);
              if (!MRB_METHOD_UNDEF_P(m) && definer == owner) mrb_remove_method(M, owner, id);
            }
        #if defined(BC2CPP_RESPOND_TO_PHANTOM)
            mrb_ary_push(M, owners, owner ? mrb_obj_value(owner) : mrb_nil_value());
        #endif
        #endif
          }
        }
        // UNDEF_LEFT_OUT: removes the owner's own undef entry for `name` (CoreNativeCandidates.undef_candidates), so the
        // inherited method shows; nothing else is touched. A verify build stubs the name instead, as bc2cpp_left_out does.
        [[maybe_unused]] static int bc2cpp_own_undef_cb(mrb_state*, mrb_sym id, mrb_method_t m, void* p) {
          mrb_sym* want = static_cast<mrb_sym*>(p);
          if (id != *want) return 0;
          *want = MRB_METHOD_UNDEF_P(m) ? 0 : id;
          return 1;
        }
        [[maybe_unused]] static void bc2cpp_left_out_undef_id(mrb_state* M, struct RClass* c, mrb_sym id, mrb_bool singleton) {
        #if defined(BC2CPP_UNREGISTERED_VERIFY)
          bc2cpp_left_out_id(M, c, id, singleton);
        #else
          struct RClass* owner = singleton ? mrb_class_ptr(mrb_singleton_class(M, mrb_obj_value(c))) : c;
          mrb_sym found = id;
          mrb_mt_foreach(M, owner, bc2cpp_own_undef_cb, &found);
          if (found == 0) mrb_remove_method(M, owner, id);
        #endif
        }
        #define bc2cpp_left_out_undef(M, c, name, singleton) bc2cpp_left_out_undef_id(M, c, mrb_intern_lit(M, name), singleton)
      CPP
    end
    # REGISTRATION_SPLIT: the `core_owners` half resolves only classes that exist before any program class body
    # runs, so a program can install it first and the program half once its classes are defined (the optcarrot
    # probe's install_prelude! / install!). bc2cpp_register_owner_methods runs both, in the same order as one list.
    core_targets, program_targets = targets.partition { |owner| core_owners.include?(owner) }
    rom = rom_method_tables? ? +'' : nil
    head = out
    bodies = +''
    { 'core' => core_targets, 'program' => program_targets }.each do |part, part_targets|
      out = +''
      @left_out_rows = left_out_table? ? { groups: {}, defined: Set.new } : nil
      emit_owner_registration_lines(out, part_targets, by_owner, unregistered, rom: rom && [rom, part])
      if part == 'core' && core_rom.any?
        # CORE_NATIVE_CANDIDATES: the build's tables already lack these entries; only a verify build stubs them.
        # A default hook is looked up on purpose and its absence is the no-op (hook_call, 3rd/mruby/src/class.c): no stub.
        out << "#ifdef BC2CPP_UNREGISTERED_VERIFY\n"
        emit_left_out_native_lines(out, core_rom.reject { |owner, name| CoreNativeCandidates::HOOK_DEFAULTS.include?("#{owner}##{name}") }, table: false)
        out << "#endif\n"
      end
      emit_left_out_native_lines(out, core_ram) if part == 'core'
      emit_left_out_native_lines(out, core_undef, call: 'bc2cpp_left_out_undef') if part == 'core'
      if part == 'program'
        emit_left_out_accessor_lines(out, accessors)
        emit_left_out_native_lines(out, natives)
        if engine_rom.any?
          # ENGINE_ROM: the build's tables already lack these entries; only a verify build stubs them.
          out << "#ifdef BC2CPP_UNREGISTERED_VERIFY\n"
          emit_left_out_native_lines(out, engine_rom, table: false)
          out << "#endif\n"
        end
      end
      bodies << "static void bc2cpp_register_#{part}_owner_methods([[maybe_unused]] mrb_state* M) {\n"
      bodies << left_out_table(rom, part) << out << "}\n"
      @left_out_rows = nil
    end
    out = head
    out << rom.to_s << bodies
    out << "static void bc2cpp_register_owner_methods(mrb_state* M) {\n"
    out << "  bc2cpp_proc_call_capture(M);\n"
    out << "  bc2cpp_register_core_owner_methods(M);\n"
    out << "  bc2cpp_register_program_owner_methods(M);\n"
    out << "  bc2cpp_proc_specs_install(M);\n"
    out << "}\n\n"
    out
  end

  def named_registration_entries(compiled, owners)
    copies = module_function_copies(compiled)
    targets = (owners + copies.map { |m| m[:owner] }).to_set
    excluded = unregistered_keys
    (compiled + copies).flat_map do |m|
      next [] unless targets.include?(m[:owner]) && %i[public private].include?(m[:visibility])

      names = [m[:name]]
      names += self.class.core_aliases&.dig([m[:owner], m[:name]]) || [] if @owner_of[m[:label]]&.core
      names.map do |name|
        { owner: m[:owner], name: name, implementation: m[:name],
          excluded: excluded.include?("#{m[:owner]}##{m[:name]}") || excluded.include?("#{m[:owner]}##{name}") }
      end
    end.uniq { |row| [row[:owner], row[:name]] }
  end

  def emit_owner_registration_lines(out, targets, by_owner, unregistered, rom: nil)
    targets.each do |owner|
      singleton = owner.end_with?('.singleton')
      var = "bc2cpp_owner_reg_#{sanitize(owner)}"
      whole = out
      out = +''
      # In call order: a String is a line as it stands, a Hash a definition (a table row in ROM_METHOD_TABLES).
      ops = []
      left_out = Set.new
      by_owner[owner].each do |m|
        fn = registration_define_fn(m, singleton)
        unless fn
          ops << "  // #{owner}##{m[:name]} left unregistered (:#{m[:visibility]} has no safe registration call).\n"
          next
        end
        names = registration_names(owner, m)
        if unregistered.include?("#{owner}##{m[:name]}")
          ops << "  // #{owner}##{m[:name]} left unregistered: statically dispatched only (docs/adr/0203).\n"
        end
        omitted, names = names.partition { |name| unregistered.include?("#{owner}##{name}") }
        omitted.each { |name| ops << [:left_out, name] }
        left_out.merge(omitted)
        names.each do |name|
          ops << { name: name, key: rom && presym_key(name), fn: fn, entry: m[:entry], aspec: m[:aspec],
                   private: m[:visibility] == :private, ctor: ctor_row_keys.include?("#{owner}##{name}"),
                   frame_free: NativeFrameUse.flag? && NativeFrameUse.reader?(m) }
        end
      end
      rows = ops.grep(Hash)
      # A name both left out and defined keeps the calls' order, which one table installed after them would not.
      table = rom && rows.none? { |row| left_out.include?(row[:name]) }
      @left_out_rows&.[](:defined)&.merge(rows.map { |row| "#{owner}##{row[:name]}" })
      defined = rows.to_set { |row| row[:name] }
      ops.each do |op|
        next out << op if op.is_a?(String)

        if op.is_a?(Array)
          name = op[1]
          next if !defined.include?(name) && left_out_row(owner, name, optional: false)

          next out << "  bc2cpp_left_out(M, #{var}, #{c_string_literal(name)}, #{singleton});\n"
        end
        next if table && op[:key]

        # FRAME_FREE_FLAG (native_frame_use.rb): define_method_id ORs the aspec argument into the entry's flags.
        aspec = op[:frame_free] ? "(#{op[:aspec]}) | MRB_METHOD_FRAMEFREE_FL" : op[:aspec]
        out << "  #{op[:fn]}(M, #{var}, #{c_string_literal(op[:name])}, #{op[:entry]}, #{aspec});\n"
      end
      rows = rows.select { |row| row[:key] }
      out << rom_method_table(rom, owner, var, singleton, rows) if table && !rows.empty?
      # An owner the stream took every call of needs no lookup here.
      whole << "  struct RClass* #{var} = #{registration_class_expr(owner, whole)};\n" if out.include?(var)
      whole << out
      out = whole
    end
  end

  # The compiled entries by owner (with the MODULE_FUNCTION_COPY copies) and the owners emit_owner_registrations
  # registers, in its order.
  def registration_targets(compiled, owners)
    by_owner = compiled.group_by { |m| m[:owner] }
    copies = module_function_copies(compiled)
    copies.each { |m| (by_owner[m[:owner]] ||= []) << m }
    [by_owner, (owners + copies.map { |m| m[:owner] }).uniq.select { |o| by_owner.key?(o) }]
  end

  # The mruby call that registers +m+ on its owner, or nil when its visibility has no safe one.
  def registration_define_fn(m, singleton)
    if singleton
      m[:visibility] == :private ? 'bc2cpp_define_private_class_method' : 'mrb_define_class_method'
    elsif m[:visibility] == :private
      'mrb_define_private_method'
    elsif m[:visibility] == :public
      'mrb_define_method'
    end
  end

  # The names +m+ registers under: its own, and for a core entry (CORE_ALIASES) the names the bytecode aliased it to.
  # A left-out source still registers the aliases the build keeps (SETTLED_ALIASES, core_native_candidates.rb).
  def registration_names(owner, m)
    names = [m[:name]]
    names += self.class.core_aliases&.dig([owner, m[:name]]) || [] if @owner_of[m[:label]]&.core
    names
  end

  # LEFT_OUT_ATTR: the "Owner#name" keys the registration removes from their owner (each left_out of
  # emit_owner_registration_lines, and each left_out_accessors entry): a class unit of this gem runs before it.
  def registration_removed_keys(compiled, owners, unregistered: unregistered_keys)
    by_owner, targets = registration_targets(compiled, owners)
    keys = left_out_accessors(compiled, unregistered).to_set { |owner, name| "#{owner}##{name}" }
    targets.each do |owner|
      by_owner[owner].each do |m|
        next unless registration_define_fn(m, owner.end_with?('.singleton'))

        registration_names(owner, m).each { |name| keys << "#{owner}##{name}" if unregistered.include?("#{owner}##{name}") }
      end
    end
    keys
  end

  # CONST_PATH_WALK: the class at +owner+'s path for init code, `mrb_const_get` from Object down each segment (a
  # missing one raises NameError). A path of two or more presym segments is a function-local uint16_t row, written to
  # +out+ ahead of the use and walked by bc2cpp_const_path_class (CONST_PATH_WALK_HELPER), in place of one inlined call
  # per segment. BC2CPP_CONST_PATH_WALK=0 keeps the inlined chain.
  def registration_class_expr(owner, out)
    path = lexical_scope_path(owner)
    keys = const_path_walk? && path.size >= 2 && path.map { |seg| presym_key(seg) }
    return "mrb_class_ptr(#{const_chain_value_expr(owner)})" unless keys && keys.all?

    @const_path_rows = (@const_path_rows || 0) + 1
    row = "bc2cpp_cpath_#{@const_path_rows}"
    out << "  static constexpr uint16_t #{row}[] = {#{keys.size}, #{keys.map { |k| "bc2cpp_cpath_sym(#{k})" }.join(', ')}};\n"
    "bc2cpp_const_path_class(M, #{row})"
  end

  # The presym keys CONST_PATH_WALK rows hold exist only with ROM_METHOD_TABLES and BC2CPP_PRESYM_OWNERS.
  def const_path_walk?
    rom_method_tables? && ENV['BC2CPP_PRESYM_OWNERS'] != '0' && ENV['BC2CPP_CONST_PATH_WALK'] != '0'
  end

  # CONST_PATH_WALK's row reader: the chained mrb_const_get calls it replaces, in the same order.
  CONST_PATH_WALK_HELPER = <<~CPP
    [[maybe_unused]] static uint16_t bc2cpp_cpath_sym_too_wide(mrb_sym s) { return (uint16_t)s; }
    [[maybe_unused]] static constexpr uint16_t bc2cpp_cpath_sym(mrb_sym s) {
      // Not a constant expression past 16 bits, so a row naming such a presym does not compile.
      return s < 0xffff ? (uint16_t)s : bc2cpp_cpath_sym_too_wide(s);
    }
    [[maybe_unused]] [[gnu::noinline]] static struct RClass* bc2cpp_const_path_class(mrb_state* M, const uint16_t* row) {
      mrb_value v = mrb_obj_value(M->object_class);
      for (unsigned i = 1; i <= row[0]; i++) v = mrb_const_get(M, v, (mrb_sym)row[i]);
      return mrb_class_ptr(v);
    }
  CPP

  # ROM_METHOD_TABLES (BC2CPP_ROM_METHOD_TABLES=1, set for the rake gem build, whose presym scan reads the generated
  # sources): one const mrb_mt_entry table per owner and half. A later row of a name wins, as the later
  # mrb_define_method did; the forced-private names are mrb_define_method_raw's.
  def rom_method_tables?
    ENV['BC2CPP_ROM_METHOD_TABLES'] == '1'
  end

  ROM_FORCED_PRIVATE = %w[initialize initialize_copy respond_to_missing?].freeze

  def rom_method_table((tables, part), owner, var, singleton, rows)
    rows = rows.reverse.uniq { |row| row[:name] }.reverse
    table = "bc2cpp_mt_#{part}_#{sanitize(owner)}"
    record_rom_table(owner, table, rows)
    tables << "static const mrb_mt_entry #{table}[] = {\n"
    rows.each do |row|
      flags = row[:aspec].to_s
      flags = "(#{flags}) | MRB_MT_PRIVATE" if row[:private] || ROM_FORCED_PRIVATE.include?(row[:name])
      flags = "(#{flags}) | MRB_MT_FRAMEFREE" if row[:frame_free]
      # CTOR_ROWS: a row only the constructions find (MRB_MT_CTOR_ROW).
      macro = row[:ctor] ? 'MRB_MT_ENTRY_CTOR_' : 'MRB_MT_ENTRY'
      tables << "  #{macro}(#{row[:entry]}, #{row[:key]}, #{flags})\n"
    end
    tables << "};\n"
    tables << rom_table_wrapper(table)
    "  bc2cpp_mt_chain(M, #{var}, #{table}, (int)(sizeof(#{table}) / sizeof(#{table}[0])), BC2CPP_MT_TBL(#{table}), " \
      "#{singleton});\n"
  end

  # ROM_TBL: the table's own const layer (MRB_MT_ROM_TBL), which a class with no table yet installs with no heap.
  def rom_table_wrapper(table)
    "#ifdef MRB_MT_ROM_TBL\nstatic const mrb_mt_tbl #{table}_tbl = MRB_MT_ROM_TBL(#{table});\n#endif\n"
  end

  # The owner's table and its rows by name, with the visibility each row gives (ROM_CLASS_BODY_DEFS reads them).
  def record_rom_table(owner, table, rows)
    by_name = rows.to_h do |row|
      [row[:name], { entry: row[:entry], private: !!row[:private] || ROM_FORCED_PRIVATE.include?(row[:name]),
                     ctor: !!row[:ctor] }]
    end
    (@rom_tables ||= {})[owner] = { table: table, rows: by_name }
  end

  # CTOR_ROWS, ENGINE_ROWS: the compiled entries this closed build keeps as rows of their table.
  def ctor_row_keys
    @ctor_row_keys ||= if StaticDispatchLists.closed_build?
                         (static_dispatch_lists.ctor_rows || Set.new) | (static_dispatch_lists.engine_rows || Set.new)
                       else
                         Set.new
                       end
  end

  def presym_key(name)
    PresymSpelling.key(name)
  end

  # ROM_INSTALL: chains one table into the class (its origin, as mrb_define_method_raw writes there) and drops the
  # heap top's entries of the same names (a class unit's or a native's definition), which mrb_define_method replaced.
  # A table already in the chain (a class unit installed it, ROM_CLASS_BODY_DEFS) is not chained again.
  # ROM_TBL: `tbl` is the table's const layer (rom_table_wrapper), or null where the mruby has none.
  ROM_INSTALL_HELPER = <<~CPP
    #ifdef MRB_MT_ROM_TBL
    #define BC2CPP_MT_TBL(t) (&t##_tbl)
    #else
    #define BC2CPP_MT_TBL(t) nullptr
    #endif
    #ifndef MRB_CLASS_MT
    #define MRB_CLASS_MT(c) ((c)->mt)
    #endif
    [[maybe_unused]] static void bc2cpp_mt_chain(mrb_state* M, struct RClass* c, const mrb_mt_entry* entries, int n, const mrb_mt_tbl* tbl, bool singleton) {
      if (singleton) c = mrb_class_ptr(mrb_singleton_class(M, mrb_obj_value(c)));
      MRB_CLASS_ORIGIN(c);
      bool chained = false;
      for (mrb_mt_tbl* t = MRB_CLASS_MT(c); t && !chained; t = t->next) chained = t->ptr == entries;
    #ifdef MRB_MT_ROM_TBL
      if (!chained && tbl) mrb_mt_init_rom_tbl(M, c, tbl);
      else
    #endif
      if (!chained) mrb_mt_init_rom(M, c, entries, n);
      const int flag_bits = MRB_MT_READONLY_BIT | MRB_MT_FROZEN_BIT;
      for (mrb_mt_tbl* t = MRB_CLASS_MT(c); t && t->ptr != entries; t = t->next) {
        if (t->alloc & MRB_MT_READONLY_BIT) continue;
        for (int i = 0; i < t->size;) {
          bool shadowed = false;
          for (int k = 0; k < n && !shadowed; k++) shadowed = entries[k].key == t->ptr[i].key;
          if (shadowed) t->ptr[i] = t->ptr[--t->size];
          else i++;
        }
        int flags = t->alloc & flag_bits;
        if (t->size == 0) {
          mrb_free(M, t->ptr);
          t->ptr = NULL;
          t->alloc = flags;
        } else if (t->size < (t->alloc & ~flag_bits)) {
          t->ptr = (mrb_mt_entry*)mrb_realloc(M, t->ptr, sizeof(mrb_mt_entry) * (size_t)t->size);
          t->alloc = flags | t->size;
        }
      }
      mrb_method_cache_clear(M);
    }
    [[maybe_unused]] static void bc2cpp_mt_install(mrb_state* M, struct RClass* c, const mrb_mt_entry* entries, int n, bool singleton) {
      bc2cpp_mt_chain(M, c, entries, n, nullptr, singleton);
    }
  CPP

  # LEFT_OUT_TABLE (BC2CPP_LEFT_OUT_TABLE, on with ROM_METHOD_TABLES, whose presym spellings it needs): the half's
  # bc2cpp_left_out calls become one const stream that bc2cpp_left_out_walk runs first, and RESPOND_TO_PHANTOM reads
  # in place of a heap entry per name. Running them first is sound because each only removes the owner's own
  # definition of its name and the half defines none of those names on that owner (left_out_row keeps such a call).
  def left_out_table?
    rom_method_tables? && ENV['BC2CPP_LEFT_OUT_TABLE'] != '0'
  end

  # Takes Owner#name into the half's stream, or false when it stays a call: a name the half defines on the owner
  # (the call's order matters there), or one presym cannot spell.
  def left_out_row(owner, name, optional:)
    lo = @left_out_rows
    return false unless lo && !lo[:defined].include?("#{owner}##{name}")

    key = presym_key(name)
    path = lexical_scope_path(owner).map { |seg| presym_key(seg) }
    return false unless key && path.all?

    (lo[:groups][[owner, optional, !optional && phantom_free?(name)]] ||= []) << key
    true
  end

  # RESPOND_TO_NAMES: whether the stream row of a left-out compiled entry or accessor named +name+ does nothing in this
  # build. VM-free, nothing defines such an entry (no mrblib loads, a class unit skips a left-out def or accessor), so
  # the walk removes nothing, and only a respond_to? of a name in the proof's set reads the phantom. Natives are
  # registered, so their rows stay. A verify build still walks every row. BC2CPP_RESPOND_TO_NAMES=0 keeps them all.
  def phantom_free?(name)
    return false unless ENV['BC2CPP_VM_FREE'] == '1' && ENV['BC2CPP_LEFT_OUT_ATTR'] != '0' &&
                        ENV['BC2CPP_RESPOND_TO_NAMES'] != '0' && StaticDispatchLists.closed_build?

    asked = static_dispatch_lists.respond_to_names
    !asked.nil? && !asked.include?(name)
  end

  # The half's stream (into the ROM tables) and the call that walks it; empty when no row was taken. The rows
  # phantom_free? drops form a second stream, local to the registration, that only a verify build has.
  def left_out_table(tables, part)
    groups = @left_out_rows&.[](:groups)
    return '' if groups.nil? || groups.empty?

    kept, dropped = groups.partition { |(_owner, _optional, free), _keys| !free }
    call = +''
    unless kept.empty?
      table = "bc2cpp_left_out_#{part}"
      tables << "// LEFT_OUT_TABLE\nstatic constexpr uint16_t #{table}[] = {\n" << left_out_rows_text(kept) << "};\n"
      call << "  bc2cpp_left_out_walk(M, #{table});\n"
    end
    unless dropped.empty?
      table = "bc2cpp_left_out_#{part}_verify"
      call << "#ifdef BC2CPP_UNREGISTERED_VERIFY\n  {\n    static constexpr uint16_t #{table}[] = {\n" \
           << left_out_rows_text(dropped) << "};\n    bc2cpp_left_out_walk(M, #{table});\n  }\n#endif\n"
    end
    call
  end

  def left_out_rows_text(groups)
    text = +''
    groups.each do |(owner, optional), keys|
      path = lexical_scope_path(owner).map { |seg| "bc2cpp_lo_sym(#{presym_key(seg)})" }
      flags = (owner.end_with?('.singleton') ? 1 : 0) | (optional ? 2 : 0)
      keys = keys.uniq
      text << "  #{flags}, #{path.size}, #{path.join(', ')}, #{keys.size},\n"
      keys.each_slice(4) { |slice| text << "  #{slice.map { |k| "bc2cpp_lo_sym(#{k})" }.join(', ')},\n" }
    end
    text << "  0xffff\n"
  end

  # The removal of each listed accessor (left_out_accessors), in the program half: its owner is a program class.
  def emit_left_out_accessor_lines(out, accessors)
    accessors.group_by(&:first).each do |owner, entries|
      entries = entries.reject { |_, name| left_out_row(owner, name, optional: false) }
      next if entries.empty?

      var = "bc2cpp_owner_acc_#{sanitize(owner)}"
      out << "  struct RClass* #{var} = #{registration_class_expr(owner, out)};\n"
      entries.each do |_, name|
        out << "  // #{owner}##{name} (attr accessor) left unregistered: statically dispatched only (docs/adr/0203).\n"
        out << "  bc2cpp_left_out(M, #{var}, #{c_string_literal(name)}, #{owner.end_with?('.singleton')});\n"
      end
    end
  end

  # The removal of each listed native (left_out_natives), in the program half. A native's class may be missing from a
  # build that does not link its source.
  def emit_left_out_native_lines(out, natives, call: 'bc2cpp_left_out', table: true)
    natives.group_by(&:first).each do |owner, entries|
      entries = entries.reject { |_, name| table && call == 'bc2cpp_left_out' && left_out_row(owner, name, optional: true) }
      next if entries.empty?

      path = lexical_scope_path(owner).map { |seg| "mrb_intern_lit(M, #{c_string_literal(seg)})" }
      out << "  {\n    const mrb_sym path[] = {#{path.join(', ')}};\n"
      out << "    if (struct RClass* c = bc2cpp_native_owner(M, path, #{path.size})) {\n"
      entries.each do |_, name|
        out << "      // #{owner}##{name} (native) left unregistered: statically dispatched only (docs/adr/0203).\n"
        out << "      #{call}(M, c, #{c_string_literal(name)}, #{owner.end_with?('.singleton')});\n"
      end
      out << "    }\n  }\n"
    end
  end

  # The Owner#name keys this build leaves out of its method tables: what emit_owner_registrations skips, and what
  # Closed builds also omit core_left_out definitions from class/load code. C++ implementations remain available
  # to direct calls; omitting a registration does not itself omit the generated function.
  def unregistered_keys(lists: nil)
    lists ||= static_dispatch_lists
    keys = lists.for_build(ENV['BC2CPP_BUILD_NAME'])
    keys |= lists.core_left_out | lists.core_excluded if StaticDispatchLists.closed_build?
    keys | ENV.fetch('BC2CPP_UNREGISTERED_EXTRA', '').split(',').to_set
  end

  # OWNER_ROWS_TRIM (owner_call_direct.rb): a real gem build's owner calls carry rows only for the owners it leaves out.
  # The proof's generation (OUT_SYMBOL never_called_probe) and a fixture keep every row; BC2CPP_OWNER_ROWS=left_out or
  # =all forces either.
  def owner_rows_trim?
    case ENV['BC2CPP_OWNER_ROWS']
    when 'left_out' then true
    when 'all' then false
    else BC2CPP_COMPILED_GEMS.values.any? { |gem| gem[:out_symbol] == ENV['OUT_SYMBOL'] }
    end
  end

  # The proof's output for this run (static_dispatch_lists.rb). A real gem build has to be given it: running without
  # would register every name, or none, and ship a method table the proof was never run for. A fixture or a probe
  # (any other OUT_SYMBOL) has no engine names to leave out.
  def static_dispatch_lists
    real = BC2CPP_COMPILED_GEMS.values.any? { |gem| gem[:out_symbol] == ENV['OUT_SYMBOL'] }
    StaticDispatchLists.current(required: real)
  end

  # CORE_NATIVE_CANDIDATES: [owner, name] of each core ROM entry the closed build leaves out of its tables
  # (StaticDispatchLists#core_excluded). The core gem registers them; only a verify build has anything to register.
  def left_out_core_rom
    return [] unless ENV['OUT_SYMBOL'] == BC2CPP_COMPILED_GEMS.fetch('mruby-core-compiled')[:out_symbol] &&
                     StaticDispatchLists.closed_build?

    static_dispatch_lists.core_excluded.map { |key| key.split('#', 2) }.sort
  end

  # CORE_RAM_CANDIDATES: [owner, name] of each core run-time registration the closed build removes
  # (StaticDispatchLists#core_left_out), from the core gem's core half like a left-out native. A class the build does not
  # define is skipped (bc2cpp_native_owner).
  def left_out_core_ram
    return [] unless ENV['OUT_SYMBOL'] == BC2CPP_COMPILED_GEMS.fetch('mruby-core-compiled')[:out_symbol] &&
                     StaticDispatchLists.closed_build?

    static_dispatch_lists.core_left_out.map { |key| key.split('#', 2) }.sort
  end

  # UNDEF_LEFT_OUT: [owner, name] of each core undef entry the closed build removes after init
  # (StaticDispatchLists#core_undef_left_out), from the core gem's core half.
  def left_out_core_undef
    return [] unless ENV['OUT_SYMBOL'] == BC2CPP_COMPILED_GEMS.fetch('mruby-core-compiled')[:out_symbol] &&
                     StaticDispatchLists.closed_build?

    static_dispatch_lists.core_undef_left_out.map { |key| key.split('#', 2) }.sort
  end

  # ENGINE_ROM: [owner, name] of each engine ROM entry of this gem's owners that the closed build leaves out of its tables
  # (StaticDispatchLists#engine_rom). Only a verify build has anything to register.
  def left_out_engine_rom
    symbol = ENV['OUT_SYMBOL']
    return [] unless symbol && StaticDispatchLists.closed_build?

    gem = BC2CPP_COMPILED_GEMS.find { |_name, g| g[:out_symbol] == symbol }&.first
    return [] unless gem

    # A constructor row stays in the table (CTOR_ROWS): nothing to remove for it.
    static_dispatch_lists.engine_rom.map { |key| key.split('#', 2) }
                         .select { |owner, name| bc2cpp_native_strip_gem(owner) == gem && !CoreNativeCandidates::CTOR_ROW_NAMES.include?(name) }.sort
  end

  # LEFT_OUT_ACCESSORS: [owner, name] of each listed attr_* accessor of this gem's owners (ONLY_OWNERS) with no
  # compiled entry. The registration proof lists one when nothing looks its name up (ACCESSOR_CANDIDATES), so it is
  # removed like a left-out compiled entry.
  def left_out_accessors(compiled, unregistered)
    return [] unless @only_owners

    entries = compiled.to_set { |m| "#{m[:owner]}##{m[:name]}" }
    @registry.flat_map do |name, defs|
      defs.filter_map do |d|
        key = "#{d.owner}##{name}"
        [d.owner, name] if d.kind == :ivar_accessor && !d.core && @only_owners.include?(d.owner) &&
                           unregistered.include?(key) && !entries.include?(key)
      end
    end.uniq.sort
  end

  # LEFT_OUT_NATIVES: [owner, name] of each listed native registration (NATIVE_CANDIDATES,
  # static_dispatch_registrations.rb) whose owner this gem removes natives of (bc2cpp_native_strip_gem, by
  # OUT_SYMBOL) and which is none of its compiled entries. As there, a name Ruby defines on the owner is skipped.
  def left_out_natives(compiled, unregistered)
    map = native_owner_map
    symbol = ENV['OUT_SYMBOL']
    return [] unless map && symbol

    gem = BC2CPP_COMPILED_GEMS.find { |_name, g| g[:out_symbol] == symbol }&.first
    entries = compiled.to_set { |m| "#{m[:owner]}##{m[:name]}" }
    map.registrations.filter_map do |owner, name, _fn|
      next unless owner.is_a?(String) && name && gem && bc2cpp_native_strip_gem(owner) == gem

      key = "#{owner}##{name}"
      next unless unregistered.include?(key) && !entries.include?(key)
      next if Array(@registry[name]).any? { |d| d.owner == owner }

      [owner, name]
    end.uniq.sort
  end

  # DIRECT_CONSTRUCT_ACCESSORS (dispatch_targets.rb): `<Owner>_compiled_class()` for each listed owner whose
  # #initialize this gem compiles, with C++ linkage, so the other gems' direct-construct sites link to it. The class
  # is captured when this gem registers its methods and dropped by bc2cpp_gem_final. The capture and reset functions
  # are always emitted, empty when the gem owns none.
  def emit_direct_construct_accessors(compiled)
    own = compiled.select { |m| m[:name] == 'initialize' }.map { |m| m[:owner] }.to_set
    owners = DIRECT_CONSTRUCT_ACCESSOR_TARGETS.select { |owner| own.include?(owner) }
    out = +"// DIRECT_CONSTRUCT_ACCESSORS -- see emit_direct_construct_accessors.\n"
    owners.each do |owner|
      out << "static RClass* bc2cpp_direct_construct_#{sanitize(owner)} = nullptr;\n"
      out << "RClass* #{direct_construct_class_fn(owner)}(void) { return bc2cpp_direct_construct_#{sanitize(owner)}; }\n"
    end
    out << "static void bc2cpp_capture_direct_construct_classes([[maybe_unused]] mrb_state* M) {\n"
    owners.each do |owner|
      out << "  bc2cpp_direct_construct_#{sanitize(owner)} = #{registration_class_expr(owner, out)};\n"
    end
    out << "}\n"
    out << "static void bc2cpp_reset_direct_construct_classes() {\n"
    owners.each { |owner| out << "  bc2cpp_direct_construct_#{sanitize(owner)} = nullptr;\n" }
    out << "}\n\n"
  end

  # MODULE_FUNCTION_COPY: `module_function :x` gives the module's singleton class a copy of #x, which `Mod.x`
  # reaches by name. The copy runs the same body with the module as self, so the compiled entry registers there too
  # when the body never observes self (module_function_copy_self_safe?). Otherwise the copy stays bytecode.
  def module_function_copies(compiled)
    by_label = compiled.group_by { |m| m[:label] }
    @registry.values.flatten.filter_map do |d|
      next unless d.kind == :module_function && d.copy_irep

      m = by_label[d.copy_irep]&.find { |c| c[:owner] == d.copy_owner }
      next unless m && module_function_copy_self_safe?(@ireps[d.copy_irep], d.copy_owner)

      m.merge(owner: d.owner, visibility: :public)
    end
  end

  # GEM_HOOKS: what every compiled gem's register.cxx runs. Init installs the compiled methods over the bytecode
  # the gem's mrblib loaded. Final drops the ids, constants and class pointers cached for this VM, so a later VM
  # at a reused address never sees them. Init clears the constant and class slots too (VM_CACHE_LIFETIME): their
  # hit path has no mrb_state compare, and the game's deferred gem init never runs gem_final.
  # CLASS_BODY_EMIT_GEM: `class_units` (compile_top_class_units) are the top-level class bodies the compiled gem runs
  # itself, after the owner-class slots are reset and before the registrations below.
  # CORE_CLASS_UNITS (mruby mrblib.rake, MRB_CORE_CLASS_UNITS): the function mrb_init_mrblib calls in place of the core
  # mrblib load. It runs each core unit in file order; extern "C" because mrblib.c declares it in C.
  def emit_core_class_units(class_units)
    calls = class_units.map { |unit| "  bc2cpp_top_unit_#{unit[:name]}(M);\n" }.join
    # ROM_CLASS_CELLS: these run in mrb_open, before any gem's init claims (emit_gem_hooks).
    claim = @owner_class_claim && !calls.empty? ? "  #{@owner_class_claim}(M);\n" : ''
    "extern \"C\" void bc2cpp_core_class_units(mrb_state* M) {\n#{claim}#{calls}}\n"
  end

  def emit_gem_hooks(class_units: [], top_level: false)
    unit_calls = class_units.map { |unit| "  bc2cpp_top_unit_#{unit[:name]}(M);\n" }.join
    hooks = <<~CPP
      [[maybe_unused]] static void bc2cpp_gem_init(mrb_state* M) {
        bc2cpp_reset_const_site_cache();
        bc2cpp_reset_owner_classes();
        bc2cpp_set_instance_tts(M);
        bc2cpp_register_owner_methods(M);
        bc2cpp_capture_direct_construct_classes(M);
        bc2cpp_frame_free_install(M);
      }
      [[maybe_unused]] static void bc2cpp_gem_final() {
        bc2cpp_reset_symbol_cache();
        bc2cpp_reset_const_site_cache();
        bc2cpp_reset_owner_classes();
        bc2cpp_reset_direct_construct_classes();
      }
    CPP
    # ROM_CLASS_CELLS: before any slot is read, the link's claim (program_class_slots.rb) stops a VM its ROM cells are
    # not the classes of.
    claim = @owner_class_claim ? "  #{@owner_class_claim}(M);\n" : ''
    hooks.sub("  bc2cpp_reset_owner_classes();\n  bc2cpp_set_instance_tts", "  bc2cpp_reset_owner_classes();\n#{claim}#{unit_calls}#{top_level ? "  bc2cpp_top_level_statements(M);\n" : ''}  bc2cpp_set_instance_tts")
  end


  # INSTANCE_TT_SUBCLASSES: a class copies its superclass's instance type when it is created, so a subclass made
  # before the switch (`Class.new(C)` in a class body: a gem's mrblib loads before its compiled gem's init runs this)
  # keeps MRB_TT_OBJECT, and mrb_data_init would put the embedded payload in a plain object the GC neither marks nor
  # frees. Such subclasses are switched too, found by the heap walk Class#subclasses (mruby-class-ext) uses, when a
  # switched class has any subclass (MRB_FL_CLASS_IS_INHERITED).
  INSTANCE_TT_SUBCLASS_WALK = <<~CPP
    struct Bc2cppInstanceTtRoots { struct RClass** classes; int count; };
    static int bc2cpp_instance_tt_subclass(mrb_state*, struct RBasic* obj, void* data) {
      if (obj->tt != MRB_TT_CLASS) return MRB_EACH_OBJ_OK;
      struct RClass* c = (struct RClass*)obj;
      if (MRB_INSTANCE_TT(c) != MRB_TT_OBJECT) return MRB_EACH_OBJ_OK;
      const Bc2cppInstanceTtRoots* roots = (const Bc2cppInstanceTtRoots*)data;
      for (struct RClass* s = c->super; s; s = s->super) {
        for (int i = 0; i < roots->count; ++i) {
          if (s == roots->classes[i]) { MRB_SET_INSTANCE_TT(c, MRB_TT_DATA); return MRB_EACH_OBJ_OK; }
        }
      }
      return MRB_EACH_OBJ_OK;
    }
  CPP

  # INSTANCE_TT_FLAT: the class paths are one flat table, each path's segments ended by a null, at file scope: a
  # [][6] table was mostly null padding, and every gem prints the same world's table, which CROSS_GEM_SHARE then keeps
  # once. BC2CPP_INSTANCE_TT_FLAT=0 prints the function-local [][6] table again.
  def emit_instance_tt_setup(compiled = [])
    out = +"// INSTANCE_TT_SETUP -- see bc2cpp.rb's own emit_instance_tt_setup comment.\n"
    out << INSTANCE_TT_SUBCLASS_WALK
    paths = embedding_classes.reject { |klass| klass.end_with?('.singleton') }.map do |klass|
      segments = klass.split('::')
      raise "INSTANCE_TT_SETUP: #{klass} nests deeper than 5 levels" if segments.size > 5

      segments
    end
    flat = ENV['BC2CPP_INSTANCE_TT_FLAT'] != '0'
    # SYM_TABLES (SymbolCache.sym_expr): the segments are symbols, 0-ended, when every one has a compile-time spelling.
    syms = flat && paths.flatten.map { |seg| SymbolCache.sym_expr(seg) }
    syms = nil unless syms&.all?
    if syms
      out << "static const #{SymbolCache.path_sym_type} bc2cpp_instance_tt_paths[] = {\n"
      paths.each { |segments| out << "  #{(segments.map { |seg| SymbolCache.sym_expr(seg) } + ['0']).join(', ')},\n" }
      out << "  0,\n};\n"
    elsif flat
      out << "static const char* const bc2cpp_instance_tt_paths[] = {\n"
      paths.each { |segments| out << "  #{(segments.map { |seg| "\"#{seg}\"" } + ['nullptr']).join(', ')},\n" }
      out << "  nullptr,\n};\n"
    end
    out << "static void bc2cpp_set_instance_tts(mrb_state* M) {\n"
    out << "  #{SymbolCache::PATH_SYM16_BOUND}\n" if syms && SymbolCache.path_sym_type == 'uint16_t'
    unless flat
      out << "  static const char* const paths[][6] = {\n"
      paths.each { |segments| out << "    { #{(segments.map { |seg| "\"#{seg}\"" } + ['nullptr']).join(', ')} },\n" }
      out << "    { nullptr },\n  };\n"
    end
    loop_head = if flat
                  <<~CPP
                    struct RClass* found_classes[#{[paths.size, 1].max}];
                    Bc2cppInstanceTtRoots roots = { found_classes, 0 };
                    bool switched = false, inherited = false;
                    for (#{syms ? "const #{SymbolCache.path_sym_type}*" : 'const char* const*'} path = bc2cpp_instance_tt_paths; *path; ++path) {
                      mrb_value scope = mrb_obj_value(M->object_class);
                      bool found = true;
                      for (; *path; ++path) {
                        if (!found) continue;
                        mrb_sym name = #{syms ? '*path' : 'mrb_intern_cstr(M, *path)'};
                        if (!mrb_const_defined_at(M, scope, name)) { found = false; continue; }
                        scope = mrb_const_get(M, scope, name);
                      }
                  CPP
                else
                  <<~CPP
                    struct RClass* found_classes[sizeof(paths) / sizeof(paths[0])];
                    Bc2cppInstanceTtRoots roots = { found_classes, 0 };
                    bool switched = false, inherited = false;
                    for (const auto& path : paths) {
                      if (!path[0]) break;
                      mrb_value scope = mrb_obj_value(M->object_class);
                      bool found = true;
                      for (int i = 0; path[i]; ++i) {
                        mrb_sym name = mrb_intern_cstr(M, path[i]);
                        if (!mrb_const_defined_at(M, scope, name)) { found = false; break; }
                        scope = mrb_const_get(M, scope, name);
                      }
                  CPP
                end
    out << loop_head
    out << <<~CPP
        if (!found || mrb_type(scope) != MRB_TT_CLASS) continue;
        struct RClass* c = mrb_class_ptr(scope);
        switched = switched || MRB_INSTANCE_TT(c) != MRB_TT_DATA;
        inherited = inherited || (c->flags & MRB_FL_CLASS_IS_INHERITED);
        MRB_SET_INSTANCE_TT(c, MRB_TT_DATA);
        found_classes[roots.count++] = c;
      }
      // INSTANCE_TT_SUBCLASSES (codegen_emit.rb): a later call with nothing new to switch has nothing new to find.
      if (switched && inherited) mrb_objspace_each_objects(M, bc2cpp_instance_tt_subclass, &roots);
    CPP
    # RESUMABLE_ENTRY: define the frame class and the driver where no fiber is running.
    out << "  bc2cpp_resumable_init(M);\n" if compiled.any? { |m| m[:resumable] }
    out << "}\n"
    out
  end

  # EMBED_FAMILY: a folded subclass names its family root's struct and data type (embed_storage_owner).
  def struct_name(owner)
    storage = embed_storage_owner(owner)
    cached_codegen_name(@struct_names ||= {}, storage) { sanitize("#{storage}_ivars") }
  end

  def type_var(owner)
    storage = embed_storage_owner(owner)
    cached_codegen_name(@type_var_names ||= {}, storage) { sanitize("#{storage}_ivars_type") }
  end

  # ATTR_STRUCT_DEVIRT: the compiled getter/setter for one [owner, ivar,
  # :reader | :writer] from @synthesize_accessor_for (see
  # drop_unsafe_embeddings: once registered, every access path is
  # struct-aware). Built with the same box/check/unbox code as GETIV/SETIV.
  # Returns a `compiled`-shaped Hash so it needs no special-casing downstream.
  def emit_ivar_accessor_pair(owner, ivar, which, shared: nil)
    type = embed_type(owner, ivar)
    return nil unless type

    sname = struct_name(owner)
    base = "#{sanitize(owner)}_#{sanitize(ivar)}"

    case which
    when :reader
      impl = "#{base}_impl"
      entry = base
      value = embedded_reader_value(owner, ivar, 'self')
      code = <<~CPP
        // #{owner}##{ivar} -- synthesized attr_reader override (@#{ivar} is
        // embedded; this replaces the plain native accessor -- see
        // drop_unsafe_embeddings' own ATTR_STRUCT_DEVIRT comment).
        mrb_value #{impl}(mrb_state* M, mrb_value self) {
          return #{value};
        }

        static mrb_value #{entry}(mrb_state* M, mrb_value self) {
          return #{impl}(M, self);
        }

      CPP
      { label: "synth:#{owner}##{ivar}", owner: owner, name: ivar, entry: entry, impl: impl,
        arity: 0, arg_c_types: [], aspec: 'MRB_ARGS_NONE()', code: code, visibility: :public }
    when :writer
      impl = "#{base}_eq_impl"
      # The reader's entry wrapper is already `#{base}`, so a writer that
      # reused it emitted the SAME function twice -- a hard C++ redefinition
      # for every embedded ivar with both attr_reader and attr_writer. The
      # `_eq` suffix is the convention the writer entries already use (base_eq/base_eq_impl).
      entry = "#{base}_eq"
      # SHARED_WRITER: one member of a shape group defines nothing; its name is a macro for the representative's.
      member = shared && shared[:rep] != [owner, ivar]
      field = if shared then shared_writer_field(owner, ivar, type)
              else "((#{sname}*)DATA_PTR(self))->#{ivar_field_name(ivar)}"
              end
      body = writer_impl_body(owner, ivar, type, field)
      # GUARDED_WRITER_SHARE: the checked writer, which `impl` names unless BC2CPP_TRUST_DECLARED (decl_or_alias).
      guarded_impl = "#{base}_eq_guarded_impl" if member && shared[:trusted]
      impl_code = if member
                    rep_owner, rep_ivar = shared[:rep]
                    alias_code = "// #{owner}##{ivar}= -- SHARED_WRITER: #{shared[:impl]} stores at the same offset.\n" \
                                 "static_assert(offsetof(#{sname}, #{ivar_field_name(ivar)}) == " \
                                 "offsetof(#{struct_name(rep_owner)}, #{ivar_field_name(rep_ivar)}), \"SHARED_WRITER layout\");\n\n"
                    guarded_code = guarded_impl ? "mrb_value #{guarded_impl}(mrb_state* M, mrb_value self, mrb_value arg) {\n" \
                                               "#{writer_impl_body(owner, ivar, type, "((#{sname}*)DATA_PTR(self))->#{ivar_field_name(ivar)}")}}\n\n" : ''
                    alias_code + guarded_code
                  else
                    <<~CPP
                      // #{owner}##{ivar}= -- synthesized attr_writer override (@#{ivar} is
                      // embedded; this replaces the plain native accessor -- see
                      // drop_unsafe_embeddings' own ATTR_STRUCT_DEVIRT comment). Same
                      // guarded check-then-store as SETIV's own embedded-ivar codegen
                      // (compile_insn's own SETIV case) -- the whole-program analysis
                      // proved every *compiled* write site is this type, but an
                      // external caller (this accessor's own whole reason to exist) is
                      // exactly the case that analysis can't see, so this checks rather
                      // than blindly trusting it. Returns the assigned value, never the
                      // struct field read back -- real attr_writer's own behavior
                      // (3rd/mruby/src/class.c: `mrb_iv_set(...); return val;`, see
                      // MethodDef's own kind: :ivar_accessor comment for the citation).
                      mrb_value #{impl}(mrb_state* M, mrb_value self, mrb_value arg) {
                      #{body}}

                    CPP
                  end
      code = <<~CPP
        #{impl_code.chomp}
        static mrb_value #{entry}(mrb_state* M, mrb_value self) {
          mrb_value arg;
          mrb_get_args(M, "o", &arg);
          return #{impl}(M, self, arg);
        }

      CPP

      { label: "synth:#{owner}##{ivar}=", owner: owner, name: "#{ivar}=", entry: entry, impl: impl,
        arity: 1, arg_c_types: ['mrb_value'], aspec: 'MRB_ARGS_REQ(1)', code: code, visibility: :public,
        shared_impl: member ? shared[:impl] : nil, guarded_impl: guarded_impl }
    end
  end

  # The writer's statements, storing `arg` through +field+ (an lvalue of the field's C type).
  def writer_impl_body(owner, ivar, type, field, declared_guard: true)
    ops = TYPE_OPS.fetch(type)
    outlined = type == :value && ENV['BC2CPP_EMBED_STORE_OUTLINED'] != '0'
    # NILABLE_EMBED_SUPPORT: a tagged field stores through its setter helper;
    # the check below still runs first, so a refused value leaves the field
    # unchanged and the assigned value (not the field) is returned.
    store =
      if NULLABLE_TYPES.include?(type)
        "  bc2cpp_fixnum_or_nil_set(&#{field}, arg);\n"
      elsif type == :value
        # EMBED_STORE_OUTLINED: SETIV's shared store (its keep of an immediate old value is a tag test), returning arg.
        if outlined
          "  return bc2cpp_embed_store_unfrozen(M, self, &#{field}, arg);\n"
        else
          keep = immediate_old_slot?(owner, ivar) ? '/* IMMEDIATE_OLD */' : "bc2cpp_keep_old(M, #{field});"
          "  #{keep}\n" \
            "  #{field} = arg;\n" \
            "  mrb_field_write_barrier_value(M, (struct RBasic*)mrb_obj_ptr(self), arg);\n"
        end
      else
        "  #{field} = #{ops[:unbox]}(arg);\n"
      end
    guard = if type == :value
              ''
            else
              "if (!#{ops[:check]}(arg)) mrb_raise(M, mrb_exc_get_id(M, mrb_intern_lit(M, \"TypeError\")), " \
                "\"@#{ivar}: expected #{ops[:err]}\");"
            end
    # DECLARED_IVAR_GUARD: the declared kind is checked before the store, as at a SETIV (declared_ivar_writers_guarded?).
    store = declared_ivar_store_guard(owner, ivar, 'arg') + store if declared_guard
    # WRITER_FROZEN_FREE: the SETIV store's frozen test (embedded_store_frozen_check), also for an outside caller.
    writer_frozen_check = if ENV['BC2CPP_WRITER_FROZEN_FREE'] == '0' then 'mrb_check_frozen(M, mrb_obj_ptr(self));'
                          else embedded_store_frozen_check('self') || '/* FROZEN_FREE */'
                          end
    "  #{writer_frozen_check}\n  #{guard}\n#{store}  #{guard}\n#{'  return arg;' + "\n" unless outlined}"
  end

  # SHARED_WRITER (BC2CPP_SHARED_WRITER=0 turns it off): synthesized writers whose bodies are the same text but for
  # the field, a field of the same C type behind the same leading field types (so at the same offset in every ABI,
  # static_assert'ed at each member), are one function: the first by name; the others' `_impl` names are macros for
  # it. No table holds an `_impl`, so no address tells them apart; each keeps its own entry wrapper and method row.
  # Returns { [owner, ivar] => { rep: [owner, ivar], impl: } } for the writers of groups of two or more.
  def shared_writer_groups(writers)
    return {} if ENV['BC2CPP_SHARED_WRITER'] == '0'

    trusted = ENV['BC2CPP_GUARDED_WRITER_SHARE'] != '0'
    groups = writers.group_by do |owner, ivar|
      type = embed_type(owner, ivar)
      layout = @ivar_layout[embed_storage_owner(owner)].to_a
      prefix = layout.take(layout.index { |name, _| name == ivar } + 1).map { |_, t| t }
      [prefix, writer_impl_body(owner, ivar, type, 'BC2CPP_SHARED_FIELD', declared_guard: !trusted)]
    end
    groups.values.each_with_object({}) do |members, out|
      next if members.size < 2

      guards = members.to_h { |key| [key, trusted ? declared_guard_shape(*key) : ''] }
      plain = members.select { |key| guards[key].empty? }
      subgroups = plain.empty? ? members.group_by { |key| guards[key] }.values : [members]
      subgroups.each do |group|
        next if group.size < 2

        rep = plain.first || group.first
        impl = "#{sanitize(rep[0])}_#{sanitize(rep[1])}_eq_impl"
        group.each { |key| out[key] = { rep: rep, impl: impl, trusted: !guards[key].empty? } }
      end
    end
  end

  # GUARDED_WRITER_SHARE (BC2CPP_GUARDED_WRITER_SHARE=0 turns it off): a writer whose body differs from another's only
  # by its DECLARED_IVAR_GUARD is that writer under BC2CPP_TRUST_DECLARED, where the guard is an assumption, not a
  # check: so it shares an unguarded representative, or one whose guard tests the same condition. The guard without its
  # labels, '' for none.
  def declared_guard_shape(owner, ivar)
    declared_ivar_store_guard(owner, ivar, 'arg').gsub(/"(?:[^"\\]|\\.)*"/, '""').sub(%r{/\*.*\*/}, '')
  end

  # SHARED_WRITER: the field read and written through its offset, an lvalue of the field's own type, never of the
  # struct (another member's instance is not one).
  def shared_writer_field(owner, ivar, type)
    "(*(#{C_TYPE.fetch(type)}*)((char*)DATA_PTR(self) + offsetof(#{struct_name(owner)}, #{ivar_field_name(ivar)})))"
  end

  # Every synthesized accessor, built after compile_all. A nil from
  # emit_ivar_accessor_pair should be impossible (the same pass fills both
  # tables) but is checked. `only_owners` mirrors compile_all's filter: no
  # accessor for a class this run does not emit.
  def emit_synthesized_accessors(only_owners: nil)
    pairs = @synthesize_accessor_for.to_a
    pairs = pairs.select { |owner, _, _| only_owners.include?(owner) } if only_owners
    pairs = pairs.sort
    writers = pairs.filter_map { |owner, ivar, which| [owner, ivar] if which == :writer && embed_type(owner, ivar) }
    shared = shared_writer_groups(writers)
    pairs.filter_map { |owner, ivar, which| emit_ivar_accessor_pair(owner, ivar, which, shared: shared[[owner, ivar]]) }
  end

  RDATA_IVAR_HASH_EMPTY = 0xFFFF

  # enum mrb_data_ivar_kind (the pinned fork commit (mruby-rdata-ivar-slots, docs/patch-fork-tracking.md)) per TYPE_OPS key.
  RDATA_IVAR_KIND = {
    value: 'MRB_DATA_IVAR_VALUE', fixnum: 'MRB_DATA_IVAR_INT', symbol: 'MRB_DATA_IVAR_SYMBOL',
    bool: 'MRB_DATA_IVAR_BOOL', fixnum_nil: 'MRB_DATA_IVAR_INT_OR_NIL'
  }.freeze

  # RDATA_IVAR_HASH: open-addressing index (FNV-1a 32 of the "@name", linear
  # probing, half full) over a descriptor, so rdata_ivar_find in
  # the pinned fork commit (mruby-rdata-ivar-slots, docs/patch-fork-tracking.md) stops scanning every slot per access.
  def rdata_ivar_hash(names)
    raise "too many RData ivar slots (#{names.size})" if names.size >= RDATA_IVAR_HASH_EMPTY

    size = 2
    size <<= 1 while size < names.size * 2
    table = Array.new(size, RDATA_IVAR_HASH_EMPTY)
    names.each_with_index do |name, index|
      hash = 2_166_136_261
      name.each_byte { |byte| hash = ((hash ^ byte) * 16_777_619) & 0xffff_ffff }
      pos = hash & (size - 1)
      pos = (pos + 1) & (size - 1) until table[pos] == RDATA_IVAR_HASH_EMPTY
      table[pos] = index
    end
    table
  end

  # IVAR_SYM: a slot table entry is MRB_DATA_IVAR_ENTRY, which an mruby whose descriptor holds the ivar's symbol
  # defines (MRB_IVSYM, a presym: no "@name" string in ROM); an mruby without it (MRB_DATA_IVAR_BY_NAME) takes the
  # fallback below, the "@name" string as before. A presym exists only for a build whose presym scan reads the
  # generated sources (rom_method_tables?); any other run (a fixture) names its entries in the type's ivar_names.
  IVAR_SYM_FALLBACK = <<~CPP
    #ifndef MRB_DATA_IVAR_ENTRY
    #define MRB_DATA_IVAR_ENTRY(name, offset, kind) { "@" #name, (offset), (kind) }
    #define BC2CPP_IVAR_UNSPELLED(name, offset, kind) { "@" #name, (offset), (kind) }
    #define BC2CPP_IVAR_NAMES(names)
    #else
    #define BC2CPP_IVAR_UNSPELLED(name, offset, kind) { 0, (offset), (kind) }
    #define BC2CPP_IVAR_NAMES(names) , names
    #endif
  CPP

  # UNSET_NIL: whether mrb_calloc's zeroed mrb_value is nil (word boxing's MRB_Qnil), so a fresh slot needs no store.
  NIL_ZEROED = <<~CPP
    #ifndef BC2CPP_NIL_ZEROED
    #ifdef MRB_WORD_BOXING
    static_assert(MRB_Qnil == 0, "UNSET_NIL: a zeroed mrb_value is nil");
    #define BC2CPP_NIL_ZEROED 1
    #else
    #define BC2CPP_NIL_ZEROED 0
    #endif
    #endif
  CPP

  SHARED_IVARS_FREE = <<~CPP
    // As a struct's own dfree, less the destructor call (SHARED_IVARS_FREE).
    inline void bc2cpp_trivial_ivars_free(mrb_state* mrb, void* p) {
      if (!p) return;
      mrb_free(mrb, p);
    }
  CPP

  # One slot + mrb_data_type marker per statically named ivar. The marker lets
  # mruby's normal ivar APIs and GC find slots; dynamic names remain in RData's
  # ordinary iv_tbl.
  def emit_structs
    out = String.new
    out << emit_nullable_structs
    out << IVAR_SYM_FALLBACK unless @ivar_layout.empty?
    out << NIL_ZEROED unless @ivar_layout.empty? || !unset_nil?
    # SHARED_IVARS_FREE (BC2CPP_SHARED_IVARS_FREE=0 turns it off): every C_TYPE is trivially destructible today
    # (static_assert'ed per struct); mruby only calls a dfree, never compares one.
    shared_free = ENV['BC2CPP_SHARED_IVARS_FREE'] != '0' && !@ivar_layout.empty?
    out << SHARED_IVARS_FREE if shared_free
    @ivar_layout.each do |owner, ivars|
      # As compile_all's only_owners filter: no struct for a class this run does not
      # emit (it would be dead code and an unused-static warning).
      next if @only_owners && !@only_owners.include?(owner)

      out << "struct #{struct_name(owner)} {\n"
      ivars.each { |name, type| out << "  #{C_TYPE.fetch(type)} #{ivar_field_name(name)};\n" }
      out << "};\n"
      # NON_POD_MEMBER_SUPPORT: placement-destroy before mrb_free. The struct is
      # allocated with mrb_calloc and released by mrb_free, which is a bare
      # `mrb_basic_alloc_func(p, 0)` -- a plain free() that runs NO member
      # destructor. Every C_TYPE entry today is POD (mrb_int / mrb_sym / mrb_bool
      # and the tagged Bc2cppFixnumOrNil), so nothing leaks and the explicit
      # destructor call below compiles to the same code; it is emitted anyway so
      # that adding a non-POD field type later cannot leak silently. `delete p`
      # would be wrong: the memory comes from mruby's arena/page allocator, not
      # operator new.
      #
      # NON_POD_MEMBER_SUPPORT (the null guard): mruby tests `d->type &&
      # d->type->dfree` but never `d->data` (3rd/mruby/src/gc.c), so this runs
      # with p == NULL for any object whose #initialize raised before its
      # mrb_data_init -- a bare mrb_free(NULL) was harmless, but
      # `static_cast<T*>(nullptr)->~T()` is UB as soon as the destructor is
      # non-trivial, which is the whole point of calling it here. Verified
      # against real libmruby_core.a: 1000 bare MRB_TT_DATA shells produced
      # 1000 dfree calls with p == NULL, every one of them at mrb_close (gc_sweep
      # skips them because the sweep's liveness test never sees them; free_heap
      # frees every non-MRB_TT_FREE slot unconditionally). Same `if (!p) return;`
      # the hand-written DataType<T>::free_obj already uses(mruby-rgss/src/lib.cxx).
      free_fn = "#{sanitize(owner)}_ivars_free"
      if shared_free
        # SHARED_IVARS_FREE: a trivially destructible struct needs no destructor call, so every one shares one dfree.
        free_fn = 'bc2cpp_trivial_ivars_free'
        out << "static_assert(std::is_trivially_destructible<#{struct_name(owner)}>::value, \"SHARED_IVARS_FREE\");\n"
      else
        out << "static void #{free_fn}(mrb_state* mrb, void* p) {\n"
        out << "  if (!p) return;\n"
        out << "  static_cast<#{struct_name(owner)}*>(p)->~#{struct_name(owner)}();\n"
        out << "  mrb_free(mrb, p);\n"
        out << "}\n"
      end
      out << "static const mrb_data_ivar #{sanitize(owner)}_bc2cpp_ivar_slot_table[] = {\n"
      # Typed fields are listed with their kind: the runtime boxes a raw C value on
      # read and type-checks a store, so instance_variable_get/set,
      # instance_variables, inspect, Marshal and dup see them. The GC
      # marks VALUE slots only.
      slots = ivars.keys
      slots.each do |name|
        field = "offsetof(#{struct_name(owner)}, #{ivar_field_name(name)}), #{RDATA_IVAR_KIND.fetch(ivars.fetch(name))}"
        # MRB_IVSYM pastes the name into an identifier.
        raise "IVAR_SYM: @#{name} of #{owner} is not a C identifier" unless name.to_s.match?(/\A[A-Za-z_][A-Za-z0-9_]*\z/)

        out << "  #{rom_method_tables? ? 'MRB_DATA_IVAR_ENTRY' : 'BC2CPP_IVAR_UNSPELLED'}(#{name}, #{field}),\n"
      end
      out << "  {}, // placeholder: a zero-length array is not standard C++\n" if slots.empty?
      out << "};\n"
      hash_fields = 'nullptr, 0'
      unless slots.empty?
        table = rdata_ivar_hash(slots.map { |name| "@#{name}" })
        out << "static const uint16_t #{sanitize(owner)}_ivar_hash[] = { #{table.join(', ')} };\n"
        hash_fields = "#{sanitize(owner)}_ivar_hash, #{table.size - 1}"
        unless rom_method_tables?
          out << "[[maybe_unused]] static const char* const #{sanitize(owner)}_ivar_names[] = { " \
                 "#{slots.map { |name| "\"@#{name}\"" }.join(', ')} };\n"
          hash_fields += " BC2CPP_IVAR_NAMES(#{sanitize(owner)}_ivar_names)"
        end
      end
      out << "static const mrb_data_type #{type_var(owner)} = " \
             "{ \"#{struct_name(owner)}\", #{free_fn}, " \
             "#{sanitize(owner)}_bc2cpp_ivar_slot_table, #{slots.size}, sizeof(#{struct_name(owner)}), " \
             "#{hash_fields} };\n\n"
    end
    out
  end

  # NILABLE_EMBED_SUPPORT: the tagged Integer-or-nil payload and its three
  # helpers, emitted ahead of every owner struct and only when a field uses
  # them. `present` is first and mrb_calloc zeroes the whole struct, so a fresh
  # instance reads nil before its first SETIV -- the same observable state as
  # an absent ivar. Both arms are immediates, so nothing here is a GC root and
  # no mrb_gc_mark/write barrier is involved.
  #
  # `mrb_fixnum_p`, not `mrb_integer_p`: a heap-backed Bignum is an MRB_TT_INTEGER
  # on a non-word-boxed target, and storing one in an mrb_int would truncate it
  # silently. The check refuses it and the caller's TypeError does the rest.
  def emit_nullable_structs
    return '' unless @ivar_layout.any? { |_, ivars| ivars.any? { |_, t| NULLABLE_TYPES.include?(t) } }

    <<~CPP
      // NILABLE_EMBED_SUPPORT: a tagged Integer-or-nil ivar field. Immediate-only
      // by construction, so it needs no GC rooting; see IvarLayout::FIXNUM_NIL.
      struct Bc2cppFixnumOrNil { mrb_bool present; mrb_int value; };
      // The runtime reads this slot as struct mrb_data_int_or_nil.
      static_assert(sizeof(Bc2cppFixnumOrNil) == sizeof(mrb_data_int_or_nil) &&
                    offsetof(Bc2cppFixnumOrNil, present) == offsetof(mrb_data_int_or_nil, present) &&
                    offsetof(Bc2cppFixnumOrNil, value) == offsetof(mrb_data_int_or_nil, value),
                    "Bc2cppFixnumOrNil must match struct mrb_data_int_or_nil");
      static inline mrb_bool bc2cpp_fixnum_or_nil_p(mrb_value v) {
        return mrb_nil_p(v) || mrb_fixnum_p(v);
      }
      static inline mrb_value bc2cpp_fixnum_or_nil_box(const Bc2cppFixnumOrNil& f) {
        return f.present ? mrb_fixnum_value(f.value) : mrb_nil_value();
      }
      // Store only after bc2cpp_fixnum_or_nil_p, so a rejected value leaves the
      // field exactly as it was (the caller's check raises before this runs).
      static inline void bc2cpp_fixnum_or_nil_set(Bc2cppFixnumOrNil* f, mrb_value v) {
        if (mrb_nil_p(v)) { f->present = FALSE; f->value = 0; }
        else { f->present = TRUE; f->value = mrb_fixnum(v); }
      }

    CPP
  end

  # ARY_ENTRY_INLINE: a same-TU copy of mrb_ary_entry (src/array.c):
  #
  #   struct RArray *a = mrb_ary_ptr(ary);
  #   mrb_int len = ARY_LEN(a);
  #   if (n < 0) n += len;
  #   if (n < 0 || len <= n) return mrb_nil_value();
  #   return ARY_PTR(a)[n];
  #
  # UNSIGNED_INDEX: the copy reads the embed flag once and tests 0 <= n < len as one unsigned compare. A negative n
  # then counts from the end in unsigned arithmetic, which lands at or past len exactly when n < -len, so the result
  # is mrb_ary_entry's for every n (docs/bc2cpp-unsigned-index.md).
  #
  # Every emitted "mrb_ary_ref(M, ...)" becomes "bc2cpp_ary_entry(M, ...)"; the
  # real macro is `#define mrb_ary_ref(mrb, ary, n) mrb_ary_entry(ary, n)`
  # (mruby/array.h), so behavior is identical. It exists because mrb_ary_entry
  # lives in libmruby.a and the build has no LTO, so the
  # call could never be inlined. An unboxed element representation is not an
  # option: the GC marks elements through a real RArray (src/gc.c).
  # Emitted only when some compiled code calls it (checked on the output).
  def emit_ary_entry_helper(compiled)
    # OUTLINED_INDEX_OPS' GETIDX/GETIDX0 helpers call it too.
    return '' unless compiled.any? { |m| m[:code].include?('bc2cpp_ary_entry(') } ||
                     emit_index_helpers(compiled).include?('bc2cpp_ary_entry(')

    text = <<~CPP
      BC2CPP_HOT_INLINE static inline mrb_value bc2cpp_ary_entry(mrb_state*, mrb_value ary, mrb_int n) {
        struct RArray* a = mrb_ary_ptr(ary);
        const mrb_value* p;
        mrb_uint len;
        if (ARY_EMBED_P(a)) {
          p = ARY_EMBED_PTR(a);
          len = (mrb_uint)ARY_EMBED_LEN(a);
        } else {
          p = a->as.heap.ptr;
          len = (mrb_uint)a->as.heap.len;
        }
        if (#{BranchHints.likely('(mrb_uint)n < len')}) return p[n];
        mrb_uint from_end = (mrb_uint)n + len;
        return from_end < len ? p[from_end] : mrb_nil_value();
      }

    CPP
    text + KeepFuse.wrapper('bc2cpp_ary_entry', 'mrb_value ary, mrb_int n', 'ary, n')
  end

  # ARY_WRITE_INLINE: same-TU fast paths in front of mrb_ary_push, mrb_ary_set and mrb_ary_splice (src/array.c), for
  # the ARRAY_PUSH, SETIDX and ARRAY_SLICE_WRITE arms; libmruby.a has no LTO, so those calls are never inlined. Each
  # takes only the case where the library body reduces to a store and a write barrier: ary_modify's frozen check
  # passes and there is no shared buffer to detach, and the store needs no growth, nil fill or element move. Every
  # other case, frozen, negative (UNSIGNED_INDEX) or out of range included, calls the library function, which raises or grows as before.
  ARY_WRITE_HELPERS = {
    'bc2cpp_ary_push' => <<~CPP,
      BC2CPP_HOT_INLINE static inline void bc2cpp_ary_push(mrb_state* M, mrb_value ary, mrb_value elem) {
        struct RArray* a = mrb_ary_ptr(ary);
        if (mrb_likely(!ARY_EMBED_P(a) && !ARY_SHARED_P(a) && !mrb_frozen_p(a) && a->as.heap.len < a->as.heap.aux.capa)) {
          a->as.heap.ptr[a->as.heap.len++] = elem;
          mrb_field_write_barrier_value(M, (struct RBasic*)a, elem);
          return;
        }
        mrb_ary_push(M, ary, elem);
      }
    CPP
    'bc2cpp_ary_set' => <<~CPP,
      BC2CPP_HOT_INLINE static inline void bc2cpp_ary_set(mrb_state* M, mrb_value ary, mrb_int n, mrb_value val) {
        struct RArray* a = mrb_ary_ptr(ary);
        if (mrb_likely((mrb_uint)n < (mrb_uint)ARY_LEN(a) && !ARY_SHARED_P(a) && !mrb_frozen_p(a))) {
          if (!bc2cpp_stores_itself(ARY_PTR(a)[n], val)) bc2cpp_keep_old(M, ARY_PTR(a)[n]);
          ARY_PTR(a)[n] = val;
          mrb_field_write_barrier_value(M, (struct RBasic*)a, val);
          return;
        }
        mrb_ary_set(M, ary, n, val);
      }
    CPP
    # Only an in-range replacement by an Array of the same length (not the receiver itself): mrb_ary_splice's
    # element-for-element value_move, then its write barrier.
    'bc2cpp_ary_splice' => <<~CPP
      static inline void bc2cpp_ary_splice(mrb_state* M, mrb_value ary, mrb_int head, mrb_int len, mrb_value rpl) {
        struct RArray* a = mrb_ary_ptr(ary);
        mrb_int alen = ARY_LEN(a);
        if (mrb_likely(head >= 0 && len >= 0 && head < alen && len <= alen - head && !ARY_SHARED_P(a) && !mrb_frozen_p(a) &&
            mrb_array_p(rpl) && RARRAY_LEN(rpl) == len && RARRAY_PTR(rpl) != ARY_PTR(a))) {
          mrb_value* dst = ARY_PTR(a) + head;
          const mrb_value* src = RARRAY_PTR(rpl);
          bc2cpp_keep_old_range(M, ary, head, len);
          for (mrb_int i = 0; i < len; i++) dst[i] = src[i];
          mrb_write_barrier(M, (struct RBasic*)a);
          return;
        }
        mrb_ary_splice(M, ary, head, len, rpl);
      }
    CPP
  }.freeze

  # Emitted only for the helpers some compiled code (or an index helper) calls.
  def emit_ary_write_helpers(compiled)
    index = emit_index_helpers(compiled)
    ARY_WRITE_HELPERS.filter_map do |name, text|
      "#{BranchHints.text(text)}\n" if compiled.any? { |m| m[:code].include?("#{name}(") } || index.include?("#{name}(")
    end.join
  end

  # NUMERIC_OPERAND_PROOF helpers: the core Integer/Float compare and
  # divide bodies for operands proven Integer or Float, so the sites need no
  # dynamic send. Emitted only when the output uses them.
  def emit_numeric_proof_helpers(compiled)
    out = +''
    if compiled.any? { |m| m[:code].include?('bc2cpp_num_cmp(') }
      # Integer#</<=/>/>= and Float#... are all num_lt & co. over cmpnum
      # (src/numeric.c); mrb_cmp is cmpnum for Integer/Float/bigint receivers.
      out << <<~CPP
        static inline mrb_int bc2cpp_num_cmp(mrb_state *M, mrb_value a, mrb_value b) {
          mrb_state *mrb = M;  // E_ARGUMENT_ERROR names the state `mrb`
          mrb_int c = mrb_cmp(M, a, b);
          if (c == -2) mrb_raisef(M, E_ARGUMENT_ERROR, "comparison of %t with %t failed", a, b);
          return c;
        }

      CPP
    end
    if compiled.any? { |m| m[:code].include?('bc2cpp_num_div(') }
      # flo_div / int_div (src/numeric.c) for Integer-or-Float operands.
      # mrb_bint_div/mrb_as_bint are internal.h-only (see bc2cpp.rb's extern "C" block).
      out << <<~CPP
        #ifdef MRB_USE_BIGINT
        extern "C" mrb_value mrb_bint_div(mrb_state*, mrb_value, mrb_value);
        extern "C" mrb_value mrb_as_bint(mrb_state*, mrb_value);
        #endif
        static inline mrb_value bc2cpp_num_div(mrb_state *M, mrb_value x, mrb_value y) {
        #ifndef MRB_NO_FLOAT
          if (mrb_float_p(x)) return mrb_float_value(M, mrb_div_float(mrb_float(x), mrb_as_float(M, y)));
          if (mrb_float_p(y)) return mrb_float_value(M, mrb_div_float(mrb_as_float(M, x), mrb_float(y)));
        #endif
        #ifdef MRB_USE_BIGINT
          if (mrb_bigint_p(x)) return mrb_bint_div(M, x, y);
          if (mrb_bigint_p(y)) return mrb_bint_div(M, mrb_as_bint(M, x), y);
        #endif
          return mrb_div_int_value(M, mrb_integer(x), mrb_integer(y));
        }

      CPP
    end
    out
  end

  # NATIVE_CORE_DIRECT mirrors of core natives whose bodies are
  # static, emitted only for the ones the output calls. NativeCoreDirect::ENTRIES
  # pins each to the audited core body.
  def emit_native_core_helpers(compiled)
    NativeCoreDirect::HELPERS.filter_map do |name, text|
      "#{text}\n" if compiled.any? { |m| m[:code].include?("#{name}(") }
    end.join
  end

  # bc2cpp_bool_p (TYPE_OPS :bool check), emitted only when the output uses it.
  # There is no single macro for both boolean tags, so it ORs
  # mrb_true_p/mrb_false_p (mruby/value.h).
  def emit_bool_check_helper(compiled)
    return '' unless compiled.any? { |m| m[:code].include?('bc2cpp_bool_p(') }

    <<~CPP
      static inline mrb_bool bc2cpp_bool_p(mrb_value v) { return mrb_true_p(v) || mrb_false_p(v); }

    CPP
  end

  # GETCONST's lexical lookup helpers (see compile_insn's GETCONST). Emitted once, only when used.
  def emit_const_lookup_helper
    return '' unless const_lookup_helper_used?

    <<~CPP
      // The order of mrb_vm_const_get (3rd/mruby/src/variable.c): the own table of each lexical scope, innermost
      // first and Object last, then the ancestors of the innermost scope (const_get with skip). A miss is answered
      // without raising until the end, where mrb_const_get runs const_missing on the innermost scope as the VM does.
      static inline bool bc2cpp_const_own(mrb_state* M, mrb_value scope, mrb_sym name, mrb_value* out) {
        if (!(mrb_class_p(scope) || mrb_module_p(scope) || mrb_sclass_p(scope)) || !mrb_iv_defined(M, scope, name)) {
          return false;
        }
        *out = mrb_iv_get(M, scope, name);
        return true;
      }
      static mrb_value bc2cpp_const_inherited(mrb_state* M, mrb_value scope, mrb_sym name) {
        if (mrb_class_p(scope) || mrb_module_p(scope) || mrb_sclass_p(scope)) {
          struct RClass* base = mrb_class_ptr(scope);
          struct RClass* c = base->super;
          for (bool retried = false;; retried = true, c = M->object_class) {
            for (; c; c = c->super) {
              if (MRB_FLAG_TEST(c, MRB_FL_CLASS_IS_PREPENDED)) continue;
              mrb_value v;
              if (bc2cpp_const_own(M, mrb_obj_value(c->tt == MRB_TT_ICLASS ? c->c : c), name, &v)) return v;
            }
            if (retried || base->tt != MRB_TT_MODULE) break;
          }
        }
        return mrb_const_get(M, scope, name);
      }

    CPP
  end

  # Declarations for the NATIVE_CONSTRUCT_TARGETS entry points actually used,
  # via include/rgss_construct.hxx (namespace `rgss`). Do not re-spell the
  # signatures here: the header is the single source of truth, and parameter
  # types must match exactly (`RClass*` klass, native arg_type parameters). The
  # three *-compiled mrbgem.rake files add repo include/ to cxx.include_paths.
  def emit_native_construct_decls
    return '' unless @native_construct_used.any?

    out = String.new
    out << "// mruby-rgss/src/lib.cxx's own devirtualized-construction entry\n"
    out << "// points (see that file's own DataType<T> comment) -- called\n"
    out << "// directly in place of Class#new's own allocate+initialize\n"
    out << "// dispatch when a `.new` call site's receiver is provably one of\n"
    out << "// these native DataType<T>-backed classes (compile_send's own\n"
    out << "// \"MONO :new -> direct native construct\" path). Declared in\n"
    out << "// include/rgss_construct.hxx, defined in namespace `rgss` at\n"
    out << "// file scope in lib.cxx -- plain C++ linkage both sides, no\n"
    out << "// `extern \"C\"` anywhere.\n"
    out << "#include \"rgss_construct.hxx\"\n"
    out << "\n"
    out
  end

  # Class-identity accessor name for a DIRECT_CONSTRUCT_TARGETS owner
  # ("Game::Transition" -> "Game__Transition_compiled_class"), derived with
  # `sanitize`; the owning gem's emit_direct_construct_accessors defines it.
  def direct_construct_class_fn(owner)
    "#{sanitize(owner)}_compiled_class"
  end

  # The class expression of a DIRECT_CONSTRUCT_TARGETS owner at a direct-construct site. A full build
  # reads the gem's hand-wired accessor when one exists (DIRECT_CONSTRUCT_ACCESSOR_TARGETS); the others
  # use the owner-class cache.
  def direct_construct_class_expr(owner)
    return owner_class_ptr_expr(owner) unless DIRECT_CONSTRUCT_ACCESSOR_TARGETS.include?(owner)

    @direct_construct_used << owner
    "#{direct_construct_class_fn(owner)}()"
  end

  # Declarations for direct compiled construction actually used:
  # 1. bc2cpp_direct_alloc: mirrors mrb_instance_alloc's checks and allocation.
  # 2. Accessors only for listed targets, defined by the owning gem's generated code (DIRECT_CONSTRUCT_ACCESSORS).
  #    Other local classes use the owner-class cache instead.
  def emit_direct_construct_decls
    return '' unless @direct_alloc_used || @direct_construct_used.any?

    out = String.new
    out << "// A generic replacement for Class#new's own `self.allocate` step,\n"
    out << "// correct for ANY class C regardless of its own MRB_INSTANCE_TT --\n"
    out << "// including one with an embedded MRB_TT_DATA ivar struct, since\n"
    out << "// MRB_INSTANCE_TT(c) reads the class's OWN stored instance type\n"
    out << "// (set once, at gem-init time, by MRB_SET_INSTANCE_TT), never\n"
    out << "// guesses it from the class's shape. This is exactly what\n"
    out << "// mrb_instance_alloc (3rd/mruby/src/class.c, Class#allocate's own\n"
    out << "// real implementation) does internally -- confirmed by reading that\n"
    out << "// function directly -- just reimplemented here since it is `static`\n"
    out << "// (no external linkage, so this generated file -- a different\n"
    out << "// translation unit -- cannot call it directly) using only the two\n"
    out << "// PUBLIC mruby APIs for allocating with MRB_INSTANCE_TT(c) and\n"
    out << "// mrb_obj_alloc (mruby.h), preserving mrb_instance_alloc's tag and\n"
    out << "// allocator checks. Called directly in\n"
    out << "// place of Class#new's own real allocate+initialize dispatch chain\n"
    out << "// when a `.new` call site's receiver is a compiled class with a\n"
    out << "// proven standard constructor chain (compile_send's direct\n"
    out << "// compiled-construction path).\n"
    out << "// -- #initialize's own already-compiled _impl function is called\n"
    out << "// right after, for its side effects only (its own return value is\n"
    out << "// discarded, never assigned to the result register: real Ruby\n"
    out << "// Class#new always returns the newly allocated object, never\n"
    out << "// whatever #initialize itself returns).\n"
    out << "static inline mrb_value bc2cpp_direct_alloc(mrb_state* M, RClass* c) {\n"
    out << "  enum mrb_vtype ttype = MRB_INSTANCE_TT(c);\n"
    out << "  if (c->tt == MRB_TT_SCLASS) mrb_raise(M, mrb_exc_get_id(M, mrb_intern_lit(M, \"TypeError\")), " \
           "\"can't create instance of singleton class\");\n"
    out << "  if (c == M->nil_class || c == M->false_class) {\n"
    out << "    mrb_assert(ttype == 0);\n"
    out << "  } else if (ttype == 0) {\n"
    out << "    ttype = MRB_TT_OBJECT;\n"
    out << "  }\n"
    type_error = 'mrb_exc_get_id(M, mrb_intern_lit(M, "TypeError"))'
    out << "  if (MRB_UNDEF_ALLOCATOR_P(c)) mrb_raisef(M, #{type_error}, \"allocator undefined for %v\", mrb_obj_value(c));\n"
    out << "  if (ttype <= MRB_TT_CPTR) mrb_raisef(M, #{type_error}, \"can't create instance of %v\", mrb_obj_value(c));\n"
    out << "  return mrb_obj_value(mrb_obj_alloc(M, ttype, c));\n"
    out << "}\n\n"
    out << "// Class-identity accessors for explicitly listed target classes\n"
    out << "// their owning gem's generated code defines (mirroring\n"
    out << "// NATIVE_CONSTRUCT_TARGETS' own class_fn precedent) -- a real,\n"
    out << "// durable RClass* captured once at that gem's own gem-init time, NOT\n"
    out << "// a second mrb_const_get/mrb_class_get_under lookup (see\n"
    out << "// compile_send's own comment on why: that would just observe\n"
    out << "// whatever the constant currently names, exactly what a\n"
    out << "// reassignment would already have changed, so it could never\n"
    out << "// actually detect one happened).\n"
    @direct_construct_used.sort.each do |owner|
      out << "RClass* #{direct_construct_class_fn(owner)}(void);\n"
    end
    out << "\n"
    out
  end

  # `only_owners` limits which classes are emitted, but the registry and
  # ivar_layout must come from the WHOLE closed world: analyzed alone,
  # mruby-lcf has one :rpg2003? definition, while the game has four.
  # `other_owners`: classes compiled in another TU of the same link; their
  # `_impl`s are declared via emit_decls_header and resolved at link time.
  # A ".singleton" pseudo-owner needs no special handling here: it is selected
  # exactly when an `owners:` list names it, and SDEF defs now carry an irep so
  # they are in @owner_of (see build_registry). compile_send's
  # `@only_owners.include?` guard works the same way.
  def compile_all(only_owners: nil, other_owners: nil, live_labels: nil)
    @only_owners = only_owners
    @other_owners = other_owners
    @live_labels = live_labels
    # SYM_DEVIRT: sym_call_target probes callees with compiles_clean?, whose
    # compile_method reads @only_owners/@other_owners, so both are set before any
    # compile_method runs. compile_method never assigns them.
    leaves = @owner_of.keys
    if only_owners
      leaves.select! { |l| only_owners.include?(@owner_of.fetch(l).owner) && emit_unit_allows?(l) }
      # A module_function copy has its own singleton lookup entry but shares its
      # source body's irep. Emit that body from the module's gem when the copy's
      # singleton owner is selected; the source module method itself stays bytecode.
      copied = @registry.values.flatten.filter_map do |d|
        d.copy_irep if d.kind == :module_function && d.copy_irep && only_owners.include?(d.owner)
      end
      leaves |= copied
    end
    leaves.select! { |label| live_labels.include?(label) } if live_labels
    # MULTI_RETURN: the callees a destructuring caller may name by their `X_mr` are this unit's.
    @unit_leaves = leaves
    @multi_return_unit_impls = nil
    leaves.map { |label| compile_timed(label) }
  end

  # BC2CPP_PROFILE_TIMINGS=1: the seconds compile_method spent on this method, probes it ran included, kept on its
  # result as compile_seconds for the generation report (bc2cpp.rb). Without timing the result is what compile_method
  # returned.
  def compile_timed(label)
    return compile_method(label) unless ENV['BC2CPP_PROFILE_TIMINGS'] == '1'

    started = Process.clock_gettime(Process::CLOCK_MONOTONIC)
    result = compile_method(label)
    result[:compile_seconds] = Process.clock_gettime(Process::CLOCK_MONOTONIC) - started if result.is_a?(Hash)
    result
  end

  # EMIT_UNIT: Array and StringIO have definitions in both mruby's own
  # Ruby and an engine gem (mruby-rgss's Array#include?, mruby-lcf's
  # StringIO#ungetbyte), and each compiled gem is one translation unit that must
  # emit a symbol exactly once. The unit is read from the source file and the
  # owner list: the core gem is the run whose owners are all core owners
  # (BC2CPP_CORE_OWNERS) and emits the core-source definitions; a run with any
  # other owner is an engine gem (or the aggregate of all gems) and emits the
  # rest. A run whose owners cover the core set and more emits both, which is
  # what a single-process analysis of every gem wants. Every run agrees on
  # which bodies compile (same registry), only on which TU emits them.
  def emit_unit_allows?(label)
    return true unless @only_owners

    covers_core = BC2CPP_CORE_OWNERS.all? { |owner| @only_owners.include?(owner) }
    core_only = @only_owners.all? { |owner| BC2CPP_CORE_OWNERS.include?(owner) }
    if CoreDefs.core_source?(@ireps.fetch(label).file)
      covers_core
    else
      !core_only
    end
  end

  # RESPOND_TO_PHANTOM (closed build): the closed proof lets `respond_to?(:name)` take a Symbol that names a method
  # the build leaves out of the tables (SYMBOL_USES, static_dispatch_symbol_uses.rb), so respond_to? must still answer
  # true for it. bc2cpp_left_out (LEFT_OUT) records each left-out entry's class in one table shared by every compiled
  # gem, and bc2cpp_left_out_walk each walked stream (LEFT_OUT_TABLE) with its owners; mrb_respond_to (renamed below,
  # for the generated code) and the Kernel#respond_to? it installs consult both when the method table says no. mruby's respond_to? ignores visibility and the closed world has no UNDEF, so "the
  # receiver is a kind of an owner of the entry" is the whole answer.
  def self.respond_to_phantom_runtime
    <<~'CPP'
        #define BC2CPP_RESPOND_TO_PHANTOM 1
        // Keyed by the symbol's number, which hashes by value under every boxing and every mruby pin.
        [[maybe_unused]] static mrb_value bc2cpp_phantom_table(mrb_state* M) {
          return mrb_iv_get(M, mrb_obj_value(M->kernel_module), mrb_intern_lit(M, "__bc2cpp_left_out__"));
        }
        // LEFT_OUT_TABLE: one [stream, owner per group...] Array per walked stream (bc2cpp_left_out_walk); the stream
        // stays in ROM and only its owners are on the heap.
        [[maybe_unused]] static mrb_value bc2cpp_phantom_streams(mrb_state* M) {
          return mrb_iv_get(M, mrb_obj_value(M->kernel_module), mrb_intern_lit(M, "__bc2cpp_left_out_rows__"));
        }
        [[maybe_unused]] static mrb_bool bc2cpp_phantom_stream_responds(mrb_state* M, mrb_value entry, mrb_value obj, mrb_sym id) {
          const uint16_t* p = static_cast<const uint16_t*>(mrb_cptr(RARRAY_PTR(entry)[0]));
          for (mrb_int g = 1; *p != 0xffff; g++) {
            p += 2 + p[1];
            unsigned count = *p++;
            bool named = false;
            for (unsigned i = 0; i < count && !named; i++) named = (mrb_sym)p[i] == id;
            p += count;
            if (!named || g >= RARRAY_LEN(entry)) continue;
            mrb_value owner = RARRAY_PTR(entry)[g];
            if (!mrb_nil_p(owner) && mrb_obj_is_kind_of(M, obj, mrb_class_ptr(owner))) return TRUE;
          }
          return FALSE;
        }
        [[maybe_unused]] static mrb_bool bc2cpp_phantom_responds(mrb_state* M, mrb_value obj, mrb_sym id) {
          mrb_value streams = bc2cpp_phantom_streams(M);
          if (mrb_array_p(streams)) {
            for (mrb_int i = 0; i < RARRAY_LEN(streams); i++) {
              if (bc2cpp_phantom_stream_responds(M, RARRAY_PTR(streams)[i], obj, id)) return TRUE;
            }
          }
          mrb_value table = bc2cpp_phantom_table(M);
          if (!mrb_hash_p(table)) return FALSE;
          mrb_value owners = mrb_hash_fetch(M, table, mrb_int_value(M, (mrb_int)id), mrb_nil_value());
          if (!mrb_array_p(owners)) return FALSE;
          for (mrb_int i = 0; i < RARRAY_LEN(owners); i++) {
            if (mrb_obj_is_kind_of(M, obj, mrb_class_ptr(RARRAY_PTR(owners)[i]))) return TRUE;
          }
          return FALSE;
        }
        [[maybe_unused]] static inline mrb_bool bc2cpp_mrb_respond_to(mrb_state* M, mrb_value obj, mrb_sym id) {
          return mrb_respond_to(M, obj, id) || bc2cpp_phantom_responds(M, obj, id);
        }
        // The first gem's install keeps mruby's own Kernel#respond_to? (kernel.c obj_respond_to) and answers with it,
        // then with the table; a later gem only adds to the table.
        static mrb_func_t bc2cpp_original_respond_to = nullptr;
        [[maybe_unused]] static mrb_value bc2cpp_kernel_respond_to(mrb_state* M, mrb_value self) {
          mrb_value answer = bc2cpp_original_respond_to(M, self);
          if (mrb_test(answer)) return answer;
          mrb_sym id;
          mrb_bool priv = FALSE;
          mrb_get_args(M, "n|b", &id, &priv);
          return mrb_bool_value(bc2cpp_phantom_responds(M, self, id));
        }
        // The hash table, made (and Kernel#respond_to? wrapped) by whichever gem records first.
        [[maybe_unused]] static mrb_value bc2cpp_phantom_install(mrb_state* M) {
          mrb_value kernel = mrb_obj_value(M->kernel_module);
          mrb_value table = bc2cpp_phantom_table(M);
          if (mrb_hash_p(table)) return table;
          struct RClass* k = M->kernel_module;
          mrb_method_t m = bc2cpp_find_method(M, &k, mrb_intern_lit(M, "respond_to?"));
          if (MRB_METHOD_UNDEF_P(m) || !MRB_METHOD_CFUNC_P(m)) {
            mrb_raise(M, mrb_exc_get_id(M, mrb_intern_lit(M, "RuntimeError")), "bc2cpp: RESPOND_TO_PHANTOM: Kernel#respond_to? is not mruby's native");
          }
          bc2cpp_original_respond_to = MRB_METHOD_CFUNC(m);
          table = mrb_hash_new(M);
          mrb_iv_set(M, kernel, mrb_intern_lit(M, "__bc2cpp_left_out__"), table);
        #ifdef BC2CPP_ROM_METHOD_TABLES
          static const mrb_mt_entry respond_to_rom[] = {
            MRB_MT_ENTRY(bc2cpp_kernel_respond_to, MRB_SYM_Q(respond_to), MRB_ARGS_ARG(1, 1))
          };
          bc2cpp_mt_install(M, M->kernel_module, respond_to_rom, 1, false);
        #else
          mrb_define_method(M, M->kernel_module, "respond_to?", bc2cpp_kernel_respond_to, MRB_ARGS_ARG(1, 1));
        #endif
          return table;
        }
        [[maybe_unused]] static void bc2cpp_phantom_add(mrb_state* M, struct RClass* owner, mrb_sym id) {
          mrb_value table = bc2cpp_phantom_install(M);
          mrb_value owners = mrb_hash_fetch(M, table, mrb_int_value(M, (mrb_int)id), mrb_nil_value());
          if (!mrb_array_p(owners)) {
            owners = mrb_ary_new(M);
            mrb_hash_set(M, table, mrb_int_value(M, (mrb_int)id), owners);
          }
          mrb_ary_push(M, owners, mrb_obj_value(owner));
        }
        // A walked stream's entry, rooted before its owners are pushed onto it.
        [[maybe_unused]] static mrb_value bc2cpp_phantom_add_stream(mrb_state* M, const uint16_t* rows) {
          bc2cpp_phantom_install(M);
          mrb_value kernel = mrb_obj_value(M->kernel_module);
          mrb_value streams = bc2cpp_phantom_streams(M);
          if (!mrb_array_p(streams)) {
            streams = mrb_ary_new(M);
            mrb_iv_set(M, kernel, mrb_intern_lit(M, "__bc2cpp_left_out_rows__"), streams);
          }
          mrb_value entry = mrb_ary_new(M);
          mrb_ary_push(M, streams, entry);
          mrb_ary_push(M, entry, mrb_cptr_value(M, const_cast<uint16_t*>(rows)));
          return entry;
        }
        #define mrb_respond_to bc2cpp_mrb_respond_to
    CPP
  end

  # SKIPPED_ENTRY_MACROS: one `#define BC2CPP_SKIPPED_<entry> 1` per entry SKIP_UNSUPPORTED dropped from this output.
  def emit_skipped_entry_macros(entries)
    return '' if entries.empty?

    "// SKIPPED_ENTRY_MACROS: entries refused by this run (left on the interpreter).\n" +
      entries.sort.map { |e| "#define BC2CPP_SKIPPED_#{e} 1\n" }.join + "\n"
  end

  # Forward declarations first: a direct call can target a method defined later
  # in the file.
  def emit_forward_decls(compiled)
    out = String.new
    compiled.each do |m|
      out << decl_or_alias(m)
      out << "#{m[:mr_decl]};\n" if m[:mr_decl]
      # The entry wrapper stays static: only this gem's registration calls it. An entry the build leaves out of the
      # tables (StaticDispatchLists#for_build) is reached only by direct `_impl` calls, so it can go unused.
      out << "[[maybe_unused]] static mrb_value #{m[:entry]}(mrb_state*, mrb_value);\n"
    end
    out << "\n"
    out
  end

  # The same declarations as a `#pragma once` header, for other gems' generated
  # code (OTHER_DECLS_HEADER in mrbgem.rake) so the linker resolves cross-gem
  # direct calls. `_impl`/entry are not `static` for this reason.
  def emit_decls_header(compiled)
    out = String.new
    out << "#pragma once\n"
    out << "#include <mruby.h>\n\n"
    compiled.each { |m| out << decl_or_alias(m) }
    compiled.each { |m| out << "mrb_value #{cross_unit_thunk_name(m[:entry])}(mrb_state*, mrb_value);\n" if cross_unit_thunk?(m) }
    out << "\n"
    out
  end

  # CROSS_UNIT_ROW: an owner call in one compiled gem may carry a direct row for a method another gem compiles. The
  # entry wrapper is static to its gem, so the gem exports it through a thunk, emitted right after the wrapper (the
  # same translation unit when the output is sharded); --gc-sections drops the thunks no row names.
  def cross_unit_thunk_name(entry)
    "bc2cpp_xrow_#{entry}"
  end

  # The gem exports `m`'s entry: a clean compiled entry of an engine owner (other_unit_direct_entry's prediction is a
  # subset of these, so a row it names always links).
  def cross_unit_thunk?(m)
    m[:entry] && m[:aspec] && !m[:unsupported] && !m[:code].include?('#error') &&
      !BC2CPP_CORE_OWNERS.include?(m[:owner]) && %i[public private].include?(m[:visibility])
  end

  def cross_unit_thunk(m)
    return '' unless cross_unit_thunk?(m)

    "mrb_value #{cross_unit_thunk_name(m[:entry])}(mrb_state* M, mrb_value self) { return #{m[:entry]}(M, self); }\n\n"
  end

  # The direct row (OwnerCallDirect.entries' shape) for `owner`'s `name` when another gem of this link compiles it, or
  # nil. Every unit forks from the same analysis, so whether that gem compiles the body (compiles_clean?) and the aspec
  # it registers are the same here; only one plain Ruby `def` on an engine owner, live and not resumable, is predicted.
  def other_unit_direct_entry(owner, name)
    cache = (@other_unit_entries ||= {})
    return cache[[owner, name]] if cache.key?([owner, name])

    cache[[owner, name]] = predict_other_unit_entry(owner, name)
  end

  def predict_other_unit_entry(owner, name)
    return nil unless @other_owners&.include?(owner) && !BC2CPP_CORE_OWNERS.include?(owner)
    return nil if @only_owners&.include?(owner)

    defs = (@registry[name] || []).select { |d| d.owner == owner }
    return nil unless defs.size == 1

    d = defs.first
    return nil unless d.irep && d.kind.nil? && d.installer.nil? && !d.core && %i[public private].include?(d.visibility)
    return nil if @live_labels && !@live_labels.include?(d.irep)
    return nil if CoreDefs.core_source?(@ireps.fetch(d.irep).file)
    return nil unless compiles_clean?(d.irep) && (aspec = @probe_aspec&.[](d.irep))

    { owner: owner, name: name, entry: cross_unit_thunk_name(cpp_name(owner, name)), aspec: aspec,
      visibility: d.visibility }
  end

  # SHARED_WRITER: a member's `_impl` is a macro for its representative's, so each call names that one function.
  def decl_or_alias(m)
    return "#{decl_line(m)};\n" unless m[:shared_impl]

    alias_line = "#define #{m[:impl]}(...) #{m[:shared_impl]}(__VA_ARGS__)\n"
    return alias_line unless m[:guarded_impl]

    # GUARDED_WRITER_SHARE: the alias holds only where the guard is an assumption; elsewhere the name is the checked one.
    "#{decl_line(m.merge(impl: m[:guarded_impl]))};\n#ifdef BC2CPP_TRUST_DECLARED\n#{alias_line}#else\n" \
      "#define #{m[:impl]}(...) #{m[:guarded_impl]}(__VA_ARGS__)\n#endif\n"
  end

  # `m[:arg_c_types]`: each mandatory position's C++ type (mrb_value, or
  # mrb_int for NATIVE_ARGS). `self` is never retyped. Absent (an
  # `#error` stub) means all mrb_value.
  def decl_line(m)
    arg_c_types = m[:arg_c_types] || Array.new(m[:arity], 'mrb_value')
    impl_params = (['mrb_state*', 'mrb_value'] + arg_c_types).join(', ')
    "mrb_value #{m[:impl]}(#{impl_params})"
  end
end
