# frozen_string_literal: true

# BC2CPP_ENTRY: the host-callable entry header, `<OUT_SYMBOL>_entry.h` (docs/bc2cpp-entry-points.md).
#
# A host (scripts/bc2cpp/trace_host.cxx, app/psp/main.cxx, app/wio/src/maix_game_main.cxx) drives the game through a
# few methods every frame (`RPG2k#main_loop`, `#current_scene_name`). Called with mrb_funcall they go through method
# lookup, a pushed call frame and the registered wrapper. For each declared entry point (ENTRY_POINTS, or
# BC2CPP_ENTRY_POINTS) this header defines `bc2cpp_entry_<Owner>_<name>(M, self, args...)` with mrb_funcall's
# contract, which calls the compiled `_impl` directly when the generator proved that is what the dispatch would run:
#   - the compiled entry is the plain forwarder `return <impl>(M, self, args...)`: no Fiber hand-off, no core block
#     guard, no resumable step function, no optional/rest/keyword/block parameters (compiles_clean? as well);
#   - public, with the declared argument count;
#   - in the closed world, nothing can put another body in front of it on the owner: the name is not installed,
#     aliased or undefined at run time, the owner has no prepended or unknown mixin, and the owner has exactly one
#     definition of the name;
# and, at run time, the receiver's class (its singleton class, when it has one) is exactly the owner. Any other
# receiver, and every entry the generator could not prove, takes mrb_funcall.
#
# The direct call keeps mrb_funcall's error contract (vm.c funcall_with_block_m): outside any protected region (no
# M->jmp) a raise is caught, M->exc holds the exception and the exception object is returned; inside one, it
# propagates. It does not push a call frame, so the entry method has no frame of its own in an exception's backtrace.
#
# BC2CPP_ENTRY_NEW: `Owner.new/argc` declares a constructor entry, `bc2cpp_entry_<Owner>_new(M, argc, argv)` with
# mrb_obj_new's contract (class.c): allocate an instance of the class, run `initialize`, return the object (the
# exception, if any, is left in M->exc). mrb_obj_new never dispatches `new` or `allocate`, so the proof is about
# `initialize` alone: the same conditions as above, except visibility (initialize is private, and mrb_obj_new calls it
# regardless). At run time the direct form needs the allocation mrb_instance_alloc would do to be plain (an ordinary
# class whose instances are T_OBJECT, allocator defined) and the declared argument count; anything else takes
# mrb_obj_new.
module EntryHeader
  # Owner#name/argc (or Owner.new/argc) of the methods hosts call. Override with BC2CPP_ENTRY_POINTS.
  ENTRY_POINTS = %w[RPG2k#main_loop/0 RPG2k#start/0 RPG2k#current_scene_name/0 RPG2k.new/1].freeze
  # Entries hosts call whose owner no bc2cpp build compiles (app/psp's RPGXP/RPGVX branches: mruby-rpgxp and
  # mruby-rpgvx are never compiled gems). include/bc2cpp_entry.hxx gives them by-name forms only; they turn direct
  # once a compiled gem defines the owner and they move to ENTRY_POINTS.
  HOST_ONLY_ENTRY_POINTS = %w[RPGXP.new/1 RPGXP#main_loop/0 RPGXP#current_scene_name/0
                              RPGVX.new/1 RPGVX#main_loop/0 RPGVX#current_scene_name/0].freeze

  Entry = Struct.new(:owner, :name, :argc, :ctor) do
    # The method the entry runs: `initialize` for a constructor entry.
    def method_name = ctor ? 'initialize' : name
  end

  def self.entry_points(spec = ENV.fetch('BC2CPP_ENTRY_POINTS', nil))
    parse(spec ? spec.split : ENTRY_POINTS)
  end

  def self.parse(items)
    items.map do |item|
      m = item.match(%r{\A([A-Z]\w*(?:::[A-Z]\w*)*)(?:#([^/\s]+)|\.(new))/(\d+)\z}) or
        raise ArgumentError, "BC2CPP_ENTRY_POINTS: bad entry #{item.inspect}"
      Entry.new(m[1], m[2] || m[3], m[4].to_i, !m[3].nil?)
    end
  end

  SUPPORT = <<~CPP
    #ifndef BC2CPP_ENTRY_SUPPORT
    #define BC2CPP_ENTRY_SUPPORT 1
    #include <mruby/class.h>
    #include <mruby/data.h>
    #include <mruby/error.h>
    #include <mruby/proc.h>
    #include <mruby/throw.h>
    #include <mruby/variable.h>
    #include <initializer_list>
    #ifndef MRB_USE_CXX_EXCEPTION
    #error "the entry header catches mruby's C++ exceptions: build mruby with MRB_USE_CXX_EXCEPTION"
    #endif
    // The class at `path` (A::B as its symbols, each a literal's mrb_intern_lit: a constant in a build without presym
    // names), or NULL when a segment is not a defined class or module. No raise.
    static inline struct RClass* bc2cpp_entry_class(mrb_state* M, std::initializer_list<mrb_sym> path) {
      struct RClass* c = M->object_class;
      for (mrb_sym sym : path) {
        if (!mrb_const_defined_at(M, mrb_obj_value(c), sym)) return NULL;
        mrb_value v = mrb_const_get(M, mrb_obj_value(c), sym);
        if (!mrb_class_p(v) && !mrb_module_p(v)) return NULL;
        c = mrb_class_ptr(v);
      }
      return c;
    }
    // The by-name call contract for a direct call (vm.c funcall_with_block_m): the arena is restored and the result
    // kept; with no protected region active a raise is caught, left in M->exc, and the exception object returned.
    // The one arena root of this header.
    static inline void bc2cpp_entry_root(mrb_state* M, mrb_value v) { mrb_gc_protect(M, v); }
    // vm.c cipop, for the frames a raise left.
    static inline void bc2cpp_entry_ci_pop(mrb_state* M) {
      struct mrb_context* c = M->c;
      mrb_callinfo* ci = c->ci;
      mrb_vm_ci_env_clear(M, ci);
      struct RProc* blk = ci->blk;
      if (blk && !MRB_PROC_STRICT_P(blk) && MRB_PROC_ENV(blk) == mrb_vm_ci_env(&ci[-1])) blk->flags |= MRB_PROC_ORPHAN;
      c->ci--;
    }
    // GC off while a raise's stale frames are popped: a frame-local block's proc named by one is dead (see Bc2cppGcPause).
    struct Bc2cppEntryGcPause {
      mrb_state* M;
      mrb_bool was;
      explicit Bc2cppEntryGcPause(mrb_state* m) : M(m), was(m->gc.disabled) { m->gc.disabled = TRUE; }
      ~Bc2cppEntryGcPause() { M->gc.disabled = was; }
    };
    // ENTRY_ARENA_TRIM: the arena only grows (gc_arena_keep), so what one call grew it to would stay allocated. A
    // call leaves it as its caller had it: back to half again that (or the floor) once it is over twice that, the
    // result already rooted in the part kept. A failed shrink keeps it.
    static inline void bc2cpp_entry_arena_trim(mrb_state* M) {
    #ifndef MRB_GC_FIXED_ARENA
      int keep = M->gc.arena_idx + M->gc.arena_idx / 2;
      if (keep < MRB_GC_ARENA_SIZE) keep = MRB_GC_ARENA_SIZE;
      if (M->gc.arena_capa <= keep * 2) return;
      void* p = mrb_realloc_simple(M, M->gc.arena, sizeof(struct RBasic*) * keep);
      if (!p) return;
      M->gc.arena = (struct RBasic**)p;
      M->gc.arena_capa = keep;
    #else
      (void)M;
    #endif
    }
    template <class F>
    static inline mrb_value bc2cpp_entry_call(mrb_state* M, mrb_value self, F&& body) {
      if (M->jmp) {
        int ai = mrb_gc_arena_save(M);
        bc2cpp_entry_root(M, self);
        mrb_value v = body();
        mrb_gc_arena_restore(M, ai);
        bc2cpp_entry_root(M, v);
        bc2cpp_entry_arena_trim(M);
        return v;
      }
      M->exc = NULL;
      // Saved before self is rooted, so the restore drops that root: a host calling every frame keeps the arena flat.
      int ai = mrb_gc_arena_save(M);
      bc2cpp_entry_root(M, self);
      // The VM protect call as a typed catch (bc2cpp_protect): the raise is a thrown mrb_jmpbuf*.
      struct mrb_jmpbuf c_jmp;
      mrb_value v;
      struct mrb_context* c = M->c;
      ptrdiff_t ci_index = c->ci - c->cibase;
      bool error = false;
      try {
        M->jmp = &c_jmp;
        v = body();
        M->jmp = NULL;
      } catch (mrb_jmpbuf* e) {
        if (e != &c_jmp) throw;
        Bc2cppEntryGcPause pause(M);
        M->jmp = NULL;
        v = mrb_obj_value(M->exc);
        error = true;
        bc2cpp_entry_root(M, v);
        if (M->c == c) {
          while (c->ci - c->cibase > ci_index) bc2cpp_entry_ci_pop(M);
        } else {
          c = M->c;
          while (c->ci > c->cibase && c->ci->cci == 2) bc2cpp_entry_ci_pop(M);
        }
        if (M->errinfo && (c->ci - c->cibase) < M->errinfo_ci_depth) M->errinfo = NULL;
      }
      mrb_gc_arena_restore(M, ai);
      bc2cpp_entry_root(M, v);
      bc2cpp_entry_arena_trim(M);
      // A by-name call leaves the exception in M->exc.
      if (error) M->exc = mrb_obj_ptr(v);
      return v;
    }
    #endif
  CPP
end

class CodeGen
  # The text of `<symbol>_entry.h` for the entry points this unit compiles.
  def emit_entry_header(compiled, symbol)
    entries = EntryHeader.entry_points.select { |e| compiled.any? { |m| m[:owner] == e.owner } }
    out = String.new
    out << "// #{symbol}_entry.h -- generated by tools/bc2cpp (codegen_entry_header.rb); see docs/bc2cpp-entry-points.md.\n"
    out << "// bc2cpp_entry_<Owner>_<name>(M, self, args...) calls the method as a by-name send would: the compiled _impl\n"
    out << "// directly where BC2CPP_ENTRY_<Owner>_<name> is 1, by name where it is 0.\n"
    out << "#pragma once\n#include <mruby.h>\n"
    out << EntryHeader::SUPPORT
    entries.each do |e|
      m = compiled.find { |c| c[:owner] == e.owner && c[:name] == e.method_name && !c[:unsupported] }
      why = m ? entry_direct_refusal(m, e) : 'not compiled'
      out << "\n" << (e.ctor ? entry_header_constructor(e, m, why) : entry_header_function(e, m, why))
    end
    out
  end

  private

  # nil when calling `m`'s _impl is what dispatching `e` on an exact `e.owner` receiver runs, else why not.
  def entry_direct_refusal(m, e)
    return 'no closed world' unless @closed_world
    return 'not public' unless e.ctor || m[:visibility] == :public
    return "argc #{m[:arity]}, declared #{e.argc}" unless m[:arity] == e.argc
    return 'not compiled clean' unless m[:label] && compiles_clean?(m[:label])
    return 'impl takes typed or extra parameters' unless decl_line(m) == entry_plain_decl(m[:impl], e.argc)
    return 'entry is not a plain forwarder (guard, hand-off or argument decoding)' unless entry_plain_forwarder?(m, e.argc)
    return 'name installed, aliased or undefined at run time' if devirt_blocked_name?(e.method_name) ||
                                                                 symbol_installed_names.nil? ||
                                                                 symbol_installed_names.include?(e.method_name)
    return 'owner has a prepended or unknown mixin' if !Array(@prepended_modules[e.owner]).empty? ||
                                                       @unknown_mixins.include?(e.owner)
    return 'owner has more than one definition' unless @registry.fetch(e.method_name, []).count { |d| d.owner == e.owner } == 1

    nil
  end

  def entry_plain_decl(impl, argc)
    "mrb_value #{impl}(#{(['mrb_state*', 'mrb_value'] + Array.new(argc, 'mrb_value')).join(', ')})"
  end

  # The registered entry hands its receiver and arguments to `_impl` unchanged.
  def entry_plain_forwarder?(m, argc)
    entry = Regexp.escape(m[:entry])
    impl = Regexp.escape(m[:impl])
    body = if argc.zero?
             "  return bc2cpp_cfunc_result\\(\\{M, M->gc\\.arena_idx, #{impl}\\(M, self\\)\\}\\);\\n"
           else
             "(?:(?:  mrb_value \\w+;\\n){#{argc}}  mrb_get_args\\(M, \"o{#{argc}}\"(?:, &\\w+){#{argc}}\\);\\n|" \
               "  const mrb_value\\* bc2cpp_argv = bc2cpp_args_o\\(M, #{argc}\\);\\n" \
               "(?:  mrb_value \\w+ = bc2cpp_argv\\[\\d+\\];\\n){#{argc}})" \
               "  return bc2cpp_cfunc_result\\(\\{M, M->gc\\.arena_idx, #{impl}\\(M, self(?:, \\w+){#{argc}}\\)\\}\\);\\n"
           end
    m[:code].match?(/^static mrb_value #{entry}\(mrb_state\* M, mrb_value self\) \{\n#{body}\}/)
  end

  # BC2CPP_ENTRY_NEW: mrb_obj_new(M, <owner>, argc, argv), with the compiled initialize called directly where proved.
  def entry_header_constructor(e, m, why)
    fn = "bc2cpp_entry_#{cpp_name(e.owner, 'new')}"
    params = 'mrb_state* M, mrb_int argc, const mrb_value* argv'
    by_name = "mrb_obj_new(M, mrb_class_get(M, \"#{e.owner}\"), argc, argv)"
    if why
      return "// #{e.owner}.new: mrb_obj_new (#{why}).\n" \
             "#define BC2CPP_ENTRY_#{cpp_name(e.owner, 'new')} 0\n" \
             "static inline mrb_value #{fn}(#{params}) { return #{by_name}; }\n"
    end

    args = Array.new(e.argc) { |i| "argv[#{i}]" }
    # An owner whose ivars are embedded (mrb_data_init in its compiled #initialize) needs a CDATA instance; a
    # class whose instance type is not set yet would otherwise get a plain object (the guard below only sends
    # a set MRB_TT_DATA class to mrb_obj_new).
    embedded = embedding_classes.include?(e.owner)
    # The class's instance type must be MRB_TT_DATA before a data object is allocated for it (gc.c's allocation check); the
    # INSTANCE_TT_SETUP at gem init does not reach every embedding class, so the first construction sets it.
    set_tt = embedded ? "  if (MRB_INSTANCE_TT(klass) != MRB_TT_DATA) MRB_SET_INSTANCE_TT(klass, MRB_TT_DATA);\n" : ''
    alloc_expr = if embedded
                   'mrb_obj_value(mrb_data_object_alloc(M, klass, NULL, NULL))'
                 else
                   'mrb_obj_value(mrb_obj_alloc(M, MRB_TT_OBJECT, klass))'
                 end
    "// #{e.owner}.new: allocate as mrb_instance_alloc does and call #{m[:impl]} directly, else mrb_obj_new.\n" \
      "#define BC2CPP_ENTRY_#{cpp_name(e.owner, 'new')} 1\n" \
      "#{entry_plain_decl(m[:impl], e.argc)};\n" \
      "static inline mrb_value #{fn}(#{params}) {\n" \
      "  struct RClass* klass = bc2cpp_entry_class(M, #{entry_path(e.owner)});\n" \
      "  if (!klass || klass->tt != MRB_TT_CLASS || argc != #{e.argc} || MRB_UNDEF_ALLOCATOR_P(klass) ||\n" \
      "      (MRB_INSTANCE_TT(klass) != 0 && MRB_INSTANCE_TT(klass) != MRB_TT_OBJECT))\n" \
      "    return #{by_name};\n" \
      "#{set_tt}" \
      "  mrb_value self = #{alloc_expr};\n" \
      "  bc2cpp_entry_call(M, self, [&] { return #{m[:impl]}(#{(['M', 'self'] + args).join(', ')}); });\n" \
      "  return self;\n" \
      "}\n"
  end

  # The owner's path for bc2cpp_entry_class: `{mrb_intern_lit(M, "A"), ...}`.
  def entry_path(owner)
    "{#{owner.split('::').map { |seg| "mrb_intern_lit(M, \"#{seg}\")" }.join(', ')}}"
  end

  def entry_header_function(e, m, why)
    fn = "bc2cpp_entry_#{cpp_name(e.owner, e.name)}"
    params = (['mrb_state* M', 'mrb_value self'] + Array.new(e.argc) { |i| "mrb_value a#{i}" }).join(', ')
    args = Array.new(e.argc) { |i| "a#{i}" }
    funcall = "mrb_funcall(M, self, \"#{e.name}\", #{e.argc}#{args.map { |a| ", #{a}" }.join})"
    if why
      return "// #{e.owner}##{e.name}: by name (#{why}).\n" \
             "#define BC2CPP_ENTRY_#{cpp_name(e.owner, e.name)} 0\n" \
             "static inline mrb_value #{fn}(#{params}) { return #{funcall}; }\n"
    end

    "// #{e.owner}##{e.name}: direct call of #{m[:impl]} for an exact #{e.owner} receiver, else by name.\n" \
      "#define BC2CPP_ENTRY_#{cpp_name(e.owner, e.name)} 1\n" \
      "#{entry_plain_decl(m[:impl], e.argc)};\n" \
      "static inline mrb_value #{fn}(#{params}) {\n" \
      "  struct RClass* owner = bc2cpp_entry_class(M, #{entry_path(e.owner)});\n" \
      "  if (!owner || mrb_immediate_p(self) || mrb_class(M, self) != owner) return #{funcall};\n" \
      "  return bc2cpp_entry_call(M, self, [&] { return #{m[:impl]}(#{(['M', 'self'] + args).join(', ')}); });\n" \
      "}\n"
  end
end
