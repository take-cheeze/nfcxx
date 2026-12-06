# frozen_string_literal: true

# EQQ_DIRECT: `===` and `is_a?`/`kind_of?` reach their mruby bodies by direct C
# calls instead of a by-name send wherever the receiver or the closed world decides them.
class CodeGen
  # Every `===` the build can reach: Module (class.c mrb_mod_eqq), Range (range.c
  # range_include), Kernel (kernel.c mrb_eqq_m) and, outside the world, Set and the Ruby
  # Proc#=== / Regexp#=== (class-specific tags bc2cpp_eqq leaves to dispatch). The
  # closed-world gate proves no Ruby or dynamically installed `===` exists in the program, so a
  # receiver of a known tag answers with exactly that tag's body.
  def eqq_direct_safe?
    return @eqq_direct_safe if defined?(@eqq_direct_safe)

    world = block_core_world
    @eqq_direct_safe = !world.nil? && native_only_mono?('===') && world.ownerless_native_dispatch_safe?('===') &&
                       name_unrebound?('===')
  end

  # The static kind of the receiver register `reg` of the `===` at `idx`, agreed by every definition reaching it,
  # or nil:
  #   [:class]        a constant bound only to one class/module (StableClassConstants)
  #   [:fixnum, v]    a proven Integer constant or literal
  #   [:string] [:nil] [:true] [:false]   literals of those exact classes
  def eqq_receiver_kind(irep, idx, reg)
    literal = exact_literal(irep, idx, reg)
    return EQQ_LITERAL_KINDS[literal.klass] || (literal.value && eqq_fixnum_kind(literal.value)) if literal

    # Both constant tables key bare names (a SETMCNST under its last segment).
    name = irep.agreed_constant_name(idx, reg)
    name && eqq_constant_kind(name.split('::').last)
  end

  EQQ_LITERAL_KINDS = { String: [:string], NilClass: [:nil], TrueClass: [:true], FalseClass: [:false] }.freeze

  # EQQ_LITERAL_NATIVE: Kernel#=== of a literal receiver is mrb_equal, which sends `==` to the literal. While `==` has
  # only its native bodies (eqq_literal_devirt_safe?) that is int_equal, str_equal or Kernel#==, all C, so the call runs
  # no Ruby code and stores into no slot. The name says so to ElementReadRoots (PURE_CALLS) and KeepSummary.
  EQQ_PRELUDE = <<~'CPP'
    [[maybe_unused]] static inline mrb_bool bc2cpp_equal_literal(mrb_state* M, mrb_value lit, mrb_value v) {
      return mrb_equal(M, lit, v);
    }
  CPP

  def eqq_equal_call(recv, arg)
    fn = eqq_literal_devirt_safe? ? 'bc2cpp_equal_literal' : 'mrb_equal'
    "#{fn}(M, #{recv}, #{arg})"
  end

  # `r<d> = <Class|Integer|String|...> === arg` for a receiver whose class the bytecode proves,
  # or nil to keep bc2cpp_eqq. The register `recv` holds that very value (the dominating
  # write), so the body is the tag's own `===`.
  def compile_eqq_direct(irep, idx, reg, d, recv, arg, guard: nil)
    return nil unless eqq_direct_safe? && irep && idx

    kind = eqq_receiver_kind(irep, idx, reg)
    return nil unless kind

    case kind.first
    when :class
      # The tag test stays (a rebound constant is not a class); its else arm is GUARD_VIOLATION
      # CLASS_EQQ when that proof holds for the site, else the by-name send.
      else_arm = if guard && constant_receiver_proven?(*guard, '===')
                   guard_violation_line(d, recv, '===', [arg], 'CLASS_EQQ')
                 else
                   dynamic_dispatch_line(d, recv, '===', [arg])
                 end
      "  // EQQ_DIRECT class/module constant: Module#=== is mrb_obj_is_kind_of (class.c mrb_mod_eqq)\n" \
        "  if (mrb_class_p(#{recv}) || mrb_module_p(#{recv}) || mrb_sclass_p(#{recv})) {\n" \
        "    r#{d} = mrb_bool_value(mrb_obj_is_kind_of(M, #{arg}, mrb_class_ptr(#{recv})));\n" \
        "  } else {\n    #{else_arm}  }\n"
    when :fixnum
      # Integer-vs-Integer is decided here while no Ruby Integer#== exists (EQQ_INTEGER_FAST);
      # every other argument takes Kernel#===, which is mrb_equal.
      fast = if eqq_literal_devirt_safe?
               "if (mrb_fixnum_p(#{arg})) {\n" \
                 "    r#{d} = mrb_bool_value(mrb_fixnum(#{arg}) == #{kind[1]});\n" \
                 '  } else '
             else
               ''
             end
      "  // EQQ_DIRECT Integer constant/literal: Kernel#=== is mrb_equal (kernel.c mrb_eqq_m)\n" \
        "  #{fast}{\n    r#{d} = mrb_bool_value(#{eqq_equal_call(recv, arg)});\n  }\n"
    else
      "  // EQQ_DIRECT #{kind.first} literal: Kernel#=== is mrb_equal (kernel.c mrb_eqq_m)\n" \
        "  r#{d} = mrb_bool_value(#{eqq_equal_call(recv, arg)});\n"
    end
  end

  # No alias, undef or Symbol-named define_method/remove_method in the world gives `name` a body
  # the registry does not list (symbol_installed_names is nil when one of them is computed).
  def name_unrebound?(name)
    installed = symbol_installed_names
    !installed.nil? && !installed.include?(name)
  end

  # Without a world (a unit fixture) there are no installs to see; the program's closed world must see none for `name`.
  def eqq_name_unrebound?(name)
    block_core_world.nil? || name_unrebound?(name)
  end

  # Fixnum literals a 32-bit mrb_int can compare without truncation.
  def eqq_fixnum_kind(value)
    value.between?(-0x7fff_ffff, 0x7fff_ffff) ? [:fixnum, value] : nil
  end

  # GETCONST's own order (codegen_insn.rb): a proven Integer value wins, else a stable
  # class/module constant.
  def eqq_constant_kind(name)
    return nil unless name

    if (value = self.class.integer_constant_values&.[](name))
      return eqq_fixnum_kind(value)
    end

    self.class.stable_class_constants&.include?(name) ? [:class] : nil
  end

  # The body of shared `bc2cpp_eqq`: one tag switch per file instead of one per `when` arm.
  # Only exact built-in tags are answered; everything else (Proc, Data, Set, plain objects)
  # dispatches by name once, here.
  def eqq_helper_code
    @eqq_helper_code ||= begin
      integer_fast = builtin_class_send_safe?('==', %w[Integer]) && eqq_name_unrebound?('==')
      lines = EQQ_HELPER_HEAD.dup
      # Both Integers are decided here; any other argument (Float, bigint) takes mrb_equal.
      lines << '    if (mrb_integer_p(arg)) return mrb_bool_value(mrb_integer(recv) == mrb_integer(arg));' if integer_fast
      lines.concat(EQQ_HELPER_TAIL)
      "#{lines.join("\n")}\n\n"
    end
  end

  EQQ_HELPER_HEAD = [
    '// EQQ_DIRECT -- shared `===` tag switch (ADR 0293): the bodies of Module#===, Range#===',
    '// and Kernel#===; MRB_TT_DATA, MRB_TT_PROC and the rest dispatch by name.',
    'static mrb_value bc2cpp_eqq(mrb_state* M, mrb_value recv, mrb_value arg) {',
    '  switch (mrb_type(recv)) {',
    '  case MRB_TT_CLASS:',
    '  case MRB_TT_MODULE:',
    '  case MRB_TT_SCLASS:',
    '    return mrb_bool_value(mrb_obj_is_kind_of(M, arg, mrb_class_ptr(recv)));',
    '  case MRB_TT_RANGE: {',
    '    mrb_value lo = mrb_range_beg(M, recv);',
    '    mrb_value hi = mrb_range_end(M, recv);',
    '    mrb_bool excl = mrb_range_excl_p(M, recv);',
    '    if (mrb_nil_p(lo)) {',
    '      mrb_int c = mrb_cmp(M, hi, arg);',
    '      return mrb_bool_value(excl ? (c == 1) : (c == 0 || c == 1));',
    '    }',
    '    mrb_int cb = mrb_cmp(M, lo, arg);',
    '    if (cb != 0 && cb != -1) return mrb_false_value();',
    '    if (mrb_nil_p(hi)) return mrb_true_value();',
    '    mrb_int ce = mrb_cmp(M, hi, arg);',
    '    return mrb_bool_value(excl ? (ce == 1) : (ce == 0 || ce == 1));',
    '  }',
    '  case MRB_TT_INTEGER:'
  ].freeze

  EQQ_HELPER_TAIL = [
    '    return mrb_bool_value(mrb_equal(M, recv, arg));',
    '  case MRB_TT_FLOAT:',
    '  case MRB_TT_STRING:',
    '  case MRB_TT_SYMBOL:',
    '  case MRB_TT_TRUE:',
    '  case MRB_TT_FALSE:',
    '  case MRB_TT_ARRAY:',
    '  case MRB_TT_HASH:',
    '    return mrb_bool_value(mrb_equal(M, recv, arg));',
    '  default:',
    '    return bc2cpp_funcall_keep(M, recv, "===", 1, arg);',
    '  }',
    '}'
  ].freeze

  # `dst = bc2cpp_eqq(M, recv, arg);`, building the helper on first use.
  def outlined_eqq_call(dst, recv, arg)
    eqq_helper_code
    "  #{dst} = bc2cpp_eqq(M, #{recv}, #{arg});\n"
  end

  # File-scope definition when a compiled entry calls the helper; '' otherwise.
  def emit_eqq_helper(codes)
    eqq = eqq_helper_site_count(codes).zero? ? '' : helper_owner_calls(eqq_helper_code)
    texts = codes.map { |c| c.is_a?(Hash) ? c[:code] : c }
    texts.any? { |t| t.include?('bc2cpp_bigint_eq(M,') } ? eqq + helper_owner_calls(bigint_eq_helper_code) : eqq
  end

  # NEQ_OP_EQ's bigint receiver: `a == b` as Integer#== (numeric.c int_equal) answers it, through the
  # public mrb_bint_cmp, so a `!=` site is one call. A program that reopens Integer#== keeps the send, here once.
  def bigint_eq_helper_code
    @bigint_eq_helper_code ||= begin
      native = builtin_class_send_safe?('==', %w[Integer]) && eqq_name_unrebound?('==')
      body = if native
               <<~CPP.gsub(/^/, '  ')
                 switch (mrb_type(b)) {
                 case MRB_TT_INTEGER:
                 case MRB_TT_BIGINT:
                 #ifndef MRB_NO_FLOAT
                 case MRB_TT_FLOAT:
                 #endif
                   return mrb_bint_cmp(M, a, b) == 0;
                 #ifdef MRB_USE_RATIONAL
                 case MRB_TT_RATIONAL:
                 #endif
                 #ifdef MRB_USE_COMPLEX
                 case MRB_TT_COMPLEX:
                 #endif
                 #if defined(MRB_USE_RATIONAL) || defined(MRB_USE_COMPLEX)
                   return mrb_equal(M, b, a);
                 #endif
                 default:
                   return FALSE;
                 }
               CPP
             else
               "  return mrb_test(mrb_funcall(M, a, \"==\", 1, b));\n"
             end
      "// NEQ_OP_EQ -- shared bigint `==` (Integer#== of numeric.c, or the reopened send)\n" \
        "#ifdef MRB_USE_BIGINT\n" \
        "extern \"C\" mrb_int mrb_bint_cmp(mrb_state*, mrb_value, mrb_value);\n" \
        "static mrb_bool bc2cpp_bigint_eq(mrb_state* M, mrb_value a, mrb_value b) {\n#{body}}\n#endif\n\n"
    end
  end

  def eqq_helper_site_count(codes)
    texts = codes.map { |c| c.is_a?(Hash) ? c[:code] : c }
    texts.sum { |t| t.scan(/= bc2cpp_eqq\(M,/).size }
  end
end
