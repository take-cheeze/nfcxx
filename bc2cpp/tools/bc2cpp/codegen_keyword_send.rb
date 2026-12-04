# frozen_string_literal: true

require_relative 'bytecode_ir'
require_relative 'bytecode_ir_containers'

# CodeGen: keyword and splat sends.

class CodeGen
  # compile_keyword_send (below), KEYWORD_CALLSITE_SUPPORT: compile a SEND/SSEND
  # with keyword arguments (`n=2|nk=1`) into a direct `_impl` call, or return nil
  # (the caller keeps `#error`). Direct call only: mrb_funcall* can never carry
  # keywords (`ci->nk = 0` in funcall_args_capture, vm.c); only OP_SEND packs
  # them, and the callee's `_impl` takes each keyword as parameters.
  # Layout (`SSEND R9 :deal_attack n=3|nk=1`): n positionals after the
  # destination, then nk (sym, value) pairs. Only literal keys (a LOADSYM,
  # verified by backward scan) are supported. The callee must be MONO, compile
  # clean, have a keyword_arg_table covering the keys, and match the positional
  # arity. A missing optional keyword passes mrb_nil_value() + given=0 (what
  # the entry wrapper does); a missing required one is refused (the interpreter
  # would raise ArgumentError).
  #
  # literal_symbol_write: is every write of `reg` that reaches instruction `use` a `LOADSYM` of one name? That name,
  # else nil. Shared by compile_keyword_send and splat_hash_literal_pairs.
  def literal_symbol_write(irep, use, reg)
    writers = BytecodeIR.reaching_writer_indices(irep, use, reg)&.map { |i| BytecodeIR.for(irep).source_at(i) }
    return nil unless writers&.all? { |w| w.op == :LOADSYM }

    names = writers.map { |w| w.sym_token&.sub(/\A:/, '') }.uniq
    names.size == 1 ? names.first : nil
  end

  # The index of the one write of `reg` that reaches instruction `use`, or nil: a join has several, and an
  # unprovable register has none to offer.
  def sole_reaching_write(irep, use, reg)
    indices = BytecodeIR.reaching_writer_indices(irep, use, reg)
    indices.first if indices&.size == 1
  end

  # KEYWORD_CALLSITE_SUPPORT: the shared tail of compile_keyword_send (MONO
  # resolution, keyword/arity checks, `_impl` call), reused by compile_splat_send
  # for unrolled splat register lists. argv/kw_val_exprs are C++ expressions.
  # splat: a C++ expression for a `**h` Hash (KEYWORD_SPLAT_STATIC). Then the keywords are the callee's own, each read
  # from the hash at run time, and the hash's keys are checked against them.
  # proof_site: [irep, idx, reg] of the send, for MONO_RECEIVER_PROOF; fallback: a Proc building the else arm of a
  # receiver guard when the call carries no keywords (KEYWORDLESS_CALL's by-name send).
  def compile_keyword_call(name:, d:, recv:, n:, argv:, kw_names:, kw_val_exprs:,
                           self_implicit: false, owner_def: nil, constant_target: nil, splat: nil,
                           proof_site: nil, fallback: nil)
    # MONO only, no TYPED. An unproven MONO receiver takes MONO_RECEIVER_PROOF's guard, whose else arm is the
    # keyword send (bc2cpp_send_kw).
    # CONSTANT_OBJECT_KEYWORD: a constant_target (constant_object_keyword_target) is the definition the receiver's
    # class object reaches exactly, so it replaces the name-wide MONO lookup, which two definers defeat.
    target = constant_target || monomorphic_target(name)
    # LEXICAL_SELF_KEYWORD_SUPPORT: a POLY name can still have one reachable
    # definition for an implicit-self send in a class with no subclasses (see
    # lexical_self_keyword_target). A certain, not traced, fact, so no guard or
    # fallback; the checks below apply unchanged. Only consulted after
    # monomorphic_target declined.
    lexical_self = false
    if target.nil?
      target = lexical_self_keyword_target(name, self_implicit: self_implicit, owner_def: owner_def)
      lexical_self = !target.nil?
    end
    return nil unless target&.irep

    mono = !lexical_self && constant_target.nil?
    # EXPLICIT_RECEIVER_VISIBILITY: OP_SEND raises for a private or protected method; KEYWORD_DYNAMIC_SEND checks it.
    return nil if mono && !self_implicit && mono_receiver_proof_enabled? && !explicit_call_visible?(name, target)

    # monomorphic_target already checked compiles_clean?; fetch the irep for the
    # checks below.
    callee_irep = @ireps.fetch(target.irep)
    # KEYWORD_REST_ONLY: a callee with only `**opts` takes the literal pairs as one fresh Hash (see keyword_rest_call).
    # A `**h` site has no static list of keys to hand that Hash, so such a callee stays `#error`.
    return nil if splat && keyword_rest_only_shape?(callee_irep)
    if keyword_rest_only_shape?(callee_irep)
      # MONO_RECEIVER_PROOF: an unproven receiver keeps KEYWORD_DYNAMIC_SEND.
      return nil if mono && mono_receiver_proof(name, target, recv: recv, self_implicit: self_implicit, owner_def: owner_def,
                                                irep: proof_site&.at(0), idx: proof_site&.at(1),
                                                reg: proof_site&.at(2)) != :proven

      return keyword_rest_call(target, callee_irep, d: d, recv: recv, n: n, argv: argv, kw_names: kw_names,
                               kw_val_exprs: kw_val_exprs, lexical_self: lexical_self)
    end
    kw_table = keyword_arg_table(callee_irep)
    return nil unless kw_table
    kw_names = kw_table.map { |k| k[:name].to_s } if splat
    # KEYWORD_CALLSITE_OPTIONAL_POSITIONAL_SUPPORT: the callee's positional arity
    # is [mand, mand + opt]; with opt 0 this is the old exact match.
    # Sound per vm.c OP_ENTER with kd set: OP_SEND packs the nk pairs into one Hash
    # at regs[mrb_ci_kidx(ci)] and sets `ci->nk = CALL_MAXARGS`, so argc counts
    # positionals only (the `!kd` fold-back arm is unreachable since
    # keyword_arg_table requires kw > 0). Optional-slot resolution is then a
    # function of argc alone: the check admits m1 <= argc <= len (len = m1 + o
    # here) and the initializer skip picks jump-table entry argc - m1, which is
    # `bc2cpp_given_opt`; the call site's static `n - t_mand` reproduces it.
    # optional_arg_table's jump targets must have resolved (not just opt > 0),
    # since bc2cpp_given_opt only means this when the callee's dispatch switch was
    # emitted.
    t_mand = mandatory_arity(callee_irep)
    t_opt = optional_arity(callee_irep)
    return nil unless n.between?(t_mand, t_mand + t_opt)
    return nil if t_opt.positive? && !optional_arg_table(callee_irep)[1]
    return nil unless (kw_names - kw_table.map { |k| k[:name] }).empty?

    # Every required keyword must be present, or the interpreter raises
    # ArgumentError.
    required = kw_table.select { |k| k[:required] }.map { |k| k[:name] }
    return nil unless (required - kw_names).empty?

    # Same emission-eligibility guard as compile_send: no `_impl` for owners this
    # run does not emit.
    if @only_owners && !@only_owners.include?(target.owner)
      return nil unless @other_owners&.include?(target.owner)
    end
    impl = cpp_name(target.owner, target.name) + '_impl'
    # KEYWORD_CALLSITE_ARITY_FIX: the argument list must match the callee's
    # `_impl` exactly: compile_method adds `mrb_int bc2cpp_kw_given_<name>` only
    # for OPTIONAL keywords (`kw[:required] ? [value] : [value, given]`), since
    # mrb_get_args already guarantees required ones. Emitting a flag for every
    # keyword shifted later arguments (g++: "could not convert '1'" / "too many
    # arguments").
    # A required keyword is never absent here (refused above), so the
    # "not passed" arm applies only to optional keywords.
    kw_args = kw_table.flat_map do |kw|
      if splat
        # NAME_LITERALS: the key is a symbol at the call (mrb_intern_lit: a constant without presym names).
        key = "mrb_intern_lit(M, #{c_string_literal(kw[:name].to_s)})"
        req = kw[:required] ? 'true' : 'false'
        val = "bc2cpp_kwsplat_value(M, bc2cpp_kwd, #{key}, #{req})"
        next kw[:required] ? [val] : [val, "bc2cpp_kwsplat_has(M, bc2cpp_kwd, #{key})"]
      end
      ci = kw_names.index(kw[:name])
      val = ci ? kw_val_exprs[ci] : 'mrb_nil_value()'
      kw[:required] ? [val] : [val, ci ? '1' : '0']
    end
    # KEYWORD_CALLSITE_OPTIONAL_POSITIONAL_SUPPORT: `_impl`'s parameters are all
    # `mand + opt` positionals, then `mrb_int bc2cpp_given_opt` when opt > 0, then
    # the keywords, e.g.
    #
    #   mrb_value Game__Battle_deal_attack_impl(mrb_state* M, mrb_value self,
    #       mrb_value b, mrb_value target, mrb_value swing_index,
    #       mrb_int bc2cpp_given_opt,
    #       mrb_value bc2cpp_kwarg_charged, mrb_int bc2cpp_kw_given_charged)
    #
    # so the padding goes BEFORE kw_args (appending would shift every keyword, the
    # KEYWORD_CALLSITE_ARITY_FIX error class). Omitted optionals get
    # mrb_nil_value(), never read because the callee's switch jumps to the default
    # code, which overwrites the register.
    opt_args = []
    opt_args = Array.new(t_mand + t_opt - argv.size, 'mrb_nil_value()') if t_opt.positive?
    # KEYWORD_YIELD: a callee that yields takes the block after the positionals. This send carries none (a keyword send
    # with a literal block never reaches here), so it is nil, as the interpreter's frame would hold.
    if takes_block_param?(callee_irep)
      return nil if @call_block_expr

      opt_args << 'mrb_nil_value()'
    end
    opt_args << (argv.size - t_mand).to_s if t_opt.positive?
    call = "r#{d} = #{impl}(M, #{([recv] + argv + opt_args + kw_args).join(', ')});"
    # LEXICAL_SELF_KEYWORD_SUPPORT: a marker distinct from MONO (one definition
    # program-wide vs. a provably exact self class), spelled like compile_send's
    # LEXICAL_SELF, and absent from RUNTIME_DEF_DYNAMIC_MARKERS so
    # runtime_def_devirt_audit checks it.
    note =
      if lexical_self
        "  // LEXICAL_SELF :#{name} -> #{target.owner}##{target.name} (keyword call; self, statically " \
          "known -- #{target.owner} has no subclasses anywhere in this closed world, so this " \
          "implicit-self send can reach no other definition of this POLY name), direct C++ call " \
          "(no by-name send)\n"
      else
        "  // MONO :#{name} -> #{target.owner}##{target.name} (keyword call), direct C++ call (no by-name send)\n"
      end
    if mono
      proof = mono_receiver_proof(name, target, recv: recv, self_implicit: self_implicit, owner_def: owner_def,
                                  irep: proof_site&.at(0), idx: proof_site&.at(1), reg: proof_site&.at(2))
      unless proof == :proven
        # A `**h` call checks the Hash before the lookup; its unproven receiver keeps the dynamic send.
        return nil if splat

        return mono_keyword_guarded(name, target, d, recv, argv, kw_names, kw_val_exprs, call, proof,
                                    self_implicit: self_implicit, fallback: fallback)
      end
    end
    return "#{note}  #{call}\n" unless splat

    # The hash is converted once, and every key must be one the callee declares (an unknown key is the ArgumentError
    # the interpreter raises).
    names = kw_table.map { |k| "mrb_intern_lit(M, #{c_string_literal(k[:name].to_s)})" }
    check_names = names.empty? ? 'nullptr' : 'bc2cpp_kwsplat_names'
    decl = names.empty? ? '' : "    const mrb_sym bc2cpp_kwsplat_names[] = {#{names.join(', ')}};\n"
    "  {\n    mrb_value bc2cpp_kwd = bc2cpp_kwsplat_hash(M, #{splat});\n#{decl}" \
      "    bc2cpp_kwsplat_check(M, bc2cpp_kwd, #{check_names}, #{names.size});\n" \
      "#{note}  #{call}\n  }\n"
  end

  # MONO_RECEIVER_PROOF for a keyword call: a nil test (nil's NoMethodError) for a nil-or-proven receiver, else the
  # exact owner guard whose else arm is the send OP_SEND makes (KEYWORD_DYNAMIC_SEND's Hash and bc2cpp_send_kw).
  def mono_keyword_guarded(name, target, d, recv, argv, kw_names, kw_val_exprs, call, proof, self_implicit:, fallback:)
    nil_arm = proof == :nilable && mono_nil_arm(d, recv, name, argv)
    if nil_arm
      return "  // MONO_NILABLE :#{name} -> #{target.owner}##{target.name} (keyword call; receiver nil or proven to " \
             "reach #{target.owner}), nil test then direct C++ call\n" \
             "  if (mrb_nil_p(#{recv})) {\n    #{nil_arm}  } else {\n    #{call}\n  }\n"
    end

    guardable = mono_guardable_owner?(target.owner)
    check, listed = mono_receiver_check(target.owner, recv)
    fallback = if fallback then fallback.call(guardable ? listed : nil)
               else mono_keyword_send_line(d, recv, name, argv, kw_names, kw_val_exprs, explicit: !self_implicit)
               end
    unless guardable
      return "  // MONO_UNPROVEN :#{name} -> #{target.owner}##{target.name} (keyword call; no class to guard), by-name send\n" \
             "  #{fallback}"
    end
    "  // MONO_GUARD :#{name} -> #{target.owner}##{target.name} (keyword call; receiver unproven), " \
      "runtime-class-checked direct C++ call, by-name send fallback\n" \
      "  if (#{BranchHints.likely(check)}) {\n    #{call}\n" \
      "  } else {\n    #{fallback}  }\n"
  end

  def mono_keyword_send_line(d, recv, name, argv, kw_names, kw_val_exprs, explicit:)
    out = +"{\n"
    out << "      mrb_value bc2cpp_kwd_argv[] = { #{argv.join(', ')} };\n" unless argv.empty?
    out << "      mrb_value bc2cpp_kwd = mrb_hash_new_capa(M, #{kw_names.size});\n"
    kw_names.each_with_index do |kname, k|
      out << "      mrb_hash_set(M, bc2cpp_kwd, mrb_symbol_value(mrb_intern_cstr(M, #{c_string_literal(kname.to_s)})), " \
             "#{kw_val_exprs[k]});\n"
    end
    out << "      #{RegName[d]} = bc2cpp_send_kw(M, #{recv}, mrb_intern_cstr(M, #{c_string_literal(name)}), #{argv.size}, " \
           "#{argv.empty? ? 'NULL' : 'bc2cpp_kwd_argv'}, bc2cpp_kwd, #{explicit}, self);\n"
    out << "    }\n"
  end

  # KEYWORD_REST_ONLY: a keyword send to a callee whose only keyword parameter is `**opts`. The literal pairs become one
  # fresh Hash, built after the positionals, and that Hash is the callee's last parameter. Only the exact positional
  # count is taken (no optionals), and the same owner guard as compile_keyword_call applies.
  def keyword_rest_call(target, callee_irep, d:, recv:, n:, argv:, kw_names:, kw_val_exprs:, lexical_self:)
    return nil unless n == mandatory_arity(callee_irep) && optional_arity(callee_irep).zero?
    return nil if @only_owners && !@only_owners.include?(target.owner) && !@other_owners&.include?(target.owner)

    impl = cpp_name(target.owner, target.name) + '_impl'
    pairs = kw_names.each_with_index.map do |name, i|
      "    mrb_hash_set(M, bc2cpp_kwrest, mrb_symbol_value(mrb_intern_cstr(M, #{name.inspect})), #{kw_val_exprs[i]});\n"
    end.join
    call = "{\n    mrb_value bc2cpp_kwrest = mrb_hash_new(M);\n#{pairs}" \
           "    r#{d} = #{impl}(M, #{([recv] + argv + ['bc2cpp_kwrest']).join(', ')});\n  }"
    note = if lexical_self
             "  // LEXICAL_SELF keyword rest (see lexical_self_keyword_target), direct C++ call (no by-name send)\n"
           else
             "  // MONO keyword rest -> #{target.owner}##{target.name}, direct C++ call (no by-name send)\n"
           end
    "#{note}  #{call}\n"
  end

  # KEYWORDLESS_CALL: a send with no keyword pairs to the one
  # definition of a name whose parameters include keywords. Every keyword is
  # then "not passed", which compile_keyword_call already lowers (given = 0), so
  # the omitted-defaults call needs no dispatch. Declines whenever the ordinary
  # path can take the target itself (pure arity) or the callee has a required
  # keyword (the interpreter raises ArgumentError). An embedding owner keeps its
  # runtime class guard, as MONO_EMBED_GUARD does, unless self is exactly it.
  def compile_keywordless_call(name:, d:, recv:, n:, argv:, self_implicit:, owner_def:, irep:, idx:)
    target = monomorphic_target(name) ||
             lexical_self_keyword_target(name, self_implicit: self_implicit, owner_def: owner_def)
    return nil unless target&.irep

    callee = @ireps.fetch(target.irep)
    return nil if pure_mandatory_or_optional_arity?(callee) || keyword_arg_table(callee).nil?
    # An explicit receiver may not reach a private or protected method.
    return nil unless self_implicit || target.visibility == :public

    site = closed_world_site(recv, irep, idx, owner_def)
    # `listed` nil: no guard took a class out (MONO_UNPROVEN), so only the plain send is right.
    fallback = lambda do |listed|
      keywordless_fallback? && listed ? guarded_fallback_line(d, recv, name, argv, listed, site) : dynamic_dispatch_line(d, recv, name, argv)
    end
    call = compile_keyword_call(name: name, d: d, recv: recv, n: n, argv: argv, kw_names: [], kw_val_exprs: [],
                                self_implicit: self_implicit, owner_def: owner_def,
                                proof_site: !self_implicit && idx && recv == RegName[d] ? [irep, idx, d.to_i] : nil,
                                fallback: fallback)
    return nil unless call
    # MONO_RECEIVER_PROOF already guarded an unproven receiver.
    return call if !embeds_storage?(target.owner) || call.match?(%r{// MONO_(?:GUARD|NILABLE|UNPROVEN) })

    return call if self_implicit && site&.dig(:self_owner) == target.owner && @closed_world&.exact_class?(target.owner)

    check = exact_class_guard(owner_class_ptr_expr(target.owner), recv)
    # KEYWORDLESS_FALLBACK: the keywordless call is an ordinary send of `name` with `argv`, so the
    # else arm is MONO_EMBED_GUARD's: the closed world's proven fallback (nomethod / unlisted-class arms) or,
    # when it cannot prove the chain, the same by-name dispatch as before.
    "#{call.lines.first}  if (#{check}) {\n  #{call.lines.drop(1).join}  } else {\n    " \
      "#{fallback.call([target.owner])}  }\n"
  end

  # BC2CPP_KEYWORDLESS_FALLBACK=0 restores the by-name else arm of the embedding-owner guard.
  def keywordless_fallback?
    ENV['BC2CPP_KEYWORDLESS_FALLBACK'] != '0'
  end

  def compile_keyword_send(self_implicit:, irep:, idx:, owner_def:, name:, d:, n:, nk:)
    dest_reg = d.to_i
    # Keyword (sym, value) pairs sit right after the n positionals.
    kw_sym_regs = (0...nk).map { |k| dest_reg + 1 + n + k * 2 }
    kw_val_regs = (0...nk).map { |k| dest_reg + 2 + n + k * 2 }
    # Every key register must be written by a literal LOADSYM (backward scan in
    # this irep).
    kw_names = kw_sym_regs.map { |reg| literal_symbol_write(irep, idx, reg) }
    return nil if kw_names.any?(&:nil?)

    recv = self_implicit ? 'self' : "r#{d}"
    argv = (1..n).map { |k| "r#{dest_reg + k}" }
    constant_target = constant_object_keyword_target(name, irep: irep, idx: idx, d: dest_reg,
                                                     owner_def: owner_def, self_implicit: self_implicit)
    direct = compile_keyword_call(name: name, d: d, recv: recv, n: n, argv: argv,
                                  kw_names: kw_names, kw_val_exprs: kw_val_regs.map { |r| "r#{r}" },
                                  self_implicit: self_implicit, owner_def: owner_def,
                                  constant_target: constant_target, proof_site: [irep, idx, dest_reg])
    return direct if direct

    # KEYWORD_DIRECT_CONSTRUCT_SUPPORT: for `:new`, compile_keyword_call always
    # declines (Class#new has no `_impl`); the keywords belong to the target
    # class's #initialize. Tried before the Hash-as-positional fallback, which
    # correctly refuses real keyword callees.
    construct = compile_keyword_direct_construct(
      irep: irep, idx: idx, owner_def: owner_def, self_implicit: self_implicit,
      name: name, d: d, n: n, recv: recv, argv: argv, kw_names: kw_names,
      kw_val_exprs: kw_val_regs.map { |r| "r#{r}" }
    )
    return construct if construct

    # KEYWORD_HASH_POSITIONAL_SUPPORT: many sites compile_keyword_call declines are
    # not real keyword calls (the callee declares no keywords). `self_implicit`/
    # `owner_def` let that path use the lexical-self narrowing
    # (KEYWORD_HASH_LEXICAL_SELF_SUPPORT) when the every-def gate declines.
    hashpos = compile_keyword_hash_positional_send(name: name, d: d, recv: recv, n: n, nk: nk,
                                                   argv: argv, kw_sym_regs: kw_sym_regs,
                                                   kw_val_regs: kw_val_regs, kw_names: kw_names,
                                                   self_implicit: self_implicit, owner_def: owner_def,
                                                   proof_site: [irep, idx, dest_reg])
    return hashpos if hashpos

    # KEYWORD_NEVER_DEFINED_CONST_RECEIVER_SUPPORT: tried last: every other proof
    # declined, but the receiver provably never exists at runtime (see
    # compile_keyword_never_defined_const_send).
    compile_keyword_never_defined_const_send(name: name, d: d, n: n, nk: nk, irep: irep, idx: idx,
                                             argv: argv, kw_sym_regs: kw_sym_regs,
                                             kw_val_regs: kw_val_regs, kw_names: kw_names,
                                             self_implicit: self_implicit)
  end

  # CONSTANT_OBJECT_KEYWORD: the singleton definition a keyword send to a stable class/module constant reaches, or nil.
  # The same proofs as constant_receiver_send_code: the receiver is the constant's class object (constant_object_owner
  # for an explicit receiver; a module's own `def self.x` for implicit self, ClosedWorld#module_object_self?), the
  # singleton lookup has one public plain `def` (constant_object_singleton_def), and no rebinding or devirtualization
  # block applies. Instance receivers are not covered here.
  def constant_object_keyword_target(name, irep:, idx:, d:, owner_def:, self_implicit:)
    return nil unless @closed_world && irep && idx
    return nil if devirt_blocked_name?(name) || constant_object_name_rebound?(name)

    constant_owner = if self_implicit
                       base = owner_def&.owner&.end_with?('.singleton') && owner_def.owner.delete_suffix('.singleton')
                       base && @closed_world.module_object_self?(base) ? base : nil
                     else
                       constant_object_owner(irep, idx, d, owner_def&.owner)
                     end
    return nil unless constant_owner

    candidate = constant_object_singleton_def(name, constant_owner)
    return nil unless candidate&.irep && candidate.visibility == :public && candidate.kind.nil?
    return nil unless constant_object_candidate_clean?(candidate.irep) && compiles_clean?(candidate.irep)
    return nil unless !@only_owners || @only_owners.include?(candidate.owner) || @other_owners&.include?(candidate.owner)

    candidate
  end

  # KEYWORD_DIRECT_CONSTRUCT_SUPPORT: `Foo.new(a, b, k1: v1, k2: v2)` where Foo
  # is in DIRECT_CONSTRUCT_TARGETS and its #initialize declares these keywords,
  # matched by name.
  #   * compile_keyword_call cannot fire: it resolves `:new` (Class#new, no
  #     `_impl`, no keywords); the keywords belong to Foo#initialize, found via
  #     trace_new_target.
  #   * compile_keyword_hash_positional_send must not fire: it relies on the
  #     callee declaring NO keywords (OP_ENTER's kd == 0 turns the Hash into a
  #     trailing positional). Here kd == 1, so that would drop the keywords.
  # Emits the guarded bc2cpp_direct_alloc + `_impl` construct of compile_send's
  # DIRECT_CONSTRUCT_TARGETS branch, with compile_keyword_call's (value, given)
  # keyword arguments.
  # Gate: compile_send's DIRECT_CONSTRUCT_TARGETS gate with
  # mandatory_optional_and_keyword_arity? in place of pure_mandatory_arity?,
  # plus:
  #   a. keywords matched by exact name, and every required keyword present;
  #   b. no `self.new`/`self.allocate` defined ANYWHERE in the closed world
  #      (some entries are subclasses, and an inherited custom `self.new` would
  #      defeat the construct; @superclass_of may lack computed superclasses, so
  #      the whole-program question is the sound one). Adding one shuts this
  #      path off;
  #   c. #initialize's return value is discarded (`.new` returns the object).
  # nil (a safe miss) otherwise.
  def compile_keyword_direct_construct(irep:, idx:, owner_def:, self_implicit:,
                                       name:, d:, n:, recv:, argv:, kw_names:, kw_val_exprs:)
    return nil unless name == 'new' && irep && idx

    # KEYWORD_IMPLICIT_NEW: a bare `new(a, k: v)` in a class method has the class object for its receiver,
    # exactly as the positional path knows it (implicit_singleton_self_class). Unlike a `Const.new` site, a subclass
    # reaches this one by inheriting the class method, and the guard-miss arm below cannot build its object (the
    # keywords travel as a trailing positional Hash, which a keyword #initialize does not take from a funcall). So
    # the class must have no descendants: the miss is then only a constant reassigned after the gem's init.
    known = if self_implicit
              implicit = implicit_singleton_self_class(owner_def)
              implicit if implicit && @closed_world&.exact_class?(implicit)
            else
              trace_new_target(irep, idx, d, nil, 0, nil, resolving_new: true, owner: owner_def&.owner,
                               canonical: false)
            end
    return nil unless known && DIRECT_CONSTRUCT_TARGETS.include?(known)

    # 1/2: no custom `self.new`/`self.allocate` on this class ("X.singleton"), and
    # by (b) above none anywhere, which covers inherited ones.
    no_custom_new = @registry['new'].none? { |md| md.owner == "#{known}.singleton" }
    no_custom_allocate = @registry['allocate'].none? { |md| md.owner == "#{known}.singleton" }
    return nil unless no_custom_new && no_custom_allocate

    none_anywhere = (@registry['new'] + @registry['allocate'])
                    .none? { |md| md.owner.to_s.end_with?('.singleton') }
    return nil unless none_anywhere

    # 3: #initialize is a compiling positionals-plus-keywords leaf whose
    # positional arity range covers this call's count.
    init_def = @registry['initialize'].find { |md| md.owner == known }
    return nil unless init_def&.irep

    init_irep = @ireps.fetch(init_def.irep)
    return nil unless mandatory_optional_and_keyword_arity?(init_irep)
    return nil unless compiles_clean?(init_def.irep)

    # KEYWORD_CONSTRUCT_OPTIONAL_POSITIONAL_SUPPORT: #initialize's positional
    # arity is [mand, mand + opt] (0 optional for older entries: an exact match).
    # Class#new forwards all arguments to #initialize, so the OP_ENTER argument of
    # KEYWORD_CALLSITE_OPTIONAL_POSITIONAL_SUPPORT (compile_keyword_call) applies:
    # with kd set, argc counts positionals only and the jump-table entry is
    # argc - m1 = `bc2cpp_given_opt`. The optional table's jump targets must have
    # resolved.
    t_mand = mandatory_arity(init_irep)
    t_opt = optional_arity(init_irep)
    return nil unless n.between?(t_mand, t_mand + t_opt)
    return nil if t_opt.positive? && !optional_arg_table(init_irep)[1]

    # (a): exact keyword-name match, and every required keyword supplied.
    kw_table = keyword_arg_table(init_irep)
    return nil unless kw_table
    # KEYWORD_YIELD: an initialize that takes the block is not built here (its `_impl` has the block parameter).
    return nil if takes_block_param?(init_irep)
    return nil unless (kw_names - kw_table.map { |k| k[:name] }).empty?

    required = kw_table.select { |k| k[:required] }.map { |k| k[:name] }
    return nil unless (required - kw_names).empty?

    # 4: the ONLY_OWNERS/OTHER_OWNERS emission guard.
    owner_emitted = !@only_owners || @only_owners.include?(known) || @other_owners&.include?(known)
    return nil unless owner_emitted

    accessor = direct_construct_class_expr(known)
    init_impl = cpp_name(known, 'initialize') + '_impl'
    # (value, given) arguments as in compile_keyword_call (see
    # KEYWORD_CALLSITE_ARITY_FIX).
    kw_args = kw_table.flat_map do |kw|
      ci = kw_names.index(kw[:name])
      val = ci ? kw_val_exprs[ci] : 'mrb_nil_value()'
      kw[:required] ? [val] : [val, ci ? '1' : '0']
    end
    # KEYWORD_CONSTRUCT_OPTIONAL_POSITIONAL_SUPPORT: `_impl` takes `mand + opt`
    # positionals, then `bc2cpp_given_opt`, then the keywords:
    #
    #   mrb_value Game__Battle_initialize_impl(mrb_state* M, mrb_value self,
    #       mrb_value allies, mrb_value enemies, mrb_value rng,
    #       mrb_value states, mrb_value variance, mrb_value criticals,
    #       mrb_value accuracy, mrb_value first_strike, mrb_value attributes,
    #       mrb_value ai, mrb_int bc2cpp_given_opt,
    #       mrb_value bc2cpp_kwarg_rpg2003, mrb_int bc2cpp_kw_given_rpg2003,
    #       mrb_value bc2cpp_kwarg_party,   mrb_int bc2cpp_kw_given_party,
    #       mrb_value bc2cpp_kwarg_battle_type,
    #       mrb_int bc2cpp_kw_given_battle_type);
    #
    # so padding is spliced before kw_args (as in compile_keyword_call).
    # Placeholders are never read (the default code overwrites them). A short
    # argument list would be a g++ error, so omitted optionals are padded.
    opt_args = []
    if t_opt.positive?
      opt_args = Array.new(t_mand + t_opt - argv.size, 'mrb_nil_value()')
      opt_args << (argv.size - t_mand).to_s
    end
    note = "  // MONO :new -> #{known}, direct compiled construct with real KEYWORD arguments " \
           "(bc2cpp_direct_alloc + #{init_impl}) -- skips Class#new's own allocate+initialize " \
           "dispatch chain entirely; #{known}#initialize's own return value is discarded (real " \
           "Ruby .new always returns the new object, never whatever #initialize itself returns).\n" \
           "  // The keywords here are REAL keyword parameters of #{known}#initialize (matched by " \
           "NAME against its own KEY_P/KARG table, not by count), passed as the same explicit " \
           "(value, given) pairs its compiled _impl signature already declares -- NOT packed into " \
           "a trailing positional Hash, which is only correct for a callee declaring no keywords " \
           "at all (vm.c OP_ENTER's own kd == 0 arm; see compile_keyword_hash_positional_send).\n" \
           "  // Runtime-guarded exactly the way the non-keyword direct-construct path is: " \
           "#{known} could have been reassigned at the constant level since #{direct_construct_class_fn(known)}'s own " \
           "class was captured at gem-init, so #{recv} (this call site's own already-resolved " \
           "receiver) is compared against it rather than trusted outright, falling back to " \
           "ordinary mrb_funcall if they differ.\n"
    # The guard-miss arm: mrb_funcall cannot carry keywords (`ci->nk = 0`), and
    # OP_ENTER has no trailing-Hash-to-keywords conversion for kd == 1, so a plain
    # funcall would silently drop them (and, the keywords being optional, not
    # raise). Instead the pairs are packed into one Hash passed as a trailing
    # positional, exactly what OP_SEND does before OP_ENTER (hash_new_from_regs;
    # see compile_keyword_hash_positional_send). The arm is only reachable if the
    # constant was reassigned after gem init; the keys come from the literal
    # symbols literal_symbol_write proved.
    kw_hash = String.new
    kw_hash << "    mrb_value bc2cpp_kwh = mrb_hash_new_capa(M, #{kw_names.size});\n"
    kw_names.each_with_index do |kn, k|
      kw_hash << "    mrb_hash_set(M, bc2cpp_kwh, " \
                 "mrb_symbol_value(mrb_intern_cstr(M, \"#{kn}\")), #{kw_val_exprs[k]});\n"
    end
    # GUARD_VIOLATION: a stable class constant cannot have been reassigned, so the miss is an error.
    # SELF_NEW_LEAF: `self` of a singleton method of a class the closed world proves a leaf is that class
    # object itself, whatever its constant names now, so the miss is an error too.
    leaf_self = self_implicit && @closed_world&.known_subclasses(known) == [known]
    proven_identity = argv.size < FUNCALL_ARGC_MAX &&
                      (leaf_self || new_receiver_constant_proven?(irep, idx, name, known, owner_def&.owner))
    else_arm = if proven_identity
                 guard_violation_line(d, recv, name, argv + ['bc2cpp_kwh'], 'NEW_IDENTITY')
               else
                 dynamic_dispatch_line(d, recv, name, argv + ['bc2cpp_kwh'])
               end
    # INITIALIZER_DIRECT: a violation never dispatches, so the construct reaches #initialize only through `_impl`.
    note += "  // INITIALIZER_DIRECT #{irep.label}:#{idx} #{init_def.owner}\n" if proven_identity
    "#{note}" \
      "  if (mrb_class_ptr(#{recv}) == #{accessor}) {\n" \
      "    r#{d} = bc2cpp_direct_alloc(M, mrb_class_ptr(#{recv}));\n" \
      "    #{init_impl}(M, #{(["r#{d}"] + argv + opt_args + kw_args).join(', ')});\n" \
      "  } else {\n" \
      "#{kw_hash}" \
      "    #{else_arm}" \
      "  }\n"
  end

  # KEYWORD_HASH_POSITIONAL_SUPPORT: a SEND/SSEND with `n=N|nk=K` whose callee
  # declares NO keyword parameters: the VM hands it one ordinary trailing
  # positional Hash (`def foo(opts)`). Only the call site needs work.
  # Callee entry shapes:
  #     def bar(h)      ->  ENTER 1:0:0:0:0:0:0:0   (kw=0, kwrest=0)
  #     def baz(a, h)   ->  ENTER 2:0:0:0:0:0:0:0
  #     def kw(a, name: nil, x: 0)
  #                     ->  ENTER 1:0:0:0:2:0:0:0   (kw=2), then KEY_P ... KEYEND
  # and the call-site layout is compile_keyword_send's (n positionals, then K
  # (sym, value) pairs):
  #   f.bar(name: 1, x: 2)     ->  19 022 LOADSYM  R3  :name
  #                                19 025 LOADI_1  R4  (1)
  #                                19 027 LOADSYM  R5  :x
  #                                19 030 LOADI_2  R6  (2)
  #                                19 032 SEND     R2  :bar   n=0|nk=2
  #
  # vm.c semantics:
  #   1. OP_SEND packs unconditionally, knowing nothing about the callee:
  #        else if (nk > 0) {  /* pack keyword arguments */
  #          mrb_int kidx = a+(n==CALL_MAXARGS?1:n)+1;
  #          mrb_value kdict = hash_new_from_regs(mrb, nk, kidx);
  #          regs[kidx] = kdict;
  #          nk = CALL_MAXARGS;
  #   2. OP_ENTER decides what the Hash means:
  #        mrb_int kd = (MRB_ASPEC_KEY(a) > 0 || MRB_ASPEC_KDICT(a))? 1 : 0;
  #        ...
  #        if (!kd) {
  #          if (!mrb_nil_p(kdict) && mrb_hash_p(kdict) && mrb_hash_size(mrb, kdict) > 0) {
  #            if (argc < 14) {
  #              ci->n++;
  #              argc++;    /* include kdict in normal arguments */
  #            }
  #            ...
  #          }
  #          kdict = mrb_nil_value();
  #          ci->nk = 0;
  #      i.e. with kd == 0 the Hash is appended to the positionals and nk is 0.
  # So the translation is: build the Hash from the K pairs, then an ordinary
  # positional call with N+1 arguments. mrb_funcall's `ci->nk = 0` is exactly the
  # state OP_ENTER would produce anyway.
  #
  # Soundness gate: keyword_hash_positional_callee?(irep, n + 1) on EVERY
  # registry def of the name:
  #   - key/kdict zero (kd == 0) and rest/post/block/noblock zero; optional
  #     positionals are fine (the Hash lands in the next free slot)
  #     (KEYWORD_HASH_POSITIONAL_OPTIONAL_ARG_SUPPORT);
  #   - `total.between?(mand, mand + opt)`: only argc ranges OP_ENTER accepts;
  #   - every def, because mrb_funcall resolves at runtime, so all possible
  #     targets must agree (`:load_h`, when every `(h)` def agrees, compiles;
  #     `:close_message`, whose defs disagree, does not);
  #   - a `<native>` def fails (its argument spec is invisible), which keeps
  #     `:new` sites out;
  #   - `n < 14`, vm.c's `if (argc < 14)` arm.
  # KEYWORD_HASH_LEXICAL_SELF_SUPPORT: when the every-def gate fails, an
  # implicit-self send in a class with no subclasses can only reach that class's
  # def (lexical_self_keyword_target), so the gate runs against that def alone.
  # The marker stays KEYWORD_HASH_POSITIONAL (a dynamic bind).
  # KEYWORD_HASH_DEVIRT_SUPPORT: once packed it is an ordinary positional send of
  # `total = n + 1` arguments, so MONO (monomorphic_target plus arity in [mand,
  # mand + opt], ONLY_OWNERS, no NATIVE_ARGS positions; optional padding
  # as in compile_keyword_call) and then POLY_SMALL_N (compile_poly_small_n with
  # the Hash appended) apply. TYPED is not attempted (no trace context here).
  # Marked KEYWORD_HASH_DEVIRT.
  # Returns the C++ or nil.
  def compile_keyword_hash_positional_send(name:, d:, recv:, n:, nk:, argv:, kw_sym_regs:,
                                           kw_val_regs:, kw_names:, self_implicit:, owner_def:, proof_site: nil)
    # vm.c's `if (argc < 14)` arm.
    return nil unless nk.positive? && n < 14

    defs = @registry[name]
    return nil if defs.nil? || defs.empty?

    total = n + 1
    all_keyword_free = defs.all? do |t|
      # A native def's argument spec is invisible, so it cannot be proven
      # keyword-free.
      next false unless t.irep

      callee_irep = @ireps[t.irep]
      next false unless callee_irep

      keyword_hash_positional_callee?(callee_irep, total)
    end

    # KEYWORD_HASH_LEXICAL_SELF_SUPPORT: retry against the one def this
    # implicit-self site can reach; anything else is a safe miss.
    lexical_self = nil
    unless all_keyword_free
      lexical_self = lexical_self_keyword_target(name, self_implicit: self_implicit, owner_def: owner_def)
      return nil unless lexical_self

      callee_irep = @ireps[lexical_self.irep]
      return nil unless callee_irep && keyword_hash_positional_callee?(callee_irep, total)
    end

    out = String.new
    if lexical_self
      out << "  // KEYWORD_HASH_POSITIONAL :#{name} (n=#{n}|nk=#{nk}) -- POLY name program-wide, but this " \
             "is an implicit-self call inside a #{lexical_self.owner} method and #{lexical_self.owner} has " \
             "NO SUBCLASS anywhere in this closed world, so the only def this send can reach is " \
             "#{lexical_self.owner}##{name}, which declares NO keyword parameters and accepts #{total} " \
             "positional arguments; real src/vm.c OP_ENTER (`if (!kd) { ... ci->n++; argc++; }`) delivers " \
             "the #{nk} keyword pair(s) to exactly it as ONE ordinary trailing positional Hash, as built " \
             "here by OP_SEND's own hash_new_from_regs. Not a keyword call at runtime at all.\n"
    else
      owners = defs.map(&:owner).join(', ')
      out << "  // KEYWORD_HASH_POSITIONAL :#{name} (n=#{n}|nk=#{nk}) -- every real def of this name " \
             "(#{owners}) declares NO keyword parameters and accepts #{total} positional arguments, " \
             "so real src/vm.c OP_ENTER (`if (!kd) { ... ci->n++; argc++; }`) delivers the " \
             "#{nk} keyword pair(s) as ONE ordinary trailing positional Hash, exactly as built here by " \
             "OP_SEND's own hash_new_from_regs. Not a keyword call at runtime at all.\n"
    end
    out << "  {\n"
    out << "    mrb_value bc2cpp_kwh = mrb_hash_new_capa(M, #{nk});\n"
    nk.times do |k|
      out << "    mrb_hash_set(M, bc2cpp_kwh, r#{kw_sym_regs[k]}, r#{kw_val_regs[k]});" \
             "  // :#{kw_names[k]}\n"
    end
    out << "    #{keyword_hash_devirt_line(name: name, d: d, recv: recv, argv: argv, total: total,
                                         self_implicit: self_implicit, owner_def: owner_def, proof_site: proof_site)}"
    out << "  }\n"
    out
  end

  # KEYWORD_HASH_DEVIRT_SUPPORT dispatch tail for the packed-Hash call: MONO, then
  # POLY_SMALL_N, else dynamic dispatch.
  def keyword_hash_devirt_line(name:, d:, recv:, argv:, total:, self_implicit: false, owner_def: nil, proof_site: nil)
    ext_argv = argv + ['bc2cpp_kwh']
    target = monomorphic_target(name)
    if target
      t_irep = @ireps.fetch(target.irep)
      t_mand = mandatory_arity(t_irep)
      t_opt = optional_arity(t_irep)
      if pure_mandatory_or_optional_arity?(t_irep) &&
         total.between?(t_mand, t_mand + t_opt) &&
         native_arg_types(target, t_mand).compact.empty? &&
         (!@only_owners || @only_owners.include?(target.owner) || @other_owners&.include?(target.owner))
        impl = cpp_name(target.owner, target.name) + '_impl'
        call_argv, = direct_call_args(target, ext_argv, impl)
        proof = mono_receiver_proof(name, target, recv: recv, self_implicit: self_implicit, owner_def: owner_def,
                                    irep: proof_site&.at(0), idx: proof_site&.at(1), reg: proof_site&.at(2))
        unless proof == :proven
          # MONO_RECEIVER_PROOF: nil's NoMethodError, or the exact owner guard with the by-name send.
          call = "r#{d} = #{impl}(M, #{([recv] + call_argv).join(', ')});"
          nil_arm = proof == :nilable && mono_nil_arm(d, recv, name, argv)
          return dynamic_dispatch_line(d, recv, name, ext_argv) unless nil_arm || mono_guardable_owner?(target.owner)

          check = nil_arm ? "!mrb_nil_p(#{recv})" : BranchHints.likely(mono_receiver_check(target.owner, recv).first)
          return "  // KEYWORD_HASH_DEVIRT :#{name} -> #{target.owner}##{target.name} (MONO_#{nil_arm ? 'NILABLE' : 'GUARD'}, " \
                 "trailing-Hash positional, direct C++ call)\n" \
                 "    if (#{check}) {\n      #{call}\n    } else {\n      " \
                 "#{nil_arm || dynamic_dispatch_line(d, recv, name, ext_argv)}    }\n"
        end
        return "  // KEYWORD_HASH_DEVIRT :#{name} -> #{target.owner}##{target.name} (MONO, trailing-Hash " \
               "positional, direct C++ call, no by-name send)\n" \
               "    r#{d} = #{impl}(M, #{([recv] + call_argv).join(', ')});\n"
      end
    end
    chained = compile_poly_small_n(name, d, recv, ext_argv, total)
    return chained.sub('POLY_SMALL_N', 'KEYWORD_HASH_DEVIRT/POLY_SMALL_N') if chained

    dynamic_dispatch_line(d, recv, name, ext_argv)
  end

  # KEYWORD_DYNAMIC_SEND: the last resort for a blockless `recv.m(a, b, k1: v1, k2: v2)` (`n=N|nk=K`, no splat) that
  # no static proof above resolved: the by-name send OP_SEND itself would make, with its keywords.
  #   * OP_SEND packs the K pairs, in order, into one fresh Hash (hash_new_from_regs: mrb_hash_new_capa(K) then
  #     mrb_hash_set per pair, keys and values read from the registers as they are) and sets nk = 15. The same Hash
  #     is built here from the same registers, so neither literal keys nor a known callee is needed.
  #   * bc2cpp_send_kw (bc2cpp.rb) passes it to mrb_funcall_send, which builds OP_SEND's frame (N positionals, the
  #     Hash, a nil block, nk = 15), so the callee's OP_ENTER, a cfunc's mrb_get_args, Class#new's forwarding and
  #     method_missing (prepare_missing) all see the keywords as keywords; it checks the callee's argument count as
  #     OP_SEND does for a cfunc. For OP_SEND (explicit receiver) bc2cpp_send_kw first makes OP_SEND's visibility check.
  # Refused, keeping `#error`:
  #   * a block of any kind (SENDB, or an ARG_SHAPES block expression): the block slot is not modelled here;
  #   * N >= 15 or K >= 15: OP_SEND then packs an Array / takes a Hash register, not this shape;
  #   * `send`/`__send__`/`public_send`: called from C (ci->cci != CINFO_NONE) mruby's send_method takes its
  #     funcall branch, whose mrb_get_args("n*&") does not forward the keyword Hash as keywords, unlike OP_SEND;
  #   * a substituted receiver or argument list (an inlined body), or no source instruction to read registers from.
  # A class-body unit (codegen_class_body.rb) takes it too: bc2cpp_send_kw is in the runtime prelude, not a checked-send
  # slot, and the unit's `self` is the class OP_SEND's protected check compares against.
  # KEYWORD_SPLAT_DYNAMIC_SEND: the packed shapes too. With `nk=*` (`m(a, **h)`) the keyword Hash is the register after
  # the positionals, which OP_SEND only checks (mrb_ensure_hash_type, a TypeError otherwise) and passes as it is; with
  # `n=*` (`m(*list, k: v)`) the positionals are the items of the Array in R(a+1), passed as values, as the other splat
  # sends do. BC2CPP_KEYWORD_SPLAT_DYNAMIC_SEND=0 keeps those `#error`.
  KEYWORD_DYNAMIC_SEND_REFUSED = %w[send __send__ public_send].freeze

  def keyword_dynamic_send(insn, self_implicit:, irep:, idx:, call_receiver:, call_arguments:)
    return nil unless keyword_dynamic_send_enabled?
    return nil unless %i[SEND SSEND].include?(insn.op) && (insn.op == :SSEND) == self_implicit
    splat = insn.positional_splat?
    kwsplat = insn.keyword_splat?
    return nil if (splat || kwsplat) && ENV['BC2CPP_KEYWORD_SPLAT_DYNAMIC_SEND'] == '0'
    return nil unless irep && idx && call_receiver.nil? && call_arguments.nil? && !@call_block_expr

    n = splat ? 0 : insn.argc
    nk = kwsplat ? 0 : insn.keyword_argc
    return nil unless n.is_a?(Integer) && nk.is_a?(Integer) && n < 15 && (kwsplat || nk.between?(1, 14))

    name = insn.sym
    return nil if name.nil? || KEYWORD_DYNAMIC_SEND_REFUSED.include?(name)

    d = insn.reg.to_i
    recv = self_implicit ? 'self' : RegName[d]
    return keyword_splat_dynamic_send(insn, d, recv, name, splat, kwsplat, n, nk) if splat || kwsplat

    argv = (1..n).map { |k| RegName[d + k] }
    base = d + 1 + n
    out = String.new
    out << "  // KEYWORD_DYNAMIC_SEND :#{name} (#{insn.argc_text}) -- no static callee; the by-name send OP_SEND makes: " \
           "the #{nk} pair(s) packed into one Hash (hash_new_from_regs), passed as keywords (mrb_funcall_send)" \
           "#{insn.op == :SEND ? ', after OP_SEND\'s explicit-receiver visibility check' : ''}\n"
    out << "  {\n"
    out << "    mrb_value bc2cpp_kwd_argv[] = { #{argv.join(', ')} };\n" unless argv.empty?
    out << "    mrb_value bc2cpp_kwd = mrb_hash_new_capa(M, #{nk});\n"
    nk.times do |k|
      out << "    mrb_hash_set(M, bc2cpp_kwd, #{RegName[base + (2 * k)]}, #{RegName[base + (2 * k) + 1]});\n"
    end
    out << "    #{RegName[d]} = bc2cpp_send_kw(M, #{recv}, mrb_intern_cstr(M, #{c_string_literal(name)}), #{n}, " \
           "#{argv.empty? ? 'NULL' : 'bc2cpp_kwd_argv'}, bc2cpp_kwd, #{insn.op == :SEND ? 'true' : 'false'}, self);\n"
    out << "  }\n"
    out
  end

  # KEYWORD_SPLAT_DYNAMIC_SEND: the by-name send of a packed shape (see KEYWORD_DYNAMIC_SEND_REFUSED's note).
  def keyword_splat_dynamic_send(insn, d, recv, name, splat, kwsplat, n, nk)
    base = d + 1 + (splat ? 1 : n)
    argc = splat ? "ary_size(#{RegName[d + 1]})" : n.to_s
    items = if splat
              "ary_items(#{RegName[d + 1]})"
            else
              n.zero? ? 'NULL' : 'bc2cpp_kwd_argv'
            end
    out = String.new
    out << "  // KEYWORD_DYNAMIC_SEND :#{name} (#{insn.argc_text}) -- no static callee; the by-name send OP_SEND makes, " \
           "the keywords passed as keywords (mrb_funcall_send)#{insn.op == :SEND ? ', after OP_SEND\'s explicit-receiver visibility check' : ''}\n"
    out << "  {\n"
    out << "    mrb_value bc2cpp_kwd_argv[] = { #{(1..n).map { |k| RegName[d + k] }.join(', ')} };\n" if !splat && n.positive?
    if kwsplat
      out << "    mrb_value bc2cpp_kwd = mrb_ensure_hash_type(M, #{RegName[base]});\n"
    else
      out << "    mrb_value bc2cpp_kwd = mrb_hash_new_capa(M, #{nk});\n"
      nk.times do |k|
        out << "    mrb_hash_set(M, bc2cpp_kwd, #{RegName[base + (2 * k)]}, #{RegName[base + (2 * k) + 1]});\n"
      end
    end
    out << "    #{RegName[d]} = bc2cpp_send_kw(M, #{recv}, mrb_intern_cstr(M, #{c_string_literal(name)}), #{argc}, " \
           "#{items}, bc2cpp_kwd, #{insn.op == :SEND ? 'true' : 'false'}, self);\n"
    out << "  }\n"
    out
  end

  # BC2CPP_KEYWORD_DYNAMIC_SEND=0 keeps such sites `#error` (the method stays interpreted).
  def keyword_dynamic_send_enabled?
    ENV['BC2CPP_KEYWORD_DYNAMIC_SEND'] != '0'
  end

  # KEYWORD_NEVER_DEFINED_CONST_RECEIVER_SUPPORT: memoized
  # IntegerConstants.defined_name_universe; without NATIVE_SRCS/FOREIGN_RUBY_SRCS
  # the picture is incomplete and no proof runs.
  def keyword_never_defined_universe
    return @keyword_never_defined_universe if defined?(@keyword_never_defined_universe)

    @keyword_never_defined_universe =
      if ENV['NATIVE_SRCS'] && ENV['FOREIGN_RUBY_SRCS']
        IntegerConstants.defined_name_universe(@ireps, Shellwords.split(ENV['NATIVE_SRCS']),
                                               Shellwords.split(ENV['FOREIGN_RUBY_SRCS']))
      end
  end

  # KEYWORD_NEVER_DEFINED_CONST_RECEIVER_SUPPORT: a keyword SEND whose receiver
  # is a bare constant defined NOWHERE in the closed world is unreachable:
  #   1. the name is absent from defined_name_universe (SETCONST/SETMCNST/
  #      CLASS/MODULE opcodes, native const/class/module definitions, foreign
  #      `NAME =`/class/module);
  #   2. such a GETCONST compiles to the lexical lookup ending in mrb_const_get,
  #      which raises NameError (src/variable.c);
  #   3. every write of the receiver register that reaches the call is that
  #      GETCONST (BytecodeIR.reaching_writer_indices), and it dominates the call.
  # So the send never executes. It is still emitted in the faithful OP_SEND form
  # (pairs packed into one trailing Hash, dynamic dispatch) so a broken proof
  # yields a well-formed send.
  # Holes (as for every whole-program gate): runtime const_set, unscanned gems,
  # eval. None define constants here (optcarrot's evals are on the `--opt`
  # path). The shape: optcarrot NES#run's guarded `StackProf.start(...)`.
  def compile_keyword_never_defined_const_send(name:, d:, n:, nk:, irep:, idx:, argv:,
                                               kw_sym_regs:, kw_val_regs:, kw_names:,
                                               self_implicit:)
    return nil if self_implicit
    return nil unless nk.positive?

    universe = keyword_never_defined_universe
    return nil if universe.nil?

    send_insn = BytecodeIR.for(irep).source_at(idx)
    return nil unless send_insn && send_insn.op == :SEND

    recv_reg = d.to_i
    # The only write of the receiver register that reaches the send must be the constant read itself.
    write_index = sole_reaching_write(irep, idx, recv_reg)
    return nil unless write_index

    write = BytecodeIR.for(irep).source_at(write_index)
    return nil unless write.op == :GETCONST

    const_name = write.const_name
    return nil unless const_name&.match?(/\A[A-Z][A-Za-z_0-9]*\z/)
    return nil if universe.include?(const_name)

    # The GETCONST must hold the register on every path to the send, so no jump or handler entry lands between.
    return nil unless BytecodeIR.write_dominates?(irep, write_index, idx, recv_reg)

    out = String.new
    out << "  // KEYWORD_NEVER_DEFINED_CONST :#{name} (n=#{n}|nk=#{nk}) -- receiver is the value of " \
           "GETCONST `#{const_name}` (addr #{write.addr}), a constant with NO definition anywhere in this " \
           "closed world (no SETCONST/SETMCNST, no CLASS/MODULE, no native mrb_define_const/const_set/" \
           "define_class/define_module, no foreign-source assignment), so that GETCONST's own scope-chain " \
           "raises NameError and this send is dynamically unreachable -- no jump or handler entry lands " \
           "between the two. The keyword packing and real dynamic dispatch emitted below are the " \
           "faithful OP_SEND shape for a call that cannot execute.\n"
    out << "  {\n"
    out << "    mrb_value bc2cpp_kwh = mrb_hash_new_capa(M, #{nk});\n"
    nk.times do |k|
      out << "    mrb_hash_set(M, bc2cpp_kwh, r#{kw_sym_regs[k]}, r#{kw_val_regs[k]});" \
             "  // :#{kw_names[k]}\n"
    end
    out << "    #{dynamic_dispatch_line(d, "r#{d}", name, argv + ['bc2cpp_kwh'])}"
    out << "  }\n"
    out
  end

  # SPLAT_UNROLL_SUPPORT: the argument expressions of the literal Array built at
  # `reg` (traced back, MOVEs followed). vm.c OP_SEND with n == CALL_MAXARGS
  # spreads whatever Array is in R(d+1) at runtime, so a fixed list exists only
  # if that register was built by a literal `ARRAY Rd N`.
  # Elements are read with `mrb_ary_ref(M, r<base>, k)`, not the source
  # registers: OP_ARRAY overwrites r<base> (element 0's register) with the Array,
  # so a bare r<base> would pass the Array as the first argument.
  # Returns C++ expressions or nil.
  def splat_array_literal_regs(irep, idx, reg)
    # One reaching write, and it is the literal: an ARRAY on one arm of a join leaves the other arm unknown.
    write_index = sole_reaching_write(irep, idx, reg)
    return nil unless write_index

    insn = BytecodeIR.for(irep).source_at(write_index)
    return nil unless %i[ARRAY ARRAY2].include?(insn.op)

    n = insn.uint_operand
    return nil if n.nil?
    # mrb_ary_ref reads the base register at the send, so the ARRAY must still hold it there.
    return nil unless BytecodeIR.write_dominates?(irep, write_index, idx, insn.reg)

    base = insn.reg.to_i
    (0...n).map { |k| "mrb_ary_ref(M, r#{base}, #{k})" }
  end

  # SPLAT_UNROLL_SUPPORT: the double-splat analogue: a literal `HASH Rd N` (pairs
  # at Rd..Rd+2N-1, see hash_element_source_scan) whose keys are all literal
  # LOADSYMs (needed to match the callee's keyword table). Returns [{name:,
  # val_reg:}] in order, or nil.
  def splat_hash_literal_pairs(irep, idx, reg)
    # One reaching write, and it is the literal (see splat_array_literal_regs).
    write_index = sole_reaching_write(irep, idx, reg)
    return nil unless write_index

    insn = BytecodeIR.for(irep).source_at(write_index)
    return nil unless insn.op == :HASH

    n = insn.uint_operand
    return nil if n.nil?
    return nil unless BytecodeIR.write_dominates?(irep, write_index, idx, insn.reg)

    base = insn.reg.to_i
    (0...n).map do |k|
      key_reg = base + (2 * k)
      val_reg = base + (2 * k) + 1
      kname = literal_symbol_write(irep, write_index, key_reg)
      return nil unless kname

      { name: kname, val_reg: "r#{val_reg}" }
    end
  end

  # SPLAT_UNROLL_SUPPORT: a `n=*` and/or `nk=*` call site compiles as an ordinary
  # call when the splatted Array/Hash traces to a fixed-size literal; otherwise
  # `#error`. Plain positional unrolls use dynamic dispatch; keyword-carrying
  # ones use compile_keyword_call's MONO `_impl` call (mrb_funcall cannot carry
  # keywords).
  # DYNAMIC_SPLAT_SUPPORT: a plain `n=*` (no `|nk=`) with a non-literal source
  # (`foo(*list)`): mrbc always builds the complete argument Array in R(dest+1)
  # before the SEND (ARRAY-then-ARYCAT, or LOADNIL-then-ARYCAT when the first
  # argument is a splat), so mrb_funcall_argv with its RARRAY_LEN/RARRAY_PTR is
  # exact. Keyword variants have no such translation and keep `#error`.
  def compile_dynamic_splat_send(name, recv, d, argv_reg, irep: nil, idx: nil, self_implicit: false)
    if name == 'call' && !self_implicit && (code = block_param_call_splat_code(irep, idx, d, recv, argv_reg))
      return code
    end

    # CORE_PROC_CALL: see dynamic_dispatch_line.
    if @compiling_core && name == 'call'
      return "// SPLAT n=* :call in a core body: a Proc is yielded to (CORE_PROC_CALL)\n" \
             "r#{d} = bc2cpp_proc_call_argv(M, self, #{recv}, ary_size(r#{argv_reg}), ary_items(r#{argv_reg}));\n"
    end
    if (owner_call = splat_owner_call_line(d, recv, name, "ary_size(r#{argv_reg})", "ary_items(r#{argv_reg})"))
      return "// SPLAT n=* :#{name} runtime-sized (not a literal), owner call over the Array's items\n#{owner_call}\n"
    end

    <<~CPP
      // SPLAT n=* :#{name} runtime-sized (not a literal), dynamic dispatch via mrb_funcall_argv
      r#{d} = bc2cpp_funcall_argv(M, #{recv}, mrb_intern_cstr(M, "#{name}"), ary_size(r#{argv_reg}), ary_items(r#{argv_reg}));
    CPP
  end

  def compile_splat_send(insn, self_implicit:, irep:, idx:, name:, d:, owner_def: nil)
    return nil unless irep && idx

    return nil unless insn.argc_operand

    return nil unless insn.positional_splat? || insn.keyword_splat?

    dest_reg = d.to_i
    recv = self_implicit ? 'self' : "r#{d}"

    next_reg = dest_reg + 1
    if insn.positional_splat?
      positional = splat_array_literal_regs(irep, idx, next_reg)
      if positional.nil?
        return nil if insn.keyword_arguments?

        return compile_dynamic_splat_send(name, recv, d, next_reg, irep: irep, idx: idx, self_implicit: self_implicit)
      end

      next_reg += 1 # the single register the splatted array itself occupied.
    else
      n = insn.argc || 0
      positional = (1..n).map { |k| "r#{dest_reg + k}" }
      next_reg += n
    end

    kw_pairs =
      if insn.keyword_splat?
        pairs = splat_hash_literal_pairs(irep, idx, next_reg)
        return nil unless pairs

        pairs
      elsif insn.keyword_arguments?
        nk = insn.keyword_argc || 0
        (0...nk).map do |k|
          key_reg = next_reg + (k * 2)
          val_reg = next_reg + (k * 2) + 1
          kname = literal_symbol_write(irep, idx, key_reg)
          return nil unless kname

          { name: kname, val_reg: "r#{val_reg}" }
        end
      else
        []
      end

    if kw_pairs.empty?
      note = "  // SPLAT #{insn.argc_text} :#{name} unrolled from a literal-sized splat, dynamic dispatch\n"
      "#{note}  #{dynamic_dispatch_line(d, recv, name, positional)}"
    else
      result = compile_keyword_call(name: name, d: d, recv: recv, n: positional.size, argv: positional,
                                     kw_names: kw_pairs.map { |p| p[:name] },
                                     kw_val_exprs: kw_pairs.map { |p| p[:val_reg] },
                                     self_implicit: self_implicit, owner_def: owner_def)
      return nil unless result

      note = "  // SPLAT #{insn.argc_text} :#{name} unrolled from a literal-sized splat/double-splat\n"
      "#{note}#{result}"
    end
  end
end
