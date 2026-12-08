# frozen_string_literal: true

# ENTRY_GLUE: the registered wrapper of a compiled method (`static mrb_value X(mrb_state* M, mrb_value self)`) costs
# less around its call of `X_impl`.
#
# - CFUNC_RESULT_SCALAR: `bc2cpp_cfunc_result({M, ai, X_impl(...)})` keeps its text (the brace list fixes the order:
#   the entry index is read before the body runs) but takes the struct by reference and hands its fields to one
#   out-of-line overload in registers; by value GCC built the struct on the stack at every wrapper.
# - ARGS_O: a wrapper whose arguments are all mandatory `o` (no optional, rest, keyword or block) reads them with
#   bc2cpp_args_o(M, n), which is that very mrb_get_args call made once for the link; the wrapper copies them out
#   before running anything else, so the shared buffer is never read twice.
#
# Both are the same calls with the same arguments, so they change no behaviour. BC2CPP_ENTRY_GLUE=0 emits the
# old forms.
module EntryGlue
  module_function

  # The widest all-`o` list ARGS_O takes; a wider one keeps its own mrb_get_args.
  ARGS_O_MAX = 6

  def on?
    ENV['BC2CPP_ENTRY_GLUE'] != '0'
  end

  CFUNC_RESULT_BODY = <<~'CPP'
    #ifndef MRB_GC_FIXED_ARENA
      if (mrb_unlikely(M->gc.arena_capa > MRB_GC_ARENA_SIZE)) {
        mrb_sym root = mrb_intern_lit(M, "$__bc2cpp_result");
        if (!mrb_immediate_p(v)) mrb_gv_set(M, root, v);
        mrb_gc* gc = &M->gc;
        gc->arena_idx = ai;
        while (gc->arena_capa > MRB_GC_ARENA_SIZE && ai < gc->arena_capa / 4) {
          int capa = gc->arena_capa / 4;
          if (capa < MRB_GC_ARENA_SIZE) capa = MRB_GC_ARENA_SIZE;
          gc->arena = (struct RBasic**)mrb_realloc(M, gc->arena, sizeof(struct RBasic*) * capa);
          gc->arena_capa = capa;
        }
        if (!mrb_immediate_p(v)) mrb_gv_set(M, root, mrb_nil_value());
      }
    #endif
      return v;
    }
  CPP

  # The definition of bc2cpp_cfunc_result (see CFUNC_RESULT_ROOT in front of it).
  def cfunc_result_runtime
    unless on?
      return "struct Bc2cppCfuncExit { mrb_state* M; int ai; mrb_value v; };\n" \
             "[[maybe_unused]] static inline mrb_value bc2cpp_cfunc_result(Bc2cppCfuncExit e) {\n" \
             "  mrb_state* M = e.M;\n  int ai = e.ai;\n  mrb_value v = e.v;\n" + CFUNC_RESULT_BODY
    end

    # The overload keeps the name, so a placement list that names bc2cpp_cfunc_result still finds it.
    "struct Bc2cppCfuncExit { mrb_state* M; int ai; mrb_value v; };\n" \
    "[[gnu::noinline]] inline mrb_value bc2cpp_cfunc_result(mrb_value v, mrb_state* M, int ai) {\n" +
      CFUNC_RESULT_BODY +
      "[[gnu::always_inline, maybe_unused]] static inline mrb_value bc2cpp_cfunc_result(const Bc2cppCfuncExit& e) {\n" \
      "  return bc2cpp_cfunc_result(e.v, e.M, e.ai);\n}\n"
  end

  # ARGS_O's helper, printed with the runtime: the format's tail of ARGS_O_MAX `o`s names exactly n of the pointers,
  # and mrb_get_args reads no pointer its format does not name.
  def args_runtime
    return '' unless on?

    ptrs = (0...ARGS_O_MAX).map { |i| "&v[#{i}]" }.join(', ')
    "// ARGS_O (entry_glue.rb): a wrapper's all-`o` mrb_get_args, one copy for the link.\n" \
    "[[gnu::noinline, maybe_unused]] inline const mrb_value* bc2cpp_args_o(mrb_state* M, int n) {\n" \
    "  static mrb_value v[#{ARGS_O_MAX}];\n" \
    "  mrb_get_args(M, \"#{'o' * ARGS_O_MAX}\" + (#{ARGS_O_MAX} - n), #{ptrs});\n" \
    "  return v;\n}\n"
  end

  # The wrapper lines that read +names+ (all mandatory `o`), or nil when ARGS_O does not take them.
  def args_o_lines(names)
    return nil unless on? && names.size.between?(1, ARGS_O_MAX)

    lines = "  const mrb_value* bc2cpp_argv = bc2cpp_args_o(M, #{names.size});\n"
    names.each_with_index { |a, i| lines << "  mrb_value #{a} = bc2cpp_argv[#{i}];\n" }
    lines
  end
end
