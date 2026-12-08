# frozen_string_literal: true

require 'strscan'
require_relative 'int_box_outline'
require_relative 'branch_hints'
require_relative 'reg_name'
require_relative 'tagged_fixnum'
require_relative 'bytecode_ir'
require_relative 'bytecode_ir_containers'
require_relative 'class_world_gate'
require_relative 'program_class_slots'

# CodeGen: compile_send and const/owner caches.
require_relative 'strict_hints'

class CodeGen
  # InitializerTables::SITE: one marker per emitted copy of a construction site (`new`, an initialize's `super`).
  def initializer_site_marker(irep, index)
    "  // INITIALIZER_SITE #{irep.label}:#{index || '?'}\n"
  end

  # SEND_OPTIONS_HASH: a site's options travel through the prepended compile_send layers as one positional Hash,
  # which callers still write as keywords. A `**kwargs` layer copies it into a new Hash on every call, so the
  # layers take it as `kwargs` and only read it; the keywords are checked once, here.
  def compile_send(insn, kwargs)
    compile_send_site(insn, **kwargs)
  end

  # EXPLICIT_RECEIVER_VISIBILITY: the flag tells the dispatch helpers below (poly_candidates) that this site is an
  # explicit-receiver OP_SEND, which raises for a private or protected method instead of running it.
  def compile_send_site(insn, self_implicit:, **kwargs)
    saved = @explicit_visibility_site
    @explicit_visibility_site = !self_implicit
    # A site re-entered while it compiles (an unrolled splat compiles its send again) is one copy, marked once.
    site = insn.sym == 'new' && kwargs[:irep] ? [kwargs[:irep], kwargs[:idx] || kwargs[:trace_idx]] : nil
    outermost = site && !(@initializer_sites_open ||= []).any? { |open| open[0].equal?(site[0]) && open[1] == site[1] }
    @initializer_sites_open << site if outermost
    code = compile_send_site_body(insn, self_implicit: self_implicit, **kwargs)
    outermost && code.is_a?(String) ? initializer_site_marker(*site) + code : code
  ensure
    @initializer_sites_open.pop if outermost
    @explicit_visibility_site = saved
  end

  def compile_send_site_body(insn, self_implicit:, irep: nil, idx: nil, owner_def: nil,
                             call_receiver: nil, call_arguments: nil, trace_idx: nil, trace_receiver_reg: nil,
                             trace_reg_offset: 0, typed_fallback: nil)
    # ELEMENT_CLASS_SUPPORT: consume the element hint before anything else
    # (including compiles_clean? probes that re-enter compile_method), so no other
    # call site can read it.
    elem_class_hint = @elem_class_hint
    @elem_class_hint = nil
    # CORE_BLOCK_ELEMENT_HINT: a SoftElementHint is used like any element hint but
    # never forced by STRICT_HINTS (its else arm keeps the by-name send).
    elem_hint_soft = elem_class_hint.is_a?(SoftElementHint)
    elem_class_hint = elem_class_hint.klass if elem_hint_soft
    # UNION_ELEMENT_HINT: the candidate is the common ancestor's, and each member is guarded exactly. A member with its
    # own definition of the name answers differently, so the hint is dropped and the call keeps its ordinary dispatch.
    elem_members = nil
    if elem_class_hint.is_a?(AncestorElementHint)
      elem_members = elem_class_hint.members
      elem_class_hint = elem_class_hint.klass
      if (@registry[insn.sym.to_s] || []).any? { |definition| elem_members.include?(definition.owner) && definition.owner != elem_class_hint }
        elem_members = nil
        elem_class_hint = nil
      end
    end
    d = insn.reg
    # The method-name charset must include `?`, `!` and every operator character
    # (`&`, `|`, `^`, `~`, `%`, `@` for `-@`/`+@`). A missing character truncates
    # the name (`key?` -> "key") or yields "" (`flags & x` -> `mrb_funcall(M, r6,
    # "", ...)`): the C++ compiles and links, then raises NoMethodError at runtime,
    # which no `#error` check catches. Keep every copy of this charset in sync.
    name = insn.sym
    # Packed arguments and keyword presence determine the calling convention. SEND0 has no count operand,
    # so its positional count is zero; explicit nk=0 still enters the keyword path.
    if insn.positional_splat? || insn.keyword_arguments?
      # Keyword call site (nk > 0, no splat): try compile_keyword_send before
      # `#error`.
      if !insn.positional_splat? && !insn.keyword_splat? && irep && !idx.nil?
        kw_result = compile_keyword_send(self_implicit: self_implicit, irep: irep, idx: idx,
                                         owner_def: owner_def, name: name, d: d,
                                         n: insn.argc || 0, nk: insn.keyword_argc || 0)
        return kw_result if kw_result
      end
      # SPLAT_UNROLL_SUPPORT: try compile_splat_send (literal Array/Hash) before
      # `#error`; a splatted variable or expression still errors.
      if irep && !idx.nil?
        splat_result = compile_splat_send(insn, self_implicit: self_implicit, irep: irep, idx: idx,
                                          name: name, d: d, owner_def: owner_def)
        return splat_result if splat_result
      end
      # KEYWORD_SPLAT_STATIC: `recv.m(a, **h)` resolves its callee at compile time, as a literal keyword call does
      # (compile_keyword_call), and passes each keyword that callee declares, read from the hash at run time. Only
      # SEND/SSEND: with a block, the block slot follows the keyword slot and the site stays `#error`.
      if insn.keyword_splat? && !insn.positional_splat? && !insn.argc.nil? && %i[SEND SSEND].include?(insn.op) &&
         irep && !idx.nil?
        n = insn.argc
        code = compile_keyword_call(name: name, d: d,
                                    recv: call_receiver || (self_implicit ? 'self' : "#{RegName[d]}"),
                                    n: n, argv: call_arguments || (1..n).map { |k| "#{RegName[d.to_i + k]}" },
                                    kw_names: [], kw_val_exprs: [], self_implicit: self_implicit, owner_def: owner_def,
                                    splat: RegName[insn.reg + 1 + n])
        return code if code
      end
      # KEYWORD_DYNAMIC_SEND: literal keyword pairs no static path resolved keep OP_SEND's by-name send.
      dynamic = keyword_dynamic_send(insn, self_implicit: self_implicit, irep: irep, idx: idx,
                                           call_receiver: call_receiver, call_arguments: call_arguments)
      return dynamic if dynamic

      return "  #error SEND/SSEND :#{name} has a splat and/or keyword argument list (#{insn.argc_text}) -- not in this prototype's supported subset\n"
    end

    n = insn.argc || 0
    recv = call_receiver || (self_implicit ? 'self' : "#{RegName[d]}")
    argv = call_arguments || (1..n).map { |k| "#{RegName[d.to_i + k]}" }
    new_proof_idx = idx || trace_idx
    new_proof_reg = unshift_proof_reg(trace_receiver_reg || d, trace_reg_offset)
    # GUARD_VIOLATION: the original SEND whose own registers the proofs read; an inlined
    # loop body that substitutes its receiver or arguments has none.
    guard_proof_site = call_receiver.nil? && call_arguments.nil? && n <= FUNCALL_ARGC_MAX ? new_proof_idx : nil
    if !self_implicit && guard_proof_site && !@call_block_expr && n.zero?
      numeric_native = numeric_native_direct_code(name, d, recv, irep, guard_proof_site, new_proof_reg, owner_def)
      return numeric_native if numeric_native
    end
    # FREEZE_FOLD: a predicate the receiver's class set or freeze state decides is a constant bool.
    if !self_implicit && guard_proof_site && !@call_block_expr
      freeze_fold = freeze_fold_code(name, d, irep, guard_proof_site, insn, new_proof_reg, owner_def)
      return freeze_fold if freeze_fold
    end
    drawing_proof_idx = idx || trace_idx
    drawing_proof_reg = unshift_proof_reg(trace_receiver_reg || d, trace_reg_offset)
    probe = call_arguments.nil? && owner_set_symbol_probe_code(name, d, recv, argv, irep, drawing_proof_idx, trace_reg_offset)
    return probe if probe

    drawing_enter = irep&.enter
    drawing_mand = drawing_enter ? drawing_enter.enter_fields.first : 0
    drawing_arg_classes = owner_def && @class_annotations[irep&.label]&.args
    drawing_ivar_classes = owner_def && @class_layout[owner_def.owner]

    # EXCEPTION_MESSAGE_DIRECT: the rescue recognizer plus the receiver-fact
    # MOVE-chain proof establishes that `recv` is the caught Exception object.
    # Match error.c's exc_to_s exactly, including nil/non-string messages and
    # the lazy String class assignment; the registry gate excludes Ruby overrides.
    if name == 'message' && n.zero? && !self_implicit && irep && idx &&
       rescued_exception_message_safe? && rescued_exception_receiver?(irep, idx, d)
      return "  // EXCEPTION_MESSAGE_DIRECT: recognized rescued Exception; mirrors error.c exc_to_s.\n" \
             "  {\n" \
             "    mrb_value bc2cpp_exc_message = mrb_exc_ptr(#{recv})->mesg ? " \
             "mrb_obj_value(mrb_exc_ptr(#{recv})->mesg) : mrb_nil_value();\n" \
             "    if (!mrb_string_p(bc2cpp_exc_message)) {\n" \
             "      #{RegName[d]} = mrb_str_new_cstr(M, mrb_obj_classname(M, #{recv}));\n" \
             "    } else {\n" \
             "      struct RObject* bc2cpp_exc_message_obj = mrb_obj_ptr(bc2cpp_exc_message);\n" \
             "      if (!bc2cpp_exc_message_obj->c) bc2cpp_exc_message_obj->c = M->string_class;\n" \
             "      #{RegName[d]} = bc2cpp_exc_message;\n" \
             "    }\n" \
             "  }\n"
    end

    # IO_PUTS_MODEL: the target check stays because `$stderr` is reassigned in
    # the closed world (ErrorReport.install); only the fallback is shared. A literal block
    # keeps the per-site dispatch, the one that carries it.
    if name == 'puts' && !self_implicit && n <= 14 && !@call_block_expr
      direct_argv = argv.empty? ? 'NULL' : "bc2cpp_puts_argv_#{d}"
      args_decl = argv.empty? ? '' : "    mrb_value bc2cpp_puts_argv_#{d}[#{n}] = { #{argv.join(', ')} };\n"
      return "  // IO_PUTS_MODEL: shared bc2cpp_io_puts; exact core IO#puts body, else dispatch by name.\n" \
             "  {\n" \
             "#{args_decl}" \
             "    #{RegName[d]} = bc2cpp_io_puts(M, #{recv}, mrb_intern_lit(M, \"puts\"), #{n}, #{direct_argv}, self);\n" \
             "  }\n"
    end

    implicit_new_target = name == 'new' && self_implicit ? implicit_singleton_self_class(owner_def) : nil
    new_target = if implicit_new_target
                   implicit_new_target
                 elsif name == 'new' && !self_implicit && irep && new_proof_idx
                   trace_new_target(irep, new_proof_idx, new_proof_reg, nil, 0, nil, resolving_new: true,
                                   owner: owner_def&.owner,
                                   class_layout: @class_layout, registry: @registry,
                                   container_constants: @container_constants,
                                   element_annotations: @element_annotations,
                                   known_owners: @known_owners,
                                   capture_hints: @block_hash_capture_hints,
                                   method_return_class: dispatch_return_class, guarded: true)
                 end

    # EQQ_DIRECT: a `===` receiver whose class the bytecode proves (a stable
    # class/module constant, an Integer constant or literal, a String/nil/true/false literal)
    # is decided by that class's own body, no dispatch and no tag switch. Inlined block bodies
    # carry the site in trace_idx/trace_reg_offset.
    if name == '===' && n == 1 && !self_implicit && irep && (idx || trace_idx)
      eqq_reg = unshift_proof_reg(trace_receiver_reg || d, trace_reg_offset)
      eqq_code = eqq_reg && compile_eqq_direct(irep, idx || trace_idx, eqq_reg, d, recv, argv.first,
                                                  guard: [irep, guard_proof_site, owner_def&.owner])
      return eqq_code if eqq_code
    end

    # LITERAL_EQQ_SUPPORT: `LITERAL === x` from `case x; when LITERAL` (receiver a
    # literal Fixnum or Symbol, see trace_eqq_literal_receiver) is compiled to
    # mruby's native semantics (mrb_eqq_m -> mrb_equal) directly. Soundness:
    # eqq_literal_devirt_safe? (both `:==` and `:===` MONO native, re-checked every
    # run). Runs before monomorphic_target, which refuses native-only names anyway,
    # so only `:===` sites that would otherwise mrb_funcall change. `n == 1`:
    # both natives are MRB_ARGS_REQ(1).
    if name == '===' && n == 1 && irep && idx && eqq_literal_devirt_safe?
      literal = trace_eqq_literal_receiver(irep, idx, d)
      if literal
        arg = argv.first
        case literal[:type]
        when :symbol
          # No fallback needed: Symbol#== is still mrb_obj_equal_m (the same `:==` check),
          # so mrb_equal's mrb_func_basic_p guard holds and it never dispatches; the
          # answer is `mrb_symbol(v1) == mrb_symbol(v2)` with an exact type match, and
          # Symbols have no cross-type equality.
          note = "  // LITERAL === :symbol -- `:#{literal[:name]} === arg` (case/when literal), " \
                 "Object#===/Symbol#== both confirmed native/unoverridden anywhere in this program's " \
                 "own whole-program registry -- sound unconditionally, no by-name send fallback ever " \
                 "needed (see eqq_literal_devirt_safe?'s own comment).\n"
          return "#{note}  #{RegName[d]} = mrb_bool_value(mrb_symbol_p(#{arg}) && " \
                 "mrb_symbol(#{arg}) == mrb_intern_cstr(M, \"#{literal[:name]}\"));\n"
        when :fixnum
          # Only an exactly-Integer `arg`: mrb_equal (object.c) does Integer<->Float
          # comparison, and with mruby-bigint (always in build_config.rb's
          # rpg_maker_gems) Integer<->Bigint too (also in int_equal, src/numeric.c), so
          # `5 === 5.0` is true. Only MRB_TT_INTEGER vs MRB_TT_INTEGER is compared
          # directly (exact, given `:==` is MONO native); every other type uses
          # mrb_funcall, like compile_cmp's EQ.
          note = "  // LITERAL === :fixnum -- `#{literal[:value]} === arg` (case/when literal), " \
                 "Object#===/Integer#== both confirmed native/unoverridden anywhere in this program's " \
                 "own whole-program registry -- only the exact-Integer-type shape is handled directly; " \
                 "a Float/Bigint/other-typed arg falls back to real mrb_funcall (mrb_equal's own " \
                 "Integer<->Float/Bigint cross-type comparison, see this block's own top comment).\n"
          return "#{note}  if (mrb_fixnum_p(#{arg})) {\n" \
                 "    #{RegName[d]} = mrb_bool_value(mrb_fixnum(#{arg}) == #{literal[:value]});\n" \
                 "  } else {\n" \
                 "    #{dynamic_dispatch_line(d, recv, name, argv)}" \
                 "  }\n"
        end
      end
    end

    # FLOAT_DIV_RECEIVER: an exact Float tag selects Float#/'s native body.
    # Keep dispatch for other receiver classes and Complex arguments.
    if name == '/' && n == 1 && builtin_class_send_safe?(name, %w[Float])
      arg = argv.first
      # An Integer receiver (a bigint operand, or one the tag pairs of OP_DIV did not cover) runs
      # int_div in the helper when Integer#/ cannot have been replaced; else every other class dispatches.
      fallback = if builtin_class_send_safe?(name, %w[Integer Numeric])
                   numeric_slow_call(name, d, recv, argv)
                 else
                   dynamic_dispatch_line(d, recv, name, argv)
                 end
      # No Float arm in a no-Float build: mrb_float_p is FALSE there, so the send is the only path left.
      return "  // FLOAT_DIV_RECEIVER :/ -> Float#/, guarded by exact Float type\n" \
             "  #ifndef MRB_NO_FLOAT\n" \
             "  #ifdef MRB_USE_COMPLEX\n" \
             "  if (mrb_float_p(#{recv}) && mrb_type(#{arg}) != MRB_TT_COMPLEX) {\n" \
             "  #else\n" \
             "  if (mrb_float_p(#{recv})) {\n" \
             "  #endif\n" \
             "    #{RegName[d]} = mrb_float_value(M, mrb_div_float(mrb_float(#{recv}), mrb_as_float(M, #{arg})));\n" \
             "  } else {\n" \
             "    #{fallback.chomp}\n" \
             "  }\n" \
             "  #else\n" \
             "  {\n" \
             "    #{fallback.chomp}\n" \
             "  }\n" \
             "  #endif\n"
    end

    # Devirtualize `:new` when either bytecode traces its class constant or the
    # enclosing singleton method proves that implicit self is the class object.
    if name == 'new' && irep && new_target
      known = new_target
      native_name = known && UniqueClassNames.table&.key(known)
      native_name = nil unless native_name && UniqueClassNames.resolve(native_name, owner_def&.owner) == known
      native = known && (NATIVE_CONSTRUCT_TARGETS[known] ||
                         (native_name && NATIVE_CONSTRUCT_TARGETS[native_name]) ||
                         NATIVE_CONSTRUCT_TARGETS.values.find { |row| row[:class_owner] == known })
      native_owner = native && (native[:class_owner] || known)
      native_constructor_safe = native && @closed_world&.standard_constructor_lookup? &&
                                exact_constructor_chain?(native_owner)
      # OVERLOADED_CONSTRUCT: a class with declared constructor overloads picks one at the call site,
      # where the path below would leave a by-name `new`: a count its entry point does not take, or an argument
      # tag test (Bitmap's file-load form) the Fixnum proof does not settle.
      fixed_arity = native && (native[:arity] == n || (native[:arity].is_a?(Array) && native[:arity].include?(n)))
      tag_tested = native && fixed_arity && native[:type_guard] == :int &&
                   (native_param_unbox_name?('_init_size') ? [0] : argv.each_index.to_a).any? do |i|
                     !native_int_arg_proven?(irep, new_proof_idx, owner_def, trace_reg_offset, argv, i)
                   end
      overloaded = native_constructor_safe && (!fixed_arity || tag_tested) &&
                   overloaded_construct_code(native_owner, native, d, recv, argv, irep, guard_proof_site, owner_def,
                                             [irep, new_proof_idx, owner_def, trace_reg_offset])
      if overloaded
        @native_construct_used << known
        return overloaded
      end
      # Exact arity only (an Array lists several accepted counts); other counts fall
      # through to dynamic dispatch.
      if native_constructor_safe &&
         (native[:arity] == n || (native[:arity].is_a?(Array) && native[:arity].include?(n)))
        @native_construct_used << known
        if native[:arg_type] == :table_dimensions
          dims = argv.each_with_index.map { |arg, i| "bc2cpp_table_dim_#{d}_#{i}" }
          declarations = argv.zip(dims).map { |arg, local| "mrb_int #{local} = mrb_as_int(M, #{arg});" }
          padded_dims = dims + Array.new(3 - dims.size, '1')
          call = "#{RegName[d]} = #{native[:fn]}(M, #{native[:class_fn]}(), #{n}, #{padded_dims.join(', ')});"
          class_guard = "mrb_class_p(#{recv}) && mrb_class_ptr(#{recv}) == #{native[:class_fn]}()"
          fallback = if new_receiver_constant_proven?(irep, guard_proof_site, name, known, owner_def&.owner)
                       guard_violation_line(d, recv, name, argv, 'NEW_IDENTITY').chomp
                     else
                       dynamic_dispatch_line(d, recv, name, argv).chomp
                     end
          return <<~CPP
              // RGSS Table.new -- integer conversion and allocation match Table#initialize
              if (#{class_guard}) {
                {
                  #{declarations.join("\n  ")}
                  #{call}
                }
              } else {
                #{fallback}
              }
          CPP
        end
        # `fn` takes native mrb_int/mrb_float, so arguments are unboxed here with the
        # same mrb_as_int/mrb_as_float the function used internally (same TypeError).
        # `:object` (Sprite) passes through; a 0-argument Sprite.new passes an explicit
        # mrb_nil_value(), since the C++ signature always has the full parameter list
        # (include/rgss_construct.hxx) and "|o" leaves vp nil.
        # `type_guard` (Bitmap): check every argument's Integer tag and fall back to
        # mrb_funcall if any fails (a String first argument is the file-load form);
        # read with mrb_integer after the check.
        stable_constructor = stable_standard_constructor_class?(native_owner)
        class_value = stable_constructor ? "#{native[:class_fn]}()" : "mrb_class_ptr(#{recv})"
        class_guard = stable_constructor ? nil : "mrb_class_ptr(#{recv}) == #{native[:class_fn]}()"
        unbox_stmts = []
        if native[:type_guard] == :int
          int_site = [irep, new_proof_idx, owner_def, trace_reg_offset]
          native_int_arg_probe("#{known}.new", *int_site, argv) if ENV['BC2CPP_NATIVE_INT_ARGS']
          if native_param_unbox_name?('_init_size')
            # Bitmap#initialize branches on `f.kind_of? String` (a dispatched test), so only the first argument keeps
            # its tag test; _init_size then converts both as "ii".
            first_proven = native_int_arg_proven?(*int_site, argv, 0)
            arg_checks = first_proven ? '' : "mrb_integer_p(#{argv[0]})"
            unbox_stmts, unboxed_argv = native_param_unbox_args(d, argv, [:int] * argv.size, unboxed: [0],
                                                                fixnum: first_proven ? [0] : [])
          else
            proven_args = argv.each_index.select { |i| native_int_arg_proven?(*int_site, argv, i) }
            arg_checks = (argv.each_index.to_a - proven_args).map { |i| "mrb_integer_p(#{argv[i]})" }.join(' && ')
            unboxed_argv = argv.each_with_index.map { |a, i| "#{native_int_read(proven_args.include?(i))}(#{a})" }
          end
          arg_checks = nil if arg_checks.empty?
          guard = [class_guard, arg_checks].compact.join(' && ')
          guard = nil if guard.empty?
          note_extra = if arg_checks
                         " Argument tags checked first (#{arg_checks}), " \
                           "falling back to ordinary dispatch for any other shape -- " \
                           "see that entry's own `type_guard` comment."
                       else
                         " Every argument is a proven Fixnum (NATIVE_INT_ARGS, ADR 0318): no tag test, no dispatch."
                       end
        else
          if native_param_unbox_on? && %i[int float].include?(native[:arg_type])
            unbox_stmts, unboxed_argv = native_param_unbox_args(d, argv, [native[:arg_type]] * argv.size)
          else
            unboxed_argv = case native[:arg_type]
                           when :int then argv.map { |a| "mrb_as_int(M, #{a})" }
                           when :float then argv.map { |a| "mrb_as_float(M, #{a})" }
                           else argv
                           end
          end
          unboxed_argv = ['mrb_nil_value()'] if unboxed_argv.empty?
          guard = class_guard
          note_extra = ''
        end
        # The note's "unboxes each argument" only applies to :int/:float.
        unbox_phrase = case native[:arg_type]
                       when :int then 'unboxes each argument register with the same mrb_as_int that function used to call internally'
                       when :float then 'unboxes each argument register with the same mrb_as_float that function used to call internally'
                       else 'passes each argument register straight through as mrb_value'
                       end
        note = ["  // MONO :new -> #{known}, direct native construct (mruby-rgss/src/lib.cxx's own ",
                "#{native[:fn]}) -- skips Class#new's own allocate+initialize dispatch chain entirely.\n",
                (stable_constructor ?
                  "  // CLOSED_WORLD_STABLE_CLASS: the class constant and constructor lookup cannot be " \
                  "reassigned or intercepted, so its identity guard is omitted.\n" :
                  "  // Runtime-guarded: a reassigned class constant falls back to ordinary mrb_funcall.\n"),
                "  //#{note_extra} #{native[:fn]}'s own parameters are native mrb_int/",
                "mrb_float, not mrb_value (except :object, passed straight through), so this call site #{unbox_phrase}, ",
                "and passes #{class_value} as the exact native class pointer.\n"].join
        call = native_param_unbox_block(unbox_stmts, "#{RegName[d]} = #{native[:fn]}(M, #{class_value}, #{unboxed_argv.join(', ')});\n")
        return "#{note}  #{call}" unless guard

        # NATIVE_CONSTRUCT_SHAPE: an argument shape `fn` does not take (Bitmap's file-load form) is still
        # `Klass.new` on the proven class, and native_constructor_safe proves `new` is Class#new there:
        # mrb_obj_new is that allocate + dispatched #initialize (no block on a positional SEND).
        shape_fallback = lambda do |klass_expr|
          direct = direct_initialize_line('bc2cpp_new_obj', argv, d)
          next "{ mrb_value bc2cpp_new_obj = bc2cpp_direct_alloc(M, #{klass_expr}); #{direct}#{RegName[d]} = bc2cpp_new_obj; }\n" if direct

          args = argv.empty? ? '0, NULL' : "#{n}, bc2cpp_new_args"
          decl = argv.empty? ? '' : "mrb_value bc2cpp_new_args[] = { #{argv.join(', ')} }; "
          "{ #{decl}#{RegName[d]} = mrb_obj_new(M, #{klass_expr}, #{args}); }\n"
        end
        # GUARD_VIOLATION: the class test cannot fail; only the argument tags still can.
        if class_guard && new_receiver_constant_proven?(irep, guard_proof_site, name, known, owner_def&.owner)
          inner = arg_checks ? "if (#{arg_checks}) {\n      #{call}    } else {\n      #{shape_fallback.call("mrb_class_ptr(#{recv})")}    }\n" : call
          return "#{note}  // GUARD_VIOLATION: #{recv} is the stable constant #{known}; a failed class test is an error\n" \
                 "  if (#{class_guard}) {\n" \
                 "    #{inner}" \
                 "  } else {\n" \
                 "    #{guard_violation_line(d, recv, name, argv, 'NEW_IDENTITY')}" \
                 "  }\n"
        end

        fallback = if class_guard.nil? && arg_checks
                     "  // NATIVE_CONSTRUCT_SHAPE: another argument shape is Class#new on #{class_value}.\n    " +
                       shape_fallback.call(class_value)
                   else
                     dynamic_dispatch_line(d, recv, name, argv)
                   end
        return "#{note}" \
               "  if (#{guard}) {\n" \
               "    #{call}" \
               "  } else {\n" \
               "    #{fallback}" \
               "  }\n"
      end
    end

    # DIRECT_CONSTRUCT_TARGETS plus locally emitted compiled classes: the
    # compiled-initializer counterpart of the block above. The allowlist keeps
    # its stable gem-init accessor; other classes use the owner-class cache.
    if name == 'new' && irep && new_target
      known = new_target
      listed_target = known && DIRECT_CONSTRUCT_TARGETS.include?(known)
      generic_target = known && !listed_target && @closed_world&.stable_class_constant?(known) &&
                       stable_standard_constructor_class?(known)
      if known && (listed_target || generic_target)
        # INHERITED_DIRECT_CONSTRUCT: the initialize the ancestor chain resolves to, the class's own or
        # an ancestor's (direct_construct_init_def).
        init_def = direct_construct_init_def(known)
        # DIRECT_CONSTRUCT_TARGETS' soundness bar, checked live against this run's
        # registry and ONLY_OWNERS.
        # 1/2: no custom `def self.new`/`def self.allocate` on this class ("X.singleton"
        # owner, see build_registry).
        no_custom_new = @closed_world&.standard_constructor_lookup? && exact_constructor_chain?(known) &&
                        @registry['new'].none? { |md| md.owner == "#{known}.singleton" }
        no_custom_allocate = @registry['allocate'].none? { |md| md.owner == "#{known}.singleton" }
        # 3: #initialize is a compiling leaf whose arity range covers this call.
        #
        # POSITIONAL_OPTIONAL_CONSTRUCT (this arm): the count used to have to
        # equal `mandatory_arity`, so an #initialize with `= default` arguments
        # could never fire -- and the comment above used to say so as a property of
        # the class ("they could never fire"). It CAN: the compiled `_impl` already
        # takes `mand + opt` positional registers plus a trailing `bc2cpp_given_opt`,
        # and its own OP_ENTER jump table substitutes the default when a position
        # was not supplied. So the call site supplies the real arguments, pads the
        # rest with placeholders the default code overwrites, and passes
        # `n - mand` as `bc2cpp_given_opt` -- exactly the shape
        # compile_keyword_direct_construct already emits for the keyword case
        # (KEYWORD_CONSTRUCT_OPTIONAL_POSITIONAL_SUPPORT).
        #
        # The defaults stay where they are: inside `_impl`, which is mruby's own
        # compiled body, so a `= 0` or `= nil` default is mruby's own value and
        # not a value bc2cpp re-derived. Nothing is invented at the call site.
        # `optional_arg_table` must resolve, which is what proves the jump targets
        # the jump table is about to take exist.
        init_irep = init_def&.irep ? @ireps.fetch(init_def.irep) : nil
        t_mand = init_irep ? mandatory_arity(init_irep) : nil
        t_opt = init_irep ? optional_arity(init_irep) : nil
        arity_ok = init_irep && n.between?(t_mand, t_mand + t_opt) && compiles_clean?(init_def.irep)
        arity_ok &&= !t_opt.positive? || optional_arg_table(init_irep)[1]
        # KEYWORD_INITIALIZE_STAYS_KEYWORDED: this arm emits a POSITIONAL call --
        # real arguments, optional padding, then bc2cpp_given_opt. An #initialize
        # that also declares KEYWORDS has its _impl widened to take them as
        # trailing (value, given) pairs (see compile_keyword_direct_construct's
        # own note), so a positional call here would be a compile error for a
        # too-few-argument call, and, where the arity happened to line up, would
        # silently drop the keyword values. Those classes belong to
        # compile_keyword_direct_construct, which matches keywords BY NAME and
        # pads positionals itself. Relaxing the arity test must not widen the
        # positional arm past the classes it can express.
        # KEYWORDLESS_CONSTRUCT: a call that passes no keyword to a keyword-declaring #initialize is the keyword
        # construct with every keyword omitted (its (value, given) pairs take the defaults inside `_impl`).
        if arity_ok && mandatory_optional_and_keyword_arity?(init_irep)
          keywordless = listed_target && !@call_block_expr &&
                        compile_keyword_direct_construct(irep: irep, idx: new_proof_idx, owner_def: owner_def,
                                                         self_implicit: self_implicit, name: name, d: d, n: n,
                                                         recv: recv, argv: argv, kw_names: [], kw_val_exprs: [])
          return keywordless if keywordless

          arity_ok = false
        end
        # NATIVE_ARG_TYPES_STAY_BOXED: an #initialize with NATIVE_ARGS positions
        # has its `_impl` narrowed to mrb_int
        # parameters (compile_method's signature, via native_arg_types), and the
        # UNBOXING lives in the entry wrapper's `mrb_get_args("i")`, not in the
        # `_impl`. A direct call bypasses that wrapper, so passing the mrb_value
        # register straight through is a type error:
        #
        #   RPG2k__Scene__Map__LRUBitmapCache_initialize_impl(M, r2, r3);
        #                                                    ^ cannot convert
        #                                                      mrb_value to mrb_int
        #
        # Unboxing here is possible (mrb_integer with the same nil-raise the
        # wrapper would do) but is a second, separate proof, and the wrapper's
        # nil-guard is what the annotation's own comment relies on. Refusing is
        # the sound and small answer: such a class keeps its dynamic dispatch
        # until a path that unboxes properly exists.
        arity_ok &&= native_arg_types(init_def, t_mand).all? { |ty| ty.nil? } if arity_ok
        # An #initialize whose `_impl` takes the call's block (a yield, block_given? or SUPER_FRAME_BLOCK) is reached
        # through Class#new, which hands it the block; this positional call has no block argument to give.
        arity_ok &&= !takes_block_param?(init_irep) if arity_ok
        if no_custom_new && no_custom_allocate && arity_ok
          # 4: the ONLY_OWNERS/OTHER_OWNERS emission guard.
          owner_emitted = !@only_owners || @only_owners.include?(known) || @other_owners&.include?(known)
          # An inherited initialize's `_impl` is emitted with its own owner.
          owner_emitted &&= init_def.owner == known || !@only_owners || @only_owners.include?(init_def.owner) ||
                            @other_owners&.include?(init_def.owner)
          if owner_emitted
            if listed_target
              accessor = direct_construct_class_expr(known)
            else
              accessor = owner_class_ptr_expr(known)
            end
            @direct_alloc_used = true
            stable_constructor = stable_standard_constructor_class?(known)
            init_impl = cpp_name(init_def.owner, 'initialize') + '_impl'
            inherited = init_def.owner == known ? '' : " (inherited from #{init_def.owner}, the initialize #{known}'s ancestor chain resolves to)"
            # POSITIONAL_OPTIONAL_CONSTRUCT: pad the omitted optionals, then pass
            # how many were really given, so `_impl`'s jump table substitutes the
            # defaults for exactly the omitted positions. Omitted optionals never
            # reach the entry wrapper, so the value passed here is a placeholder
            # the default branch overwrites.
            call_args = argv.dup
            if t_opt.positive?
              call_args += Array.new(t_mand + t_opt - argv.size, 'mrb_nil_value()')
              call_args << (argv.size - t_mand).to_s
            end
            opt_phrase = if t_opt.positive?
                           " #{t_opt} optional parameter(s) omitted at this site are filled by " \
                           "#{init_impl}'s own OP_ENTER default jump table, which is mruby's own code, " \
                           "given bc2cpp_given_opt = #{argv.size - t_mand} (positional-only, so no " \
                           "KEYWORD_CALLSITE_ARITY_FIX adjustment applies).\n"
                         else
                           ''
                         end
            note = ["  // MONO :new -> #{known}, direct compiled construct (bc2cpp_direct_alloc + ",
                    "#{init_impl}) -- skips Class#new's own allocate+initialize dispatch chain entirely; ",
                    "#{known}#initialize's own return value is discarded (real Ruby .new always returns ",
                    "the new object, never whatever #initialize itself returns).\n",
                    "  // #{known}#initialize#{inherited} declares arity [#{t_mand}, #{t_mand + t_opt}] and this call ",
                    "passes #{n}.#{opt_phrase}",
                    (stable_constructor ?
                      "  // CLOSED_WORLD_STABLE_CLASS: the class constant and constructor lookup cannot be " \
                      "reassigned or intercepted, so the class identity guard is omitted.\n" :
                      "  // The class identity guard preserves ordinary dispatch if the constant was rebound.\n")].join
            if stable_constructor
              return "#{note}  // INITIALIZER_DIRECT #{irep.label}:#{new_proof_idx} #{init_def.owner}\n" \
                     "  #{RegName[d]} = bc2cpp_direct_alloc(M, #{accessor});\n" \
                     "  #{init_impl}(M, #{(["#{RegName[d]}"] + call_args).join(', ')});\n"
            end

            # INITIALIZER_DIRECT also holds when the else arm is a NEW_IDENTITY violation: it never dispatches.
            proven_identity = new_receiver_constant_proven?(irep, guard_proof_site, name, known, owner_def&.owner)
            else_arm = if proven_identity
                         guard_violation_line(d, recv, name, argv, 'NEW_IDENTITY')
                       else
                         dynamic_dispatch_line(d, recv, name, argv)
                       end
            note += "  // INITIALIZER_DIRECT #{irep.label}:#{new_proof_idx} #{init_def.owner}\n" if proven_identity
            return "#{note}" \
                   "  if (mrb_class_ptr(#{recv}) == #{accessor}) {\n" \
                   "    #{RegName[d]} = bc2cpp_direct_alloc(M, mrb_class_ptr(#{recv}));\n" \
                   "    #{init_impl}(M, #{(["#{RegName[d]}"] + call_args).join(', ')});\n" \
                   "  } else {\n" \
                   "    #{else_arm}" \
                   "  }\n"
          end
        end
      end
    end

    # GENERIC_OBJECT_CONSTRUCTION: for any stable class constant with the
    # standard Class#new/allocate lookup chain, mruby's public mrb_obj_new is
    # the exact allocate + initialize operation. Unlike the compiled/native
    # specializations above, it keeps #initialize dynamically dispatched, so
    # native initializers and arbitrary initialize bodies retain their behavior.
    # The class-identity guard also rejects a receiver whose register came from
    # another control-flow arm; the trace only proposes `known`.
    # SENDB / keyword sends do not enter this positional compile_send path.
    if name == 'new' && irep && new_target
      known = new_target
      builtin_class_expr = { 'Array' => 'M->array_class',
                             'Hash' => 'M->hash_class',
                             'Range' => 'M->range_class',
                             'String' => 'M->string_class',
                             'NameError' => 'mrb_exc_get_id(M, MRB_SYM(NameError))' }[known]
      generic_constructor_safe = stable_standard_constructor_class?(known) ||
                                 (builtin_class_expr && @closed_world&.standard_constructor_lookup? &&
                                  exact_constructor_chain?(known))
      if known && generic_constructor_safe
        # GENERIC_NEW_DIRECT: the allocation Class#new makes (mrb_instance_alloc, bc2cpp_direct_alloc), then the
        # initialize it dispatches, as a closed-world owner call over every definer of initialize. A native definer
        # the owner list cannot name, or more arguments than the owner call takes, keeps mrb_obj_new.
        direct = direct_initialize_line('bc2cpp_new_obj', argv, d)
        construction = if direct
                         "    mrb_value bc2cpp_new_obj = bc2cpp_direct_alloc(M, mrb_class_ptr(#{recv}));\n" \
                           "    #{direct}" \
                           "    #{RegName[d]} = bc2cpp_new_obj;\n"
                       elsif argv.empty?
                         "    #{RegName[d]} = mrb_obj_new(M, mrb_class_ptr(#{recv}), 0, NULL);\n"
                       else
                         "    mrb_value bc2cpp_new_args[] = { #{argv.join(', ')} };\n" +
                           "    #{RegName[d]} = mrb_obj_new(M, mrb_class_ptr(#{recv}), #{n}, bc2cpp_new_args);\n"
                       end
        note = "  // MONO :new -> #{known}, generic direct object construction: bc2cpp_direct_alloc, then the owner-listed " \
               "initialize; the standard Class#new/allocate lookup is proven.\n"
        class_expr = builtin_class_expr || owner_class_ptr_expr(known)
        guard = "mrb_class_p(#{recv}) && mrb_class_ptr(#{recv}) == #{class_expr}"
        else_arm = if new_receiver_constant_proven?(irep, guard_proof_site, name, known, owner_def&.owner)
                     guard_violation_line(d, recv, name, argv, 'NEW_IDENTITY')
                   else
                     dynamic_dispatch_line(d, recv, name, argv)
                   end
        return [note, "  if (#{guard}) {\n", construction,
                "  } else {\n", "    #{else_arm}", "  }\n"].join
      end
    end

    # EXACT_NATIVE_WRAPPER: the guarded wrapper arms below with the class test proven.
    if !self_implicit && guard_proof_site && call_receiver.nil? && call_arguments.nil? &&
       (exact_wrapper = exact_native_wrapper_code(name, d, recv, argv, irep, guard_proof_site, drawing_proof_reg))
      return exact_wrapper
    end

    # NATIVE_EXACT_DIRECT, ahead of the class-guard arms below: a receiver the exact-class flow
    # proves to be one RGSS native class needs neither the guard chain nor its dispatch tail.
    if n.zero? && !self_implicit && irep && drawing_proof_idx && NATIVE_WRAPPER_ZERO_ARG_DIRECT.key?(name)
      exact = exact_flow_user_class(irep, drawing_proof_idx, drawing_proof_reg)
      exact_code = exact && NATIVE_WRAPPER_CLASS_ACCESSORS.key?(exact) && native_exact_direct_code(name, d, recv, argv, exact)
      return exact_code if exact_code
    end

    # RUBY_EXACT_PAST_NATIVE_ARMS: a receiver the exact-class flow proves is one Ruby class is no instance of the
    # native classes the arms below test, so it skips them for the exact-class path further down.
    wrapper_name = NATIVE_WRAPPER_ZERO_ARG_DIRECT.key?(name) ||
                   (ENV['BC2CPP_RUBY_EXACT_PAST_NATIVE_ARGS'] != '0' &&
                    (ExactNativeWrappers::CALLS.key?(name) || name == 'draw_text'))
    ruby_exact = wrapper_name && !self_implicit && irep && drawing_proof_idx &&
                 ruby_exact_receiver?(irep, drawing_proof_idx, drawing_proof_reg)

    # Frame-independent RGSS entry points need only a native class identity
    # guard. Static tracing may narrow the common cases, but is not required for
    # these wrappers because every other receiver retains ordinary dispatch.
    if n.zero? && !ruby_exact && (helpers = NATIVE_WRAPPER_ZERO_ARG_DIRECT[name])
      # `Graphics.update` / `Input.update` (or a bare `update` in Graphics' own `def self.x`): a stable
      # class/module constant receiver is no instance of the native classes below, so the module's own singleton
      # method is called directly instead.
      constant_code = call_receiver.nil? &&
                      constant_receiver_send_code(name, n, d, recv, argv, irep, drawing_proof_idx, drawing_proof_reg,
                                                  owner_def, self_implicit: self_implicit)
      return constant_code if constant_code

      owners = helpers.keys.select do |owner|
        native_wrapper_owner_safe?(name, owner)
      end
      unless owners.empty?
        @native_construct_used.merge(owners)
        branches = owners.map do |owner|
          class_accessor = NATIVE_WRAPPER_CLASS_ACCESSORS.fetch(owner)
          helper = helpers.fetch(owner)
          "if (#{exact_class_guard("rgss::#{class_accessor}()", recv)}) {\n" \
            "  #{RegName[d]} = rgss::#{helper}(M, #{recv});\n} else "
        end.join
        fallback = with_native_arms_emitted(name, owners) do
          compile_poly_dispatch(name, d, recv, argv, n,
                                closed_world_site: closed_world_site(recv, irep, idx || trace_idx, owner_def)) ||
            dynamic_dispatch_line(d, recv, name, argv)
        end
        return "  // RGSS ##{name} -- exact native class identities select frame independent wrappers\n" \
               "  #{branches}{\n" \
               "#{fallback.lines.map { |line| "  #{line}" }.join}" \
               "  }\n"
      end
    end

    if name == 'fill_rect' && !ruby_exact && n == 5 && native_wrapper_owner_safe?(name, 'RGSS::Bitmap')
      @native_construct_used << 'RGSS::Bitmap'
      return <<~CPP
          // RGSS Bitmap#fill_rect -- exact runtime class proves the native wrapper target
          if (#{exact_class_guard("rgss::native_bitmap_class()", recv)}) {
            #{RegName[d]} = rgss::bitmap_fill_rect_direct(M, #{recv},
                #{argv[0]}, #{argv[1]}, #{argv[2]}, #{argv[3]}, #{argv[4]});
          } else {
            #{dynamic_dispatch_line(d, recv, name, argv).chomp}
          }
      CPP
    elsif name == 'blt' && !ruby_exact && [4, 5].include?(n) && native_wrapper_owner_safe?(name, 'RGSS::Bitmap')
      @native_construct_used << 'RGSS::Bitmap'
      opacity = n == 4 ? 'mrb_fixnum_value(255)' : argv[4]
      opacity_given = n == 5 ? 'TRUE' : 'FALSE'
      return <<~CPP
          // RGSS Bitmap#blt -- exact runtime class proves the native wrapper target
          if (#{exact_class_guard("rgss::native_bitmap_class()", recv)}) {
            #{RegName[d]} = rgss::bitmap_blt_direct(M, #{recv},
                #{argv[0]}, #{argv[1]}, #{argv[2]}, #{argv[3]}, #{opacity}, #{opacity_given});
          } else {
            #{dynamic_dispatch_line(d, recv, name, argv).chomp}
          }
      CPP
    elsif name == 'stretch_blt' && !ruby_exact && [3, 4].include?(n) && native_wrapper_owner_safe?(name, 'RGSS::Bitmap')
      @native_construct_used << 'RGSS::Bitmap'
      opacity = n == 3 ? 'mrb_fixnum_value(255)' : argv[3]
      opacity_given = n == 4 ? 'TRUE' : 'FALSE'
      return <<~CPP
          // RGSS Bitmap#stretch_blt -- exact runtime class proves the native wrapper target
          if (#{exact_class_guard("rgss::native_bitmap_class()", recv)}) {
            #{RegName[d]} = rgss::bitmap_stretch_blt_direct(M, #{recv},
                #{argv[0]}, #{argv[1]}, #{argv[2]}, #{opacity}, #{opacity_given});
          } else {
            #{dynamic_dispatch_line(d, recv, name, argv).chomp}
          }
      CPP
    elsif name == 'draw_text' && !ruby_exact && [2, 3, 5, 6].include?(n) && native_wrapper_owner_safe?(name, 'RGSS::Bitmap')
      @native_construct_used << 'RGSS::Bitmap'
      return <<~CPP
          // RGSS Bitmap#draw_text -- exact runtime class proves the native wrapper target
          if (#{exact_class_guard("rgss::native_bitmap_class()", recv)}) {
            mrb_value bc2cpp_draw_text_args[] = { #{argv.join(', ')} };
            #{RegName[d]} = rgss::bitmap_draw_text_direct(M, #{recv}, #{n}, bc2cpp_draw_text_args);
          } else {
            #{dynamic_dispatch_line(d, recv, name, argv).chomp}
          }
      CPP
    elsif name == 'copy_blt' && !ruby_exact && n == 4 && native_wrapper_owner_safe?(name, 'RGSS::Bitmap')
      @native_construct_used << 'RGSS::Bitmap'
      return <<~CPP
          // RGSS Bitmap#copy_blt -- exact runtime class proves the native wrapper target
          if (#{exact_class_guard("rgss::native_bitmap_class()", recv)}) {
            #{RegName[d]} = rgss::bitmap_copy_blt_direct(M, #{recv},
                #{argv[0]}, #{argv[1]}, #{argv[2]}, #{argv[3]});
          } else {
            #{dynamic_dispatch_line(d, recv, name, argv).chomp}
          }
      CPP
    elsif name == 'text_size' && !ruby_exact && n == 1 && native_wrapper_owner_safe?(name, 'RGSS::Bitmap')
      @native_construct_used << 'RGSS::Bitmap'
      return <<~CPP
          // RGSS Bitmap#text_size -- exact runtime class proves the native wrapper target
          if (#{exact_class_guard("rgss::native_bitmap_class()", recv)}) {
            #{RegName[d]} = rgss::bitmap_text_size_direct(M, #{recv}, #{argv.first});
          } else {
            #{dynamic_dispatch_line(d, recv, name, argv).chomp}
          }
      CPP
    end

    if !ruby_exact && %w[openness= tone= opacity=].include?(name) && n == 1 && !self_implicit && irep && drawing_proof_idx
      traced_class = trace_new_target(
        irep, drawing_proof_idx, drawing_proof_reg, drawing_ivar_classes, drawing_mand,
        drawing_arg_classes, owner: owner_def&.owner,
        class_layout: @class_layout, registry: @registry,
        container_constants: @container_constants,
        element_annotations: @element_annotations,
        known_owners: @known_owners, capture_hints: @block_hash_capture_hints,
        method_return_class: dispatch_return_class, guarded: true
      )
      if %w[openness= tone=].include?(name) &&
         (traced_class == 'RGSS::Window' ||
          UniqueClassNames.resolve(traced_class, owner_def&.owner) == 'RGSS::Window') &&
         native_wrapper_owner_safe?(name, 'RGSS::Window')
        @native_construct_used << 'RGSS::Window'
        direct = name == 'openness=' ? 'window_openness_set_direct' : 'window_tone_set_direct'
        return <<~CPP
            // RGSS Window##{name} -- frame-independent native body under exact class identity
            if (#{exact_class_guard("rgss::native_window_class()", recv)}) {
              #{RegName[d]} = rgss::#{direct}(M, #{recv}, #{argv.first});
            } else {
              #{dynamic_dispatch_line(d, recv, name, argv).chomp}
            }
        CPP
      end
      if %w[opacity= tone=].include?(name) &&
         (traced_class == 'RGSS::Sprite' ||
          UniqueClassNames.resolve(traced_class, owner_def&.owner) == 'RGSS::Sprite') &&
         native_wrapper_owner_safe?(name, 'RGSS::Sprite')
        @native_construct_used << 'RGSS::Sprite'
        direct = name == 'opacity=' ? 'sprite_opacity_set_direct' : 'sprite_tone_set_direct'
        return <<~CPP
            // RGSS Sprite##{name} -- frame-independent native body under exact class identity
            if (#{exact_class_guard("rgss::native_sprite_class()", recv)}) {
              #{RegName[d]} = rgss::#{direct}(M, #{recv}, #{argv.first});
            } else {
              #{dynamic_dispatch_line(d, recv, name, argv).chomp}
            }
        CPP
      end
      if name == 'tone=' &&
         (traced_class == 'RGSS::Viewport' ||
          UniqueClassNames.resolve(traced_class, owner_def&.owner) == 'RGSS::Viewport') &&
         native_wrapper_owner_safe?(name, 'RGSS::Viewport')
        @native_construct_used << 'RGSS::Viewport'
        return <<~CPP
            // RGSS Viewport#tone= -- frame-independent native body under exact class identity
            if (#{exact_class_guard("rgss::native_viewport_class()", recv)}) {
              #{RegName[d]} = rgss::viewport_tone_set_direct(M, #{recv}, #{argv.first});
            } else {
              #{dynamic_dispatch_line(d, recv, name, argv).chomp}
            }
        CPP
      end
    end

    if !ruby_exact && name == 'opacity=' && n == 1 && !self_implicit &&
       native_wrapper_owner_safe?(name, 'RGSS::Sprite')
      @native_construct_used << 'RGSS::Sprite'
      return <<~CPP
          // RGSS Sprite#opacity= -- exact runtime class identity proves the native wrapper target
          if (#{exact_class_guard("rgss::native_sprite_class()", recv)}) {
            #{RegName[d]} = rgss::sprite_opacity_set_direct(M, #{recv}, #{argv.first});
          } else {
            #{dynamic_dispatch_line(d, recv, name, argv).chomp}
          }
      CPP
    end

    if !ruby_exact && name == 'tone=' && n == 1 && !self_implicit
      tone_targets = [
        ['RGSS::Sprite', 'native_sprite_class', 'sprite_tone_set_direct'],
        ['RGSS::Window', 'native_window_class', 'window_tone_set_direct'],
        ['RGSS::Viewport', 'native_viewport_class', 'viewport_tone_set_direct']
      ].select { |owner, _class_fn, _direct| native_wrapper_owner_safe?(name, owner) }
      unless tone_targets.empty?
        tone_targets.each { |owner, _class_fn, _direct| @native_construct_used << owner }
        branches = tone_targets.map.with_index do |(_owner, class_fn, direct), i|
          keyword = i.zero? ? 'if' : 'else if'
          <<~CPP.chomp
            #{keyword} (#{exact_class_guard("rgss::#{class_fn}()", recv)}) {
              #{RegName[d]} = rgss::#{direct}(M, #{recv}, #{argv.first});
            }
          CPP
        end.join(' ')
        return <<~CPP
            // RGSS tone setters -- exact runtime class identity selects a registered native body
            #{branches} else {
              #{dynamic_dispatch_line(d, recv, name, argv).chomp}
            }
        CPP
      end
    end

    # NATIVE_PRIMITIVE_SENDS: inline native primitives at any call site, without
    # receiver-class knowledge. monomorphic_target refuses native-only names
    # (calling an arbitrary C method directly would leave mrb_get_args reading a
    # stale frame), but for these each native body is an expression that is safe
    # outside a dispatched frame, so native_only_mono? (no bytecode override
    # anywhere) is the whole soundness argument:
    #   - `!`: mrb_bob_not is `mrb_bool_value(!mrb_test(cv))` (class.c).
    #   - `nil?`: Object's is mrb_false, NilClass's mrb_true; together exactly
    #     mrb_nil_p(recv) for every receiver.
    #   - `is_a?`/`kind_of?`: mrb_obj_is_kind_of_m does `mrb_get_args(mrb, "c",
    #     &c)` (TypeError unless Class/Module) then mrb_obj_is_kind_of. Reproduced
    #     behind an `mrb_class_p(arg) || mrb_module_p(arg)` guard; otherwise
    #     mrb_funcall raises the real TypeError.
    #   - `equal?`: mrb_obj_equal_m is mrb_obj_equal(self, arg) (public).
    #   - `class`: mrb_obj_value(mrb_obj_class(mrb, self)).
    #   - `object_id`: mrb_fixnum_value(mrb_obj_id(self)) (boxing-generic).
    #   - `keys`: mrb_hash_keys casts unchecked, so it needs an mrb_hash_p guard
    #     (KEYS_TYPE_TAG_GUARD).
    #   - `to_s`, `length`, `first`: several native bodies behind one registry
    #     entry; per-type handling in *_TYPE_TAG_DISPATCH (Array/Hash to_s mutate
    #     ci->mid and are excluded; String length depends on MRB_UTF8_STRING;
    #     Array#first reads mrb_get_argc, so it is reproduced).
    #   - `dup`: exactly two native bodies, no fallback needed
    #     (DUP_TYPE_TAG_DISPATCH).
    # `respond_to?` has a positive-only fast path (a miss keeps dispatch so
    # respond_to_missing? runs; the two-argument form stays dynamic).
    primitive = compile_primitive_send_cases(name, n, d, recv, argv, self_implicit, irep, new_proof_idx, new_proof_reg)
    return primitive if primitive

    # Resolve compiled MONO/TYPED targets first; only the final POLY fallback uses
    # the generated native C expressions.
    native_expression_entries = @native_registered_expressions[name]
    # EQ_CHAIN_FALLBACK: compile_cmp wraps this send in its own String/Symbol chain
    # (generated_eq_dispatch), so the send must not emit that switch a second time.
    native_expression_entries = nil if @suppress_native_expression_send == name
    native_expression_owners = native_expression_entries&.map { |entry| entry[:owner][:class_name] }&.uniq
    builtin_native_expression_send = native_expression_entries && native_expression_entries.all? { |entry| entry[:arity] == n } &&
                                     builtin_class_send_safe?(name, native_expression_owners)

    if (expected_n = NATIVE_PRIMITIVE_SEND_ARITY[name]) && n == expected_n && ownerless_native_dispatch_safe?(name) &&
       !@native_registered_expressions.key?(name)
      return compile_native_primitive_send(name, d, recv, argv, proof: [irep, guard_proof_site, owner_def&.owner])
    end

    keywordless = compile_keywordless_call(name: name, d: d, recv: recv, n: n, argv: argv, self_implicit: self_implicit,
                                           owner_def: owner_def, irep: irep, idx: idx)
    return keywordless if keywordless

    target = monomorphic_target(name)
    # A MONO name is only safe to devirtualize if its definition fits the calling
    # convention (pure_mandatory_or_optional_arity?).
    target = nil if target && !pure_mandatory_or_optional_arity?(@ireps.fetch(target.irep))
    # KERNEL_SELF_SEND: an implicit-self send MONO-bound to a Kernel body is a NoMethodError for a self that lacks Kernel
    # (a BasicObject subclass), which a direct call would run instead.
    target = nil if target && self_implicit && target.owner == 'Kernel' && owner_def &&
                    block_core_world&.respond_to?(:kernel_missing_self?) && block_core_world.kernel_missing_self?(owner_def.owner)
    # ...and if this call's argument count fits the target's arity. Without
    # NATIVE_SRCS, `:repeat?` looks MONO (only Game::MoveRoute#repeat?, 0 args, is
    # bytecode) although `Input.repeat?(key)` (native, 1 arg) uses the name, and a
    # direct call would not compile. The argument count needs no NATIVE_SRCS and
    # never matches a genuinely different method's arity.
    # CALLSITE_OPTIONAL_ARG_SUPPORT: any count in [mand, mand + opt]; with no
    # optionals this is the exact match.
    target = nil if target && !n.between?(mandatory_arity(@ireps.fetch(target.irep)),
                                           mandatory_arity(@ireps.fetch(target.irep)) + optional_arity(@ireps.fetch(target.irep)))
    # LEXICAL_SELF_SUPPORT: POLY by name, but for an IMPLICIT-self send `self`'s
    # class is known outright when lexical_self_owner says so (no subclass of the
    # owner exists, and no instance_eval/instance_exec rebinding occurs here; see
    # self_receiver_class). A proven fact, so the direct call needs no runtime
    # guard or fallback, like MONO. Never for an explicit receiver.
    lexical_self = false
    module_function_self = false
    lexical_self_ivar_accessor = nil
    if target.nil? && self_implicit
      module_target = lexical_module_function_self_target(name, owner_def)
      if direct_callable?(module_target, n) && native_arg_types(module_target, n).compact.empty?
        target = module_target
        module_function_self = true
      end
      lex_owner = lexical_self_owner(owner_def)
      # SINGLETON_LEXICAL_SELF: a singleton attr accessor never embeds (IVAR_ACCESS).
      singleton_candidate = lex_owner.nil? && lexical_self_singleton_def(name, owner_def)
      if target.nil? && (lex_owner || singleton_candidate)
        lex_candidate = singleton_candidate || @registry[name]&.find { |md| md.owner == lex_owner }
        # PREPENDED_OVERRIDE: a module prepended to the owner answers before its own definition.
        lex_candidate = nil if lex_candidate && prepended_override?(lex_candidate.owner, name)
        if direct_callable?(lex_candidate, n)
          target = lex_candidate
          lexical_self = true
        elsif lex_candidate&.irep && @registry[name].one? { |md| md.owner == lex_candidate.owner } &&
              (argc_error = static_argc_error_code(lex_candidate, @ireps.fetch(lex_candidate.irep), n, d))
          return argc_error
        elsif lex_candidate&.kind == :ivar_accessor && n == (name.end_with?('=') ? 1 : 0)
          # LEXICAL_SELF_IVAR_ACCESSOR: the :ivar_accessor analogue (an attr_* candidate
          # has no irep; see IVAR_ACCESSOR_DEVIRT). Same certainty, no guard; IVAR_ACCESS
          # chooses iv_tbl or the embedded struct.
          lexical_self_ivar_accessor = lex_candidate
        end
      end
    end
    # NATIVE_EXACT_DIRECT: `self` is exactly the enclosing class's instance or
    # class/module object, and the name is one of its RGSS natives.
    if target.nil? && self_implicit && lexical_self_ivar_accessor.nil? && @closed_world
      native_self_code = native_exact_direct_code(name, d, recv, argv, native_exact_self_owner(owner_def),
                                                int_site: [irep, new_proof_idx, owner_def, trace_reg_offset])
      return native_self_code if native_self_code
    end
    # CHA_SELF: a call on self whose every possible receiver (the enclosing class
    # and its descendants) resolves the name to known definitions; see cha_self_plan.
    if target.nil? && lexical_self_ivar_accessor.nil? && @closed_world
      cha_site = closed_world_site(recv, irep, idx, owner_def)
      if cha_site && cha_site[:self_owner]
        plan, = cha_self_plan(name, n, cha_site[:self_owner], explicit: !self_implicit)
        return cha_self_code(plan, cha_site[:self_owner], name, d, recv, argv) if plan
      end
    end
    # Still POLY: try the call-site fallback: the receiver traced (trace_new_target)
    # to one exact class. Exact owner match only (no MRO walk), so an inherited
    # method misses and keeps dispatch.
    # The trace sources are a fresh `.new` (a Ruby guarantee), a ClassLayout ivar
    # hint, or a ClassAnnotations argument (whole-program facts, not proofs), so
    # every hit gets a runtime mrb_obj_class check with an mrb_funcall fallback.
    typed = false
    via_element = false
    inherited_typed = false
    class_world_typed = false
    class_world_self = false
    exact_class_dispatch = false
    user_receiver_union = false
    exact_via_record = false
    exact_via_lcf = false
    lcf_nilable = false
    exact_via_flow = false
    typed_guard_class = nil
    ivar_accessor_target = nil
    known_class = nil
    if target.nil? && !self_implicit && irep && (idx || trace_idx)
      proof_idx = idx || trace_idx
      proof_reg = unshift_proof_reg(trace_receiver_reg || d, trace_reg_offset)
      cur_enter = irep.enter
      cur_mand = cur_enter ? cur_enter.enter_fields.first : 0
      cur_arg_classes = owner_def && @class_annotations[irep.label]&.args
      ivar_classes = owner_def && @class_layout[owner_def.owner]
      # CHAINED_ACCESSOR_SUPPORT: passing @class_layout/@registry lets TYPED resolve
      # multi-level accessor chains (`@state.screen.foo`); see trace_new_target.
      known_class = trace_new_target(irep, proof_idx, proof_reg, ivar_classes, cur_mand, cur_arg_classes, owner: owner_def&.owner,
                                      class_layout: @class_layout, registry: @registry,
                                      container_constants: @container_constants,
                                      element_annotations: @element_annotations,
                                      known_owners: @known_owners,
                                      capture_hints: @block_hash_capture_hints,
                                      method_return_class: dispatch_return_class, guarded: true)
      exact_class = known_class && exact_new_receiver_class(irep, proof_idx, proof_reg,
                                                            owner: owner_def&.owner,
                                                            expected_class: known_class)
      # RECORD_HASH_PROOF: a literal-key read of a record Hash whose key only ever holds
      # fresh instances of one class is as exact as a `Klass.new` in this method.
      if exact_class.nil? && (record_class = record_hash_exact_class(irep, proof_idx, proof_reg))
        known_class = exact_class = record_class
        exact_via_record = true
      end
      # LCF_ROW_FLOW: the flow proves the receiver is exactly one LCF kind (or nil, which only
      # raises for this name and is tested below).
      if exact_class.nil? && (lcf_receiver = lcf_exact_receiver(irep, proof_idx, proof_reg, owner_def, name))
        known_class = exact_class = lcf_receiver.first
        exact_via_lcf = true
        lcf_nilable = lcf_receiver.last
      end
      # RETURN_CLASS_TABLE: the receiver is a fresh instance of one class on every path,
      # through a local, an ivar slot or a call whose name only returns such instances.
      if exact_class.nil? && (flow_class = exact_flow_user_class(irep, proof_idx, proof_reg))
        known_class = exact_class = flow_class
        exact_via_flow = true
      end
      # EXACT_CORE_ARMS: a core class the flow proves exact; only the TYPED guard below uses it.
      # EXACT_FLOW_RESULT_CLASS: when the receiver trace names no class at all (a call result such as
      # `h.keys`, `x.to_s`, `r.to_a`), the flow's proof supplies the class; the TYPED lookup below still decides
      # whether any direct target exists, so a class without one changes nothing.
      if known_class.nil? && exact_class.nil? && exact_flow_result_class_enabled?
        known_class = exact_core_arm_class(irep, proof_idx, proof_reg, self_implicit)
      end
      exact_core_typed = exact_class.nil? && !known_class.nil? &&
                         exact_core_arm_class(irep, proof_idx, proof_reg, self_implicit) == known_class
      if exact_class
        exact_target = exact_via_lcf ? lcf_exact_target(name, exact_class) : closed_world_exact_target(name, exact_class)
        if direct_callable?(exact_target, n)
          target = exact_target
          typed = true
          exact_class_dispatch = true
          typed_guard_class = exact_class
        end
      end
    end
    # An RGSS native instance the flow proves exact (an ivar-held Bitmap, Sprite, Window ...) calls
    # its registered entry point directly.
    if target.nil? && !self_implicit && exact_via_flow && NATIVE_WRAPPER_CLASS_ACCESSORS.key?(exact_class) && irep && proof_idx
      native_exact = native_exact_direct_code(name, d, recv, argv, exact_class, legacy_int_proof: true,
                                              int_site: [irep, proof_idx, owner_def, trace_reg_offset])
      return native_exact if native_exact
    end
    # ELEMENT_CLASS_SUPPORT: the same TYPED/IVAR_ACCESSOR resolution fed by the
    # element hint (with_element_hint) for an inlined-loop parameter, which no
    # instruction writes. After the ordinary trace, so that path keeps priority by
    # construction. Everything downstream is shared with TYPED, including the
    # runtime `mrb_class_ptr(...) == mrb_obj_class(M, recv)` check and
    # mrb_funcall fallback, so a wrong element fact costs one failed compare.
    if target.nil? && !self_implicit && known_class.nil? && elem_class_hint
      known_class = elem_class_hint
      via_element = true
    end
    if target.nil? && !self_implicit && known_class
      candidate = core_targets(@registry[name])&.find { |md| md.owner == known_class }
      # A core Ruby method whose name a native also defines is hidden from the registry (core_hidden_defs), so the
      # class's own compiled body is found here instead, when exactly one body names this class and this name.
      candidate ||= hidden_core_candidate(known_class, name)
      # The same two guards as MONO: the class-exact candidate must compile clean
      # and fit the call's argument count.
      if direct_callable?(candidate, n)
        target = candidate
        typed = true
        typed_guard_class = known_class
      elsif candidate&.kind == :ivar_accessor &&
            n == (name.end_with?('=') ? 1 : 0) &&
            ivar_accessor_call_code(candidate.owner, recv, name, d, argv)
        # IVAR_ACCESSOR_DEVIRT: an attr_* candidate has no irep, so it can never take
        # the TYPED branch. Its accessor is provably a bare mrb_iv_get/mrb_iv_set
        # (src/class.c; see MethodDef's `kind`), so it is inlined behind the same
        # runtime guard as TYPED. Arity is 0 for a reader and 1 for a writer (`=`
        # suffix), which is the complete check. For an embedded ivar IVAR_ACCESS
        # (ivar_accessor_call_code) picks the storage; nil leaves the call to dispatch.
        ivar_accessor_target = candidate
      end
      if target.nil? && !ivar_accessor_target
        inherited = closed_world_inherited_target(name, known_class)
        if direct_callable?(inherited, n)
          target = inherited
          typed = true
          inherited_typed = true
          typed_guard_class = known_class
        end
      end
      # CLASS_WORLD_TYPED: the closed-world lookup above found no compiled body (or refused the class). A receiver the
      # class graph states exactly (ClassWorldGate) gets the one Ruby definition its ancestors reach, behind the same
      # runtime class guard as TYPED, instead of the owner call. Any other class keeps the owner call.
      if target.nil? && !ivar_accessor_target && (cw_target = class_world_exact_target(name, known_class)) &&
         direct_callable?(cw_target, n)
        target = cw_target
        typed = true
        class_world_typed = true
        typed_guard_class = known_class
      end
    end
    if !self_implicit && !via_element && !exact_class_dispatch && irep && (idx || trace_idx)
      union_plan = exact_flow_user_union_plan(irep, idx || trace_idx,
                                              unshift_proof_reg(trace_receiver_reg || d, trace_reg_offset), name, n)
      union_plan = nil if union_plan && !self_implicit && !union_plan.all? { |_, t| explicit_call_visible?(name, t) }
      if union_plan
        return user_receiver_union_code(union_plan, name, d, recv, argv) if union_plan.map(&:last).uniq.size > 1

        target = union_plan.first.last
        typed = true
        user_receiver_union = true
      end
    end
    # CLASS_WORLD_SELF: runs last, only where no existing path (LEXICAL_SELF, CHA_SELF, NATIVE_EXACT, ...) gave a target;
    # ClassWorld's exact, final owner gives the ancestor walk. Guarded like CLASS_WORLD_TYPED (the guard is on self's class).
    if target.nil? && self_implicit && lexical_self_ivar_accessor.nil? &&
       (cw_self = class_world_self_target(name, owner_def)) && direct_callable?(cw_self, n)
      target = cw_self
      typed = true
      class_world_typed = true
      class_world_self = true
      typed_guard_class = owner_def.owner
    end
    # A target whose owner this run does not emit (ONLY_OWNERS) has no `_impl`
    # here (LCF::File#to_lcf calling LCF.write_ber would fail to link), so use
    # dynamic dispatch, unless another gem emits it (@other_owners; see
    # emit_decls_header).
    if target && @only_owners && !@only_owners.include?(target.owner)
      copied_owner = "#{target.owner}.singleton"
      module_function_emitted = @only_owners.include?(copied_owner) &&
                                (@registry[target.name] || []).any? do |definition|
                                  definition.kind == :module_function && definition.owner == copied_owner &&
                                    definition.copy_owner == target.owner && definition.copy_irep == target.irep
                                end
      target = nil unless @other_owners&.include?(target.owner) || module_function_emitted
    end

    # INSTALLED_NAME_DEVIRT_GUARD: a name the program aliases or defines outside the registry (an alias in mruby's own Ruby
    # included: mruby-onig-regexp replaces String#gsub) may no longer run the registry body, whatever the receiver's
    # class; a class guard (TYPED) or an exactness proof (EXACT_TYPED) cannot see that.
    target = nil if target && installed_name_blocks_devirt?(name)

    # EXPLICIT_RECEIVER_VISIBILITY: a direct `_impl` call would run a private or protected method that OP_SEND raises for;
    # only a public def whose visibility nothing in the program changes is bound, the rest keeps the checked dispatch.
    unless self_implicit || explicit_call_visible?(name, target)
      target = nil
      ivar_accessor_target = nil unless explicit_call_visible?(name, ivar_accessor_target)
    end

    if target
      impl = cpp_name(target.owner, target.name) + '_impl'
      call_argv, native_note = direct_call_args(target, argv, impl)
      if typed
        if user_receiver_union
          note = "  // USER_RECEIVER_UNION :#{name} -> #{target.owner}##{target.name}, every exact receiver selects this body, " \
                 "direct C++ call with no class guard or fallback#{native_note}\n"
          return "#{note}  #{RegName[d]} = #{impl}(M, #{([recv] + call_argv).join(', ')});\n"
        end
        if exact_class_dispatch
          origin = if exact_via_record then 'record key holds only fresh'
                   elsif exact_via_flow then 'return-class flow: every path holds a fresh'
                   else 'fresh'
                   end
          if exact_via_lcf
            note = "  // LCF_ROW_FLOW :#{name} -> #{target.owner}##{target.name} (the class flow proves the receiver is " \
                   "exactly #{typed_guard_class}#{lcf_nilable ? ' or nil' : ''}), closed-world lookup, direct C++ call " \
                   "with no class guard or by-name send fallback#{native_note}\n"
            call = "#{RegName[d]} = #{impl}(M, #{([recv] + call_argv).join(', ')});"
            return "#{note}  #{call}\n" unless lcf_nilable

            nil_args = argv.empty? ? '' : ", #{argv.size}, #{argv.join(', ')}"
            return "#{note}  if (mrb_nil_p(#{recv})) {\n    #{RegName[d]} = bc2cpp_nomethod_named(M, #{recv}, \"#{name}\"#{nil_args});\n" \
                   "  } else {\n    #{call}\n  }\n"
          end
          note = "  // CLOSED_WORLD_EXACT_CLASS :#{name} -> #{target.owner}##{target.name} " \
                 "(#{origin} #{typed_guard_class}.new; stable class constant and standard constructor), " \
                 "closed-world lookup, direct C++ call with no guard or by-name send fallback#{native_note}\n"
          return "#{note}  #{RegName[d]} = #{impl}(M, #{([recv] + call_argv).join(', ')});\n"
        end

        check_owner = typed_guard_class || target.owner
        check = if elem_members
                  "(#{elem_members.map { |member| exact_class_guard(owner_class_ptr_expr(member), recv) }.join(') || (')})"
                else
                  exact_class_guard(owner_class_ptr_expr(check_owner), recv)
                end
        # EXACT_TYPED_UNGUARDED: the receiver is proven to be exactly check_owner, so
        # the guard below can only be true and its fallback is dead.
        if ((exact_class && exact_class == check_owner) || (exact_core_typed && known_class == check_owner)) && !via_element
          note = "  // EXACT_TYPED :#{name} -> #{target.owner}##{target.name} (receiver proven exactly " \
                 "#{check_owner}), direct C++ call with no guard or by-name send fallback#{native_note}\n"
          # RANGE_COLLECT_DIRECT: a proven Range keeps the Integer-bound helper for its literal block, as the
          # dynamic-send arm does; any other Range takes the compiled body in the helper's else.
          range_call = check_owner == 'Range' && block_core_direct_enabled? && @call_block_expr && block_core_world &&
                       @native_name_sources &&
                       block_core_range_call({ class: 'Range', target: target, impl: impl }, d, recv, call_argv)
          return "  // RANGE_COLLECT_DIRECT :#{name} -- proven Range receiver, literal block: bc2cpp_range_each behind the bound test\n  #{range_call}\n" if range_call

          return "#{note}  #{RegName[d]} = #{impl}(M, #{([recv] + call_argv).join(', ')});\n"
        end

        # ELEMENT_CLASS_SUPPORT: the tag records which fact proved the receiver.
        kind = if class_world_typed then 'CLASS_WORLD_TYPED'
               elsif inherited_typed then 'CLOSED_WORLD_TYPED_INHERITED'
               else via_element ? 'ELEMENT' : 'TYPED'
               end
        traced_note = if class_world_self
                        "self is an instance of #{check_owner}, final and exact in the class graph (ClassWorldGate); " \
                          "ancestor lookup reaches #{target.owner}##{target.name}"
                      elsif class_world_typed
                        "receiver traced to #{check_owner}, exact in the class graph (ClassWorldGate); ancestor " \
                          "lookup reaches #{target.owner}##{target.name}"
                      elsif inherited_typed
                        "receiver traced to #{check_owner}; closed-world lookup proves inherited #{target.owner}##{target.name}"
                      elsif via_element
                        "inlined block element of Array<#{target.owner}>"
                      else
                        "receiver traced to #{target.owner}"
                      end
        note = "  // #{kind} :#{name} -> #{target.owner}##{target.name} (#{traced_note}), " \
               "runtime-class-checked direct C++ call, by-name send fallback#{native_note}\n"
        fallback = typed_fallback ||
                   strict_hint_wrap(via_element ? 'element' : 'typed', d, recv, name, argv, check_owner,
                                    hinted: !(via_element && elem_hint_soft)) do
                     guarded_fallback_line(d, recv, name, argv, [check_owner],
                                           closed_world_site(recv, irep, idx, owner_def, trace_idx: trace_idx,
                                                             trace_insn: insn, trace_reg_offset: trace_reg_offset))
                   end
        "#{note}  if (#{BranchHints.likely(check)}) {\n" \
          "    #{RegName[d]} = #{impl}(M, #{([recv] + call_argv).join(', ')});\n" \
          "  } else {\n" \
          "    #{fallback}" \
          "  }\n"
      elsif module_function_self
        note = "  // MODULE_FUNCTION_SELF :#{name} -> #{target.owner}.singleton##{target.name} " \
               "(the compiled source body runs with its module object as self), direct C++ call " \
               "(no by-name send, no runtime check)#{native_note}\n"
        "#{note}  #{RegName[d]} = #{impl}(M, #{([recv] + call_argv).join(', ')});\n"
      elsif lexical_self
        note = "  // LEXICAL_SELF :#{name} -> #{target.owner}##{target.name} (self, statically " \
               "#{target.owner} -- no subclass exists program-wide), direct C++ call (no by-name send, " \
               "no runtime check)#{native_note}\n"
        note + "  #{RegName[d]} = #{impl}(M, #{([recv] + call_argv).join(', ')});\n"
      elsif embeds_storage?(target.owner)
        # MONO_EMBED_GUARD: MONO says nothing about method_missing: a class answering a
        # name via method_missing (LCF::Array1D/Array2D) adds no registry entry, so
        # MONO may call `impl` on a receiver that is not target.owner. Normally that
        # only touches the wrong iv_tbl (memory-safe), but if target.owner embeds any
        # ivar, GETIV/SETIV cast DATA_PTR(self) unconditionally and a plain RObject
        # receiver makes it a type-confused read (`@db_row.faceset_index` on an
        # Array1D crashed in Game::Actor's accessor). So every MONO call into an
        # embedding class gets the class guard, rather than proving per body that no
        # DATA_PTR is reached.
        cw_site = closed_world_site(recv, irep, idx, owner_def, trace_idx: trace_idx,
                                    trace_insn: insn, trace_reg_offset: trace_reg_offset)
        # CLOSED_WORLD_SELF: LEXICAL_SELF's reasoning for a MONO target. Self is
        # kind_of the owner and the closed world proves it has no subclass, so
        # the guard can only be true.
        if cw_site && cw_site[:self_owner] == target.owner && @closed_world.exact_class?(target.owner)
          note = "  // CLOSED_WORLD_SELF :#{name} -> #{target.owner}##{target.name} (self, exactly " \
                 "#{target.owner}: no subclass in the closed world), direct C++ call#{native_note}\n"
          return note + "  #{RegName[d]} = #{impl}(M, #{([recv] + call_argv).join(', ')});\n"
        end

        # CHA_SELF: the same for a class with subclasses, when none of them can
        # resolve the name elsewhere (cha_self_plan). A descendant's payload is
        # the embedding ancestor's, see select_embeddings.
        cha_plan, = cw_site && cw_site[:self_owner] &&
                    cha_self_plan(name, n, cw_site[:self_owner], explicit: !self_implicit)
        if cha_plan && cha_plan[:arms].empty? && cha_plan[:default].equal?(target)
          note = "  // CLOSED_WORLD_SELF :#{name} -> #{target.owner}##{target.name} (self in " \
                 "#{cw_site[:self_owner]}; class hierarchy analysis: no descendant defines or mixes in " \
                 "the name), direct C++ call#{native_note}\n"
          return note + "  #{RegName[d]} = #{impl}(M, #{([recv] + call_argv).join(', ')});\n"
        end

        # RECORD_HASH_PROOF: the receiver is a record key that only holds fresh instances of
        # target.owner, so the guard can only be true.
        if irep && (idx || trace_idx) &&
           record_hash_exact_class(irep, idx || trace_idx, unshift_proof_reg(trace_receiver_reg || d, trace_reg_offset)) == target.owner
          note = "  // CLOSED_WORLD_EXACT_CLASS :#{name} -> #{target.owner}##{target.name} (record key holds only " \
                 "fresh #{target.owner}.new), direct C++ call with no guard or by-name send fallback#{native_note}\n"
          return "#{note}  #{RegName[d]} = #{impl}(M, #{([recv] + call_argv).join(', ')});\n"
        end

        # The exact receiver proof establishes the same identity the payload guard checks.
        if ENV['BC2CPP_MONO_EXACT_FLOW'] != '0' && !self_implicit && guard_proof_site &&
           exact_flow_class(irep, guard_proof_site, drawing_proof_reg) == target.owner
          note = "  // MONO_EXACT_FLOW :#{name} -> #{target.owner}##{target.name} (receiver proven exactly " \
                 "#{target.owner}), direct C++ call with no class guard#{native_note}\n"
          return "#{note}  #{RegName[d]} = #{impl}(M, #{([recv] + call_argv).join(', ')});\n"
        end

        check = exact_class_guard(owner_class_ptr_expr(target.owner), recv)
        note = "  // MONO_EMBED_GUARD :#{name} -> #{target.owner}##{target.name} (embeds ivars; " \
               "method_missing elsewhere could otherwise mistarget this), runtime-class-checked " \
               "direct C++ call, by-name send fallback#{native_note}\n"
        # STRICT_HINTS: a ClassLayout / annotation / element hint naming this owner makes the else arm an error.
        hinted = strict_hint_enabled?('mono_embed') &&
                 strict_hint_names?(target.owner, irep, idx || trace_idx, trace_receiver_reg || d, trace_reg_offset,
                                    owner_def, elem_hint_soft ? nil : elem_class_hint)
        fallback = strict_hint_wrap('mono_embed', d, recv, name, argv, target.owner, hinted: hinted) do
          guarded_fallback_line(d, recv, name, argv, [target.owner], cw_site)
        end
        body = "    #{RegName[d]} = #{impl}(M, #{([recv] + call_argv).join(', ')});\n"
        "#{note}  if (#{BranchHints.likely(check)}) {\n" \
          "#{body}" \
          "  } else {\n" \
          "    #{fallback}" \
          "  }\n"
      else
        # target.owner embeds no ivar, so a wrong receiver is no memory hazard, but it still
        # must raise: see MONO_RECEIVER_PROOF.
        call = "#{RegName[d]} = #{impl}(M, #{([recv] + call_argv).join(', ')});"
        proof = mono_receiver_proof(name, target, recv: recv, self_implicit: self_implicit, owner_def: owner_def,
                                    irep: irep, idx: guard_proof_site, reg: drawing_proof_reg)
        nil_arm = proof == :nilable && mono_nil_arm(d, recv, name, argv)
        if nil_arm
          return "  // MONO_NILABLE :#{name} -> #{target.owner}##{target.name} (receiver nil or proven to reach " \
                 "#{target.owner}), nil test then direct C++ call#{native_note}\n" \
                 "  if (mrb_nil_p(#{recv})) {\n    #{nil_arm}  } else {\n    #{call}\n  }\n"
        end
        unless proof == :proven
          cw_site = closed_world_site(recv, irep, idx, owner_def, trace_idx: trace_idx,
                                      trace_insn: insn, trace_reg_offset: trace_reg_offset)
          unless mono_guardable_owner?(target.owner)
            # guarded_fallback_line's proofs read `listed` as the classes a guard took out; with no guard the
            # receiver may still reach target, so only the plain send is right.
            return "  // MONO_UNPROVEN :#{name} -> #{target.owner}##{target.name} (no class to guard), by-name send\n" \
                   "  #{dynamic_dispatch_line(d, recv, name, argv)}"
          end
          check, listed = mono_receiver_check(target.owner, recv)
          fallback = guarded_fallback_line(d, recv, name, argv, listed, cw_site)
          return "  // MONO_GUARD :#{name} -> #{target.owner}##{target.name} (receiver unproven), " \
                 "runtime-class-checked direct C++ call, by-name send fallback#{native_note}\n" \
                 "  if (#{BranchHints.likely(check)}) {\n    #{call}\n" \
                 "  } else {\n    #{fallback}  }\n"
        end
        note = "  // MONO :#{name} -> #{target.owner}##{target.name}, direct C++ call (no by-name send)" \
               "#{native_note}\n"
        # PROVEN_MISS: MONO trusts the name alone, so a receiver proven to be another class
        # would run this owner's body instead of raising.
        miss = proven_miss_marker(name, d, recv, irep, idx, trace_idx, owner_def, self_implicit, trace_receiver_reg,
                                  trace_reg_offset)
        note + miss + "  #{RegName[d]} = #{impl}(M, #{([recv] + call_argv).join(', ')});\n"
      end
    elsif lexical_self_ivar_accessor
      # LEXICAL_SELF_IVAR_ACCESSOR codegen: no guard, no fallback; IVAR_ACCESS picks
      # the storage.
      owner = lexical_self_ivar_accessor.owner
      ivar = name.chomp('=')
      storage = embed_type(owner, ivar) ? 'embedded struct field' : 'mrb_iv_get/mrb_iv_set'
      kind = name.end_with?('=') ? 'attr_writer' : 'attr_reader'
      note = "  // LEXICAL_SELF_IVAR_ACCESSOR :#{name} -> #{owner}#@#{ivar} (self, statically #{owner}), " \
             "#{kind} devirtualized to a direct #{storage} access (no _impl, no by-name send, no runtime " \
             "check) -- see MethodDef's own kind: :ivar_accessor comment for the real " \
             "3rd/mruby/src/class.c citation this reproduces exactly.\n"
      "#{note}  #{ivar_accessor_call_code(owner, recv, name, d, argv, self_of_klass: true)}\n"
    elsif ivar_accessor_target
      # IVAR_ACCESSOR_DEVIRT codegen (see the branch above): guarded like TYPED, since
      # the real class may differ from the trace (subclass, reassigned constant), with
      # an mrb_funcall fallback.
      owner = ivar_accessor_target.owner
      check = exact_class_guard(owner_class_ptr_expr(owner), recv)
      # ELEMENT_CLASS_SUPPORT: same tag as the TYPED branch.
      traced_note = via_element ? "inlined block element of Array<#{owner}>" : "receiver traced to #{owner}"
      ivar = name.chomp('=')
      # An embedded ivar goes through its synthesized accessor (IVAR_ACCESS).
      storage = if embed_type(owner, ivar) then 'synthesized struct accessor'
                elsif name.end_with?('=') then 'mrb_iv_set'
                else 'mrb_iv_get'
                end
      kind = name.end_with?('=') ? 'attr_writer' : 'attr_reader'
      note = "  // IVAR_ACCESSOR#{via_element ? '/ELEMENT' : ''} :#{name} -> #{owner}#@#{ivar} (#{traced_note}), " \
             "#{kind} devirtualized to a direct #{storage} (no by-name send) -- see " \
             "MethodDef's own kind: :ivar_accessor comment for the real 3rd/mruby/src/class.c " \
             "citation this reproduces exactly (a writer yields the assigned value).\n"
      # EXACT_TYPED_UNGUARDED: proven exactly `owner`, so the guard can only be true.
      if exact_class && exact_class == owner && !via_element
        return "#{note.sub('receiver traced to', 'receiver proven exactly')}  " \
               "#{ivar_accessor_call_code(owner, recv, name, d, argv)}\n"
      end

      fallback = strict_hint_wrap('ivar_accessor', d, recv, name, argv, owner, hinted: !(via_element && elem_hint_soft)) do
        guarded_fallback_line(d, recv, name, argv, [owner],
                              closed_world_site(recv, irep, idx, owner_def, trace_idx: trace_idx,
                                                trace_insn: insn, trace_reg_offset: trace_reg_offset))
      end
      "#{note}  if (#{BranchHints.likely(check)}) {\n" \
        "    #{ivar_accessor_call_code(owner, recv, name, d, argv, indent: '    ')}\n" \
        "  } else {\n" \
        "    #{fallback}" \
        "  }\n"
    else
      # Inlined block bodies pass no `idx` (their registers are shifted) but carry
      # the unshifted site in `trace_idx`/`trace_reg_offset`, as the other proofs use it.
      constant_site_idx = idx || trace_idx
      # One receiver proof for every arm wrapper below (registered expression, poly chain tail, final send).
      exact_reg = unshift_proof_reg(trace_receiver_reg || d, trace_reg_offset)
      exact_site = !self_implicit && irep && exact_core_site(irep, constant_site_idx, exact_reg, argv, trace_reg_offset,
                                                             exact_class, recv: recv, name: name, owner_def: owner_def, dest: d)
      # CORE_SELF_EXACT: a bare send on `self` in a compiled core body, receiver register 0.
      if self_implicit && irep && idx && trace_reg_offset.zero? && call_receiver.nil? && @closed_world.nil?
        exact_site = exact_core_site(irep, idx, 0, argv, 0, nil, recv: recv, name: name, owner_def: owner_def, dest: d)
        exact_site[:implicit_self] = true if exact_site
      end
      if builtin_native_expression_send
        exact_entry = if exact_class && known_class
                        native_expression_entries.find do |entry|
                          entry[:owner][:class_name] == known_class && entry[:arity] == argv.length
                        end
                      end
        if exact_entry
          expression = IntBoxOutline.size_boxed(exact_entry[:expression]).gsub('recv', recv)
          expression = expression.gsub('BC2CPP_ARG0', argv.fetch(0)) if exact_entry[:arity] == 1
          return "  // CLOSED_WORLD_NATIVE_EXACT :#{name} -> #{known_class} native body; " \
                 "fresh exact-class receiver, no dispatch fallback\n" \
                 "  #{RegName[d]} = #{expression};\n"
        end

        union = !self_implicit && native_expression_union_code(name, d, recv, argv, irep, constant_site_idx, exact_reg)
        return union if union

        return with_exact_core_site(exact_site) do
          compile_native_primitive_send(name, d, recv, argv, proof: [irep, guard_proof_site, owner_def&.owner])
        end
      end

      # A literal-block send (compile_direct_block_send) is a SENDB at the site.
      # NATIVE_SINGLETON_DIRECT (codegen_constant_object.rb): a declared native singleton method called directly.
      if (direct_fn = native_singleton_direct_fn(name, n, self_implicit, irep, constant_site_idx,
                                                 unshift_proof_reg(trace_receiver_reg || d, trace_reg_offset)))
        return "  // NATIVE_SINGLETON_DIRECT :#{name} -> #{direct_fn} (sig/bc2cpp/core.rbs native_singletons), " \
               "direct C call without by-name send.\n" \
               "  r#{d} = #{direct_fn}(M, #{recv});\n"
      end
      constant_ops = @call_block_expr ? %i[SEND0 SEND SSEND0 SSEND SENDB SSENDB] : %i[SEND0 SEND SSEND0 SSEND]
      if !self_implicit && irep && constant_site_idx && @closed_world &&
         constant_ops.include?(BytecodeIR.for(irep).source_at(constant_site_idx).op)
        # A send inside a rescue or ensure range reads its receiver through the handler edges.
        constant_owner = constant_object_owner(irep, constant_site_idx,
                                               unshift_proof_reg(trace_receiver_reg || d, trace_reg_offset),
                                               owner_def&.owner, through_handlers: true)
        constant_code = constant_object_send_code(name, n, d, recv, argv, constant_owner) if constant_owner
        return constant_code if constant_code

        constant_object_debug(name, n, owner_def&.owner, constant_owner) if constant_owner

        native_code = constant_owner && native_exact_direct_code(name, d, recv, argv, "#{constant_owner}.singleton",
                                                                      int_site: [irep, new_proof_idx, owner_def, trace_reg_offset])
        return native_code if native_code
      end

      # NATIVE_SINGLETON_CALL: `File.exist?` and the other native singleton functions of a stable
      # constant, called through a per-site method cache instead of a by-name send.
      if !self_implicit && irep && constant_site_idx && @closed_world &&
         %i[SEND0 SEND].include?(BytecodeIR.for(irep).source_at(constant_site_idx).op)
        singleton_code = native_singleton_call_code(name, n, d, recv, argv, irep, constant_site_idx,
                                                    unshift_proof_reg(trace_receiver_reg || d, trace_reg_offset),
                                                    owner_def&.owner, constant_owner)
        return singleton_code if singleton_code
      end

      if %i[SEND0 SEND SSEND0 SSEND].include?(insn.op)
        class_arg_proven = call_arguments.nil? &&
                           kernel_class_argument_proven?(name, argv, irep, constant_site_idx, trace_reg_offset, owner_def)
        kernel_code = kernel_direct_code(name, d, recv, argv, self_implicit, class_arg_proven: class_arg_proven)
        return kernel_code if kernel_code

        to_enum_code = to_enum_any_receiver_line(d, recv, name, argv)
        return to_enum_code if to_enum_code
      end

      if name == 'call' && !self_implicit && call_receiver.nil?
        call_code = block_param_call_code(irep, new_proof_idx, new_proof_reg, d, recv, argv)
        return call_code if call_code
      end

      if !self_implicit && call_receiver.nil? && @native_name_sources
        rest_code = rest_param_native_code(irep, new_proof_idx, new_proof_reg, name, d, recv, argv)
        return rest_code if rest_code
      end

      # FLOW_CORE_DIRECT: a flow-proven core receiver has no user class to chain for.
      flow_core = exact_site && with_exact_core_site(exact_site) { flow_core_direct_line(d, recv, name, argv) }
      return flow_core if flow_core

      native_exact = guard_proof_site && exact_site && with_exact_core_site(exact_site) { flow_native_direct_line(d, recv, name, argv) }
      return native_exact if native_exact

      cw_site = closed_world_site(recv, irep, idx, owner_def, trace_idx: trace_idx,
                                  trace_insn: insn, trace_reg_offset: trace_reg_offset)
      # SUBTREE_DISPATCH: a receiver hinted to one closed subtree dispatches over that subtree only.
      unless self_implicit || via_element || exact_site
        subtree_reg = unshift_proof_reg(trace_receiver_reg || d, trace_reg_offset)
        subtree = compile_subtree_dispatch(name, n, d, recv, argv, irep, idx || trace_idx, subtree_reg, owner_def,
                                           cw_site)
        return subtree if subtree
      end
      poly = with_exact_core_site(exact_site) do
        compile_poly_small_n(name, d, recv, argv, n, closed_world_site: cw_site) ||
          compile_poly_table(name, d, recv, argv, n, closed_world_site: cw_site)
      end
      return poly if poly

      candidates = poly_candidates(name, n) || []
      definitions = @registry[name] || []
      lone_accessor = definitions.size == 1 && definitions.first.kind == :ivar_accessor && definitions.first.irep.nil?
      path = if devirt_blocked_name?(name)
               'dynamic_runtime_definition_guard'
             elsif definitions.empty?
               'dynamic_no_registered_definition'
             elsif definitions.size < 2 && !lone_accessor
               'dynamic_single_registered_definition'
             elsif candidates.size > POLY_TABLE_MAX
               'dynamic_candidate_limit'
             elsif candidates.size > POLY_SMALL_N_MAX &&
                   candidates.reject { |candidate| candidate.kind == :ivar_accessor && candidate.irep.nil? }.size <= POLY_SMALL_N_MAX
               'dynamic_table_threshold'
             else
               'dynamic_no_complete_candidate_set'
             end
      receiver_fact = if self_implicit
                        'implicit_self_unresolved'
                      elsif via_element
                        'element_class_hint'
                      elsif known_class
                        'traced_class_no_direct_target'
                      elsif idx || trace_idx
                        'receiver_class_unresolved'
                      else
                        'receiver_class_unavailable'
                      end
      receiver_origin = if receiver_fact == 'receiver_class_unresolved'
                          receiver_trace_origin(irep, idx || trace_idx,
                                               unshift_proof_reg(trace_receiver_reg || d, trace_reg_offset))
                        end
      diag = poly_diagnostic(name, n, path, candidates, receiver: receiver_fact, origin: receiver_origin)
      note = "  // POLY :#{name} -- real dynamic dispatch, receiver's runtime class decides\n"
      miss = proven_miss_marker(name, d, recv, irep, idx, trace_idx, owner_def, self_implicit, trace_receiver_reg,
                                trace_reg_offset, exact_class: exact_class)
      line = with_exact_core_site(exact_site) { native_direct_dynamic_line(d, recv, name, argv) }
      # CORE_EXACT_DIRECT: no dispatch is left, so the site is not a dynamic one to diagnose.
      return "  #{line}" if line.start_with?(CORE_EXACT_DIRECT_NOTE)
      # TO_ENUM_DIRECT: the Enumerator is built in place, the checked arm's else is a guard violation.
      return "  #{line}" if line.include?(TO_ENUM_DIRECT_NOTE)

      # OUTSIDE_OWNER_CALL: a bare send whose every answering class the closed world names. Its arm wrappers
      # (BLOCK_CORE_DIRECT's proven-receiver arm) read the same receiver proof as the line above.
      bare = with_exact_core_site(exact_site) { outside_owner_bare_line(d, recv, name, argv, cw_site) }
      return "#{miss}  #{bare}" if bare

      "#{diag}#{note}#{miss}  #{line}"
    end
  end

  # Keep the Array and Integer native arms separate from target/receiver dispatch planning.
  def compile_primitive_send_cases(name, n, d, recv, argv, self_implicit, irep, new_proof_idx, new_proof_reg)
    if name == '[]' && n == 2 && builtin_class_send_safe?(name, %w[Array])
      start, length = argv
      fallback = dynamic_dispatch_line(d, recv, name, argv)
      return <<~CPP
          // ARRAY_SLICE_READ :[] -- exact Array and Fixnum slice only; preserve coercion and overrides
          if (mrb_array_p(#{recv}) && mrb_obj_ptr(#{recv})->c == M->array_class &&
              mrb_fixnum_p(#{start}) && mrb_fixnum_p(#{length}) &&
              !ARY_SHARED_P(mrb_ary_ptr(#{recv})) && mrb_fixnum(#{length}) >= 0 &&
              mrb_fixnum(#{length}) <= 10) {
            mrb_int bc2cpp_slice_start = mrb_fixnum(#{start});
            mrb_int bc2cpp_slice_length = mrb_fixnum(#{length});
            mrb_int bc2cpp_slice_array_length = ary_size(#{recv});
            if (bc2cpp_slice_start < 0 && bc2cpp_slice_start >= -bc2cpp_slice_array_length) {
              bc2cpp_slice_start += bc2cpp_slice_array_length;
            }
            if (bc2cpp_slice_start < 0 || bc2cpp_slice_array_length < bc2cpp_slice_start ||
                bc2cpp_slice_length < 0) {
              #{RegName[d]} = mrb_nil_value();
            } else {
              if (bc2cpp_slice_length > bc2cpp_slice_array_length - bc2cpp_slice_start) {
                bc2cpp_slice_length = bc2cpp_slice_array_length - bc2cpp_slice_start;
              }
              if (bc2cpp_slice_length == 0) {
                #{RegName[d]} = mrb_ary_new(M);
              } else {
                #{RegName[d]} = mrb_ary_new_from_values(M, bc2cpp_slice_length,
                    ary_items(#{recv}) + bc2cpp_slice_start);
              }
            }
          } else {
            #{fallback.chomp}
          }
      CPP
    end

    if name == '[]=' && n == 3 && builtin_class_send_safe?(name, %w[Array])
      # Array slice writes (optcarrot's mapper bank switches): mrb_ary_splice is the
      # public native body of this three-argument form. Only exact Arrays with
      # fixnum start/length; coercion, subclasses and non-Arrays keep dispatch.
      # Array#[]= returns the replacement, mrb_ary_splice the receiver.
      start, length, replacement = argv
      fallback = dynamic_dispatch_line(d, recv, name, argv)
      return <<~CPP
          // ARRAY_SLICE_WRITE :[]= -- exact Array and fixnum indices only; preserve coercion and overrides
          if (mrb_array_p(#{recv}) && mrb_obj_ptr(#{recv})->c == M->array_class &&
              mrb_fixnum_p(#{start}) && mrb_fixnum_p(#{length})) {
            bc2cpp_ary_splice(M, #{recv}, mrb_fixnum(#{start}), mrb_fixnum(#{length}), #{replacement});
            #{RegName[d]} = #{replacement};
          } else {
            #{fallback.chomp}
          }
      CPP
    end

    if name == 'push' && n == 1 && builtin_class_send_safe?(name, %w[Array]) && !self_never_array?(self_implicit, irep, new_proof_idx)
      value = argv.first
      exact_push = exact_array_push_code(irep, new_proof_idx, new_proof_reg, self_implicit, name, d, recv, value)
      return exact_push if exact_push

      fallback = dynamic_dispatch_line(d, recv, name, argv)
      return <<~CPP
          // ARRAY_PUSH :push -- exact base Array and one value; preserve overrides and other arities
          if (#{BranchHints.likely("mrb_array_p(#{recv}) && mrb_obj_ptr(#{recv})->c == M->array_class")}) {
            bc2cpp_ary_push(M, #{recv}, #{value});
            #{RegName[d]} = #{recv};
          } else {
            #{fallback.chomp}
          }
      CPP
    end

    if ['+', '-', '*'].include?(name) && n == 1 && builtin_class_send_safe?(name, %w[Integer Numeric])
      call = numeric_slow_call(name, d, recv, argv, float: numeric_slow_float_safe?(name))
      return <<~CPP
          // FIXNUM_ARITHMETIC :#{name} -- NUMERIC_SLOW_PATH (ADR 0292): mruby's own Integer/Float body, by-name call only inside the helper
          #{call.chomp}
      CPP
    end

    # INTEGER_LSHIFT: `bits << n` on two Integers uses mrb_num_shift, the kernel
    # Integer#<< calls (src/numeric.c int_lshift), so zero shifts, negative counts
    # and the width limit match. MRB_INT_MIN counts and overflow (bigint or
    # RangeError) take ordinary dispatch, which also keeps bigints out of C on
    # 32-bit mrb_int builds. Placed next to the exact-Array push arm, so a site
    # that was ARRAY_PUSH-only stays so when Integer#<< is overridden in Ruby.
    if name == '<<' && n == 1 && builtin_class_send_safe?(name, %w[Integer])
      value = argv.first
      exact_push = builtin_class_send_safe?(name, %w[Array]) &&
                   exact_array_push_code(irep, new_proof_idx, new_proof_reg, self_implicit, name, d, recv, value)
      return exact_push if exact_push

      fallback = numeric_slow_call(name, d, recv, argv).chomp
      array_arm = ''
      if builtin_class_send_safe?(name, %w[Array])
        array_arm = <<~CPP
            // ARRAY_PUSH :<< -- exact Array only; preserve subclass and override dispatch
            if (mrb_array_p(#{recv}) && mrb_obj_ptr(#{recv})->c == M->array_class) {
              bc2cpp_ary_push(M, #{recv}, #{value});
              #{RegName[d]} = #{recv};
            } else\x20
        CPP
      end
      # Both arms at once meet Arrays and Integers alike, so only a lone Integer arm is hinted.
      shift_ok = "mrb_integer_p(#{recv}) && mrb_integer_p(#{value}) && mrb_integer(#{value}) != MRB_INT_MIN"
      shift_ok = BranchHints.likely(shift_ok) if array_arm.empty?
      return <<~CPP
          #{array_arm.chomp}// INTEGER_LSHIFT :<< -- two immediate Integers inline; overflow to a bigint, a bigint receiver and other classes take NUMERIC_SLOW_PATH
          if (#{shift_ok}) {
            mrb_int bc2cpp_shl_v = mrb_integer(#{recv}), bc2cpp_shl_w = mrb_integer(#{value}), bc2cpp_shl_out;
            if (bc2cpp_shl_w == 0 || bc2cpp_shl_v == 0) {
              #{RegName[d]} = #{recv};
            } else if (mrb_num_shift(M, bc2cpp_shl_v, bc2cpp_shl_w, &bc2cpp_shl_out)) {
              #{RegName[d]} = mrb_int_value(M, bc2cpp_shl_out);
            } else {
              #{fallback}
            }
          } else {
            #{fallback}
          }
      CPP
    end

    integer_unary = compile_integer_unary(name, n, d, recv, argv)
    return integer_unary if integer_unary

    if name == '<<' && n == 1 && builtin_class_send_safe?(name, %w[Array])
      value = argv.first
      exact_push = exact_array_push_code(irep, new_proof_idx, new_proof_reg, self_implicit, name, d, recv, value)
      return exact_push if exact_push

      fallback = dynamic_dispatch_line(d, recv, name, argv)
      return <<~CPP
          // ARRAY_PUSH :<< -- exact Array only; preserve subclass and override dispatch
          if (#{BranchHints.likely("mrb_array_p(#{recv}) && mrb_obj_ptr(#{recv})->c == M->array_class")}) {
            bc2cpp_ary_push(M, #{recv}, #{value});
            #{RegName[d]} = #{recv};
          } else {
            #{fallback.chomp}
          }
      CPP
    end

    if ['%', '&', '|', '^'].include?(name) && n == 1 && native_only_mono?(name)
      left, right = recv, argv.first
      fallback = numeric_slow_call(name, d, recv, argv)
      operation = if name == '%'
                    <<~CPP.chomp
                      mrb_int bc2cpp_mod_left = mrb_fixnum(#{left});
                      mrb_int bc2cpp_mod_right = mrb_fixnum(#{right});
                      // MOD_POW2_CONSTANT: floor modulo by a positive power of two is the low-bit
                      // mask for either sign; the test folds away unless the divisor is a constant.
                      if (__builtin_constant_p(bc2cpp_mod_right) && bc2cpp_mod_right > 0 &&
                          (bc2cpp_mod_right & (bc2cpp_mod_right - 1)) == 0) {
                        #{RegName[d]} = mrb_fixnum_value(bc2cpp_mod_left & (bc2cpp_mod_right - 1));
                      } else if (bc2cpp_mod_left == MRB_INT_MIN && bc2cpp_mod_right == -1) {
                        #{RegName[d]} = mrb_fixnum_value(0);
                      } else {
                        mrb_int bc2cpp_mod_value = bc2cpp_mod_left % bc2cpp_mod_right;
                        if ((bc2cpp_mod_left < 0) != (bc2cpp_mod_right < 0) && bc2cpp_mod_value != 0) {
                          bc2cpp_mod_value += bc2cpp_mod_right;
                        }
                        #{RegName[d]} = mrb_fixnum_value(bc2cpp_mod_value);
                      }
                    CPP
                  else
                    "#{RegName[d]} = #{TaggedFixnum.bitop(left, name, right)};"
                  end
      return <<~CPP
          // FIXNUM_BINARY :#{name} -- fixnum-only native semantics; bigint and other classes take NUMERIC_SLOW_PATH
          if (#{BranchHints.likely("#{TaggedFixnum.pair(left, right)}#{' && mrb_fixnum(' + right + ') != 0' if name == '%'}")}) {
            #{operation}
          } else {
            #{fallback.chomp}
          }
      CPP
    end

    if name == '>>' && n == 1 && builtin_class_send_safe?(name, %w[Integer Numeric])
      value, width = recv, argv.first
      fallback = numeric_slow_call(name, d, recv, argv)
      return <<~CPP
          // FIXNUM_SHIFT :>> -- guarded shifts; overflow and non-Fixnum cases take NUMERIC_SLOW_PATH
          {
          mrb_bool bc2cpp_shift_fast = FALSE;
          mrb_int bc2cpp_shift_result = 0;
          if (#{BranchHints.likely("mrb_fixnum_p(#{value}) && mrb_fixnum_p(#{width})")}) {
            mrb_int bc2cpp_shift_value = mrb_fixnum(#{value});
            mrb_int bc2cpp_shift_width = mrb_fixnum(#{width});
            if (bc2cpp_shift_width == 0) {
              bc2cpp_shift_result = bc2cpp_shift_value;
              bc2cpp_shift_fast = TRUE;
            } else if (bc2cpp_shift_width > 0) {
              if (bc2cpp_shift_width >= MRB_INT_BIT - 1) {
                bc2cpp_shift_result = bc2cpp_shift_value < 0 ? -1 : 0;
              } else {
                bc2cpp_shift_result = bc2cpp_shift_value >> bc2cpp_shift_width;
              }
              bc2cpp_shift_fast = TRUE;
            } else if (bc2cpp_shift_width != MRB_INT_MIN) {
              if (bc2cpp_shift_value == 0) {
                bc2cpp_shift_fast = TRUE;
              } else {
                mrb_int bc2cpp_left_width = -bc2cpp_shift_width;
                if (bc2cpp_left_width <= MRB_INT_BIT - 1 &&
                    !(bc2cpp_shift_value > 0 && bc2cpp_shift_value > (MRB_INT_MAX >> bc2cpp_left_width)) &&
                    !(bc2cpp_shift_value < 0 && bc2cpp_shift_value < (MRB_INT_MIN >> bc2cpp_left_width))) {
                  if (bc2cpp_left_width == MRB_INT_BIT - 1) {
                    bc2cpp_shift_result = MRB_INT_MIN;
                  } else if (bc2cpp_shift_value > 0) {
                    bc2cpp_shift_result = bc2cpp_shift_value << bc2cpp_left_width;
                  } else {
                    bc2cpp_shift_result = bc2cpp_shift_value * ((mrb_int)1 << bc2cpp_left_width);
                  }
                  bc2cpp_shift_fast = TRUE;
                }
              }
            }
          }
          if (#{BranchHints.likely('bc2cpp_shift_fast')}) {
            #{RegName[d]} = FIXABLE(bc2cpp_shift_result) ? mrb_fixnum_value(bc2cpp_shift_result) : mrb_int_value(M, bc2cpp_shift_result);
          } else {
            #{fallback.chomp}
          }
          }
      CPP
    end

    if ['<', '<=', '>', '>='].include?(name) && n == 1 && native_only_mono?(name)
      left, right = recv, argv.first
      fallback = numeric_slow_call(name, d, recv, argv)
      operator = { '<' => '<', '<=' => '<=', '>' => '>', '>=' => '>=' }.fetch(name)
      return <<~CPP
          // FIXNUM_COMPARE :#{name} -- fixnum-only native comparison; Float, bigint and other classes take NUMERIC_SLOW_PATH
          if (#{BranchHints.likely(TaggedFixnum.pair(left, right))}) {
            #{RegName[d]} = mrb_bool_value(#{TaggedFixnum.compare(left, operator, right)});
          } else {
            #{fallback.chomp}
          }
      CPP
    end

    if name == 'slice!' && n == 2 && builtin_class_send_safe?(name, %w[Array])
      start, length = argv
      fallback = dynamic_dispatch_line(d, recv, name, argv)
      return <<~CPP
          // ARRAY_PREFIX_SLICE_WRITE :slice! -- exact Array, zero start, nonnegative fixnum length
          if (mrb_array_p(#{recv}) && mrb_obj_ptr(#{recv})->c == M->array_class &&
              !mrb_frozen_p(mrb_obj_ptr(#{recv})) && mrb_fixnum_p(#{start}) &&
              mrb_fixnum(#{start}) == 0 && mrb_fixnum_p(#{length}) && mrb_fixnum(#{length}) >= 0) {
            mrb_value bc2cpp_slice_receiver = #{recv};
            mrb_int bc2cpp_slice_len = mrb_fixnum(#{length});
            mrb_int bc2cpp_array_len = ary_size(bc2cpp_slice_receiver);
            if (bc2cpp_slice_len > bc2cpp_array_len) bc2cpp_slice_len = bc2cpp_array_len;
            #{RegName[d]} = mrb_ary_new_from_values(M, bc2cpp_slice_len, ary_items(bc2cpp_slice_receiver));
            mrb_ary_splice(M, bc2cpp_slice_receiver, 0, bc2cpp_slice_len, mrb_undef_value());
          } else {
            #{fallback.chomp}
          }
      CPP
    end

    nil
  end

  # SELF_NOT_ARRAY: the class flow proves an implicit receiver is no Array, so the ARRAY_PUSH arm is dead and the send
  # takes the ordinary self-call path. BC2CPP_SELF_NOT_ARRAY=0 keeps the arm.
  def self_never_array?(self_implicit, irep, idx)
    return false unless self_implicit && irep && idx && ENV['BC2CPP_SELF_NOT_ARRAY'] != '0'

    mask = exact_flow_mask(irep, idx, 0)
    !mask.nil? && mask.positive? && (mask & (NumericFlow::ARR | NumericFlow::OTHER)).zero?
  end

  # The argument list of a direct `_impl` call to `target` and the note naming
  # any unboxed positions.
  def direct_call_args(target, argv, impl)
    # NATIVE_ARGS call-site half: the callee's `_impl` takes mrb_int/mrb_sym
    # for retyped positions (C++ has no implicit conversion from mrb_value), so
    # call_argv unboxes them here with mrb_as_int/mrb_obj_to_sym, the coercions
    # mrb_get_args "i"/"n" use in the entry wrapper (same TypeError). It wraps
    # whatever expression argv holds (e.g. `-weapon_sp_cost`).
    # native_arg_types is asked for t_mand positions only; NATIVE_ARGS never
    # names optional-arg methods.
    t_irep = @ireps.fetch(target.irep)
    t_mand = mandatory_arity(t_irep)
    t_opt = optional_arity(t_irep)
    call_types = native_arg_types(target, t_mand)
    call_argv = Array.new(argv.size) do |i|
      a = argv[i]
      case call_types[i]
      when :fixnum then fixnum_arg_unbox?(a) ? "mrb_fixnum(#{a})" : "mrb_as_int(M, #{a})"
      when :symbol then "mrb_obj_to_sym(M, #{a})"
      else a
      end
    end
    # CALLSITE_OPTIONAL_ARG_SUPPORT: `_impl` always takes all optionals, so omitted
    # trailing ones get mrb_nil_value() placeholders (as the entry wrapper does;
    # never read), plus the `bc2cpp_given_opt` literal `argv.size - t_mand`.
    if t_opt.positive?
      call_argv += Array.new(t_mand + t_opt - argv.size, 'mrb_nil_value()')
      call_argv << (argv.size - t_mand).to_s
    end
    native_positions = nil
    call_types.each_index { |i| (native_positions ||= []) << i + 1 if call_types[i] }
    native_note = native_positions.nil? ? '' : " (position#{'s' unless native_positions.one?} " \
                                                  "#{native_positions.join(', ')} unboxed here to match " \
                                                  "#{impl}'s own native argument type)"
    [call_argv, native_note]
  end

  # FIXNUM_ARG_UNBOX: a NATIVE_ARGS position holds a Fixnum at every SEND site of the name (ENTRY_ARG_CALLSITE_PROOF
  # rule 9), so a site register passed there reads with mrb_fixnum. Any other expression (a C local of a helper arm)
  # keeps mrb_as_int. BC2CPP_FIXNUM_ARG_UNBOX=0 keeps mrb_as_int everywhere.
  def fixnum_arg_unbox?(arg)
    fixnum_arg_unbox_on? && arg.match?(/\Ar\d+\z/)
  end

  def fixnum_arg_unbox_on?
    ENV['BC2CPP_FIXNUM_ARG_UNBOX'] != '0'
  end

  # Prove the first implementation in a receiver's inherited lookup chain. An
  # exact runtime class guard handles subclasses; this proof only needs a stable
  # receiver constant and a complete, mixin-free chain up to the defining owner.
  def closed_world_inherited_target(name, receiver_class)
    return nil unless @closed_world&.inherited_lookup_safe?(name, receiver_class)
    return nil if devirt_blocked_name?(name)

    target, known = closed_world_lookup_target(name, receiver_class, Set.new)
    known && target&.owner != receiver_class ? target : nil
  end

  # Nil target is vacuously fine. The registry follows `private`/`public` in the defining body only, so a name any other
  # visibility call could touch (visibility_stable?) is judged at run time.
  def explicit_call_visible?(name, target)
    target.nil? || (target.visibility == :public && (@closed_world.nil? || @closed_world.visibility_stable?(name)))
  end

  # Follow the proven mruby ancestor order: prepended modules, the owner,
  # included modules (latest include first), then the superclass. An unknown or
  # unstable mixin before the first definition makes the lookup ambiguous.
  def closed_world_lookup_target(name, owner, active, self_call: false, any_visibility: false)
    return [nil, false] unless active.add?(owner)
    return [nil, false] if @unknown_mixins.include?(owner)

    # MIXIN_ORDER_UNKNOWN: @prepended_modules / @included_modules list a class's mixins in the order the generator read
    # their sites, which is the run-time order only within one file; across files it follows the require graph. With two
    # or more of them defining the name, which one answers first is not known here, so the lookup is unknown.
    return [nil, false] if mixins_defining(name, @prepended_modules[owner]) > 1 ||
                           mixins_defining(name, @included_modules[owner]) > 1

    Array(@prepended_modules[owner]).reverse.each do |mod|
      return [nil, false] unless @closed_world.stable_constant_identity?(mod)

      target, known = closed_world_lookup_target(name, mod, active.dup, self_call: self_call, any_visibility: any_visibility)
      return [nil, false] unless known
      return [target, true] if target
    end

    definitions = @registry.fetch(name, []).select { |definition| definition.owner == owner }
    unless definitions.empty?
      # CHA_SELF: a self call also reaches a private def, and an attr_* def
      # (no irep) is resolved by its accessor code, not an `_impl`.
      # any_visibility: the caller decides what a non-public def means for its
      # send (unlisted_class_call), and takes an attr_* def as well.
      only = definitions.first
      usable = definitions.one? &&
               (self_call || any_visibility ? (only.irep || (only.kind == :ivar_accessor && only.owner != '<native>')) :
                                              (only.irep && only.visibility == :public))
      return [nil, false] unless usable

      return [definitions.first, true]
    end

    # Included modules follow the class's own methods, so check them after the
    # owner before advancing to its superclass.
    Array(@included_modules[owner]).reverse.each do |mod|
      return [nil, false] unless @closed_world.stable_constant_identity?(mod)

      target, known = closed_world_lookup_target(name, mod, active.dup, self_call: self_call, any_visibility: any_visibility)
      return [nil, false] unless known
      return [target, true] if target
    end

    superclass = @superclass_of[owner]
    superclass = 'Object' if superclass == :none && owner != 'Object'
    return [nil, true] if superclass.nil?

    closed_world_lookup_target(name, superclass, active, self_call: self_call, any_visibility: any_visibility)
  end

  # MIXIN_ORDER_UNKNOWN: how many of +mods+ define +name+, themselves or through the modules they include or prepend.
  def mixins_defining(name, mods)
    Array(mods).count do |mod|
      seen = Set.new
      work = [mod]
      found = false
      until work.empty? || found
        m = work.pop
        next unless seen.add?(m)

        found = @registry.fetch(name, []).any? { |definition| definition.owner == m }
        work.concat(Array(@included_modules[m])).concat(Array(@prepended_modules[m]))
      end
      found
    end
  end

  # DIRECT_CALLABLE: can a call with `n` positional arguments reach `definition`'s compiled `_impl` as a
  # plain direct call? It needs a bytecode body whose signature the direct convention carries, that
  # compiles without an `#error`, and an argument count in [mandatory, mandatory + optional]. The
  # order (signature, compile, count) is part of the contract: compiles_clean? compiles the callee, so
  # it must not run for a signature the direct call cannot express. Natives and attr_* (no irep) are not
  # callable this way; the ivar-accessor and native-direct paths have their own gates.
  # The one hidden core body (core_hidden_defs, by owner and name) with an irep, or nil when there is not exactly one.
  def hidden_core_candidate(owner, name)
    return nil if @compiling_core

    defs = Array(block_core_index[[owner, name]]).select(&:irep)
    defs.one? ? defs.first : nil
  end

  def direct_callable?(definition, n)
    return false unless definition&.irep

    irep = @ireps.fetch(definition.irep)
    pure_mandatory_or_optional_arity?(irep) && compiles_clean?(definition.irep) &&
      n.between?(mandatory_arity(irep), mandatory_arity(irep) + optional_arity(irep))
  end

  # CLASS_WORLD_SELF: an implicit-self send in an instance method of owner C, where ClassWorldGate.self_exact? holds
  # (C exact, final, every ancestor exact): self is an instance of C, so the ancestor walk of class_world_exact_target
  # from C is the lookup. Refused for a singleton or module owner, a self rebound by instance_eval/exec (@self_class_unknown),
  # and a method body that another owner also holds (an alias or copy), since then self's class is not C.
  def class_world_self_target(name, owner_def)
    return nil unless ClassWorldGate.enabled? && owner_def && !@self_class_unknown

    owner = owner_def.owner
    return nil unless ClassWorldGate.self_exact?(owner, ClassWorldGate.world)
    return nil if class_world_irep_owners(owner_def.irep).any? { |o| o != owner }

    class_world_exact_target(name, owner, self_call: true)
  end

  # The owners that hold a definition with this body (irep). A body alias-copied to another class has two.
  def class_world_irep_owners(irep)
    return [] if irep.nil?

    @class_world_irep_owners ||= Hash.new { |h, k| h[k] = [] }.tap do |h|
      @registry.each_value { |defs| defs.each { |d| h[d.irep] << d.owner if d.irep } }
    end
    @class_world_irep_owners[irep].uniq
  end

  # CLASS_WORLD_EXACT_TARGET: the Ruby definition an exact receiver class's lookup reaches, read from the class graph
  # (ClassWorldGate) and its ancestor order. Nil unless the gate answers for the class and every definition of the name
  # sits on one of those ancestors, is a single public compiled body in a class (not a module), and nothing on the
  # chain is a prepend, an unknown mixin, or a name installed at run time. Any other receiver keeps the owner call.
  # BC2CPP_CLASS_WORLD_DIRECT=0 turns it off.
  def class_world_exact_target(name, receiver_class, self_call: false)
    return nil unless ClassWorldGate.enabled?

    world = ClassWorldGate.world
    ancestors = ClassWorldGate.exact_ancestors(receiver_class, world)
    return nil unless ancestors
    return nil if devirt_blocked_name?(name)

    installed = symbol_installed_names
    return nil unless installed && !installed.include?(name)
    return nil if ancestors.any? { |a| @unknown_mixins.include?(a) || !Array(@prepended_modules[a]).empty? }

    defs = @registry.fetch(name, [])
    return nil if defs.empty?
    # A definition on a class outside the chain cannot be reached from an instance of this class; one the graph does
    # not name (a native or unknown owner) could sit anywhere on it, so it refuses.
    return nil if defs.any? { |definition| definition.owner == '<native>' || (!ancestors.include?(definition.owner) && !world.facts.key?(definition.owner)) }

    holder = ancestors.find { |a| defs.any? { |definition| definition.owner == a } }
    return nil unless holder && world.facts[holder]['kind'] == 'class'

    here = defs.select { |definition| definition.owner == holder }
    return nil unless here.one? && here.first.irep && (self_call || here.first.visibility == :public)

    here.first
  end

  # Exact-instance counterpart to closed_world_inherited_target: the receiver
  # is a proven fresh instance, so its own class method may be selected too.
  # accessor: true also answers an attr_reader (no irep), which only the result-class flow reads.
  # GENERIC_NEW_DIRECT: the statements of a construction whose object is `obj` (already allocated with
  # bc2cpp_direct_alloc): the initialize Class#new runs on it. nil when the definers of initialize are not all known.
  def direct_initialize_line(obj, argv, dest)
    owners = generic_new_initialize_owners
    return nil unless owners

    @direct_alloc_used = true # the caller allocates with bc2cpp_direct_alloc, which is declared when this flag is set
    # The initialize Class#new runs after its allocation (mrb_obj_init, class.c), constructor rows included.
    args = argv.empty? ? '0, NULL' : "#{argv.size}, bc2cpp_new_args"
    decl = argv.empty? ? '' : "mrb_value bc2cpp_new_args[] = { #{argv.join(', ')} };\n"
    "#{decl}mrb_obj_init(M, #{obj}, #{args}, #{@call_block_expr || 'mrb_nil_value()'}); /* CLOSED_WORLD construct: initialize */\n"
  end

  # The classes whose instance method `initialize` may answer a construction: every Ruby definer in the registry, every
  # native definer the native owner map names (NATIVE_OWNER_MAP, read as a verdict with core trusted), and BasicObject.
  # nil when a native definer's class is unknown or a prepend could reach it, so the construction keeps mrb_obj_new.
  def generic_new_initialize_owners
    return nil if @registry.fetch('initialize', []).any? { |definition| definition.owner.end_with?('.singleton') }

    natives = native_initialize_owners
    return nil unless natives

    ruby = @registry.fetch('initialize', []).reject { |definition| definition.owner == '<native>' }.map(&:owner)
    (ruby + natives.to_a + ['BasicObject']).uniq.sort.freeze
  end

  # The native classes that define `initialize`, or nil when the map cannot name them all.
  def native_initialize_owners
    map = native_owner_map
    return nil unless map && !map.computed_unknown && map.refusals[:native_prepend].to_i.zero?

    owners = Array(map.by_name['initialize'])
    return nil if owners.include?(NativeOwnerMap::UNKNOWN) || owners.include?(NativeOwnerMap::UNKNOWN_CLASS_TABLE)

    owners.to_set
  end

  def closed_world_exact_target(name, receiver_class, accessor: false)
    return nil unless @closed_world&.stable_class_constant?(receiver_class)
    return nil unless call_facts_enabled? && call_facts_answers.resolves_in_ruby?(receiver_class, name)
    return nil if singleton_tainted_for?(receiver_class, [name])
    return nil if devirt_blocked_name?(name)
    # A different class body can install this instance name after its `def` is scanned.
    installed = symbol_installed_names
    return nil unless installed && !installed.include?(name)

    klass = receiver_class
    seen = Set.new
    loop do
      return nil unless seen.add?(klass)
      return nil if @unknown_mixins.include?(klass) ||
                    Array(@prepended_modules[klass]).any? { |mod| cha_module_may_define?(name, mod, Set.new) }

      here = @registry.fetch(name, []).select { |definition| definition.owner == klass }
      unless here.empty?
        return here.first if here.one? && (here.first.irep || (accessor && here.first.kind == :ivar_accessor))

        return nil
      end
      return nil if Array(@included_modules[klass]).any? { |mod| cha_module_may_define?(name, mod, Set.new) }

      superclass = @superclass_of[klass]
      return nil if superclass.nil? || superclass == :none

      klass = superclass
    end
  end

  # `Owner::Path` -> a chained mrb_const_get expression for the class object (the
  # per-segment lookup GETCONST/GETMCNST do; mrb_class_get_under does not parse
  # "::"). Used only in guard conditions. Uses lexical_scope_path, stripping a
  # ".singleton" suffix (see there), although TYPED owners are never
  # `.singleton` today.
  # PRESYM_OWNERS (BC2CPP_PRESYM_OWNERS=0 turns it off): under ROM_METHOD_TABLES, whose presym scan reads the
  # generated sources, a segment is its presym id instead of a string interned at run time.
  def const_chain_value_expr(owner)
    presym = rom_method_tables? && ENV['BC2CPP_PRESYM_OWNERS'] != '0'
    lexical_scope_path(owner).reduce('mrb_obj_value(M->object_class)') do |expr, seg|
      key = presym && presym_key(seg)
      "mrb_const_get(M, #{expr}, #{key || "mrb_intern_cstr(M, \"#{seg}\")"})"
    end
  end

  # OWNER_CLASS_CACHE: the RClass* for `owner` via a per-owner helper
  # (emit_owner_class_cache) instead of repeating mrb_const_get + mrb_intern_cstr
  # in every TYPED/POLY_SMALL_N guard on the hot path.
  def owner_class_ptr_expr(owner)
    "#{owner_class_fn_name(owner)}(M)"
  end

  # CLASS_READ_INLINE: a compiled guard reads the receiver's class through bc2cpp_obj_class (bc2cpp.rb's
  # prelude), which returns exactly what mrb_obj_class does, without the out-of-line call for a plain class.
  def obj_class_expr(recv)
    "bc2cpp_obj_class(M, #{recv})"
  end

  # CLASS_READ_INLINE: `cls == mrb_obj_class(M, recv)`. bc2cpp_class_is first accepts an object whose class pointer
  # is `cls` itself, which is the same answer only when `cls` is a plain class (MRB_TT_CLASS) or null. Every `cls`
  # here is: an owner-cache constant names a class a `class X` statement opened (mrb_vm_define_class refuses any
  # other value), the core and RGSS accessors return defined classes, and an iclass is never a Ruby value.
  def exact_class_guard(cls, recv)
    "bc2cpp_class_is(M, #{recv}, #{cls})"
  end

  # OWNER_CALL_DIRECT (owner_call_direct.rb): each owner-class getter call the code tests a receiver against, to its
  # owner.
  def owner_class_slots
    (@owner_class_cache || {}).to_h { |owner, slot| ["bc2cpp_owner_class_#{slot[:index]}(M)", owner] }
  end

  # OWNER_CALL_DIRECT: every class some program class inherits from.
  def program_superclasses
    @superclass_of.values.grep(String).to_set
  end

  # The cache getter itself, for a table that stores it (POLY_TABLE).
  def owner_class_fn_name(owner)
    @owner_class_cache ||= {}
    slot = (@owner_class_cache[owner] ||= { index: owner_class_index(owner) })
    slot[:name] ||= "bc2cpp_owner_class_#{slot[:index]}".freeze
  end

  # PROGRAM_CLASS_SLOTS: an owner's rank in the program's universe, else the next slot of the gem's own (after the
  # universe). Without it, the next slot of the gem's table.
  def owner_class_index(owner)
    universe = @program_class_universe
    return @owner_class_cache.size unless universe

    at = universe.bsearch_index { |o| o >= owner }
    return at if at && universe[at] == owner

    universe.size + (@owner_class_extras = (@owner_class_extras || 0) + 1) - 1
  end

  # The slot `i` (a C++ expression) of the owner-class table, as an lvalue.
  def owner_slot_ref(i)
    @program_class_universe ? "bc2cpp_owner_class_slot(#{i})" : "bc2cpp_owner_class_slots[#{i}]"
  end

  # The owner a slot index names, for every slot 0...n of the table (PROGRAM_CLASS_SLOTS fills the universe's).
  def owner_class_table_owners(entries)
    by_index = entries.to_h { |owner, slot| [slot[:index], owner] }
    universe = @program_class_universe
    return by_index.sort.map(&:last) unless universe

    universe + (universe.size...universe.size + (@owner_class_extras || 0)).map { |i| by_index.fetch(i) }
  end

  # File-scope cache emitted ahead of the compiled bodies. A static per owner,
  # cleared by bc2cpp_reset_owner_classes, which each compiled gem's gem_init and
  # gem_final call (VM_CACHE_LIFETIME, docs/bc2cpp-constant-lookup.md), so a later
  # VM never sees a stale pointer. The hit is a plain inline load; only the fill
  # checks the mrb_state (bc2cpp_owner_class_bind). Every caller is a class-equality guard with a dynamic
  # fallback, so an undefined class yields nullptr (guard false) instead of
  # raising NameError (an RGSS-only run never defines Game). nullptr is not
  # cached, so a later definition is found. A later reassignment of the constant
  # is not noticed (as with g_direct_construct_*).
  def emit_owner_class_cache
    entries = (@owner_class_cache || {}).to_a
    # CLOSED_WORLD: a guard whose else arm raises must name exactly the class
    # the registry means, never a same-named constant found through ancestry.
    defined = @closed_world ? 'mrb_const_defined_at' : 'mrb_const_defined'
    out = +"// OWNER_CLASS_CACHE -- see bc2cpp.rb's own owner_class_ptr_expr comment.\n"
    state, clear = emit_owner_class_table(entries, defined, out)
    memo = poly_table_memo_decl
    out << memo
    out << "static void bc2cpp_reset_owner_classes() {\n" \
           "  #{state} = nullptr;\n" \
           "#{clear}" \
           "#{memo.empty? ? '' : "  for (bc2cpp_poly_memo& m : bc2cpp_poly_memos) m = {};\n"}" \
           "}\n"
    out << vm_cache_bind('bc2cpp_owner_class_bind', state, 'OWNER_CLASS_CACHE')
    unless entries.empty?
      out << <<~CPP
        [[gnu::noinline]] static struct RClass* bc2cpp_owner_class_lookup(mrb_state* M, #{owner_path_elem}* path, int n) {#{path_sym16_bound}
          bc2cpp_owner_class_bind(M);
          mrb_value v = mrb_obj_value(M->object_class);
          for (int i = 0; i < n; ++i) {
            mrb_sym s = #{SymbolCache.sym_tables? ? 'path[i]' : 'mrb_intern_cstr(M, path[i])'};
            if (!#{defined}(M, v, s)) return nullptr;
            v = mrb_const_get(M, v, s);
          }
          return mrb_class_ptr(v);
        }
      CPP
    end
    return out + emit_owner_class_fuse(entries) if class_test_fuse? && !entries.empty?

    entries.each do |owner, slot|
      i = slot[:index]
      path = lexical_scope_path(owner)
      out << <<~CPP
        static inline struct RClass* bc2cpp_owner_class_#{i}(mrb_state* M) {
          struct RClass* c = #{owner_slot_ref(i)};
          if (!c) {
            #{owner_path_decl('path', path)};
            c = #{owner_slot_ref(i)} = bc2cpp_owner_class_lookup(M, path, #{path.size});
          }
          return c;
        }
      CPP
    end
    out
  end

  # The slot table's declarations into `out`; returns its VM variable and the reset's clearing lines. With
  # PROGRAM_CLASS_SLOTS (a gem that tests any owner) the universe's slots are the program's (program_class_slots.rb)
  # and only the gem's extra owners keep slots of its own.
  def emit_owner_class_table(entries, defined, out)
    unless @program_class_universe && !entries.empty?
      out << "static mrb_state* bc2cpp_owner_class_state = nullptr;\n"
      out << "static struct RClass* bc2cpp_owner_class_slots[#{[entries.size, 1].max}] = {};\n"
      out << "static inline struct RClass*& bc2cpp_owner_class_slot(int i) { return bc2cpp_owner_class_slots[i]; }\n" if @program_class_universe
      return ['bc2cpp_owner_class_state', "  for (struct RClass*& c : bc2cpp_owner_class_slots) c = nullptr;\n"]
    end

    universe = @program_class_universe
    digest, include = ProgramClassSlots.include_line(universe, defined)
    extras = @owner_class_extras || 0
    out << include
    # ROM_CLASS_CELLS (program_class_slots.rb): slot i is the cell the link put at i; the link's reset clears its RAM
    # cells, and the gem's init has the link check that a ROM cell is this VM's class (emit_gem_hooks).
    cells = ProgramClassSlots.cells?
    slots = cells ? ProgramClassSlots.cells_name(digest) : ProgramClassSlots.slots_name(digest)
    at = cells ? "*#{slots}[i]" : "#{slots}[i]"
    clear = cells ? +"  #{ProgramClassSlots.reset_name(digest)}();\n" : +"  for (struct RClass*& c : #{slots}) c = nullptr;\n"
    @owner_class_claim = ProgramClassSlots.claim_name(digest) if cells
    if extras.zero?
      out << "static inline struct RClass*& bc2cpp_owner_class_slot(int i) { return #{at}; }\n"
    else
      gem_owners = owner_class_table_owners(entries).drop(universe.size)
      out << "// PROGRAM_CLASS_SLOTS: the gem's own slots: #{gem_owners.join(', ')}\n"
      out << "static struct RClass* bc2cpp_owner_class_xslots[#{extras}] = {};\n"
      out << "static inline struct RClass*& bc2cpp_owner_class_slot(int i) {\n" \
             "  return i < #{universe.size} ? #{at} : bc2cpp_owner_class_xslots[i - #{universe.size}];\n" \
             "}\n"
      clear << "  for (struct RClass*& c : bc2cpp_owner_class_xslots) c = nullptr;\n"
    end
    [ProgramClassSlots.state_name(digest), clear]
  end

  # SYM_TABLES (SymbolCache.sym_tables?): an owner's path is symbols, spelled MRB_PRESYM_CE("Seg") so the names stay
  # in the text StaticDispatchRegistrations#guarded_owner_calls reads; otherwise strings, interned on lookup.
  def owner_path_elem
    SymbolCache.sym_tables? ? "const #{SymbolCache.path_sym_type}" : 'const char* const'
  end

  def path_sym16_bound
    SymbolCache.path_sym_type == 'uint16_t' ? "\n  #{SymbolCache::PATH_SYM16_BOUND}" : ''
  end

  def owner_path_decl(name, path)
    segs = path.map { |seg| SymbolCache.sym_tables? ? SymbolCache.ce_expr(seg) : "\"#{seg}\"" }
    "static #{owner_path_elem} #{name}[] = {#{segs.join(', ')}}"
  end

  # CLASS_TEST_FUSE: a getter per owner made each guard two calls (the getter -Os keeps out of line, then
  # bc2cpp_class_is). Here bc2cpp_owner_class_N(M) is a bc2cpp_owner_ref naming slot N: passed to bc2cpp_class_is it
  # selects the overload that makes one indexed call (bc2cpp_is_owner, the same slot fill then the same test), and
  # anywhere else it converts to the RClass* the slot holds, filled by the same lookup. The generated text is unchanged.
  def class_test_fuse?
    ClassTestFuse.enabled?
  end

  # The fuse-mode slot getters (class_test_fuse?). The path arrays keep `bc2cpp_owner_class_path_N` names, which
  # StaticDispatchRegistrations#guarded_owner_calls reads back.
  def emit_owner_class_fuse(entries)
    out = +"// CLASS_TEST_FUSE -- see codegen_send.rb's class_test_fuse?.\n"
    paths = owner_class_table_owners(entries).each_with_index.map { |owner, i| [i, lexical_scope_path(owner)] }
    raise 'CLASS_TEST_FUSE: owner slots are not 0...n' unless entries.all? { |_, slot| slot[:index] < paths.size }

    paths.each do |i, path|
      out << "#{owner_path_decl("bc2cpp_owner_class_path_#{i}", path)};\n"
    end
    out << "static #{owner_path_elem}* const bc2cpp_owner_class_paths[] = {" \
           "#{paths.map { |i, _| "bc2cpp_owner_class_path_#{i}" }.join(', ')}};\n"
    out << "static const unsigned char bc2cpp_owner_class_path_lens[] = {#{paths.map { |_, path| path.size }.join(', ')}};\n"
    out << <<~CPP
      [[maybe_unused]] [[gnu::noinline]] static struct RClass* bc2cpp_owner_class_at(mrb_state* M, int i) {
        struct RClass* c = #{owner_slot_ref('i')};
        if (!c) c = #{owner_slot_ref('i')} = bc2cpp_owner_class_lookup(M, bc2cpp_owner_class_paths[i], bc2cpp_owner_class_path_lens[i]);
        return c;
      }
      // Never passed through `...`, where it would not convert: ClassTestFuse.vararg_sites refuses the unit, and the
      // user-provided copy makes clang refuse it too.
      struct bc2cpp_owner_ref {
        mrb_state* M;
        int i;
        [[gnu::always_inline]] bc2cpp_owner_ref(mrb_state* m, int n) : M(m), i(n) {}
        [[gnu::always_inline]] bc2cpp_owner_ref(const bc2cpp_owner_ref& o) : M(o.M), i(o.i) {}
        [[gnu::always_inline]] operator struct RClass*() const { return bc2cpp_owner_class_at(M, i); }
      };
      // bc2cpp_class_is's test, spelled with mruby's own API so the cache also compiles where no prelude is
      // (a class-body unit): a slot holds a plain class or null (see CodeGen#exact_class_guard), and for one the
      // pointer test first, then mrb_obj_class, gives exactly `c == mrb_obj_class(M, v)`. Pure: its one write fills the
      // slot with what the lookup returns again, so a call whose result is unused (a TRUST_DECLARED guard) can go.
      [[maybe_unused]] [[gnu::noinline, gnu::pure]] static bool bc2cpp_is_owner(mrb_state* M, mrb_value v, int i) {
        struct RClass* c = #{owner_slot_ref('i')};
        if (!c) c = bc2cpp_owner_class_at(M, i);
        if (!mrb_immediate_p(v) && mrb_obj_ptr(v)->c == c) return true;
        return c == mrb_obj_class(M, v);
      }
      // Every generated guard spells both M arguments as the function's own M.
      [[maybe_unused]] [[gnu::always_inline]] static inline bool bc2cpp_class_is(mrb_state* M, mrb_value v, bc2cpp_owner_ref o) {
        return bc2cpp_is_owner(M, v, o.i);
      }
    CPP
    paths.each do |i, _|
      out << "[[maybe_unused]] [[gnu::always_inline]] static inline bc2cpp_owner_ref bc2cpp_owner_class_#{i}(mrb_state* M) " \
             "{ return bc2cpp_owner_ref(M, #{i}); }\n"
    end
    out
  end

  # The table rows' slot getter (POLY_TABLE, SUBTREE_TABLE): a row's own getter, or with CLASS_TEST_FUSE the indexed
  # one, which fills the same slot.
  def owner_row_getter_field
    class_test_fuse? ? '// CLASS_TEST_FUSE: the slot names the class.' : 'struct RClass* (*owner)(mrb_state*);'
  end

  def owner_row_fill(row)
    class_test_fuse? ? "bc2cpp_owner_class_at(M, #{row}.slot)" : "#{row}.owner(M)"
  end

  def owner_row_getter(getter)
    class_test_fuse? ? '' : "#{getter}, "
  end

  # The uncached GETCONST lookup: resolve the owner's lexical scope chain, then
  # look the name up in mrb_vm_const_get's order (emit_const_lookup_helper). `d` is the destination
  # register number (a string). Used at ordinary sites and as the slow path of a
  # CONST_SITE_CACHE helper (which passes d = "0").
  def const_lookup_block(d, name, owner_path)
    if owner_path == ['Object']
      "  r#{d} = mrb_const_get(M, mrb_obj_value(M->object_class), mrb_intern_cstr(M, \"#{name}\"));\n"
    else
      @const_lookup_helper_used = true
      @const_scope_helpers ||= {}
      slot = (@const_scope_helpers[owner_path] ||= { index: @const_scope_helpers.size })
      "  r#{d} = bc2cpp_const_scope_#{slot[:index]}(M, mrb_intern_cstr(M, \"#{name}\"));\n"
    end
  end

  # Resolve the complete owner path before probing, just as the inline lookup
  # did. Scope values remain on the mruby arena; no constant values are cached.
  # With +used+ (the rest of the emitted text), a helper only a discarded body
  # named is left out; the indices stay as assigned.
  def emit_const_scope_helpers(used = nil)
    return emit_const_scope_helpers_table(used) if static_constants?

    out = String.new
    called = used && helper_calls(used, 'bc2cpp_const_scope_')
    (@const_scope_helpers || {}).each do |owner_path, slot|
      next if called && !called.include?(slot[:index])

      out << "static mrb_value bc2cpp_const_scope_#{slot[:index]}(mrb_state* M, mrb_sym name) {\n"
      current = 'mrb_obj_value(M->object_class)'
      owner_path.each_with_index do |seg, i|
        out << "  mrb_value scope#{i} = mrb_const_get(M, #{current}, mrb_intern_cstr(M, \"#{seg}\"));\n"
        current = "scope#{i}"
      end
      out << "  mrb_value result;\n"
      (owner_path.size - 1).downto(0) do |i|
        out << "  if (bc2cpp_const_own(M, scope#{i}, name, &result)) return result;\n"
      end
      out << "  if (bc2cpp_const_own(M, mrb_obj_value(M->object_class), name, &result)) return result;\n"
      out << "  return bc2cpp_const_inherited(M, scope#{owner_path.size - 1}, name);\n}\n"
    end
    out
  end

  # The CONST_SITE_CACHE helper index for (lexical scope, name). +paths+ (CONST_BINDING_CACHE) are the owner paths
  # of every binding of the name; the helper stores a result only once all of them exist.
  # +drop+ (CONST_BINDING_DROP) is the name's slot in the per-VM table.
  def const_site_slot(owner_path, name, value: false, paths: nil, drop: nil)
    @const_site_cache ||= {}
    slot = (@const_site_cache[[owner_path, name]] ||=
              { index: @const_site_cache.size, body: const_lookup_block('0', name, owner_path), value: value,
                paths: paths, name: name, scope: owner_path, drop: drop })
    slot[:index]
  end

  # Every binding of +name+ is made once and never changed (CONST_SITE_CACHE / CONST_BINDING_CACHE).
  def immutable_constant?(name)
    !!(self.class.const_bindings&.key?(name) || self.class.stable_value_constants&.include?(name) ||
       self.class.stable_class_constants&.include?(name))
  end

  # Register +reg+ at +idx+ holds `::` (OCLASS) or an immutable constant on every path that reaches it.
  def constant_scope_register?(irep, idx, reg)
    return false unless idx

    writers = BytecodeIR.writers_reaching(irep, idx, reg) || adjacent_writer(irep, idx, reg)
    !!writers&.all? do |_j, w|
      case w.op
      when :OCLASS then true
      when :GETCONST then immutable_constant?(w.const_name)
      when :GETMCNST then immutable_constant?(w.mcnst_name)
      else false
      end
    end
  end

  # The dataflow refuses a read inside a rescue range; the `A::B` chain there still reads a register the instruction
  # just before wrote, when nothing else (no jump, no handler) enters between them.
  def adjacent_writer(irep, idx, reg)
    program = BytecodeIR.for(irep)
    previous = idx.positive? && program.source_at(idx - 1)
    return nil unless previous && previous.reg == reg && %i[GETCONST GETMCNST OCLASS].include?(previous.op)
    return nil unless program.linear_corridor?(idx - 1, idx, include_handlers: true)

    [[idx - 1, previous]]
  end

  # One GETMCNST cache per name: a slot keeps the receiver its value was read from and answers only that receiver, so
  # every site reading +name+ from it reads the same binding (mrb_const_defined_at, the receiver's own table) and the
  # sites of one name can share it; another receiver refills it.
  def const_member_slot(name)
    @const_member_sites ||= []
    @const_member_index ||= {}
    @const_member_index[name] ||= (@const_member_sites << name).size - 1
  end

  # File-scope state and helpers for CONST_SITE_CACHE. Each helper returns the
  # constant's class or module, running the full lookup only until that first
  # succeeds (a failed lookup still raises from the same code and stores
  # nothing). Only a class/module value is stored. Each compiled gem's gem_init
  # and gem_final clear the slots via bc2cpp_reset_const_site_cache()
  # (VM_CACHE_LIFETIME), so the hit is an inline slot load with no mrb_state
  # compare; the out-of-line fill binds the slots to one VM
  # (bc2cpp_cconst_bind). Always emitted so the gems can call the reset.
  # +used+ as for emit_const_scope_helpers: the slots stay sized for every index.
  def emit_const_site_cache(used = nil)
    return emit_const_site_cache_table(used) if static_constants?

    entries = (@const_site_cache || {}).values
    called = used && helper_calls(used, 'bc2cpp_cconst_')
    count = [entries.size, 1].max
    out = +"// CONST_SITE_CACHE -- see tools/bc2cpp/const_site_cache.rb.\n"
    out << "static mrb_state* bc2cpp_cconst_state = nullptr;\n"
    out << "static mrb_value bc2cpp_cconst_slots[#{count}];\n"
    out << const_slot_have_decl('bc2cpp_cconst_have', count)
    members = [(@const_member_sites || []).size, 1].max
    # A GETMCNST slot is filled only for a class/module receiver, so the receiver's RClass* is the key and nullptr
    # marks an empty slot.
    out << "static struct RClass* bc2cpp_mcnst_from[#{members}];\n"
    out << "static mrb_value bc2cpp_mcnst_slots[#{members}];\n"
    out << "static void bc2cpp_reset_const_site_cache() {\n" \
           "  bc2cpp_cconst_state = nullptr;\n" \
           "#{const_slot_reset('bc2cpp_cconst_slots', 'bc2cpp_cconst_have')}" \
           "  for (struct RClass*& f : bc2cpp_mcnst_from) f = nullptr;\n" \
           "}\n"
    out << vm_cache_bind('bc2cpp_cconst_bind', 'bc2cpp_cconst_state', 'CONST_SITE_CACHE')
    out << emit_const_path_test if entries.any? { |slot| slot[:paths] }
    entries.each do |slot|
      i = slot[:index]
      next if called && !called.include?(i)

      out << "[[gnu::noinline]] static mrb_value bc2cpp_cconst_fill_#{i}(mrb_state* M) {\n" \
             "  bc2cpp_cconst_bind(M);\n" \
             "  mrb_value r0 = mrb_nil_value();\n"
      out << slot[:body].lines.map { |l| "  #{l}" }.join
      # A value entry (CONST_VALUE_CACHE) stores whatever the one binding holds.
      fill = if slot[:paths]
               sym = "mrb_intern_cstr(M, \"#{slot[:name]}\")"
               tests = slot[:paths].map { |path| "bc2cpp_const_path_has(M, #{const_path_arg(path)}, #{sym})" }
               scope = slot[:scope] == ['Object'] ? [] : slot[:scope]
               unless scope.empty?
                 tests << "bc2cpp_const_path_has(M, #{const_path_arg(scope[0...-1].join('::'))}, mrb_intern_cstr(M, \"#{scope.last}\"))"
               end
               tests.join(' && ')
             elsif slot[:value]
               'true'
             else
               'mrb_type(r0) == MRB_TT_CLASS || mrb_type(r0) == MRB_TT_MODULE'
             end
      out << "  if (#{fill}) {\n" \
             "#{const_slot_store('bc2cpp_cconst_slots', 'bc2cpp_cconst_have', i, 'r0', '    ')}" \
             "  }\n" \
             "  return r0;\n" \
             "}\n" \
             "static inline mrb_value bc2cpp_cconst_#{i}(mrb_state* M) {\n" \
             "  return #{const_slot_full('bc2cpp_cconst_slots', 'bc2cpp_cconst_have', i)} ? bc2cpp_cconst_slots[#{i}] : bc2cpp_cconst_fill_#{i}(M);\n" \
             "}\n"
    end
    out << emit_const_member_cache(used)
    out
  end

  # CONST_BINDING_CACHE's path test: the binding at +path+ ("" is Object) exists, each segment and the name read from
  # its scope's own table only (mrb_const_defined_at on Object would also search Object's mixins).
  # SYM_TABLES: bc2cpp_const_path_has's path as its symbols (`{}` is Object) instead of an "A::B" string to split.
  def const_path_arg(path)
    return "\"#{path}\"" unless SymbolCache.sym_tables?

    "{#{path.split('::').map { |seg| SymbolCache.sym_expr(seg) }.join(', ')}}"
  end

  def emit_const_path_test
    if SymbolCache.sym_tables?
      return <<~CPP
        #include <initializer_list>
        static bool bc2cpp_const_path_has(mrb_state* M, std::initializer_list<mrb_sym> path, mrb_sym name) {
          mrb_value scope = mrb_obj_value(M->object_class);
          for (mrb_sym seg : path) {
            if (!mrb_iv_defined(M, scope, seg)) return false;
            scope = mrb_iv_get(M, scope, seg);
            if (!mrb_class_p(scope) && !mrb_module_p(scope)) return false;
          }
          return mrb_iv_defined(M, scope, name);
        }
      CPP
    end

    <<~CPP
      static bool bc2cpp_const_path_has(mrb_state* M, const char* path, mrb_sym name) {
        mrb_value scope = mrb_obj_value(M->object_class);
        while (*path) {
          const char* end = strstr(path, "::");
          size_t len = end ? (size_t)(end - path) : strlen(path);
          mrb_sym seg = mrb_intern(M, path, len);
          if (!mrb_iv_defined(M, scope, seg)) return false;
          scope = mrb_iv_get(M, scope, seg);
          if (!mrb_class_p(scope) && !mrb_module_p(scope)) return false;
          path += len + (end ? 2 : 0);
        }
        return mrb_iv_defined(M, scope, name);
      }
    CPP
  end

  # CONST_BINDING_CACHE's GETMCNST caches, one per site.
  def emit_const_member_cache(used)
    called = used && helper_calls(used, 'bc2cpp_mcnst_')
    sites = (@const_member_sites || []).each_with_index.reject { |_, i| called && !called.include?(i) }
    out = +''
    sites.each do |name, i|
      out << "[[gnu::noinline]] static mrb_value bc2cpp_mcnst_fill_#{i}(mrb_state* M, mrb_value recv) {\n" \
             "  bc2cpp_cconst_bind(M);\n" \
             "  mrb_sym name = mrb_intern_cstr(M, \"#{name}\");\n" \
             "  mrb_value r0 = mrb_const_get(M, recv, name);\n" \
             "  if ((mrb_class_p(recv) || mrb_module_p(recv)) && mrb_const_defined_at(M, recv, name)) {\n" \
             "    bc2cpp_mcnst_from[#{i}] = mrb_class_ptr(recv);\n" \
             "    bc2cpp_mcnst_slots[#{i}] = r0;\n" \
             "  }\n" \
             "  return r0;\n" \
             "}\n" \
             "static inline mrb_value bc2cpp_mcnst_#{i}(mrb_state* M, mrb_value recv) {\n" \
             "  if ((mrb_class_p(recv) || mrb_module_p(recv)) && mrb_class_ptr(recv) == bc2cpp_mcnst_from[#{i}]) return bc2cpp_mcnst_slots[#{i}];\n" \
             "  return bc2cpp_mcnst_fill_#{i}(M, recv);\n" \
             "}\n"
    end
    out
  end

  # VM_CACHE_LIFETIME: the per-VM slots hold one VM's values. The compiled gems clear them at gem_init and gem_final
  # (the game's deferred gem init never runs gem_final), so the hit path need not compare the mrb_state. Only one VM
  # running compiled code is live at a time in every host; a fill binds the slots to its VM and stops at mruby's
  # mrb_bug if another one is still bound, rather than letting it read the other VM's pointers.
  def vm_cache_bind(fn, state, cache)
    <<~CPP
      [[gnu::cold, gnu::noinline]] static void #{fn}_conflict(mrb_state* M) {
        mrb_bug(M, "bc2cpp #{cache}: compiled code ran in a second live mrb_state; the slots hold one VM's values");
      }
      static inline void #{fn}(mrb_state* M) {
        if (#{state} == M) return;
        if (#{state}) #{fn}_conflict(M);
        #{state} = M;
      }
    CPP
  end

  # The indices of the numbered helpers +prefix+<N> that +text+ calls.
  def helper_calls(text, prefix)
    text.scan(/\b#{prefix}(\d+)\(/).to_set { |(n)| n.to_i }
  end

  # mruby's variadic mrb_funcall/mrb_funcall_id copy into a fixed
  # MRB_FUNCALL_ARGC_MAX array and raise "Too long arguments" past it.
  FUNCALL_ARGC_MAX = 16

  def dynamic_dispatch_line(d, recv, name, argv)
    # CORE_PROC_CALL: `block.call(x)` in a core body. An mrb_funcall of Proc#call runs OP_CALL
    # over the C caller's frame, which crashes when the proc is a compiled block (cfunc-backed);
    # yielding to it is what BLKCALL does for `yield` and is the same call for a plain Proc.
    if @compiling_core && name == 'call' && argv.size < FUNCALL_ARGC_MAX
      generic = dynamic_dispatch_line_generic(d, recv, name, argv)
      return "if (mrb_proc_p(#{recv}) && mrb_class(M, #{recv}) == M->proc_class) {\n" \
             "    mrb_value bc2cpp_call_argv[] = { #{(argv + ['mrb_nil_value()']).join(', ')} };\n" \
             "    r#{d} = bc2cpp_yield_argv(M, #{recv}, #{argv.size}, bc2cpp_call_argv);\n" \
             "  } else {\n    #{generic}  }\n"
    end
    dynamic_dispatch_line_generic(d, recv, name, argv)
  end

  def dynamic_dispatch_line_generic(d, recv, name, argv)
    if argv.empty?
      "r#{d} = mrb_funcall(M, #{recv}, \"#{name}\", 0);\n"
    elsif argv.size > FUNCALL_ARGC_MAX
      # A literal-sized splat unrolls one argument per element
      # (Game::Battle.from_actor's 22-field `Combatant.new(*[...])`).
      # mrb_funcall_argv has no such cap: it packs 15+ into a splat itself.
      "{ mrb_value bc2cpp_argv[] = { #{argv.join(', ')} }; " \
        "r#{d} = bc2cpp_funcall_argv(M, #{recv}, mrb_intern_lit(M, \"#{name}\"), #{argv.size}, bc2cpp_argv); }\n"
    else
      "r#{d} = mrb_funcall(M, #{recv}, \"#{name}\", #{argv.size}, #{argv.join(', ')});\n"
    end
  end

  # CLOSED_WORLD: the else arm of a receiver-class guard chain listing
  # `listed`. `site` is closed_world_site's result, nil for a chain this does
  # not model. A proven fallback raises what dispatch would (bc2cpp_nomethod);
  # a refused one keeps dispatch and names the reason for the summary.
  def guarded_fallback_line(d, recv, name, argv, listed, site)
    # INDEX_CLOSED: the shared index helper's own chain, built outside any site.
    if site.equal?(INDEX_CLOSED_SITE) && (closed = index_closed_fallback(d, recv, name, argv, listed))
      return closed
    end

    dispatch = dynamic_dispatch_line(d, recv, name, argv)
    return dispatch unless @closed_world && site

    instances, scoped, native_free, instance_scope = receiver_instance_scope(site, name)
    installed = instance_scope ? symbol_instance_installed_names : symbol_installed_names
    reason = argv.size > FUNCALL_ARGC_MAX ? :argc : nil
    reason ||= @closed_world.refusal(name, listed, site[:self_owner], installed, instances: instances, scoped: scoped,
                                                                                 native_free: native_free,
                                                                                 instance_scope: instance_scope)
    singleton_arms = nil
    singleton_branches = ''
    if reason == :singleton_definer && (arms = singleton_arm_branches(name, d, recv, argv))
      singleton_arms, singleton_branches = arms
      reason = @closed_world.refusal(name, listed, site[:self_owner], installed, instances: instances, scoped: scoped,
                                                                                native_free: native_free,
                                                                                instance_scope: instance_scope,
                                                                                singleton_arms: singleton_arms)
    end
    mm_branches = ''
    if reason == :method_missing_receiver && (mm_arms = method_missing_arm_branches(d, recv, name, argv))
      mm_classes, mm_branches = mm_arms
      reason = @closed_world.refusal(name, listed, site[:self_owner], installed, instances: instances, scoped: scoped,
                                                                                native_free: native_free,
                                                                                instance_scope: instance_scope,
                                                                                singleton_arms: singleton_arms,
                                                                                method_missing_arms: mm_classes)
    end
    return dispatch.sub(/\n\z/, " /* CLOSED_WORLD kept: #{reason} */\n") if reason

    args = argv.empty? ? '' : ", #{argv.size}, #{argv.join(', ')}"
    # The marker outlives SymbolCache's rewrite of the name; bc2cpp.rb reads it
    # to hold every such site to its source-line annotation.
    marker = NomethodReviewed.marker(name, self_receiver: !site[:self_owner].nil?, site: insn_source_site)
    error = "r#{d} = bc2cpp_nomethod_named(M, #{recv}, \"#{name}\"#{args}); #{marker}\n"
    extra_branches = singleton_branches + mm_branches
    return error if extra_branches.empty?

    "#{extra_branches}{\n      #{error.chomp}\n    }\n"
  end

  # METHOD_MISSING_ARMS: one exact-class arm per class whose instances reach a Ruby method_missing, each sending by
  # name as the fallback would, so the else arm can close for every other receiver. [classes, branches], or nil.
  def method_missing_arm_branches(d, recv, name, argv)
    return nil if ENV['BC2CPP_METHOD_MISSING_ARMS'] == '0'

    classes = @closed_world.method_missing_arm_classes
    return nil if classes.nil? || classes.size > UNLISTED_CLASS_GUARDS_MAX

    branches = classes.map do |klass|
      code = dynamic_dispatch_line(d, recv, name, argv).sub(/\n\z/, " /* METHOD_MISSING_ARM #{klass} */\n")
      "if (bc2cpp_class_is(M, #{recv}, #{owner_class_ptr_expr(klass)})) {\n#{code.gsub(/^/, '    ').chomp}\n    } else "
    end
    [classes, branches.join]
  end

  # SINGLETON_ARMS: one identity arm per module whose `.singleton` definition answers `name`,
  # so a chain whose only open reason is :singleton_definer can close its else. [modules, branches], or
  # nil when any singleton definer cannot be called directly (constant_object_send_code also proves the
  # singleton chain free of mixins and the name unrebound).
  def singleton_arm_branches(name, d, recv, argv)
    return nil if ENV['BC2CPP_SINGLETON_ARMS'] == '0'

    modules = @closed_world.singleton_arm_modules(name)
    return nil if modules.nil? || modules.size > UNLISTED_CLASS_GUARDS_MAX

    branches = modules.sort.map do |mod|
      code = constant_object_send_code(name, argv.size, d, recv, argv, mod)
      # SINGLETON_ARM_DISPATCH: a module whose singleton method has no direct call here still gets its arm, which sends by
      # name exactly as the fallback would for that one receiver; the arm is what lets every other receiver take the
      # owner call.
      unless code&.include?('CLOSED_WORLD_CONSTANT_OBJECT')
        code = dynamic_dispatch_line(d, recv, name, argv).sub(/\n\z/, " /* SINGLETON_ARM_DISPATCH #{mod} */\n")
      end

      # CLASS_OBJECT_ARMS: a class object's arm tests for a class, a module's for a module.
      tt = @closed_world.module_declared?(mod) ? 'MRB_TT_MODULE' : 'MRB_TT_CLASS'
      "if (mrb_type(#{recv}) == #{tt} && mrb_class_ptr(#{recv}) == #{owner_class_ptr_expr(mod)}) {\n" \
        "#{code.gsub(/^/, '    ').chomp}\n    } else "
    end
    [modules, branches.join]
  end

  # GUARD_VIOLATION: the else arm of a guard whose test the closed world
  # proves cannot fail. The marker keeps the name past SymbolCache's rewrite (as for
  # nomethod) and `@@SITE@@` becomes the enclosing `Owner#method` in bc2cpp.rb; the site's
  # arguments are kept only for -DBC2CPP_GUARD_VIOLATION_DISPATCH.
  def guard_violation_line(d, recv, name, argv, family)
    args = ", #{argv.size}#{argv.map { |a| ", #{a}" }.join}"
    "r#{d} = bc2cpp_guard_violation_named(M, #{recv}, \"#{name}\", \"@@SITE@@ (#{family})\"#{args}); " \
      "#{NomethodReviewed.violation_marker(name)}\n"
  end

  # STRICT_HINTS: the else arm of a guard on a whole-program class hint, as an error.
  # Same marker rewrite as guard_violation_line; the STRICT_HINT comment keeps the site listed and gated.
  def strict_hint_line(d, recv, name, argv, family)
    args = ", #{argv.size}#{argv.map { |a| ", #{a}" }.join}"
    "r#{d} = bc2cpp_hint_violation_named(M, #{recv}, \"#{name}\", \"@@SITE@@ (#{family.upcase})\"#{args}); " \
      "#{StrictHints.marker(family, name, site: insn_source_site)}\n"
  end

  def strict_hint_enabled?(family)
    StrictHints.enabled?(family)
  end

  # The outlined index helpers are emitted outside any compiled method, where `@@SITE@@` is never
  # resolved and the marker is never read: they keep their dispatch.
  def without_strict_hints
    previous = @strict_hints_off
    @strict_hints_off = true
    yield
  ensure
    @strict_hints_off = previous
  end

  # The strict else line when `family` is on. Policy: a hint is not a proof and a violation
  # is a wrong hint to fix, so no proof gates it. Core owners, singletons, literal-block sites and
  # argument lists the helper cannot carry keep the dispatch. `owner` is nil for a chain (POLY, table).
  def strict_hint_fallback(family, d, recv, name, argv, owner)
    return nil unless strict_hint_enabled?(family) && @closed_world && argv.size <= FUNCALL_ARGC_MAX
    return nil if @call_block_expr || @strict_hints_off

    if owner
      return nil if StrictHints::CORE_OWNERS.include?(owner) || owner.end_with?('.singleton') || owner.start_with?('<')
    end

    strict_hint_line(d, recv, name, argv, family)
  end

  # `base` is the chain's ordinary else (the block): only its terminal by-name send is replaced, so the
  # native and singleton arms in front of it keep answering their receivers, and a chain whose else is
  # already `bc2cpp_nomethod` (a proven-dead arm, an annotated NOMETHOD site) is left alone: it has no send to force.
  # `hinted: false` keeps the base (MONO_EMBED_GUARD without a hint naming the owner).
  # `listed:` (the candidate-set families) is the classes the chain or table names; see
  # ClosedWorld#answered_outside? for why a known class outside it keeps the dispatch.
  def strict_hint_wrap(family, d, recv, name, argv, owner, hinted: true, listed: nil)
    base = yield
    strict = hinted && strict_hint_fallback(family, d, recv, name, argv, owner)
    return base unless strict
    return base if listed && @closed_world.answered_outside?(name, listed)

    dispatch = dynamic_dispatch_line(d, recv, name, argv).chomp
    return base unless base.include?(dispatch)

    strict_kept_replace(base, dispatch, strict.chomp)
  end

  STRICT_KEPT_SUFFIX = %r{ /\* CLOSED_WORLD kept: \w+ \*/}

  # `base.gsub(/#{Regexp.escape(dispatch)}(?:STRICT_KEPT_SUFFIX)?/) { strict }` without building the pattern: each
  # leftmost `dispatch`, with the kept marker right after it if there is one, becomes `strict`.
  def strict_kept_replace(base, dispatch, strict)
    out = String.new(capacity: base.bytesize + strict.bytesize, encoding: base.encoding)
    scanner = StringScanner.new(base)
    from = 0
    while (at = base.byteindex(dispatch, from))
      out << base.byteslice(from, at - from) << strict
      scanner.pos = at + dispatch.bytesize
      scanner.skip(STRICT_KEPT_SUFFIX)
      from = scanner.pos
    end
    out << base.byteslice(from, base.bytesize - from)
  end

  # Does a ClassLayout / annotation / element hint (what TYPED consults) name `owner` for this receiver?
  def strict_hint_names?(owner, irep, proof_idx, receiver_reg, reg_offset, owner_def, elem_class_hint)
    return true if elem_class_hint == owner
    return false unless irep && proof_idx

    cur_enter = irep.enter
    cur_mand = cur_enter ? cur_enter.enter_fields.first : 0
    cur_arg_classes = owner_def && @class_annotations[irep.label]&.args
    ivar_classes = owner_def && @class_layout[owner_def.owner]
    trace_new_target(irep, proof_idx, unshift_proof_reg(receiver_reg, reg_offset), ivar_classes, cur_mand,
                     cur_arg_classes, owner: owner_def&.owner, class_layout: @class_layout, registry: @registry,
                     container_constants: @container_constants, element_annotations: @element_annotations,
                     known_owners: @known_owners, capture_hints: @block_hash_capture_hints,
                     method_return_class: dispatch_return_class,
                     guarded: true) == owner
  end

  UNLISTED_CLASS_GUARDS_MAX = 8

  # CLOSED_WORLD: the facts guarded_fallback_line needs about a call site --
  # the enclosing owner when the receiver is provably that method's own self.
  # `trace_idx`: the unshifted site of a send inside an inlined block
  # body, whose own `idx` is nil. It only adds `trace_insn`, the original instruction of that site, which
  # unlisted_class_call reads; every other consumer of the site keeps seeing the nil `insn`/`idx`.
  def closed_world_site(recv, irep, idx, owner_def, trace_idx: nil, trace_insn: nil, trace_reg_offset: 0)
    return nil unless @closed_world

    self_owner = owner_def && self_class(owner_def)
    unless recv == 'self'
      self_owner = nil unless receiver_loaded_self?(recv, irep, idx)
    end
    # The instruction is kept for unlisted_class_call, which checks that it is
    # the send of its own name before trusting SSEND vs SEND.
    site = { self_owner: self_owner, insn: irep && idx && BytecodeIR.for(irep).source_at(idx), irep: irep, idx: idx }
    site[:trace_insn] = BytecodeIR.for(irep).source_at(trace_idx) if CodeGen.inlined_unlisted_site? && idx.nil? && irep && trace_idx
    # LOOP_FLOW_POSITION: an inlined body's send has the flow position of its unshifted site.
    if idx.nil? && irep && trace_idx && trace_insn
      site[:flow] = loop_flow_position(irep, trace_idx, trace_insn, trace_reg_offset)
    end
    site
  end

  # Every definition of the receiver register reaching the send is a LOADSELF of this irep.
  def receiver_loaded_self?(recv, irep, idx)
    reg = RegName.number(recv)
    return false unless reg && irep && idx

    defs = BytecodeIR.reaching_definitions(irep, idx, reg, through_handlers: true, shared: true)
    !defs.nil? && !defs.empty? && defs.all? { |d| !d.entry? && BytecodeIR.for(irep).source_at(d.index).op == :LOADSELF }
  end

  # LOOP_FLOW_POSITION: the flow position of a send compiled from an inlined loop body (compile_insn
  # with the body's block irep, `irep`, its registers shifted by `reg_offset`). The proof's flow facts are indexed by
  # the unshifted register of one irep, so the send is judged at a position of an irep:
  #   - the receiver is a register the block itself defined: the block's flow at that send. A block activation starts
  #     from unknown inputs (CallFacts::Flow.states), and the inlined frame is reset per iteration (inline_block_frame);
  #   - the receiver is a method local read through GETUPVAR at level 0 (the defining frame, codegen_loop_regions):
  #     the method's flow at the loop's own SENDB (`@inline_loop_parent`). The loop body runs right after that
  #     instruction and nothing else runs in between, so the fact holds for every iteration unless the body or a nested
  #     block writes that register (the method's opaque upvars, refused).
  # Returns { irep:, idx:, insn: } or nil (refused; reason counted). A receiver the block reassigns from its loop element
  # (R1), or with several definitions that are not one local, is refused.
  def loop_flow_position(irep, trace_idx, trace_insn, reg_offset)
    return nil unless CodeGen.loop_flow_position?

    original = BytecodeIR.for(irep).source_at(trace_idx)
    unless original && original.addr == trace_insn.addr && original.op == trace_insn.op &&
           original.sym == trace_insn.sym && %i[SEND SEND0].include?(original.op) &&
           original.reg && trace_insn.reg && original.reg.to_i + reg_offset.to_i == trace_insn.reg.to_i
      # A synthetic send (addr 0: a typed index or splat helper) has no position of its own; an SSEND is a
      # self call, whose receiver is self and needs no set.
      reason = if trace_insn.addr.zero? then :synthetic_send
               elsif BytecodeIR::Ops::SELF_SEND_FAMILY.include?(trace_insn.op) then :self_send
               else :position_mismatch
               end
      return loop_flow_refuse(irep, trace_idx, reason)
    end

    reg = original.reg
    return loop_flow_refuse(irep, trace_idx, :opaque_reg) if fixnum_proof_ctx(irep)[:upvars].include?(reg)

    defs = BytecodeIR.for(irep).reaching_definitions(trace_idx, reg, follow_moves: true,
                                                                    opaque_regs: fixnum_proof_ctx(irep)[:upvars], shared: true)
    return loop_flow_refuse(irep, trace_idx, :unproven_definition) if defs.nil? || defs.empty?

    writers = defs.map { |d| d.index.negative? ? nil : BytecodeIR.for(irep).source_at(d.index) }
    # The receiver holds the loop element (the block's parameter R1, possibly copied: its definition is the entry
    # value, index ENTRY, or the ENTER that binds it) and the body writes R1 again.
    element = defs.any? do |d|
      d.reg == LOOP_ELEMENT_REG && (d.index.negative? || BytecodeIR.for(irep).source_at(d.index).op == :ENTER)
    end
    if element && loop_element_reassigned?(irep)
      return loop_flow_refuse(irep, trace_idx, :element_reassigned)
    end

    upvars = writers.map { |w| w&.op == :GETUPVAR && w.upvar_ref&.last&.zero? ? w.upvar_ref.first : nil }
    return loop_flow_accept(irep, trace_idx, :local, { irep: irep, idx: trace_idx, insn: original }) if upvars.none?

    loop_upvar_position(original, upvars, irep, trace_idx)
  end

  # The method's flow at the loop's SENDB for the method register every definition reads (one register, or refused).
  def loop_upvar_position(original, upvars, irep, trace_idx)
    parent = @inline_loop_parent
    return loop_flow_refuse(irep, trace_idx, :upvar_no_position) unless parent && parent[:block_irep].equal?(irep) &&
                                                                         parent[:idx]
    return loop_flow_refuse(irep, trace_idx, :mixed_definitions) unless upvars.uniq.size == 1 && upvars.first

    host = parent[:irep]
    k = upvars.first
    return loop_flow_refuse(irep, trace_idx, :upvar_written) if fixnum_proof_ctx(host)[:upvars].include?(k)

    flow_insn = Insn.synthetic(:SEND, "R#{k} :#{original.sym} n=#{original.args.to_s[/n=(\d+)/, 1] || 0}")
    loop_flow_accept(irep, trace_idx, :upvar, { irep: host, idx: parent[:idx], insn: flow_insn })
  end

  def loop_flow_accept(irep, trace_idx, path, position)
    CodeGen::LOOP_FLOW_ACCEPTED[[irep.label, trace_idx, path, BytecodeIR.for(irep).source_at(trace_idx)&.sym]] = true
    position
  end

  # LOOP_FLOW_POSITION: (body, position, reason, send name) of each refused inlined-loop position, and
  # (body, position, path, send name) of each one given a flow position. BC2CPP_LOOP_FLOW_REPORT=1 prints the
  # counts at exit; =2 also one line per send (for the census join by name).
  LOOP_FLOW_REFUSALS = {}
  LOOP_FLOW_ACCEPTED = {}
  at_exit do
    report = ENV['BC2CPP_LOOP_FLOW_REPORT']
    if report == '1' || report == '2'
      accepted = LOOP_FLOW_ACCEPTED.keys.group_by { |k| k[2] }.transform_values(&:size)
      refused = LOOP_FLOW_REFUSALS.keys.group_by { |k| k[2] }.transform_values(&:size)
      warn "bc2cpp loop_flow accepted: #{accepted.sort.map { |r, c| "#{r} #{c}" }.join(', ')}"
      warn "bc2cpp loop_flow refused: #{refused.sort.map { |r, c| "#{r} #{c}" }.join(', ')}"
      next unless report == '2'

      LOOP_FLOW_ACCEPTED.each_key { |k| warn "bc2cpp loop_flow site: #{k[3]} #{k[2]} #{k[0]}:#{k[1]}" }
      LOOP_FLOW_REFUSALS.each_key { |k| warn "bc2cpp loop_flow site: #{k[3]} #{k[2]} #{k[0]}:#{k[1]}" }
    end
  end

  # The block's mandatory parameter (R1) is the loop element in the inlined each/map/select bodies.
  LOOP_ELEMENT_REG = 1

  # The body writes R1 after ENTER bound it: a nested block's SETUPVAR (not one of the body's instructions) or the body's
  # own leading-register write. Not may_write?, which counts EXCEPT/RESCUE as writing every register.
  def loop_element_reassigned?(irep)
    @loop_element_reassigned ||= {}.compare_by_identity
    @loop_element_reassigned.fetch(irep) do
      @loop_element_reassigned[irep] = BytecodeIR.own_upvar_written_regs(irep).include?(LOOP_ELEMENT_REG) ||
                                       BytecodeIR.for(irep).each_source.any? do |i, _|
                                         i.reg == LOOP_ELEMENT_REG && i.op != :ENTER &&
                                           !NumericFlow::NO_WRITE_OPS.include?(i.op)
                                       end
    end
  end

  # Counted once per (body, position, reason): compile_send runs on a site more than once.
  def loop_flow_refuse(irep, trace_idx, reason)
    CodeGen::LOOP_FLOW_REFUSALS[[irep.label, trace_idx, reason, BytecodeIR.for(irep).source_at(trace_idx)&.sym]] = true
    nil
  end

  def c_string_literal(s)
    '"' + s.bytes.map { |b| format('\\x%02x', b) }.join + '"'
  end
end
