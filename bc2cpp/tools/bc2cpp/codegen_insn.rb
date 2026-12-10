# frozen_string_literal: true

require_relative 'int_box_outline'
require_relative 'branch_hints'
require_relative 'branch_profile'
require_relative 'reg_name'
require_relative 'tagged_fixnum'
require_relative 'cmp_num_outline'

# CodeGen: compile_insn and comparisons.

class CodeGen
  # `when /^LOADI/` without the objects Regexp#=== allocates per test. Ops are Symbols (Insn#op= interns a String)
  # and hold no newline, so `^` only matches at the start; compile_insn_op reads no `$~`.
  LOADI_PREFIX = ->(op) { op.is_a?(Symbol) && op.start_with?('LOADI') }

  # BC2CPP_FROZEN_LITERALS=0 compiles a frozen-literal STRING as the old fresh String.
  def frozen_literals_enabled?
    ENV['BC2CPP_FROZEN_LITERALS'] != '0'
  end

  def persistent_const_strings_enabled?
    ENV['BC2CPP_PERSISTENT_CONSTS'] == '1' || ENV['BC2CPP_PERSISTENT_CONST_STRINGS'] == '1'
  end

  # BC2CPP_TRACE_TYPES=1 only: after a GETIV of a known class, a marker line that ParamTrace rewrites into a hit
  # (see param_trace.rb). Off by default, so the untraced output is unchanged. A singleton owner gets none: the
  # candidates declare an ivar on the class, not on its singleton.
  def ivar_trace_marker(klass, ivar, reg)
    return '' unless ENV['BC2CPP_TRACE_TYPES'] == '1' && klass && !klass.end_with?('.singleton')

    "  /*BC2CPP_IVAR_HIT #{klass} @#{ivar} r#{reg}*/\n"
  end

  # `idx` is the instruction's position in irep.instructions (for the backward
  # proofs). `reg_offset` is non-zero only for compile_block_body_insn's shifted
  # registers and is undone with unshift_proof_reg wherever a register reaches a
  # proof rather than the output.
  #
  # The instruction's source file and line are kept in @insn_source_file/@insn_source_line while it compiles, so a
  # gate marker can name the line its site is written on (a gate marker's "file:line"). A nested compile (an inlined
  # block body) sets its own and restores ours.
  def compile_insn(insn, irep, owner_def, idx = nil, reg_offset = 0)
    saved_file = @insn_source_file
    saved_line = @insn_source_line
    @insn_source_file = irep&.file
    @insn_source_line = insn.lineno
    code = compile_insn_op(insn, irep, owner_def, idx, reg_offset)
    CONST_READ_OPS.include?(insn.op) ? code + const_trace_marker(insn) : code
  ensure
    @insn_source_file = saved_file
    @insn_source_line = saved_line
  end

  CONST_READ_OPS = %i[GETCONST GETMCNST].freeze

  # BC2CPP_TRACE_TYPES=1 only: after a constant read, a marker that ParamTrace rewrites into a constant hit (see
  # param_trace.rb). It names the owner the read resolved to (LexicalConsts' `Owner::NAME`), or `-` when the read is not
  # proven, and the name as written. Off by default, so the untraced output is unchanged.
  def const_trace_marker(insn)
    return '' unless ENV['BC2CPP_TRACE_TYPES'] == '1'

    written = insn.op == :GETMCNST ? insn.mcnst_name : insn.const_name
    "  /*BC2CPP_CONST_HIT #{const_read_owner(insn) || '-'} #{written} r#{insn.reg}*/\n"
  end

  # The owner a read resolves to, from the same analysis the closed world uses(codegen_numeric_consts.rb). Nil
  # without a closed-world proof (a core body compiles with none), and for a read the analysis refuses. A read
  # compiled from a shifted copy of its insn (an inlined block) is a new object, so it is refused too. Its own memo:
  # the first caller of lexical_const_info fixes its closed-world state, and a trace must not change that.
  def const_read_owner(insn)
    return nil unless @closed_world && lexical_consts_enabled?

    @trace_const_info ||= LexicalConsts.analyze(@ireps, static: @closed_world.constants_static?)
    @trace_const_info.read_keys[insn]
  end

  # "file:line" of the instruction being compiled; "?:0" when nothing names a source line (a synthetic instruction),
  # which no annotation can match, so such a site fails its gate.
  def insn_source_site
    "#{@insn_source_file || '?'}:#{@insn_source_line || 0}"
  end

  # DECLARED_ELEMENT_GUARD: a GETIDX/GETIDX0 of a declared element ivar is checked after its read, on every path that
  # compiles it (the resumable paths call this too).
  def compile_insn_op(insn, irep, owner_def, idx = nil, reg_offset = 0)
    code = compile_insn_op_plain(insn, irep, owner_def, idx, reg_offset)
    # DECLARED_KEYWORD_PARAM: the value KARG just wrote, checked before anything reads it.
    return code + declared_keyword_guard_statement(irep, insn, RegName[insn.reg]) if insn.op == :KARG && irep && code.is_a?(String)
    return code unless code.is_a?(String) && idx && irep

    if insn.op == :SEND && %w[<< push unshift].include?(insn.sym.to_s)
      # DECLARED_ELEMENT_GUARD on a native push: the argument is tested before the push runs.
      return declared_element_push_guard(insn, irep, owner_def, idx) + code
    end
    if insn.op == :SETIDX
      # DECLARED_ELEMENT_GUARD on a store runs before the store writes the element.
      return declared_element_setidx_guard(insn, irep, owner_def, idx, reg_offset) + code
    end
    return code unless %i[GETIDX GETIDX0].include?(insn.op)

    code + declared_element_getidx_guard(insn, irep, owner_def, idx, reg_offset)
  end

  def compile_insn_op_plain(insn, irep, owner_def, idx = nil, reg_offset = 0)
    if @resumable && (resumable_code = resumable_intercept(insn, irep, owner_def, idx, reg_offset))
      return resumable_code
    end
    if @tail_yield_block && (tail_code = tail_yield_intercept(insn, irep, idx, reg_offset))
      return tail_code
    end
    # RESUMABLE_DUAL: the variant's `recv[i]` dispatches by name, as vm.c's OP_GETIDX does for a subclass's own []
    # (the shared index helper picks its arms from program-wide facts, which the variant does not use).
    if @rsm_variant && insn.op == :GETIDX
      d, s = insn.regs.first(2).map { |r| unshift_proof_reg(r, reg_offset) }
      # RSM_GETIDX: the shared helper's tail is the closed `[]` switch, which runs a subclass's own definition.
      return outlined_index_call('getidx', RegName[d], RegName[d], RegName[s]) if rsm_getidx_helper?

      return "#{RegName[d]} = mrb_funcall(M, #{RegName[d]}, \"[]\", 1, #{RegName[s]});\n"
    end
    # SEALED_INT16 (sealed_int16_locals.rb): a proven int16 array's instructions go to its std::vector.
    if (sealed = sealed_int16_action(irep, idx))
      return sealed_int16_code(sealed, insn)
    end

    case insn.op
    when :ENTER
      "  // #{insn.raw.strip} (args already bound above)\n"
    when :GETUPVAR, :SETUPVAR
      # UPVAR_CAPTURE_SUPPORT: only reached inside a BLOCK_FALLBACK body
      # (@block_fallback_upvars set for that loop); method ireps have no
      # GETUPVAR/SETUPVAR, and inlined block bodies use compile_block_body_insn.
      # `GETUPVAR R3 4 0`: `upvar_idx` is the defining frame's register (vm.c
      # `e->stack[b]`).
      # DEEP_UPVAR_CAPTURE_SUPPORT: matched on the [level, index] pair against the
      # captured set this function declares parameters for; anything else keeps
      # `#error`. The access is the same at every level: an mrb_value* to the
      # defining frame's register.
      upvar_idx, level = insn.upvar_ref
      key = [level, upvar_idx]
      if (@block_fallback_upvars || (@resumable&.flat ? @resumable.upvars : nil))&.include?(key)
        vname = upvar_var_name(*key)
        if insn.op == :GETUPVAR
          "  #{RegName[insn.reg]} = *#{vname};\n"
        else
          # A pointer into a cells Array: the store grays the Array (its owner), so no root is kept for the slot.
          keep = @block_cell_levels&.include?(level) ? "mrb_write_barrier(M, mrb_basic_ptr(bc2cpp_up_cells_#{level}))" : "bc2cpp_upvar_root(M, #{vname}, #{RegName[insn.reg]})"
          "  bc2cpp_keep_old(M, *#{vname});\n  *#{vname} = #{RegName[insn.reg]};\n  #{keep};\n"
        end
      else
        "  #error unhandled opcode #{insn.op} -- not in this prototype's supported subset\n"
      end
    when :KEY_P
      # KEYWORD_ARG_SUPPORT: presence of an optional keyword: a bool parameter the
      # entry wrapper computed, named from `:sym` (kwarg_param_name).
      d = insn.reg
      sym = insn.sym_token
      "  #{RegName[d]} = mrb_bool_value(#{kw_given_param_name(sym)});\n"
    when :KARG
      # KEYWORD_ARG_SUPPORT: the keyword's value, already an unpacked parameter. An
      # omitted optional one's default code overwrites the register after KEY_P's
      # JMPIF.
      d = insn.reg
      sym = insn.sym_token
      "  #{RegName[d]} = #{kwarg_param_name(sym)};\n"
    when :KEYEND
      # KEYWORD_ARG_SUPPORT: unknown keywords already raised ArgumentError in the
      # entry wrapper's mrb_kwargs (`rest: NULL`).
      "  // KEYEND: already enforced by the entry wrapper's own mrb_kwargs (rest: NULL)\n"
    when :MOVE
      d, s = insn.regs.first(2)
      "  #{RegName[d]} = #{RegName[s]};\n"
    when :LOADNIL
      d = insn.reg
      "  #{RegName[d]} = mrb_nil_value();\n"
    when :LOADFALSE
      d = insn.reg
      "  #{RegName[d]} = mrb_false_value();\n"
    when :LOADTRUE
      d = insn.reg
      "  #{RegName[d]} = mrb_true_value();\n"
    when :LOADSELF
      # "LOADSELF R2 (R0)": R[a] = self (vm.c). Emitted for `self.foo = ...`; r0 is
      # already `self`.
      d = insn.reg
      "  #{RegName[d]} = self;\n"
    when :LOADSYM
      d = insn.reg
      name = insn.sym_token
      # QUOTED_SYMBOL: mrbc's dump quotes a symbol that is not a plain name (`:"LCF::Array1D"` prints as
      # "LCF::Array1D"), so the token is not the name itself. Without escapes its inside is the name; with one the
      # dump's escaping would have to be decoded, which is not done here.
      if name&.start_with?('"')
        inner = name[/\A"([^"\\]*)"\z/, 1]
        return "  #error LOADSYM of a quoted symbol with escapes (#{name}) -- not in this prototype's supported subset\n" unless inner

        return "  #{RegName[d]} = mrb_symbol_value(mrb_intern_cstr(M, #{c_string_literal(inner)}));\n"
      end
      "  #{RegName[d]} = mrb_symbol_value(mrb_intern_cstr(M, \"#{name}\"));\n"
    when LOADI_PREFIX
      d = insn.reg
      # Small immediates print parenthesized ("R6\t(3)"); LOADI8/16/32 print bare
      # ("R1\t128").
      lit = insn.paren_value || BytecodeIR::OperandModel.imm_operand(insn)
      "  #{RegName[d]} = mrb_fixnum_value(#{lit});\n"
    when :LOADL
      # "LOADL R5 L[0]": a pool literal (vm.c OP_LOADL). Only FLOAT is modelled:
      # the pool entry's `raw` is a valid C double literal (".f=0.33000000000000002")
      # and BIGINT (LOADL_BIGINT); INT32/INT64 never occur (the parser
      # emits LOADI* up to int32 and BIGINT beyond) and keep `#error`.
      d = insn.reg
      pidx = insn.pool_index.to_i
      entry = irep.pool.fetch(pidx)
      if entry.is_a?(Hash) && entry[:type] == :float
        lit = entry[:raw][/\.f\s*=\s*(.+)/, 1]
        # The parser turns a float literal into 0 under MRB_NO_FLOAT, so no FLOAT pool entry exists there; static_assert
        # keeps a stray one from compiling into a silent wrong value (static_assert, not #error: #error marks code as unsupported in every build).
        "#ifndef MRB_NO_FLOAT\n  #{RegName[d]} = mrb_float_value(M, #{lit});\n#else\n  static_assert(0, \"float literal in a no-Float build\");\n#endif\n"
      elsif entry.is_a?(Hash) && entry[:type] == :bigint && entry[:digits].match?(/\A[0-9a-zA-Z]{1,255}\z/)
        # LOADL_BIGINT: rebuilt from its digits as OP_LOADL does, never
        # from a 64-bit C constant a 32-bit mrb_int target could not hold.
        "#ifdef MRB_USE_BIGINT\n" \
          "  #{RegName[d]} = mrb_bint_new_str(M, \"#{entry[:digits]}\", #{entry[:digits].size}, #{entry[:base]});\n" \
          "#else\n  #{inline_raise_exact('RangeError', 'integer overflow')}\n#endif\n"
      else
        kind = entry.is_a?(Hash) ? entry[:type] : :string
        "  #error LOADL references a non-float pool entry (#{kind}) -- not in this prototype's supported subset\n"
      end
    when :STRING
      d = insn.reg
      idx = insn.pool_index.to_i
      entry = irep.pool.fetch(idx)
      if entry.is_a?(String) && insn.frozen_literal && frozen_literals_enabled?
        # `# frozen_string_literal: true`: the VM's persistent frozen String for these bytes,
        # the object OP_FSTRING returns. The bytes are escaped one by one, so the length is exact.
        if persistent_const_strings_enabled?
          ascii = entry.ascii_only? ? 1 : 0
          "#ifdef MRB_WORD_BOXING\n" \
            "  {\n" \
            "    static const char bc2cpp_fstr_data[] = #{c_string_literal(entry)};\n" \
            "    static struct RString bc2cpp_fstr;\n" \
            "    static mrb_state* bc2cpp_fstr_state = nullptr;\n" \
            "    #{RegName[d]} = bc2cpp_persistent_str(M, &bc2cpp_fstr, &bc2cpp_fstr_state, bc2cpp_fstr_data, #{entry.bytesize}, BC2CPP_ROM_STR_FLAGS(#{ascii}));\n" \
            "  }\n" \
            "#else\n" \
            "  #{RegName[d]} = mrb_frozen_literal(M, #{c_string_literal(entry)}, #{entry.bytesize});\n" \
            "#endif\n"
        else
          "  #{RegName[d]} = mrb_frozen_literal(M, #{c_string_literal(entry)}, #{entry.bytesize});\n"
        end
      elsif entry.is_a?(String)
        "  #{RegName[d]} = bc2cpp_pool_str(M, #{c_string_literal(entry)});\n"
      else
        "  #error STRING references a non-string pool entry (#{entry[:type]}) -- not in this prototype's supported subset\n"
      end
    when :SYMBOL
      # "SYMBOL R2 L[0] ; atk_mod": ops.h `R[a] = intern(Pool[b])`, unlike LOADSYM,
      # which carries an interned symbol. Same `L[idx]` pool read as STRING
      # (codedump.c), interned with mrb_intern_cstr. mrbc emits it for `%i[...]`
      # literals (gen_literal_array: each word is an OP_STRING that gen_intern's
      # peephole turns into SYMBOL, followed by ARRAY(N)); `:foo` / `:"foo"` are
      # interned at parse time into LOADSYM.
      d = insn.reg
      sidx = insn.pool_index.to_i
      sentry = irep.pool.fetch(sidx)
      if sentry.is_a?(String)
        "  #{RegName[d]} = mrb_symbol_value(mrb_intern_cstr(M, #{c_string_literal(sentry)}));\n"
      else
        "  #error SYMBOL references a non-string pool entry (#{sentry[:type]}) -- not in this prototype's supported subset\n"
      end
    when :INTERN
      # "INTERN R<a>": vm.c `mrb_ensure_string_type(mrb, regs[a]); mrb_sym sym =
      # mrb_intern_str(mrb, regs[a]); regs[a] = mrb_symbol_value(sym);`, an in-place
      # String -> Symbol conversion (`:"#{expr}"`). Unconditional, like STRCAT.
      d = insn.reg
      "  #{RegName[d]} = mrb_ensure_string_type(M, #{RegName[d]});\n  #{RegName[d]} = mrb_symbol_value(mrb_intern_str(M, #{RegName[d]}));\n"
    when :STRCAT
      # Matches OP_STRCAT's own real semantics exactly (src/vm.c):
      # mrb_ensure_string_type then mrb_str_concat (mutates r<d> in place).
      # The check is dropped only for a proven String (STRCAT_STRING_ACC, codegen_strcat_literal.rb).
      d = insn.reg
      s = insn.paren_reg
      check = strcat_accumulator_string?(irep, idx) ? '' : "  #{RegName[d]} = mrb_ensure_string_type(M, #{RegName[d]});\n"
      "#{check}  mrb_str_concat(M, #{RegName[d]}, #{RegName[s]});\n"
    when :GETIV
      d = insn.reg
      ivar = insn.ivar
      klass = self_class(owner_def)
      code = ivar_get_code(klass, 'self', ivar, "#{RegName[d]}", self_of_klass: true, irep_label: irep&.label)
      type = embed_type(klass, ivar) if klass
      verify = code ? declared_ivar_read_verify(klass, ivar, RegName[d]) : ''
      if code.nil?
        "  #error GETIV @#{ivar}: self's class is unknown here and some class embeds @#{ivar}\n"
      elsif type
        "  // @#{ivar} embedded (#{type}) -- direct struct field read, no mrb_iv_get\n  #{code}\n#{verify}#{ivar_trace_marker(klass, ivar, d)}"
      else
        "  #{code}\n#{verify}#{ivar_trace_marker(klass, ivar, d)}"
      end
    when :SETIV
      ivar = insn.ivar
      # Not `$`-anchored: a trailing "; R1:name" comment (see IvarLayout.analyze).
      s = insn.regs.first
      klass = self_class(owner_def)
      immediate = proven_immediate_operand?(irep, idx, unshift_proof_reg(s, reg_offset), owner_def)
      code = ivar_set_code(klass, 'self', ivar, "#{RegName[s]}", self_of_klass: true, immediate: immediate)
      type = embed_type(klass, ivar) if klass
      # DECLARED_IVAR_GUARD: the declared kind of the slot is checked before the value is stored.
      guard = code ? declared_ivar_setiv_guard(insn, irep, owner_def, idx, reg_offset) : ''
      if code.nil?
        "  #error SETIV @#{ivar}: self's class is unknown here and some class embeds @#{ivar}\n"
      elsif type
        "#{guard}  // @#{ivar} embedded (#{type}) -- direct struct field write, no mrb_iv_set\n  #{code}\n"
      else
        "#{guard}  #{code}\n"
      end
    when :ADDI
      d = insn.reg
      lit = BytecodeIR::OperandModel.imm_operand(insn)
      # FIXNUM_GUARD_BOUNDS, FIXNUM_INTERVAL_FITS (fixnum_step_fits?): a guarded or bounded result cannot overflow.
      fits = lit.is_a?(Integer) && fixnum_step_fits?(irep, idx, :ADD, unshift_proof_reg(d, reg_offset), lit, owner_def)
      # FIXNUM_OPERAND_PROOF: the immediate is a Fixnum, so only the destination
      # needs proving.
      if proven_fixnum_operand?(irep, idx, unshift_proof_reg(d, reg_offset), owner_def)
        "#{FIXNUM_PROOF_NOTE}  #{fixnum_exact_tier('+', d, lit, fits: fits)}\n"
      elsif integer_operand_pair?('+', d, nil, irep, idx, owner_def, reg_offset)
        integer_arith_tier('+', d, "mrb_fixnum_value(#{lit})", "mrb_fixnum_p(#{RegName[d]})", fits: fits)
      else
        guarded = guarded_game_integer_immediate(:ADD, irep, idx, unshift_proof_reg(d, reg_offset), lit,
                                                 owner_def)
        guarded_arm = if guarded
                        "  // GUARDED_GAME_VARIABLE_RANGE: addition stays inside Fixnum.\n" \
                          "  if (#{BranchHints.likely(guarded[:condition])}) {\n" \
                          "    #{RegName[d]} = mrb_fixnum_value(mrb_fixnum(#{RegName[d]}) + #{lit});\n" \
                          "  } else {\n"
                      else
                        ''
                      end
        fallback = compile_operator_fallback('+', d, nil, "mrb_fixnum_value(#{lit})", irep, idx, owner_def, reg_offset)
        integer_arm = if heap_integer_arm?('+', fallback, d)
                        "} else if (mrb_integer_p(#{RegName[d]})) {\n  #{RegName[d]} = mrb_num_add(M, #{RegName[d]}, mrb_fixnum_value(#{lit}));\n"
                      else
                        ''
                      end
        # HEAP_INTEGER_PAIR: OP_MATHI computes any Integer in place, whatever Integer#+ is (here, SUBI and *ILV).
        <<~CPP
          #{guarded_arm}  if (#{BranchHints.likely("mrb_fixnum_p(r#{d})")}) {
            #{fixnum_exact_tier('+', d, lit, fits: fits)}
          #{integer_arm}} else {
            #{fallback}
          }
          #{guarded ? '  }' : ''}
        CPP
      end
    when :ADD
      d = insn.reg
      s = insn.paren_reg
      # FIXNUM_INTERVAL_FITS (codegen_fixnum_interval_fits.rb): operands with known intervals cannot overflow.
      fits = fixnum_interval_fits?(irep, idx, :ADD, unshift_proof_reg(d, reg_offset), unshift_proof_reg(s, reg_offset),
                                   owner_def)
      if proven_fixnum_pair?(irep, idx, unshift_proof_reg(d, reg_offset), unshift_proof_reg(s, reg_offset), owner_def)
        "#{FIXNUM_PROOF_NOTE}  #{fixnum_exact_tier('+', d, "#{RegName[s]}", fits: fits)}\n"
      elsif integer_operand_pair?('+', d, s, irep, idx, owner_def, reg_offset)
        integer_arith_tier('+', d, RegName[s], TaggedFixnum.pair(RegName[d], RegName[s]), fits: fits)
      else
        guarded = guarded_game_integer_pair(:ADD, irep, idx, unshift_proof_reg(d, reg_offset),
                                            unshift_proof_reg(s, reg_offset), owner_def)
        guarded_arm = if guarded
                        "  // GUARDED_GAME_VARIABLE_RANGE: both operands fit their traced intervals.\n" \
                          "  if (#{BranchHints.likely(guarded[:condition])}) {\n" \
                          "    #{RegName[d]} = mrb_fixnum_value(mrb_fixnum(#{RegName[d]}) + mrb_fixnum(#{RegName[s]}));\n" \
                          "  } else {\n"
                      else
                        ''
                      end
        fallback = compile_operator_fallback('+', d, s, nil, irep, idx, owner_def, reg_offset)
        integer_arm = if heap_integer_arm?('+', fallback, d)
                        "} else if (mrb_integer_p(#{RegName[d]}) && mrb_integer_p(#{RegName[s]})) {\n  #{RegName[d]} = mrb_num_add(M, #{RegName[d]}, #{RegName[s]});\n"
                      else
                        ''
                      end
        # HEAP_INTEGER_PAIR (here and in SUB/MUL): OP_MATH computes any Integer pair in place, a heap Integer
        # included, whatever Integer#+ is; only the other shapes send.
        <<~CPP
          { mrb_value bc2cpp_nt;
          #{guarded_arm}  if (#{BranchHints.likely(TaggedFixnum.pair("r#{d}", "r#{s}"))}) {
            #{fixnum_exact_tier('+', d, "r#{s}", fits: fits)}
          #{integer_arm}} else if (!mrb_undef_p(bc2cpp_nt = bc2cpp_num_add_float(M, #{RegName[d]}, #{RegName[s]}))) {
            #{RegName[d]} = bc2cpp_nt;
          } else {
            #{fallback}
          }
          #{guarded ? '  }' : ''}
          }
        CPP
      end
    when :SUBI
      d = insn.reg
      lit = BytecodeIR::OperandModel.imm_operand(insn)
      fits = lit.is_a?(Integer) && fixnum_step_fits?(irep, idx, :SUB, unshift_proof_reg(d, reg_offset), lit, owner_def)
      if proven_fixnum_operand?(irep, idx, unshift_proof_reg(d, reg_offset), owner_def)
        "#{FIXNUM_PROOF_NOTE}  #{fixnum_exact_tier('-', d, lit, fits: fits)}\n"
      elsif integer_operand_pair?('-', d, nil, irep, idx, owner_def, reg_offset)
        integer_arith_tier('-', d, "mrb_fixnum_value(#{lit})", "mrb_fixnum_p(#{RegName[d]})", fits: fits)
      else
        guarded = guarded_game_integer_immediate(:SUB, irep, idx, unshift_proof_reg(d, reg_offset), lit,
                                                 owner_def)
        guarded_arm = if guarded
                        "  // GUARDED_GAME_VARIABLE_RANGE: subtraction stays inside Fixnum.\n" \
                          "  if (#{BranchHints.likely(guarded[:condition])}) {\n" \
                          "    #{RegName[d]} = mrb_fixnum_value(mrb_fixnum(#{RegName[d]}) - #{lit});\n" \
                          "  } else {\n"
                      else
                        ''
                      end
        fallback = compile_operator_fallback('-', d, nil, "mrb_fixnum_value(#{lit})", irep, idx, owner_def, reg_offset)
        integer_arm = if heap_integer_arm?('-', fallback, d)
                        "} else if (mrb_integer_p(#{RegName[d]})) {\n  #{RegName[d]} = mrb_num_sub(M, #{RegName[d]}, mrb_fixnum_value(#{lit}));\n"
                      else
                        ''
                      end
        <<~CPP
          #{guarded_arm}  if (#{BranchHints.likely("mrb_fixnum_p(r#{d})")}) {
            #{fixnum_exact_tier('-', d, lit, fits: fits)}
          #{integer_arm}} else {
            #{fallback}
          }
          #{guarded ? '  }' : ''}
        CPP
      end
    when :SUB
      d = insn.reg
      s = insn.paren_reg
      # FIXNUM_INTERVAL_FITS (codegen_fixnum_interval_fits.rb): operands with known intervals cannot overflow.
      fits = fixnum_interval_fits?(irep, idx, :SUB, unshift_proof_reg(d, reg_offset), unshift_proof_reg(s, reg_offset),
                                   owner_def)
      if proven_fixnum_pair?(irep, idx, unshift_proof_reg(d, reg_offset), unshift_proof_reg(s, reg_offset), owner_def)
        "#{FIXNUM_PROOF_NOTE}  #{fixnum_exact_tier('-', d, "#{RegName[s]}", fits: fits)}\n"
      elsif integer_operand_pair?('-', d, s, irep, idx, owner_def, reg_offset)
        integer_arith_tier('-', d, RegName[s], TaggedFixnum.pair(RegName[d], RegName[s]), fits: fits)
      else
        guarded = guarded_game_integer_pair(:SUB, irep, idx, unshift_proof_reg(d, reg_offset),
                                            unshift_proof_reg(s, reg_offset), owner_def)
        guarded_arm = if guarded
                        "  // GUARDED_GAME_VARIABLE_RANGE: both operands fit their traced intervals.\n" \
                          "  if (#{BranchHints.likely(guarded[:condition])}) {\n" \
                          "    #{RegName[d]} = mrb_fixnum_value(mrb_fixnum(#{RegName[d]}) - mrb_fixnum(#{RegName[s]}));\n" \
                          "  } else {\n"
                      else
                        ''
                      end
        fallback = compile_operator_fallback('-', d, s, nil, irep, idx, owner_def, reg_offset)
        integer_arm = if heap_integer_arm?('-', fallback, d)
                        "} else if (mrb_integer_p(#{RegName[d]}) && mrb_integer_p(#{RegName[s]})) {\n  #{RegName[d]} = mrb_num_sub(M, #{RegName[d]}, #{RegName[s]});\n"
                      else
                        ''
                      end
        <<~CPP
          { mrb_value bc2cpp_nt;
          #{guarded_arm}  if (#{BranchHints.likely(TaggedFixnum.pair("r#{d}", "r#{s}"))}) {
            #{fixnum_exact_tier('-', d, "r#{s}", fits: fits)}
          #{integer_arm}} else if (!mrb_undef_p(bc2cpp_nt = bc2cpp_num_sub_float(M, #{RegName[d]}, #{RegName[s]}))) {
            #{RegName[d]} = bc2cpp_nt;
          } else {
            #{fallback}
          }
          #{guarded ? '  }' : ''}
          }
        CPP
      end
    when :MUL
      # Same shape as ADD/SUB: vm.c OP_ADD/OP_SUB/OP_MUL all expand OP_MATH, so MUL
      # differs only in operator and fallback name.
      d = insn.reg
      s = insn.paren_reg
      # FIXNUM_INTERVAL_FITS (codegen_fixnum_interval_fits.rb): operands with known intervals cannot overflow.
      fits = fixnum_interval_fits?(irep, idx, :MUL, unshift_proof_reg(d, reg_offset), unshift_proof_reg(s, reg_offset),
                                   owner_def)
      if proven_fixnum_pair?(irep, idx, unshift_proof_reg(d, reg_offset), unshift_proof_reg(s, reg_offset), owner_def)
        "#{FIXNUM_PROOF_NOTE}  #{fixnum_exact_tier('*', d, "#{RegName[s]}", fits: fits)}\n"
      elsif integer_operand_pair?('*', d, s, irep, idx, owner_def, reg_offset)
        integer_arith_tier('*', d, RegName[s], TaggedFixnum.pair(RegName[d], RegName[s]), fits: fits)
      else
        guarded = guarded_game_integer_pair(:MUL, irep, idx, unshift_proof_reg(d, reg_offset),
                                            unshift_proof_reg(s, reg_offset), owner_def)
        guarded_arm = if guarded
                        "  // GUARDED_GAME_VARIABLE_RANGE: the product interval fits Fixnum.\n" \
                          "  if (#{BranchHints.likely(guarded[:condition])}) {\n" \
                          "    #{RegName[d]} = mrb_fixnum_value(mrb_fixnum(#{RegName[d]}) * mrb_fixnum(#{RegName[s]}));\n" \
                          "  } else {\n"
                      else
                        ''
                      end
        fallback = compile_operator_fallback('*', d, s, nil, irep, idx, owner_def, reg_offset)
        integer_arm = if heap_integer_arm?('*', fallback, d)
                        "} else if (mrb_integer_p(#{RegName[d]}) && mrb_integer_p(#{RegName[s]})) {\n  #{RegName[d]} = mrb_num_mul(M, #{RegName[d]}, #{RegName[s]});\n"
                      else
                        ''
                      end
        <<~CPP
          { mrb_value bc2cpp_nt;
          #{guarded_arm}  if (#{BranchHints.likely(TaggedFixnum.pair("r#{d}", "r#{s}"))}) {
            #{fixnum_exact_tier('*', d, "r#{s}", fits: fits)}
          #{integer_arm}} else if (!mrb_undef_p(bc2cpp_nt = bc2cpp_num_mul_float(M, #{RegName[d]}, #{RegName[s]}))) {
            #{RegName[d]} = bc2cpp_nt;
          } else {
            #{fallback}
          }
          #{guarded ? '  }' : ''}
          }
        CPP
      end
    when :DIV
      # DIV_FASTPATH_SUPPORT: Integer#/ floors (not C's truncation). int_div
      # (src/numeric.c) calls mrb_div_int_value(mrb, mrb_integer(x), mrb_integer(y))
      # for Integer/Integer, so calling it here reproduces the rounding and the
      # ZeroDivisionError/overflow raises exactly. OP_DIV also handles mixed
      # Integer/Float pairs directly; preserve those VM paths before dispatching
      # nonnumeric operands.
      d = insn.reg
      s = insn.paren_reg
      if proven_fixnum_pair?(irep, idx, unshift_proof_reg(d, reg_offset), unshift_proof_reg(s, reg_offset), owner_def)
        "#{FIXNUM_PROOF_NOTE}  #{RegName[d]} = mrb_div_int_value(M, mrb_fixnum(#{RegName[d]}), mrb_fixnum(#{RegName[s]}));\n"
      elsif integer_operand_pair?('/', d, s, irep, idx, owner_def, reg_offset)
        integer_div_tier(d, s)
      else
        guarded = guarded_game_integer_pair(:DIV, irep, idx, unshift_proof_reg(d, reg_offset),
                                            unshift_proof_reg(s, reg_offset), owner_def)
        guarded_arm = if guarded
                        "  // GUARDED_GAME_VARIABLE_RANGE: quotient fits Fixnum; helper preserves zero errors.\n" \
                          "  if (#{BranchHints.likely(guarded[:condition])}) {\n" \
                          "    #{RegName[d]} = mrb_div_int_value(M, mrb_fixnum(#{RegName[d]}), mrb_fixnum(#{RegName[s]}));\n" \
                          "  } else {\n"
                      else
                        ''
                      end
        <<~CPP
          { mrb_value bc2cpp_nt;
          #{guarded_arm}  if (#{BranchHints.likely("mrb_integer_p(r#{d}) && mrb_integer_p(r#{s})")}) {
            #{IntBoxOutline.div_pair(RegName[d], RegName[d], RegName[s])}
          } else if (!mrb_undef_p(bc2cpp_nt = bc2cpp_num_div_float(M, #{RegName[d]}, #{RegName[s]}))) {
            #{RegName[d]} = bc2cpp_nt;
          } else {
            #{compile_operator_fallback('/', d, s, nil, irep, idx, owner_def, reg_offset)}
          }
          #{guarded ? '  }' : ''}
          }
        CPP
      end
    when :EQ, :LT, :LE, :GT, :GE
      compile_cmp(insn, irep, idx, owner_def, reg_offset)
    # BLOCK_BODY_INDEX_SUPPORT: compile_send keeps `idx` nil inside shifted block
    # bodies: its other scans derive r<d>..r<d+n> windows from `args`, and two of
    # them (compile_keyword_send, compile_splat_send) print register lists back
    # into the output, which would need re-shifting. trace_new_target needs only
    # the receiver register and index, both safely unshiftable, so it alone gets
    # the separate `trace_idx`/offset context.
    when :SEND0, :SEND
      compile_send(insn, self_implicit: false, irep: irep, idx: reg_offset.zero? ? idx : nil, owner_def: owner_def,
                   trace_idx: idx, trace_reg_offset: reg_offset)
    when :SSEND0, :SSEND
      if insn.op == :SSEND0 && BLOCK_GIVEN_NAMES.include?(insn.sym) && block_given_modelled?
        compile_block_given(insn)
      else
        compile_send(insn, self_implicit: true, irep: irep, idx: reg_offset.zero? ? idx : nil, owner_def: owner_def,
                     trace_idx: idx, trace_reg_offset: reg_offset)
      end
    when :BLKPUSH
      # BLKPUSH_YIELD_SUPPORT: `BLKPUSH R4 2:0:0:0 (0)`: vm.c OP_BLKPUSH with lv == 0
      # reads regs[1 + offset], this frame's block (lv > 0 walks uvenv). Compiled
      # only with @blk_param_name set, i.e. when compile_method's prescan arranged
      # for the wrapper to extract the block. vm.c raises LocalJumpError
      # ("unexpected yield") for a nil slot, reproduced here (mrb_get_args "&"
      # returns nil instead of raising).
      # BLOCK_FALLBACK_YIELD_SUPPORT: inside a BLOCK_FALLBACK body whose enclosing
      # method's block was captured, @blk_param_level answers exactly that lv
      # (uvenv(mrb, lv-1) is a different frame for each lv).
      d = insn.reg
      lv = insn.paren_value
      if lv == @blk_param_level.to_s && @blk_param_name
        <<~CPP
          if (mrb_nil_p(#{@blk_param_name})) {
            mrb_raise(M, mrb_exc_get_id(M, mrb_intern_lit(M, "LocalJumpError")), "unexpected yield");
          }
          #{RegName[d]} = #{@blk_param_name};
        CPP
      else
        "#error unhandled opcode BLKPUSH #{insn.args}\n"
      end
    when :BLKCALL
      # "BLKCALL R4 2": ops.h `R[a] = R[a].call(R[a+1],...,R[a+b])`. codegen_yield's
      # fast path for a plain `yield` (no keywords, < 15 args, no splat; otherwise
      # SEND :call), always right after a BLKPUSH into the same register. So this is
      # `yield`, not a general "call a Proc in a register".
      # vm.c OP_BLKCALL does no method dispatch: it raises TypeError unless R[a] is
      # a Proc (`mrb_raisef(mrb, E_TYPE_ERROR, "wrong type %T (expected Proc)",
      # recv)`) and runs the proc body, ignoring any #call method. mrb_funcall(...,
      # "call") would be wrong (an object with its own #call would be invoked), so
      # the type check is reproduced and the call
      # goes through mrb_yield_argv (public). For an irep-backed Proc (every real
      # site passes a literal block) both take self from the proc's env
      # (mrb_proc_get_self, src/proc.c), and `break` unwinds normally past this
      # frame's POD locals.
      # Not modelled: a cfunc-backed Proc here (`&:sym`, `&method(...)`), where vm.c
      # passes the proc as self but mrb_yield_argv passes nil. Calling the cfunc
      # pointer directly would skip the ci frame mrb_get_args reads, which is worse.
      # No site passes one, and no core cfunc proc depends on its self.
      d = insn.reg.to_i
      blkn = insn.uint_operand.to_i
      out = String.new
      out << "  if (!mrb_proc_p(#{RegName[d]})) {\n"
      out << "    mrb_raisef(M, mrb_exc_get_id(M, mrb_intern_lit(M, \"TypeError\")), \"wrong type %T (expected Proc)\", #{RegName[d]});\n"
      out << "  }\n"
      if blkn.zero?
        out << "  #{RegName[d]} = bc2cpp_yield_argv(M, #{RegName[d]}, 0, NULL);\n"
      else
        out << "  {\n"
        out << "    mrb_value blkcall_args[] = { #{(1..blkn).map { |i| "#{RegName[d + i]}" }.join(', ')} };\n"
        out << "    #{RegName[d]} = bc2cpp_yield_argv(M, #{RegName[d]}, #{blkn}, blkcall_args);\n"
        out << "  }\n"
      end
      out
    when :RETURN
      r = insn.no_operands? ? '0' : insn.reg
      "  return #{RegName[r]};\n"
    when :RETNIL
      "  return mrb_nil_value();\n"
    when :RETFALSE
      "  return mrb_false_value();\n"
    when :RETTRUE
      "  return mrb_true_value();\n"
    when :RETSELF
      # "RETSELF": vm.c `a = 0; goto NORMAL_RETURN;`. mrbc's gen_return only emits
      # it as a LOADSELF+RETURN peephole, and every leaf irep compiled here is a def
      # body, so it is `return self`.
      "  return self;\n"
    when :JMP
      # `.to_i`: the disassembly zero-pads ("018") while labels use the integer
      # ("L18:").
      target = ensure_remapped_jump_target(irep, insn.jmp_addr)
      "  goto L#{target};\n"
    when :JMPUW
      # JMPUW_SUPPORT: break/next/redo/retry; a plain JMP when no ensure handler
      # can intercept it (see jmpuw_plain_jump_at?). `.to_i` as for JMP.
      if jmpuw_plain_jump_at?(irep, insn)
        "  goto L#{ensure_remapped_jump_target(irep, insn.jmp_addr)};\n"
      else
        "  #error unhandled opcode JMPUW -- not in this prototype's supported subset\n"
      end
    when :JMPNOT
      reg = insn.reg
      target = ensure_remapped_jump_target(irep, insn.uint_operand.to_i)
      decided_branch_code(insn, decided_branch_outcome(insn, irep, owner_def, idx, reg_offset), "L#{target}") ||
        BranchProfile.branch(irep, insn, "!mrb_test(#{RegName[reg]})", "L#{target}")
    when :JMPIF
      reg = insn.reg
      target = ensure_remapped_jump_target(irep, insn.uint_operand.to_i)
      decided_branch_code(insn, decided_branch_outcome(insn, irep, owner_def, idx, reg_offset), "L#{target}") ||
        BranchProfile.branch(irep, insn, "mrb_test(#{RegName[reg]})", "L#{target}")
    when :JMPNIL
      # "JMPNIL R3 024": jump if exactly nil (vm.c), for nil-specific tests like
      # `x.nil? ? a : b`.
      reg = insn.reg
      target = ensure_remapped_jump_target(irep, insn.uint_operand.to_i)
      decided_branch_code(insn, decided_branch_outcome(insn, irep, owner_def, idx, reg_offset), "L#{target}") ||
        BranchProfile.branch(irep, insn, "mrb_nil_p(#{RegName[reg]})", "L#{target}")
    when :GETCONST
      # "GETCONST R4 Integer": the VM resolves against the lexical scope chain
      # (mrb_vm_const_get), which compiled code does not have. A single lookup from
      # Object misses class-body and enclosing-module constants (`KIND_SKILL` in
      # Game::EnemyAction, `Tone` in RGSS::Sprite), so the owner's nesting stands in
      # for the chain ("RGSS::Sprite" -> [RGSS::Sprite, RGSS], then Object), searched
      # in the VM's order (emit_const_lookup_helper): every scope's own table first,
      # then the innermost scope's ancestors. Reading an outer scope's constant before
      # a superclass's matters: CbOuter::CbC < CbA reads CbOuter::W, not CbA::W.
      # A top-level def (owner "Object") needs just the one lookup.
      # Name: `\S+`, so a trailing "; R3:name" comment ("GETCONST R3 MAX_DIGITS\t;
      # R3:d") is not interned into the name.
      d = insn.reg
      name = insn.const_name
      # INTEGER_CONSTANT_VALUE_PROOF: a name analyze_values proved always binds this
      # number needs no lookup. Checked first; it can never also be a
      # StableClassConstants name (one poisons on CLASS/MODULE, the other requires
      # it).
      if (value = self.class.integer_constant_values&.[](name))
        return "  #{RegName[d]} = mrb_fixnum_value(#{value});\n"
      end

      owner_path = lexical_scope_path(owner_def.owner)
      if const_drop?(name)
        # CONST_BINDING_DROP: the site cache row reads the per-VM table (see tools/bc2cpp/const_binding_drop.rb).
        return "  #{RegName[d]} = bc2cpp_cconst_#{const_site_slot(owner_path, name, value: true, drop: const_drop_index(name))}(M);\n"
      end
      value_const = self.class.stable_value_constants&.include?(name)
      if value_const || self.class.stable_class_constants&.include?(name)
        # CONST_SITE_CACHE: see tools/bc2cpp/const_site_cache.rb. One helper per
        # (lexical scope, name); it runs the ordinary lookup until it finds a
        # class/module (any value for CONST_VALUE_CACHE), then returns the stored value.
        return "  #{RegName[d]} = bc2cpp_cconst_#{const_site_slot(owner_path, name, value: value_const)}(M);\n"
      end
      owners = self.class.const_bindings&.[](name)
      if owners && (owner_path == ['Object'] || owner_path.all? { |seg| immutable_constant?(seg) })
        # CONST_BINDING_CACHE: see tools/bc2cpp/const_site_cache.rb. Stored once every binding and the scopes the
        # lookup walks exist; the scopes' own names are never rebound.
        return "  #{RegName[d]} = bc2cpp_cconst_#{const_site_slot(owner_path, name, paths: owners)}(M);\n"
      end

      const_lookup_block(d, name, owner_path)
    when :OCLASS
      # OCLASS_SUPPORT: "OCLASS R3" for `::Foo` (followed by GETMCNST); vm.c
      # `regs[a] = mrb_obj_value(mrb->object_class)`.
      d = insn.reg
      "  #{RegName[d]} = mrb_obj_value(M->object_class);\n"
    when :GETMCNST
      # "GETMCNST R6 (R6)::Sections": r<d> holds the owning module (from the chain,
      # e.g. GETCONST R2 LCF; GETMCNST R2 (R2)::Schema; GETMCNST R2 (R2)::DATABASE);
      # read the constant from it into the same register.
      d = insn.reg
      name = insn.mcnst_name
      # INTEGER_CONSTANT_VALUE_PROOF, as in GETCONST. The preceding scope lookups
      # still run (and raise if missing); only this value lookup is skipped. This is
      # the hot `case cmd.code when Cmd::X` shape.
      if (value = self.class.integer_constant_values&.[](name))
        return "  #{RegName[d]} = mrb_fixnum_value(#{value});\n"
      end

      if const_drop?(name)
        # CONST_BINDING_DROP: the receiver is the binding's owner (LexicalConsts read_keys), so a hit is what
        # mrb_const_get returns; a miss runs it.
        return "  #{RegName[d]} = bc2cpp_cdef_mget_#{const_drop_read(name)}(M, #{RegName[d]});\n"
      end
      if immutable_constant?(name) && constant_scope_register?(irep, idx, d - reg_offset)
        # CONST_BINDING_CACHE: a binding in the receiver's own table is the one mrb_const_get returns, and an
        # immutable one never changes; the receiver came from a constant that is never rebound, so it stays alive.
        return "  #{RegName[d]} = bc2cpp_mcnst_#{const_member_slot(name)}(M, #{RegName[d]});\n"
      end

      "  #{RegName[d]} = mrb_const_get(M, #{RegName[d]}, mrb_intern_cstr(M, \"#{name}\"));\n"
    when :HASH
      # "HASH R2 22": N key/value pairs from Rd, result into Rd (vm.c OP_HASH). All
      # pair registers are read before Rd is written.
      d = insn.reg.to_i
      n = insn.uint_operand.to_i
      out = String.new
      out << "  {\n"
      out << "    mrb_value h = mrb_hash_new_capa(M, #{n});\n"
      n.times { |i| out << "    mrb_hash_set(M, h, #{RegName[d + 2 * i]}, #{RegName[d + 2 * i + 1]});\n" }
      out << "    #{RegName[d]} = h;\n"
      out << "  }\n"
      out
    when :HASHCAT
      # "HASHCAT R3": merge the Hash in R(a+1) into the Hash in R(a), as vm.c OP_HASHCAT does: check that R[a] is a
      # Hash, then mrb_hash_merge, which converts R[a+1] itself. Builds the Hash of `f(**h)` and `{**h, k: v}`.
      d = insn.reg.to_i
      "  mrb_ensure_hash_type(M, #{RegName[d]});\n  mrb_hash_merge(M, #{RegName[d]}, #{RegName[d + 1]});\n"
    when :HASHADD
      # "HASHADD R3 2": store the N key/value pairs from R(d+1) into the Hash in Rd, as vm.c OP_HASHADD does: check
      # that Rd is a Hash, then mrb_hash_set per pair in order. Builds the literal part of `{**h, k: v}`.
      d = insn.reg.to_i
      n = insn.uint_operand.to_i
      out = String.new
      out << "  mrb_ensure_hash_type(M, #{RegName[d]});\n"
      n.times { |i| out << "  mrb_hash_set(M, #{RegName[d]}, #{RegName[d + 1 + 2 * i]}, #{RegName[d + 2 + 2 * i]});\n" }
      out
    when :ARRAY
      # "ARRAY R3 2": N registers from Rd into a new Array in Rd (vm.c
      # `mrb_ary_new_from_values(mrb, b, &regs[a])`). The registers are separate C++
      # locals, not contiguous, so they are copied into a C array first; all are
      # read before Rd is written. This is codegen_array's no-splat path; splats
      # use ARYCAT/ARYPUSH/ARYSPLAT.
      # ARRAY2_OPERAND_FORM: OP_ARRAY2 disassembles under the same mnemonic with a
      # source register, `ARRAY Rd Rs N` ("ARRAY\tR%d\tR%d\t%d", codedump.c): Rd =
      # [Rs .. Rs+N-1], emitted for `local = [literal]`. The 2-operand regex does
      # not match it, and treating N as 0 compiled it to an empty Array; it is
      # handled explicitly.
      d = insn.reg.to_i
      three = insn.src_and_literal
      src = three ? three[0].to_i : d
      n = three ? three[1].to_i : insn.uint_operand.to_i
      if n.zero?
        "  #{RegName[d]} = mrb_ary_new(M);\n"
      else
        out = String.new
        out << "  {\n"
        out << "    mrb_value elems[] = { #{(0...n).map { |i| "#{RegName[src + i]}" }.join(', ')} };\n"
        out << "    #{RegName[d]} = mrb_ary_new_from_values(M, #{n}, elems);\n"
        out << "  }\n"
        out
      end
    when :ARYPUSH
      # "ARYPUSH R3 2": push Ra+1..Ra+N onto the Array in Ra (vm.c
      # `mrb_ensure_array_type(mrb, regs[a]); for (...) mrb_ary_push(...)`). Ra is
      # always an Array here: codegen.c emits OP_ARYPUSH only in gen_values and
      # codegen_array, each after an OP_ARRAY wrote that register, so the ensure is
      # a no-op and plain mrb_ary_push calls suffice.
      d = insn.reg.to_i
      n = insn.uint_operand.to_i
      out = String.new
      n.times { |i| out << "  mrb_ary_push(M, #{RegName[d]}, #{RegName[d + i + 1]});\n" }
      out
    when :ARYCAT
      # "ARYCAT R3 (R4)" (codedump.c `"ARYCAT\tR%d\t(R%d)"`). vm.c OP_ARYCAT:
      #   mrb_value splat = mrb_ary_splat(mrb, regs[a+1]);
      #   if (mrb_nil_p(regs[a])) regs[a] = splat;
      #   else { mrb_ensure_array_type(mrb, regs[a]); mrb_ary_concat(mrb, regs[a], splat); }
      # ARYCAT_NIL_START_SUPPORT: R[a] can be nil: `bar(*list, *list2)` compiles to
      # `LOADNIL R5` then `ARYCAT R5 (R6)`, so the nil branch is reproduced. A
      # non-nil R[a] always came from ARRAY or ARYCAT, so ensure_array_type is a
      # no-op. R[a+1] can be anything, so mrb_ary_splat is really called.
      d = insn.reg
      s = insn.paren_reg
      <<~CPP
        {
          mrb_value bc2cpp_arycat_splat = mrb_ary_splat(M, #{RegName[s]});
          if (mrb_nil_p(#{RegName[d]})) {
            #{RegName[d]} = bc2cpp_arycat_splat;
          } else {
            mrb_ary_concat(M, #{RegName[d]}, bc2cpp_arycat_splat);
          }
        }
      CPP
    when :AREF
      # "AREF R2 R6 0 ; R2:x": R[a] = R[b][c] with an immediate c (vm.c): for a
      # non-Array, index 0 yields R[b] itself and others nil; for an Array,
      # mrb_ary_ref. This is `x, y, w, h = some_call(...)` destructuring.
      d, s = insn.regs.first(2)
      c = insn.src_and_literal&.last
      fixed_tuple_aref(irep, idx, d, s, c, reg_offset) ||
        "  #{RegName[d]} = mrb_array_p(#{RegName[s]}) ? bc2cpp_ary_entry(M, #{RegName[s]}, #{c}) : (#{c} == 0 ? #{RegName[s]} : mrb_nil_value());\n"
    when :GETIDX
      # "GETIDX R2 (R3)": R[a] = R[a][R[a+1]] with a register index (vm.c).
      # Mirrors vm.c's fast paths: Array with an Integer index (mrb_ary_ref), Hash
      # (mrb_hash_get), String with an Integer/String/Range index; anything else
      # calls the real `[]`. The fast paths require the exact base class, as vm.c
      # does, so subclass/singleton `[]` overrides keep Ruby dispatch. r<d> is read
      # by every branch before any write.
      # GETIDX_STRING_AREF: the String arm calls `mrb_str_aref(mrb, str, idx,
      # mrb_undef_value())` (no length; codegen.c only emits GETIDX for one-argument
      # `[]`), with vm.c's index-type gate (INTEGER/STRING/RANGE). mrb_str_aref is
      # declared `extern "C"` in the prologue.
      # GETIDX_STATIC_RECEIVER_SUPPORT: when static_indexable_class proves Array or
      # Hash, emit one guarded fast path instead of the four-way gate; a wrong hint
      # still falls back to `[]`, and subclasses use Ruby dispatch. A Hash needs no
      # index-type check; an Array still needs mrb_integer_p (bc2cpp_ary_entry only
      # takes a fixnum).
      d, s = insn.regs.first(2)
      note_unguarded_index(irep, idx, insn, unshift_proof_reg(d, reg_offset), '[]')
      check_lcf_array1d_key(irep, idx, insn, unshift_proof_reg(d, reg_offset), owner_def)
      exact = index_exact_class(irep, idx, unshift_proof_reg(d, reg_offset))
      index_class = exact || static_indexable_class(irep, idx, unshift_proof_reg(d, reg_offset), owner_def)
      case index_class
      when 'Array'
        array_test = exact ? '' : "mrb_array_p(#{RegName[d]}) && mrb_obj_ptr(#{RegName[d]})->c == M->array_class && "
        if exact && proven_index_operand?(irep, idx, unshift_proof_reg(s, reg_offset), owner_def)
          "#{INDEX_EXACT_NOTE}#{PROVEN_INDEX_NOTE}#{RegName[d]} = bc2cpp_ary_entry(M, #{RegName[d]}, mrb_integer(#{RegName[s]}));\n"
        else
          # INTEGER_TAG_ELSE: an exact Array receiver's non-fixnum key runs the Array body directly.
          # UNSIGNED_INDEX: the arm tests the fixnum tag only; a heap Integer key takes the else, which is `[]` itself.
          direct = integer_tag_else_array_call('[]', exact, "#{RegName[d]}", ["#{RegName[s]}"])
          by_name = direct ? "#{RegName[d]} = #{direct};" : index_else_statement(d, s)
          <<~CPP
            #{exact ? INDEX_EXACT_NOTE : ''}if (#{array_test}mrb_fixnum_p(r#{s})) {
              #{RegName[d]} = bc2cpp_ary_entry(M, #{RegName[d]}, mrb_fixnum(#{RegName[s]}));
            } else {
              #{by_name}
            }
          CPP
        end
      when 'Hash'
        if exact
          "#{INDEX_EXACT_NOTE}#{RegName[d]} = mrb_hash_get(M, #{RegName[d]}, #{RegName[s]});\n"
        else
          <<~CPP
            if (mrb_hash_p(#{RegName[d]}) && mrb_obj_ptr(#{RegName[d]})->c == M->hash_class) {
              #{RegName[d]} = mrb_hash_get(M, #{RegName[d]}, #{RegName[s]});
            } else {
              #{index_else_statement(d, s)}
            }
          CPP
        end
      else
        # STRUCT_INDEX_CACHE (see compile_struct_literal_index_read); a miss is "".
        struct_read = compile_struct_literal_index_read(irep, idx, s, d)
        fallback = outlined_getidx_code(d, s, struct_read)
        unless fallback
          # INDEX_CHAIN: send the untyped `x[i]` fallback through the exact-class chain
          # (compile_poly_small_n), so program-defined `#[]` (Game::Variables,
          # LCF::Array1D, ...) is called directly; nil keeps the funcall.
          tail = compile_poly_dispatch('[]', d.to_i, "#{RegName[d]}", ["#{RegName[s]}"], 1)
          tail = tail ? tail.gsub(/^/, '  ').lstrip : "#{RegName[d]} = mrb_funcall(M, #{RegName[d]}, \"[]\", 1, #{RegName[s]});"
          fallback = <<~CPP
            if (mrb_array_p(#{RegName[d]}) && mrb_obj_ptr(#{RegName[d]})->c == M->array_class && mrb_integer_p(#{RegName[s]})) {
              #{RegName[d]} = bc2cpp_ary_entry(M, #{RegName[d]}, mrb_integer(#{RegName[s]}));
            } else if (mrb_hash_p(#{RegName[d]}) && mrb_obj_ptr(#{RegName[d]})->c == M->hash_class) {
              #{RegName[d]} = mrb_hash_get(M, #{RegName[d]}, #{RegName[s]});
            } else if (mrb_string_p(#{RegName[d]}) && mrb_obj_ptr(#{RegName[d]})->c == M->string_class &&
                       (mrb_integer_p(#{RegName[s]}) || mrb_string_p(#{RegName[s]}) || mrb_range_p(#{RegName[s]}))) {
              #{RegName[d]} = mrb_str_aref(M, #{RegName[d]}, #{RegName[s]}, mrb_undef_value());
            } #{struct_read}else {
              #{tail}
            }
          CPP
        end
        typed = compile_typed_index_send(irep, idx, owner_def, d, d, "#{RegName[s]}", reg_offset, index_class, fallback)
        generic = typed || fallback
        integer_bit_aref_site(irep, idx, unshift_proof_reg(d, reg_offset), owner_def, d, s, generic) || generic
      end
    when :GETIDX0
      # "GETIDX0 R7 R4[0]": R[a] = R[b][0] (vm.c), separate dest/source registers
      # and no index register. Same exact-class Array/Hash fast paths as GETIDX,
      # else a real `[]` send with 0, as vm.c's getidx0_fallback.
      # GETIDX_STATIC_RECEIVER_SUPPORT applies to `s`, the receiver here.
      d, s = insn.regs.first(2)
      exact = index_exact_class(irep, idx, unshift_proof_reg(s, reg_offset))
      index_class = exact || static_indexable_class(irep, idx, unshift_proof_reg(s, reg_offset), owner_def)
      case index_class
      when 'Array'
        if exact
          "#{INDEX_EXACT_NOTE}#{RegName[d]} = bc2cpp_ary_entry(M, #{RegName[s]}, 0);\n"
        else
          <<~CPP
            if (mrb_array_p(#{RegName[s]}) && mrb_obj_ptr(#{RegName[s]})->c == M->array_class) {
              #{RegName[d]} = bc2cpp_ary_entry(M, #{RegName[s]}, 0);
            } else {
              #{index0_else_statement(d, s)}
            }
          CPP
        end
      when 'Hash'
        if exact
          "#{INDEX_EXACT_NOTE}#{RegName[d]} = mrb_hash_get(M, #{RegName[s]}, mrb_fixnum_value(0));\n"
        else
          <<~CPP
            if (mrb_hash_p(#{RegName[s]}) && mrb_obj_ptr(#{RegName[s]})->c == M->hash_class) {
              #{RegName[d]} = mrb_hash_get(M, #{RegName[s]}, mrb_fixnum_value(0));
            } else {
              #{index0_else_statement(d, s)}
            }
          CPP
        end
      else
        # OUTLINED_INDEX_OPS: the Array/Hash/funcall chain is bc2cpp_getidx0.
        fallback = outlined_index_call('getidx0', "#{RegName[d]}", "#{RegName[s]}")
        typed = compile_typed_index_send(irep, idx, owner_def, d, s, 'mrb_fixnum_value(0)', reg_offset,
                                         index_class, fallback)
        typed || fallback
      end
    when :SETIDX
      # "SETIDX R4 (R5) (R6)": R[a][R[a+1]] = R[a+2], then R[a] = R[a+2] on the fast
      # Array/Hash paths (vm.c; `arr[i] = v` evaluates to v). Otherwise (including
      # container subclasses) a real `[]=` send, whose return value is kept, as in
      # vm.c's setidx_fallback.
      # GETIDX_STATIC_RECEIVER_SUPPORT as for GETIDX. The index register is named
      # `idx_reg`: `idx` would shadow compile_insn's instruction position, which
      # static_indexable_class needs.
      d, idx_reg, val = insn.regs.first(3)
      note_unguarded_index(irep, idx, insn, unshift_proof_reg(d, reg_offset), '[]=')
      exact = index_exact_class(irep, idx, unshift_proof_reg(d, reg_offset))
      index_class = exact || static_indexable_class(irep, idx, unshift_proof_reg(d, reg_offset), owner_def)
      case index_class
      when 'Array'
        array_test = exact ? '' : "mrb_array_p(#{RegName[d]}) && mrb_obj_ptr(#{RegName[d]})->c == M->array_class && "
        if exact && proven_index_operand?(irep, idx, unshift_proof_reg(idx_reg, reg_offset), owner_def)
          "#{INDEX_EXACT_NOTE}#{PROVEN_INDEX_NOTE}bc2cpp_ary_set(M, #{RegName[d]}, mrb_integer(#{RegName[idx_reg]}), #{RegName[val]});\n  #{RegName[d]} = #{RegName[val]};\n"
        else
          <<~CPP
            #{exact ? INDEX_EXACT_NOTE : ''}if (#{array_test}mrb_integer_p(r#{idx_reg})) {
              bc2cpp_ary_set(M, #{RegName[d]}, mrb_integer(#{RegName[idx_reg]}), #{RegName[val]});
              #{RegName[d]} = #{RegName[val]};
            } else {
              #{integer_tag_else_by_name_set(exact, d, idx_reg, val)}
            }
          CPP
        end
      when 'Hash'
        if exact
          "#{INDEX_EXACT_NOTE}bc2cpp_hash_aset(M, #{RegName[d]}, #{RegName[idx_reg]}, #{RegName[val]});\n  #{RegName[d]} = #{RegName[val]};\n"
        else
          <<~CPP
            if (mrb_hash_p(#{RegName[d]}) && mrb_obj_ptr(#{RegName[d]})->c == M->hash_class) {
              bc2cpp_hash_aset(M, #{RegName[d]}, #{RegName[idx_reg]}, #{RegName[val]});
              #{RegName[d]} = #{RegName[val]};
            } else {
              #{index_set_else_statement(d, idx_reg, val)}
            }
          CPP
        end
      else
        # OUTLINED_INDEX_OPS: the Array/Hash/funcall chain is bc2cpp_setidx.
        fallback = outlined_index_call('setidx', "#{RegName[d]}", "#{RegName[d]}", "#{RegName[idx_reg]}", "#{RegName[val]}")
        typed = compile_typed_index_write(irep, idx, owner_def, d, idx_reg, val, reg_offset, index_class, fallback)
        typed || fallback
      end
    when :GETGV
      # "GETGV R4 $stderr": R[a] = mrb_gv_get (vm.c); the symbol already includes the
      # `$`.
      d = insn.reg
      name = insn.global_name
      "  #{RegName[d]} = mrb_gv_get(M, mrb_intern_cstr(M, \"#{name}\"));\n"
    when :SETGV
      # "SETGV $stderr R4": operands are reversed relative to GETGV (codedump.c
      # `"SETGV\t\t%s\tR%d"`), so both are matched unanchored (one `$` token, one
      # register). vm.c: `mrb_gv_set(mrb, irep->syms[b], regs[a])`.
      s = insn.regs.first
      name = insn.global_name
      "  bc2cpp_gv_set(M, mrb_intern_cstr(M, \"#{name}\"), #{RegName[s]});\n"
    when :SETCONST
      # vm.c OP_SETCONST: mrb_const_set on MRB_PROC_TARGET_CLASS(ci->proc), the class the body defines (Object when none).
      # A constant write is only legal in a class body, so the owner is that body's class; it is named by the same
      # cached class pointer the send path uses (owner_class_ptr_expr). Nothing is known about the owner: the
      # #error keeps the build from silently writing to the wrong class.
      name = insn.const_name
      if name.nil? || owner_def.nil? || owner_def.owner.nil?
        "  #error SETCONST: the target class is unknown here\n"
      elsif self.class.const_def_elide&.elide?(name)
        # CONST_DEF_ELIDE: nothing can observe this binding (see ConstDefElide); the value register stays written.
        "  /* CONST_DEF_ELIDE #{name} */\n"
      elsif const_drop?(name)
        # CONST_BINDING_DROP: see tools/bc2cpp/const_binding_drop.rb.
        const_drop_set(name, owner_def.owner, RegName[insn.regs.last])
      else
        "  mrb_const_set(M, mrb_obj_value(#{owner_class_ptr_expr(owner_def.owner)}), mrb_intern_cstr(M, \"#{name}\"), #{RegName[insn.regs.last]});\n"
      end
    when :STOP
      ''
    when :NOP
      # "NOP": vm.c does nothing. mrbc places it after a while loop's entry JMPNOT.
      ''
    when :ADDILV
      # "ADDILV Rd Rb N ; Rd:name": vm.c OP_MATHILV(add) updates regs[a] in place
      # (`b` is never touched), falling back to `+` for non-Integers, like ADDI.
      # The immediate is the third operand (`^R\d+\s+R\d+\s+(-?\d+)`): `a`
      # is a named local, so a trailing "; Rd:name" comment is normal and
      # `.split.last` would pick it up.
      d = insn.reg
      lit = insn.src_and_literal&.last
      fits = lit.is_a?(Integer) && fixnum_step_fits?(irep, idx, :ADD, unshift_proof_reg(d, reg_offset), lit, owner_def)
      # FIXNUM_OPERAND_PROOF: as ADDI; rarely provable (a loop back-edge sits
      # between the write and this use).
      if proven_fixnum_operand?(irep, idx, unshift_proof_reg(d, reg_offset), owner_def)
        "#{FIXNUM_PROOF_NOTE}  #{fixnum_exact_tier('+', d, lit, fits: fits)}\n"
      elsif integer_operand_pair?('+', d, nil, irep, idx, owner_def, reg_offset)
        integer_arith_tier('+', d, "mrb_fixnum_value(#{lit})", "mrb_fixnum_p(#{RegName[d]})", fits: fits)
      else
        fallback = compile_operator_fallback('+', d, nil, "mrb_fixnum_value(#{lit})", irep, idx, owner_def, reg_offset)
        integer_arm = if heap_integer_arm?('+', fallback, d)
                        "} else if (mrb_integer_p(#{RegName[d]})) {\n  #{RegName[d]} = mrb_num_add(M, #{RegName[d]}, mrb_fixnum_value(#{lit}));\n"
                      else
                        ''
                      end
        <<~CPP
          if (#{BranchHints.likely("mrb_fixnum_p(#{RegName[d]})")}) {
            #{fixnum_exact_tier('+', d, lit, fits: fits)}
          #{integer_arm}} else {
            #{fallback}
          }
        CPP
      end
    when :SUBILV
      # OP_SUBILV: ADDILV's sibling (same shape, same extraction), e.g. `new_level -=
      # 1 while ...`.
      d = insn.reg
      lit = insn.src_and_literal&.last
      fits = lit.is_a?(Integer) && fixnum_step_fits?(irep, idx, :SUB, unshift_proof_reg(d, reg_offset), lit, owner_def)
      if proven_fixnum_operand?(irep, idx, unshift_proof_reg(d, reg_offset), owner_def)
        "#{FIXNUM_PROOF_NOTE}  #{fixnum_exact_tier('-', d, lit, fits: fits)}\n"
      elsif integer_operand_pair?('-', d, nil, irep, idx, owner_def, reg_offset)
        integer_arith_tier('-', d, "mrb_fixnum_value(#{lit})", "mrb_fixnum_p(#{RegName[d]})", fits: fits)
      else
        fallback = compile_operator_fallback('-', d, nil, "mrb_fixnum_value(#{lit})", irep, idx, owner_def, reg_offset)
        integer_arm = if heap_integer_arm?('-', fallback, d)
                        "} else if (mrb_integer_p(#{RegName[d]})) {\n  #{RegName[d]} = mrb_num_sub(M, #{RegName[d]}, mrb_fixnum_value(#{lit}));\n"
                      else
                        ''
                      end
        <<~CPP
          if (#{BranchHints.likely("mrb_fixnum_p(#{RegName[d]})")}) {
            #{fixnum_exact_tier('-', d, lit, fits: fits)}
          #{integer_arm}} else {
            #{fallback}
          }
        CPP
      end
    when :RANGE_INC
      # "RANGE_INC Ra": R[a] = mrb_range_new(mrb, regs[a], regs[a+1], FALSE) (vm.c);
      # both operands are read before r<a> is written.
      d = insn.reg.to_i
      "  #{RegName[d]} = mrb_range_new(M, #{RegName[d]}, #{RegName[d + 1]}, FALSE);\n"
    when :RANGE_EXC
      # OP_RANGE_EXC: RANGE_INC with exclude_end TRUE (`a...b`).
      d = insn.reg.to_i
      "  #{RegName[d]} = mrb_range_new(M, #{RegName[d]}, #{RegName[d + 1]}, TRUE);\n"
    when :RETURN_BLK
      # "RETURN_BLK Ra": vm.c starts with `if (!MRB_PROC_ENV_P(ci->proc) ||
      # MRB_PROC_STRICT_P(ci->proc)) goto NORMAL_RETURN;`. Reached from:
      # (1) a def body (always strict, @block_fallback_active false): e.g. an early
      #     `return` inside a `while` loop; a plain `return`.
      # (2) a LAMBDA_FALLBACK body (a lambda proc is strict): a plain `return`.
      # (3) EXCEPTION_RETURN_SUPPORT: a BLOCK_FALLBACK body (@block_fallback_active
      #     true), where `return` exits the whole enclosing method:
      #     `throw bc2cpp_method_return{...}`, caught by compile_method's top-level
      #     try/catch (needs_return_catch). The per-call-site
      #     `catch (bc2cpp_block_break&)` cannot match it (exact C++ catch types).
      #     BLOCK_SEMANTICS: the method's token comes from this block's env, and a
      #     strict proc (Kernel#lambda) only returns from itself.
      r = insn.no_operands? ? '0' : insn.reg
      if @block_fallback_active && @block_ret_slot
        "  if (bc2cpp_proc_strict_p(M)) throw bc2cpp_proc_exit{#{RegName[r]}};\n" \
          "  bc2cpp_return_from_block(M, #{RegName[r]}, mrb_proc_cfunc_env_get(M, #{@block_ret_slot}));\n"
      elsif @block_fallback_active
        "  #error RETURN_BLK in a block whose env carries no method token\n"
      else
        "  return #{RegName[r]};\n"
      end
    when :BREAK
      # "BREAK Ra": vm.c starts with `if (MRB_PROC_STRICT_P(ci->proc)) goto
      # NORMAL_RETURN;`. Reached from:
      # (1) a LAMBDA_FALLBACK body (strict): a plain `return`.
      # (2) EXCEPTION_BREAK_SUPPORT: a BLOCK_FALLBACK body, where a non-strict break
      #     unwinds to the SENDB call site, past mrb_funcall_with_block: `throw`,
      #     caught by emit_block_fallback_glue's `catch (bc2cpp_block_break&)`.
      #     BLOCK_SEMANTICS: unwinds only to the call site that built this proc
      #     (its token, from this block's env) and only while that site is live.
      r = insn.no_operands? ? '0' : insn.reg
      if @block_fallback_active && @block_brk_slot
        "  if (bc2cpp_proc_strict_p(M)) throw bc2cpp_proc_exit{#{RegName[r]}};\n" \
          "  bc2cpp_break(M, #{RegName[r]}, mrb_proc_cfunc_env_get(M, #{@block_brk_slot}));\n"
      elsif @block_fallback_active
        "  #error BREAK in a block whose env carries no call site token\n"
      else
        "  return #{RegName[r]};\n"
      end
    when :EXCEPT
      # STEP_HANDLERS: a handler's entry captures the exception the fiber/step put in M->exc (nil when the protected region
      # was left normally and execution fell into the ensure body).
      if @resumable&.handlers
        "  #{RegName[insn.reg]} = M->exc ? mrb_obj_value(M->exc) : mrb_nil_value();\n  M->exc = nullptr;\n"
      else
        "  #error unhandled opcode EXCEPT -- not in this prototype's supported subset\n"
      end
    when :RESCUE
      # "RESCUE Ra Rb": vm.c `R[b] = R[a].isa?(R[b])`. Ra holds the exception (only
      # RESCUE_SUPPORT's glue produces one) and Rb the class from the preceding
      # GETCONST/GETMCNST chain, so this is correct wherever it appears; not gated on
      # the recognizer (unlike EXCEPT).
      d, s = insn.regs
      # A step's break/return/throw unwinding travels as an exception object no `rescue` clause matches.
      unwind = @resumable ? "!bc2cpp_unwind_p(M, #{RegName[d]}) && " : ''
      "  #{RegName[s]} = mrb_bool_value(#{unwind}mrb_obj_is_kind_of(M, #{RegName[d]}, mrb_class_ptr(#{RegName[s]})));\n"
    when :RAISEIF
      # "RAISEIF Ra": re-raise Ra unless nil. In a recognized rescue it is reached
      # only on the non-matching path with the exception in Ra. vm.c's mrb_break_p
      # branch (a break unwinding through a block) does not apply: the leaf ireps
      # compiled here are def bodies, so Ra is nil or an exception.
      ra = insn.reg
      # STEP_EXIT_JUMPS: in a step with an ensure handler the register may hold a parked return/break/jump.
      if step_ensure_handlers? && step_with_handlers?(irep)
        step_raiseif_code(insn)
      else
        "  if (!mrb_nil_p(#{RegName[ra]})) { mrb_exc_raise(M, #{RegName[ra]}); }\n"
      end
    when :SUPER
      # "SUPER Ra n=N": vm.c looks up ci->mid one level above the current class, with
      # self as receiver and N args in R(a+1)..R(a+N), plus one register forwarding
      # the current block. super_target calls the target with NO block (correct
      # only where SUPER_NO_CALLER_BLOCK proves no caller passes one);
      # module_super_call resolves the same call through an included module and
      # forwards this frame's block, as OP_SUPER does.
       target_def = super_target(owner_def)
       d_reg = insn.reg
       n = insn.plain_fixed_argc? ? insn.argc : nil
       site_marker = irep ? initializer_site_marker(irep, idx) : ''
       zsuper_plan = reg_offset.zero? ? zsuper_forward_plan(owner_def, irep, idx) : nil
       zsuper_lookup = reg_offset.zero? && zsuper_plan.nil? ? zsuper_lookup_plan(owner_def, irep, idx) : nil
       # BLOCK_ZSUPER: a bare `super` in a block body, with the method's parameters read through the upvars.
       zsuper_lookup ||= reg_offset.zero? && zsuper_plan.nil? ? block_zsuper_plan(owner_def, irep, idx) : nil
       super_code = if target_def && d_reg && n && super_arity_ok?(target_def, n)
         note_super_site(:direct, owner_def, irep, idx)
         args = (1..n.to_i).map { |i| "#{RegName[d_reg.to_i + i]}" }
         # An optional target's `_impl` takes every optional and the given count (direct_call_args pads them).
         impl = "#{cpp_name(target_def.owner, target_def.name)}_impl"
         args, = direct_call_args(target_def, args, impl)
         direct = target_def.name == 'initialize' && idx ? "  // INITIALIZER_DIRECT #{irep.label}:#{idx} #{target_def.owner}\n" : ''
         "#{direct}#{super_direct_marker(irep, idx)}  #{RegName[d_reg]} = #{impl}(M, self#{args.map { |x| ", #{x}" }.join});\n"
       elsif zsuper_plan && d_reg
         note_super_site(:zsuper_forward, owner_def, irep, idx)
         direct = zsuper_plan[:target_def].name == 'initialize' && idx ? "  // INITIALIZER_DIRECT #{irep.label}:#{idx} #{zsuper_plan[:target_def].owner}\n" : ''
         direct + super_direct_marker(irep, idx) + compile_zsuper_forward(zsuper_plan, d_reg)
       elsif zsuper_lookup && d_reg
         note_super_site(:zsuper_lookup, owner_def, irep, idx)
         compile_zsuper_lookup(zsuper_lookup, d_reg)
       elsif (call = d_reg && native_exception_initialize(owner_def, irep, d_reg, n))
         call
       elsif (call = d_reg && module_super_call(owner_def, irep, d_reg, n))
         note_super_site(:module, owner_def, irep, idx)
         call
       elsif (call = d_reg && super_lookup_call(owner_def, irep, idx, d_reg, n))
         note_super_site(:by_name, owner_def, irep, idx)
         call
       elsif (call = d_reg && super_splat_call(owner_def, irep, idx, d_reg))
         note_super_site(:splat, owner_def, irep, idx)
         call
       elsif (call = d_reg && super_block_register_call(owner_def, d_reg, n, irep, idx))
         note_super_site(:block_register, owner_def, irep, idx)
         call
       else
         note_super_site(:unhandled, owner_def, irep, idx)
         "  #error unhandled opcode SUPER -- not in this prototype's supported subset\n"
       end
       super_code.is_a?(String) ? site_marker + super_code : super_code
     when :ARGARY
      # The array this ARGARY builds is only read by the next `SUPER ... n=*` (both plans check the adjacency and
      # registers), and both translations use the original registers instead, so it is not built. OP_ARGARY has
      # no other observable effect. Any other ARGARY keeps `#error`.
      if reg_offset.zero? && zsuper_forward_plan(owner_def, irep, idx)
        # ZSUPER_GENERAL_SUPPORT: the SUPER arm calls the superclass `_impl` with the original registers.
        "  // #{insn.raw.strip} (zsuper argument array not built -- forwarded to the superclass _impl below)\n"
      elsif reg_offset.zero? && (zsuper_lookup_plan(owner_def, irep, idx) || block_zsuper_plan(owner_def, irep, idx))
        # ZSUPER_LOOKUP: the SUPER arm builds the same list for the looked-up method (BLOCK_ZSUPER: from the upvars).
        "  // #{insn.raw.strip} (zsuper argument array built by the SUPER below)\n"
      else
        "  #error unhandled opcode ARGARY -- not in this prototype's supported subset\n"
      end
    else
      "  #error unhandled opcode #{insn.op} -- not in this prototype's supported subset\n"
    end
  end

  # EQ/LT/LE/GT/GE share vm.c OP_CMP: Integer/Integer (and, with floats,
  # Integer/Float, Float/Integer, Float/Float) compare natively. For EQ's other
  # shapes the fallback keeps mrb_equal's mrb_obj_eq identity shortcut before
  # dispatching `==`, so `x == x` stays true even with an overridden `==`.
  # FIXNUM_OPERAND_PROOF: when both operands prove, only the native comparison
  # is emitted (the same value the fast path computes).
  def compile_cmp(insn, irep = nil, idx = nil, owner_def = nil, reg_offset = 0)
    op = insn.op
    sym = { :EQ => '==', :LT => '<', :LE => '<=', :GT => '>', :GE => '>=' }.fetch(op)
    d = insn.reg
    s = insn.paren_reg
    if proven_fixnum_pair?(irep, idx, unshift_proof_reg(d, reg_offset), unshift_proof_reg(s, reg_offset), owner_def)
      return "#{FIXNUM_PROOF_NOTE}  #{RegName[d]} = mrb_bool_value(#{TaggedFixnum.compare("#{RegName[d]}", sym, "#{RegName[s]}")});\n"
    end
    if op == :EQ && (identity = literal_eq_identity(irep, idx, d, s, owner_def, reg_offset))
      return identity
    end
    integer_pair = integer_operand_pair?(sym, d, s, irep, idx, owner_def, reg_offset)
    return integer_compare_tier(sym, d, s) if integer_pair && op != :EQ

    # OP_CMP's MRB_TT_INTEGER is the full Integer tag, and with floats all three
    # Integer/Float pairs compare natively; the tag checks come before
    # mrb_integer/mrb_float, which are only valid for matching tags.
    # EQ: OP_EQ's identity shortcut runs before OP_CMP; keep that order (NaN,
    # symbols), with numeric comparison only after identity fails. MRB_NO_FLOAT
    # builds compile out the float arms.
    # Non-numeric operands use a real send; route it through compile_send's
    # MONO/TYPED resolver so compiled operator methods are called directly. For
    # EQ the generated chain below already handles String/Symbol, so its fallback
    # must not repeat the registered-expression switch.
    if op == :EQ && eqq_literal_devirt_safe?
      # CLOSED_WORLD_EQUALITY: with no Ruby == override, mrb_equal is the VM's
      # own equality helper. It keeps native class-specific equality behavior
      # while avoiding a generated Ruby-send fallback for unmatched receiver tags.
      fallback = "#{RegName[d]} = mrb_bool_value(mrb_equal(M, #{RegName[d]}, #{RegName[s]}));\n"
    else
      @suppress_native_expression_send = sym if op == :EQ
      begin
        fallback = compile_operator_fallback(sym, d, s, nil, irep, idx, owner_def, reg_offset)
      ensure
        @suppress_native_expression_send = nil
      end
    end
    # String/Symbol `==` use their registered C bodies; Integer's other numeric
    # forms and unmatched tags keep mruby's mrb_equal semantics in the fallback.
    plain_fallback = fallback
    fallback = generated_eq_dispatch(d, s, fallback) || fallback if op == :EQ

    integer_accessor = "mrb_integer(#{RegName[d]}) #{sym} mrb_integer(#{RegName[s]})"
    no_float_accessor = "mrb_fixnum(#{RegName[d]}) #{sym} mrb_fixnum(#{RegName[s]})"
    # EQ meets every type, so only the ordering operators hint their Integer pair.
    pair = "mrb_integer_p(#{RegName[d]}) && mrb_integer_p(#{RegName[s]})"
    pair = BranchHints.likely(pair) unless op == :EQ
    # TAGGED_FIXNUM: two Fixnums compare on their boxed words, ahead of the Integer pair whose tag test also
    # accepts a heap Integer.
    fixnum_pair = TaggedFixnum.pair("#{RegName[d]}", "#{RegName[s]}")
    fixnum_pair = BranchHints.likely(fixnum_pair) unless op == :EQ
    fixnum_arm = "if (#{fixnum_pair}) {\n  #{RegName[d]} = mrb_bool_value(#{TaggedFixnum.compare("#{RegName[d]}", sym, "#{RegName[s]}")});\n} else "
    # CMP_NUM_OUTLINE: the arms below run in the shared helper; the fallback stays here.
    proven_numeric = (op != :EQ && fallback.include?('NUMERIC_OPERAND_PROOF')) ||
                     (op == :EQ && eqq_literal_devirt_safe? && numeric_op_native?('==') &&
                      numeric_operand_mask(irep, idx, unshift_proof_reg(d, reg_offset), owner_def) &&
                      numeric_operand_mask(irep, idx, unshift_proof_reg(s, reg_offset), owner_def))
    return CmpNumOutline.dispatch(fixnum_arm, sym, RegName[d], RegName[d], RegName[s], fallback, proven_numeric: proven_numeric) if CmpNumOutline.on?

    numeric_dispatch = <<~CPP
      #{op == :EQ ? '' : fixnum_arm}if (#{pair}) {
      #ifdef MRB_NO_FLOAT
        #{RegName[d]} = mrb_bool_value(#{no_float_accessor});
      #else
        #{RegName[d]} = mrb_bool_value(#{integer_accessor});
      #endif
      }
      #ifndef MRB_NO_FLOAT
      else if (mrb_integer_p(#{RegName[d]}) && mrb_float_p(#{RegName[s]})) {
        #{RegName[d]} = mrb_bool_value(mrb_integer(#{RegName[d]}) #{sym} mrb_float(#{RegName[s]}));
      } else if (mrb_float_p(#{RegName[d]}) && mrb_integer_p(#{RegName[s]})) {
        #{RegName[d]} = mrb_bool_value(mrb_float(#{RegName[d]}) #{sym} mrb_integer(#{RegName[s]}));
      } else if (mrb_float_p(#{RegName[d]}) && mrb_float_p(#{RegName[s]})) {
        #{RegName[d]} = mrb_bool_value(mrb_float(#{RegName[d]}) #{sym} mrb_float(#{RegName[s]}));
      }
      #endif
      else {
        #{fallback}
      }
    CPP

    if integer_pair
      # INTEGER_OPERAND_PROOF: neither operand is a Symbol or a Float, so only the Integer pair, identity and
      # the fallback (a bigint) remain of OP_EQ.
      <<~CPP
        #{format(INTEGER_PROOF_NOTE, ':==')}
        #{fixnum_arm}if (mrb_integer_p(r#{d}) && mrb_integer_p(r#{s})) {
          #{RegName[d]} = mrb_bool_value(mrb_integer(#{RegName[d]}) == mrb_integer(#{RegName[s]}));
        } else if (mrb_obj_eq(M, #{RegName[d]}, #{RegName[s]})) {
          #{RegName[d]} = mrb_true_value();
        } else {
          #{plain_fallback}
        }
      CPP
    elsif op == :EQ
      # INTEGER_PAIR_EQ: mrb_obj_eq on two Integers is their value equality, so testing the
      # pair ahead of identity gives OP_EQ's answer without the out-of-line mrb_obj_eq call.
      <<~CPP
        #{fixnum_arm}if (mrb_integer_p(r#{d}) && mrb_integer_p(r#{s})) {
          #{RegName[d]} = mrb_bool_value(mrb_integer(#{RegName[d]}) == mrb_integer(#{RegName[s]}));
        } else if (mrb_obj_eq(M, #{RegName[d]}, #{RegName[s]})) {
          #{RegName[d]} = mrb_true_value();
        } else if (mrb_symbol_p(#{RegName[d]})) {
          // OP_EQ: a symbol receiver that is not identical is unequal, no send.
          #{RegName[d]} = mrb_false_value();
        } else {
          // Numeric tag pair handling mirrors the pinned mruby OP_CMP.
          #{numeric_dispatch}
        }
      CPP
    else
      "  // Numeric tag pair handling mirrors the pinned mruby OP_CMP.\n#{numeric_dispatch}"
    end
  end

  # EQ on non-numeric operands used to mrb_funcall whenever identity missed
  # (every false String/Symbol compare). String#== (mrb_str_equal) and Symbol#==
  # (mrb_obj_equal) are single public-API expressions, emitted behind the usual
  # per-class guards; everything else keeps the identity/dispatch fallback. nil
  # when nothing was generated or a Ruby definition/prepend could shadow the
  # built-in (builtin_class_send_safe?).
  def generated_eq_dispatch(d, s, identity_dispatch)
    entries = @native_registered_expressions['==']
    return unless entries && !entries.empty? && entries.all? { |entry| entry[:arity] == 1 }
    return unless builtin_class_send_safe?('==', entries.map { |entry| entry[:owner][:class_name] }.uniq)

    # An if/else-if chain rather than compile_native_registered_expression's
    # switch, which would repeat the fallback (an mrb_funcall site) per class.
    recv = "r#{d}"
    chain = entries.map do |entry|
      owner = entry[:owner]
      guard = CodeGen.type_test(recv, owner[:tag])
      guard += " && mrb_obj_ptr(#{recv})->c == M->#{owner[:field]}" unless IMMEDIATE_NATIVE_CLASSES.include?(owner[:class_name])
      expression = entry[:expression].gsub('recv', recv).gsub('BC2CPP_ARG0', "r#{s}")
      "  if (#{guard}) {\n    r#{d} = #{expression};\n  } else "
    end.join
    "  // == -- generated from native registrations and C method bodies\n#{chain}{\n#{identity_dispatch}  }\n"
  end

  # `text.lines.map { |line| "#{prefix}#{line}" }.join` without a String per line: /^/ matches at the start and after
  # every newline except a final one, where String#lines splits. Empty text has no line to prefix.
  def indent_lines(text, prefix)
    return +'' if text.empty?

    prefix.include?('\\') ? text.gsub(/^/) { prefix } : text.gsub(/^/, prefix)
  end

  # Operator opcodes fall back to a one-argument send; reuse compile_send's
  # MONO/TYPED resolution. ADDI/SUBI pass the immediate as an expression rather
  # than borrowing a possibly live register.
  def compile_operator_fallback(name, dest_reg, arg_reg, arg_expr, irep, idx, owner_def, reg_offset)
    numeric = numeric_operator_fallback(name, dest_reg, arg_reg, arg_expr, irep, idx, owner_def, reg_offset)
    if numeric
      numeric_root_forget(irep, idx) if ENV['BC2CPP_NUMERIC_ROOTS']
      return numeric
    end

    numeric_root_probe(name, dest_reg, arg_reg, irep, idx, owner_def, reg_offset) if ENV['BC2CPP_NUMERIC_ROOTS']
    argument = arg_reg ? "r#{arg_reg}" : arg_expr
    send_insn = Insn.synthetic(:SEND, "R#{dest_reg} :#{name} n=1")
    send = compile_send(send_insn, self_implicit: false, irep: irep,
                        idx: reg_offset.zero? ? idx : nil, owner_def: owner_def,
                        call_receiver: "r#{dest_reg}", call_arguments: [argument])
    indent_lines(send, '  ')
  end

  # A direct super call passes the argument count the target accepts: mandatory positionals, then up to its optionals.
  def super_arity_ok?(target_def, n)
    shape = enter_shape(@ireps.fetch(target_def.irep))
    return true unless shape

    mand, opt = shape
    n.to_i.between?(mand, mand + opt)
  end

  # SUPER_DIRECT: this copy of a `super` calls its target's `_impl`, with no lookup (InitializerTables.super_direct).
  def super_direct_marker(irep, idx)
    irep && idx ? "  // SUPER_DIRECT #{irep.label}:#{idx}\n" : ''
  end

  # BC2CPP_SUPER_LOG=<file>: one line per SUPER site compiled, with the path that took it (SUPER fallback breakdown).
  def note_super_site(kind, owner_def, irep, idx)
    path = ENV['BC2CPP_SUPER_LOG']
    return if path.nil? || path.empty?

    File.write(path, "#{kind}\t#{owner_def&.owner}##{owner_def&.name}\t#{irep&.file}\t#{idx}\n", mode: 'a')
  end
end
