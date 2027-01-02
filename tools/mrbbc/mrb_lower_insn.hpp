// Part of mrb_lower.cpp (included there, inside its anonymous namespace): lower_insn (one instruction) and lower_irep (one
// function).

// IVAR_LAYOUT: the layout of the class in R[a] whose body this is
inline void emit_ivar_layout(Ctx &c, Shared &sh, const mrb::Irep &body, unsigned a) {
  if (sh.sclass_bodies.count(&body) != 0 || sh.lexical.count(&body) == 0) return;
  const std::string cref = ivar_cref(sh.lexical.at(&body));
  if (g_ivar_layout.count(cref) == 0) return;
  c.line("(eval (call void &\"mrbbc_ivl_static\" " + c.reg(a) + " @\"" + ivar_layout_table(sh, cref) + "\" (const long " +
         std::to_string(g_ivar_layout.at(cref).size()) + ")))");
  if (ivar_direct_on() && g_ivar_fam.count(cref) != 0)
    c.line("(eval (call void &\"mrbbc_ivl_family\" " + c.reg(a) + " (const int " + num(g_ivar_fam.at(cref).id) + ")))");
}

// The hooks a definition runs, of a program that defines them: const_added and inherited after a CLASS that made its class (the constant
// has its slot by then, and the class its layout, as the hook may make an instance), and the unwinding of method_added, singleton_method_added and
// prepended, which the runtime calls itself (mrbrt.c's "the hooks of a definition").
inline void definition_hook_calls(Ctx &c, Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t idx) {
  const mrb::Insn &in = insns[idx];
  bool check = false;
  if (in.op == mrb::OP_CLASS && (sh.defined.count("inherited") != 0 || sh.defined.count("const_added") != 0)) {
    std::size_t next = idx + 1;
    if (next < insns.size() && ext_prefix(insns[next])) ++next;
    if (next < insns.size() && insns[next].op == mrb::OP_EXEC && insns[next].args[0] == in.args[0])
      emit_ivar_layout(c, sh, child_at(irep, insns[next].args[1], insns[next].pc), in.args[0]);
  }
  // const_added after the constant has its slot (and before inherited)
  if (sh.defined.count("const_added") != 0) {
    const bool call = in.op == mrb::OP_SEND || in.op == mrb::OP_SSEND;
    const std::string sent = call ? sym_at(irep, in.args[1], in.pc) : std::string();
    if (in.op == mrb::OP_CLASS || in.op == mrb::OP_MODULE || in.op == mrb::OP_SETCONST || in.op == mrb::OP_SETMCNST) {
      c.line("(eval (call void &\"mrbbc_const_added\"))");
      emit_unwind_check(c);
    } else if (sent == "const_set" || sent == "autoload" || sent == "__autoload_note") {
      emit_unwind_check(c);
    }
  }
  if (in.op == mrb::OP_CLASS && sh.defined.count("inherited") != 0) {
    c.line("(eval (call void &\"mrbbc_inherited\" " + c.reg(in.args[0]) + "))");
    check = true;
  } else if (in.op == mrb::OP_TDEF || in.op == mrb::OP_SDEF || in.op == mrb::OP_DEF || in.op == mrb::OP_ALIAS) {
    check = sh.def_hooks();
  } else if (in.op == mrb::OP_SEND || in.op == mrb::OP_SENDB || in.op == mrb::OP_SSEND || in.op == mrb::OP_SSENDB) {
    static const std::set<std::string> defines = {"attr", "attr_reader", "attr_writer", "attr_accessor", "alias_method", "define_method",
                                                  "define_singleton_method"};
    const std::string name = sym_at(irep, in.args[1], in.pc);
    check = (sh.def_hooks() && defines.count(name) != 0) || (sh.defined.count("inherited") != 0 && name == "new") ||
            (name == "prepend" && (sh.defined.count("prepended") != 0 || sh.defined.count("prepend_features") != 0));
  }
  if (check) emit_unwind_check(c);
}

// CORE_SUPER: the calls of the core class's builtin that a SUPER of name in the method home reaches (mrbbc_super_core), lowered
// as sends of the name on self with the program's methods left out: one with no block and one with the block, each only where
// the send of the name is lowered. Gives the label past the SUPER's other calls, "" when it emitted nothing.
std::string lower_super_core(Ctx &c, Shared &sh, const mrb::Insn &in, const mrb::Irep &home, const std::string &name, unsigned a,
                             unsigned n, unsigned k, const CallArgs &ca) {
  if (g_module_mode || c.regmap != nullptr || name == "initialize" || !core_super_scope(sh, home)) return "";
  // where R[a] is the method's block (super_ext_regs), which a block given to the super yields to, the sends have registers of
  // their own for R[a] and the ones after it
  std::vector<unsigned> regs(c.nregs);
  std::iota(regs.begin(), regs.end(), 0u);
  const bool moved = c.super_ext != 0 && a == c.super_block;
  if (moved)
    for (unsigned i = a; i - a < c.nregs - c.super_ext; ++i) regs.at(i) = c.super_ext + (i - a);
  const std::string id = c.uniq(), old = "$\"supercore" + id + "\"";
  const std::string plain = done_label(c), end = done_label(c), unwound = done_label(c), out = done_label(c);
  const std::string finish = "(eval (call void &\"mrbbc_super_core_end\" " + old + "))";
  // what emit writes to the body, taken out of it ("" when a call is refused)
  const auto text_of = [&](const auto &emit) {
    const std::streamoff mark = static_cast<std::streamoff>(c.body.tellp());
    bool ok = true;
    try {
      emit();
    } catch (const Refused &) {
      ok = false;
    }
    return c.body.cut(static_cast<std::size_t>(mark), ok);
  };
  const auto send = [&](unsigned count, bool with_block, const std::string &sfx) {
    mrb::Insn call = in;
    call.op = with_block ? mrb::OP_SENDB : mrb::OP_SEND;
    const auto target = c.target;
    const std::string unwind_to = c.unwind_to;
    const bool core = c.core_first, unguarded = c.no_recv_guard;
    const int fact = c.send_fact;
    // a break of the block, and any other exit, ends the call's state first
    c.target = [&, target](std::size_t pc) { return pc == in.pc + in.len ? end : target ? target(pc) : lbl(pc); };
    c.unwind_to = unwound;
    c.core_first = c.no_recv_guard = true;
    c.send_fact = kTyNone;
    if (moved) c.regmap = &regs;
    const std::string text = text_of([&] {
      if (name == "[]=" && count == 2 && k == 0 && !with_block) {  // (the bytecode has it as SETIDX, no send)
        c.line("(eval (call void &\"mrbbc_setidx\" " + c.reg(a) + " " + c.reg(a + 1) + " " + c.reg(a + 2) + "))");
        emit_unwind_check(c);
        c.line("(copy " + vsize() + " " + c.reg(a) + " " + c.reg(a + 2) + ")");
      } else {
        lower_send(c, sh, call, name, a, count, k, with_block, SendMode::kDirect, "s" + id + sfx);
      }
      c.line("(goto " + end + ")");
    });
    c.regmap = nullptr;
    c.target = target;
    c.unwind_to = unwind_to;
    c.core_first = core;
    c.no_recv_guard = unguarded;
    c.send_fact = fact;
    return text;
  };
  const auto moves = [&](unsigned count) {
    return text_of([&] {
      for (unsigned i = 1; i <= count; ++i) c.line("(copy " + vsize() + " " + c.reg(regs.at(a + i)) + " " + c.reg(a + i) + ")");
    });
  };
  // the arguments as they are; a splat (n = 15, a zsuper's too) by its count, then as a splat
  const auto arm = [&](bool with_block) {
    const std::string sfx = with_block ? "b" : "";
    if (n != 15) {
      const std::string call = send(n, with_block, sfx);
      return moved && !call.empty() ? moves(n + 2 * k + (with_block ? 1 : 0)) + call : call;
    }
    std::string text;
    for (unsigned count = 0; count <= 3 && k == 0; ++count) {
      const std::string call = send(count, with_block, sfx + num(count));
      if (call.empty()) continue;
      text += text_of([&] {
        const std::string is = c.fresh();
        c.line("(let " + is + " bool (eq long " + ca.argc + " (const long " + num(count) + ")))");
        c.line("(if " + is + " (then");
        if (with_block && (moved || count != 1))
          c.line("(copy " + vsize() + " " + c.reg(regs.at(a + 1 + count)) + " " + c.reg(a + 2) + ")");
        for (unsigned i = 1; i <= count; ++i) {
          const std::string p = c.fresh();
          c.line("(let " + p + " (ptr unsigned_char) (offset " + ca.argv + " " + num(kV() * i) + "))");
          c.line("(copy " + vsize() + " " + c.reg(regs.at(a + i)) + " " + p + ")");
        }
        c.body << call;
        c.line("))");
      });
    }
    std::string rest = send(15, with_block, sfx + "n");
    if (moved && !rest.empty()) rest = moves(with_block ? 2 : 1) + rest;
    if (text.empty() || !rest.empty()) return text + rest;
    return text + text_of([&] {
      c.line(finish);
      c.line("(goto " + plain + ")");
    });
  };
  // (the core class's builtin is what the call is: a method that the program defines of the name at run time is found before it,
  // so the name may still be defined, Shared::shadow)
  const bool shadowed = sh.shadow.count(name) != 0;
  const std::string none = arm(false), some = arm(true);
  if (!shadowed) sh.shadow.erase(name);
  if (none.empty() && some.empty()) return "";
  c.add_slot("supercore" + id, 16);
  const std::string mode = c.fresh();
  c.line("(let " + mode + " int (call int &\"mrbbc_super_core\" " + c.reg(0) + " " + c.reg(block_reg(a, n, k)) + " (const int " +
         num((none.empty() ? 0 : 1) + (some.empty() ? 0 : 2)) + ") " + old + "))");
  for (int which = 1; which <= 2; ++which) {
    const std::string &text = which == 1 ? none : some;
    if (text.empty()) continue;
    const std::string is = c.fresh();
    c.line("(let " + is + " bool (eq int " + mode + " (const int " + num(which) + ")))");
    c.line("(if " + is + " (then");
    c.line("(copy " + vsize() + " " + c.reg(regs[a]) + " " + c.reg(0) + ")");
    c.body << text;
    c.line("))");
  }
  c.line("(goto " + plain + ")");
  if ((none + some).find("(goto " + unwound + ")") != std::string::npos) {
    c.line("(label " + unwound + ")");
    c.line(finish);
    c.line("(goto " + (c.unwind_to.empty() ? std::string("\"unwind_exit\"") : c.unwind_to) + ")");
  }
  c.line("(label " + end + ")");
  c.line(finish);
  if (moved) c.line("(copy " + vsize() + " " + c.reg(a) + " " + c.reg(regs[a]) + ")");
  c.line("(goto " + out + ")");
  c.line("(label " + plain + ")");
  return out;
}

// The registers lower_super_core needs past the frame's where the R[a] of a super is the block's slot (a method with no
// parameters or locals), 0 for none: the receiver, the arguments (three of a splat's), the block and one more.
unsigned super_ext_regs(const std::vector<mrb::Insn> &insns, unsigned bslot) {
  unsigned regs = 0;
  for (const mrb::Insn &in : insns) {
    if (in.op != mrb::OP_SUPER || in.args[0] != bslot) continue;
    const unsigned n = in.args[1] & 15u, k = (in.args[1] >> 4) & 15u;
    regs = std::max(regs, (n == 15 ? 3 : n) + (k == 15 ? 1 : 2 * k) + 3);
  }
  return regs;
}

// One instruction of lower_irep's loop: the locals it reads are the plans (lower_irep's tie, bound by the names below in
// that order) and the instruction at idx. A callee's instructions lowered into a caller's frame set Ctx::regmap.
template <class... P>
void lower_insn(std::tuple<P &...> plans, std::size_t idx) {
  auto &ary_fuse = std::get<0>(plans);
  auto &base_exit_ok = std::get<1>(plans);
  auto &blk_flow = std::get<2>(plans);
  auto &clause_end = std::get<3>(plans);
  auto &clause_starts_at = std::get<4>(plans);
  auto &clo_reuse = std::get<5>(plans);
  auto &def_run = std::get<6>(plans);
  auto &def_run_end = std::get<7>(plans);
  auto &dm_body = std::get<8>(plans);
  auto &elided_pc = std::get<9>(plans);
  auto &emit_direct_self_def = std::get<10>(plans);
  auto &emit_pending_exit = std::get<11>(plans);
  auto &emit_pops = std::get<12>(plans);
  auto &emit_protect = std::get<13>(plans);
  auto &emit_protect_nested = std::get<14>(plans);
  auto &emit_return = std::get<15>(plans);
  auto &ends = std::get<16>(plans);
  auto &ens = std::get<17>(plans);
  auto &ensure = std::get<18>(plans);
  auto &ensure_at = std::get<19>(plans);
  auto &ensure_end = std::get<20>(plans);
  auto &ensure_errinfo_unknown = std::get<21>(plans);
  auto &ensure_pops = std::get<22>(plans);
  auto &ensure_raise = std::get<23>(plans);
  auto &esc = std::get<24>(plans);
  auto &far_getidx = std::get<25>(plans);
  auto &farg_at = std::get<26>(plans);
  auto &farg_src = std::get<27>(plans);
  auto &fidx_site = std::get<28>(plans);
  auto &float_operator = std::get<29>(plans);
  auto &float_unbox = std::get<30>(plans);
  auto &flt_local = std::get<31>(plans);
  auto &flt_region_edge = std::get<32>(plans);
  auto &flt_rfret = std::get<33>(plans);
  auto &flt_rret = std::get<34>(plans);
  auto &flt_switch = std::get<35>(plans);
  auto &fname = std::get<36>(plans);
  auto &fnew_site = std::get<37>(plans);
  auto &fparams = std::get<38>(plans);
  auto &fpin = std::get<39>(plans);
  auto &frame_regs = std::get<40>(plans);
  auto &fret_fold = std::get<41>(plans);
  auto &fret_fold_emit = std::get<42>(plans);
  auto &fret_site = std::get<43>(plans);
  auto &fset_move = std::get<44>(plans);
  auto &fused_ctx = std::get<45>(plans);
  auto &fused_pc = std::get<46>(plans);
  auto &fused_var = std::get<47>(plans);
  auto &getiv_site = std::get<48>(plans);
  auto &hc = std::get<49>(plans);
  auto &host = std::get<50>(plans);
  auto &insns = std::get<51>(plans);
  auto &irep = std::get<52>(plans);
  auto &iter_blocks = std::get<53>(plans);
  auto &iter_sites = std::get<54>(plans);
  auto &kind = std::get<55>(plans);
  auto &known = std::get<56>(plans);
  auto &landing = std::get<57>(plans);
  auto &lit_code = std::get<58>(plans);
  auto &lit_run_end = std::get<59>(plans);
  auto &live_nil = std::get<60>(plans);
  auto &loads = std::get<61>(plans);
  auto &make_run_stops = std::get<62>(plans);
  auto &materialize = std::get<63>(plans);
  auto &mixed = std::get<64>(plans);
  auto &mname = std::get<65>(plans);
  auto &move_unbox = std::get<66>(plans);
  auto &mret_arefs = std::get<67>(plans);
  auto &mret_site = std::get<68>(plans);
  auto &nest = std::get<69>(plans);
  auto &ntok = std::get<70>(plans);
  auto &oc = std::get<71>(plans);
  auto &opt = std::get<72>(plans);
  auto &pend_leave = std::get<73>(plans);
  auto &pend_leave_check = std::get<74>(plans);
  auto &pend_targets = std::get<75>(plans);
  auto &pops = std::get<76>(plans);
  auto &pr = std::get<77>(plans);
  auto &pvf_expose_reads = std::get<78>(plans);
  auto &pvf_held_until = std::get<79>(plans);
  auto &pvf_own = std::get<80>(plans);
  auto &pvf_return = std::get<81>(plans);
  auto &pvf_upvar = std::get<82>(plans);
  auto &reg2 = std::get<83>(plans);
  auto &region_at = std::get<85>(plans);
  auto &regions = std::get<86>(plans);
  auto &rescue = std::get<87>(plans);
  auto &rt = std::get<88>(plans);
  auto &run_stops = std::get<89>(plans);
  auto &self_copy = std::get<90>(plans);
  auto &sh = std::get<91>(plans);
  auto &single = std::get<92>(plans);
  auto &starts = std::get<93>(plans);
  auto &strlit_eq_idx = std::get<94>(plans);
  auto &strlit_frozen = std::get<95>(plans);
  auto &strlit_item = std::get<96>(plans);
  auto &strlit_len = std::get<97>(plans);
  auto &two = std::get<98>(plans);
  auto &two_pcs = std::get<99>(plans);
  auto &ty_of = std::get<100>(plans);
  auto &tyf = std::get<101>(plans);
  auto &unboxed = std::get<102>(plans);
  auto &unknown_rt = std::get<103>(plans);
  auto &ver = std::get<104>(plans);
  auto &vr_failed = std::get<105>(plans);
  auto &vrest = std::get<106>(plans);
  auto &vsites = std::get<107>(plans);
  auto &xclause_at = std::get<108>(plans);
  auto &lit_words = std::get<109>(plans);
  auto &const_rom = std::get<110>(plans);
  auto &case_site = std::get<111>(plans);
  auto &ary_inc = std::get<112>(plans);
  auto &inc_strs = std::get<113>(plans);
  auto &ary_operand = std::get<114>(plans);
  auto &ary_opnds = std::get<115>(plans);
  auto &opnd_done = std::get<116>(plans);
  auto &chr_site = std::get<117>(plans);
  auto &chr = std::get<118>(plans);
  auto &range_site = std::get<119>(plans);
  auto &range_got = std::get<120>(plans);
  auto &piece = std::get<121>(plans);
  auto &piece_next = std::get<122>(plans);
  auto &piece_clear = std::get<123>(plans);
  auto &own_add = std::get<124>(plans);
  auto &chrl = std::get<125>(plans);
  auto &chr_answers = std::get<126>(plans);
  auto &chr_make = std::get<127>(plans);
  auto &join_own = std::get<128>(plans);
  auto &str_arg = std::get<129>(plans);
  auto &far_append = std::get<130>(plans);
  auto &piece_op = std::get<131>(plans);
  auto &own_match = std::get<132>(plans);
  auto &match_slot = std::get<133>(plans);
  auto &cmpd = std::get<134>(plans);
  auto &icnd = std::get<135>(plans);
  auto &dead_syms = std::get<136>(plans);
  auto &word_store = std::get<137>(plans);
  auto &word_load = std::get<138>(plans);
  auto &word_loads = std::get<139>(plans);
  auto &vec = std::get<140>(plans);
    const mrb::Insn &in = insns[idx];
    // VER_KERNEL: the unboxed body of a loop stands for all the instructions of its copy, at the copy's header
    for (const VerLoop &l : ver.loops) {
      if (!l.kernel || idx < l.copy || idx >= l.copy + l.len) continue;
      if (idx == l.copy) {
        oc.pc = in.pc;
        oc.line("");
        oc.body << "  (label " << lbl(in.pc) << ")\n";
        if (ver_kernel_valid(sh, irep, insns, l, ver, tyf)) emit_ver_kernel(oc, sh, irep, insns, l, ver, tyf, flt_local);
      }
      return;
    }
    // CASE_LIT: the kind of the literal of a `when` at i (its load, a MOVE of the subject and the send of ===, one straight run
    // of the same function or region), or kCaseNone
    auto case_lit = [&](std::size_t i) -> int {
      if (!word_layout() || g_no_ic || i + 2 >= insns.size()) return kCaseNone;
      const mrb::Insn &ld = insns[i], &mv = insns[i + 1], &sd = insns[i + 2];
      if (mv.op != mrb::OP_MOVE || sd.op != mrb::OP_SEND || sd.args.at(2) != 1) return kCaseNone;
      const int k = case_lit_kind(irep, ld);
      if (k == kCaseNone) return k;
      const std::uint32_t a = sd.args.at(0);
      if (ld.args.at(0) != a || mv.args.at(0) != a + 1 || mv.args.at(1) >= a || a < irep.nlocals) return kCaseNone;
      if (sym_at(irep, sd.args.at(1), sd.pc) != "===" || !(case_eq_is_core(sh) || case_eq_guarded(sh))) return kCaseNone;
      // a register that is held as an unboxed Float is not read here
      for (const std::uint32_t r : {mv.args.at(1), a, a + 1}) {
        if (unboxed.count(r) != 0 || flt_local.count(r) != 0) return kCaseNone;
      }
      for (std::size_t j = i + 1; j <= i + 2; ++j) {
        const std::size_t pc = insns[j].pc;
        if (landing.count(pc) != 0 || region_at(pc) != region_at(ld.pc) || pc == pend_leave) return kCaseNone;
        for (const Region *r : regions) {
          if (r->begin == pc) return kCaseNone;
        }
      }
      return k;
    };
    const auto &blk_holds = block_registers(blk_flow, in.pc).must;
    sh.unknown_const_recv = unknown_const_recv(sh, irep, insns, idx) ? in.pc : SIZE_MAX;
    sh.host_const_maybe.clear();
    sh.host_const_recv = (in.op == mrb::OP_SEND || in.op == mrb::OP_SEND0 || in.op == mrb::OP_SENDB)
                             ? host_const_name(sh, irep, insns, idx, in.args.at(0), &sh.host_const_maybe) : std::string();
    // (with a host the check is in the host, right after the clause's RAISEIF: the exit may be past the host's end)
    const bool pend_check_here = host == nullptr && pend_leave != 0 && in.pc == pend_leave &&
                                 (!pend_targets.empty() || (ensure_end != 0 && pend_leave != ensure_end));
    for (Region *r : regions) {
      if (in.pc == r->begin) {
        // a jump from outside to the region's first instruction lands here, before the protect call (jump_to)
        Ctx &pc = r->parent != nullptr ? *r->parent->ctx : oc;
        pc.body << "  (label \"p" << r->begin << "\")\n";
        // mixed mode: the ensure clause's exit (pend_leave) at the start of a region of the function's code takes its held
        // jumps before the region is entered (the check is in the function, not in the region)
        if (&pc == &oc && in.pc == pend_leave && pend_leave != 0 && r == region_at(in.pc) && pend_check_here) pend_leave_check(oc);
        flt_region_edge(pc, r->begin);  // (flt_catch_mode: the region reads the slots)
        if (!flt_rfret.empty()) flt_region_ask(pc, oc.fret);  // (flt_ret_region)
        if (!r->rec.empty()) emit_protect_nested(*r);
        else emit_protect(*r, pc);
      }
    }
    Region *here = region_at(in.pc);
    Ctx &c = here != nullptr ? *here->ctx : oc;
    // (ITER_RANGE_TEMP: the site after a RANGE that began its loop took the answer)
    if (c.range_temp_argc.count(in.pc) != 0) throw std::runtime_error("internal: a Range that was not made has no loop");
    // (PACKED_ELEM: the read must take the record at once, in the same function: R[a] holds the array until it does)
    if (c.elem_pc != SIZE_MAX ? in.pc != c.elem_pc : oc.elem_pc != SIZE_MAX)
      throw Refused("refused: internal: a packed record's read was not lowered as one");
    c.pc = in.pc;
    if (here == nullptr && oc.dead_idx != SIZE_MAX && static_cast<std::streamoff>(oc.body.tellp()) == oc.dead_pos) oc.dead_silent.insert(oc.dead_idx);
    c.line("");
    flt_switch(c);
    // Live roots: the fall-through from the instruction before clears the registers that die here (live_clears). Not
    // where an earlier instruction's code already did this one's (a run, an elided or fused instruction).
    if (auto lv = live_nil.fall.find(in.pc); lv != live_nil.fall.end() && here == nullptr && idx >= lit_run_end &&
                                             idx >= def_run_end && elided_pc != in.pc && fused_pc != in.pc) {
      c.body << nil_stores(c, lv->second) << "\n";
    }
    // VEC_LOOPS: iterations of a loop over Arrays of Integers run ahead, before its header (the fall-through into it). Not
    // where the instruction before left its work to this one's code: the registers are read here
    if (const auto vl = vec.find(idx); vl != vec.end() && here == nullptr && idx >= lit_run_end && idx >= def_run_end && unboxed.empty() &&
        elided_pc != in.pc && fused_pc != in.pc) {
      std::map<std::uint32_t, std::string> flags;  // (unboxed Float locals)
      for (std::uint32_t r : vl->second.reads) {
        if (const auto f = flt_local.find(r); f != flt_local.end()) flags[r] = f->second.flag;
      }
      emit_vec_loop(c, sh, vl->second, flags);
    }
    for (const VerLoop &l : ver.loops) {
      const VerLoop *vl = l.head == idx ? &l : nullptr;  // (a loop's or a region's guards, in their order)
      if (vl == nullptr || here != nullptr || idx < lit_run_end || idx < def_run_end || (vl->region && !unboxed.empty())) continue;
      if (vl->kernel && (!unboxed.empty() || !ver_kernel_valid(sh, irep, insns, *vl, ver, tyf))) continue;
      std::map<std::uint32_t, std::string> flags;  // (unboxed Float locals)
      for (const auto &g : vl->guard) {
        if (const auto f = flt_local.find(g.first); f != flt_local.end()) flags[g.first] = f->second.flag;
      }
      emit_ver_guard(c, *vl, insns[vl->copy].pc, flags);
    }
    c.body << "  (label " << lbl(in.pc) << ")\n";
    // FRAME_DEAD: the registers that died on every way here (LiveClears::dead), under the conditions of the nil stores.
    // Not the registers of the instructions right before this one that wrote no code: this one's code does theirs (a fused
    // pair: an ARRAY whose elements the ADD behind it appends), and reads them.
    if (auto dv = live_nil.dead.find(in.pc); dv != live_nil.dead.end() && here == nullptr && idx >= lit_run_end &&
                                             idx >= def_run_end && elided_pc != in.pc && fused_pc != in.pc) {
      std::set<unsigned> held;
      bool all = false;
      for (std::size_t j = idx; j-- > 0 && oc.dead_silent.count(j) != 0;) {
        const RegUse u = reg_use(insns[j]);
        all = all || u.all;
        held.insert(u.use.begin(), u.use.end());
        held.insert(u.def.begin(), u.def.end());
      }
      for (unsigned r : dv->second) {
        if (!all && held.count(r) == 0) c.line("(dead " + c.reg(r) + " 8 " + num(word_of_tag(kTagNil)) + ")");
      }
    }
    if (here == nullptr) oc.dead_idx = idx, oc.dead_pos = static_cast<std::streamoff>(oc.body.tellp());
    // MRBBC_LOWER_LENIENT: a refused instruction is replaced by a run-time NotImplementedError naming the refusal (the IR of the
    // refused instruction is cut back to this mark), so the code that never runs does not stop the build
    const std::streamoff lenient_mark = g_report == nullptr && lenient_mode() ? static_cast<std::streamoff>(c.body.tellp()) : -1;
    try {
    if (lenient_mark >= 0) {
      if (const auto lw = sh.lenient_why.find({&irep, in.pc}); lw != sh.lenient_why.end()) throw Refused(lw->second);
    }
    if (oc.esc != nullptr && esc.pre.count(idx) != 0) c.body << esc.pre.at(idx);
    if (const auto m = own_match.find(in.pc); m != own_match.end() && idx >= lit_run_end && idx >= def_run_end && elided_pc != in.pc && fused_pc != in.pc) {
      c.line("(eval (call void &\"" + std::string(m->second == 1 ? "mrbbc_match_hold" : "mrbbc_match_unhold") + "\" " + c.reg(match_slot) + "))");
    }
    stk_pre(c, idx);
    // an operator the program defines at the top level is an Object method: the runtime's operator (mrbbc_binop) calls it
    // for the operands whose class has no operator of its own (nil, a Symbol, an object of a class of the program)
    // an EXT prefix only widens the operands of the next instruction, which the decoder has read in full
    if (ext_prefix(in)) return;
    if (!g_coverage_map.empty()) {
      std::uint16_t cov_file = 0;
      const int cov_line = mrb::dbg_line(irep, in.pc, &cov_file);
      const int cov_id = cov_site_id(sh, cov_file, cov_line);
      if (cov_id >= 0 && cov_id != c.last_cov_id) {
        c.last_cov_id = cov_id;
        c.line("(eval (call void &\"mrbbc_cov_hit\" (const int " + std::to_string(cov_id) + ")))");
      }
    }
    if (g_source_positions) {
      // the line of a call, in the function's line register (see root_frame), before the callee can ask where it is
      const int op = in.op;
      // (also the operators and indexing, which raise for a receiver without the method, and the constant reads)
      if (op == mrb::OP_SEND || op == mrb::OP_SENDB || op == mrb::OP_SSEND || op == mrb::OP_SSENDB || op == mrb::OP_SEND0 ||
          op == mrb::OP_SSEND0 || op == mrb::OP_SUPER || op == mrb::OP_CALL || op == mrb::OP_BLKCALL || op == mrb::OP_GETIDX ||
          op == mrb::OP_GETIDX0 || op == mrb::OP_SETIDX || op == mrb::OP_ADD || op == mrb::OP_SUB || op == mrb::OP_MUL ||
          op == mrb::OP_DIV || op == mrb::OP_EQ || op == mrb::OP_LT || op == mrb::OP_LE || op == mrb::OP_GT || op == mrb::OP_GE ||
          op == mrb::OP_ADDI || op == mrb::OP_SUBI || op == mrb::OP_GETCONST || op == mrb::OP_GETMCNST || op == mrb::OP_SETCONST ||
          op == mrb::OP_GETCV || op == mrb::OP_SETCV || op == mrb::OP_CLASS || op == mrb::OP_MODULE || op == mrb::OP_SCLASS ||
          op == mrb::OP_EXEC || op == mrb::OP_ARYCAT || op == mrb::OP_STRCAT || op == mrb::OP_AREF || op == mrb::OP_ASET) {
        // the file's index in the module's table (root_frame) above the line's 20 bits
        std::uint16_t file = 0;
        const int line = mrb::dbg_line(irep, in.pc, &file);
        if (line > 0 && line < (1 << 20)) store_int_const(c, c.reg(c.nregs - 1), (static_cast<long long>(c.bt_label) << 40) | (static_cast<long long>(file) << 20) | line);
      }
    }
    const auto &x = in.args;
    // ARY_OPERAND: the operand of this instruction is a literal array that its ARRAY did not make. The array, for the
    // receivers the try did not answer for (opnd_make), after the try (opnd_try: its result, -1 for no answer).
    AryOperand opnd;
    if (const auto o = ary_opnds.find(in.pc); o != ary_opnds.end()) {
      opnd = o->second;
      ary_opnds.erase(o);
    }
    // got: what a runtime form of an operator without its temporary gave; other than `none` it answered, and the code goes to
    // `done` (after the clears, if any)
    auto temp_answered = [&](const std::string &got, const std::string &some, int none, const std::string &done,
                             const std::string &clears = std::string()) {
      c.line("(let " + some + " bool (ne int " + got + " (const int " + num(none) + ")))");
      c.line("(if " + some + " (then " + clears + "(goto " + done + ")))");
    };
    // the same for an operator still to come (PIECE): the label is past the instruction after this one
    auto temp_ahead = [&](const std::string &fn_args) {
      const std::string got = c.fresh(), some = c.fresh();
      const std::size_t at = piece_op(idx);
      std::string &done = at == idx + 1 && far_append(idx) == SIZE_MAX ? piece.done : piece.far[at];
      if (&done == &piece.done) piece.at = at;
      if (done.empty()) done = done_label(c);
      c.line("(let " + got + " int (call int &\"" + fn_args + "))");
      temp_answered(got, some, 0, done, piece_clear(at));
    };
    auto opnd_make = [&]() {
      if (opnd.strs.empty()) return lower_array(c, x[0] + 1, x[0] + 1, opnd.n);
      c.line("(eval (call void &\"mrbbc_strs_ary\" " + c.reg(x[0] + 1) + " @\"" + opnd.strs + "\" (const long " + num(opnd.n) +
             ") (const int " + num(opnd.frozen ? 1 : 0) + ")))");
    };
    auto opnd_try = [&]() {
      const bool eq = opnd.op == AryOperand::kEq || opnd.op == AryOperand::kNe;
      const char *fn = !opnd.strs.empty() ? "mrbbc_strs_eq" : eq ? "mrbbc_vals_eq"
                       : opnd.op == AryOperand::kAref ? "mrbbc_vals_key_aref" : opnd.op == AryOperand::kAdd && own_add.count(idx) == 0 ? "mrbbc_vals_add"
                       : opnd.op == AryOperand::kConcat || opnd.op == AryOperand::kAdd ? "mrbbc_vals_concat" : "mrbbc_vals_key_p";
      const std::string r = c.fresh();
      std::string call = "(let " + r + " int (call int &\"" + fn + "\" " + c.reg(x[0]) + " " +
                         (opnd.strs.empty() ? c.reg(x[0] + 1) : "@\"" + opnd.strs + "\"") + " (const long " + num(opnd.n) + ")";
      if (eq) call += " (const int " + num(opnd.op == AryOperand::kNe ? 1 : 0) + ")";
      else if (opnd.op == AryOperand::kKeyP || opnd.op == AryOperand::kInclude) call += " (const int " + num(opnd.op == AryOperand::kInclude ? 1 : 0) + ")";
      c.line(call + "))");
      return r;
    };
    // (an EQ tries it below, with the jump it is fused with)
    if (opnd.op != AryOperand::kNone && opnd.op != AryOperand::kEq) {
      const std::string r = opnd_try(), some = c.fresh();
      opnd_done = done_label(c);
      temp_answered(r, some, -1, opnd_done);
      opnd_make();
    }
    // RANGE_INDEX: the GETIDX whose value the RANGE before it gave
    if (!range_got.empty() && in.op == mrb::OP_GETIDX) {
      opnd_done = done_label(c);
      c.line("(if " + range_got + " (then (goto " + opnd_done + ")))");
      range_got.clear();
    }
    // Whether nothing of another plan is between this instruction and insns[to]: a region's edge, a copied loop, an escape
    auto apart = [&](std::size_t to) {
      bool ok = oc.esc == nullptr || esc.post.count(idx) == 0;
      for (std::size_t k = idx + 1; ok && k <= to; ++k) {
        ok = region_at(insns[k].pc) == here && insns[k].pc != pend_leave && (oc.esc == nullptr || (esc.pre.count(k) == 0 && esc.post.count(k) == 0)) &&
             (c.stk == nullptr || c.stk->pre.count(k) == 0);
        for (const VerLoop &l : ver.loops) ok = ok && l.head != k;
      }
      return ok;
    };
    // INLINE_COND: this instruction's result is tested by the conditional jump after it. What knows the answer here (a callee
    // CALL_INLINE lowers, a character's byte) goes where the jump does.
    c.icond = nullptr;
    if (bool taken_live = false, fall_live = false;
        cmpd.at.jump == 0 && icnd.jump <= idx && idx >= lit_run_end && idx >= def_run_end && elided_pc != in.pc && !vrest.on && unboxed.empty() &&
        flt_local.empty() && (chr.op == ChrSite::kNone || chr.at == idx) && opnd.op == AryOperand::kNone && range_got.empty() &&
        c.pvf_held.empty() && !stk_has_site(c) && !esc_has_site(c) && icond_site(irep, insns, idx, taken_live, fall_live) && apart(idx + 1)) {
      const bool jump_if = insns[idx + 1].op == mrb::OP_JMPIF;
      icnd.jump = idx + 1;
      icnd.taken = done_label(c);
      icnd.past = done_label(c);
      icnd.to = {jump_if ? icnd.taken : icnd.past, jump_if ? icnd.past : icnd.taken, jump_if ? taken_live : fall_live,
                 jump_if ? fall_live : taken_live, false, in.pc, in.op == mrb::OP_EQ ? "==" : sym_at(irep, in.args.at(1), in.pc)};
      c.icond = &icnd.to;
    }
    // CHR_EQ: the operator that reads a character left as a byte. When it answers, the rest of its code is passed over; an
    // include? of a receiver that needs the String gets it from the GETIDX, whose registers are as they were.
    const bool chr_here = chr.op != ChrSite::kNone && chr.at == idx;
    auto chr_byte = [&]() {
      const std::string has = c.fresh();
      c.line("(let " + has + " bool (ne int " + chr.var + " (const int -1)))");
      return has;
    };
    // (in the code that the test of chr_byte guards: a local's has the encoding above the byte)
    auto chr_open = [&]() {
      c.line("(if " + chr_byte() + " (then");
      if (chr.local == 0) return;
      const std::string b = c.fresh();
      c.line("(let " + b + " int (and int " + chr.var + " (const int 255)))");
      chr.var = b;
    };
    if (chr_here && chr.op != ChrSite::kEq) {
      opnd_done = done_label(c);
      chr_open();
      if (chr.op == ChrSite::kNe) {
        emit_chr_eq(c, chr, x[0], true, std::string(), opnd_done);
      } else if (std::string set; const_string_reg(sh, irep, insns, landing, idx, x[0], set)) {  // CHR_SET
        emit_answer(c, emit_chr_in(c, chr.var, set), x[0], std::string(), opnd_done);
      } else {
        const std::string q = c.fresh(), some = c.fresh();
        c.line("(let " + q + " int (call int &\"mrbbc_chr_include\" " + c.reg(x[0]) + " " + chr.var + "))");
        temp_answered(q, some, -1, opnd_done);
        if (chr.local != 0) {
          chr_make(c, chr.local, chrl.var.at(chr.local));
          c.line("(copy " + vsize() + " " + c.reg(chr.reg) + " " + c.reg(chr.local) + ")");
        } else if (chr.zero) c.line("(eval (call void &\"mrbbc_getidx0\" " + c.reg(chr.reg) + " " + c.reg(chr.src) + "))");
        else c.line("(eval (call void &\"mrbbc_getidx_at\" " + c.reg(chr.reg) + "))");
      }
      c.line("))");
      chr = ChrSite{};
    }
    // (the literal of its !=, which a byte does not need)
    const bool chr_lit = chr.op == ChrSite::kNe && chr.at == idx + 1;
    if (chr_lit) {
      const std::string none = c.fresh();
      c.line("(let " + none + " bool (eq int " + chr.var + " (const int -1)))");
      c.line("(if " + none + " (then");
    }
    // CHR_LOCAL: the String of a local that this instruction may read, or a rule that lowers it with the next two
    if (!chrl.var.empty() && idx >= def_run_end) {
      std::set<unsigned> need, set;  // (set: written on the way, so a later read is of the new value)
      for (std::size_t j = idx; j < insns.size() && j <= idx + 2; ++j) {
        const mrb::Insn &m = insns[j];
        if (j > idx && (landing.count(m.pc) != 0 || region_at(m.pc) != here)) break;
        if (m.op == mrb::OP_JMPIF || m.op == mrb::OP_JMPNOT || m.op == mrb::OP_JMPNIL || m.op == mrb::OP_JMP) break;
        if (chrl.group.count(j) != 0) continue;
        const RegUse u = reg_use(m);
        for (const auto &l : chrl.var) {
          if ((u.all || m.op == mrb::OP_APOST || reg_in(u.use, l.first)) && set.count(l.first) == 0) need.insert(l.first);
        }
        set.insert(u.def.begin(), u.def.end());
        if (u.all) break;
      }
      for (unsigned l : need) chr_make(c, l, chrl.var.at(l));
      if (idx == 0 || chrl.take.count(idx - 1) == 0) {
        for (unsigned r : reg_use(in).def) {
          if (const auto l = chrl.var.find(r); l != chrl.var.end()) c.line("(set " + l->second + " (const int -1))");
        }
      }
    }
    // Unboxed Float locals (above): box what this instruction may read
    if (!flt_local.empty()) {
      const bool skipped = idx < def_run_end;
      if (!skipped && (loads(in.op) || in.op == mrb::OP_NOP || in.op == mrb::OP_JMP)) {
        const auto it = loads(in.op) ? flt_local.find(x[0]) : flt_local.end();
        if (it != flt_local.end()) c.line("(set " + it->second.flag + " (const bool 0))");
      } else if (!skipped && in.op == mrb::OP_MOVE) {
        if (!move_unbox(idx) && flt_local.count(x[0]) == 0) materialize(c, x[1]);
      } else if (!skipped && (float_operator(in.op) || in.op == mrb::OP_EQ || in.op == mrb::OP_ADDI ||
                              in.op == mrb::OP_SUBI || in.op == mrb::OP_ADDILV || in.op == mrb::OP_SUBILV)) {
        materialize(c, x[0]);
        if (in.op == mrb::OP_ADDILV || in.op == mrb::OP_SUBILV) materialize(c, x[1]);
        else if (in.op != mrb::OP_ADDI && in.op != mrb::OP_SUBI) materialize(c, x[0] + 1);
      } else if (!skipped && in.op == mrb::OP_RETURN && !oc.fret.empty() && flt_local.count(x[0]) != 0 && &c == &oc &&
                 !reg_in(fparams, x[0])) {
        emit_fret_give(c, oc.fret, c.reg(x[0]), flt_local.at(x[0]));
      } else if (!skipped && (in.op == mrb::OP_JMPIF || in.op == mrb::OP_JMPNOT || in.op == mrb::OP_JMPNIL ||
                              in.op == mrb::OP_RETURN)) {
        materialize(c, x[0]);
      } else if (!skipped && (in.op == mrb::OP_RETNIL || in.op == mrb::OP_RETTRUE || in.op == mrb::OP_RETFALSE ||
                              in.op == mrb::OP_RETSELF)) {
        // the locals die here (no block reads them)
      } else if (!skipped && (fpin || !fparams.empty()) && in.op == mrb::OP_ENTER) {
        for (const auto &e : flt_local) {
          // (R1 keeps the staged accumulator: its slot gets an older value; so do the parameters taken unboxed)
          if ((!fpin || e.first != 1) && !reg_in(fparams, e.first)) materialize(c, e.first);
        }
      } else if (!skipped && flt_window_op(in)) {
        const RegUse u = flt_reg_use(in);
        for (unsigned r : u.use) materialize(c, r);
        for (unsigned r : u.def) {
          const auto it = flt_local.find(r);
          if (it != flt_local.end()) c.line("(set " + it->second.flag + " (const bool 0))");
        }
      } else {
        for (const auto &e : flt_local) {
          if (!spec_farg_unread(fparams, in, e.first)) materialize(c, e.first);  // (Float arguments passed unboxed)
        }
      }
    }
    if (pvf_own != nullptr && idx >= def_run_end) pvf_expose_reads(c, in, *pvf_own);  // (Float upvars)
    const bool getiv_here = idx >= def_run_end && getiv_site(idx);
    const int fret_kind = getiv_here ? 0 : fret_site(idx);
    const bool fret_here = getiv_here || fret_kind != 0;  // (flt_ret, Floats across calls)
    Unboxed getiv_pair;         // (a GETIV that set its own pair: no state of the runtime to take behind it)
    bool getiv_paired = false;
    c.fret_name = fret_kind != 0 ? sym_at(irep, x[1], in.pc) : std::string();
    c.fret_meth = (fret_kind & kFretMeth) != 0;
    c.fret_acc = (fret_kind & kFretAcc) != 0;
    spec_site(c, in, tyf[idx]);  // (methods specialized by argument types)
    typed_direct_prepare(c, sh, in, tyf[idx]);
    exact_core_prepare(c, sh, in, tyf[idx]);
    recv_direct_prepare(c, sh, in, tyf[idx], &insns, idx);
    c.site_facts = &tyf[idx];
    c.send_maybe = kTyNone;
    if ((in.op == mrb::OP_SEND || in.op == mrb::OP_SEND0 || in.op == mrb::OP_SENDB) && !x.empty()) {
      const auto &tym = *oc.maybe_facts;
      if (const auto mb = tym[idx].find(x[0]); mb != tym[idx].end()) c.send_maybe = mb->second;
      const auto &tys = *oc.site_regs;
      c.send_site = 0;
      if (const auto st = tys[idx].find(x[0]); st != tys[idx].end()) c.send_site = st->second;
    }
    // Call facts run second: recv_direct binds the one method with no lookup, and facts only narrow a candidate set.
    if (c.recv_pc == SIZE_MAX && c.new_pc == SIZE_MAX) call_facts_send_prepare(c, sh, in, tyf[idx]);
    std::string fnew_done;
    Unboxed fround_keep;  // (FLT_ROUND: abs's result, when its reader takes it unboxed)
    if (const auto u = unboxed.find(x[0]); u != unboxed.end() && in.pc != pend_leave) {
      if (const int code = fconv_code(sh, irep, in); code >= 0) {  // (FLT_CONV)
        fnew_done = done_label(c);
        c.line("(if " + u->second.flag + " (then");
        // In range (well inside the small Integers; a NaN fails both tests), the truncation is done here: cf2i's own
        // trap cannot fire. The runtime's call has the rest: a Bignum, and the error of a NaN or an infinity.
        if (g_value_bytes == 8 && g_pointer_bytes == 8 && !g_rc_counts && !g_compact) {
          const std::string lo = c.fresh(), hi = c.fresh(), a = c.fresh(), b = c.fresh(), v = c.fresh(), w = c.fresh(),
                            t = c.fresh(), q = c.fresh();
          c.line("(let " + lo + " double (i2f double (const long -4000000000000000000)))");
          c.line("(let " + hi + " double (i2f double (const long 4000000000000000000)))");
          c.line("(let " + a + " bool (lt.f double " + lo + " " + u->second.d + "))");
          c.line("(let " + b + " bool (lt.f double " + u->second.d + " " + hi + "))");
          c.line("(if " + a + " (then (if " + b + " (then");
          c.line("(let " + v + " long (cf2i long " + u->second.d + "))");
          c.line("(let " + w + " long (wshl long " + v + " (const long 1)))");
          c.line("(let " + t + " long (or long " + w + " (const long 1)))");
          c.line("(let " + q + " (ptr long) (offset " + c.reg(x[0]) + " 0))");
          c.line("(store long " + q + " " + t + ")");
          c.line("(goto " + fnew_done + ")))))");
        }
        c.line("(eval (call void &\"mrbbc_flt_send0\" " + c.reg(x[0]) + " " + u->second.d + " (const int " + num(code) +
               "))) (goto " + fnew_done + ")))");
        unboxed.erase(u);
      } else if (const int rk = fround_kind(sh, irep, in); rk != 0) {  // (FLT_ROUND)
        fnew_done = done_label(c);
        if (rk == 1 && float_unbox(idx)) {
          fround_keep = Unboxed{c.fresh(), c.fresh()};
          c.line("(let " + fround_keep.d + " double (i2f double (const " + wty() + " 0)))");
          c.line("(let " + fround_keep.flag + " bool (const bool 0))");
        }
        const Unboxed from = u->second;
        emit_fround(c, rk, x[0], from, fround_keep.d.empty() ? nullptr : &fround_keep, fnew_done);
        unboxed.erase(u);
      }
    }
    if (fnew_site(idx)) {
      std::vector<std::pair<unsigned, Unboxed>> fargs;
      for (unsigned r = x[0] + 1; r <= x[0] + (x[2] & 0x0f); ++r) {
        const auto u = unboxed.find(r);
        if (u != unboxed.end()) fargs.emplace_back(r, u->second);
      }
      if (!fargs.empty()) fnew_done = emit_fnew_fast(c, x[0], x[2] & 0x0f, fargs);
      for (const auto &f : fargs) unboxed.erase(f.first);
    }
    if (in.op == mrb::OP_SEND || in.op == mrb::OP_SSEND) {  // (Float arguments passed unboxed: spec_farg_prelude)
      for (unsigned r = x[0] + 1; r <= x[0] + (x[2] & 0x0f) && r < frame_regs; ++r) {
        const auto u = unboxed.find(r);
        if (u == unboxed.end() || !farg_at(idx, r)) continue;
        SpecFarg f;
        f.pos = r - x[0];
        f.reg = r;
        f.d = u->second.d;
        f.flag = u->second.flag;
        if (const auto s = farg_src.find(f.d); s != farg_src.end()) {
          f.src = static_cast<int>(s->second);
          f.src_d = flt_local.at(s->second).d;
          f.src_flag = flt_local.at(s->second).flag;
        }
        c.spec_fargs.push_back(f);
        unboxed.erase(u);
      }
    }
    auto jump_to = [&](std::size_t target) {
      if (!starts.count(target) && !ends.count(target)) {
        throw std::runtime_error("malformed: jump at pc " + std::to_string(in.pc) + " to " + std::to_string(target) +
                                 ", not an instruction");
      }
      Region *to = region_at(target);
      // mixed mode: a jump from or into an extra region is nested mode's, the others are the ensure's
      // (with a host, every jump is nested mode's: the base regions are the host's children)
      if (nest || host != nullptr || (mixed && ((here != nullptr && !here->rec.empty()) || (to != nullptr && !to->rec.empty())))) {
        // a jump inside the region of this instruction, or out of a region to its parent's code (an exit, through the
        // trampolines of finish_region), or into a nested region at its first instruction (its protect call is in this
        // function); anything else is refused
        if (to == here) return lbl(target);
        // a base region (the ensure's) leaves only where base_exit_ok says (a held jump runs the ensure clause first)
        if (here != nullptr && here->rec.empty() && (to == nullptr || !region_inside(to, here)) && !base_exit_ok(here, target)) {
          throw Refused("refused: a jump out of an ensure-protected body (pc " + std::to_string(in.pc) + " to " +
                        std::to_string(target) + ")");
        }
        if (here != nullptr && to != nullptr && to->parent == here && target == to->begin) {
          return std::string("\"p") + std::to_string(to->begin) + "\"";
        }
        if (here != nullptr && (to == nullptr || region_inside(here, to))) {
          here->exits.insert(target);
          return std::string("\"x") + std::to_string(target) + "\"";
        }
        // a jump to the first pc of a region whose protect call is in the code of an ancestor of this region, or of the function
        // (a `retry` in a rescue nested in the rescue clause it retries, or in a rescue whose body starts with an inner rescue):
        // out through the trampolines, and the dispatch of the ancestor's level enters the region
        if (here != nullptr && to != nullptr) {
          for (const Region *x : regions) {
            if (x->begin == target && (x->parent == nullptr || region_inside(here, x->parent))) {
              here->exits.insert(target);
              return std::string("\"x") + std::to_string(target) + "\"";
            }
          }
        }
        if (here == nullptr && to != nullptr && to->parent == nullptr && target == to->begin) {
          return std::string("\"p") + std::to_string(to->begin) + "\"";
        }
        // a region that starts at the target and whose parent is this code: its protect call is here, whatever region is
        // innermost at the target (regions that start together nest, and the outer one is entered first)
        for (const Region *x : regions) {
          if (x->begin == target && x->parent == here) return std::string("\"p") + std::to_string(target) + "\"";
        }
        throw Refused("refused: a jump into a nested protected region (pc " + std::to_string(in.pc) + " to " +
                      std::to_string(target) + ")");
      }
      if (to != here) {
        if (here != nullptr) {
          // a region's exit goes through a trampoline that records the target as its status (finish_region); see base_exit
          if (!base_exit_ok(here, target)) {
            throw Refused("refused: a jump out of an ensure-protected body (pc " + std::to_string(in.pc) + " to " +
                          std::to_string(target) + ")");
          }
          here->exits.insert(target);
          return std::string("\"x") + std::to_string(target) + "\"";
        }
        // a jump into a region goes to its first instruction, before its protect call
        if (target == to->begin) return std::string("\"p") + std::to_string(to->begin) + "\"";
        throw Refused("refused: a jump into the protected region (pc " + std::to_string(in.pc) + " to " +
                      std::to_string(target) + ")");
      }
      return lbl(target);
    };
    // CMP_DIRECT: a comparison and its jump, its operands loaded just for it. Not where the straight-line state of another plan
    // may hold an operand (an unboxed Float, a character), nor over a clear or an escape another plan has inside.
    c.ints_done = cmpd.at.jump != 0 && idx == cmpd.at.cmp;
    if (cmpd.at.jump == 0 && icnd.jump <= idx && idx >= lit_run_end && idx >= def_run_end && elided_pc != in.pc && fused_pc != in.pc &&
        !vrest.on && unboxed.empty() && flt_local.empty() && chr.op == ChrSite::kNone && opnd.op == AryOperand::kNone &&
        range_got.empty() && c.pvf_held.empty()) {
      // the jump's taken edge: its pops and clears, then its target
      auto taken = [&](const mrb::Insn &jump) {
        const std::size_t tgt = jump_target(jump, s16(jump.args[1]));
        emit_pops(c, pops(jump.pc, tgt));
        if (const auto lv = live_nil.taken.find(jump.pc); lv != live_nil.taken.end()) c.body << nil_stores(c, lv->second) << "\n";
        c.line("(goto " + jump_to(tgt) + ")");
      };
      const CmpDirect d = int_inline_here(c) ? cmp_direct(irep, insns, landing, idx) : CmpDirect{};
      const bool ok = d.jump != 0 && apart(d.jump) && chrl.var.count(d.lhs) == 0 && (d.imm || chrl.var.count(d.rhs) == 0);
      const int ka = ok ? ty_of(idx, d.lhs) : kTyNone, kb = !ok ? kTyNone : d.imm ? kTySmall : ty_of(idx, d.rhs);
      if (ok && (ka == kTyNone || ka == kTyInt || ka == kTySmall) && (kb == kTyNone || kb == kTyInt || kb == kTySmall)) {
        const mrb::Insn &jump = insns[d.jump];
        cmpd.at = d;
        cmpd.always = ka == kTySmall && kb == kTySmall && landing.count(jump.pc) == 0;  // (else its label is needed)
        cmpd.done = done_label(c);
        cmpd.ctx = &c;
        emit_cmp_direct(c, d, [&](bool truth) {
          const bool jumps = truth == (jump.op == mrb::OP_JMPIF);
          if (jumps ? d.at_taken : d.at_fall) store_tag(c, c.reg(d.a), truth ? kTagTrue : kTagFalse);
          if (jumps) taken(jump);
          else c.line("(goto " + cmpd.done + ")");
        }, ka == kTySmall, kb == kTySmall);
        if (cmpd.always) return;
      }
    }
    c.target = jump_to;
    // The method name of a SEND-family instruction (its symbol operand, index b).
    auto method_name = [&](std::uint32_t sym) { return sym_at(irep, sym, in.pc); };
    auto refuse_method = [&](const std::string &name, const std::string &why) {
      throw Refused("refused: " + std::string(in.name) + " of method '" + name + "' " + why + " (pc " +
                    std::to_string(in.pc) + ")");
    };
    // The ensure clause's exit (pend_leave, the instruction after its RAISEIF): a jump held in retpend (its target + 2) is taken
    // here, otherwise the clause falls through to the instruction. A JMP there and a fall-through into the code after the clause
    // do the same.
    if (pend_check_here && &c == &oc && host == nullptr) pend_leave_check(c);
    // ARY_INCLUDE: the `include?` of a literal array that is not made (ary_fuse) reads its items, or its table
    if (const auto far = ary_inc.far.find(in.pc); far != ary_inc.far.end()) {
      const auto &y = in.args;
      if (far->second.strs) {
        c.line("(eval (call void &\"mrbbc_strs_include\" " + c.reg(y[0]) + " " + c.reg(y[0] + 1) + " @\"" + far->second.item +
               "\" (const long " + num(far->second.n) + ")))");
      } else {
        const std::string items = far->second.item.empty() ? c.reg(y[0]) : "$\"" + far->second.item + "\"";
        c.line("(eval (call void &\"mrbbc_vals_include\" " + c.reg(y[0]) + " " + items + " (const long " + num(far->second.n) +
               ") " + c.reg(y[0] + 1) + "))");
      }
      ary_inc.far.erase(far);
      return;
    }
    if (elided_pc == in.pc) {
      elided_pc = SIZE_MAX;
      return;
    }
    if (dead_syms.count(in.pc) != 0) return;
    if (vrest.on && idx >= def_run_end && emit_vrest(c, vrest, in, vr_failed.count(in.pc) != 0)) return;
    bool lit_skip = idx < lit_run_end;  // lowered by the mrbbc_lit_run call of the run it is in
    if (!lit_skip && (kind == Kind::Class || kind == Kind::Main)) {
      std::string code;
      std::size_t j = idx;
      std::size_t ops = 0;
      const std::size_t names_before = sh.lit_names.size(), crom_before = sh.const_rom_sites.size(),
                        objs_before = sh.rom_objs.size();
      lit_words.clear();
      make_run_stops();
      // (with unboxed Float locals, only loads into other registers: what boxes them or moves their pairs is per
      // instruction)
      auto lit_plain = [&](const mrb::Insn &d) {
        return flt_local.empty() || (loads(d.op) && !d.args.empty() && flt_local.count(d.args[0]) == 0);
      };
      while (j < insns.size() && (j == idx || (run_stops.count(insns[j].pc) == 0 && region_at(insns[j].pc) == here)) &&
             lit_plain(insns[j])) {
        if (dead_syms.count(insns[j].pc) != 0) {
          ++j;
          continue;
        }
        const std::size_t before_len = code.size();
        if (ary_fuse(j).kind != AryFuse::kNone || ary_operand(j).op != AryOperand::kNone || vsites.arrays.count(j) != 0 || vsites.calls.count(j) != 0 ||
            !lit_code(insns[j], code)) {
          code.resize(before_len);
          break;
        }
        ++ops;
        ++j;
      }
      if (ops >= 4) {
        // add_data's NUL ends the code (MRBBC_LIT_END); the names table exists once a run does
        if (sh.lit_names.empty()) lit_name(sh, symbol_data(sh, "lit"));
        const std::string item = "mrbbc_lit" + std::to_string(sh.serial++);
        add_data(sh, item, code);
        const std::string tmp = "lit" + std::to_string(in.pc);
        c.add_slot(tmp, kV());
        c.line("(eval (call void &\"mrbbc_lit_run\" " + c.reg(0) + " @\"" + item + "\" @\"mrbbc_litnames\" $\"" + tmp + "\"))");
        lit_run_end = j;
        lit_skip = true;
      } else {
        // too short: the names it added are not in the table
        for (std::size_t k = names_before; k < sh.lit_names.size(); ++k) sh.lit_index.erase(sh.lit_names[k]);
        sh.lit_names.resize(names_before);
        sh.const_rom_sites.resize(crom_before);
        sh.rom_objs.resize(objs_before);  // (the objects of those nodes: only they point at them)
      }
    }
    if (!lit_skip && !sh.reflect_sites.empty()) emit_reflect_site(c, sh, irep, in);
    c.cls_test = lit_skip ? ClassTest() : class_test(sh, irep, insns, landing, idx);
    // FREEZE_FOLD: a send the facts decide is its bool (freeze_fold_answer); a register that is an unboxed local keeps its send
    const int fold = !lit_skip && idx >= def_run_end && elided_pc != in.pc && fused_pc != in.pc
                         ? freeze_fold_answer(sh, irep, in, tyf[idx]) : -1;
    const bool fold_skip = fold >= 0 && unboxed.count(x[0]) == 0 && flt_local.count(x[0]) == 0;
    if (fold_skip) store_tag(c, c.reg(x[0]), fold != 0 ? kTagTrue : kTagFalse);
    // CASE_LIT: the `when` of a literal (case_lit). For a Symbol, nil, true or false the subject's word decides: the test is
    // made here, ahead of the literal's load, and the load, the MOVE of the subject and the === are left out. For an Integer
    // the test is made at the ===, for a String here and answered there (case_site.got), with no String made; the subjects it
    // does not decide (a Float, a Bignum, an object) go on to the call. What the escape analysis puts around the three
    // instructions stays in every case.
    if (!lit_skip && !fold_skip && idx >= def_run_end && case_site.send == SIZE_MAX) {
      const int when = case_lit(idx);
      if (when != kCaseNone) {
        case_site = CaseLitSite{};
        case_site.kind = when;
        case_site.send = idx + 2;
        case_site.cmp = c.fresh();
        case_site.guard = case_eq_guarded(sh);
        c.line("(let " + case_site.cmp + " bool (const bool 0))");
        if (case_site.guard && (when == kCaseSym || when == kCaseWord)) {
          // CASE_GUARD: the answer, and a jump past the load, the MOVE and the ===, which stay for a program with one of its own
          case_site.done = done_label(c);
          c.line("(if " + case_guard(c) + " (then");
          emit_case_word(c, sh, irep, in, c.reg(insns[idx + 1].args[1]), case_site.cmp);
          c.line("(goto " + case_site.done + ")))");
        } else if (case_site.guard && when == kCaseStr) {
          case_site.got = c.fresh();
          c.line("(let " + case_site.got + " int (const int -1))");
          c.line("(if " + case_guard(c) + " (then");
          const std::string got = emit_case_str(c, sh, irep, in, c.reg(insns[idx + 1].args[1]), std::string());
          c.line("(set " + case_site.got + " " + got + ")))");
        } else if (when == kCaseSym || when == kCaseWord) {
          case_site.skip_end = idx + 3;
          emit_case_word(c, sh, irep, in, c.reg(insns[idx + 1].args[1]), case_site.cmp);
        } else if (when == kCaseStr) {
          const auto l = chrl.when.find(idx);
          case_site.got = emit_case_str(c, sh, irep, in, c.reg(insns[idx + 1].args[1]), l != chrl.when.end() ? l->second : std::string());
        } else {
          loadi_value(in, case_site.value);
        }
      }
    }
    const bool case_skip = idx < case_site.skip_end;
    const bool case_str_load = case_site.send == idx + 2 && case_site.kind == kCaseStr;
    if (case_str_load) {
      const std::string slow = c.fresh();
      c.line("(let " + slow + " bool (lt.s int " + case_site.got + " (const int 0)))");
      c.line("(if " + slow + " (then");
    }
    if (idx == case_site.send && !case_skip && case_site.done.empty()) {
      case_site.done = done_label(c);
      emit_case_answer(c, case_site, c.reg(x[0]), c.reg(x[0] + 1));
    }
    // JOIN_OWN: a join whose text is only appended to R[a - 1]. When the runtime appended the pieces, the append is passed over
    if (!lit_skip && !fold_skip && !case_skip && join_own(idx)) {
      temp_ahead("mrbbc_join_own\" " + c.reg(x[0] - 1) + " (const int " + num(in.op == mrb::OP_SEND && x[2] == 1 ? 1 : 0) + ")");
      piece.join = piece.at != SIZE_MAX;
    }
    const std::streamoff vmark = c.body.tellp();  // where a fused call's fallback goes (emit_vargs_fallback)
    bool vtaken = false;
    pblk_enter(c, in.pc);  // a literal block given to a program method (pblk_sites)
    // block_given? of this frame into dst: the block of the method, or of the method a block is in
    auto emit_block_given = [&](const std::string &dst, const std::string &name) {
      if (kind == Kind::Main || kind == Kind::Class) {
        store_tag(c, dst, kTagFalse);
      } else if (kind == Kind::Method) {
        c.line("(eval (call void &\"mrbbc_blk_given\" " + dst + " %2))");
      } else {
        // in a block: the block of the method its chain of blocks starts in (vm.c reads the method's env), which the
        // method's ENTER copied to its block slot in its frame, the block's home (%4); none for a block of the main
        // program or a class body. A strict lambda's is refused (it keeps no frame of its creator); a define_method
        // body is not one for this test, so its block_given? is its home method's, as CRuby's is.
        auto it = sh.block_method.find(&irep);
        for (const mrb::Irep *b = &irep; b != nullptr;) {
          if (sh.lambda_bodies.count(b) != 0 && sh.dm_bodies.count(b) == 0 && lambda_is_strict(*b)) refuse_method(name, "in a lambda is not lowered yet");
          auto cr = sh.creator.find(b);
          b = cr == sh.creator.end() || sh.block_ids.count(cr->second) == 0 ? nullptr : cr->second;
        }
        if (it == sh.block_method.end()) {
          store_tag(c, dst, kTagFalse);
        } else {
          const std::string p = c.fresh();
          c.line("(let " + p + " (ptr unsigned_char) (offset %4 " + num(kV() * params_of(*it->second).block_slot()) + "))");
          c.line("(eval (call void &\"mrbbc_blk_given\" " + dst + " " + p + "))");
        }
      }
    };
    // A call of a name that an alias of block_given? has (OpenStruct's block_given!): it is the program's as any other, and the alias,
    // when the lookup finds it, reads the answer that is made here from this frame's block (mrbbc_note_block)
    if ((in.op == mrb::OP_SSEND0 || in.op == mrb::OP_SEND0) && !sh.block_given_names.empty()) {
      const std::string name = method_name(x[1]);
      if (sh.block_given_names.count(name) != 0) {
        const std::string slot = "given" + std::to_string(in.pc);
        c.add_slot(slot, kV());
        emit_block_given("$\"" + slot + "\"", name);
        c.line("(eval (call void &\"mrbbc_note_block\" " + c.reg(in.op == mrb::OP_SSEND0 ? 0 : x[0]) + " @\"" + symbol_data(sh, name) +
               "\" $\"" + slot + "\"))");
      }
    }
    // `call(&obj)` in a program that defines a to_proc: the Proc that an object's own to_proc gives (mrbbc_blk_pass)
    if ((in.op == mrb::OP_SENDB || in.op == mrb::OP_SSENDB) && sh.defined.count("to_proc") != 0) {
      const unsigned breg = block_reg(x[0], x[2] & 0x0f, x[2] >> 4);
      if (!own_block_value(irep, insns, idx, breg)) c.line("(eval (call void &\"mrbbc_blk_pass\" " + c.reg(breg) + "))");
    }
    if (!lit_skip && !fold_skip && !case_skip) switch (in.op) {
      case mrb::OP_NOP: break;
      case mrb::OP_ENTER:
        if ((kind == Kind::Method || kind == Kind::Block) && in.pc == 0) {
          // The prologue copied the parameters the call gave. With optional parameters, mruby's VM enters the body at the
          // jump for the count of optional arguments given: after ENTER there are opt+1 JMPs, the one at index k for k
          // given (k = argc - required, clamped to 0..opt), and the one at index opt jumps past all the defaults (vm.c's
          // `ci->pc += ...`). The JMP at index k is lowered as any JMP: it goes to the default of optional k.
          for (long j = 0; j < opt; ++j) {
            if (insns.size() < 2u + static_cast<std::size_t>(opt) || insns[1 + j].op != mrb::OP_JMP) {
              throw std::runtime_error("malformed: the optional parameters of " + fname + " are not followed by their jumps");
            }
          }
          if (opt > 0) {
            if (insns.size() < 2u + static_cast<std::size_t>(opt) || insns[1 + opt].op != mrb::OP_JMP) {
              throw std::runtime_error("malformed: the optional parameters of " + fname + " are not followed by their jumps");
            }
            for (long j = 0; j < opt; ++j) {
              const std::string taken = c.fresh();
              c.line("(let " + taken + " bool (lt.s long " + c.given + " (const long " + num(j + 1) + ")))");
              c.line("(if " + taken + " (then (goto " + lbl(insns[1 + j].pc) + ")))");
            }
            c.line("(goto " + lbl(insns[1 + opt].pc) + ")");
          }
        } else if (!(kind != Kind::Main && in.pc == 0) && x[0] != 0) {
          throw Refused("refused: ENTER with parameters is not lowered yet (pc " + std::to_string(in.pc) + ")");
        }
        break;
      case mrb::OP_MOVE: {
        if (idx < def_run_end) break;  // the self copy of a def self.name in a run (def_run)
        if (const auto s = chrl.subject.find(idx); s != chrl.subject.end()) c.line("(set " + s->second + " " + chrl.var.at(x[1]) + ")");
        // (a `when` that CASE_LIT did not take calls === on the String)
        if (const auto w = idx > 0 ? chrl.when.find(idx - 1) : chrl.when.end();
            w != chrl.when.end() && !(case_site.kind == kCaseStr && case_site.send == idx + 1))
          chr_make(c, x[1], w->second);
        if (chrl.group.count(idx) != 0 && chrl.subject.count(idx) == 0) {
          // CHR_LOCAL: the byte for the operator that reads this copy (or true for the jump on it)
          if (ChrSite site = chr_site(idx); site.op != ChrSite::kNone) {
            const std::string &v = chrl.var.at(x[1]);
            site.var = c.fresh();
            c.line("(let " + site.var + " int (const int -1)) (set " + site.var + " " + v + ")");
            chr = site;
          } else if (!chr_answers(idx)) {
            chr_make(c, x[1], chrl.var.at(x[1]));
          }
        }
        c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(x[1]) + ")");
        // Unboxed Float locals (above): the pair moves with the value
        const auto to = flt_local.find(x[0]), from = flt_local.find(x[1]);
        const auto tmp = unboxed.find(x[1]);
        if (to != flt_local.end()) {
          if (tmp != unboxed.end()) {
            c.line("(set " + to->second.d + " " + tmp->second.d + ") (set " + to->second.flag + " " + tmp->second.flag +
                   ")");
          } else if (from != flt_local.end()) {
            c.line("(set " + to->second.d + " " + from->second.d + ") (set " + to->second.flag + " " +
                   from->second.flag + ")");
          } else {
            c.line("(set " + to->second.flag + " (const bool 0))");
          }
        } else if (from != flt_local.end() && move_unbox(idx)) {
          const Unboxed u{c.fresh(), c.fresh()};
          c.line("(let " + u.d + " double (i2f double (const " + wty() + " 0)))");
          c.line("(let " + u.flag + " bool (const bool 0))");
          c.line("(set " + u.d + " " + from->second.d + ") (set " + u.flag + " " + from->second.flag + ")");
          unboxed[x[0]] = u;
          farg_src[u.d] = x[1];  // (Float arguments passed unboxed: the local an argument came from)
        } else if (tmp != unboxed.end() && fset_move(idx)) {
          unboxed[x[0]] = tmp->second;  // to a SETIDX that stores it unboxed (Float items of Arrays)
        } else if (tmp != unboxed.end()) {
          c.line("(if " + tmp->second.flag + " (then (eval (call void &\"mrbbc_flt_box\" " + c.reg(x[0]) + " " +
                 tmp->second.d + "))))");
        }
        if (tmp != unboxed.end()) unboxed.erase(tmp);
        break;
      }
      case mrb::OP_LOADSELF:  // R[a] = self, which is R[0] in every irep (the receiver of def self.name)
        if (idx < def_run_end) break;
        if (kind == Kind::Class && sh.sclass_bodies.count(&irep) != 0) {
          c.line("(eval (call void &\"mrbbc_singleton_class\" " + c.reg(x[0]) + " " + c.reg(0) + "))");
        } else {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
        }
        break;
      case mrb::OP_LOADI__1: store_int_const(c, c.reg(x[0]), -1); break;
      case mrb::OP_LOADI_0:
      case mrb::OP_LOADI_1:
      case mrb::OP_LOADI_2:
      case mrb::OP_LOADI_3:
      case mrb::OP_LOADI_4:
      case mrb::OP_LOADI_5:
      case mrb::OP_LOADI_6:
      case mrb::OP_LOADI_7:
        store_int_const(c, c.reg(x[0]), in.op - mrb::OP_LOADI_0);
        break;
      case mrb::OP_LOADI8: store_int_const(c, c.reg(x[0]), x[1]); break;
      case mrb::OP_LOADINEG: store_int_const(c, c.reg(x[0]), -static_cast<long long>(x[1])); break;
      case mrb::OP_LOADI16: store_int_const(c, c.reg(x[0]), s16(x[1])); break;
      case mrb::OP_LOADI32: {
        // (int32_t)(((uint32_t)b << 16) + c), as vm.c computes it
        std::uint32_t v = (x[1] << 16) + x[2];
        store_int_const(c, c.reg(x[0]), static_cast<std::int32_t>(v));
        break;
      }
      case mrb::OP_LOADSYM:
      case mrb::OP_SYMBOL: {
        // R[a] = Syms[b]: the symbol's name is a C string, so a name with a NUL byte is refused (the runtime prints the
        // name as mruby's inspect does, quoted when it is not a plain name)
        std::string name = in.op == mrb::OP_LOADSYM ? sym_at(irep, x[1], in.pc) : pool_at(irep, x[1], in.pc).s;
        if (in.op == mrb::OP_SYMBOL && pool_at(irep, x[1], in.pc).kind != mrb::Pool::Kind::Str)
          throw std::runtime_error("malformed: SYMBOL requires a string pool entry");
        // A symbol's name is a C string, so a NUL byte of it (Timeout's :"\0__detached_thread__" key) is the two bytes C0 80
        // (an overlong NUL, which no valid UTF-8 name holds): the symbol is one of its own, equal only to itself. Its to_s and
        // inspect show those bytes.
        for (std::size_t z = name.find('\0'); z != std::string::npos; z = name.find('\0', z + 2)) name.replace(z, 1, "\xC0\x80");
        emit_symbol(c, sh, c.reg(x[0]), name);
        break;
      }
      case mrb::OP_INTERN:
        c.line("(eval (call void &\"mrbbc_intern\" " + c.reg(x[0]) + " " + c.reg(x[0]) + "))");
        break;
      case mrb::OP_FSTRING:
      case mrb::OP_STRING: {
        // R[a] = a new string of the pool entry b; FSTRING (a frozen string literal, the fork's
        // `# frozen_string_literal: true`) is a frozen one: any mutation of it raises FrozenError
        const mrb::Pool &k = pool_at(irep, x[1], in.pc);
        if (k.kind != mrb::Pool::Kind::Str) {
          throw std::runtime_error("malformed: STRING at pc " + std::to_string(in.pc) + " reads a pool entry that is not a string");
        }
        // ARY_INCLUDE: an item of a literal array of String literals that is only asked `include?` (inc_strs) makes
        // nothing: the SEND compares the argument with the literals' bytes in their packed table.
        if (idx < ary_inc.skip_until) break;
        if (idx >= def_run_end && idx >= lit_run_end) {
          if (const std::size_t arr = inc_strs(idx); arr != SIZE_MAX) {
            std::string tab;
            for (std::size_t j = idx; j < arr; ++j) {
              const std::string &lit = irep.pool[insns[j].args.at(1)].s;
              for (int sh8 = 0; sh8 < 32; sh8 += 8) tab += static_cast<char>((lit.size() >> sh8) & 0xff);
              tab += lit;
            }
            ary_inc.strs_item = string_data(sh, tab);  // (one item for every list of the same words)
            ary_inc.strs_frozen = in.op == mrb::OP_FSTRING;
            ary_inc.strs_arr = arr;
            ary_inc.skip_until = arr;
            break;
          }
        }
        const std::string item = string_data(sh, k.s);
        // The right operand of the == (EQ) or != (a SEND of the builtin, the program defining no != of its own) right
        // after: `c == "("`. A temporary register that dies at the operator, so nothing else reads the String. When the
        // left operand is a String the operator compares bytes and keeps neither, so mrbbc_str_new_cmp passes the frozen
        // String of the literal (made once) instead of a new one; for any other left operand it makes the new String.
        // For an EQ in the same straight-line code (no jump lands on it, no region starts there), with no unboxed Float
        // about, the STRING makes nothing: the EQ compares the left operand with the literal's bytes (mrbbc_eq_strlit),
        // which makes the String only for a left operand that is not a String.
        // A frozen literal (FSTRING) fuses with the EQ the same way: mrbbc_eq_fstrlit gives another left operand the
        // literal's frozen String, as FSTRING itself would; its != already passes that String.
        // PIECE: a literal that is only appended or added
        if (idx >= def_run_end && idx >= lit_run_end) {
          const Piece::Op op = piece_next(idx);
          if (op == Piece::kStrcat && far_append(idx) != SIZE_MAX) {
            const std::size_t at = far_append(idx);
            std::string &done = piece.far[at];
            if (done.empty()) done = done_label(c);
            c.line("(eval (call void &\"mrbbc_strcat_lit\" " + c.reg(x[0] - 1) + " @\"" + item + "\" (const long " +
                   num(static_cast<long long>(k.s.size())) + ")))");
            c.line(piece_clear(at) + "(goto " + done + ")");
            break;
          }
          if (op == Piece::kStrcat) {
            piece.at = idx + 1;
            piece.item = item;
            piece.len = k.s.size();
            break;
          }
          if (op != Piece::kNone) {
            temp_ahead((op == Piece::kAdd && own_add.count(piece_op(idx)) == 0 ? "mrbbc_add_lit\" " : "mrbbc_append_lit\" ") + c.reg(x[0] - 1) + " @\"" + item +
                       "\" (const long " + num(static_cast<long long>(k.s.size())) + ")");
          }
        }
        bool cmp_arg = false;
        if ((in.op == mrb::OP_STRING || in.op == mrb::OP_FSTRING) && x[0] >= irep.nlocals && x[0] >= 1 && idx + 1 < insns.size() && idx + 1 >= def_run_end &&
            idx + 1 >= lit_run_end) {
          const mrb::Insn &nx = insns[idx + 1];
          if (nx.op == mrb::OP_EQ && nx.args.at(0) + 1 == x[0]) {
            bool own = landing.count(nx.pc) == 0 && region_at(nx.pc) == here && nx.pc != pend_leave && unboxed.empty() &&
                       flt_local.empty() && (oc.esc == nullptr || esc.pre.count(idx + 1) == 0);
            for (const Region *r : regions) own = own && r->begin != nx.pc;
            if (own) {
              strlit_eq_idx = idx + 1;
              strlit_item = item;
              strlit_len = k.s.size();
              strlit_frozen = in.op == mrb::OP_FSTRING;
              break;
            }
            cmp_arg = in.op == mrb::OP_STRING;
          } else if (nx.op == mrb::OP_SEND && in.op == mrb::OP_STRING) {
            cmp_arg = nx.args.at(0) + 1 == x[0] && nx.args.at(2) == 1 && sym_at(irep, nx.args.at(1), nx.pc) == "!=" &&
                      sh.defined.count("!=") == 0 && sh.native_names.count("!=") == 0 && !sh.dm_dynamic && !sh.dyn_names;
          }
        }
        if (cmp_arg && word_layout() && ary_index_inline()) {  // STR_CMP_IC: the site's frozen String from its cell (as FSTRING_IC below)
          emit_str_cmp(c, sh, c.reg(x[0]), c.reg(x[0] - 1), item, k.s.size());
          break;
        }
        if (cmp_arg) {
          c.line("(eval (call void &\"mrbbc_str_new_cmp\" " + c.reg(x[0]) + " @\"" + item + "\" (const long " +
                 num(static_cast<long long>(k.s.size())) + ") " + c.reg(x[0] - 1) + "))");
          break;
        }
        const StrArg share = str_arg(idx);  // STR_ARG
        if (share == kStrRecvStr || share == kStrRecvAry) {
          const std::string cell = "mrbbc_fstric" + std::to_string(sh.ivar_ics++), bytes = std::to_string(g_value_bytes);
          sh.data << "(global \"" << cell << "\" (array " << bytes << " char) " << bytes << " " << bytes
                  << " (static) (init (zero 0 " << bytes << ")))\n";
          c.line("(eval (call void &\"mrbbc_str_new_arg\" " + c.reg(x[0]) + " @\"" + item + "\" (const long " +
                 num(static_cast<long long>(k.s.size())) + ") @\"" + cell + "\" (const int " +
                 (share == kStrRecvAry ? "1" : "0") + ")))");
          break;
        }
        const bool frozen = in.op == mrb::OP_FSTRING || share == kStrShared;
        if (frozen && word_layout()) {
          // FSTRING_IC: the site's frozen String, made once (mrbbc_str_new_frozen), is kept in a cell of the site's (a zeroed
          // word: no String is the word 0), so every later evaluation is a load. The runtime's table of frozen literals
          // roots the String, and the collector does not move it.
          const std::string cell = "mrbbc_fstric" + std::to_string(sh.ivar_ics++);
          const std::string bytes = std::to_string(g_value_bytes), w = wty();
          sh.data << "(global \"" << cell << "\" (array " << bytes << " char) " << bytes << " " << bytes
                  << " (static) (init (zero 0 " << bytes << ")))\n";
          if (g_compact) {  // (the runtime reads the cell)
            c.line("(eval (call void &\"mrbbc_fstr_ic\" " + c.reg(x[0]) + " @\"" + item + "\" (const long " +
                   num(static_cast<long long>(k.s.size())) + ") @\"" + cell + "\"))");
            break;
          }
          const std::string cp = c.fresh(), cv = c.fresh(), nz = c.fresh(), rp = c.fresh();
          c.line("(let " + cp + " (ptr " + w + ") (offset @\"" + cell + "\" 0))");
          c.line("(let " + cv + " " + w + " (load " + w + " " + cp + "))");
          c.line("(let " + nz + " bool (ne " + w + " " + cv + " " + wconst(0) + "))");
          c.line("(if " + nz + " (then (let " + rp + " (ptr " + w + ") (offset " + c.reg(x[0]) + " 0)) " + rc_count(cv) + "(store " + w + " " + rp +
                 " " + cv + ")) (else (eval (call void &\"mrbbc_str_new_frozen_ic\" " + c.reg(x[0]) + " @\"" + item +
                 "\" (const long " + num(static_cast<long long>(k.s.size())) + ") @\"" + cell + "\"))))");
          break;
        }
        if (const std::size_t room = in.op == mrb::OP_STRING ? str_room(irep, insns, idx) : 0; room > k.s.size()) {  // STR_ROOM
          c.line("(eval (call void &\"mrbbc_str_new_room\" " + c.reg(x[0]) + " @\"" + item + "\" (const long " +
                 num(static_cast<long long>(k.s.size())) + ") (const long " + num(static_cast<long long>(room)) + ")))");
          break;
        }
        const char *make = frozen ? "mrbbc_str_new_frozen" : "mrbbc_str_new";
        c.line("(eval (call void &\"" + std::string(make) + "\" " + c.reg(x[0]) + " @\"" + item + "\" (const long " +
               num(static_cast<long long>(k.s.size())) + ")))");
        break;
      }
      case mrb::OP_STRCAT:
        // str_cat(R[a], R[a+1]): R[a] is a string; the operand is appended as its to_s (mrb_obj_as_string). The runtime
        // calls a to_s the program defines in the operand's class (mrbbc_strcat)
        if (piece.at == idx && !piece.join) {  // (PIECE: of the literal of the STRING before, which made nothing)
          c.line("(eval (call void &\"mrbbc_strcat_lit\" " + c.reg(x[0]) + " @\"" + piece.item + "\" (const long " +
                 num(static_cast<long long>(piece.len)) + ")))");
          piece.reset();
          break;
        }
        c.line("(eval (call void &\"mrbbc_strcat\" " + c.reg(x[0]) + " " + c.reg(x[0] + 1) + "))");
        break;
      case mrb::OP_LOADNIL: store_tag(c, c.reg(x[0]), kTagNil); break;
      case mrb::OP_LOADTRUE: store_tag(c, c.reg(x[0]), kTagTrue); break;    // OP_LOADT in ops.h's spelling
      case mrb::OP_LOADFALSE: store_tag(c, c.reg(x[0]), kTagFalse); break;  // OP_LOADF
      case mrb::OP_ADD: case mrb::OP_SUB: case mrb::OP_MUL: case mrb::OP_DIV:
      case mrb::OP_EQ: case mrb::OP_LT: case mrb::OP_LE: case mrb::OP_GT: case mrb::OP_GE: {
        const int op = in.op == mrb::OP_ADD ? kOpAdd : in.op == mrb::OP_SUB ? kOpSub : in.op == mrb::OP_MUL ? kOpMul
                     : in.op == mrb::OP_DIV ? kOpDiv : in.op == mrb::OP_EQ ? kOpEq : in.op == mrb::OP_LT ? kOpLt
                     : in.op == mrb::OP_LE ? kOpLe : in.op == mrb::OP_GT ? kOpGt : kOpGe;
        // ARY_OPERAND: x + [...] for an x that is not an Array: no operand is a number, so only the call
        if (opnd.op == AryOperand::kAdd) {
          opsend_begin(c, in);
          call_binop(c, op, c.reg(x[0]), c.reg(x[0]), c.reg(x[0] + 1));
          c.op_send = 0;
          break;
        }
        // OWN_SUM: "(" + x and [a] + x (a literal on the right was tried already, PIECE and ARY_OPERAND)
        if (own_add.count(idx) != 0 && (piece.at != idx || piece.join)) {
          const std::string got = c.fresh(), some = c.fresh();
          opnd_done = done_label(c);
          c.line("(let " + got + " int (call int &\"mrbbc_append_own\" " + c.reg(x[0]) + "))");
          temp_answered(got, some, 0, opnd_done);
        }
        // KnownInts: the right operand's constant, when R[a+1] holds one here
        const auto k = known[idx].find(x[0] + 1);
        const long long *rhs_known = k != known[idx].end() ? &k->second : nullptr;
        // Fused: the JMPIF or JMPNOT right after, on R[a], in the same function or region and reached only from here
        std::string cmp;
        if (comparison_op(in.op) && idx + 1 < insns.size()) {
          const mrb::Insn &nx = insns[idx + 1];
          bool ok = (nx.op == mrb::OP_JMPIF || nx.op == mrb::OP_JMPNOT) && nx.args.at(0) == x[0] &&
                    landing.count(nx.pc) == 0 && region_at(nx.pc) == here && nx.pc != pend_leave;
          for (const Region *r : regions) ok = ok && r->begin != nx.pc;
          if (ok) {
            cmp = c.fresh();
            c.line("(let " + cmp + " bool (const bool 0))");
            fused_pc = nx.pc;
            fused_var = cmp;
            fused_ctx = &c;
          }
        }
        if (chr_here) {  // CHR_EQ: s[i] == "c"
          opnd_done = done_label(c);
          chr_open();
          emit_chr_eq(c, chr, x[0], false, cmp, opnd_done);
          c.line("))");
          chr = ChrSite{};
        }
        if (strlit_eq_idx == idx) {
          // R[a] == the literal of the STRING before (left to this EQ): R[a+1] gets the String only when R[a] is not one
          strlit_eq_idx = SIZE_MAX;
          c.line(std::string("(eval (call void &\"") + (strlit_frozen ? "mrbbc_eq_fstrlit" : "mrbbc_eq_strlit") + "\" " +
                 c.reg(x[0]) + " " + c.reg(x[0] + 1) + " @\"" + strlit_item + "\" (const long " +
                 num(static_cast<long long>(strlit_len)) + ")))");
          set_cmp_from(c, cmp, c.reg(x[0]));
          break;
        }
        // ARY_OPERAND: x == [...] of a literal array that is not made
        if (opnd.op == AryOperand::kEq) {
          const std::string r = opnd_try(), some = c.fresh();
          opnd_done = done_label(c);
          c.line("(let " + some + " bool (ne int " + r + " (const int -1)))");
          c.line("(if " + some + " (then");
          if (!cmp.empty()) {
            const std::string t = c.fresh();
            c.line("(let " + t + " bool (eq int " + r + " (const int 1)))");
            c.line("(set " + cmp + " " + t + ")");
          }
          c.line("(goto " + opnd_done + ")))");
          opnd_make();
        }
        // x == :name, the Symbol loaded just before: no operand pair is two integers, so only the call (fuse_symbol_operands)
        if (op == kOpEq && word_layout() && g_no_ic && idx > 0 && insns[idx - 1].op == mrb::OP_LOADSYM &&
            insns[idx - 1].args.at(0) == x[0] + 1 && landing.count(in.pc) == 0 && unboxed.empty() && flt_local.count(x[0]) == 0) {
          opsend_begin(c, in);
          call_binop(c, op, c.reg(x[0]), c.reg(x[0]), c.reg(x[0] + 1));
          c.op_send = 0;
          set_cmp_from(c, cmp, c.reg(x[0]));
          break;
        }
        // SYM_EQ: x == :name with the Symbol loaded just before: the same word is equal, any other small integer or Symbol is
        // not; the rest (an object, whose == may be the program's) goes on below. Core's == only (case_eq_is_core).
        std::string sym_done;
        if (op == kOpEq && word_layout() && !g_no_ic && idx > 0 && insns[idx - 1].op == mrb::OP_LOADSYM &&
            insns[idx - 1].args.at(0) == x[0] + 1 && landing.count(in.pc) == 0 && unboxed.empty() && flt_local.count(x[0]) == 0 &&
            (case_eq_is_core(sh) || case_eq_guarded(sh))) {
          const bool guard = case_eq_guarded(sh);
          sym_done = done_label(c);
          if (guard) c.line("(if " + case_guard(c) + " (then");
          const std::string w = wty(), va = load_word(c, c.reg(x[0])), vb = load_word(c, c.reg(x[0] + 1)), r = c.fresh(),
                            m = c.fresh(), imm = c.fresh();
          c.line("(let " + r + " bool (eq " + w + " " + va + " " + vb + "))");
          c.line("(if " + r + " (then");
          store_tag(c, c.reg(x[0]), kTagTrue);
          if (!cmp.empty()) c.line("(set " + cmp + " (const bool 1))");
          c.line("(goto " + sym_done + ")))");
          // a small integer has the low bit, a Symbol the two low bits 10: every heap object and constant has 00
          c.line("(let " + m + " " + w + " (and " + w + " " + va + " " + wconst(3) + "))");
          c.line("(let " + imm + " bool (ne " + w + " " + m + " " + wconst(0) + "))");
          c.line("(if " + imm + " (then");
          store_tag(c, c.reg(x[0]), kTagFalse);
          c.line("(goto " + sym_done + ")))");
          if (guard) c.line("))");
        }
        opsend_begin(c, in);  // (an operator method's call on the slow path: opsend_call)
        // Unboxed Floats: this operator's result stays a double for its reader; an operand that one left unboxed
        // (not when the type facts prove both operands Integers: the result is no Float)
        const bool unbox = (op == kOpAdd || op == kOpSub || op == kOpMul || op == kOpDiv) && float_unbox(idx) &&
                           (ty_can_flt(ty_of(idx, x[0])) || ty_can_flt(ty_of(idx, x[0] + 1)));
        if (unbox) {
          c.pend_d = c.fresh();
          c.pend_flag = c.fresh();
          c.line("(let " + c.pend_d + " double (i2f double (const " + wty() + " 0)))");
          c.line("(let " + c.pend_flag + " bool (const bool 0))");
        }
        const auto ia = unboxed.find(x[0]), ib = unboxed.find(x[0] + 1);
        const Unboxed *ua = ia != unboxed.end() ? &ia->second : nullptr;
        const Unboxed *ub = ib != unboxed.end() ? &ib->second : nullptr;
        std::string done_u;
        if (ua != nullptr || ub != nullptr) {
          done_u = done_label(c);
          const TyScope facts(c, ty_of(idx, x[0]), ty_of(idx, x[0] + 1));  // (an operand a fact proves needs no test)
          emit_unboxed_use(c, op, x[0], ua, ub, cmp, done_u);
        }
        {
          const TyScope facts(c, ty_of(idx, x[0]), ty_of(idx, x[0] + 1));
          c.ver_exit = ver_exit(c, ver, idx, c.ty_a, c.ty_b, unboxed, x[0], x[0] + 1);
          emit_binary(c, op, x[0], x[0] + 1, rhs_known, cmp);
          c.ver_exit.clear();
        }
        c.op_send = 0;
        if (!done_u.empty()) c.line("(label " + done_u + ")");
        if (!sym_done.empty()) c.line("(label " + sym_done + ")");
        unboxed.erase(x[0]);
        unboxed.erase(x[0] + 1);
        if (unbox) unboxed[x[0]] = Unboxed{c.pend_d, c.pend_flag};
        c.pend_d.clear();
        c.pend_flag.clear();
        break;
      }
      case mrb::OP_ADDI: case mrb::OP_SUBI: case mrb::OP_ADDILV: case mrb::OP_SUBILV:
        // ADDILV a b c: a is a local, b is working space, c the immediate (vm.c's OP_MATHILV)
      {
        const TyScope facts(c, ty_of(idx, x[0]), kTyNone);
        c.ver_exit = ver_exit(c, ver, idx, c.ty_a, kTySmall, unboxed, x[0], x[0]);
        emit_immediate(c, in.op == mrb::OP_ADDI || in.op == mrb::OP_ADDILV ? kOpAdd : kOpSub, x[0],
                       in.op == mrb::OP_ADDI || in.op == mrb::OP_SUBI ? x[1] : x[2]);
        c.ver_exit.clear();
        break;
      }
      case mrb::OP_LOADL: {
        // an integer or a Float constant of the pool (LOADI32's range or wider); other constants are refused
        if (x[1] >= irep.pool.size()) {
          throw std::runtime_error("malformed: LOADL at pc " + std::to_string(in.pc) + " reads pool entry " +
                                   std::to_string(x[1]) + " of " + std::to_string(irep.pool.size()));
        }
        const mrb::Pool &k = irep.pool[x[1]];
        if (k.kind == mrb::Pool::Kind::Float) {
          // a Float constant: its bits (IEEE 754 binary64) make the value. In the word layouts the boxed Float is made once,
          // into a zeroed static cell of the site (mrbbc_flt_lit), and copied from there afterwards.
          std::int64_t bits;
          std::memcpy(&bits, &k.f, sizeof bits);
          if (const std::uint64_t fw = g_flonum ? flonum_word_of(k.f) : 0; fw != 0) {
            // FLONUM: the Float is its word, known here
            const std::string d = c.fresh();
            c.line("(let " + d + " (ptr " + wty() + ") (offset " + c.reg(x[0]) + " 0))");
            c.line("(store " + wty() + " " + d + " " + wconst(static_cast<long long>(fw)) + ")");
            break;
          }
          if (word_layout()) {
            const std::string item = "mrbbc_fltlit" + std::to_string(sh.ivar_ics++);
            const int bytes = g_value_bytes;
            sh.data << "(global \"" << item << "\" (array " << bytes << " char) " << bytes << " " << bytes
                    << " (static) (init (zero 0 " << bytes << ")))\n";
            const std::string cell = "@\"" + item + "\"";
            const std::string w = wty(), v = c.fresh(), p = c.fresh(), have = c.fresh(), d = c.fresh();
            c.line("(let " + p + " (ptr " + w + ") (offset " + cell + " 0))");
            c.line("(let " + v + " " + w + " (load " + w + " " + p + "))");
            c.line("(let " + have + " bool (ne " + w + " " + v + " " + wconst(0) + "))");
            c.line("(if " + have + " (then");
            c.line("(let " + d + " (ptr " + w + ") (offset " + c.reg(x[0]) + " 0))");
            c.line(rc_count(v) + "(store " + w + " " + d + " " + v + ")");
            c.line(") (else (eval (call void &\"mrbbc_flt_lit\" " + c.reg(x[0]) + " " + cell + " (const long_long " +
                   num(bits) + ")))))");
          } else {
            c.line("(eval (call void &\"mrbbc_flt_new\" " + c.reg(x[0]) + " (const long_long " + num(bits) + ")))");
          }
          break;
        }
        std::int64_t value = k.i;
        if (k.kind == mrb::Pool::Kind::BigInt) {
          if (!bigint_value(k, value)) {
            // past 64 bits: the record (length, base, digits) is parsed at run time into a Bignum (mrbbc_bigint_lit)
            const std::string item = "mrbbc_bigint" + std::to_string(sh.serial++);
            add_data(sh, item, k.s);
            c.line("(eval (call void &\"mrbbc_bigint_lit\" " + c.reg(x[0]) + " @\"" + item + "\" (const long " +
                   num(static_cast<long long>(k.s.size())) + ")))");
            break;
          }
        } else if (k.kind != mrb::Pool::Kind::Int) {
          throw Refused("refused: LOADL of a string constant is not lowered yet (pc " + std::to_string(in.pc) + ")");
        }
        store_int_const(c, c.reg(x[0]), value);
        break;
      }
      case mrb::OP_RANGE_INC:
      case mrb::OP_RANGE_EXC: {
        const bool sliced = range_site(idx);
        if (sliced) {
          const std::string got = c.fresh(), none = c.fresh();
          range_got = c.fresh();
          c.line("(let " + got + " int (call int &\"mrbbc_slice_at\" " + c.reg(x[0] - 1) + " (const int " +
                 num(in.op == mrb::OP_RANGE_EXC ? 1 : 0) + ")))");
          c.line("(let " + range_got + " bool (ne int " + got + " (const int 0)))");
          c.line("(let " + none + " bool (eq int " + got + " (const int 0)))");
          c.line("(if " + none + " (then");
        }
        // ITER_RANGE_TEMP: the loop of the each two instructions on begins here, from the bounds; bounds it does not take
        // (not two Integers, or too many values) make the Range for that site's other path
        std::string temp_no;
        if (idx + 2 < insns.size()) {
          const auto ts = iter_sites.find(insns[idx + 2].pc);
          if (ts != iter_sites.end() && ts->second.range_temp && !sliced) {
            const std::string slot = "it" + std::to_string(ts->second.block_pc), argc = c.fresh();
            temp_no = c.fresh();
            c.line("(let " + argc + " long (call long &\"mrbbc_it_begin_range\" $\"" + slot + "\" " + c.reg(x[0]) + " " +
                   c.reg(x[0] + 1) + " " + c.reg(0) + " (const int " + num(in.op == mrb::OP_RANGE_EXC ? 1 : 0) + ")))");
            c.line("(let " + temp_no + " bool (eq long " + argc + " (const long 0)))");
            c.range_temp_argc[insns[idx + 2].pc + insns[idx + 2].len] = argc;
            c.line("(if " + temp_no + " (then");
          }
        }
        c.line("(eval (call void &\"mrbbc_range_new\" " + c.reg(x[0]) + " " + c.reg(x[0]) + " " + c.reg(x[0] + 1) +
               " (const int " + num(in.op == mrb::OP_RANGE_EXC ? 1 : 0) + ")))");
        if (!temp_no.empty()) c.line("))");
        if (sliced) c.line("))");
        break;
      }
      case mrb::OP_ARRAY:
      case mrb::OP_ARRAY2: {
        // R[a] = [R[a] .. R[a+b-1]] (ARRAY), [R[b] .. R[b+c-1]] (ARRAY2)
        const unsigned src = in.op == mrb::OP_ARRAY ? x[0] : x[1], n = in.op == mrb::OP_ARRAY ? x[1] : x[2];
        // A literal array that does not escape (ary_fuse) is never made. A builtin call's answer comes from the registers
        // (min, max and sum run the builtin's loop on them: mrbbc_vals_minmax, mrbbc_vals_sum), and the SEND does nothing.
        // A near GETIDX's constant index takes its register (or nil) here; a register index is mrbbc_vals_aref's, which
        // makes the array only for an index that is not an Integer. Both run before the index's instruction, which may
        // overwrite an item (R[a+1]) and still runs; the GETIDX does nothing. A far GETIDX's items are copied to a slot
        // of this function here, which the GETIDX's mrbbc_vals_aref reads.
        // a multi_ret method asked for its values: items 1 .. n-1 to the caller's registers after ret, item 0 in R[a]
        if (!oc.mret.empty() && idx + 1 < insns.size() &&
            (insns[idx + 1].op == mrb::OP_RETURN || insns[idx + 1].op == mrb::OP_RETURN_BLK) &&
            insns[idx + 1].args.at(0) == x[0] && n == multi_ret(sh, irep)) {
          const std::string on = c.fresh();
          c.line("(let " + on + " bool (ne long " + oc.mret + " (const long 0)))");
          c.line("(if " + on + " (then");
          for (unsigned i = 1; i < n; ++i) {
            const std::string p = c.fresh();
            c.line("(let " + p + " (ptr unsigned_char) (offset %0 " + num(kV() * i) + "))");
            c.line("(copy " + vsize() + " " + p + " " + c.reg(src + i) + ")");
          }
          if (src != x[0]) c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(src) + ")");
          c.line(") (else");
          lower_array(c, x[0], src, n);
          c.line("))");
          break;
        }
        // an argument of a self call that takes it as values (vargs_sites): the items to a slot, no array
        if (emit_vargs_array(c, vsites, idx, x[0], src)) break;
        if (AryOperand o = ary_operand(idx); o.op != AryOperand::kNone) {
          // ARY_OPERAND: nothing here; the operator right after reads the items in their registers, or the table
          if (ary_inc.strs_arr == idx) {
            o.strs = ary_inc.strs_item;
            o.frozen = ary_inc.strs_frozen;
            ary_inc.strs_arr = SIZE_MAX;
          }
          ary_opnds[insns[idx + 1].pc] = o;
          break;
        }
        // WORD_STORE: `s.bytesplice(at, 4, [v].pack("V"))`: the runtime stores the word, and the code goes past the bytesplice, or
        // it does nothing (mrbbc_str_store) and the Array and the String are made as anywhere
        if (const int size = word_store(idx); size != 0) {
          const std::string got = c.fresh(), some = c.fresh();
          std::string &done = piece.far[idx + 3];
          if (done.empty()) done = done_label(c);
          c.line("(let " + got + " int (call int &\"mrbbc_str_store\" " + c.reg(x[0] - 3) + " (const int " + num(size) + ")))");
          temp_answered(got, some, 0, done, piece_clear(idx + 3));
        }
        const AryFuse fuse = ary_fuse(idx);
        // (the STRINGs that were left out for this array were left out for a rule that now does not take it)
        if (ary_inc.strs_arr == idx && fuse.kind != AryFuse::kInc) throw std::runtime_error("internal: a table of literals with no reader");
        if (fuse.kind == AryFuse::kInc) {
          // ARY_INCLUDE: `[...].include?(x)` makes no array. The SEND's mrbbc_vals_include reads the items: the one item
          // in place (nothing between writes R[a]), several from a slot of this function they are copied to here, as what
          // sets the argument may overwrite them. A literal array of String literals (inc_strs) has no items: its packed
          // table stands for them.
          AryIncFar far;
          far.n = n;
          far.strs = ary_inc.strs_arr == idx;
          ary_inc.strs_arr = SIZE_MAX;
          sh.shadow.insert("include?");
          if (far.strs) {
            far.item = ary_inc.strs_item;
          } else if (n > 1 || src != x[0]) {
            far.item = "items" + c.uniq();
            c.add_slot(far.item, kV() * n);
            for (unsigned i = 0; i < n; ++i) {
              const std::string p = c.fresh();
              c.line("(let " + p + " (ptr unsigned_char) (offset $\"" + far.item + "\" " + num(kV() * i) + "))");
              c.line("(copy " + vsize() + " " + p + " " + c.reg(src + i) + ")");
            }
          }
          ary_inc.far[insns[fuse.at].pc] = far;
          break;
        }
        if (fuse.kind == AryFuse::kSend) {
          const std::string &mname = fuse.name;
          sh.shadow.insert(mname);
          if (mname == "min" || mname == "max") {
            std::string mm_done;
            if (n == 2 && num_short()) {
              mm_done = done_label(c);
              emit_minmax_short(c, c.reg(x[0]), c.reg(src), c.reg(src + 1), mname == "max", mm_done);
            }
            c.line("(eval (call void &\"mrbbc_vals_minmax\" " + c.reg(x[0]) + " " + c.reg(src) + " (const long " + num(n) +
                   ") (const int " + num(mname == "max" ? 1 : 0) + ")))");
            if (!mm_done.empty()) c.line("(label " + mm_done + ")");
          } else if (mname == "sum") {
            c.line("(eval (call void &\"mrbbc_vals_sum\" " + c.reg(x[0]) + " " + c.reg(src) + " (const long " + num(n) + ")))");
          } else if (mname == "first" || mname == "last") {
            const unsigned r = mname == "first" ? src : src + n - 1;
            if (r != x[0]) c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(r) + ")");
          } else if (mname == "empty?") {
            store_tag(c, c.reg(x[0]), kTagFalse);
          } else {
            store_int_const(c, c.reg(x[0]), n);
          }
          elided_pc = insns[fuse.at].pc;
          break;
        }
        if (fuse.kind == AryFuse::kNear) {
          if (fuse.konst) {
            const long long k = fuse.k < 0 ? fuse.k + n : fuse.k;
            if (k < 0 || k >= static_cast<long long>(n)) {
              store_tag(c, c.reg(x[0]), kTagNil);
            } else if (src + k != x[0]) {
              c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(src + static_cast<unsigned>(k)) + ")");
            }
          } else {
            c.line("(eval (call void &\"mrbbc_vals_aref\" " + c.reg(x[0]) + " " + c.reg(src) + " (const long " + num(n) +
                   ") " + c.reg(insns[idx + 1].args.at(1)) + "))");
          }
          elided_pc = insns[fuse.at].pc;
          break;
        }
        if (fuse.kind == AryFuse::kFar) {
          const std::string slot = "items" + c.uniq();
          c.add_slot(slot, kV() * n);
          for (unsigned i = 0; i < n; ++i) {
            const std::string p = c.fresh();
            c.line("(let " + p + " (ptr unsigned_char) (offset $\"" + slot + "\" " + num(kV() * i) + "))");
            c.line("(copy " + vsize() + " " + p + " " + c.reg(src + i) + ")");
          }
          far_getidx[insns[fuse.at].pc] = {slot, n};
          break;
        }
        lower_array(c, x[0], src, n);
        break;
      }
      case mrb::OP_ARYPUSH:
        // push R[a+1] .. R[a+b] onto the array in R[a]
        for (std::uint32_t i = 0; i < x[1]; ++i) {
          c.line("(eval (call void &\"mrbbc_ary_push\" " + c.reg(x[0]) + " " + c.reg(x[0] + 1 + i) + "))");
        }
        break;
      case mrb::OP_ARYCAT: {
        // R[a] = R[a] + splat(R[a+1]) (vm.c's ARYCAT): the splat itself when R[a] is nil (a splat of arguments, `f(*x)`).
        // When the next instruction is a send, __send__ or public_send of the program's own lookup with these as its
        // splat (`send(*DISPATCH[op])`, optcarrot's CPU per instruction), the call copies the elements out before any
        // code runs and nothing keeps the array, so an Array splatted alone is passed as it is (mrbbc_ary_cat_arg), not
        // copied.
        bool arg_only = false;
        if (x[0] > 0 && idx + 1 < insns.size()) {
          const mrb::Insn &nx = insns[idx + 1];
          // a self call only in a method or a block, where a send of these names is the builtin (self_builtin)
          const bool self_ok = nx.op == mrb::OP_SSEND && (kind == Kind::Method || kind == Kind::Block);
          if ((nx.op == mrb::OP_SEND || self_ok) && nx.args.size() >= 3 && nx.args[0] + 1 == x[0] && nx.args[2] == 15) {
            SendMode mode = SendMode::kDirect;
            const std::string nn = method_name(nx.args[1]);
            arg_only = send_family(nn, mode) && sh.defined.count(nn) == 0;
          }
        }
        std::string cat_done;
        if (arg_only && word_layout() && ary_index_inline() && !g_rc_counts && !g_rc_heap) {
          // ARYCAT_ARG_INLINE: mrbbc_ary_cat_arg's first case in place (R[a] nil, R[a+1] an Array: its word moves)
          cat_done = "\"ok" + c.fresh().substr(1) + "\"";
          const std::string w = load_word(c, c.reg(x[0])), isnil = c.fresh();
          int opened = 1;
          c.line("(let " + isnil + " bool (eq " + wty() + " " + w + " " + wconst(word_of_tag(kTagNil)) + "))");
          c.line("(if " + isnil + " (then");
          (void)open_if_ary(c, c.reg(x[0] + 1), opened);
          const std::string sw = load_word(c, c.reg(x[0] + 1)), dp = c.fresh();
          c.line("(let " + dp + " (ptr " + wty() + ") (offset " + c.reg(x[0]) + " 0))");
          c.line("(store " + wty() + " " + dp + " " + sw + ")");
          c.line("(goto " + cat_done + ")");
          close_ifs(c, opened);
        }
        c.line("(eval (call void &\"" + std::string(arg_only ? "mrbbc_ary_cat_arg" : "mrbbc_ary_cat") + "\" " +
               c.reg(x[0]) + " " + c.reg(x[0] + 1) + "))");
        if (!cat_done.empty()) c.line("(label " + cat_done + ")");
        break;
      }
      case mrb::OP_ARYSPLAT:
        // R[a] = splat(R[a]): an array as a copy, nil as [], another value as [value] (vm.c's mrb_ary_splat)
        c.line("(eval (call void &\"mrbbc_splat\" " + c.reg(x[0]) + " " + c.reg(x[0]) + "))");
        break;
      case mrb::OP_APOST: {
        // `a, *b, c = x` after the pre elements: R[a+1+k] = the k-th trailing element, then R[a] = the rest (vm.c's OP_APOST).
        // The elements are read from R[a] before it is replaced; B is the number of leading elements, C the trailing ones.
        const long pre = static_cast<long>(x[1]), post = static_cast<long>(x[2]);
        for (long k = 0; k < post; ++k) {
          c.line("(eval (call void &\"mrbbc_apost_elt\" " + c.reg(x[0] + 1 + static_cast<unsigned>(k)) + " " + c.reg(x[0]) +
                 " (const long " + std::to_string(pre) + ") (const long " + std::to_string(post) + ") (const long " +
                 std::to_string(k) + ")))");
        }
        c.line("(eval (call void &\"mrbbc_apost_rest\" " + c.reg(x[0]) + " " + c.reg(x[0]) + " (const long " +
               std::to_string(pre) + ") (const long " + std::to_string(post) + ")))");
        break;
      }
      case mrb::OP_AREF:
        // R[a] = R[b][c] as vm.c gives it (the destructuring `a, b = x`): an array's element c, and for a value that is not
        // an array, the value itself at c = 0 and nil otherwise; at a multi_ret site the value is R[b+c] already
        if (mret_arefs.count(in.pc) != 0) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(mret_arefs.at(in.pc)) + ")");
          break;
        }
        c.line("(eval (call void &\"mrbbc_aref\" " + c.reg(x[0]) + " " + c.reg(x[1]) + " (const long " + num(x[2]) + ")))");
        break;
      case mrb::OP_GETIDX:
      case mrb::OP_GETIDX0: {
        // R[a] = R[a][R[a+1]] (GETIDX), R[a] = R[b][0] (GETIDX0; the scratch register a+1 of the VM's fallback is not
        // needed by the runtime). An Array with an Integer index in range is read inline (emit_ary_get; see
        // ary_index_plain).
        const bool zero_idx = in.op == mrb::OP_GETIDX0;
        // CHR_LOCAL: the variable that takes the byte, or empty
        const std::string take = chrl.take.count(idx) != 0 ? chrl.var.at(chrl.take.at(idx)) : chrl.subject.count(idx) != 0 ? chrl.subject.at(idx) : std::string();
        if (!take.empty()) c.line("(set " + take + " (const int -1))");
        const bool fgive = fidx_site(idx);  // (Float items of Arrays: the pair first, as every path after it reads it)
        const Unboxed give = fgive ? unboxed_pair(c) : Unboxed{};
        ChrSite site = chr_site(idx);
        if (site.op != ChrSite::kNone) {
          site.var = c.fresh();
          c.line("(let " + site.var + " int (const int -1))");
        }
        // PACKED_ELEM: `array[i].member` with nothing between the two: the member's reader takes the record's address
        std::string pdone;
        if (!zero_idx && take.empty() && !fgive && site.op == ChrSite::kNone && c.elem_pc == SIZE_MAX && idx + 1 < insns.size() && region_at(insns[idx + 1].pc) == here &&
            insns[idx + 1].op == mrb::OP_SEND0 && insns[idx + 1].args[0] == x[0] && landing.count(insns[idx + 1].pc) == 0) {
          const std::string member = sym_at(irep, insns[idx + 1].args[1], insns[idx + 1].pc);
          const int m = enumerable_call(sh, member) ? -1 : packed_elem_reader(sh, member);
          if (m >= 0) {
            pdone = done_label(c);
            c.elem_pc = insns[idx + 1].pc;
            c.elem_m = m;
            c.elem_flag = c.fresh();
            c.elem_rec = c.fresh();
            c.line("(let " + c.elem_flag + " bool (const bool 0))");
            c.line("(let " + c.elem_rec + " (ptr unsigned_char) (offset " + c.reg(x[0]) + " 0))");
          }
        }
        // an item of a parameter its caller passed as values (vargs_body): the slot's, then past this code
        const std::string vdone = emit_vargs_getidx(c, sh, irep, in);
        // a far GETIDX of a literal array that is not made (ary_fuse) reads its items' slot
        if (!zero_idx) {
          const auto far = far_getidx.find(in.pc);
          if (far != far_getidx.end()) {
            c.line("(eval (call void &\"mrbbc_vals_aref\" " + c.reg(x[0]) + " $\"" + far->second.first + "\" (const long " +
                   num(far->second.second) + ") " + c.reg(x[0] + 1) + "))");
            break;
          }
        }
        std::string done;
        // (a Symbol loaded for this index is no Array's: the call alone, which compact_sends gives the Symbol)
        const bool sym_idx = !zero_idx && !fgive && idx > 0 && insns[idx - 1].op == mrb::OP_LOADSYM &&
                             insns[idx - 1].args[0] == x[0] + 1 && landing.count(in.pc) == 0;
        auto ary_item = [&]() {
          if (sym_idx || !ary_index_plain(sh, "[]")) return;
          done = done_label(c);
          emit_ary_get(c, sh, c.reg(x[0]), c.reg(zero_idx ? x[1] : x[0]), zero_idx ? std::string() : c.reg(x[0] + 1), 0, done,
                       fgive ? &give : nullptr, sh.fitems);
        };
        // Which is tried first: a character that is compared or kept as a byte is a scanner's `s[i]` more often than an Array's
        // item, but not at a constant index or compared with a longer literal (`node[0] == "let"`).
        long long at_const = 0;
        const bool const_idx = zero_idx || (idx > 0 && landing.count(in.pc) == 0 && loadi_value(insns[idx - 1], at_const) &&
                                            insns[idx - 1].args.at(0) == x[0] + 1);
        const bool str_first = !const_idx && (!take.empty() || site.op == ChrSite::kInclude ||
                                              (site.op != ChrSite::kNone && site.lit.size() == 1));
        if (!str_first) ary_item();
        if (!pdone.empty()) emit_packed_elem(c, sh, c.elem_m, x[0], pdone);
        if (site.op != ChrSite::kNone) {
          const std::string none = c.fresh();
          const std::string byte = emit_chr_at(c, c.reg(zero_idx ? x[1] : x[0]), zero_idx ? std::string() : c.reg(x[0] + 1), false);
          c.line("(set " + site.var + " " + byte + ")");
          c.line("(let " + none + " bool (eq int " + site.var + " (const int -1)))");
          c.line("(if " + none + " (then");
        }
        if (!take.empty()) {
          const std::string has = c.fresh();
          const std::string got = emit_chr_at(c, c.reg(zero_idx ? x[1] : x[0]), zero_idx ? std::string() : c.reg(x[0] + 1), true);
          c.line("(set " + take + " " + got + ")");
          c.line("(let " + has + " bool (ne int " + got + " (const int -1)))");
          c.line("(if " + has + " (then");
          store_tag(c, c.reg(x[0]), kTagTrue);
          c.line(") (else");
        }
        if (str_first) ary_item();
        if (zero_idx) c.line("(eval (call void &\"mrbbc_getidx0\" " + c.reg(x[0]) + " " + c.reg(x[1]) + "))");
        else c.line("(eval (call void &\"mrbbc_getidx_at\" " + c.reg(x[0]) + "))");
        if (!take.empty()) c.line("))");
        if (site.op != ChrSite::kNone) {
          c.line("))");
          chr = site;
        }
        if (!done.empty()) c.line("(label " + done + ")");
        if (!vdone.empty()) c.line("(label " + vdone + ")");
        if (!pdone.empty()) c.line("(label " + pdone + ")");
        if (fgive) unboxed[x[0]] = give;
        break;
      }
      case mrb::OP_SETIDX: {
        // R[a][R[a+1]] = R[a+2]; the value of the assignment is left in R[a] (vm.c). An Array that is not frozen with an
        // Integer index in range is written inline (emit_ary_set; see ary_index_plain).
        std::string done;
        if (const auto fu = unboxed.find(x[0] + 2); fu != unboxed.end()) {  // (Float items of Arrays: fset_at)
          done = done_label(c);
          emit_ary_set_flt(c, c.reg(x[0]), c.reg(x[0] + 1), c.reg(x[0] + 2), fu->second, done);
          unboxed.erase(fu);
        }
        if (ary_index_plain(sh, "[]=") && !g_compact) {
          if (done.empty()) done = done_label(c);
          emit_ary_set(c, sh, c.reg(x[0]), c.reg(x[0] + 1), c.reg(x[0] + 2), done);
        }
        c.line("(eval (call void &\"mrbbc_setidx\" " + c.reg(x[0]) + " " + c.reg(x[0] + 1) + " " + c.reg(x[0] + 2) +
               "))");
        if (!done.empty()) c.line("(label " + done + ")");
        c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(x[0] + 2) + ")");
        break;
      }
      case mrb::OP_ALIAS: {
        // a block of no method (`prepended do ... end`, a class_eval of a class the program does not define) aliases where its
        // defs go: self's methods when self is a class or a module at run time, Object's otherwise; an instance_eval block
        // among the receiver's singleton methods
        const bool loose_block = kind == Kind::Block && sh.class_blocks.count(&irep) == 0 && sh.block_method.count(&irep) == 0;
        if (kind != Kind::Main && kind != Kind::Class && !loose_block &&
            !(kind == Kind::Block && sh.class_blocks.count(&irep) != 0))
          throw Refused("refused: ALIAS outside a class body or the main program (pc " + std::to_string(in.pc) + ")");
        const std::string name = sym_at(irep, x[0], in.pc), old = sym_at(irep, x[1], in.pc);
        if ((!plain_symbol(name) && !operator_symbol(name)) || (!plain_symbol(old) && !operator_symbol(old)))
          throw Refused("refused: ALIAS of a name that is not plain or an operator (pc " + std::to_string(in.pc) + ")");
        // in a `class << obj` body (self is obj): an alias among obj's singleton methods
        const bool singleton_alias = sh.sclass_bodies.count(&irep) != 0 || (loose_block && sh.instance_blocks.count(&irep) != 0);
        const char *fn = singleton_alias ? "mrbbc_alias_singleton" : "mrbbc_alias";
        const std::string old_sym = sym_cstr(sh, old), name_sym = sym_cstr(sh, name);  // (in this order: EVAL_ORDER)
        c.line("(eval (call void &\"" + std::string(fn) + "\" " + c.reg(0) + " " + name_sym + " " + old_sym + "))");
        break;
      }
      case mrb::OP_UNDEF: {
        // (a block of no method, as ALIAS's: self's method when self is a class at run time)
        const bool loose_block = kind == Kind::Block && sh.class_blocks.count(&irep) == 0 && sh.block_method.count(&irep) == 0;
        if (kind != Kind::Main && kind != Kind::Class && kind != Kind::Block)
          throw Refused("refused: UNDEF outside a class body or the main program (pc " + std::to_string(in.pc) + ")");
        const std::string name = sym_at(irep, x[0], in.pc);
        const int singleton = sh.sclass_bodies.count(&irep) != 0 || (loose_block && sh.instance_blocks.count(&irep) != 0) ? 1 : 0;
        c.line("(eval (call void &\"mrbbc_undef\" " + c.reg(0) + " " + sym_cstr(sh, name) + " (const int " +
               num(singleton) + ")))");
        break;
      }
      case mrb::OP_METHOD:
        // the body of a wide def (wide_def): the DEF after it defines it, and R[a] is not read past that DEF
        if (wide_def(insns, idx) == nullptr) {
          throw Refused("refused: opcode METHOD other than a def's is not lowered yet (pc " + std::to_string(in.pc) + ")");
        }
        break;
      case mrb::OP_DEF:
      case mrb::OP_TDEF:
      case mrb::OP_SDEF: {
        // R[a] = the symbol of the method Syms[b], defined as the body of child c on the target class (Object here, the
        // only class a program of this subset defines methods on); the body is a function of its own (mrb_m<number>).
        // DEF is the second half of a wide def (TCLASS a; METHOD a+1 c; DEF a b), whose c is the METHOD's. SDEF defines
        // it on the singleton class of R[a] (a class or an ordinary object; mrbbc_def_singleton raises TypeError for another
        // receiver).
        if (idx < def_run_end) break;  // a def of the run an earlier TDEF's table call defined (def_run)
        std::uint32_t child = 0;
        bool singleton = in.op == mrb::OP_SDEF;
        if (in.op == mrb::OP_TDEF || in.op == mrb::OP_SDEF) {
          child = x[2];
        } else {
          const std::size_t m = before(insns, idx);  // the METHOD
          if (m == insns.size() || wide_def(insns, m) != &in) {
            throw Refused("refused: opcode DEF other than a def's is not lowered yet (pc " + std::to_string(in.pc) + ")");
          }
          child = insns[m].args[1];
          singleton = wide_sdef(insns, m);  // SCLASS a; METHOD a+1 c; DEF a sym is SDEF a sym c
        }
        const mrb::Irep &body = child_at(irep, child, in.pc);
        const std::string name = method_name(x[1]);
        // a def goes to Object at the top level, and to the class body's own class (self) in a class body
        // in a class block (Shared::class_blocks) a def goes to the new class, self (mrbbc_def_in_block); `def obj.m` defines a
        // singleton method of obj anywhere
        const bool class_block = kind == Kind::Block && sh.class_blocks.count(&irep) != 0;
        unsigned sdef_recv = x[0];
        // in the literal block of instance_eval or instance_exec a def is a singleton method of self (the receiver)
        const auto ib = sh.instance_blocks.find(&irep);
        if (kind == Kind::Block && !singleton && !class_block && ib != sh.instance_blocks.end() &&
            sh.defined.count(ib->second) == 0) {
          singleton = true;
          sdef_recv = 0;
        }
        const bool block_def = kind == Kind::Block && !singleton;
        // (a block of no method: a self that is neither a class nor main came from an instance_exec, and the def is its own)
        const bool outer_block = block_def && sh.block_method.count(&irep) == 0;
        if (kind != Kind::Main && kind != Kind::Class && !singleton && !block_def)
          refuse_method(name, "is defined in a method or a block (not lowered yet)");
        if (!plain_symbol(name) && !operator_symbol(name)) refuse_method(name, "has a name that is not plain (not lowered yet)");
        Params bp;
        if (!body_params(body, bp) || !block_param_unread(body, bp, true)) refuse_method(name, "has a block parameter (&b) (not lowered yet)");
        // the counts of vm.c's check: the required and post parameters at least, and the rest's -1 or the most (the
        // required, optional and post ones); the flags: bit 0 says the method takes keyword arguments, bit 1 that it has
        // only required parameters (vm.c's ENTER fast path, see fast_params)
        const int flags = static_cast<int>(bp.kd) | (fast_params(bp) ? 2 : 0);
        // A TDEF and those that follow with the same a and the same target, and no jump, handler or region boundary between
        // them, are defined by one mrbbc_def_table call (how: 0 a class body's def, 1 a `class << self` body's, 2 a top-level
        // one, 3 a class block's); only the last one's symbol is stored, as R[a] is written by each. A wide def (METHOD;
        // DEF, past 255 symbols) is a table of its own
        const bool sdef_run = in.op == mrb::OP_SDEF && idx > 0 && self_copy(insns[idx - 1], x[0]);
        if ((!singleton && in.op != mrb::OP_SDEF) || sdef_run) {
          // 4: `def self.name` (mrbbc_def_singleton on self, which the MOVE before each SDEF copies to R[a])
          const int how = sdef_run ? 4 : block_def ? (outer_block ? 5 : 3) : sh.sclass_bodies.count(&irep) != 0 ? 1 : kind == Kind::Class ? 0 : 2;
          std::vector<DefRow> rows{{name, number_of(sh.method_ids, body, "method"), bp.req + bp.post,
                                    bp.rest != 0 ? -1L : bp.len(), flags}};
          const std::size_t j = in.op == mrb::OP_TDEF || sdef_run ? def_run(idx, rows) : idx + 1;
          // a single def too: the runtime keeps a table's rows in static data (a run node, not a method entry per def)
          if (def_row_fits(rows[0])) {
            c.line(def_rows_call(c, sh, how, rows, how == 4 ? c.reg(0) : std::string("$\"visibility\"")));
            for (const DefRow &row : rows) {
              if (g_private_names && how != 4 && c.vis_guess != 0) sym_str_arg(sh, row.name);  // (a private call's NoMethodError names the method)
              else if (g_sym_ids) sym_arg(sh, row.name);                    // (its row names it by index)
            }
            if (!def_value_dead(insns, j, x[0], irep.nlocals))
              c.line("(eval (call void &\"" + sym_str_fn("mrbbc_sym") + "\" " + c.reg(x[0]) + " " + sym_str_arg(sh, rows.back().name) + "))");
            def_run_end = j;
            break;
          }
        }
        const std::string id = "(const int " + num(number_of(sh.method_ids, body, "method")) + ") (const long " +
                               num(bp.req + bp.post) + ") (const long " + (bp.rest != 0 ? std::string("-1") : num(bp.len())) +
                               ") (const int " + num(flags) + ")";
        if (singleton) {
          c.line("(eval (call void &\"mrbbc_def_singleton\" " + c.reg(sdef_recv) + " " + sym_cstr(sh, name) + " " + id + "))");
        } else if (class_block || block_def) {
          c.line("(eval (call void &\"mrbbc_def_in_block\" " + c.reg(0) + " " + sym_cstr(sh, name) + " " +
                 (outer_block ? id.substr(0, id.rfind(' ')) + " " + num(flags | 4) + ")" : id) + " $\"visibility\"))");
        } else if (sh.sclass_bodies.count(&irep) != 0) {
          // a def in a `class << self` body: a singleton method of self (R0), public or private as the body's visibility says
          c.line("(eval (call void &\"mrbbc_def_singleton_mode\" " + c.reg(0) + " " + sym_cstr(sh, name) + " " + id +
                 " $\"visibility\"))");
        } else if (kind == Kind::Class) {
          c.line("(eval (call void &\"" + sym_str_fn("mrbbc_def_in_mode") + "\" " + c.reg(0) + " " + sym_str_arg(sh, name) + " " + id + " $\"visibility\"))");
        } else {
          c.line("(eval (call void &\"mrbbc_def_mode\" " + sym_cstr(sh, name) + " " + id + " $\"visibility\"))");
        }
        if (!def_value_dead(insns, idx + 1, x[0], irep.nlocals))
          c.line("(eval (call void &\"" + sym_str_fn("mrbbc_sym") + "\" " + c.reg(x[0]) + " " + sym_str_arg(sh, name) + "))");
        break;
      }
      case mrb::OP_LAMBDA:
      case mrb::OP_BLOCK: {
        if (iter_blocks.count(in.pc) != 0) break;  // made by its iter_inline site (emit_iter_closure)
        if (sh.static_dm_blocks.count({&irep, in.pc}) != 0) break;  // the body of a static define_method: a def, no closure
        if (in.op == mrb::OP_BLOCK && pblk_block(c, in.pc, x[0])) break;  // a record of this frame (pblk_sites)
        // R[a] = a lambda or a block made from child b: the closure is a slot of this frame (mrbbc_block fills it: the block's number,
        // a copy of R(0), and the frame), and the value is its address with the BLK tag
        const mrb::Irep &body = child_at(irep, x[1], in.pc);
        // a site whose last Proc is dead when it runs again (clo_reuse_sites): the closure is remade in place
        if (clo_reuse.count(in.pc) != 0) c.line("(eval (call void &\"mrbbc_clo_recycle\" $\"clo" + std::to_string(in.pc) + "\"))");
        // a lambda with no read of its creator's locals, block or RETURN_BLK, and no catch table or keyword/block parameters is a
        // strict closure with no frame of its creator (mrbbc_lambda: arity checked, its return leaves the lambda)
        if (in.op == mrb::OP_LAMBDA && lambda_is_strict(body)) {
          const std::string clo = "clo" + std::to_string(in.pc);
          c.add_slot(clo, kV());
          Params lp;
          body_params(body, lp);
          const long min = lp.req + lp.post, max = lp.rest != 0 ? -1 : lp.len();
          c.line("(eval (call void &\"mrbbc_lambda\" " + c.reg(x[0]) + " $\"" + clo + "\" (const long " +
                 num(number_of(sh.block_ids, body, "block")) + ") " + c.reg(0) + " (const long " + num(min) + ") (const long " +
                 num(max) + ")))");
          break;
        }
        // any other lambda is a block made here, with the lambda's arity (mrbbc_lambda_arity, after the closure is made) and
        // its parameters bound as a method's (no splat of one Array argument: the prologue's strict bind). A return or a break
        // in its own body leaves the lambda (the RETURN_BLK and BREAK cases); a return in a block within it is refused.
        Params lam_params;
        const bool lam_arity = in.op == mrb::OP_LAMBDA && body_params(body, lam_params);
        if (in.op == mrb::OP_LAMBDA) {
          for (const mrb::Insn &b : decode_lowered(body)) {
            // OP_RETURN with b == 0 is the body's final value (every body ends with one); any other return kind is explicit
            const bool explicit_return = b.op == mrb::OP_RETURN && b.args.size() > 1 && b.args[1] != 0;
            if (explicit_return)
              throw Refused("refused: a lambda with return or break is not lowered yet (pc " + std::to_string(in.pc) + ")");
          }
        }
        const std::string clo = "clo" + std::to_string(in.pc);
        c.add_slot(clo, kV());  // unused by the runtime, which makes the closure (Clo) on the heap
        if (sh.depth.at(&body) > g_max_depth) {
          throw Refused("refused: a block nested more than " + std::to_string(g_max_depth) + " levels is not lowered yet (pc " +
                        std::to_string(in.pc) + ")");
        }
        // the home of the block: this frame for a method or the main program, the block's own home for a block
        const std::string home = kind == Kind::Block ? "%4" : "$\"frame\"";
        const std::string self_op = c.reg(0);
        if (kind == Kind::Block) {
          // a block made by a block: the new block's level 1 is this block's creator (%3), and its disp is that and this
          // block's disp (%5, of depth-1 entries; see mrbbc_block_nested)
          c.line("(eval (call void &\"mrbbc_block_nested\" " + c.reg(x[0]) + " $\"" + clo + "\" (const long " +
                 num(number_of(sh.block_ids, body, "block")) + ") " + self_op + " $\"frame\" " + home + " %3 %5 (const long " +
                 num(sh.depth.at(&irep) - 1) + ")))");
          if (c.owns) c.line("(eval (call void &\"mrbbc_clo_own_nested\" " + c.reg(x[0]) + " (const long " + num(sh.depth.at(&irep) - 1) + ")))");
        } else {
          c.line("(eval (call void &\"mrbbc_block\" " + c.reg(x[0]) + " $\"" + clo + "\" (const long " +
                 num(number_of(sh.block_ids, body, "block")) + ") " + self_op + " $\"frame\" " + home + "))");
          if (c.owns) c.line("(eval (call void &\"mrbbc_clo_own_top\" " + c.reg(x[0]) + "))");
        }
        if (lam_arity) {
          const long min = lam_params.req + lam_params.post, max = lam_params.rest != 0 ? -1 : lam_params.len();
          c.line("(eval (call void &\"mrbbc_lambda_arity\" " + c.reg(x[0]) + " (const long " + num(min) + ") (const long " +
                 num(max) + ") (const long " + num(lam_params.kd) + ")))");
        }
        break;
      }
      case mrb::OP_HASH: {
        // R[a] = a new hash of the b pairs R[a], R[a+1], ... (key, value); built in a slot first, as R[a] is the first key
        const std::string h = "hash" + std::to_string(in.pc);
        c.add_slot(h, kV());
        if (x[1] != 0) c.reg(x[0] + 2 * x[1] - 1);  // (checks the last register is in the frame)
        c.line("(eval (call void &\"mrbbc_hash_lit\" " + c.reg(x[0]) + " $\"" + h + "\" " + c.reg(x[0]) + " (const long " +
               num(x[1]) + ")))");
        break;
      }
      case mrb::OP_HASHADD:
        // R[a] gets the b pairs R[a+1], R[a+2], ... (vm.c's HASHADD: a hash made by HASH or HASHCAT, set key by key)
        for (std::uint32_t i = 0; i < x[1]; ++i) {
          c.line("(eval (call void &\"mrbbc_hash_set\" " + c.reg(x[0]) + " " + c.reg(x[0] + 1 + 2 * i) + " " +
                 c.reg(x[0] + 2 + 2 * i) + "))");
        }
        break;
      case mrb::OP_HASHCAT:
        // R[a] takes the pairs of R[a+1], a hash or an object with to_hash (vm.c's mrb_hash_merge of the splat `**h`; nil and
        // any other value raise TypeError)
        c.line("(eval (call void &\"mrbbc_hash_cat\" " + c.reg(x[0]) + " " + c.reg(x[0] + 1) + "))");
        break;
      case mrb::OP_KEY_P:
      case mrb::OP_KARG: {
        // KEY_P a b: R[a] = whether the keyword hash has the key Syms[b]; KARG a b: R[a] = the key's value, removed from the
        // hash (ArgumentError "missing keyword" when it has none). The hash is R(len+1) of this body.
        if (c.kdict == 0) throw std::runtime_error("malformed: " + std::string(in.name) + " in a body with no keyword parameters");
        const std::string fn = in.op == mrb::OP_KEY_P ? "mrbbc_key_p" : "mrbbc_karg";
        if (in.op == mrb::OP_KARG && (kind == Kind::Method || kind == Kind::Block)) {
          // REQ_KW: a required keyword with others after it names its body (reqkw_table's key), so that a missing one is
          // reported with every other missing one, as CRuby's
          const std::vector<std::string> req = required_keywords(irep);
          const auto at = std::find(req.begin(), req.end(), sym_at(irep, x[1], in.pc));
          const auto &ids = kind == Kind::Method ? sh.method_ids : sh.block_ids;
          if (at != req.end() && at + 1 != req.end() && ids.count(&irep) != 0) {
            c.line("(eval (call void &\"mrbbc_karg_req\" " + c.reg(x[0]) + " " + c.reg(c.kdict) + " @\"" +
                   symbol_data(sh, sym_at(irep, x[1], in.pc)) + "\" (const long " +
                   num(2 * ids.at(&irep) + (kind == Kind::Block ? 1 : 0)) + ")))");
            break;
          }
        }
        c.line("(eval (call void &\"" + fn + "\" " + c.reg(x[0]) + " " + c.reg(c.kdict) + " @\"" +
               symbol_data(sh, sym_at(irep, x[1], in.pc)) + "\"))");
        break;
      }
      case mrb::OP_MATCHERR:
        // a case/in with no else: NoMatchingPatternError unless R[a] (the match) is truthy (vm.c's MATCHERR)
        c.line("(eval (call void &\"mrbbc_matcherr\" " + c.reg(in.args[0]) + "))");
        break;
      case mrb::OP_KEYEND:
        // ArgumentError "unknown keyword" for a key the call gave and the body did not take (vm.c's KEYEND)
        if (c.kdict == 0) throw std::runtime_error("malformed: KEYEND in a body with no keyword parameters");
        c.line("(eval (call void &\"" + std::string(nokey_body(irep) ? "mrbbc_nokey" : "mrbbc_keyend") + "\" " + c.reg(c.kdict) + "))");
        break;
      case mrb::OP_BLKPUSH: {
        // R[a] = the block of this method (vm.c: a nil block is "unexpected yield"); the method's own block (level 0) is %2.
        // In a block made directly by a method (level 1) or by a block of one (level 2), the method's block is its register
        // R(block_slot) in the method's frame (%3 or %4, the home, where the method's ENTER copied it). vm.c's operand b
        // gives that register as m1, r, m2 and kd (the method's parameters): it must be the method's block slot.
        const unsigned lv = x[1] & 0xf;
        if (kind == Kind::Method && lv == 0 && pblk_push(c, x[0])) break;  // (a second entry's block is a record, pblk_push)
        if (kind == Kind::Method && lv == 0) {
          c.line("(eval (call void &\"mrbbc_blk_load\" " + c.reg(x[0]) + " %2))");
          break;
        }
        const bool level1 = kind == Kind::Block && lv == 1 && sh.depth.at(&irep) == 1 && sh.method_blocks.count(&irep) != 0;
        // (a block at any depth n >= 2 under the method reads it at level n: the home, %4, is the method's frame there too)
        const bool level2 = kind == Kind::Block && lv >= 2 && static_cast<int>(lv) == sh.depth.at(&irep) &&
                            sh.block_method.count(&irep) != 0 && sh.frame_owner.at(&irep) == sh.block_method.at(&irep);
        if (!level1 && !level2) {
          throw Refused("refused: BLKPUSH of a block other than the method's own is not lowered yet (pc " +
                        std::to_string(in.pc) + ")");
        }
        const mrb::Irep *method = sh.block_method.at(&irep);
        const long slot = params_of(*method).block_slot();
        const long m1 = (x[1] >> 11) & 0x3f, r = (x[1] >> 10) & 0x1, m2 = (x[1] >> 5) & 0x1f, kd = (x[1] >> 4) & 0x1;
        if (m1 + r + m2 + kd + 1 != slot) {
          throw Refused("refused: BLKPUSH of a block of another method is not lowered yet (pc " + std::to_string(in.pc) + ")");
        }
        const std::string p = c.fresh();
        c.line("(let " + p + " (ptr unsigned_char) (offset " + (level1 ? "%3" : "%4") + " " + num(kV() * slot) + "))");
        c.line("(eval (call void &\"mrbbc_blk_load\" " + c.reg(x[0]) + " " + p + "))");
        break;
      }
      case mrb::OP_BLKCALL: {
        // R[a] = R[a].call(R[a+1] .. R[a+b]): the block's number picks the function, as a self call's method does
        const unsigned n = x[1];
        if (pblk_direct(c, in.pc, x[0], n, false)) break;  // a second entry's yield calls its site's block (pblk_direct)
        const std::string argv = "argv" + std::to_string(in.pc);
        c.add_slot(argv, kV() * (static_cast<std::size_t>(n) + 1));
        for (unsigned i = 1; i <= n; ++i) {
          std::string p = c.fresh();
          c.line("(let " + p + " (ptr unsigned_char) (offset $\"" + argv + "\" " + num(kV() * i) + "))");
          c.line("(copy " + vsize() + " " + p + " " + c.reg(x[0] + i) + ")");
        }
        c.line("(eval (call void &\"mrbbc_yield\" " + c.reg(x[0]) + " " + c.reg(x[0]) + " $\"" + argv +
               "\" (const long " + num(n) + ")))");
        emit_unwind_check(c);
        break;
      }
      case mrb::OP_GETUPVAR:
      case mrb::OP_SETUPVAR: {
        if (pvf_upvar(c, idx)) break;  // (Float upvars)
        // GETUPVAR a b c: R[a] = the register b of the frame c levels out; SETUPVAR: the other way. Level 0 is the frame
        // the block was made in (%3); a deeper level would need the frame's own link, which is not lowered yet.
        // The block that a `super` in a block passes when it is given none: codegen.c reads the method's block slot one level too
        // far out (level = depth), where vm.c finds nil. CRuby passes the method's block, as this does.
        if (kind == Kind::Block && in.op == mrb::OP_GETUPVAR && static_cast<int>(x[2]) == sh.depth.at(&irep) &&
            sh.block_method.count(&irep) != 0 &&
            static_cast<long>(x[1]) == params_of(*sh.block_method.at(&irep)).block_slot()) {
          if (x[2] > 1 && sh.frame_owner.at(&irep) != sh.block_method.at(&irep)) {
            throw Refused("refused: super in a block of a frame other than its method's is not lowered yet (pc " +
                          std::to_string(in.pc) + ")");
          }
          const std::string p = c.fresh();
          c.line("(let " + p + " (ptr unsigned_char) (offset " + (x[2] == 1 ? "%3" : "%4") + " " +
                 num(kV() * static_cast<long long>(x[1])) + "))");
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + p + ")");
          break;
        }
        if (kind == Kind::Block && sh.depth.at(&irep) == 2 && x[2] == 1) {
          const mrb::Irep *owner = sh.frame_owner.at(&irep);
          if (x[1] >= owner->nlocals) {
            throw Refused("refused: " + std::string(in.name) + " of a register past the locals of the frame it reads is not lowered yet (pc " +
                          std::to_string(in.pc) + ")");
          }
          std::string p = c.fresh();
          c.line("(let " + p + " (ptr unsigned_char) (offset %4 " + num(kV() * static_cast<long long>(x[1])) + "))");
          if (in.op == mrb::OP_GETUPVAR) c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + p + ")");
          else c.line("(copy " + vsize() + " " + p + " " + c.reg(x[0]) + ")");
          break;
        }
        // A block nested three or more deep reads level L >= 1 from its closure's frames: disp[L-1] is the frame of the L-th
        // scope out (mrbbc_upframe, see mrbbc_block_nested). The register must be one of that body's locals.
        if (kind == Kind::Block && sh.depth.at(&irep) >= 3 && x[2] >= 1) {
          if (x[2] > static_cast<unsigned>(sh.depth.at(&irep)) - 1u) {
            throw std::runtime_error("malformed: " + std::string(in.name) + " at pc " + std::to_string(in.pc) + " past the outermost scope");
          }
          const mrb::Irep *owner = upvar_body(sh, irep, x[2]);
          if (x[1] >= owner->nlocals) {
            throw Refused("refused: " + std::string(in.name) + " of a register past the locals of the frame it reads is not lowered yet (pc " +
                          std::to_string(in.pc) + ")");
          }
          const std::string fp = c.fresh(), p = c.fresh();
          c.line("(let " + fp + " (ptr unsigned_char) (call (ptr unsigned_char) &\"mrbbc_upframe\" %5 (const long " +
                 num(static_cast<long long>(x[2]) - 1) + ")))");
          c.line("(let " + p + " (ptr unsigned_char) (offset " + fp + " " + num(kV() * static_cast<long long>(x[1])) + "))");
          if (in.op == mrb::OP_GETUPVAR) c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + p + ")");
          else c.line("(copy " + vsize() + " " + p + " " + c.reg(x[0]) + ")");
          break;
        }
        if (kind != Kind::Block || x[2] != 0) {
          throw Refused("refused: " + std::string(in.name) + " of a level other than the block's own frame is not lowered yet (pc " +
                        std::to_string(in.pc) + ")");
        }
        std::string p = c.fresh();
        c.line("(let " + p + " (ptr unsigned_char) (offset %3 " + num(kV() * static_cast<long long>(x[1])) + "))");
        if (in.op == mrb::OP_GETUPVAR) c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + p + ")");
        else c.line("(copy " + vsize() + " " + p + " " + c.reg(x[0]) + ")");
        break;
      }
      case mrb::OP_ARGARY: {
        // ARGARY a b: the arguments of a zsuper (`super` with no arguments), as vm.c builds them: R[a] = the array of the
        // parameters, R[a+1] = the keyword hash when the method has keyword parameters (kd), and then the block. m1 counts
        // the required and the optional parameters (codegen puts both in it), r is the rest and m2 the post parameters: the
        // array is the m1 values, the elements of the rest (when it holds an array), then the m2 values. The values are the
        // parameters' current values: in a method, its registers 1..; in a block that a method makes directly (level 1, the
        // method's frame is %3) or a deeper one (level 2 and on, the home %4), the method's registers, which the block
        // shares. The keyword hash and the block are the method's R(len+1) and R(len+2) (R(len+1), the block, without
        // keywords), where its prologue leaves them.
        const unsigned m1 = (x[1] >> 11) & 0x3f, r = (x[1] >> 10) & 1, m2 = (x[1] >> 5) & 0x1f, kd = (x[1] >> 4) & 1,
                       lv = x[1] & 0xf;
        // a zsuper in a define_method body (or a block in it) is CRuby's RuntimeError, raised where the arguments are made
        if (dm_body != nullptr) {
          c.line("(eval (call void &\"mrbbc_dm_zsuper\"))");
          break;
        }
        if (kind != Kind::Method && (kind != Kind::Block || sh.block_method.count(&irep) == 0)) {
          // outside a method: vm.c's ARGARY raises like SUPER does, at run time
          c.line("(eval (call void &\"mrbbc_no_super\"))");
          break;
        }
        const bool in_method = kind == Kind::Method && lv == 0;
        const bool in_block = kind == Kind::Block && lv == 1 && sh.depth.at(&irep) == 1 && sh.method_blocks.count(&irep) != 0;
        const bool in_block2 = kind == Kind::Block && lv >= 2 && static_cast<int>(lv) == sh.depth.at(&irep) &&
                               sh.frame_owner.at(&irep) == sh.block_method.at(&irep);
        // the counts must be the method's parameters
        const bool plain = in_method || in_block || in_block2;
        const Params mp = plain ? params_of(in_method ? irep : *sh.block_method.at(&irep)) : Params();
        if (!plain || static_cast<long>(m1) != mp.req + mp.opt || static_cast<long>(r) != (mp.rest != 0 ? 1 : 0) ||
            static_cast<long>(m2) != mp.post || static_cast<long>(kd) != (mp.kd != 0 ? 1 : 0)) {
          throw Refused("refused: ARGARY other than the parameters of a method (or of a block that a method makes) is not "
                        "lowered yet (pc " + std::to_string(in.pc) + ")");
        }
        // the register i of the method whose parameters are read
        auto param = [&](unsigned i) -> std::string {
          if (in_method) return c.reg(i);
          std::string p = c.fresh();
          c.line("(let " + p + " (ptr unsigned_char) (offset " + (in_block ? "%3" : "%4") + " " +
                 num(kV() * static_cast<long long>(i)) + "))");
          return p;
        };
        c.line("(eval (call void &\"mrbbc_ary_new\" " + c.reg(x[0]) + " (const long " + num(m1 + m2) + ")))");
        for (unsigned i = 1; i <= m1; ++i) {
          c.line("(eval (call void &\"mrbbc_ary_push\" " + c.reg(x[0]) + " " + param(i) + "))");
        }
        if (r != 0) {
          // the rest's elements (vm.c copies them only when it holds an array)
          c.line("(eval (call void &\"mrbbc_ary_cat_array\" " + c.reg(x[0]) + " " + param(m1 + 1) + "))");
        }
        for (unsigned i = 0; i < m2; ++i) {
          c.line("(eval (call void &\"mrbbc_ary_push\" " + c.reg(x[0]) + " " + param(m1 + r + 1 + i) + "))");
        }
        const unsigned after = m1 + r + m2 + 1;  // the keyword hash, or the block
        const std::vector<mrb::Insn> kargs = kd != 0 ? named_keywords(in_method ? irep : *sh.block_method.at(&irep))
                                                     : std::vector<mrb::Insn>();
        if (kargs.empty()) {
          c.line("(copy " + vsize() + " " + c.reg(x[0] + 1) + " " + param(after) + ")");
        } else {
          // the named keywords' current values, after what the `**` parameter holds (codegen.c passes the `**` hash alone, or
          // the values the keywords had at the entry). R[a+2] holds each key until the block is put there.
          const std::string h = c.reg(x[0] + 1), key = c.reg(x[0] + 2);
          c.line("(eval (call void &\"mrbbc_hash_new\" " + h + " (const long " + num(static_cast<long long>(kargs.size())) + ")))");
          if (mp.kdict) c.line("(eval (call void &\"mrbbc_hash_cat\" " + h + " " + param(after) + "))");
          const mrb::Irep &method = in_method ? irep : *sh.block_method.at(&irep);
          for (const mrb::Insn &k : kargs) {
            emit_symbol(c, sh, key, sym_at(method, k.args[1], k.pc));
            c.line("(eval (call void &\"mrbbc_hash_set\" " + h + " " + key + " " + param(k.args[0]) + "))");
          }
        }
        if (kd != 0) c.line("(copy " + vsize() + " " + c.reg(x[0] + 2) + " " + param(after + 1) + ")");
        break;
      }
      case mrb::OP_SUPER: {
        // SUPER a b: R[a] = the method of the superclass of the class the current method is defined in (mrbbc_find_super),
        // called on self R(0). b = n | k<<4: the arguments are R[a+1..a+n] and the block R[a+n+1] (nil or the block; the
        // SUPER takes the block from that register, as vm.c does). n = 15 is the zsuper of a method with parameters: the
        // array of ARGARY is in R[a+1] (its elements are the method's arity many) and the block in R[a+2].
        // in a block, the method is the one the block is made in (its owner is the superclass's start); a block of the main
        // program or a class body has no method
        if (dm_body != nullptr) {
          // in a define_method body (or a block in it): the superclass method of the defined method's name, from the class
          // define_method defined it on (mrbbc_dm_super finds the call of the body by its frame), called through the program's
          // dispatcher with the keyword flag
          const unsigned n = x[1] & 0x0f, k = x[1] >> 4;
          // (mrbc compiles a zsuper where no method of parameters encloses it as super() is, codegen.c's NODE_ZSUPER with ainfo
          // 0: both call the superclass method with no arguments, as mruby does. mrbc_rb --mruby41 gives the zsuper an ARGARY,
          // which raises CRuby's RuntimeError above)
          const CallArgs ca = emit_call_args(c, "argv" + std::to_string(in.pc), c.reg(0), x[0], n, k, false, true);
          const unsigned blk = block_reg(x[0], n, k);
          const std::string id = c.fresh(), neg = c.fresh();
          c.line("(let " + id + " int (call int &\"mrbbc_dm_super\" " + c.reg(0) + " " + dm_frame(c, sh, irep, dm_body) + " " +
                 ca.argc + " " + ca.kw + "))");
          sh.user_call_kw = true;
          c.line("(let " + neg + " bool (lt.s int " + id + " (const int 0)))");
          const std::string dst = c.reg(x[0]), bv = c.reg(blk);
          c.line("(if " + neg + " (then (eval (call void &\"mrbbc_super_builtin\" " + dst + " " + ca.argv + " " + ca.argc + " " +
                 ca.kw + "))) (else (eval (call void "
                 "&\"mrbbc_user_call_kw\" " + id + " " + dst + " " + ca.argv + " " + bv + " " + ca.argc + " " + ca.kw + "))))");
          emit_block_site(c, c.reg(x[0]), in.pc + in.len);
          break;
        }
        const mrb::Irep *home = kind == Kind::Method ? &irep : nullptr;
        if (kind == Kind::Block) {
          auto it = sh.block_method.find(&irep);
          if (it != sh.block_method.end()) home = it->second;
        }
        if (home == nullptr) {
          // outside a method (the main program, a class body, or a block of one) mruby's SUPER raises at run time
          c.line("(eval (call void &\"mrbbc_no_super\"))");
          break;
        }
        // n = 15 is a splat: the arguments are the elements of the array in R[a+1]. A zsuper's ARGARY made that array (the
        // method's parameters, in order), so both take the same path. k = 15 is a splat of keyword arguments (a `**h`).
        const unsigned n = x[1] & 0x0f, k = x[1] >> 4;
        const std::string name = sh.method_names.at(home);
        const CallArgs ca = emit_call_args(c, "argv" + std::to_string(in.pc), c.reg(0), x[0], n, k, false, true);
        // the block is after the arguments and the keyword pairs
        const unsigned blk = block_reg(x[0], n, k);
        // the superclass method's number, or -1 for the builtin initialize (BasicObject#initialize, which gives nil)
        const std::string id = c.fresh();
        c.line("(let " + id + " int (call int &\"mrbbc_find_super\" " + c.reg(0) + " (const int " +
               num(number_of(sh.method_ids, *home, "method")) + ") " + sym_cstr(sh, name) + " " + ca.argc + " " + ca.kw +
               " " + (kind == Kind::Block ? std::string("%4") : std::string("$\"frame\"")) + "))");
        const bool shared_handled = emit_method_branches(c, sh, name, id, c.reg(x[0]), ca.argv, c.reg(blk), ca.argc, ca.kw);
        // the superclass's method may be a native one (a C extension's, or an alias of a builtin) or, for a module, another
        // module's: the runtime's dispatch runs it (the shared dispatcher's call has run it already)
        if ((g_module_mode || sh.native_names.count(name) != 0) && !shared_handled) emit_native_call(c, id, c.reg(x[0]), ca.argv, c.reg(blk), ca.argc, ca.kw, k);
        const std::string neg = c.fresh();
        c.line("(let " + neg + " bool (lt.s int " + id + " (const int 0)))");
        // -1: the builtin initialize (nil), or a builtin of a Data or Struct the lookup chose (mrbbc_super_builtin runs it)
        const std::string builtin = "(eval (call void &\"mrbbc_super_builtin_blk\" " + c.reg(x[0]) + " " + ca.argv + " " + ca.argc + " " +
                                    ca.kw + " " + c.reg(blk) + "))))";
        const std::streamoff mark = static_cast<std::streamoff>(c.body.tellp());
        c.line("(if " + neg + " (then");
        const std::string core_done = lower_super_core(c, sh, in, *home, name, x[0], n, k, ca);
        if (core_done.empty()) {
          const std::string before = c.body.str().substr(0, static_cast<std::size_t>(mark));
          c.body.str(before);
          c.body.seekp(0, std::ios::end);
          c.line("(if " + neg + " (then " + builtin);
        } else {
          c.line(builtin);
        }
        if (!core_done.empty()) c.line("(label " + core_done + ")");
        emit_block_site(c, c.reg(x[0]), in.pc + in.len);
        break;
      }
      case mrb::OP_SSEND0:
      case mrb::OP_SSEND:
      case mrb::OP_SSENDB: {
        // R[a] = self.Syms[b](R[a+1] .. R[a+n]) with self = R[0] and c = n | k<<4 (SSEND0 has no arguments); SSENDB has
        // the block in R[a+n+1]. The arguments go to a vector of their own (self first), so the method's function reads
        // them from one array. The method is found on self's class, then on Object (mrbbc_find).
        const bool has_c = in.op != mrb::OP_SSEND0;
        const unsigned n = has_c ? (x[2] & 0x0f) : 0;
        const unsigned k = has_c ? (x[2] >> 4) : 0;
        // send(:attr_accessor, :z) in a class body is the attr_accessor of its literal name (the attr site of this call)
        if (in.op == mrb::OP_SSENDB) emit_to_block(c, insns, idx, block_reg(x[0], n, k), blk_holds);
        std::string name = method_name(x[1]);
        if (kind == Kind::Class && sh.attr_sites.count({&irep, in.pc}) != 0) name = attr_call_name(irep, insns, idx);
        // a call on self that Enumerable's method answers: a call on the Enumerator of self's each, the other path left as it is
        struct SelfWrap {
          Ctx &c;
          bool on = false;
          ~SelfWrap() {
            if (on) c.line("))");
          }
        } self_wrap{c};
        if ((enumerable_call(sh, name) || redef_each_call(irep, name)) && (kind == Kind::Method || kind == Kind::Block)) {
          const std::string wrapped = c.fresh(), is = c.fresh();
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          c.line("(let " + wrapped + " long (call long &\"" + enum_wrap_name(irep, name) + "\" " + c.reg(x[0]) + " " + sym_cstr(sh, name) + "))");
          c.line("(let " + is + " bool (ne long " + wrapped + " (const long 0)))");
          c.line("(if " + is + " (then");
          lower_send(c, sh, in, name, x[0], n, k, in.op == mrb::OP_SSENDB);
          c.line(") (else");
          self_wrap.on = true;
        }
        emit_gem_guard(c, c.reg(0), name);
        // private_constant(names...) and deprecate_constant in a `class << self` body: of the singleton class's constants (pg's
        // connection.rb)
        if ((name == "private_constant" || name == "deprecate_constant") && kind == Kind::Class && sh.sclass_bodies.count(&irep) != 0 &&
            sh.defined.count(name) == 0 && k == 0 && n != 15 && in.op != mrb::OP_SSENDB) {
          const CallArgs ca = emit_call_args(c, "pconstargv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
          c.line("(eval (call void &\"mrbbc_singleton_class\" " + c.reg(x[0]) + " " + c.reg(0) + "))");
          c.line("(eval (call void &\"" + std::string(name == "private_constant" ? "mrbbc_private_constant" : "mrbbc_deprecate_constant") + "\" " +
                 c.reg(x[0]) + " " + c.reg(x[0]) + " " + ca.argv + " " + ca.argc + "))");
          break;
        }
        // a call in a `class << obj` body that sclass_call does not take: a call on the singleton class of self
        if ((kind == Kind::Class && sclass_singleton_call(sh, irep, insns, idx)) || sclass_block_eval(sh, irep, kind, in)) {
          c.line("(eval (call void &\"mrbbc_singleton_class\" " + c.reg(x[0]) + " " + c.reg(0) + "))");
          lower_send(c, sh, in, name, x[0], n, k, in.op == mrb::OP_SSENDB, SendMode::kSelf);
          break;
        }
        if (!g_module_mode && k == 0 && n != 15 && in.op != mrb::OP_SSENDB &&
            (kind == Kind::Main || kind == Kind::Class) && vsites.calls.count(idx) == 0) {
          if (emit_direct_self_def(idx, name, x[0], n, 0)) break;
        }

        // a self call of a name the program does not define is lowered without a lookup of the program's methods (a
        // builtin), unless it takes the run-time accessors' dispatch below (which clears this): its name goes in sh.shadow
        struct ShadowName {
          Shared &sh;
          const std::string &name;
          bool on;
          ~ShadowName() {
            if (on) sh.shadow.insert(name);
          }
        } shadow_name{sh, name, sh.defined.count(name) == 0};
        auto dm_blocked = [&](const std::string &nm) {
          const mrb::Irep *h = kind == Kind::Method ? &irep
                               : (kind == Kind::Block && sh.block_method.count(&irep) != 0 ? sh.block_method.at(&irep) : nullptr);
          if (owner_chain_clear(sh, h, nm)) return false;
          for (const auto &site : sh.dm_names) {
            if (glob_match(site.second, nm)) return true;
          }
          return false;
        };
        // (format and sprintf look for self's own method themselves, an extension's of the name, PG::Coder#format, too)
        const bool native_format = (name == "format" || name == "sprintf") && sh.native_names.count(name) != 0;
        auto self_dispatch_open = [&](const std::string &blk, bool emit_blk_site, const std::string &recv = "") -> bool {
          if (in.kernel) return false;  // (Kernel.raise is Kernel's, whatever self's class defines)
          if (sh.defined.count(name) == 0 && !(sh.native_names.count(name) != 0 && (kernel_fallback_name(name) || native_format))) return false;
          const std::string rcv = recv.empty() ? c.reg(0) : recv;
          const CallArgs ca = emit_call_args(c, "sargv" + std::to_string(in.pc), rcv, x[0], n, k);
          const std::string id = c.fresh();
          if (compact_sends() && n != 15 && k != 15) {  // COMPACT: the lookup and the call; no method is the builtin's branch
            emit_send_ic(c, id, 0, 0, false, 0, name, c.reg(x[0]), ca, n, k, blk);
            const std::string u = c.fresh(), none = c.fresh();
            c.line("(let " + u + " bool (eq int " + id + " (const int " + num(kSendIcUnwind) + ")))");
            c.line("(if " + u + " (then");
            if (emit_blk_site) emit_block_site(c, c.reg(x[0]), in.pc + in.len);
            else if (!(c.kind == Kind::Main && !sh.top_return)) emit_unwind_exit(c, "(const bool 1)");
            c.line("))");
            c.line("(let " + none + " bool (eq int " + id + " (const int -1)))");
            c.line("(if " + none + " (then");
            return true;
          }
          if (g_no_ic) {
            c.line("(let " + id + " int (call int &\"" + sym_ns_fn("mrbbc_find_any") + "\" " + rcv + " " +
                   sym_ns_arg(sh, name) + " " + ca.argc + " " + ca.kw + "))");
          } else {
            const std::string ic = send_ic(sh), sym = sym_ns_arg(sh, name);  // (in this order: EVAL_ORDER)
            c.line("(let " + id + " int (call int &\"" + sym_ns_fn("mrbbc_find_ic") + "\" (const int 2) " + rcv + " " +
                   sym + " " + ca.argc + " " + ca.kw + " " + ic + "))");
          }
          c.fe_defer = !emit_blk_site;  // (FAST_ENTRY: its results go behind the test for an unwinding, as lower_send's)
          const bool shared_handled = emit_method_branches(c, sh, name, id, c.reg(x[0]), ca.argv, blk, ca.argc, ca.kw);
          c.fe_defer = false;
          // the method found may be a native one or, for a module, another module's (a World's Kernel#sleep, called from a
          // later module): the runtime's dispatch runs it, as the branches above run only this program's own
          if ((g_module_mode || sh.native_names.count(name) != 0) && !shared_handled)
            emit_native_call(c, id, c.reg(x[0]), ca.argv, blk, ca.argc, ca.kw, k);
          if (emit_blk_site) emit_block_site(c, c.reg(x[0]), in.pc + in.len);
          else emit_unwind_check(c);
          fe_place_done(c);
          const std::string missing = c.fresh();
          c.line("(let " + missing + " bool (lt.s int " + id + " (const int 0)))");
          c.line("(if " + missing + " (then");
          return true;
        };
        // a function of Kernel or a method of Object whose name some class of the program defines (a Random stand-in's rand): self's
        // own method when the lookup finds one, else the builtin, which the code below lowers as if no class defined the name
        struct KernelFallback {
          Ctx &c;
          Shared &sh;
          const std::string &name;
          std::set<std::string>::node_type held;
          bool shadowed = false, open = false;
          const int pending = std::uncaught_exceptions();
          ~KernelFallback() {
            if (!open) return;
            if (!held.empty()) sh.defined.insert(std::move(held));
            if (!shadowed) sh.shadow.erase(name);
            if (!builtin && std::uncaught_exceptions() == pending) c.line("))");
          }
          bool builtin = false;  // a call of Kernel's own function: no lookup of self's method was opened
        } kernel_fallback{c, sh, name, {}};
        // (itself, tap, then and fork take no argument, and spawn, system and exec one at least: any other call is the program's
        // method alone)
        const bool own_args = ((name == "itself" || name == "tap" || name == "then" || name == "fork") && (n != 0 || k != 0)) ||
                              ((name == "spawn" || name == "system" || name == "exec") && n == 0);
        if (kernel_fallback_name(name) && !own_args && (sh.defined.count(name) != 0 || sh.native_names.count(name) != 0)) {
          const bool fallback_blk = in.op == mrb::OP_SSENDB;
          kernel_fallback.shadowed = sh.shadow.count(name) != 0;
          if (in.kernel) {
            kernel_fallback.open = kernel_fallback.builtin = true;
            kernel_fallback.held = sh.defined.extract(name);
          } else if (self_dispatch_open(fallback_blk ? c.reg(block_reg(x[0], n, k)) : nil_block(c, "kfnil" + std::to_string(in.pc)), fallback_blk)) {
            kernel_fallback.open = true;
            kernel_fallback.held = sh.defined.extract(name);
          }
        }
        // class_eval { } and the others on self (Shared::eval_sites), and members, with and to_h of a program that defines
        // none of them (a Data's, or a Struct's: mrbbc_data_members, mrbbc_data_with, mrbbc_ary_to_h): the receiver's call
        // with self copied into R[a]
        if (sh.defined.count(name) == 0 &&
            ((in.op == mrb::OP_SSENDB && sh.eval_sites.count({&irep, in.pc}) != 0) ||
             (in.op != mrb::OP_SSENDB && n == 0 && k == 0 && (name == "members" || name == "to_h")) ||
             (in.op != mrb::OP_SSENDB && name == "with" && n != 15 && k != 15))) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          lower_send(c, sh, in, name, x[0], n, k, in.op == mrb::OP_SSENDB);
          break;
        }
        // singleton_class whose value is only an alias_method's receiver (singleton_alias_site): R[a] is self
        if (name == "singleton_class" && in.op == mrb::OP_SSEND0 && sh.defined.count(name) == 0 &&
            sh.singleton_class_sites.count({&irep, in.pc}) != 0) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          shadow_name.on = false;
          break;
        }
        // singleton_class and singleton_class? of self, in a program that defines neither: the singleton class value of self
        // (mrbbc_singleton_class), and whether self is one (mrbbc_mod_op)
        if ((name == "singleton_class" || name == "singleton_class?") && in.op == mrb::OP_SSEND0 && sh.defined.count(name) == 0) {
          sh.shadow.insert(name);
          if (name == "singleton_class") {
            c.line("(eval (call void &\"mrbbc_singleton_class\" " + c.reg(x[0]) + " " + c.reg(0) + "))");
          } else {
            const CallArgs ca = emit_call_args(c, "modargv" + std::to_string(in.pc), c.reg(0), x[0], 0, 0);
            c.line("(eval (call void &\"mrbbc_mod_op\" " + c.reg(x[0]) + " " + c.reg(0) + " " + ca.argv + " " + ca.argc +
                   " (const int " + num(kMoSingletonP) + ") (const int -1) (const int -1) (const long 0)))");
          }
          shadow_name.on = false;
          break;
        }
        if (in.op == mrb::OP_SSENDB && kind == Kind::Method && pr.blk && blk_holds.count(block_reg(x[0], n, k)) != 0) {
          // h(&b) with self as the receiver: the block parameter is passed on (see OP_SENDB)
          c.line("(copy " + vsize() + " " + c.reg(block_reg(x[0], n, k)) + " %2)");
        }
        // Native module functions are also called without an explicit receiver from Ruby methods of the module. A native
        // print or puts (Serial.print of the Arduino binding) is reached with a receiver only: a self call of the name stays
        // Kernel#print or puts (below) unless the program defines it.
        if (sh.native_names.count(name) != 0 && !kernel_fallback.open && !native_format &&
            !((name == "puts" || name == "print" || name == "warn") && sh.defined.count(name) == 0)) {
          shadow_name.on = false;  // (the lookup finds an accessor of the name made at run time too; lower_send notes a call without one)
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          lower_send(c, sh, in, name, x[0], n, k, in.op == mrb::OP_SSENDB, SendMode::kSelf);
          break;
        }
        // block_given? is the Kernel method that reads the frame's block: the frame's own block, or none at the top level
        // defined?(@@x) is __defined_cvar_scope.class_variable_defined?(:@@x): the scope is GETCV's
        if (name == "__defined_cvar_scope" && in.op == mrb::OP_SSEND0 && sh.defined.count(name) == 0) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + emit_cvar_scope(c, sh, irep) + ")");
          break;
        }
        // global_variables, Kernel's: the globals set so far (defined?($x) is global_variables.include?(:$x))
        if (name == "global_variables" && in.op == mrb::OP_SSEND0 && sh.defined.count(name) == 0) {
          c.line("(eval (call void &\"mrbbc_global_variables\" " + c.reg(x[0]) + "))");
          break;
        }
        // closed_world_prelude.rb's switch to CRuby's UTF-8 Strings (characters, not bytes)
        if (name == "__utf8_strings" && in.op == mrb::OP_SSEND0 && sh.defined.count(name) == 0) {
          c.line("(eval (call void &\"mrbbc_utf8_strings\"))");
          break;
        }
        // closed_world_prelude.rb's syscalls (mrbbc_sock) and thread switches (mrbbc_thread), with self's vector
        if ((name == "__mrbbc_sock" || name == "__mrbbc_thread" || name == "__mrbbc_normalize") && k == 0 && n != 15 && in.op != mrb::OP_SSENDB && sh.defined.count(name) == 0) {
          const CallArgs ca = emit_call_args(c, "sockargv" + std::to_string(in.pc), c.reg(0), x[0], n, 0);
          c.line("(eval (call void &\"" + name.substr(2) + "\" " + c.reg(x[0]) + " " + ca.argv + " " + ca.argc + "))");
          emit_unwind_check(c);
          break;
        }
        // json_prelude.rb's parser and quoting (mrbbc_json)
        if (name == "__mrbbc_json" && k == 0 && n != 15 && in.op != mrb::OP_SSENDB && sh.defined.count(name) == 0) {
          const CallArgs ca = emit_call_args(c, "jsonargv" + std::to_string(in.pc), c.reg(0), x[0], n, 0);
          c.line("(eval (call void &\"mrbbc_json\" " + c.reg(x[0]) + " " + ca.argv + " " + ca.argc + "))");
          break;
        }
        if (name == kGvarAlias) {  // the alias is collect_gvar_aliases's renaming: the call does nothing
          if (kind != Kind::Main || g_module_mode)
            throw Refused("refused: alias of a global variable outside the main program (pc " + std::to_string(in.pc) + ")");
          store_tag(c, c.reg(x[0]), kTagNil);
          break;
        }
        if (name == "block_given?" && n == 0 && in.op != mrb::OP_SSENDB && sh.defined.count(name) == 0) {
          emit_block_given(c.reg(x[0]), name);
          break;
        }
        // define_method(name) { ... } and define_singleton_method on self (a program that defines neither; lower_define_method).
        // In a `class << obj` body and its blocks (self is the object) define_method makes singleton methods of the object;
        // define_singleton_method there would make them on the singleton class, which the lowering does not make. A class body
        // gives its visibility; a block of one gives public (CRuby takes the body's), refused when the body has a bare
        // private, protected or module_function.
        if ((name == "define_method" || name == "define_singleton_method") && k == 0 &&
            (sh.defined.count(name) == 0 || (name == "define_method" && sclass_home(sh, irep, kind) != nullptr))) {
          const bool literal_blk = in.op == mrb::OP_SSENDB && n == 1, value = in.op != mrb::OP_SSENDB && n == 2;
          if (!literal_blk && !value) refuse_method(name, "with these arguments is not lowered yet");
          const bool sc = sclass_home(sh, irep, kind) != nullptr;
          if (sc && name == "define_singleton_method") refuse_method(name, "in a class << body is not lowered yet");
          bool sd = false;
          if (sh.defined.count(name) != 0) {
            const std::string slot = "dmsc" + std::to_string(in.pc);
            c.add_slot(slot, kV());
            const std::string on = "$\"" + slot + "\"";
            c.line("(eval (call void &\"mrbbc_singleton_class\" " + on + " " + c.reg(0) + "))");
            const std::string blk = literal_blk ? c.reg(block_reg(x[0], n, k)) : nil_block(c, "dmnil" + std::to_string(in.pc));
            sd = self_dispatch_open(blk, literal_blk, on);
          }
          // define_singleton_method always makes a public method (CRuby ignores the default visibility for it)
          std::string vis = kind == Kind::Class && name == "define_method" ? "$\"visibility\"" : "(const long 0)";
          // in a class block, its own default visibility; in a block in one, public when the class block has no bare
          // private, protected or module_function (refused otherwise)
          const mrb::Irep *cblock = nullptr;
          for (const mrb::Irep *b = &irep; kind == Kind::Block && b != nullptr && sh.block_ids.count(b) != 0;) {
            if (sh.class_blocks.count(b) != 0) {
              cblock = b;
              break;
            }
            auto cr = sh.creator.find(b);
            b = cr == sh.creator.end() ? nullptr : cr->second;
          }
          if (cblock == &irep && name == "define_method") {
            vis = "$\"visibility\"";
          } else if (cblock != nullptr && name == "define_method") {
            for (const mrb::Insn &b : decode_lowered(*cblock)) {
              if (b.op != mrb::OP_SSEND0) continue;
              const std::string v = sym_at(*cblock, b.args[1], b.pc);
              if ((v == "private" || v == "protected" || v == "module_function") && sh.defined.count(v) == 0)
                refuse_method(name, "in a block of a Class.new block with a bare " + v + " is not lowered yet");
            }
          } else if (kind == Kind::Block && name == "define_method") {
            // the class body's default visibility when it made the block chain this call is in (CRuby's define_method takes
            // it): the last bare private, protected, public or module_function before that BLOCK, when the body runs
            // straight to it (no jump before it, and no backward jump); otherwise refused when the body has one of those
            const mrb::Irep *top = &irep;
            while (sh.creator.count(top) != 0 && sh.block_ids.count(sh.creator.at(top)) != 0) top = sh.creator.at(top);
            auto own = sh.creator.find(top);
            if (own != sh.creator.end() && sh.class_ids.count(own->second) != 0) {
              const std::vector<mrb::Insn> &body = decode_lowered(*own->second);
              std::size_t made = SIZE_MAX;
              bool jumps = false;
              for (const mrb::Insn &b : body) {
                if (b.op == mrb::OP_BLOCK && &child_at(*own->second, b.args[1], b.pc) == top) made = b.pc;
                if (is_jump_op(b.op)) {
                  const std::uint32_t off = (b.op == mrb::OP_JMP || b.op == mrb::OP_JMPUW) ? b.args.at(0) : b.args.at(1);
                  if (jump_target(b, s16(off)) <= b.pc || b.pc < made) jumps = true;
                }
              }
              long mode = 0;
              for (const mrb::Insn &b : body) {
                if ((b.op == mrb::OP_SSEND0 || (b.op == mrb::OP_SSEND && b.args[2] == 0))) {
                  const std::string v = sym_at(*own->second, b.args[1], b.pc);
                  if ((v != "private" && v != "protected" && v != "module_function" && v != "public") || sh.defined.count(v) != 0) continue;
                  if (jumps && v != "public")
                    refuse_method(name, "in a block of a class body with a bare " + v + " and jumps is not lowered yet");
                  if (b.pc < made) mode = v == "private" ? 1 : v == "protected" ? 2 : v == "module_function" ? 3 : 0;
                }
              }
              if (mode != 0) {
                const std::string slot = "dmvis" + std::to_string(in.pc);
                c.add_slot(slot, kV());
                store_int_const(c, "$\"" + slot + "\"", mode);
                vis = "$\"" + slot + "\"";
              }
            }
          }
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          lower_define_method(c, sh, in, name, x[0], n, literal_blk, name == "define_singleton_method" || sc, vis);
          if (sd) c.line("))");
          shadow_name.on = false;
          break;
        }
        // proc { ... } of a program that does not define proc: the literal block, as it is (a block; a return in it leaves its
        // home, as a block's does). A break in its body is refused (CRuby's LocalJumpError, which the lowering does not make).
        if (name == "proc" && in.op == mrb::OP_SSENDB && n == 0 && k == 0) {
          const unsigned breg = block_reg(x[0], n, k);
          const std::size_t prev = before(insns, idx);
          if (prev >= insns.size() || insns[prev].op != mrb::OP_BLOCK || insns[prev].args[0] != breg)
            refuse_method(name, "with a block that is not a literal is not lowered yet");
          for (const mrb::Insn &b : decode_lowered(child_at(irep, insns[prev].args[1], insns[prev].pc))) {
            if (b.op == mrb::OP_BREAK) refuse_method(name, "with a break in its body is not lowered yet");
          }
          const bool sd = self_dispatch_open(c.reg(breg), true);
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(breg) + ")");
          if (sd) c.line("))");
          break;
        }
        // proc with no block (Ruby 3+: dispatches if self defines proc, else raises ArgumentError).
        if (name == "proc" && in.op != mrb::OP_SSENDB && n == 0 && k == 0) {
          const bool sd = self_dispatch_open(nil_block(c, "prcnil" + std::to_string(in.pc)), false);
          const std::string msg = symbol_data(sh, "tried to create Proc object without a block");  // (the first: EVAL_ORDER)
          c.line("(eval (call void &\"mrbbc_raise\" @\"" + symbol_data(sh, "ArgumentError") + "\" @\"" + msg + "\"))");
          emit_unwind_check(c);
          if (sd) c.line("))");
          break;
        }
        // the same three with a splat of names, or more than 14 (mrbbc_visibility_splat unpacks the Array)
        if ((name == "private" || name == "public" || name == "protected") && k == 0 && n == 15 && in.op != mrb::OP_SSENDB) {
          const bool sd = self_dispatch_open(nil_block(c, "visnil" + std::to_string(in.pc)), false);
          const bool singleton = sh.sclass_bodies.count(&irep) != 0;
          const bool scope = singleton || kind == Kind::Main || kind == Kind::Class || kind == Kind::Block;
          c.line("(eval (call void &\"mrbbc_visibility_splat\" " + c.reg(x[0]) + " " + c.reg(0) + " " +
                 (scope ? "$\"visibility\"" : "(const long 0)") + " " + c.reg(x[0] + 1) + " (const int " +
                 num(name == "private" ? 1 : name == "protected" ? 2 : 0) + ") (const int " + num(singleton ? 1 : 0) + ")))");
          if (sd) c.line("))");
          break;
        }
        // private, public or protected in a `class << obj` body (sclass_call): bare sets default visibility, with names
        // sets visibility of singleton methods.
        if (sh.sclass_bodies.count(&irep) != 0 && (name == "private" || name == "public" || name == "protected") &&
            k == 0 && n != 15 && in.op != mrb::OP_SSENDB && (n == 0 || sh.defined.count(name) == 0)) {
          const int visibility = name == "private" ? 1 : name == "protected" ? 2 : 0;
          if (n == 0) {
            store_int_const(c, "$\"visibility\"", visibility);
            store_tag(c, c.reg(x[0]), kTagNil);
          } else {
            const CallArgs ca = emit_call_args(c, "svis_argv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
            c.line("(eval (call void &\"mrbbc_visibility_singleton\" " + c.reg(x[0]) + " " + c.reg(0) + " " + ca.argv +
                   " " + ca.argc + " (const int " + num(visibility) + ")))");
          }
          break;
        }
        // alias_method of two literal names in a `class << obj` body (sclass_call): an alias among the singleton methods of
        // self, the object (mrbbc_alias_singleton). The value is the new name's Symbol (CRuby's; the pinned mruby gives the
        // singleton class, which the lowering does not make).
        if (sh.sclass_bodies.count(&irep) != 0 && name == "alias_method" && kind == Kind::Class) {
          std::size_t first = idx;
          std::string fresh, old;
          if (sclass_call(sh, irep, insns, idx, first) && alias_method_names(irep, insns, idx, fresh, old)) {
            const std::string old_sym = sym_cstr(sh, old), fresh_sym = sym_cstr(sh, fresh);  // (in this order: EVAL_ORDER)
            c.line("(eval (call void &\"mrbbc_alias_singleton\" " + c.reg(0) + " " + fresh_sym + " " + old_sym + "))");
            c.line("(eval (call void &\"" + sym_str_fn("mrbbc_sym") + "\" " + c.reg(x[0]) + " " + sym_str_arg(sh, fresh) + "))");
            break;
          }
        }
        if (sh.sclass_bodies.count(&irep) != 0 && (name == "remove_method" || name == "undef_method") &&
            sh.defined.count(name) == 0 && k == 0 && n >= 1 && n != 15 && in.op != mrb::OP_SSENDB) {
          const CallArgs ca = emit_call_args(c, "rmargv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
          c.line("(eval (call void &\"" + std::string(name == "remove_method" ? "mrbbc_remove_singleton" : "mrbbc_undef_singleton") +
                 "\" " + c.reg(x[0]) + " " + ca.argv + " " + ca.argc + "))");
          break;
        }
        // ruby2_keywords(names...) of a class or module body (also a `class << self` one): it marks the methods, whose rest
        // parameter then ends in a flagged Hash for a call with keywords (mrbbc_ruby2_keywords). The value is nil.
        if (name == "ruby2_keywords" && (kind == Kind::Class || kind == Kind::Main || sh.sclass_bodies.count(&irep) != 0) && sh.defined.count(name) == 0 && k == 0 &&
            n != 15 && in.op != mrb::OP_SSENDB) {
          const bool scl = sh.sclass_bodies.count(&irep) != 0;
          const CallArgs ca = emit_call_args(c, "r2kargv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
          c.line("(eval (call void &\"" + std::string(scl ? "mrbbc_ruby2_keywords_singleton" : "mrbbc_ruby2_keywords") + "\" " +
                 c.reg(x[0]) + " " + c.reg(0) + " " + ca.argv + " " + ca.argc + "))");
          break;
        }
        // private_constant(names...) of a class or module body (not a `class << obj` one): the named constants of self become
        // private (mrbbc_private_constant; CRuby's, the pinned mruby has none). The value is self.
        // deprecate_constant(names...) too: it only makes CRuby warn on a read, which a closed world does not (mrbbc_deprecate_constant)
        if ((name == "private_constant" || name == "deprecate_constant" || name == "ruby2_keywords") && kind != Kind::Main && sh.sclass_bodies.count(&irep) == 0 &&
            k == 0 && n != 15 && in.op != mrb::OP_SSENDB) {
          const CallArgs ca = emit_call_args(c, "pconstargv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
          if (sh.defined.count(name) != 0) {
            const std::string id = c.fresh(), neg = c.fresh();
            c.line("(let " + id + " int (call int &\"mrbbc_find_any\" " + c.reg(0) + " @\"" + symbol_data(sh, name) + "\" " + ca.argc + " " + ca.kw + "))");
            const std::string blk = nil_block(c, "pconst_nil" + std::to_string(in.pc));
            emit_method_branches(c, sh, name, id, c.reg(x[0]), ca.argv, blk, ca.argc, ca.kw);
            emit_unwind_check(c);
            c.line("(let " + neg + " bool (lt.s int " + id + " (const int 0)))");
            c.line("(if " + neg + " (then");
          }
          c.line("(eval (call void &\"" + std::string(name == "private_constant" ? "mrbbc_private_constant" : name == "ruby2_keywords" ? "mrbbc_ruby2_keywords" : "mrbbc_deprecate_constant") +
                 "\" " + c.reg(x[0]) + " " + c.reg(0) + " " + ca.argv + " " + ca.argc + "))");
          if (sh.defined.count(name) != 0) c.line("))");
          break;
        }
        // the same with many names (a splat of an Array: the call has more than 14 arguments): mrbbc_const_decl_splat unpacks it
        if ((name == "private_constant" || name == "deprecate_constant") && kind != Kind::Main && sh.sclass_bodies.count(&irep) == 0 &&
            k == 0 && n == 15 && in.op != mrb::OP_SSENDB) {
          const bool sd = self_dispatch_open(nil_block(c, "cdnil" + std::to_string(in.pc)), false);
          c.line("(eval (call void &\"mrbbc_const_decl_splat\" " + c.reg(x[0]) + " " + c.reg(0) + " " + c.reg(x[0] + 1) + " (const int " +
                 num(name == "private_constant" ? 0 : 1) + ")))");
          if (sd) c.line("))");
          break;
        }
        if ((name == "private" || name == "public" || name == "protected") && k == 0 && n != 15) {
          const bool scope = kind == Kind::Main || kind == Kind::Class || kind == Kind::Block;
          if (n == 0 && !scope && sh.defined.count(name) == 0)
            refuse_method(name, "without names outside the main program, a class body or a Class.new block is not lowered yet");
          const CallArgs ca = emit_call_args(c, "visibility_argv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
          const std::string mode = scope ? "$\"visibility\"" : "(const long 0)";
          const int visibility = name == "private" ? 1 : name == "protected" ? 2 : 0;
          if (sh.defined.count(name) != 0) {
            const std::string id = c.fresh(), neg = c.fresh();
            c.line("(let " + id + " int (call int &\"mrbbc_find_any\" " + c.reg(0) + " @\"" + symbol_data(sh, name) + "\" " + ca.argc + " " + ca.kw + "))");
            const std::string blk = in.op == mrb::OP_SSENDB ? c.reg(block_reg(x[0], n, k)) : nil_block(c, "vis_nil" + std::to_string(in.pc));
            emit_method_branches(c, sh, name, id, c.reg(x[0]), ca.argv, blk, ca.argc, ca.kw);
            emit_unwind_check(c);
            c.line("(let " + neg + " bool (lt.s int " + id + " (const int 0)))");
            c.line("(if " + neg + " (then");
          }
          c.line("(eval (call void &\"mrbbc_visibility\" " + c.reg(x[0]) + " " + ca.argv + " " + mode + " " + ca.argv + " " + ca.argc + " (const int " + num(visibility) + ")))");
          if (sh.defined.count(name) != 0) c.line("))");
          if (n == 0 && scope) c.vis_guess = visibility;  // (the call sets the body's mode)
          if (n > 0 && g_def_rom && kind == Kind::Class && sh.sclass_bodies.count(&irep) == 0 && sh.defined.count(name) == 0) {
            Shared::VisRomSite v{&irep, in.pc, visibility, {}};
            for (unsigned k2 = 1; k2 <= n; ++k2) {
              std::string lit;
              if (!literal_name(irep, insns, idx, x[0] + k2, lit)) {
                v.names.clear();
                break;
              }
              v.names.push_back(lit);
            }
            if (!v.names.empty()) sh.vis_rom_sites.push_back(v);
          }
          break;
        }
        // attr_reader, attr_writer and attr_accessor of literal symbols in a class body (attr_names): each accessor is a
        // method of its own (lower_accessor), defined on self as a def is; the call's value is attr_value's
        // In a `class << obj` body they are singleton accessors of self, with the body's visibility (see sclass_call).
        auto attr = kind == Kind::Class ? sh.attr_sites.find({&irep, in.pc}) : sh.attr_sites.end();
        if (attr != sh.attr_sites.end()) {
          // (a class whose own attr_accessor answers it, net-imap's Config or rack-mini-profiler's, gets that call: no accessor)
          const bool own = self_dispatch_open(nil_block(c, "attrnil" + std::to_string(in.pc)), false);
          const bool singleton = sh.sclass_bodies.count(&irep) != 0;
          // the call's value: nil where nothing reads it, else CRuby's Array of the accessors' names (mrbbc_attr_value makes
          // them from the name operands, R[base+1..]; a writer's name is made from its string, so the names keep theirs)
          auto attr_value = [&]() {
            if (attr_value_dead(sh.root, irep, insns, idx)) {
              store_tag(c, c.reg(x[0]), kTagNil);
              return;
            }
            const unsigned via_send = name == sym_at(irep, x[1], in.pc) ? 0 : 1;
            for (const auto &m : attr->second) sym_cstr(sh, std::get<0>(m));
            c.line("(eval (call void &\"mrbbc_attr_value\" " + c.reg(x[0]) + " " + c.reg(x[0] + via_send) + " (const long " +
                   num(n - via_send) + ") (const int " + num(name == "attr_reader" ? 0 : name == "attr_writer" ? 1 : 2) + ")))");
          };
          // the accessors in one table call (def_table), as a run of defs
          std::vector<DefRow> rows;
          for (const auto &m : attr->second) {
            const long arity = std::get<2>(m) ? 1 : 0;
            rows.push_back({std::get<0>(m), std::get<1>(m), arity, arity, 2});
          }
          bool fits = !rows.empty();
          for (const DefRow &r : rows) fits = fits && def_row_fits(r);
          if (fits) {
            c.line(def_rows_call(c, sh, singleton ? 1 : 0, rows, "$\"visibility\""));
            attr_value();
            if (own) c.line("))");
            break;
          }
          for (const auto &m : attr->second) {
            const std::string arity = std::get<2>(m) ? "1" : "0";
            if (singleton) {
              c.line("(eval (call void &\"mrbbc_def_singleton_mode\" " + c.reg(0) + " " + sym_cstr(sh, std::get<0>(m)) + " (const int " +
                     num(std::get<1>(m)) + ") (const long " + arity + ") (const long " + arity + ") (const int 2) $\"visibility\"))");
              continue;
            }
            // the body's visibility (private, public or protected, as set before the call), as a def of the body has
            c.line("(eval (call void &\"" + sym_str_fn("mrbbc_def_in_mode") + "\" " + c.reg(0) + " " + sym_str_arg(sh, std::get<0>(m)) + " (const int " +
                   num(std::get<1>(m)) + ") (const long " + arity + ") (const long " + arity + ") (const int 2) $\"visibility\"))");
          }
          attr_value();
          if (own) c.line("))");
          break;
        }
        // attr_reader, attr_writer and attr_accessor of names known at run time (dyn_attr_site): mrbbc_attr_dyn defines each
        // accessor on self with the run-time reader's or writer's number, in a class body with the body's visibility (public
        // in a block). The call's value is the Array of the names.
        // In a program that defines a method of the name itself (stripe's RequestParams.attr_accessor), that one is looked up first.
        if (dyn_attr_site(sh, irep, kind, insns, idx)) {
          std::string on = c.reg(0);
          if (kind == Kind::Class && sh.sclass_bodies.count(&irep) != 0) {  // of the body's self's singleton class
            const std::string slot = "attrsc" + std::to_string(in.pc);
            c.add_slot(slot, kV());
            on = "$\"" + slot + "\"";
            c.line("(eval (call void &\"mrbbc_singleton_class\" " + on + " " + c.reg(0) + "))");
          }
          const bool sd = self_dispatch_open(nil_block(c, "attrnil" + std::to_string(in.pc)), false, on);
          const int which = name == "attr_reader" || name == "attr" ? 0 : name == "attr_writer" ? 1 : 2;
          if ((which != 1 && sh.dyn_reader < 0) || (which != 0 && sh.dyn_writer < 0))
            throw std::runtime_error("malformed: a run-time accessor without its body (pc " + std::to_string(in.pc) + ")");
          const CallArgs ca = emit_call_args(c, "attrargv" + std::to_string(in.pc), on, x[0], n, k);
          const std::string mode = kind == Kind::Class ? "$\"visibility\"" : "(const long 0)";
          c.line("(eval (call void &\"mrbbc_attr_dyn\" " + c.reg(x[0]) + " " + on + " " + ca.argv + " " + ca.argc +
                 " (const int " + num(which) + ") (const int " + num(sh.dyn_reader) + ") (const int " + num(sh.dyn_writer) +
                 ") " + mode + " @\"mrbbc_dyn_shadow\"))");
          if (sd) c.line("))");
          shadow_name.on = false;
          break;
        }
        // The reflection methods of self (self.class, self.frozen?, self.is_a?(C) and the others) when the program defines
        // none of the name: the builtin of self, as an explicit receiver's call (see lower_send). self is the main object at
        // the top level (an Object), so the same calls answer there.
        int code = 0, which = 0;
        const bool self_zero = n == 0 && (name == "class" || name == "frozen?" || name == "freeze" || name == "nil?" ||
                                              name == "empty?" || name == "to_sym" || name == "intern" || name == "ord" ||
                                              name == "object_id" || name == "encoding" || name == "valid_encoding?" ||
                                              name == "size" || name == "to_a") && zero_arg_method(name, code);
        const bool self_one = n == 1 && reflection_method(name, which);
        const bool reflect_self = sh.defined.count(name) == 0 && in.op != mrb::OP_SSENDB && k == 0 && !sh.basic_object;
        if (reflect_self && (self_zero || self_one)) {
          if (self_zero) {
            c.line("(eval (call void &\"mrbbc_send0\" " + c.reg(x[0]) + " " + c.reg(0) + " (const int " + num(code) + ")))");
          } else if (name == "respond_to?") {
            // CRuby's answer: false for a private or protected method (mrbbc_respond_to)
            emit_call_checked(c, "mrbbc_respond_to", c.reg(x[0]) + " " + c.reg(0) + " " + c.reg(x[0] + 1) + " " +
                   c.reg(0) + " " + respond_count(1));
          } else {
            emit_call_checked(c, "mrbbc_reflect", c.reg(x[0]) + " " + c.reg(0) + " " + c.reg(x[0] + 1) +
                   " (const int " + num(which) + ")");
          }
          break;
        }
        // The main object's to_s and inspect are singleton methods of it (mruby defines them to give "main"), so they are
        // "main" whatever the program defines at the top level (a top-level def is an Object method, which main does not use).
        if (kind == Kind::Main && n == 0 && k == 0 && (name == "to_s" || name == "inspect") && in.op != mrb::OP_SSENDB) {
          const std::string item = "mrbbc_str" + std::to_string(sh.serial++);
          add_data(sh, item, "main");
          c.line("(eval (call void &\"mrbbc_str_new\" " + c.reg(x[0]) + " @\"" + item + "\" (const long 4)))");
          break;
        }
        // A receiver's print/puts overrides Kernel output only on that receiver; once $stdout is set to a program value,
        // they dispatch to its puts/print (a program method: the unwind check follows).
        if ((name == "puts" || name == "print" || name == "warn") && (k == 0 || (name == "warn" && k != 15)) && n <= 15 &&
            in.op != mrb::OP_SSENDB) {
          // (Kernel.warn: the module's own function, a singleton method the program gives Kernel or the builtin, not self's)
          const std::string recv = in.kernel ? c.reg(x[0]) : c.reg(0);
          const CallArgs ca = emit_call_args(c, "argv" + std::to_string(in.pc), recv, x[0], n, k);
          const bool dispatch = sh.defined.count(name) != 0;
          if (dispatch) {
            const std::string id = c.fresh();
            if (g_no_ic) {
              c.line("(let " + id + " int (call int &\"" + sym_ns_fn(in.kernel ? "mrbbc_find_send" : "mrbbc_find_any") + "\" " + recv + " " +
                     sym_ns_arg(sh, name) + " " + ca.argc + " " + ca.kw + "))");
            } else {
              const std::string ic = send_ic(sh), sym = sym_ns_arg(sh, name);  // (in this order: EVAL_ORDER)
              c.line("(let " + id + " int (call int &\"" + sym_ns_fn("mrbbc_find_ic") + (in.kernel ? "\" (const int 1) " : "\" (const int 2) ") + recv + " " +
                     sym + " " + ca.argc + " " + ca.kw + " " + ic + "))");
            }
            emit_method_branches(c, sh, name, id, c.reg(x[0]), ca.argv, nil_block(c, "outnil" + std::to_string(in.pc)), ca.argc, ca.kw);
            emit_unwind_check(c);
            const std::string missing = c.fresh();
            c.line("(let " + missing + " bool (lt.s int " + id + " (const int 0)))");
            c.line("(if " + missing + " (then");
          }
          // (warn's uplevel: and category: are a Hash after the arguments: mrbbc_warn_kw)
          const char *fn = name == "puts" ? "mrbbc_puts" : k != 0 ? "mrbbc_warn_kw" : name == "warn" ? "mrbbc_warn" : "mrbbc_kernel_print";
          c.line("(eval (call void &\"" + std::string(fn) + "\" " + ca.argv + " " + ca.argc + "))");
          emit_unwind_check(c);
          store_tag(c, c.reg(x[0]), kTagNil);
          if (dispatch) c.line("))");
          break;
        }
        // catch(tag) { } and catch { |tag| } and throw(tag[, value]) of a program that defines neither (mrbbc_catch,
        // mrbbc_throw): the catch runs its block in a protected region that takes the throw of its tag
        if (name == "catch" && sh.defined.count(name) == 0 && k == 0 && n <= 1 && in.op == mrb::OP_SSENDB) {
          c.line("(eval (call void &\"mrbbc_catch\" " + c.reg(x[0]) + " " + c.reg(n == 1 ? x[0] + 1 : x[0]) + " (const long " +
                 num(n) + ") " + c.reg(block_reg(x[0], n, k)) + "))");
          emit_block_site(c, c.reg(x[0]), in.pc + in.len);
          break;
        }
        if (name == "throw" && sh.defined.count(name) == 0 && k == 0 && (n == 1 || n == 2) && in.op != mrb::OP_SSENDB) {
          c.line("(eval (call void &\"mrbbc_throw\" " + c.reg(x[0] + 1) + " (const long " + num(n) + ") " +
                 c.reg(n == 2 ? x[0] + 2 : x[0] + 1) + "))");
          break;
        }
        // Kernel#rand and srand of a program that defines neither (mrbbc_random: CRuby's MT19937 default generator)
        if ((name == "rand" || name == "srand") && sh.defined.count(name) == 0 && k == 0 && n <= 1 && in.op != mrb::OP_SSENDB) {
          c.line("(eval (call void &\"mrbbc_random\" " + c.reg(x[0]) + " " + c.reg(0) + " " + c.reg(n ? x[0] + 1 : x[0]) +
                 " (const long " + num(n) + ") " + c.reg(0) + " " + c.reg(0) + " (const int " +
                 num(name == "rand" ? kRndKernelRand : kRndKernelSrand) + ")))");
          break;
        }
        // caller and caller_locations (mrbbc_core_extra: the runtime's one stand-in frame), when self has no method of the name
        if ((name == "caller" || name == "caller_locations") && k == 0 && n <= 2 && in.op != mrb::OP_SSENDB) {
          const bool sd = self_dispatch_open(nil_block(c, "sdnil" + std::to_string(in.pc)), false);
          c.line("(eval (call void &\"mrbbc_core_extra\" " + c.reg(x[0]) + " " + c.reg(0) + " " + c.reg(0) + " " +
                 c.reg(n ? x[0] + 1 : x[0]) + " (const long " + num(n) + ") (const int " +
                 num(name == "caller" ? kCxCaller : kCxCallerLocations) + ")))");
          if (sd) c.line("))");
          break;
        }
        // raise(..., cause: value) of a program that does not define raise (mrbbc_raise_cause): the one keyword pair is the
        // key and value registers after the positional arguments
        // (the key a literal :cause: the nearest write of its register before the call is a LOADSYM of it)
        auto cause_key = [&]() {
          const unsigned reg = x[0] + n + 1;
          for (std::size_t j = idx; j-- > 0;) {
            const mrb::Insn &w = insns[j];
            if (is_jump_op(w.op) || ext_prefix(w) || w.args.empty()) continue;
            if (w.args[0] != reg) continue;
            return w.op == mrb::OP_LOADSYM && sym_at(irep, w.args.at(1), w.pc) == "cause";
          }
          return false;
        };
        if ((name == "raise" || name == "fail") && k == 1 && n <= 3 && in.op != mrb::OP_SSENDB &&
            cause_key()) {
          const bool sd = self_dispatch_open(nil_block(c, "sdnil" + std::to_string(in.pc)), false);
          const std::string first = n >= 1 ? c.reg(x[0] + 1) : c.reg(x[0]);
          const std::string second = n >= 2 ? c.reg(x[0] + 2) : c.reg(x[0]);
          // raise(Class, message, backtrace, cause: e): the backtrace argument (the third) is not recorded (the runtime keeps
          // no backtraces), so the raise is the two-argument one
          c.line("(eval (call void &\"mrbbc_raise_cause\" " + first + " (const long " + num(n == 3 ? 2 : n) + ") " + second + " " +
                 c.reg(x[0] + n + 1) + " " + c.reg(x[0] + n + 2) + "))");
          if (sd) c.line("))");
          break;
        }
        // raise and fail of a self call the program does not define: an uncaught exception, which always leaves the
        // program (no rescue is lowered yet, so the call never returns). 0-2 positional arguments, no keywords, splat
        // or block (mrbbc_raise_call): a String raises RuntimeError with its bytes, a class raises "exception object
        // expected" (no program class can be an exception), and any other first argument is a TypeError.
        if ((name == "raise" || name == "fail") &&
            (sh.defined.count(name) == 0 || (k == 0 && (n <= 3 || n == 15) && in.op != mrb::OP_SSENDB))) {
          if (k != 0) refuse_method(name, "with keyword arguments is not lowered yet");
          if (in.op == mrb::OP_SSENDB) refuse_method(name, "with a block is not lowered yet");
          if (n > 3 && n != 15) refuse_method(name, "with more than three arguments is not lowered yet");
          if (n == 0 && in.pc >= unknown_rt) {
            refuse_method(name, "in a rescue clause whose end is not known is not lowered yet");
          }
          if (n == 0 && ensure_errinfo_unknown(in.pc)) {
            refuse_method(name, "with no arguments in an ensure clause of a function with several ensures is not lowered yet");
          }
          if (n == 0 && rescue && clause_end != 0 && in.pc >= rt && in.pc < clause_end && xclause_at(in.pc) == nullptr) {
            // a bare raise in a rescue clause re-raises the rescued error (rerr, the error mrbbc_protect recorded); with two
            // regions the clause's region clears rerr when it starts, and rsave holds the error (the region function has its
            // address, word errw of the record, see the region functions)
            if (two && here != &reg2) refuse_method(name, "in a rescue clause of a rescue inside an ensure, outside its handlers, is not lowered yet");
            // mixed mode: rsave is the extra regions' error record too (ntok), which a rescue in the clause overwrites
            if (two && mixed && std::any_of(regions.begin(), regions.end(), [&](const Region *x) {
                  return !x->rec.empty() && x->begin >= reg2.begin && x->end <= reg2.end;
                })) {
              refuse_method(name, "in a rescue clause of a rescue inside an ensure, with another rescue in the clause, is not lowered yet");
            }
            const bool sd = self_dispatch_open(nil_block(c, "sdnil" + std::to_string(in.pc)), false);
            c.line("(eval (call void &\"mrbbc_reraise\" $\"" + std::string(two ? "rsave" : "rerr") + "\"))");
            if (sd) c.line("))");
            break;
          }
          const bool sd = self_dispatch_open(nil_block(c, "sdnil" + std::to_string(in.pc)), false);
          const std::string first = n >= 1 ? c.reg(x[0] + 1) : c.reg(x[0]);
          const std::string second = n >= 2 && n != 15 ? c.reg(x[0] + 2) : c.reg(x[0]);
          if (n == 15) {
            // raise(*args): the Array's elements are the arguments (mrbbc_raise_splat)
            c.line("(eval (call void &\"mrbbc_raise_splat\" " + first + "))");
          } else if (n == 3) {
            // raise(Class, message, backtrace): the backtrace is checked and dropped (the runtime keeps no backtraces)
            c.line("(eval (call void &\"mrbbc_raise_bt\" " + first + " " + second + " " + c.reg(x[0] + 3) + "))");
          } else {
            c.line("(eval (call void &\"mrbbc_raise_call\" " + first + " (const long " + num(n) + ") " + second + "))");
          }
          if (sd) c.line("))");
          break;
        }
        // equal? of a self call the program does not define: identity, which holds for the main object too (unlike the
        // builtins above, this one also runs at the top level)
        if (name == "equal?" && sh.defined.count(name) == 0 && k == 0 && n == 1 && in.op != mrb::OP_SSENDB) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          lower_send(c, sh, in, name, x[0], n, k, false);
          break;
        }
        // alias_method, module_function and private_class_method of a self call the program does not define, in the main
        // program or a class body (a metaprogramming declaration on self's class or module): the names go in a vector of
        // their own, self first (as a call's does). alias_method takes exactly two, module_function any number (none is a
        // no-op, as mruby leaves the mode unimplemented), private_class_method at least one.
        int meta_which = 0;
        if (sh.defined.count(name) == 0 && metadef_method(name, meta_which)) {
          // in a method or a block the declaration acts on self's class or module as well (mrbbc_metadef: NoMethodError for
          // any other self); a bare module_function there (a mode of the scope) is refused
          // (a class block has a mode of its own, as a class body has)
          const bool cblock = kind == Kind::Block && sh.class_blocks.count(&irep) != 0;
          if (kind != Kind::Main && kind != Kind::Class && !cblock && name == "module_function" && n == 0)
            refuse_method(name, "without names outside the main program, a class body or a class block is not lowered yet");
          if (k != 0) refuse_method(name, "with keyword arguments is not lowered yet");
          // (a splat's elements are the names: the count is checked when it runs, as alias_method's is)
          if (in.op == mrb::OP_SSENDB) refuse_method(name, "with a block is not lowered yet");
          if ((name == "alias_method" && n != 2 && n != 15) || (name == "private_class_method" && n < 1))
            refuse_method(name, "with the wrong number of arguments is not lowered yet");
          const CallArgs ca = emit_call_args(c, "metaargv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
          c.line("(eval (call void &\"mrbbc_metadef\" " + c.reg(x[0]) + " " + c.reg(0) + " " + ca.argv + " " + ca.argc +
                 " (const int " + num(meta_which) + ")))");
          // (the new name, as CRuby's, where it is the argument of the next call: `public alias_method :reset, :initialize`)
          if (name == "alias_method" && n == 2 && idx + 1 < insns.size() && insns[idx + 1].op == mrb::OP_SSEND &&
              insns[idx + 1].args[0] + 1u == x[0])
            c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(x[0] + 1) + ")");
          // a bare module_function in a module body: the defs after it are module functions too (CRuby's mode; the
          // pinned mruby leaves the mode unimplemented), until a private or public with no names changes the mode
          if (name == "module_function" && n == 0 && ((kind == Kind::Class && sh.sclass_bodies.count(&irep) == 0) || cblock))
            store_int_const(c, "$\"visibility\"", 3);
          break;
        }
        // tap, then, yield_self and loop of a self call the program does not define run on any self, including the
        // main object (unlike the builtins above, these run at the top level too)
        const bool self_blk = in.op == mrb::OP_SSENDB;
        if (sh.defined.count(name) == 0 && k == 0 && n == 0 &&
            ((name == "tap") || (self_blk && (name == "then" || name == "yield_self" || name == "loop" || name == "instance_eval")))) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          // (loop is a private function of Kernel: a self call reaches it, and only one with a receiver is method_missing's)
          lower_send(c, sh, in, name, x[0], n, k, self_blk,
                     name == "loop" && sh.defined.count("method_missing") != 0 ? SendMode::kSelf : SendMode::kDirect);
          break;
        }
        // class_eval and the others of a program that defines a method of the name (CodeGenerator::MethodSet#class_eval): the
        // self call is looked up on self, and the builtin (a class's block or string form) answers where it finds none
        if (sh.defined.count(name) != 0 && n != 15 && k == 0 &&
            ((self_blk && (name == "class_exec" || name == "module_exec" || name == "instance_exec" ||
                           ((name == "class_eval" || name == "module_eval") && n == 0))) ||
             (!self_blk && n >= 1 && n <= 3 && (name == "class_eval" || name == "module_eval" || name == "instance_eval")))) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          lower_send(c, sh, in, name, x[0], n, k, self_blk, SendMode::kSelf);
          break;
        }
        // instance_exec(args, &blk) of self: the block with self as self (mrbbc_instance_exec); class_eval(&blk) and the others
        // of self with a block that is not a class block (mrbbc_eval_blk_val)
        if (sh.defined.count(name) == 0 && (k == 0 || name == "instance_exec") && self_blk &&
            (name == "instance_exec" || ((name == "class_exec" || name == "module_exec") ||
                                         ((name == "class_eval" || name == "module_eval") && n == 0)))) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          lower_send(c, sh, in, name, x[0], n, k, self_blk);
          break;
        }
        // a send of the family, an instance variable or const_get builtin, or a one-argument String builtin, on self:
        // an explicit call with self copied into the receiver's register (the register itself is the call's result, and
        // no argument)
        // lambda { ... } of a program that does not define lambda: the literal block is a lambda (its arity is checked, and its
        // parameters are bound strictly: kernel_lambda_body); a block that is not literal stays a proc, as in CRuby
        if (name == "lambda" && in.op == mrb::OP_SSENDB && n == 0 && k == 0) {
          // A return in the lambda's body (or in a block within it) leaves the lambda, not its creator: the closure is
          // marked (mrbbc_lambda_returns) so that the yield that runs it takes the return of its home as its value. That
          // needs the literal block (a BLOCK just before the call); a break in the body itself is refused.
          const unsigned breg = block_reg(x[0], n, k);
          const std::size_t prev = before(insns, idx);
          const mrb::Insn *blk_in = prev < insns.size() ? &insns[prev] : nullptr;
          const mrb::Irep *lam = blk_in && blk_in->op == mrb::OP_BLOCK && blk_in->args[0] == breg
                                     ? &child_at(irep, blk_in->args[1], blk_in->pc) : nullptr;
          // lambda(&:name) (Faraday::Adapter): a Symbol's Proc has no return, and is a lambda (mrbbc_sym_lambda)
          const bool symbol = blk_in && blk_in->op == mrb::OP_LOADSYM && blk_in->args[0] == breg;
          const bool returns = lam ? subtree_has(*lam, [](const mrb::Insn &i) { return i.op == mrb::OP_RETURN_BLK; }) : !symbol;
          if (lam) {
            for (const mrb::Insn &b : decode_lowered(*lam)) {
              if (b.op == mrb::OP_BREAK)
                throw Refused("refused: a break in the body of lambda { } is not lowered yet (pc " + std::to_string(in.pc) + ")");
            }
          } else if (returns) {
            throw Refused("refused: lambda with a block that is not a literal is not lowered yet (pc " + std::to_string(in.pc) + ")");
          }
          const bool sd = self_dispatch_open(c.reg(breg), true);
          Params lit_params;
          if (lam && body_params(*lam, lit_params)) {
            const long min = lit_params.req + lit_params.post, max = lit_params.rest != 0 ? -1 : lit_params.len();
            c.line("(eval (call void &\"mrbbc_lambda_arity\" " + c.reg(breg) + " (const long " + num(min) + ") (const long " +
                   num(max) + ") (const long " + num(lit_params.kd) + ")))");
          }
          if (symbol) {
            c.line("(eval (call void &\"mrbbc_sym_lambda\" " + c.reg(x[0]) + " " + c.reg(breg) + "))");
          } else if (returns) {
            c.line("(eval (call void &\"mrbbc_lambda_returns\" " + c.reg(x[0]) + " " + c.reg(breg) + "))");
          } else {
            c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(breg) + ")");
          }
          if (sd) c.line("))");
          break;
        }
        const mrb::Irep *home = kind == Kind::Method ? &irep
                                : kind == Kind::Block && sh.block_method.count(&irep) != 0 ? sh.block_method.at(&irep)
                                                                                           : nullptr;
        // Kernel#format and sprintf(fmt, *args) of a program that defines neither (or when owner_chain_clear lifts it, or runtime fallback)
        // keywords are the last argument, as Kernel's own format takes them (a `**h` splat stays refused: an empty one is none)
        if ((name == "format" || name == "sprintf") && (k == 0 || (k != 15 && n != 15)) && in.op != mrb::OP_SSENDB) {
          const bool sd = (native_format || !owner_chain_clear(sh, home, name)) &&
                          self_dispatch_open(nil_block(c, "sdnil" + std::to_string(in.pc)), false);
          const CallArgs ca = emit_call_args(c, "fargv" + std::to_string(in.pc), c.reg(x[0]), x[0], n, k);
          c.line("(eval (call void &\"mrbbc_format_argv\" " + c.reg(x[0]) + " " + ca.argv + " " +
                 (k != 0 ? "(const long " + num(n + 1) + ")" : ca.argc) + "))");
          if (sd) c.line("))");
          break;
        }
        // method(name) of a program that does not define method (or when owner_chain_clear lifts it, or runtime fallback): a Method of self (mrbbc_method_new)
        if (name == "method" && k == 0 && n == 1 && in.op != mrb::OP_SSENDB) {
          const bool sd = !owner_chain_clear(sh, home, name) &&
                          self_dispatch_open(nil_block(c, "sdnil" + std::to_string(in.pc)), false);
          c.line("(eval (call void &\"mrbbc_method_new\" " + c.reg(x[0]) + " " + c.reg(0) + " " + c.reg(x[0] + 1) + "))");
          if (sd) c.line("))");
          break;
        }
        // to_enum(:m, args).each { ... } (enum_each_site) of a program that defines neither: the each calls m with its block
        // (mrbbc_enum_each), so its value is m's, as CRuby's; the to_enum keeps its arguments in a slot for it
        if ((name == "to_enum" || name == "enum_for") && sh.defined.count(name) == 0 && sh.native_names.count(name) == 0 && k == 0 && n <= 14) {
          if (const std::size_t e = enum_each_site(insns, irep, idx)) {
            const CallArgs ca = emit_call_args(c, "eargv" + std::to_string(in.pc), c.reg(0), x[0], n, 0);
            sh.enum_each[{&irep, insns[e].pc}] = {ca.argv, ca.argc};
            break;
          }
        }
        if ((name == "to_enum" || name == "enum_for") && sh.defined.count(name) == 0 && sh.native_names.count(name) == 0 &&
            (n <= 14 || (n == 15 && in.op != mrb::OP_SSENDB))) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          lower_send(c, sh, in, name, x[0], n, k, in.op == mrb::OP_SSENDB);
          break;
        }
        // Kernel#` (backticks and %x()), system, spawn and exec of a program that defines none of them (mrbbc_process_send,
        // the libuv runtime's child processes): their arguments are Strings (no program code runs), the keywords are options
        if (sh.defined.count(name) == 0 && in.op != mrb::OP_SSENDB &&
            ((name == "`" && n == 1 && k == 0) || ((name == "system" || name == "spawn" || name == "exec") && n >= 1))) {
          const CallArgs ca = emit_call_args(c, "pargv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
          c.line("(eval (call void &\"mrbbc_process_send\" " + c.reg(x[0]) + " " + ca.argv + " " + ca.argc + " " + ca.kw +
                 " @\"" + symbol_data(sh, name) + "\"))");
          break;
        }
        // exit / exit(status) of a program that does not define exit: mrbbc_exit ends the process at once (or, under
        // mrbbc_run_status, the run)
        if (name == "exit" && sh.defined.count(name) == 0 && k == 0 && n <= 1 && in.op != mrb::OP_SSENDB) {
          c.line("(eval (call void &\"mrbbc_exit\" " + c.reg(x[0]) + " " + c.reg(n == 0 ? 0 : x[0] + 1) + "))");
          break;
        }
        if (name == "abort" && sh.defined.count(name) == 0 && k == 0 && n <= 1 && in.op != mrb::OP_SSENDB) {
          c.line("(eval (call void &\"mrbbc_abort\" " + c.reg(x[0]) + " " + c.reg(n == 0 ? 0 : x[0] + 1) + " (const long " +
                 num(n) + ")))");
          break;
        }
        // at_exit { ... } of a program that does not define at_exit: mrbbc_at_exit keeps the literal block, which runs when the
        // program ends (a break in it is refused, as for proc)
        if (name == "at_exit" && in.op == mrb::OP_SSENDB && n == 0 && k == 0 && sh.defined.count(name) == 0) {
          const unsigned breg = block_reg(x[0], n, k);
          const std::size_t prev = before(insns, idx);
          if (prev >= insns.size() || insns[prev].op != mrb::OP_BLOCK || insns[prev].args[0] != breg)
            refuse_method(name, "with a block that is not a literal is not lowered yet");
          for (const mrb::Insn &b : decode_lowered(child_at(irep, insns[prev].args[1], insns[prev].pc))) {
            if (b.op == mrb::OP_BREAK) refuse_method(name, "with a break in its body is not lowered yet");
          }
          c.line("(eval (call void &\"mrbbc_at_exit\" " + c.reg(x[0]) + " " + c.reg(breg) + "))");
          break;
        }
        // exit! / exit!(status) of a program that does not define exit!: mrbbc_exit_bang (the status defaults to 1)
        if (name == "exit!" && sh.defined.count(name) == 0 && k == 0 && n <= 1 && in.op != mrb::OP_SSENDB) {
          c.line("(eval (call void &\"mrbbc_exit_bang\" " + c.reg(x[0]) + " " + c.reg(n == 0 ? 0 : x[0] + 1) + " (const long " +
                 num(n) + ")))");
          break;
        }
        // Kernel#Float of one argument (mrbbc_kernel_float): a number, or a String read strictly
        if (name == "Float" && sh.defined.count(name) == 0 && k == 0 && n == 1 && in.op != mrb::OP_SSENDB) {
          const CallArgs ca = emit_call_args(c, "argv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
          c.line("(eval (call void &\"mrbbc_kernel_float\" " + c.reg(x[0]) + " " + ca.argv + " " + ca.argc + "))");
          break;
        }
        // Kernel#Array of one argument (mrbbc_kernel_array): nil, an Array, a Hash, a Range or any other value as an Array
        if (name == "Array" && sh.defined.count(name) == 0 && k == 0 && (n == 1 || n == 15) && in.op != mrb::OP_SSENDB) {
          const CallArgs ca = emit_call_args(c, "argv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
          c.line("(eval (call void &\"mrbbc_kernel_array\" " + c.reg(x[0]) + " " + ca.argv + " " + ca.argc + "))");
          emit_unwind_check(c);
          break;
        }
        // Kernel#Hash of one argument (mrbbc_kernel_hash): nil and [] are {}, a Hash is itself
        if (name == "Hash" && sh.defined.count(name) == 0 && k == 0 && n == 1 && in.op != mrb::OP_SSENDB) {
          const CallArgs ca = emit_call_args(c, "argv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
          c.line("(eval (call void &\"mrbbc_kernel_hash\" " + c.reg(x[0]) + " " + ca.argv + " " + ca.argc + "))");
          break;
        }
        // Kernel#String of one argument (mrbbc_kernel_string)
        if (name == "String" && sh.defined.count(name) == 0 && k == 0 && n == 1 && in.op != mrb::OP_SSENDB) {
          const CallArgs ca = emit_call_args(c, "argv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
          c.line("(eval (call void &\"mrbbc_kernel_string\" " + c.reg(x[0]) + " " + ca.argv + " " + ca.argc + "))");
          emit_unwind_check(c);
          break;
        }
        // Kernel#sleep of a time (mrbbc_kernel_sleep); sleep with no argument would sleep for ever (not lowered)
        if (name == "sleep" && sh.defined.count(name) == 0 && k == 0 && n <= 1 && in.op != mrb::OP_SSENDB) {
          const CallArgs ca = emit_call_args(c, "argv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
          c.line("(eval (call void &\"mrbbc_kernel_sleep\" " + c.reg(x[0]) + " " + ca.argv + " " + ca.argc + "))");
          break;
        }
        if ((name == "__method__" || name == "__callee__") && sh.defined.count(name) == 0 && k == 0 && n == 0 &&
            in.op != mrb::OP_SSENDB) {
          const mrb::Irep *h = kind == Kind::Method ? &irep
                               : (kind == Kind::Block && sh.block_method.count(&irep) != 0 ? sh.block_method.at(&irep) : nullptr);
          if (h != nullptr && sh.method_names.count(h) != 0) {
            c.line("(eval (call void &\"" + sym_str_fn("mrbbc_sym") + "\" " + c.reg(x[0]) + " " +
                   sym_str_arg(sh, sh.method_names.at(h)) + "))");
          } else {
            store_tag(c, c.reg(x[0]), kTagNil);
          }
          break;
        }
        if (name == "p" && n <= 15 && in.op != mrb::OP_SSENDB) {
          const CallArgs ca = emit_call_args(c, "pargv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
          const bool dispatch = sh.defined.count(name) != 0 || dm_blocked(name);
          if (dispatch) {
            const std::string id = c.fresh();
            if (g_no_ic) {
              c.line("(let " + id + " int (call int &\"" + sym_ns_fn("mrbbc_find_any") + "\" " + c.reg(0) + " " +
                     sym_ns_arg(sh, name) + " " + ca.argc + " " + ca.kw + "))");
            } else {
              const std::string ic = send_ic(sh), sym = sym_ns_arg(sh, name);  // (in this order: EVAL_ORDER)
              c.line("(let " + id + " int (call int &\"" + sym_ns_fn("mrbbc_find_ic") + "\" (const int 2) " + c.reg(0) + " " +
                     sym + " " + ca.argc + " " + ca.kw + " " + ic + "))");
            }
            emit_method_branches(c, sh, name, id, c.reg(x[0]), ca.argv, nil_block(c, "pnil" + std::to_string(in.pc)),
                                 ca.argc, ca.kw);
            emit_unwind_check(c);
            const std::string missing = c.fresh();
            c.line("(let " + missing + " bool (lt.s int " + id + " (const int 0)))");
            c.line("(if " + missing + " (then");
          }
          std::string pargc = ca.argc;
          if (k != 0) {
            if (n != 15) {
              pargc = "(const long " + num(n + 1) + ")";
            } else {
              pargc = c.fresh();
              c.line("(let " + pargc + " long (add long " + ca.argc + " (const long 1)))");
            }
          }
          c.line("(eval (call void &\"mrbbc_kernel_p\" " + c.reg(x[0]) + " " + ca.argv + " " + pargc + "))");
          emit_unwind_check(c);
          if (dispatch) c.line("))");
          break;
        }
        // Kernel#__dir__: directory of the enclosing file from the DBG table (nil when compiled without -g or from -e/-)
        if (name == "__dir__" && sh.defined.count(name) == 0 && k == 0 && n == 0 && in.op != mrb::OP_SSENDB) {
          std::string fn;
          if (irep.has_dbg && !irep.dbg_files.empty()) {
            std::uint16_t idx = irep.dbg_files.front().name_idx;
            for (const auto &d : irep.dbg_files) {
              if (d.start_pos <= in.pc) idx = d.name_idx;
            }
            if (sh.dbg_filenames && idx < sh.dbg_filenames->size()) fn = (*sh.dbg_filenames)[idx];
          }
          if (fn.empty() || fn == "-" || fn == "(eval)" || fn == "(string)" || fn == "-e") {
            store_tag(c, c.reg(x[0]), kTagNil);
          } else {
            c.line("(eval (call void &\"mrbbc_kernel_dir\" " + c.reg(x[0]) + " @\"" + symbol_data(sh, fn) +
                   "\" (const long " + num(static_cast<long>(fn.size())) + ")))");
          }
          break;
        }
        // Kernel#Complex of one or two numbers (mrbbc_kernel_complex)
        if (name == "Complex" && sh.defined.count(name) == 0 && k == 0 && (n == 1 || n == 2) && in.op != mrb::OP_SSENDB) {
          const CallArgs ca = emit_call_args(c, "argv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
          c.line("(eval (call void &\"mrbbc_kernel_complex\" " + c.reg(x[0]) + " " + ca.argv + " " + ca.argc + "))");
          break;
        }
        // Kernel#Rational(x[, y]) (mrbbc_kernel_rational)
        if (name == "Rational" && k == 0 && (n == 1 || n == 2) && in.op != mrb::OP_SSENDB) {
          const bool sd = self_dispatch_open(nil_block(c, "sdnil" + std::to_string(in.pc)), false);
          const CallArgs ca = emit_call_args(c, "argv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
          c.line("(eval (call void &\"mrbbc_kernel_rational\" " + c.reg(x[0]) + " " + ca.argv + " " + ca.argc + "))");
          if (sd) c.line("))");
          break;
        }
        // Kernel#URI of one argument (mrbbc_kernel_uri): a URI itself, or a String parsed (CRuby's uri library)
        if (name == "URI" && sh.defined.count(name) == 0 && k == 0 && n == 1 && in.op != mrb::OP_SSENDB) {
          const CallArgs ca = emit_call_args(c, "argv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
          c.line("(eval (call void &\"mrbbc_kernel_uri\" " + c.reg(x[0]) + " " + ca.argv + " " + ca.argc + "))");
          break;
        }
        // Kernel#trap(sig[, cmd]) { ... } (mrbbc_kernel_trap)
        if (name == "trap" && sh.defined.count(name) == 0 && k == 0 && (n == 1 || n == 2)) {
          const CallArgs ca = emit_call_args(c, "argv" + std::to_string(in.pc), c.reg(0), x[0], n, 0);
          const std::string blk = in.op == mrb::OP_SSENDB ? c.reg(block_reg(x[0], n, 0))
                                                          : nil_block(c, "trapnil" + std::to_string(in.pc));
          c.line("(eval (call void &\"mrbbc_kernel_trap\" " + c.reg(x[0]) + " " + ca.argv + " " + ca.argc + " " + blk + "))");
          if (in.op == mrb::OP_SSENDB) emit_block_site(c, c.reg(x[0]), in.pc + in.len);
          break;
        }
        // fork, with or without a block (mrbbc_fork; the block's break or return would leave the child only)
        if (name == "fork" && sh.defined.count(name) == 0 && sh.native_names.count(name) == 0 && k == 0 && n == 0) {
          const std::string blk = in.op == mrb::OP_SSENDB ? c.reg(block_reg(x[0], n, 0))
                                                          : nil_block(c, "forknil" + std::to_string(in.pc));
          c.line("(eval (call void &\"mrbbc_fork\" " + c.reg(x[0]) + " " + nil_block(c, "forkself" + std::to_string(in.pc)) + " " + blk + "))");
          if (in.op == mrb::OP_SSENDB) emit_block_site(c, c.reg(x[0]), in.pc + in.len);
          break;
        }
        // Kernel#syscall(number, args...) (mrbbc_syscall): Integers and Strings, no program code runs
        if (name == "syscall" && sh.defined.count(name) == 0 && k == 0 && n >= 1 && in.op != mrb::OP_SSENDB) {
          const CallArgs ca = emit_call_args(c, "scargv" + std::to_string(in.pc), c.reg(0), x[0], n, 0);
          c.line("(eval (call void &\"mrbbc_syscall\" " + c.reg(x[0]) + " " + ca.argv + " " + ca.argc + "))");
          break;
        }
        if (name == "Pathname" && sh.defined.count(name) == 0 && k == 0 && n == 1 && in.op != mrb::OP_SSENDB) {
          const CallArgs ca = emit_call_args(c, "argv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
          c.line("(eval (call void &\"mrbbc_kernel_pathname\" " + c.reg(x[0]) + " " + ca.argv + " " + ca.argc + "))");
          break;
        }
        // Kernel#Integer of one or two arguments (a String with an optional base, or a number): mrbbc_kernel_integer
        if (name == "Integer" && sh.defined.count(name) == 0 && k == 0 && (n == 1 || n == 2) && in.op != mrb::OP_SSENDB) {
          const CallArgs ca = emit_call_args(c, "argv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
          c.line("(eval (call void &\"mrbbc_kernel_integer\" " + c.reg(x[0]) + " " + ca.argv + " " + ca.argc + "))");
          break;
        }
        // Integer(value[, base], exception: flag) and Float(value, exception: flag) (mrbbc_kernel_conv_kw: the one keyword
        // pair is checked at run time, CRuby's ArgumentErrors for another key or a flag that is not true or false)
        if (((name == "Integer" && (n == 1 || n == 2)) || (name == "Float" && n == 1)) && sh.defined.count(name) == 0 &&
            k == 1 && in.op != mrb::OP_SSENDB) {
          const CallArgs ca = emit_call_args(c, "argv" + std::to_string(in.pc), c.reg(0), x[0], n, 0);
          c.line("(eval (call void &\"mrbbc_kernel_conv_kw\" " + c.reg(x[0]) + " " + ca.argv + " " + ca.argc + " " +
                 c.reg(x[0] + n + 1) + " " + c.reg(x[0] + n + 2) + " (const int " + num(name == "Integer" ? 0 : 1) + ")))");
          break;
        }
        // respond_to?(name, include_all) of self, a name the program does not define (mrbbc_respond_to, as an explicit
        // receiver's; the main object's too; respond_to?(name) is a reflection method of self, above)
        if (name == "respond_to?" && sh.defined.count(name) == 0 && k == 0 && n == 2 && in.op != mrb::OP_SSENDB) {
          emit_call_checked(c, "mrbbc_respond_to", c.reg(x[0]) + " " + c.reg(0) + " " + c.reg(x[0] + 1) + " " +
                 c.reg(x[0] + 2) + " " + respond_count(2));
          break;
        }
        // Kernel#putc(c) of a program that does not define putc: the character to the standard output (mrbbc_kernel_putc)
        if (name == "putc" && sh.defined.count(name) == 0 && k == 0 && n == 1 && in.op != mrb::OP_SSENDB) {
          c.line("(eval (call void &\"mrbbc_kernel_putc\" " + c.reg(x[0]) + " " + c.reg(x[0] + 1) + "))");
          break;
        }
        // Kernel#__method__: the current method's name as a Symbol, or nil outside a method
        if (name == "__method__" && sh.defined.count(name) == 0 && k == 0 && n == 0 && in.op != mrb::OP_SSENDB) {
          const mrb::Irep *home = kind == Kind::Method ? &irep : nullptr;
          if (kind == Kind::Block) {
            auto it = sh.block_method.find(&irep);
            if (it != sh.block_method.end()) home = it->second;
          }
          if (home != nullptr && sh.method_names.count(home) != 0) {
            c.line("(eval (call void &\"" + sym_str_fn("mrbbc_sym") + "\" " + c.reg(x[0]) + " " +
                   sym_str_arg(sh, sh.method_names.at(home)) + "))");
          } else {
            store_tag(c, c.reg(x[0]), kTagNil);
          }
          break;
        }
        // new and hash of self, a name the program defines on some class that is not self's owner's chain (owner_chain_clear):
        // the explicit call on self finds Object's method, as CRuby's lookup does
        const bool lift = (name == "new" || name == "hash" || object_builtin_lift(name)) && owner_chain_clear(sh, home, name);
        // Kernel#hash of self, a name the program does not define: the explicit call's Object#hash (the hash Hash keys and
        // eql? use; a Struct's or a Data's of its members)
        if (name == "hash" && (sh.defined.count(name) == 0 || lift) && k == 0 && n == 0 && in.op != mrb::OP_SSENDB) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          lower_send(c, sh, in, name, x[0], n, k, false);
          break;
        }
        // An Object builtin of self (object_builtin_lift) a program that does not define it on self's chain: the explicit call on
        // self finds Object's builtin, with the arguments the call has (none is a splat or a block).
        if (object_builtin_lift(name) && !(kind == Kind::Main && (name == "to_s" || name == "inspect")) &&
            (sh.defined.count(name) == 0 || lift) && k == 0 && in.op != mrb::OP_SSENDB) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          lower_send(c, sh, in, name, x[0], n, k, false);
          break;
        }
        // include and extend of modules (mrbbc_include): the modules go in a vector of their own, self first (a splat too); the
        // value is self. include puts them in the method lookup of self's instances (a class or module body, or the main
        // program's Object), extend in self's singleton.
        // A Module reflection method (name ...) of self that the program defines on some other class: the self call finds the
        // program's method when self's chain has one, else the builtin (as an explicit call on self, which finds either)
        if (sh.defined.count(name) != 0 && k == 0 && in.op != mrb::OP_SSENDB &&
            ((n == 0 && (name == "name" || name == "ancestors" || name == "constants" || name == "superclass" ||
                         name == "instance_variables")) ||
             (n <= 1 && (name == "instance_methods" || name == "public_instance_methods" ||
                         name == "private_instance_methods" || name == "protected_instance_methods")))) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          lower_send(c, sh, in, name, x[0], n, k, false, SendMode::kSelf);
          break;
        }
        // the other core_extra builtins (instance_methods, public_instance_methods, const_set, instance_variables, cause ...)
        // of a self call, where the program defines the name too (define_singleton_method :public_instance_methods): the
        // lookup on self, then the builtin
        if (sh.defined.count(name) != 0 && k == 0 && n != 15 && in.op != mrb::OP_SSENDB && core_extra_method(name, n) >= 0 &&
            core_extra_method(name, n) != kCxRegexpUnion && core_extra_method(name, n) != kCxRegexpEscape) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          lower_send(c, sh, in, name, x[0], n, k, false, SendMode::kSelf);
          break;
        }
        // A program that defines include or extend (Concurrent::ReInclude) still means the builtin for a self that has no
        // method of the name (a class body): the call is looked up on self as an explicit one, then the builtin answers.
        // (an include of a `class << self` body is its singleton class's: the module's included gets that class)
        const bool scl_include = name == "include" && sh.sclass_bodies.count(&irep) != 0;
        const std::string scl_self = "(eval (call void &\"mrbbc_singleton_class\" " + c.reg(x[0]) + " " + c.reg(0) + "))";
        if ((name == "include" || name == "extend") && sh.defined.count(name) != 0 && k == 0 && n >= 1 &&
            in.op != mrb::OP_SSENDB) {
          if (scl_include) c.line(scl_self);
          else c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          lower_send(c, sh, in, name, x[0], n, k, false);
          break;
        }
        if ((name == "include" || name == "extend") && sh.defined.count(name) == 0 && k == 0 && n >= 1 &&
            in.op != mrb::OP_SSENDB) {
          const int mode = name == "extend" ? 1 : 0;
          const CallArgs ca = emit_call_args(c, "incargv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
          if (scl_include) c.line(scl_self);
          c.line("(eval (call void &\"mrbbc_include\" " + c.reg(x[0]) + " " + c.reg(scl_include ? x[0] : 0) + " " + ca.argv + " " + ca.argc +
                 " (const int " + num(mode) + ")))");
          break;
        }
        // A program that defines prepend (a collection proxy's, a callback chain's) still means Module#prepend for a self that
        // has no method of the name (`class Class; prepend M; end`): the lookup on self, then the builtin (mrbbc_send_prepend)
        if (name == "prepend" && sh.defined.count(name) != 0 && k == 0 && n >= 1 && in.op != mrb::OP_SSENDB &&
            sh.sclass_bodies.count(&irep) == 0) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          lower_send(c, sh, in, name, x[0], n, k, false, SendMode::kSelf);
          break;
        }
        // prepend of modules in a class or module body (mrbbc_prepend): the modules go in a vector of their own, self first (a
        // splat too); the value is self
        if (name == "prepend" && sh.defined.count(name) == 0 && k == 0 && n >= 1 && in.op != mrb::OP_SSENDB) {
          if (sh.sclass_bodies.count(&irep) != 0) {
            const CallArgs ca = emit_call_args(c, "preargv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
            c.line("(eval (call void &\"mrbbc_prepend_singleton\" " + c.reg(x[0]) + " " + ca.argv + " " + ca.argc + "))");
            break;
          }
          const CallArgs ca = emit_call_args(c, "preargv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
          c.line("(eval (call void &\"mrbbc_prepend\" " + c.reg(x[0]) + " " + c.reg(0) + " " + ca.argv + " " + ca.argc + "))");
          break;
        }
        // Kernel#require and require_relative of a program that defines neither: a closed program has every source it runs
        // compiled in, so a load is a no-op whose value is false (the feature is loaded already, or, when the program does
        // not have it, the constants it would define are NameErrors where they are read). The name must be a String
        // (mrbbc_require: TypeError otherwise, as CRuby's).
        // Kernel#autoload(name, path) and autoload?(name) of a program that defines neither: nothing is left to load in a closed
        // program (all of its sources are compiled in), so the call is nil
        if (((name == "autoload" && n == 2) || (name == "autoload?" && n >= 1 && n <= 2)) && k == 0 && in.op != mrb::OP_SSENDB &&
            sh.defined.count(name) == 0) {
          store_tag(c, c.reg(x[0]), kTagNil);
          break;
        }
        if ((name == "require" || name == "require_relative") && k == 0 && n == 1 && in.op != mrb::OP_SSENDB) {
          const bool sd = self_dispatch_open(nil_block(c, "sdnil" + std::to_string(in.pc)), false);
          c.line("(eval (call void &\"mrbbc_require\" " + c.reg(x[0]) + " " + c.reg(x[0] + 1) + "))");
          emit_unwind_check(c);  // (a file that waits for its require runs: MRBBC_DEFERRED_FILES)
          if (sd) c.line("))");
          break;
        }
        // Kernel#eval(string[, binding[, file[, line]]]) of a program that does not define eval: a closed world compiles no
        // code at run time, so the call raises NotImplementedError when it runs (TypeError for a source that is not a
        // String), as class_eval of a String does (mrbbc_eval_string). Its paths that never run compile.
        if (((name == "eval" && n <= 4) || ((name == "class_eval" || name == "module_eval" || name == "instance_eval") && n >= 1 && n <= 3)) &&
            sh.defined.count(name) == 0 && k == 0 && n >= 1 && in.op != mrb::OP_SSENDB) {
          c.line("(eval (call void &\"mrbbc_eval_string\" " + c.reg(x[0]) + " " + c.reg(0) + " @\"" + symbol_data(sh, name) + "\" " +
                 c.reg(x[0] + 1) + "))");
          emit_unwind_check(c);
          break;
        }
        // A method (or a block of one) of a reopened core class (`class Integer; def [](i) (self >> i) & 1 end end`): a self
        // call of a name the program does not define is the core method of self, an explicit call on self (lower_send
        // lowers it or refuses it as for any receiver)
        // The same for the public core methods a module's method may call on its self whichever class that is (ActiveSupport's
        // deep_merge! merge!, autoload's name, mattr_reader's singleton_class?): the program defines none, so self's call of
        // one is the core method, and a self with none raises NoMethodError, as CRuby's.
        const bool core_self_name = name == "merge!" || name == "slice" || name == "name" || name == "singleton_class?" ||
                                    name == "__autoload_note" || name == "__autoload_path";
        // (a builtin's name the program defines for other classes too: the call looks the name up on self at run time, as an
        // explicit call does, and the core method answers when no def of the core class does)
        if ((sh.defined.count(name) == 0 || (mruby_builtin_name(name) && core_class_scope(sh, irep))) && kind != Kind::Main &&
            kind != Kind::Class && (n != 15 || name == "slice") && (core_class_scope(sh, irep) || core_self_name)) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          SendMode mode = SendMode::kDirect;
          if (send_family(name, mode)) {
            lower_send_family(c, sh, in, irep, insns, idx, mode, name, x[0], n, k, self_blk);
          } else {
            lower_send(c, sh, in, name, x[0], n, k, self_blk);
          }
          break;
        }
        // a module's self call of a builtin's name that the program defines too, where self may be a core value: self's lookup
        // (a private method included), then the core method
        if (sh.defined.count(name) != 0 && mruby_builtin_name(name) && !kernel_method_name(name) && !object_method(name) && n != 15 &&
            kind != Kind::Main && kind != Kind::Class && core_mixin_scope(sh, irep)) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          lower_send(c, sh, in, name, x[0], n, k, self_blk, SendMode::kSelf);
          break;
        }
        // new(...) of self, a name the program does not define: Class#new of self (a class method's `new(list, repeat: true)`)
        // as an explicit call on self, keywords and a splat included. For a self that is not a class, mrbbc_alloc raises the
        // NoMethodError.
        if (name == "new") {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          lower_send(c, sh, in, name, x[0], n, k, self_blk, SendMode::kSelf);
          break;
        }
        SendMode family_mode = SendMode::kDirect;
        const bool own_def_early = home != nullptr && sh.method_class.count(home) != 0 &&
                                   sh.class_defined.count(sh.method_class.at(home)) != 0 &&
                                   sh.class_defined.at(sh.method_class.at(home)).count(name) != 0;
        const bool lift_family = send_family(name, family_mode) &&
                                 (owner_chain_clear(sh, home, name) ||
                                  (!own_def_early && (name == "send" || name == "__send__")));
        const bool allow_kw = send_family(name, family_mode) || name == "encode" || name == "encode!";
        if ((sh.defined.count(name) == 0 || lift_family) && kind != Kind::Main && (k == 0 || allow_kw) &&
            self_builtin(name, n, self_blk)) {
          const bool sd = (name == "send" || name == "__send__") && !owner_chain_clear(sh, home, name) &&
                          self_dispatch_open(self_blk ? c.reg(block_reg(x[0], n, k)) : nil_block(c, "sdnil" + std::to_string(in.pc)),
                                             self_blk);
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          SendMode mode = SendMode::kDirect;
          if (send_family(name, mode)) {
            lower_send_family(c, sh, in, irep, insns, idx, mode, name, x[0], n, k, self_blk);
          } else {
            lower_send(c, sh, in, name, x[0], n, k, self_blk);
          }
          if (sd) c.line("))");
          break;
        }
        // a name the program defines nowhere, that a run-time accessor may answer (attr_* of names known at run time):
        // self's lookup (mrbbc_find) finds the accessor, and with none the call is a NoMethodError
        // a name the program defines nowhere, in a program with a method_missing: self's lookup (send's), and
        // method_missing(:name, *args) when nothing answers (lower_send's self call)
        if (sh.defined.count(name) == 0 && method_missing_call(sh, k, in.op == mrb::OP_SSENDB) &&
            !object_method(name) && !mruby_builtin_name(name)) {
          shadow_name.on = false;  // (looked up at run time: a computed define_method may give the name)
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          lower_send(c, sh, in, name, x[0], n, k, false, SendMode::kSelf);
          break;
        }
        // a class method of File or Dir (host_class_method) that a singleton method the program adds to the class calls bare
        // (tmpdir's `def self.mktmpdir ... mkdir(path, 0700)`): the host's call on self, which is NoMethodError for any other
        // receiver (mrbbc_host_const_send); of a name the program defines too, self's method of it comes first
        if (!self_blk && k == 0 && home != nullptr && sh.singleton_bodies.count(home) != 0 &&
            sh.lexical.count(home) != 0 && !g_module_mode) {
          const std::string &own = sh.lexical.at(home);
          if ((own == "File" || own == "Dir") && host_class_method(own, name, n, k)) {
            c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
            const std::string maybe = sh.host_const_maybe, recv = sh.host_const_recv;
            sh.host_const_recv.clear();
            sh.host_const_maybe = own;
            lower_send(c, sh, in, name, x[0], n, k, false, sh.defined.count(name) != 0 ? SendMode::kSelf : SendMode::kDirect);
            sh.host_const_recv = recv;
            sh.host_const_maybe = maybe;
            break;
          }
        }
        // a module: self's method of a name it defines nowhere is an earlier or later module's, or a native one, looked up at
        // run time as lower_send's calls with a receiver are
        // The same for a core class's public method (superclass, ancestors, wday, sysread ...) that the program does not define:
        // the core method of self or, when self's class has none, the NoMethodError of the explicit call on self. (A private
        // method of Kernel stays refused: the builtin is no method of a receiver.)
        // (One that mruby lacks, as Regexp#source, only in a method that a core class may have: a module's, a block's or its own.)
        // (And one that the prelude has a __super__ method of, in any body: `subclasses` in a class method.)
        const bool maybe_core = !core_super_name(sh, name).empty() ||
                                (home != nullptr && core_method_name(name) &&
                                 (core_self_method(sh, home) || sh.block_defs.count(home) != 0 ||
                                  (sh.method_class.count(home) != 0 && sh.module_bodies.count(sh.method_class.at(home)) != 0)));
        if ((g_module_mode || ((mruby_builtin_name(name) || maybe_core) && !kernel_method_name(name))) &&
            sh.defined.count(name) == 0 && !object_method(name)) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          lower_send(c, sh, in, name, x[0], n, k, self_blk, SendMode::kSelf);
          break;
        }
        if (sh.defined.count(name) == 0) {
          if ((!dyn_attr_call(sh, name, n, k, in.op == mrb::OP_SSENDB) && !dyn_dm_call(sh, name, n, k, in.op == mrb::OP_SSENDB)) ||
              object_method(name)) {
            // an Object or Kernel method, or an mruby builtin, may be a native one the closed program does not define: that stays a
            // refusal. Any other name the program does not define is no method of self in the closed world: the call raises
            // NoMethodError when it runs (mrbbc_self_undefined), with no lookup or fallback. A program that loads code it does
            // not compile in (g_loads_code) is not closed: the loaded file may define the name, as CRuby would find it.
            // A body with keyword parameters keeps the refusal too: mruby compiles a keyword default's read of an earlier
            // keyword (`j: k + 1`) as a self call, which is that local, not a method.
            Params kw_params;
            const bool keyword_body = in.op == mrb::OP_SSEND0 && body_params(irep, kw_params) && kw_params.kd > 0;
            if (object_method(name) || mruby_builtin_name(name) || kernel_method_name(name) || keyword_body || g_loads_code ||
                g_module_mode)
              refuse_method(name, "is not defined by the program (only the program's methods are lowered)");
            c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
            c.line("(eval (call void &\"mrbbc_self_undefined\" " + c.reg(x[0]) + " @\"" + symbol_data(sh, name) + "\"))");
            if (in.op == mrb::OP_SSENDB) emit_block_site(c, c.reg(x[0]), in.pc + in.len);
            shadow_name.on = false;
            break;
          }
          shadow_name.on = false;
        }
        // puts or print that the program defines on some class (a $stdout wrapper's): self's method of the name when it has
        // one (mrbbc_find_any), else Kernel's (lower_send's self call of puts, mrbbc_puts)
        if ((name == "puts" || name == "print") && k == 0 && in.op != mrb::OP_SSENDB) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          lower_send(c, sh, in, name, x[0], n, k, false, SendMode::kSelf);
          break;
        }
        const bool own_class_def = home != nullptr && sh.method_class.count(home) != 0 &&
                                   sh.class_defined.count(sh.method_class.at(home)) != 0 &&
                                   sh.class_defined.at(sh.method_class.at(home)).count(name) != 0;
        // an Object method that the program also defines on some class (`def class` in one class, `self.class` in another):
        // self's method of the name when it has one, else the builtin, as an explicit call on self (lower_send). Kernel's
        // functions stay refused: their builtins are not methods of a receiver.
        if (object_method(name) && !own_class_def && sh.defined.count(name) != 0 && in.op != mrb::OP_SSENDB &&
            n != 15 && k == 0 &&
            // (format and sprintf of no argument are no Kernel call, which needs a format string: the program's method)
            !(name == "p" || name == "puts" || name == "print" || name == "raise" || name == "new" ||
              ((name == "format" || name == "sprintf") && n != 0) || name == "loop" || name == "lambda" || name == "proc" || name == "block_given?" ||
              name == "require" || (name == "initialize" && !(kind == Kind::Class && n == 0)) || name == "send")) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          lower_send(c, sh, in, name, x[0], n, k, false, SendMode::kSelf);
          break;
        }
        if (object_method(name) && !own_class_def)
          refuse_method(name, "is an Object method, which a self call is not lowered for");
        const int direct_m = direct_self_target(sh, c, name, n, k, in.op == mrb::OP_SSENDB);
        // a self call that no method of self may answer, in a program that defines method_missing (a proxy's, or a class
        // rooted at BasicObject): the lookup, then self's method_missing (lower_send's dispatch miss), not the lookup's
        // NoMethodError (`def go = size` in a class whose method_missing forwards, another class defining `size`)
        // The same in a method of a core class the program reopens (or of a subclass of one): a name another class defines is the
        // builtin of an Array, a String, ... (`class Array; def second_half = drop(size / 2)` beside a class that defines drop).
        // A name that Enumerable or Comparable itself defines is the builtin of an Array too (`def inject(*args) = to_a...`).
        const bool core_module = own_class_def && core_module_body(sh, sh.method_class.at(home));
        // and in a method that a block defines (Regexp.class_eval { def x = source }), or of a module of the program, whose self may be such a value (`class Array; include M; end`, ARGV.extend(M))
        const bool module_self = !own_class_def && home != nullptr && k == 0 && n != 15 && core_method_name(name) &&
                                 (sh.block_defs.count(home) != 0 || (sh.method_class.count(home) != 0 && sh.module_bodies.count(sh.method_class.at(home)) != 0));
        const bool core_self = ((!own_class_def || core_module) && home != nullptr && core_self_method(sh, home)) || module_self;
        if (direct_m < 0 && (sh.defined.count("method_missing") != 0 || sh.basic_object || core_self) && sh.defined.count(name) != 0 &&
            name != "method_missing" && name != "respond_to_missing?" && name != "initialize" && name != "new" && (k == 0 || (core_self && in.op != mrb::OP_SSENDB)) &&
            (n != 15 || core_self) && !g_module_mode && sh.native_names.count(name) == 0 && vsites.calls.count(idx) == 0) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          lower_send(c, sh, in, name, x[0], n, k, in.op == mrb::OP_SSENDB, SendMode::kSelf);
          break;
        }
        // WORD_STORE_CALL: a callee that is one WORD_STORE of its parameters (word_store_callee). The runtime stores the word
        // when the String, the place and the value are what the store takes, and the value of the call is the String, as
        // bytesplice's is; otherwise it does nothing, and the call is made as anywhere, with every error it has. The runtime
        // reads the arguments from the frame, so none of them may be held unboxed. Part of CALL_INLINE (--no-inline-calls).
        if (direct_m >= 0 && g_inline_calls && g_coverage_map.empty() && (c.esc == nullptr || !esc_blocked(*c.esc, c.pc)) && k == 0 &&
            n == 3 && in.op != mrb::OP_SSENDB && !c.fret_meth && !c.fret_acc && c.spec_name != name && fret_site(idx) == 0 &&
            vsites.calls.count(idx) == 0) {
          const WordStoreCallee &w = word_store_callee(sh, direct_m);
          bool boxed = w.size != 0;
          for (unsigned r = x[0]; boxed && r <= x[0] + 3; ++r) boxed = unboxed.count(r) == 0 && flt_local.count(r) == 0;
          if (boxed) {
            const std::string slot = "wsc" + c.uniq();
            c.add_slot(slot, kV() * 4);
            std::string p[4];
            for (unsigned i = 0; i < 4; ++i) {
              p[i] = c.fresh();
              c.line("(let " + p[i] + " (ptr unsigned_char) (offset $\"" + slot + "\" " + num(kV() * i) + "))");
            }
            c.line("(copy " + vsize() + " " + p[0] + " " + c.reg(x[0] + w.str) + ")");
            c.line("(copy " + vsize() + " " + p[1] + " " + c.reg(x[0] + w.at) + ")");
            store_int_const(c, p[2], w.size);
            c.line("(copy " + vsize() + " " + p[3] + " " + c.reg(x[0] + w.value) + ")");
            const std::string got = c.fresh(), some = c.fresh();
            std::string &done = piece.far[idx];
            if (done.empty()) done = done_label(c);
            c.line("(let " + got + " int (call int &\"mrbbc_str_store\" " + p[0] + " (const int " + num(w.size) + ")))");
            // (the call's register takes the String before the test: a call that is made sets it again, and a copy is a
            // statement of its own for every emitter)
            c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + p[0] + ")");
            temp_answered(got, some, 0, done);
          }
        }
        // CALL_INLINE: a straight-line callee is lowered as its body (no lookup, no call, no frame of its own)
        if ((c.esc == nullptr || !esc_blocked(*c.esc, c.pc)) && k == 0 && n != 15 && in.op != mrb::OP_SSENDB &&
            !c.fret_meth && !c.fret_acc && c.spec_name != name &&
            emit_inline_call(c, sh, direct_m, name, x[0], /* recv */ 0, n, in)) {
          break;
        }
        const CallArgs ca = emit_call_args(c, "argv" + std::to_string(in.pc), c.reg(0), x[0], n, k, true);
        bool nb_unwind = false;
        std::set<int> cmret;
        if (compact_sends() && direct_m < 0 && n != 15 && k != 15 && !c.fret_meth && !c.fret_acc && c.spec_name != name &&
            mret_site(idx, name, cmret) == 0) {
          const std::string id = c.fresh();
          const bool has_blk = in.op == mrb::OP_SSENDB;
          emit_send_ic(c, id, 2, 0, false, 0, name, c.reg(x[0]), ca, n, k, has_blk ? c.reg(block_reg(x[0], n, k)) : "");
          esc_send_hook(c, id, name, x[0], n);
          emit_send_ic_tail(c, id, has_blk, c.reg(x[0]), in.pc + in.len, "");
          break;
        }
        // the block: the one the instruction passes (after the arguments), or nil
        if (g_shared_dispatch && g_no_ic && direct_m < 0) {
          sh.user_call_kw = true;
          sh.find_and_call = true;
          if (n != 15 && k != 15) {
            const int kw_v = k == 0 ? 0 : 1;
            const int meta = 8 | (kw_v << 4) | (static_cast<int>(n) << 6);
            if (in.op == mrb::OP_SSENDB) {
              sh.find_and_call_blk = true;
              c.line("(eval (call int &\"mrbbc_find_and_call_blk\" (const long " + std::to_string(meta) + ") " + c.reg(0) +
                     " " + c.reg(x[0]) + " " + ca.argv + " " + c.reg(block_reg(x[0], n, k)) + " " +
                     sym_send_arg(sh, name) + "))");
            } else {
              sh.find_and_call_nb = true;
              // NB_UNWIND (see lower_send): the result is the unwind flag
              nb_unwind = !(c.kind == Kind::Main && !sh.top_return);
              std::string call;
              if (ca.argv == c.reg(x[0])) {
                sh.find_and_call_nb4 = true;
                call = "(call int &\"mrbbc_find_and_call_nb4\" (const long " +
                       std::to_string(meta | (nb_unwind ? 1 << 10 : 0)) + ") " + c.reg(0) + " " +
                       ca.argv + " " + sym_send_arg(sh, name) + ")";
              } else {
                call = "(call int &\"mrbbc_find_and_call_nb\" (const long " +
                       std::to_string(meta | (nb_unwind ? 1 << 10 : 0)) + ") " + c.reg(0) + " " +
                       c.reg(x[0]) + " " + ca.argv + " " + sym_send_arg(sh, name) + ")";
              }
              if (nb_unwind) {
                const std::string r = c.fresh(), p = c.fresh();
                c.line("(let " + r + " int " + call + ")");
                c.line("(let " + p + " bool (ne int " + r + " (const int 0)))");
                emit_unwind_exit(c, p);
              } else {
                c.line("(eval " + call + ")");
              }
            }
          } else {
            const std::string blk =
                in.op == mrb::OP_SSENDB ? c.reg(block_reg(x[0], n, k)) : nil_block(c, "nil" + std::to_string(in.pc));
            c.line("(eval (call int &\"mrbbc_find_and_call\" (const long 8) " + c.reg(0) + " " + c.reg(x[0]) + " " +
                   ca.argv + " " + blk + " " + sym_send_arg(sh, name) + " " + ca.argc + " " + ca.kw + "))");
          }
        } else {
          const std::string id = c.fresh();
          const std::string blk =
              in.op == mrb::OP_SSENDB ? c.reg(block_reg(x[0], n, k)) : nil_block(c, "nil" + std::to_string(in.pc));
          std::string attr_self_done;  // (ATTR_SELF_SITE: the label the cell's read goes to, behind the call's code)
          if (direct_m >= 0) {
            // (the proof of direct_static_target: the method is the one this name is, so the branches test a constant)
            c.line("(let " + id + " int (const int " + num(direct_m) + "))");
            g_direct_sites.insert({&c.irep, in.pc});
          } else if (g_no_ic) {
            if (g_no_sym_names) {
              c.line("(let " + id + " int (call int &\"mrbbc_find_shared_i\" (const long 8) " + c.reg(0) + " " + c.reg(0) +
                     " " + sym_ns_arg(sh, name) + " " + ca.argc + " " + ca.kw + "))");
            } else {
              c.line("(let " + id + " int (call int &\"mrbbc_find\" " + c.reg(0) + " @\"" + symbol_data(sh, name) +
                     "\" " + ca.argc + " " + ca.kw + "))");
            }
          } else {
            const std::string ic = send_ic(sh), sym = sym_ns_arg(sh, name);  // (in this order: EVAL_ORDER)
            // ATTR_SELF_SITE: a call on self of no argument that may be a reader's has ATTR_SITE's cell and read before its
            // lookup, as a send with a receiver has (lower_send): the lookup's own cache is of one object, so a method that
            // runs on many objects (a Struct's own method reading its members) looked the reader up at every call. The cell
            // learns a public reader of a plain object of the class (mrbbc_attr_site_learn), which a call on self finds too.
            // Only SSEND0: a destructured SSEND (mret_site) reads its spread flag after the call, which the cell's read jumps over.
            if (g_attr_self_site && in.op == mrb::OP_SSEND0 && (kind == Kind::Method || kind == Kind::Block) && c.attr_cell.empty() &&
                ca.argv == c.reg(x[0]) && attr_site_wanted(sh, name, 0, 0, false, SendMode::kDirect)) {
              attr_self_done = done_label(c);
              c.attr_cell = attr_site_cell(sh);
              c.attr_sendic = ic;
              emit_attr_site(c, c.attr_cell, c.reg(x[0]), attr_self_done, c.fret_acc && c.fret_name == name && flt_inline());
            }
            emit_find_ic(c, id, c.reg(0), sym, ca.argc, ca.kw, ic, 0);
          }
          // the values of a multi_ret method destructured right after (mret_site): spread tells whether the method gave
          // them in R[a] .. R[a+n-1]; any other value is destructured there by mrbbc_aref_spread
          std::set<int> mret_ids;
          const unsigned nv = mret_site(idx, name, mret_ids);
          const std::string spread = nv != 0 ? c.fresh() : std::string();
          if (nv != 0) c.line("(let " + spread + " bool (const bool 0))");
          // literal array arguments not made (vargs_sites): the branches ask for them as values or make them
          const auto vcall = vsites.calls.find(idx);
          vtaken = vcall != vsites.calls.end();
          esc_send_hook(c, id, name, x[0], n);
          stk_send_hook(c, id, name, x[0], n, ca.argv);
          c.fe_defer = nv == 0 && in.op != mrb::OP_SSENDB;  // (FAST_ENTRY: its results go behind the test below)
          c.fe_recv_self = true;  // (FE_SELF_SITE: the vector's receiver is R(0), emit_call_args above)
          const bool shared_handled =
              emit_method_branches(c, sh, name, id, c.reg(x[0]), ca.argv, blk, ca.argc, ca.kw, nv != 0 ? &mret_ids : nullptr,
                                   spread, vtaken ? &vcall->second : nullptr);
          c.fe_recv_self = false;
          c.fe_defer = false;
          if (!attr_self_done.empty()) c.attr_cell.clear();
          // a module: self's method of the name may be another module's (a subclass's override defined later)
          if (g_module_mode && !shared_handled) emit_native_call(c, id, c.reg(x[0]), ca.argv, blk, ca.argc, ca.kw, k);
          // (the value the cell's read gave is a value as the call's: what destructures or tests it comes after)
          if (!attr_self_done.empty()) c.line("(label " + attr_self_done + ")");
          if (nv != 0) {
            emit_unwind_check(c);
            c.line("(if " + spread + " (then) (else (eval (call void &\"mrbbc_aref_spread\" " + c.reg(x[0]) + " (const long " +
                   num(nv) + ")))))");
            for (unsigned q = 0; q < nv; ++q) mret_arefs[insns[idx + 1 + q].pc] = x[0] + q;
            break;
          }
        }
        if (in.op == mrb::OP_SSENDB) {
          emit_block_site(c, c.reg(x[0]), in.pc + in.len);
        } else if (!nb_unwind) {
          emit_unwind_check(c);
        }
        fe_place_done(c);
        break;
      }
      case mrb::OP_SEND0:
      case mrb::OP_SEND:
        // WORD_LOAD: `s.byteslice(at, 4).unpack1("V")`: the word is read in place and the code goes past the unpack1, or the
        // three instructions run as anywhere
        // WORD_LOADS: `a, b, c = s.byteslice(at, 24).unpack("q<q<q<")`: the words are read in place into the AREFs' registers
        // and the code goes past the last AREF, or the instructions run as anywhere
        if (const std::vector<int> words = word_loads(idx); !words.empty()) {
          const std::size_t last = idx + 2 + words.size();
          std::string &done = piece.far[last];
          if (done.empty()) done = done_label(c);
          std::vector<std::string> dsts;
          std::string clears;
          for (std::size_t w = 0; w < words.size(); ++w) dsts.push_back(c.reg(insns[idx + 3 + w].args.at(0)));
          for (std::size_t j = idx + 1; j <= last; ++j) clears += piece_clear(j);
          emit_str_words(c, dsts, c.reg(x[0]), c.reg(x[0] + 1), c.reg(x[0] + 2), words, clears, "(goto " + done + ")");
        }
        if (const int word = word_load(idx); word != 0) {
          std::string &done = piece.far[idx + 2];
          if (done.empty()) done = done_label(c);
          emit_str_word(c, c.reg(x[0]), c.reg(x[0]), c.reg(x[0] + 1), c.reg(x[0] + 2), word & 0xff, (word & 0x100) != 0,
                        piece_clear(idx + 1) + piece_clear(idx + 2) + "(goto " + done + ")");
        }
        if (piece_next(idx) == Piece::kChr) temp_ahead("mrbbc_append_chr\" " + c.reg(x[0] - 1));  // PIECE: s << i.chr
        [[fallthrough]];
      case mrb::OP_SENDB: {
        // R[a] = R[a].Syms[b](R[a+1] .. R[a+n], then k keyword pairs) with c = n | k<<4; SENDB has the block after them. See
        // lower_send.
        const bool has_c = in.op != mrb::OP_SEND0;
        const unsigned n = has_c ? (x[2] & 0x0f) : 0;
        const unsigned k = has_c ? (x[2] >> 4) : 0;
        if (in.op == mrb::OP_SENDB) emit_to_block(c, insns, idx, block_reg(x[0], n, k), blk_holds);
        const CoreCall core(c, sh, method_name(x[1]), c.reg(x[0]));
        const std::string &name = core.name;
        if (core.on && k == 0 && ((name == "[]" && n == 1) || (name == "[]=" && n == 2))) {  // (GETIDX's and SETIDX's calls)
          if (n == 1) c.line("(eval (call void &\"mrbbc_getidx\" " + c.reg(x[0]) + " " + c.reg(x[0]) + " " + c.reg(x[0] + 1) + "))");
          else c.line("(eval (call void &\"mrbbc_setidx\" " + c.reg(x[0]) + " " + c.reg(x[0] + 1) + " " + c.reg(x[0] + 2) + "))");
          emit_unwind_check(c);
          if (n == 2) c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(x[0] + 2) + ")");  // (the call's value: the value set)
          break;
        }
        // A blockless map, each, select, filter, reject, filter_map or flat_map is an Enumerator in CRuby. Where the next call
        // on it is with_index(offset) or each_with_index with a block (`xs.map.with_index { |x, i| }`), the two are one loop
        // (mrbbc_with_index, at the with_index's site): the blockless call emits nothing, its register keeps the receiver. Only
        // the block literal and loads of other registers may come between, with no jump landing there. Any other use of the
        // blockless call is an Enumerator (ENUM_SITE, or below).
        // (each_line also beside a program's own, as StringIO's: mrbbc_with_index refuses a receiver that is not a String)
        int fused_kind = -1;
        std::size_t fused = SIZE_MAX;
        if ((in.op == mrb::OP_SEND0 || (in.op == mrb::OP_SEND && n == 0)) && k == 0 &&
            (sh.defined.count(name) == 0 || name == "each_line")) {
          fused_kind = name == "each_line" ? kWiEachLine : name == "map" ? kWiMap : name == "each" ? kWiEach : (name == "select" || name == "filter") ? kWiSelect :
                         name == "reject" ? kWiReject : name == "filter_map" ? kWiFilterMap : name == "flat_map" ? kWiFlatMap : -1;
          for (std::size_t j = idx + 1; fused_kind >= 0 && j < insns.size() && j <= idx + 8; ++j) {
            const mrb::Insn &nx = insns[j];
            if (nx.args.empty()) break;
            if (nx.op == mrb::OP_BLOCK || is_load_or_move(nx.op)) {
              if (nx.args[0] == x[0]) break;
              continue;
            }
            if (nx.op == mrb::OP_SENDB && nx.args.size() >= 3 && nx.args[0] == x[0]) {
              const std::string nn = method_name(nx.args[1]);
              const unsigned nn_n = nx.args[2] & 0x0f, nn_k = nx.args[2] >> 4;
              if (nn_k == 0 && ((nn == "with_index" && nn_n <= 1) || (nn == "each_with_index" && nn_n == 0)) &&
                  sh.defined.count(nn) == 0)
                fused = j;
            }
            break;
          }
          if (fused != SIZE_MAX) {
            for (const mrb::Insn &jmp : insns) {
              if (!is_jump_op(jmp.op)) continue;
              const std::uint32_t off = (jmp.op == mrb::OP_JMP || jmp.op == mrb::OP_JMPUW) ? jmp.args.at(0) : jmp.args.at(1);
              const std::size_t t = jump_target(jmp, s16(off));
              if (t > in.pc && t <= insns[fused].pc) {
                fused = SIZE_MAX;
                break;
              }
            }
          }
        }
        // (ENUM_SITE, in a program with the prelude: any of enum_site_args whose value is kept)
        if (fused == SIZE_MAX && in.op != mrb::OP_SENDB && k == 0 && n < 15 && idx + 1 < insns.size() && ((enum_site_args(sh, name) >> n) & 1) != 0 &&
            kept_enum_site(sh, irep, insns, idx)) {
          const CallArgs ca = emit_call_args(c, "esargv" + std::to_string(in.pc), c.reg(x[0]), x[0], n, 0);
          const std::string made = c.fresh(), isk = c.fresh();
          c.line("(let " + made + " long (call long &\"mrbbc_enum_site\" " + c.reg(x[0]) + " " + ca.argv + " " + ca.argc + " " +
                 sym_cstr(sh, name) + "))");
          c.line("(let " + isk + " bool (ne long " + made + " (const long 0)))");
          c.line("(if " + isk + " (then");
          emit_unwind_check(c);
          if (opnd_done.empty()) opnd_done = done_label(c);
          c.line("(goto " + opnd_done + ")))");
        }
        if (enumerable_call(sh, name) || redef_each_call(irep, name)) {
          const auto rf = tyf[idx].find(x[0]);
          const bool core_recv = rf != tyf[idx].end() &&
              (rf->second == kTyArr || rf->second == kTyHsh || rf->second == kTyStr || rf->second == kTyRng ||
               ty_is_arrs(rf->second));
          if (!core_recv || redef_each_call(irep, name)) {
            c.line("(eval (call long &\"" + std::string(enum_wrap_name(irep, name)) + "\" " + c.reg(x[0]) + " " + sym_cstr(sh, name) + "))");
            emit_unwind_check(c);
          }
        }
        SendMode by_name = SendMode::kDirect;
        if (g_enumerable_mixin && (sh.enumerable || sh.structs || (g_redef.each_mask != 0 && g_redef_runtime.count(&irep) == 0)) &&
            (sh.defined.count(name) == 0 || g_redef.each_mask != 0) && send_family(name, by_name) && n >= 1 &&
            n != 15) {
          c.line("(eval (call long &\"mrbbc_enum_wrap_dyn\" " + c.reg(x[0]) + " " + c.reg(x[0] + 1) + "))");
          emit_unwind_check(c);
        }
        emit_gem_guard(c, c.reg(x[0]), name);
        if (!g_module_mode && (kind == Kind::Main || kind == Kind::Class) && k == 0 && n != 15 &&
            in.op != mrb::OP_SENDB && vsites.calls.count(idx) == 0 &&
            emit_direct_self_def(idx, name, x[0], n, x[0])) break;

        // recv.to_enum(:m, args).each { ... } or .map { ... } (enum_each_site): the call is made at the consumer, its arguments kept
        // in a slot (as a self call's to_enum is, above)
        if ((name == "to_enum" || name == "enum_for") && sh.defined.count(name) == 0 && sh.native_names.count(name) == 0 &&
            k == 0 && n != 15 && n <= 14 && in.op != mrb::OP_SENDB) {
          if (const std::size_t e = enum_each_site(insns, irep, idx)) {
            const CallArgs ca = emit_call_args(c, "eargv" + std::to_string(in.pc), c.reg(x[0]), x[0], n, 0);
            sh.enum_each[{&irep, insns[e].pc}] = {ca.argv, ca.argc};
            if (sym_at(irep, insns[e].args[1], insns[e].pc) == "map") sh.enum_map.insert({&irep, insns[e].pc});
            break;
          }
        }
        // to_enum(:m, args).each { ... } (Shared::enum_each): m of the to_enum's receiver with the block (mrbbc_enum_each)
        {
          auto ee = sh.enum_each.find({&irep, in.pc});
          if (ee != sh.enum_each.end()) {
            c.line("(eval (call void &\"" + std::string(sh.enum_map.count({&irep, in.pc}) != 0 ? "mrbbc_enum_map" : "mrbbc_enum_each") +
                   "\" " + c.reg(x[0]) + " " + ee->second.first + " " + ee->second.second +
                   " " + c.reg(block_reg(x[0], 0, 0)) + "))");
            emit_block_site(c, c.reg(x[0]), in.pc + in.len);
            break;
          }
        }
        // b.call(args) on the block parameter (block_param_unread): a yield of the block, as BLKCALL, through mrbbc_call_block;
        // recv.call(args) for a name the program does not define: a lambda or block value is called (mrbbc_call_any), and any
        // other receiver is NoMethodError (no value of the subset has a call of its own)
        const bool blk_call = (in.op == mrb::OP_SEND || in.op == mrb::OP_SEND0) && k == 0 && name == "call" && blk_holds.count(x[0]) != 0;
        const bool any_call = (in.op == mrb::OP_SEND || in.op == mrb::OP_SEND0) && k == 0 && name == "call" && sh.defined.count(name) == 0;
        if ((blk_call || any_call) && n == 15) {
          // a splat of arguments (`d.call(*args)`): the vector the runtime builds of the Array's elements
          sh.shadow.insert(name);
          if (g_r2k && !blk_call) {
            const CallArgs ca = emit_call_args(c, "argv" + std::to_string(in.pc), c.reg(x[0]), x[0], n, k, false, true);
            const std::string id = c.fresh(), go = c.fresh();
            sh.param_shapes = true;
            sh.user_call_kw = true;
            c.line("(let " + id + " int (call int &\"mrbbc_call_r2k\" " + c.reg(x[0]) + " " + ca.argv + " " + ca.argc + " " +
                   c.reg(x[0]) + " " + ca.kw + " @\"mrbbc_blk_shapes\"))");
            const std::string nb = nil_block(c, "ckrnil" + std::to_string(in.pc));
            c.line("(let " + go + " bool (lt.s int " + id + " (const int 0)))");
            c.line("(if " + go + " (then) (else (eval (call void &\"mrbbc_user_call_kw\" " + id + " " + c.reg(x[0]) + " " + ca.argv +
                   " " + nb + " " + ca.argc + " " + ca.kw + "))))");
            emit_unwind_check(c);
            break;
          }
          const CallArgs ca = emit_call_args(c, "argv" + std::to_string(in.pc), c.reg(x[0]), x[0], n, k);
          c.line("(eval (call void &\"" + std::string(blk_call ? "mrbbc_call_block" : "mrbbc_call_any") + "\" " + c.reg(x[0]) + " " +
                 c.reg(x[0]) + " " + ca.argv + " " + ca.argc + "))");
          emit_unwind_check(c);
          break;
        }
        if (blk_call && n != 15 && pblk_direct(c, in.pc, x[0], n, true)) break;  // (a second entry's b.call, pblk_direct)
        if (blk_call || any_call) {
          sh.shadow.insert(name);
          const std::string argv = "argv" + std::to_string(in.pc);
          c.add_slot(argv, kV() * (static_cast<std::size_t>(n) + 1));
          for (unsigned i = 1; i <= n; ++i) {
            const std::string p = c.fresh();
            c.line("(let " + p + " (ptr unsigned_char) (offset $\"" + argv + "\" " + num(kV() * i) + "))");
            c.line("(copy " + vsize() + " " + p + " " + c.reg(x[0] + i) + ")");
          }
          c.line("(eval (call void &\"" + std::string(blk_call ? "mrbbc_call_block" : "mrbbc_call_any") + "\" " + c.reg(x[0]) + " " + c.reg(x[0]) + " $\"" + argv +
                 "\" (const long " + num(n) + ")))");
          emit_unwind_check(c);
          break;
        }
        // recv.call(args) { ... } for a name the program does not define: the block value is yielded and handed the block, its
        // &b parameter (mrbbc_call_any_blk); a break out of that block ends this call
        if (in.op == mrb::OP_SENDB && k == 0 && n <= 14 && name == "call" && sh.defined.count(name) == 0) {
          sh.shadow.insert(name);
          const std::string argv = "argv" + std::to_string(in.pc);
          c.add_slot(argv, kV() * (static_cast<std::size_t>(n) + 1));
          for (unsigned i = 1; i <= n; ++i) {
            const std::string p = c.fresh();
            c.line("(let " + p + " (ptr unsigned_char) (offset $\"" + argv + "\" " + num(kV() * i) + "))");
            c.line("(copy " + vsize() + " " + p + " " + c.reg(x[0] + i) + ")");
          }
          c.line("(eval (call void &\"mrbbc_call_any_blk\" " + c.reg(x[0]) + " " + c.reg(x[0]) + " $\"" + argv + "\" (const long " +
                 num(n) + ") " + c.reg(block_reg(x[0], n, k)) + "))");
          emit_block_site(c, c.reg(x[0]), in.pc + in.len);
          break;
        }
        // the class variable test of defined?(@@x): the scope in R[a] (its receiver), the Symbol in R[a+1]
        if (name == "class_variable_defined?" && in.op == mrb::OP_SEND && n == 1 && k == 0 && sh.defined.count(name) == 0) {
          sh.shadow.insert(name);
          c.line("(eval (call void &\"mrbbc_cvar_defined\" " + c.reg(x[0]) + " " + c.reg(x[0]) + " " + c.reg(x[0] + 1) + "))");
          break;
        }
        if (fused != SIZE_MAX) {  // (a blockless iterator and the with_index after it, one loop: above)
          if (sh.defined.count(name) == 0) sh.shadow.insert(name);
          sh.with_index_sites[{&irep, insns[fused].pc}] = fused_kind;
          break;
        }
        // A blockless each, each_with_index, each_entry or map whose Enumerator is kept in a local or stepped (kept_enum_site):
        // the Enumerator of to_enum(:name) for an Array, a Hash or a Range (mrbbc_enum_kept; any other receiver, or one with a
        // method of the program by the name, takes the call below). A blockless select, reject, filter_map or flat_map (and their
        // aliases) always is: no Array stands for it. What the program does not define, but for each and each_with_index, has no
        // call below.
        const bool pick = blockless_pick(name);
        if ((in.op == mrb::OP_SEND0 || (in.op == mrb::OP_SEND && n == 0)) && k == 0 &&
            (name == "each" || name == "each_with_index" || name == "each_entry" || name == "map" || name == "collect" ||
             pick) &&
            (pick || kept_enum_site(sh, irep, insns, idx))) {
          const std::string kept = c.fresh(), isk = c.fresh();
          c.line("(let " + kept + " long (call long &\"mrbbc_enum_kept\" " + c.reg(x[0]) + " " + sym_cstr(sh, name) + "))");
          c.line("(let " + isk + " bool (ne long " + kept + " (const long 0)))");
          if (name != "each" && name != "each_with_index" && sh.defined.count(name) == 0 && sh.native_names.count(name) == 0 && !g_module_mode) {
            // (any other receiver: to_enum's own refusal)
            sh.shadow.insert(name);
            c.line("(if " + isk + " (then) (else");
            emit_blockless_enum(c, sh, name, x[0], in.pc);
            c.line("))");
            emit_unwind_check(c);
            break;
          }
          if (idx + 1 < insns.size()) {
            c.line("(if " + isk + " (then");
            emit_unwind_check(c);
            // (past the call: the next instruction may be outside this rescue region, in another function)
            if (opnd_done.empty()) opnd_done = done_label(c);
            c.line("(goto " + opnd_done + ")))");
          }
        }
        // A blockless each_char is an Enumerator in CRuby; it is lowered only where the next call consumes it (all?, map or
        // select of the same register, the chains of the native worlds). Any other use is refused, not approximated. A
        // blockless each_with_index or with_index (no offset) right after it, whose Enumerator the next instruction makes a
        // Hash of with to_h (`KEYS.each_char.with_index.to_h`), consumes it too: the three are the [char, index] pairs
        // and their Hash (char_index_sites, enum_pairs).
// A blockless Integer#times or String#each_byte whose Enumerator the next send on the same register consumes (map,
// each, select, each_slice, ... with a block, or to_a): the Array of its values, 0...n or the bytes (kMTimesAry,
// kMBytes), as each_char's approximation is. Any other use is refused.
if ((name == "times" || name == "each_byte") && in.op == mrb::OP_SEND0 && n == 0 && k == 0 && sh.defined.count(name) == 0) {
  bool consumed = false;
  for (std::size_t j = idx + 1; j < insns.size() && j <= idx + 4; ++j) {
    const mrb::Insn &nx = insns[j];
    // (a MOVE of the register keeps the Enumerator, `e = s.each_byte`: it is not consumed)
    if (nx.op == mrb::OP_MOVE && (nx.args[0] == x[0] || nx.args[1] == x[0])) break;
    if (nx.op == mrb::OP_BLOCK || nx.op == mrb::OP_MOVE || nx.op == mrb::OP_LOADSYM || nx.op == mrb::OP_SYMBOL ||
        nx.op == mrb::OP_LOADINEG || (nx.op >= mrb::OP_LOADI__1 && nx.op <= mrb::OP_LOADI_7) ||
        nx.op == mrb::OP_LOADI8 || nx.op == mrb::OP_LOADI16)
      continue;
    if ((nx.op == mrb::OP_SEND0 || nx.op == mrb::OP_SEND || nx.op == mrb::OP_SENDB) && nx.args.size() >= 2 &&
        nx.args[0] == x[0]) {
      const std::string nn = method_name(nx.args[1]);
      static const std::set<std::string> consumers = {"map", "each", "select", "filter_map", "flat_map", "each_slice",
                                                      "each_with_index", "to_a", "sum", "reject", "collect"};
      consumed = consumers.count(nn) != 0 && sh.defined.count(nn) == 0 && (nn == "to_a" || nx.op == mrb::OP_SENDB);
    }
    break;
  }
  // a times no consumer here takes goes on to the times check below (all?, any?, find, inject, ...), which lowers or refuses it
  if (!consumed && name == "each_byte") {
    emit_blockless_enum(c, sh, name, x[0], in.pc);
    emit_unwind_check(c);
    break;
  }
  if (consumed) {
    lower_send(c, sh, in, name == "times" ? "__times_ary" : "bytes", x[0], n, k, false, SendMode::kDirect);
    break;
  }
}
        if ((name == "each_char" || name == "each_line") && in.op == mrb::OP_SEND0 && n == 0 && k == 0 &&
            sh.defined.count(name) == 0) {
          bool consumed = false;
          auto send0_on = [&](std::size_t j, const char *want) {
            return j < insns.size() && insns[j].op == mrb::OP_SEND0 && insns[j].args.size() >= 2 &&
                   insns[j].args[0] == x[0] && method_name(insns[j].args[1]) == want && sh.defined.count(want) == 0;
          };
          // or the block call right after (its BLOCK first) of the pairs: sum, map, each, ... (`each_char.with_index.sum { |c, i| }`)
          auto pairs_block_call = [&](std::size_t j) {
            static const std::set<std::string> consumers = {"map", "each", "select", "sum", "filter_map", "flat_map", "reject",
                                                            "all?", "any?", "count", "find", "each_with_object", "to_h"};
            return j + 1 < insns.size() && insns[j].op == mrb::OP_BLOCK && insns[j + 1].op == mrb::OP_SENDB &&
                   insns[j + 1].args[0] == x[0] && consumers.count(method_name(insns[j + 1].args[1])) != 0 &&
                   sh.defined.count(method_name(insns[j + 1].args[1])) == 0;
          };
          const bool pairs_to_h = send0_on(idx + 2, "to_h");
          if (name == "each_char" && (send0_on(idx + 1, "with_index") || send0_on(idx + 1, "each_with_index")) &&
              (pairs_to_h || pairs_block_call(idx + 2))) {
            const std::size_t last = pairs_to_h ? idx + 2 : idx + 3;
            bool landing = false;
            for (const mrb::Insn &jmp : insns) {
              if (!is_jump_op(jmp.op)) continue;
              const std::uint32_t off = (jmp.op == mrb::OP_JMP || jmp.op == mrb::OP_JMPUW) ? jmp.args.at(0) : jmp.args.at(1);
              const std::size_t t = jump_target(jmp, s16(off));
              if (t > in.pc && t <= insns[last].pc) landing = true;
            }
            if (!landing) {
              consumed = true;
              if (method_name(insns[idx + 1].args[1]) == "with_index") sh.char_index_sites.insert({&irep, insns[idx + 1].pc});
            }
          }
          // the next send (past the block literal of an all? { } and any moves): its receiver must be this register
          for (std::size_t j = idx + 1; j < insns.size() && j <= idx + 4 && !consumed; ++j) {
            const mrb::Insn &nx = insns[j];
            // (a MOVE of the register keeps the Enumerator, `e = s.each_char`: it is not consumed)
            if (nx.op == mrb::OP_MOVE && (nx.args[0] == x[0] || nx.args[1] == x[0])) break;
            if (nx.op == mrb::OP_BLOCK || nx.op == mrb::OP_MOVE || nx.op == mrb::OP_LOADSYM || nx.op == mrb::OP_SYMBOL) continue;
            if ((nx.op == mrb::OP_SEND0 || nx.op == mrb::OP_SEND || nx.op == mrb::OP_SENDB) && nx.args.size() >= 2 &&
                nx.args[0] == x[0]) {
              const std::string nn = method_name(nx.args[1]);
              consumed = nn == "all?" || nn == "map" || nn == "select" ||
                         (name == "each_line" && (nn == "any?" || nn == "each" || nn == "find" || nn == "to_a"));
            }
            break;
          }
          if (!consumed) {
            emit_blockless_enum(c, sh, name, x[0], in.pc);
            emit_unwind_check(c);
            break;
          }
        }
        // A blockless Integer#times is an Enumerator in CRuby; it is lowered as the Array 0...n (times_plain) only where the
        // next call on the same register gives the same result on that Array (`n.times.all? { |i| }`, `n.times.map { }`,
        // `n.times.to_a`): only the block literal and loads into other registers may come between, with no jump landing
        // there. A call whose result is the receiver (each, each_with_index, each_slice) or that would see the Enumerator
        // itself is not one; any other use is refused, not approximated.
        if (name == "times" && (in.op == mrb::OP_SEND0 || in.op == mrb::OP_SEND) && n == 0 && k == 0 && sh.defined.count(name) == 0) {
          static const std::set<std::string> times_consumers = {
              "all?", "any?", "none?", "one?", "map", "collect", "flat_map", "filter_map", "select", "filter", "reject",
              "find", "detect", "find_index", "to_a", "entries", "sum", "count", "inject", "reduce", "each_with_object",
              "min_by", "max_by", "sort_by", "group_by", "partition", "take_while", "drop_while"};
          std::size_t user = SIZE_MAX;
          bool landing = false;
          for (std::size_t j = idx + 1; j < insns.size() && j <= idx + 8; ++j) {
            const mrb::Insn &nx = insns[j];
            if (nx.args.empty()) break;
            if (nx.op == mrb::OP_BLOCK || nx.op == mrb::OP_SYMBOL || nx.op == mrb::OP_ARRAY || nx.op == mrb::OP_ARRAY2 ||
                is_load_or_move(nx.op)) {
              // neither written nor copied (a MOVE from it, an Array literal of it): the Array must not outlive the call
              const std::uint32_t r = x[0];
              if (nx.args[0] == r || (nx.op == mrb::OP_MOVE && nx.args.size() >= 2 && nx.args[1] == r) ||
                  (nx.op == mrb::OP_ARRAY && nx.args.size() >= 2 && r >= nx.args[0] && r < nx.args[0] + nx.args[1]) ||
                  (nx.op == mrb::OP_ARRAY2 && nx.args.size() >= 3 && r >= nx.args[1] && r < nx.args[1] + nx.args[2]))
                break;
              continue;
            }
            if ((nx.op == mrb::OP_SEND0 || nx.op == mrb::OP_SEND || nx.op == mrb::OP_SENDB) && nx.args.size() >= 2 &&
                nx.args[0] == x[0] && (nx.op == mrb::OP_SEND0 || (nx.args.size() >= 3 && (nx.args[2] >> 4) == 0))) {
              const std::string nn = method_name(nx.args[1]);
              if (times_consumers.count(nn) != 0 && sh.defined.count(nn) == 0) user = j;
            }
            break;
          }
          if (user != SIZE_MAX) {
            for (const mrb::Insn &jmp : insns) {
              if (!is_jump_op(jmp.op)) continue;
              const std::uint32_t off = (jmp.op == mrb::OP_JMP || jmp.op == mrb::OP_JMPUW) ? jmp.args.at(0) : jmp.args.at(1);
              const std::size_t t = jump_target(jmp, s16(off));
              if (t > in.pc && t <= insns[user].pc) landing = true;
            }
          }
          if (user == SIZE_MAX || landing) {
            // any other use (kept in a variable, passed on, an inject or each_slice on it): the Enumerator of to_enum(:times)
            emit_blockless_enum(c, sh, name, x[0], in.pc);
            emit_unwind_check(c);
            break;
          }
        }
        if (const auto it = iter_sites.find(in.pc); it != iter_sites.end()) {
          const IterSite site = vrest_iter(c, vrest, it->second, in.pc);
          emit_iter_inline(c, sh, site, x[0], in.pc + in.len, [&] {
            emit_iter_closure(c, sh, it->second, block_reg(x[0], n, k));
            lower_send(c, sh, in, name, x[0], n, k, true, self_receiver(insns, idx, x[0]) ? SendMode::kSelf : SendMode::kDirect);
          }, [&](const std::string &slot) {
            // VEC_LOOPS: the block's first iterations as chunks in this frame (mrb_lower_vec.hpp)
            if (!unboxed.empty()) return;
            for (const VecLoop &vl : vec_block_loops(sh, irep, site, x[0], kind == Kind::Block)) {
              std::map<std::uint32_t, std::string> flags;  // (unboxed Float locals)
              for (std::uint32_t r : vl.reads) {
                if (const auto f = flt_local.find(r); f != flt_local.end()) flags[r] = f->second.flag;
              }
              emit_vec_loop(c, sh, vl, flags, slot);
            }
          });
          break;
        }
        SendMode mode = SendMode::kDirect;
        if (in.op == mrb::OP_SENDB && kind == Kind::Method && pr.blk && blk_holds.count(block_reg(x[0], n, k)) != 0) {
          // h(&b): the block parameter is passed on; the method's block (%2) is copied into the block register it names
          c.line("(copy " + vsize() + " " + c.reg(block_reg(x[0], n, k)) + " %2)");
        }
        if (send_family(name, mode)) {
          // send, __send__ and public_send of a receiver that has no method of the name (a class, an object of a class that
          // does not define it) are the builtin when the program defines the name for other classes (concurrent-ruby's Agent#send):
          // the receiver's lookup comes first, and the family answers when it finds none
          bool open = false;
          if (sh.defined.count(name) != 0 && !g_module_mode) {
            const CallArgs ca = emit_call_args(c, "sfargv" + std::to_string(in.pc), c.reg(x[0]), x[0], n, k);
            const std::string id = c.fresh(), missing = c.fresh();
            const std::string blk = in.op == mrb::OP_SENDB ? c.reg(block_reg(x[0], n, k)) : nil_block(c, "sfnil" + std::to_string(in.pc));
            if (g_no_ic) {
              c.line("(let " + id + " int (call int &\"" + sym_ns_fn("mrbbc_find_send_self") + "\" " + c.reg(0) + " " + c.reg(x[0]) + " " + sym_ns_arg(sh, name) +
                     " " + ca.argc + " " + ca.kw + "))");
            } else {
              const std::string ic = send_ic(sh), sym = sym_ns_arg(sh, name);  // (in this order: EVAL_ORDER)
              c.line("(let " + id + " int (call int &\"" + sym_ns_fn("mrbbc_find_ic") + "\" (const int 1) " + c.reg(x[0]) + " " +
                     sym + " " + ca.argc + " " + ca.kw + " " + ic + "))");
            }
            c.fe_defer = in.op != mrb::OP_SENDB;
            emit_method_branches(c, sh, name, id, c.reg(x[0]), ca.argv, blk, ca.argc, ca.kw);
            c.fe_defer = false;
            if (in.op == mrb::OP_SENDB) emit_block_site(c, c.reg(x[0]), in.pc + in.len);
            else emit_unwind_check(c);
            fe_place_done(c);
            c.line("(let " + missing + " bool (lt.s int " + id + " (const int 0)))");
            c.line("(if " + missing + " (then");
            open = true;
          }
          lower_send_family(c, sh, in, irep, insns, idx, mode, name, x[0], n, k, in.op == mrb::OP_SENDB);
          if (open) c.line("))");
        } else {
          const bool closed = in.op == mrb::OP_SENDB && name == "new" && (n == 0 || n == 1) && k == 0 &&
                              send_block_closed(irep, insns, idx, block_reg(x[0], n, k));
          vargs_send_begin(c, vsites, idx);  // a receiver's call with fused array arguments (vargs_sites)
          lower_send(c, sh, in, name, x[0], n, k, in.op == mrb::OP_SENDB,
                     self_receiver(insns, idx, x[0]) ? SendMode::kSelf : SendMode::kDirect, "", closed);
          vtaken = vargs_send_end(c);
        }
        break;
      }
      case mrb::OP_GETCV:
      case mrb::OP_SETCV: {
        // R[a] = @@Syms[b] (GETCV), or @@Syms[b] = R[a] (SETCV), of the class the body is written in (emit_cvar_scope)
        const std::string cls = emit_cvar_scope(c, sh, irep);
        const std::string sym = "@\"" + symbol_data(sh, sym_at(irep, x[1], in.pc)) + "\"";
        if (in.op == mrb::OP_GETCV) {
          c.line("(eval (call void &\"mrbbc_getcv\" " + c.reg(x[0]) + " " + cls + " " + sym + "))");
        } else {
          c.line("(eval (call void &\"mrbbc_setcv\" " + cls + " " + sym + " " + c.reg(x[0]) + "))");
        }
        break;
      }
      case mrb::OP_GETIV:
      case mrb::OP_SETIV: {
        // R[a] = self.@Syms[b] (GETIV), or self.@Syms[b] = R[a] (SETIV); self is R(0): the main object at the top level
        const std::string raw = sym_at(irep, x[1], in.pc);
        // (in a `class << self` body of a class, R(0) is the class but the body's self is its singleton class)
        if (kind == Kind::Class && sh.sclass_self.count(&irep) != 0) {
          const std::string meta = "scliv" + std::to_string(in.pc);
          c.add_slot(meta, kV());
          c.line("(eval (call void &\"mrbbc_singleton_class\" $\"" + meta + "\" " + c.reg(0) + "))");
          if (in.op == mrb::OP_GETIV)
            c.line("(eval (call void &\"mrbbc_getiv\" " + c.reg(x[0]) + " $\"" + meta + "\" " + sym_cstr(sh, raw) + "))");
          else
            c.line("(eval (call void &\"mrbbc_setiv\" $\"" + meta + "\" " + sym_cstr(sh, raw) + " " + c.reg(x[0]) + "))");
          break;
        }
        const std::string sym = sym_ns_arg(sh, raw);
        if (g_no_ic) {
          const long fslot = ivar_flat_slot(sh, c, irep, raw);
          if (fslot >= 0) {
            const std::string j = "(const int " + std::to_string(fslot) + ")";
            if (in.op == mrb::OP_GETIV)
              c.line("(eval (call void &\"mrbbc_getiv_f\" " + c.reg(x[0]) + " " + c.reg(0) + " " + j + "))");
            else
              c.line("(eval (call void &\"mrbbc_setiv_f\" " + c.reg(0) + " " + c.reg(x[0]) + " " + j + "))");
            break;
          }
          const std::string name = sym_iv_arg(sh, raw);
          // IVAR_LAYOUT (--ivar-slot-hints): self is an instance of the class the body is a method of, or of a subclass,
          // whose layout most likely has the name where the class's does (mrbbc_getiv_s checks it)
          long slot = -1;
          if (g_sym_ids && g_ivar_slot_hints && !(g_strip_symtab && sh.keep_names.count(raw) != 0)) {
            const auto self_cls = g_ivar_self.find(&irep);
            const auto lay = self_cls == g_ivar_self.end() ? g_ivar_layout.end() : g_ivar_layout.find(self_cls->second);
            if (lay != g_ivar_layout.end()) {
              const auto at = std::find(lay->second.begin(), lay->second.end(), raw);
              if (at != lay->second.end()) slot = at - lay->second.begin();
            }
          }
          // IVAR_MODULE: a method or block of a module, with the slot every receiver's layout has the name at
          if (slot < 0) slot = module_slot_hint(sh, module_of_body(&irep), raw);
          if (slot >= 0) {
            const std::string j = "(const int " + std::to_string(slot) + ")";
            if (in.op == mrb::OP_GETIV)
              c.line("(eval (call void &\"mrbbc_getiv_s\" " + c.reg(x[0]) + " " + c.reg(0) + " " + name + " " + j + "))");
            else
              c.line("(eval (call void &\"mrbbc_setiv_s\" " + c.reg(0) + " " + name + " " + c.reg(x[0]) + " " + j + "))");
          } else if (in.op == mrb::OP_GETIV) {
            c.line("(eval (call void &\"" + sym_iv_fn(sh, raw, "mrbbc_getiv") + "\" " + c.reg(x[0]) + " " + c.reg(0) + " " + name + "))");
          } else {
            c.line("(eval (call void &\"" + sym_iv_fn(sh, raw, "mrbbc_setiv") + "\" " + c.reg(0) + " " + name + " " + c.reg(x[0]) + "))");
          }
        } else {
          const std::string ic = ivar_ic(sh);
          const long dj = c.ivar_ok.empty() ? -1 : ivar_family_slot(c.ivar_cref, raw);
          const bool reader = c.kind == Kind::Method && !c.fret.empty() && fret_reader_body(c.irep);
          if (dj >= 0 && in.op == mrb::OP_GETIV && !reader) {
            // (the site's pair is made here and set by the read: no way but the runtime's read goes through its state)
            const bool own_pair = getiv_here && flt_inline() && g_rt_direct;
            if (own_pair) {
              getiv_pair = unboxed_pair(c);
              getiv_paired = true;
            }
            emit_getiv_direct(c, c.ivar_ok, c.reg(0), dj, c.reg(x[0]),
                              "(eval (call void &\"" +
                                  sym_ns_fn(getiv_here && flt_inline() ? "mrbbc_getiv_ic_give" : "mrbbc_getiv_ic") + "\" " +
                                  c.reg(x[0]) + " " + c.reg(0) + " " + sym + " " + ic + "))",
                              getiv_here && flt_inline(), own_pair ? &getiv_pair : nullptr, c.ivar_obj);
          } else if (dj >= 0 && in.op == mrb::OP_SETIV && unboxed.find(x[0]) == unboxed.end()) {
            emit_setiv_direct(c, c.ivar_ok, c.reg(0), dj, c.reg(x[0]),
                              "(eval (call void &\"" + sym_ns_fn("mrbbc_setiv_ic") + "\" " + c.reg(0) + " " + sym + " " +
                                  c.reg(x[0]) + " " + ic + "))",
                              c.ivar_obj);
          } else if (in.op == mrb::OP_GETIV) {
            if (!emit_reader_getiv(c, ic, c.reg(x[0]), sym)) emit_getiv(c, ic, c.reg(x[0]), c.reg(0), sym, getiv_here);
          } else if (const auto u = unboxed.find(x[0]); u != unboxed.end()) {
            // an operator's unboxed result: the node keeps the double (Floats across calls)
            if (dj >= 0) {
              // (a register that holds no double is stored as any other: IVAR_DIRECT's slot, where the guard holds)
              const std::string stored = done_label(c);
              c.line("(if " + u->second.flag + " (then (eval (call void &\"" + sym_ns_fn("mrbbc_setiv_flt") + "\" " + c.reg(0) +
                     " " + sym + " " + u->second.d + " " + ic + ")) (goto " + stored + ")))");
              emit_setiv_direct(c, c.ivar_ok, c.reg(0), dj, c.reg(x[0]),
                                "(eval (call void &\"" + sym_ns_fn("mrbbc_setiv_ic") + "\" " + c.reg(0) + " " + sym + " " +
                                    c.reg(x[0]) + " " + ic + "))",
                                c.ivar_obj);
              c.line("(label " + stored + ")");
            } else {
              c.line("(if " + u->second.flag + " (then (eval (call void &\"" + sym_ns_fn("mrbbc_setiv_flt") + "\" " + c.reg(0) +
                     " " + sym + " " + u->second.d + " " + ic + "))) (else (eval (call void &\"" + sym_ns_fn("mrbbc_setiv_ic") +
                     "\" " + c.reg(0) + " " + sym + " " + c.reg(x[0]) + " " + ic + "))))");
            }
            unboxed.erase(u);
          } else {
            emit_setiv(c, ic, c.reg(0), sym, c.reg(x[0]));
          }
        }
        break;
      }
      case mrb::OP_GETGV: {
        // R[a] = $Syms[b]: the program's globals (mrbbc_setglobal), or the host's standard streams and $0
        const std::string name = canonical_global(sym_at(irep, x[1], in.pc));
        // $, and $\ (the separators of print and join) read as their default nil: a write of one is refused below
        if (name == "$," || name == "$\\") {
          store_tag(c, c.reg(x[0]), kTagNil);
          break;
        }
        if (name == "$!") {
          // the exception of the running rescue clause, nil outside one (see the errinfo notes at the clause's pops); a clause
          // whose pops are not tracked (two regions, an unknown end) and an ensure clause are refused; the clause of an extra
          // rescue (mixed mode) pushes and pops its own
          const bool in_two_rescue = two && in.pc >= rt && in.pc < ens;
          if (!single && (!ensure_pops || in_two_rescue) && (rescue || ensure) && in.pc >= rt && xclause_at(in.pc) == nullptr) {
            throw Refused("refused: $! in a rescue clause of a rescue inside an ensure, or in a block's ensure clause, is not lowered yet (pc " +
                          std::to_string(in.pc) + ")");
          }
          if (in.pc >= unknown_rt) {
            throw Refused("refused: $! in a rescue clause whose end is not known is not lowered yet (pc " + std::to_string(in.pc) + ")");
          }
          if (ensure_errinfo_unknown(in.pc)) {
            throw Refused("refused: $! in an ensure clause of a function with several ensures is not lowered yet (pc " + std::to_string(in.pc) + ")");
          }
          c.line("(eval (call void &\"mrbbc_errinfo_get\" " + c.reg(x[0]) + "))");
          break;
        }
        // $? is the status of the last child process the thread waited for (backticks, system, Process.wait), nil before
        // any and always without the host (mrbbc_child_status)
        if (name == "$?") {
          c.line("(eval (call void &\"mrbbc_child_status\" " + c.reg(x[0]) + "))");
          break;
        }
        // the last match's globals ($~, $1.., $&, $`, $', $+; mrbbc_match_global)
        const int mg = name == "$~" ? kMgMatch : name == "$&" ? 0 : name == "$`" ? kMgPre : name == "$'" ? kMgPost :
                       name == "$+" ? kMgLastGroup : numbered_group(name);
        if (mg != -10) {
          c.line("(eval (call void &\"mrbbc_match_global\" " + c.reg(x[0]) + " (const int " + num(mg) + ")))");
          break;
        }
        if (!plain_global(name) && name != "$stdin" && name != "$stdout" && name != "$stderr" && name != "$0" &&
            name != "$PROGRAM_NAME" && name != "$VERBOSE" && name != "$DEBUG" && name != "$$" &&
            name != "$LOAD_PATH" && name != "$:" && name != "$-I" && name != "$LOADED_FEATURES" && name != "$\"" &&
            name != "$/" && name != "$-0" && name != "$-w" && name != "$>" && name != "$*" && name != "$@")
          throw Refused("refused: global '" + name + "' is not lowered yet (pc " + std::to_string(in.pc) + ")");
        // a name that is none of the runtime's own globals reads its variable with none of their tests
        c.line("(eval (call void &\"" + sym_str_fn(plain_global(name) && name != "$DEBUG" ? "mrbbc_getglobal_plain" : "mrbbc_getglobal") +
               "\" " + c.reg(x[0]) + " " + sym_str_arg(sh, name) + "))");
        break;
      }
      case mrb::OP_SETGV: {
        // $Syms[b] = R[a]: a program's global, or $stdin, $stdout, $stderr, $0, $VERBOSE, $DEBUG and their aliases
        const std::string name = canonical_global(sym_at(irep, x[1], in.pc));
        if (!plain_global(name) && name != "$stdin" && name != "$stdout" && name != "$stderr" && name != "$VERBOSE" &&
            name != "$DEBUG" && name != "$-w" && name != "$>" && name != "$0" && name != "$PROGRAM_NAME")
          throw Refused("refused: global '" + name + "' is not lowered yet (pc " + std::to_string(in.pc) + ")");
        c.line("(eval (call void &\"mrbbc_setglobal\" @\"" + symbol_data(sh, name) + "\" " + c.reg(x[0]) + "))");
        break;
      }
      case mrb::OP_OCLASS:
        // R[a] = ::Object (the class a literal such as /re/ names its constant under)
        c.line("(eval (call void &\"mrbbc_object_class\" " + c.reg(x[0]) + "))");
        break;
      case mrb::OP_GETCONST: {
        // R[a] = the constant Syms[b]: read in the lexical scopes of the body (innermost first; mrbbc_getconst_lex), then as
        // mrbbc_getconst does for the top level
        const auto scope = sh.lexical.find(&irep);
        if (g_const_census_on) {
          if (g_const_census.extra.empty()) {
            std::string e = "  ancestor_names:";
            for (const std::string &a : sh.ancestor_names) e += " " + a;
            g_const_census.extra = e + std::string("\n  ancestors_unknown=") + (sh.ancestors_unknown ? "1" : "0") + "\n";
          }
          const std::string cn = sym_at(irep, x[1], in.pc);
          const CRes res = const_resolve(sh, irep, cn);
          const std::string k = kCKindNames[static_cast<int>(res.kind)];
          ++g_const_census.sites[k];
          g_const_census.keys[k].insert((scope == sh.lexical.end() ? std::string() : scope->second) + "\x1f" + cn);
          ++g_const_census.names[k][cn];
          if (!res.def.empty()) g_const_census.defs.insert(res.def);
        }
        if (!sh.closed.empty()) {
          const ClosedRes cr = closed_const(sh, irep, in.pc, sym_at(irep, x[1], in.pc));
          if (emit_closed(c, sh, cr, x[0])) {
            if (g_const_census_on) ++g_const_census.closed_out[cr.kind == 1 ? "inlined" : "global"];
            break;
          }
          if (g_const_census_on) ++g_const_census.closed_out[cr.why], ++g_const_census.closed_names[cr.why][sym_at(irep, x[1], in.pc)];
        }
        const std::string name = sym_str_arg(sh, sym_at(irep, x[1], in.pc));
        if (!g_closed_consts && !sh.cslot_id.empty() && !g_strip_symtab) {
          const CRes res = const_resolve(sh, irep, sym_at(irep, x[1], in.pc));
          const auto slot = (res.kind == CKind::Lexical || res.kind == CKind::Top) ? sh.cslot_id.find(res.def) : sh.cslot_id.end();
          if (slot != sh.cslot_id.end()) {
            const std::string id = "(const int " + std::to_string(slot->second) + ")";
            if (scope == sh.lexical.end() || scope->second.empty()) {
              c.line("(eval (call void &\"" + sym_str_fn("mrbbc_getconst_ds0") + "\" " + c.reg(x[0]) + " " + id + " " + name + "))");
            } else {
              c.line("(eval (call void &\"" + sym_str_fn("mrbbc_getconst_ds") + "\" " + c.reg(x[0]) + " " + id + " " +
                     sym_str_arg(sh, scope->second) + " " + name + "))");
            }
            break;
          }
        }
        if (scope == sh.lexical.end() || scope->second.empty()) {
          c.line("(eval (call void &\"" + sym_str_fn("mrbbc_getconst") + "\" " + c.reg(x[0]) + " " + name + "))");
        } else {
          emit_getconst_lex(c, sh, c.reg(x[0]), sym_str_arg(sh, const_scope(sh, irep)), name);
        }
        break;
      }
      case mrb::OP_GETMCNST:
        // R[a] = R[a]::Syms[b]: a constant of the class (or module) R[a] names, else a class of the full name (mrbbc_getmcnst)
        if (!sh.closed.empty()) {
          const std::set<std::size_t> gl = landing_pcs(irep, insns);
          const ClosedRes cr = closed_mcnst(sh, irep, insns, gl, idx);
          if (emit_closed(c, sh, cr, x[0])) {
            if (g_const_census_on) ++g_const_census.closed_out[cr.kind == 1 ? "A::B inlined" : "A::B global"];
            break;
          }
          if (g_const_census_on) ++g_const_census.closed_out["A::B " + cr.why], ++g_const_census.closed_names["A::B " + cr.why][sym_at(irep, x[1], in.pc)];
        }
        if (!g_closed_consts && ((!sh.cslot_id.empty() && !g_strip_symtab) || g_const_census_on)) {
          const std::set<std::size_t> gl = landing_pcs(irep, insns);
          const std::string def = mcnst_static_def(sh, irep, insns, gl, idx);
          const auto slot = def.empty() ? sh.cslot_id.end() : sh.cslot_id.find(def);
          if (g_const_census_on) {
            ++g_const_census.sites[slot != sh.cslot_id.end() ? "A::B static" : "A::B dynamic"];
            ++g_const_census.names[slot != sh.cslot_id.end() ? "A::B static" : "A::B dynamic"][sym_at(irep, x[1], in.pc)];
          }
          if (slot != sh.cslot_id.end()) {
            c.line("(eval (call void &\"" + sym_str_fn("mrbbc_getmcnst_ds") + "\" " + c.reg(x[0]) + " (const int " + std::to_string(slot->second) +
                   ") " + sym_str_arg(sh, sym_at(irep, x[1], in.pc)) + "))");
            break;
          }
        }
        c.line("(eval (call void &\"" + sym_str_fn("mrbbc_getmcnst") + "\" " + c.reg(x[0]) + " " + c.reg(x[0]) + " " +
               sym_str_arg(sh, sym_at(irep, x[1], in.pc)) + "))");
        break;
      case mrb::OP_SETMCNST:
        // R[a+1]::Syms[b] = R[a] (`Mod::X = v`, `::X = v`): a constant of the class or module R[a+1] (mrbbc_setmcnst)
        c.line("(eval (call void &\"" + sym_str_fn("mrbbc_setmcnst") + "\" " + c.reg(x[0] + 1) + " " +
               sym_str_arg(sh, sym_at(irep, x[1], in.pc)) + " " + c.reg(x[0]) + "))");
        break;
      case mrb::OP_SETCONST: {
        // (a constant of an object's `class << OBJ` body, renamed by scope_object_singleton_constants: Object's)
        if (const std::string &cn = sym_at(irep, x[1], in.pc); cn.find('#') != std::string::npos) {
          c.line("(eval (call void &\"mrbbc_setconst_object\" " + sym_cstr(sh, cn) + " " + c.reg(x[0]) + "))");
          break;
        }
        const bool own_ary = sets_own_array(sh, irep, insns, idx);
        if (own_ary) c.line("(eval (call void &\"mrbbc_ary_own\" " + c.reg(x[0]) + "))");
        // Syms[b] = R[a] in the class body (self is the class), or at the top level (the object's constants)
        if (const_rom && !own_ary) {
          // CONST_ROM: R[a] holds an immediate the lowering knows (an Integer it tracks, or the nil, true or false loaded
          // just before), so the constant may be a static node (mrbbc_setconst_rom checks the value it is given)
          std::uint64_t w = 0;
          const auto ki = known[idx].find(x[0]);
          bool have = ki != known[idx].end() && const_rom_word(ki->second, true, w);
          if (!have && idx > 0 && landing.count(in.pc) == 0 && insns[idx - 1].ext == 0 && !insns[idx - 1].args.empty() &&
              insns[idx - 1].args[0] == x[0]) {
            const int op = insns[idx - 1].op;
            have = (op == mrb::OP_LOADNIL && const_rom_word(4, false, w)) ||
                   (op == mrb::OP_LOADTRUE && const_rom_word(20, false, w)) ||
                   (op == mrb::OP_LOADFALSE && const_rom_word(0, false, w));
          }
          Shared::RomObj obj;
          const bool is_obj = !have && const_rom_object(sh, irep, insns, landing, idx, obj);
          if ((have || is_obj) && sh.const_rom_sites.size() < 0x7fffffff) {
            const std::string cname = sym_at(irep, x[1], in.pc);
            const std::size_t node = is_obj ? const_rom_obj_site(sh, irep, kind, in.pc, cname, std::move(obj))
                                            : const_rom_site(sh, irep, kind, in.pc, cname, w);
            c.line("(eval (call void &\"mrbbc_setconst_rom\" " + c.reg(0) + " " +
                   (const_names_read(sh) ? sym_str_arg(sh, cname) : sym_arg(sh, cname)) + " " + c.reg(x[0]) +
                   " (const long " + std::to_string(node) + ")))");
            break;
          }
        }
        if (kind == Kind::Main) {
          c.line("(eval (call void &\"mrbbc_setconst_object\" " + sym_cstr(sh, sym_at(irep, x[1], in.pc)) + " " +
                 c.reg(x[0]) + "))");
        } else if (kind == Kind::Class && sh.sclass_self.count(&irep) != 0) {
          // in a `class << self` body of a class: a constant of the class's singleton class (self, R0, is the class)
          c.line("(eval (call void &\"mrbbc_setconst_singleton\" " + c.reg(0) + " " +
                 sym_cstr(sh, sym_at(irep, x[1], in.pc)) + " " + c.reg(x[0]) + "))");
        } else if (kind == Kind::Class && sh.sclass_bodies.count(&irep) == 0) {
          c.line("(eval (call void &\"" + sym_str_fn("mrbbc_setconst") + "\" " + c.reg(0) + " " + sym_str_arg(sh, sym_at(irep, x[1], in.pc)) +
                 " " + c.reg(x[0]) + "))");
        } else if (kind == Kind::Class) {
          throw Refused("refused: SETCONST in the class << body of a value other than a class body's self is not lowered yet (pc " +
                        std::to_string(in.pc) + ")");
        } else if (kind == Kind::Block) {
          // in a block (a Class.new or class_eval block, an each in a class body): a constant of the block's lexical scope
          // (its cref), not of its self, as CRuby's; a block in a `class << obj` body is not lowered
          const auto scope = sh.lexical.find(&irep);
          if (scope == sh.lexical.end() || scope->second.empty()) {
            c.line("(eval (call void &\"mrbbc_setconst_object\" @\"" + symbol_data(sh, sym_at(irep, x[1], in.pc)) + "\" " +
                   c.reg(x[0]) + "))");
          } else if (scope->second.find("<<") != std::string::npos) {
            throw Refused("refused: SETCONST in a block of a class << body is not lowered yet (pc " + std::to_string(in.pc) + ")");
          } else {
            const std::string sym = symbol_data(sh, sym_at(irep, x[1], in.pc)), scope = symbol_data(sh, const_scope(sh, irep));  // (in this order: EVAL_ORDER)
            c.line("(eval (call void &\"mrbbc_setconst_lex\" @\"" + scope + "\" @\"" + sym + "\" " + c.reg(x[0]) + "))");
          }
        } else {
          throw Refused("refused: SETCONST in a method or a block is not lowered yet (pc " + std::to_string(in.pc) + ")");
        }
        break;
      }
      case mrb::OP_MODULE: {
        // R[a] = the module Syms[b], under the same outer scope as a CLASS (its cbase R[a], else the body's class, else the top)
        if (kind == Kind::Block) {
          // in a block: a module of the block's lexical scope (its cref), not of its self, as CRuby's. A `module` is a syntax
          // error in a method body, so a block is the only other place; a block of a `class << obj` body has no static scope.
          const auto scope = sh.lexical.find(&irep);
          const std::string lex = scope == sh.lexical.end() ? std::string() : scope->second;
          if (lex.find("<<") != std::string::npos)
            throw Refused("refused: MODULE in a block of a class << body is not lowered yet (pc " + std::to_string(in.pc) + ")");
          const std::string lex_sym = symbol_data(sh, lex), sym = symbol_data(sh, sym_at(irep, x[1], in.pc));  // (in this order: EVAL_ORDER)
          c.line("(eval (call void &\"mrbbc_module_lex\" " + c.reg(x[0]) + " " + c.reg(x[0]) + " @\"" + sym + "\" @\"" + lex_sym + "\"))");
          break;
        }
        if (kind != Kind::Main && kind != Kind::Class) {
          throw Refused("refused: MODULE in a method is not lowered yet (pc " + std::to_string(in.pc) + ")");
        }
        const std::string target = kind == Kind::Class ? c.reg(0) : c.reg(x[0]);
        if (kind == Kind::Class && sh.sclass_self.count(&irep) != 0) {
          // in a `class << self` body: a module of the singleton class (its self, R(0), is the class)
          const std::string nil = nil_block(c, "nilsup" + std::to_string(in.pc));
          c.line("(eval (call void &\"mrbbc_class_singleton\" " + c.reg(x[0]) + " " + c.reg(x[0]) + " " + nil + " @\"" +
                 symbol_data(sh, sym_at(irep, x[1], in.pc)) + "\" " + c.reg(0) + " (const long 1)))");
          break;
        }
        const std::string full = class_full_guess(sh, irep, kind, sym_at(irep, x[1], in.pc));
        if (!full.empty()) {
          const std::string full_sym = symbol_data(sh, full), sym = symbol_data(sh, sym_at(irep, x[1], in.pc));  // (in this order: EVAL_ORDER)
          c.line("(eval (call void &\"mrbbc_module_in\" " + c.reg(x[0]) + " " + c.reg(x[0]) + " @\"" + sym + "\" " + target + " @\"" + full_sym + "\"))");
          break;
        }
        c.line("(eval (call void &\"mrbbc_module\" " + c.reg(x[0]) + " " + c.reg(x[0]) + " @\"" +
               symbol_data(sh, sym_at(irep, x[1], in.pc)) + "\" " + target + "))");
        break;
      }
      case mrb::OP_CLASS: {
        // R[a] = the class Syms[b] with superclass R[a+1] (nil: Object). It is defined under the class its cbase R[a] names,
        // else under the class body's own class (self), else at the top level; an existing class of the name is reopened.
        if (kind == Kind::Block) {
          // in a block: a class of the block's lexical scope, as MODULE's
          const auto scope = sh.lexical.find(&irep);
          const std::string lex = scope == sh.lexical.end() ? std::string() : scope->second;
          if (lex.find("<<") != std::string::npos)
            throw Refused("refused: CLASS in a block of a class << body is not lowered yet (pc " + std::to_string(in.pc) + ")");
          const std::string lex_sym = symbol_data(sh, lex), sym = symbol_data(sh, sym_at(irep, x[1], in.pc));  // (in this order: EVAL_ORDER)
          c.line("(eval (call void &\"mrbbc_class_lex\" " + c.reg(x[0]) + " " + c.reg(x[0]) + " " + c.reg(x[0] + 1) + " @\"" + sym + "\" @\"" + lex_sym + "\"))");
          emit_class_word(c, irep, in.pc, x[0]);
          break;
        }
        if (kind != Kind::Main && kind != Kind::Class) {
          throw Refused("refused: CLASS in a method is not lowered yet (pc " + std::to_string(in.pc) + ")");
        }
        const std::string target = kind == Kind::Class ? c.reg(0) : c.reg(x[0]);
        if (kind == Kind::Class && sh.sclass_self.count(&irep) != 0) {
          // in a `class << self` body: a class of the singleton class (its self, R(0), is the class)
          c.line("(eval (call void &\"mrbbc_class_singleton\" " + c.reg(x[0]) + " " + c.reg(x[0]) + " " + c.reg(x[0] + 1) +
                 " @\"" + symbol_data(sh, sym_at(irep, x[1], in.pc)) + "\" " + c.reg(0) + " (const long 0)))");
          break;
        }
        const std::string full = class_full_guess(sh, irep, kind, sym_at(irep, x[1], in.pc));
        if (!full.empty()) {
          const std::string full_sym = symbol_data(sh, full), sym = symbol_data(sh, sym_at(irep, x[1], in.pc));  // (in this order: EVAL_ORDER)
          c.line("(eval (call void &\"mrbbc_class_in\" " + c.reg(x[0]) + " " + c.reg(x[0]) + " " + c.reg(x[0] + 1) + " @\"" + sym + "\" " + target +
                 " @\"" + full_sym + "\"))");
          emit_class_word(c, irep, in.pc, x[0]);
          break;
        }
        c.line("(eval (call void &\"mrbbc_class\" " + c.reg(x[0]) + " " + c.reg(x[0]) + " " + c.reg(x[0] + 1) + " @\"" +
               symbol_data(sh, sym_at(irep, x[1], in.pc)) + "\" " + target + "))");
        emit_class_word(c, irep, in.pc, x[0]);
        break;
      }
      case mrb::OP_TCLASS:
        // R[a] = the class a method definition goes to: Object at the top level, the class body's own class in a class body
        if (kind == Kind::Main) {
          c.line("(eval (call void &\"mrbbc_object_class\" " + c.reg(x[0]) + "))");
        } else if (kind == Kind::Class) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
        } else {
          throw Refused("refused: TCLASS in a method or a block is not lowered yet (pc " + std::to_string(in.pc) + ")");
        }
        break;
      case mrb::OP_SCLASS: {
        // class << R[a]: R[a] stays self, the body that the EXEC of R[a] runs next defines singleton methods of it
        // (sclass_bodies). Anything else that opens a singleton class is not lowered.
        // The SCLASS of a wide singleton def (wide_sdef) leaves R[a], the object, to its DEF.
        std::size_t m = idx + 1;
        if (m < insns.size() && ext_prefix(insns[m])) ++m;
        if (m < insns.size() && wide_sdef(insns, m)) break;
        if (m < insns.size() && insns[m].op != mrb::OP_EXEC) {
          // the body is empty (`class << obj; end`): no EXEC follows, R[a] is the singleton class
          c.line("(eval (call void &\"mrbbc_singleton_class\" " + c.reg(x[0]) + " " + c.reg(x[0]) + "))");
          break;
        }
        if (m >= insns.size() || insns[m].args[0] != x[0]) {
          throw Refused("refused: SCLASS not followed by the EXEC of its body (pc " + std::to_string(in.pc) + ")");
        }
        break;
      }
      case mrb::OP_EXEC: {
        // R[a] = the class body Bx run with self R[a] (the function mrb_k<number>; its argument vector holds self)
        const mrb::Irep &body = child_at(irep, x[1], in.pc);
        const std::string argv = "argv" + std::to_string(in.pc);
        c.add_slot(argv, kV());
        c.line("(copy " + vsize() + " $\"" + argv + "\" " + c.reg(x[0]) + ")");
        const std::string nil = nil_block(c, "nil" + std::to_string(in.pc));
        // IVAR_LAYOUT: the class's layout, before its body (and so any instance) runs; a reopening keeps the first
        emit_ivar_layout(c, sh, body, x[0]);
        // (the body of a `class << obj` has the chain of the body it stands in, whose class is not the one opened here)
        if (const auto chain = sh.scope_chain.find(&body);
            chain != sh.scope_chain.end() && !chain->second.empty() && chain->second[0] != '^' && sh.sclass_bodies.count(&body) == 0)
          c.line("(eval (call void &\"mrbbc_scope_body\" " + c.reg(x[0]) + " (const int " + num(std::stoi(chain->second)) + ")))");
        c.line("(eval (call void &\"mrb_k" + std::to_string(number_of(sh.class_ids, body, "class")) + "\" " + c.reg(x[0]) +
               " $\"" + argv + "\" " + nil + "))");
        break;
      }
      case mrb::OP_BREAK:
        // a break out of a block: the call the block was passed to returns the value (mrbbc_break; home is the frame that
        // made the block, which is where that call is). The block returns at once.
        if (kind != Kind::Block) {
          throw Refused("refused: BREAK outside a block is not lowered yet (pc " + std::to_string(in.pc) + ")");
        }
        // a break in a lambda's own body leaves the lambda with the value, as its return does (vm.c, CRuby)
        if (sh.lambda_bodies.count(&irep) != 0) {
          emit_return(c, in.pc, c.reg(x[0]));
          break;
        }
        // in the ensure clause (past the region), the break overrides a pending exit, which is not held any more
        if (ensure && in.pc >= ens && &c == &hc) {
          const std::string rq = c.fresh();
          c.line("(let " + rq + " (ptr unsigned_char) (offset $\"retpend\" 0))");
          c.line("(store long " + rq + " (const long 0))");
        }
        emit_pops(c, pops(in.pc, SIZE_MAX));
        c.line("(eval (call void &\"mrbbc_break\" " + c.reg(x[0]) + " %3))");
        c.line("(return)");
        break;
      case mrb::OP_JMP:
      case mrb::OP_JMPUW:  // unwinds to the same place when the irep has no catch table (checked above), as JMP
        if (fret_fold_emit(c, fret_fold.jump(idx, oc.esc))) break;  // (flt_ret_wide)
        emit_pops(c, pops(in.pc, jump_target(in, s16(x[0]))));
        if (auto lv = live_nil.taken.find(in.pc); lv != live_nil.taken.end()) c.body << nil_stores(c, lv->second) << "\n";
        c.line("(goto " + jump_to(jump_target(in, s16(x[0]))) + ")");
        break;
      case mrb::OP_JMPIF:
      case mrb::OP_JMPNOT:
      case mrb::OP_JMPNIL: {
        // a conditional jump out of a rescue clause pops $! on its taken edge only
        const std::size_t tgt = jump_target(in, s16(x[1]));
        auto cond_edges = [&]() {
          if (icnd.jump == idx && icnd.to.used) {  // INLINE_COND: the callee's returns that knew their answer come here
            c.line("(goto " + icnd.past + ")");
            c.line("(label " + icnd.taken + ")");
            emit_pops(c, pops(in.pc, tgt));
            if (const auto lv = live_nil.taken.find(in.pc); lv != live_nil.taken.end()) c.body << nil_stores(c, lv->second) << "\n";
            c.line("(goto " + jump_to(tgt) + ")");
            c.line("(label " + icnd.past + ")");
          }
        };
        // Live roots: the taken edge clears the registers that die there (live_clears)
        std::string clear;
        if (auto lv = live_nil.taken.find(in.pc); lv != live_nil.taken.end()) clear = nil_stores(c, lv->second);
        if (fused_pc == in.pc && fused_ctx == &c) {
          // Fused: the comparison before set fused_var to the truth of R[a]
          fused_pc = SIZE_MAX;
          std::string taken;
          for (int i = 0, n = pops(in.pc, tgt); i < n; ++i) taken += " (eval (call void &\"mrbbc_errinfo_pop\"))";
          taken += clear + " (goto " + jump_to(tgt) + ")";
          if (in.op == mrb::OP_JMPIF) c.line("(if " + fused_var + " (then" + taken + "))");
          else c.line("(if " + fused_var + " (then) (else" + taken + "))");
          cond_edges();
          break;
        }
        const std::string cond = in.op == mrb::OP_JMPIF ? truthy(c, c.reg(x[0]))
                                 : in.op == mrb::OP_JMPNOT ? falsy(c, c.reg(x[0]))
                                                           : is_nil(c, c.reg(x[0]));
        if (const int n = pops(in.pc, tgt); n > 0) {
          // a conditional jump out of a rescue clause pops $! on its taken edge only
          std::string taken = "(then";
          for (int i = 0; i < n; ++i) taken += " (eval (call void &\"mrbbc_errinfo_pop\"))";
          c.line("(if " + cond + " " + taken + clear + "\n  (goto " + jump_to(tgt) + ")))");
        } else {
          c.line("(if " + cond + " (then" + clear + " (goto " + jump_to(tgt) + ")))");
        }
        cond_edges();
        break;
      }
      case mrb::OP_RETURN:
        // a block's RETURN is local to the block (next); the return out of a block is RETURN_BLK
        pvf_return(c, idx);  // (Float upvars)
        if (const auto u = unboxed.find(x[0]); u != unboxed.end() && !oc.fret.empty()) {
          emit_fret_give(c, oc.fret, c.reg(x[0]), u->second);  // (flt_ret)
          unboxed.erase(u);
        }
        // (the program's load ends here)
        if (kind == Kind::Main) emit_reopened_words(c);
        emit_return(c, in.pc, c.reg(x[0]));
        break;
      case mrb::OP_RETURN_BLK:
        // vm.c's OP_RETURN_BLK takes NORMAL_RETURN for strict method procs. mrbc emits it for returns inside loops too.
        if (kind == Kind::Method) {
          emit_return(c, in.pc, c.reg(x[0]));
          break;
        }
        if (kind == Kind::Main) {
          emit_reopened_words(c);
          emit_return(c, in.pc, c.reg(x[0]));
          break;
        }
        // a lambda's return leaves the lambda (a strict proc: vm.c's RETURN_BLK is a normal return there)
        if (kind == Kind::Block && sh.lambda_bodies.count(&irep) != 0) {
          emit_pops(c, pops(in.pc, SIZE_MAX));
          c.line("(copy " + vsize() + " %0 " + c.reg(x[0]) + ")");
          c.line("(return)");
          break;
        }
        // return from a block: the value becomes the pending return of the block's home (the method it was made in), and
        // this block returns; each call on the way passes it on (emit_unwind_check) until the home takes it
        if (kind != Kind::Block) {
          throw Refused("refused: RETURN_BLK outside a block is not lowered yet (pc " + std::to_string(in.pc) + ")");
        }
        // the block of `define_method(name) { }` (or define_singleton_method) is the body of the method it defines, whose
        // return it is: vm.c's RETURN_BLK of a strict proc, a return from this function as a lambda's
        {
          auto lit = sh.literal_block_of.find(&irep);
          if (lit != sh.literal_block_of.end() && lit->second != "lambda" && sh.defined.count(lit->second) == 0) {
            emit_return(c, in.pc, c.reg(x[0]));
            break;
          }
        }
        // A `->` lambda around the block (nearer than any `lambda { }` or define_method block): the return leaves the lambda, so
        // its home is the frame of the lambda's body, which takes it at its unwind exit (emit_unwind_check)
        if (const mrb::Irep *arrow = enclosing_arrow(sh, irep)) {
          if (ensure && in.pc >= ens && &c == &hc) {
            const std::string rq = c.fresh();
            c.line("(let " + rq + " (ptr unsigned_char) (offset $\"retpend\" 0))");
            c.line("(store long " + rq + " (const long 0))");
          }
          emit_pops(c, pops(in.pc, SIZE_MAX));
          const std::string target = dm_frame(c, sh, irep, arrow);
          c.line("(eval (call void &\"mrbbc_return_block\" " + c.reg(x[0]) + " " + target + "))");
          c.line("(return)");
          break;
        }
        // A block in a define_method body (dm_body): the return leaves the method, whose mrbbc_dm_call takes it, as the
        // body's home is the block's (below, as for any home).
        // A block whose home is a class body otherwise: a class body is no frame a return can leave, so the return is CRuby's
        // LocalJumpError (`unexpected return`, raised where the return is, whenever the block runs) unless the block is, or is
        // in, the block of `lambda { }`, whose yield takes it (mrbbc_lambda_returns; below as for any home). A return in a block
        // within a define_method body or a `->` lambda leaves that body, which is not lowered yet. (The pinned mruby ends the
        // class body there instead.)
        if (sh.top_blocks.count(&irep) != 0 && sh.main_blocks.count(&irep) == 0 && dm_body == nullptr) {
          const mrb::Irep *b = &irep;
          std::string held;  // the nearest literal body the return is in: "lambda", "define_method", or none
          while (b != nullptr && sh.block_ids.count(b) != 0) {
            auto lit = sh.literal_block_of.find(b);
            if (lit != sh.literal_block_of.end() && sh.defined.count(lit->second) == 0) { held = lit->second; break; }
            auto cr = sh.creator.find(b);
            b = cr == sh.creator.end() ? nullptr : cr->second;
          }
          if (held.empty()) {
            c.line("(eval (call void &\"mrbbc_return_unexpected\"))");
            store_tag(c, "%0", kTagNil);
            c.line("(return)");
            break;
          }
          if (held != "lambda") {
            throw Refused("refused: a return from a block in the body of " + held + " in a class body is not lowered yet (pc " +
                          std::to_string(in.pc) + ")");
          }
        }
        // in the ensure clause (past the region), the return overrides a pending exit, which is not held any more
        if (ensure && in.pc >= ens && &c == &hc) {
          const std::string rq = c.fresh();
          c.line("(let " + rq + " (ptr unsigned_char) (offset $\"retpend\" 0))");
          c.line("(store long " + rq + " (const long 0))");
        }
        emit_pops(c, pops(in.pc, SIZE_MAX));
        c.line("(eval (call void &\"mrbbc_return_block\" " + c.reg(x[0]) + " %4))");
        c.line("(return)");
        break;
      case mrb::OP_RETSELF:
        // self is R(0) in every irep: the main object at the top level, the class in a class body
        if (kind == Kind::Main) emit_reopened_words(c);
        emit_pops(c, pops(in.pc, SIZE_MAX));
        // (class << x; self; end) is x's singleton class (the body runs with x itself as self)
        if (kind == Kind::Class && sh.sclass_bodies.count(&irep) != 0)
          c.line("(eval (call void &\"mrbbc_singleton_class\" %0 " + c.reg(0) + "))");
        else
          c.line("(copy " + vsize() + " %0 " + c.reg(0) + ")");
        c.line("(return)");
        break;
      case mrb::OP_RETNIL:
        if (kind == Kind::Main) emit_reopened_words(c);
        emit_pops(c, pops(in.pc, SIZE_MAX));
        store_tag(c, "%0", kTagNil);
        c.line("(return)");
        break;
      case mrb::OP_RETFALSE:
        if (kind == Kind::Main) emit_reopened_words(c);
        emit_pops(c, pops(in.pc, SIZE_MAX));
        store_tag(c, "%0", kTagFalse);
        c.line("(return)");
        break;
      case mrb::OP_RETTRUE:
        if (kind == Kind::Main) emit_reopened_words(c);
        emit_pops(c, pops(in.pc, SIZE_MAX));
        store_tag(c, "%0", kTagTrue);
        c.line("(return)");
        break;
      case mrb::OP_STOP:
        // vm.c: STOP returns nil unless an exception is pending (none is in this subset)
        if (kind == Kind::Main) emit_reopened_words(c);
        emit_pops(c, pops(in.pc, SIZE_MAX));
        store_tag(c, "%0", kTagNil);
        c.line("(return)");
        break;
      // The rescue handler: EXCEPT loads the error's class and RESCUE tests a listed class (in oc, or in the second region of a
      // rescue inside an ensure), and RAISEIF re-raises the unmatched error. In an ensure clause EXCEPT tests whether an error
      // is pending and RAISEIF re-raises it.
      case mrb::OP_EXCEPT:
      case mrb::OP_RESCUE:
      case mrb::OP_RAISEIF:
        if (!rescue && !nest) {
          throw Refused("refused: " + std::string(in.name) + " outside a method's rescue handler (pc " + std::to_string(in.pc) + ")");
        }
        if (xclause_at(in.pc) != nullptr) {
          // mixed mode: the handler of an extra rescue, as nested mode's (its error record is ntok, see the region functions)
          if (in.op == mrb::OP_EXCEPT) {
            c.line("(eval (call void &\"mrbbc_rescue_class\" " + c.reg(x[0]) + " " + ntok + "))");
            if (clause_starts_at(in.pc)) c.line("(eval (call void &\"mrbbc_errinfo_push\" " + c.reg(x[0]) + "))");
          } else if (in.op == mrb::OP_RESCUE) {
            c.line("(eval (call void &\"mrbbc_rescue_match\" " + c.reg(x[1]) + " " + c.reg(x[0]) + " " + c.reg(x[1]) + "))");
          } else {
            c.line("(eval (call void &\"mrbbc_reraise\" " + ntok + "))");
          }
        } else if (ensure && in.pc >= ens) {
          if (in.op == mrb::OP_RESCUE || here != host) {
            throw Refused("refused: " + std::string(in.name) + " outside a method's rescue handler (pc " + std::to_string(in.pc) + ")");
          }
          if (in.op == mrb::OP_EXCEPT && ensure_pops)
            c.line("(eval (call void &\"mrbbc_ensure_enter\" " + c.reg(x[0]) + " $\"rerr\"))");
          else if (in.op == mrb::OP_EXCEPT) c.line("(eval (call void &\"mrbbc_ensure_flag\" " + c.reg(x[0]) + " $\"rerr\"))");
          else c.line("(eval (call void &\"mrbbc_ensure_reraise\" " + c.reg(x[0]) + " $\"rerr\"))");
        } else if (const Region *er = ensure_at(in.pc); er != nullptr && in.op != mrb::OP_RESCUE) {
          // several_ensures: the clause is entered here when its body ended or left (R(a) nil, the exit pending in the status
          // of the region's record), or past this EXCEPT when it raised (emit_protect_nested). Its RAISEIF re-raises the
          // body's error, and otherwise takes the pending exit (emit_ensure_resume) or goes on.
          if (in.op == mrb::OP_EXCEPT) {
            store_tag(c, c.reg(x[0]), kTagNil);
          } else {
            c.line("(eval (call void &\"mrbbc_ensure_reraise\" " + c.reg(x[0]) + " $\"esave_" + er->tag + "\"))");
            c.line("(goto \"eq" + er->tag + "\")");
            c.body << "  (label \"ec" << er->tag << "\")\n";
          }
        } else if (nest) {
          // nested mode: the handler of a region is in its parent's function (or in the function), and it reads the shared
          // error record (the $"rerr" token is the region's errp there, see the region functions)
          if (in.op == mrb::OP_EXCEPT) {
            c.line("(eval (call void &\"mrbbc_rescue_class\" " + c.reg(x[0]) + " $\"rerr\"))");
            // the clause's exception is $! from here on (its pops are on the edges that leave the clause, see pops)
            if (clause_starts_at(in.pc)) c.line("(eval (call void &\"mrbbc_errinfo_push\" " + c.reg(x[0]) + "))");
          } else if (in.op == mrb::OP_RESCUE) {
            c.line("(eval (call void &\"mrbbc_rescue_match\" " + c.reg(x[1]) + " " + c.reg(x[0]) + " " + c.reg(x[1]) + "))");
          } else {
            c.line("(eval (call void &\"mrbbc_reraise\" $\"rerr\"))");
          }
        } else if (here != host) {
          if (!nest && !(two && here == &reg2 && in.op == mrb::OP_RESCUE)) {
            throw Refused("refused: " + std::string(in.name) + " outside a method's rescue handler (pc " + std::to_string(in.pc) + ")");
          }
          // R[b] = R[a] is a subclass of R[b] (R[a] is the class EXCEPT loaded)
          c.line("(eval (call void &\"mrbbc_rescue_match\" " + c.reg(x[1]) + " " + c.reg(x[0]) + " " + c.reg(x[1]) + "))");
        } else if (in.op == mrb::OP_EXCEPT) {
          c.line("(eval (call void &\"mrbbc_rescue_class\" " + c.reg(x[0]) + " $\"rerr\"))");
          // the clause's exception is $! from here on (its pops are on the edges that leave the clause)
          if (single) c.line("(eval (call void &\"mrbbc_errinfo_push\" " + c.reg(x[0]) + "))");
          // the rescue clause's region clears rerr when it starts, so the error is kept for the unmatched case (RAISEIF)
          if (two) c.line("(eval (call void &\"mrbbc_copy_error\" $\"rsave\" $\"rerr\"))");
        } else if (in.op == mrb::OP_RESCUE) {
          // R[b] = R[a] is a subclass of R[b] (R[a] is the class EXCEPT loaded)
          c.line("(eval (call void &\"mrbbc_rescue_match\" " + c.reg(x[1]) + " " + c.reg(x[0]) + " " + c.reg(x[1]) + "))");
        } else if (two) {
          // the unmatched error: restored to rerr, the ensure clause runs with it pending (and re-raises it)
          if (in.pc != two_pcs.nomatch) throw Refused("refused: RAISEIF of a rescue clause (pc " + std::to_string(in.pc) + ")");
          c.line("(eval (call void &\"mrbbc_copy_error\" $\"rerr\" $\"rsave\"))");
          c.line("(goto " + lbl(ens) + ")");
        } else {
          c.line("(eval (call void &\"mrbbc_reraise\" $\"rerr\"))");
        }
        if (ensure && in.op == mrb::OP_RAISEIF && in.pc == ensure_raise) {
          emit_pending_exit(c);
          // with a host, the held jumps are taken here (the clause's exit may be the host's end, in its parent's code)
          if (host != nullptr && pend_leave != 0) pend_leave_check(c);
        }
        break;
      default:
        throw Refused("refused: opcode " + std::string(in.name) + " is not lowered yet (pc " + std::to_string(in.pc) +
                      ")");
    }
    // STATIC_CONST: the constant a CLASS, MODULE or SETCONST has just defined goes to its slot (mrbbc_getconst_ds)
    if (!sh.cslot_id.empty() && !lit_skip && (in.op == mrb::OP_CLASS || in.op == mrb::OP_MODULE || in.op == mrb::OP_SETCONST)) {
      const auto site = sh.def_site.find({&irep, in.pc});
      const auto slot = site == sh.def_site.end() ? sh.cslot_id.end() : sh.cslot_id.find(site->second);
      if (slot != sh.cslot_id.end()) g_const_census.slots_set.insert(slot->second);
      if (slot != sh.cslot_id.end())
        c.line("(eval (call void &\"mrbbc_cslot_set\" (const int " + std::to_string(slot->second) + ") " + c.reg(x[0]) + "))");
    }
    if (!lit_skip) definition_hook_calls(c, sh, irep, insns, idx);
    if (!fnew_done.empty()) c.line("(label " + fnew_done + ")");
    if (!fround_keep.d.empty()) unboxed[x[0]] = fround_keep;
    emit_vargs_fallback(c, vsites, idx, vmark, vtaken);  // a fused call another path lowered (vargs_sites)
    spec_farg_fallback(c, vmark);  // and unboxed arguments no branch took (Float arguments passed unboxed)
    pblk_fallback(c, vmark);  // and a site's call (pblk_sites)
    stk_post(c, in.pc, vmark);  // and a call that may be passed a stack object (stk_plan)
    if (case_str_load) c.line("))");
    if (idx == case_site.send) {
      // CASE_LIT: the end of the ===; the conditional jump after it tests case_cmp (Fused)
      case_site.send = SIZE_MAX;
      if (!case_skip) {
        set_cmp_from(c, case_site.cmp, c.reg(x[0]));
        c.line("(label " + case_site.done + ")");
      }
      if (idx + 1 < insns.size()) {
        const mrb::Insn &nx = insns[idx + 1];
        bool ok = (nx.op == mrb::OP_JMPIF || nx.op == mrb::OP_JMPNOT) && nx.args.at(0) == x[0] &&
                  landing.count(nx.pc) == 0 && region_at(nx.pc) == here && nx.pc != pend_leave;
        for (const Region *r : regions) ok = ok && r->begin != nx.pc;
        if (ok) {
          fused_pc = nx.pc;
          fused_var = case_site.cmp;
          fused_ctx = &c;
        }
      }
    }
    if (chr_lit) c.line("))");
    if (!opnd_done.empty()) {  // (ARY_OPERAND, CHR_EQ, RANGE_INDEX: past the code of the call whose operand answered)
      c.line("(label " + opnd_done + ")");
      opnd_done.clear();
    }
    if (oc.esc != nullptr && esc.post.count(idx) != 0) c.body << esc.post.at(idx);
    // (PIECE: past the operator that took it, and past the hooks of both calls (esc_plan): they follow the program's
    // instances, and here a String took an Integer's byte or a literal)
    if (piece.at == idx && !piece.done.empty()) {
      c.line("(label " + piece.done + ")");
      piece.reset();
    }
    if (const auto far = piece.far.find(idx); far != piece.far.end()) {
      c.line("(label " + far->second + ")");
      piece.far.erase(far);
    }
    if (fret_here) {
      c.fret_name.clear();
      unboxed[x[0]] = getiv_paired ? getiv_pair : emit_fret_got(c);
    }
    fret_fold_emit(c, fret_fold.fall(idx + 1, oc.esc));  // the RETURN this falls into (flt_ret_wide)
    if (idx == pvf_held_until) {  // (Float upvars)
      c.pvf_held.clear();
      pvf_held_until = SIZE_MAX;
    }
    if (idx == flt_rret) {  // the region's end gives its operator's result (flt_ret_region)
      if (const auto u = unboxed.find(x[0]); u != unboxed.end()) {
        emit_fret_give(c, flt_rfret, c.reg(x[0]), u->second);
        unboxed.erase(u);
      }
    }
    // the last instruction of a rescue clause that falls through leaves it: its pop (a jump or a return pops on its own edge)
    if (in.op != mrb::OP_JMP && in.op != mrb::OP_JMPUW && in.op != mrb::OP_RETURN && in.op != mrb::OP_RETURN_BLK &&
        in.op != mrb::OP_RETSELF && in.op != mrb::OP_RETNIL && in.op != mrb::OP_RETFALSE && in.op != mrb::OP_RETTRUE &&
        in.op != mrb::OP_STOP && in.op != mrb::OP_BREAK) {
      emit_pops(c, pops(in.pc, in.pc + in.len));
    }
    } catch (const Refused &e) {
      // in report mode the instruction's IR is dropped and the scan goes on (no IR is written then)
      if (g_report == nullptr) {
        if (lenient_mark < 0) throw;
        if (static_cast<std::size_t>(lenient_mark) <= c.body.size()) {
          c.body.cut(static_cast<std::size_t>(lenient_mark), false);
        } else {  // (a mark past the text: it grows to the mark, as a string's resize does)
          std::string text = c.body.str();
          text.resize(static_cast<std::size_t>(lenient_mark));
          c.body.str(text);
          c.body.seekp(0, std::ios::end);
        }
        c.line("(eval (call void &\"mrbbc_refused\" @\"" + symbol_data(sh, fname + (mname.empty() ? "" : " (" + mname + ")") + ": " + e.what()) + "\"))");
        return;  // (the instruction's lowering ends here: the rest of it was cut back)
      }
      refuse_or_record(fname, mname, e.what());
    }
}

void lower_irep(Shared &sh, const mrb::Irep &irep, const std::string &fname, Kind kind) {
  auto name_it = sh.method_names.find(&irep);
  const std::string mname = name_it == sh.method_names.end() ? "" : name_it->second;
  std::vector<mrb::Catch> base_catches, extra_catches;  // mixed mode (split_catches): the ensure's catches and the others
  const bool split = split_catches(irep, kind, base_catches, extra_catches);
  if (!irep.catches.empty() && !rescue_region(irep, kind) && !split && !nested_regions(irep, kind)) {
    const char *what = kind == Kind::Main ? "the main program" : kind == Kind::Method ? "a method" : kind == Kind::Class ? "a class body" : "a block";
    refuse_or_record(fname, mname, std::string("refused: ") + what + (mname.empty() ? "" : " " + mname) + " has a catch table (" + std::to_string(irep.catches.size()) + " entries" + [&] { std::string d; for (const mrb::Catch &h : irep.catches) d += " [" + std::to_string(h.type) + " " + std::to_string(h.begin) + "-" + std::to_string(h.end) + " to " + std::to_string(h.target) + "]"; return d; }() + ")");
  }
  // SYM_TO_PROC: the block of a `&:name` is lowered as the call of the method named, wherever it goes, so a program's own
  // Symbol#to_proc (which the pinned mruby asks for that block) would be passed over: refused
  if (kind == Kind::Method && mname == "to_proc") {
    const auto lx = sh.lexical.find(&irep);
    if (lx != sh.lexical.end() && (lx->second == "Symbol" || lx->second == "Object::Symbol"))
      refuse_or_record(fname, mname, "refused: a program's Symbol#to_proc is not lowered yet (the block of a &:name calls the method named)");
  }
  // the parameters of the body: a method or a block takes its required and optional ones (a block with two or more splats a
  // single array argument, see the prologue); a class body takes none and has no ENTER
  Params pr;
  if (kind == Kind::Method || kind == Kind::Block) {
    if (!body_params(irep, pr) || !block_param_unread(irep, pr, kind == Kind::Method || kind == Kind::Block)) {
      refuse_or_record(fname, mname, "refused: " + fname + " has a block parameter (&b), which is not lowered yet");
    }
    if (kind == Kind::Block && pr.noblock) {
      refuse_or_record(fname, mname, "refused: " + fname + " has a &nil parameter, which a block does not lower yet");
    }
  }
  const long req = pr.req, opt = pr.opt;
  const long len = pr.len();      // the registers 1..len take the parameters
  const long bslot = pr.block_slot();  // the block slot: after the keyword hash (R(len+1)) when there are keyword parameters
  std::vector<mrb::Insn> insns = decode_lowered(irep);
  // loops and runs of arithmetic versioned on their operands' types (copies appended)
  const VerLoops ver = g_report != nullptr ? VerLoops{} : ver_regions(sh, irep, insns, ver_loops(sh, irep, insns));
  const std::map<std::size_t, VecLoop> vec = vec_loops(sh, irep, insns);  // (VEC_LOOPS)

  // A `class << obj` body defines singleton methods of self, and its calls on self (sclass_call: attr_* of literal symbols,
  // private, public and protected with no arguments, alias_method of literal names) are lowered as such. Its self (R0) is
  // the object, not its singleton class, so what acts on self (sclass_self_op) is refused there and in the blocks it makes,
  // except those calls, and in the body itself its defs, an alias and, in a `class << self` of a class body, a constant
  // (a constant of the singleton class). Code that does not touch self (literals, calls on other receivers, constant reads in
  // the body's lexical scope) is lowered as in any class body.
  if (sclass_home(sh, irep, kind) != nullptr) {
    std::set<std::size_t> calls;  // the indices of the instructions of the calls that are lowered
    for (std::size_t i = 0; kind == Kind::Class && i < insns.size(); ++i) {
      std::size_t first = i;
      if (sclass_call(sh, irep, insns, i, first)) {
        for (std::size_t t = first; t <= i; ++t) calls.insert(t);
      }
    }
    for (std::size_t i = 0; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      if (calls.count(i) != 0 || !sclass_self_op(in.op)) continue;
      if (kind == Kind::Class && sclass_singleton_call(sh, irep, insns, i)) continue;  // a call on the singleton class (below)
      // attr_* of names known at run time: mrbbc_attr_dyn on the singleton class (see the SSEND case)
      if (kind == Kind::Class && in.op == mrb::OP_SSEND && dyn_attr_site(sh, irep, kind, insns, i)) continue;
      if (sclass_block_eval(sh, irep, kind, in)) continue;
      // class_eval and module_eval with no block are of a String, which raises whatever self is (excon's and Faraday's request
      // methods)
      if (in.op == mrb::OP_SSEND) {
        const std::string &en = sym_at(irep, in.args[1], in.pc);
        if ((en == "class_eval" || en == "module_eval") && sh.defined.count(en) == 0) continue;
      }
      // define_method on self: a singleton method of the object (see the SSEND case)
      if ((in.op == mrb::OP_SSENDB || in.op == mrb::OP_SSEND) && (in.args[2] >> 4) == 0 &&
          sym_at(irep, in.args[1], in.pc) == "define_method")
        continue;
      // require, require_relative, raise and fail of a program that defines none of them: Kernel's functions, which do not look
      // at self (the closed world's no-op load, mrbbc_require; mrbbc_raise_call), so the body's self does not matter
      if ((in.op == mrb::OP_SSEND || in.op == mrb::OP_SSEND0 || in.op == mrb::OP_SSENDB)) {
        const std::string &kn = sym_at(irep, in.args[1], in.pc);
        if ((kn == "require" || kn == "require_relative" || kn == "raise" || kn == "fail") && sh.defined.count(kn) == 0) continue;
      }
      if (kind == Kind::Class && (in.op == mrb::OP_ALIAS || in.op == mrb::OP_UNDEF || in.op == mrb::OP_LOADSELF)) continue;
      if (kind == Kind::Class && in.op == mrb::OP_SETCONST && sh.sclass_self.count(&irep) != 0) continue;
      if (kind == Kind::Class && in.op == mrb::OP_SETCONST && sym_at(irep, in.args[1], in.pc).find('#') != std::string::npos)
        continue;
      // in a `class << self` body of a class: an instance variable is the singleton class's, a class variable the class's own
      // (CRuby's cvar scope skips singleton classes); both are lowered below
      if (kind == Kind::Class && sh.sclass_self.count(&irep) != 0 &&
          (in.op == mrb::OP_GETIV || in.op == mrb::OP_SETIV || in.op == mrb::OP_GETCV || in.op == mrb::OP_SETCV))
        continue;
      // a class or module opened in a `class << self` body of a class (CLASS or MODULE, then the EXEC of its body unless the
      // body is empty): one of the singleton class (mrbbc_class_singleton)
      if (kind == Kind::Class && sh.sclass_self.count(&irep) != 0) {
        auto opens = [](const mrb::Insn &o) { return o.op == mrb::OP_CLASS || o.op == mrb::OP_MODULE; };
        if (opens(in)) continue;
        const std::size_t open_at = before(insns, i);
        if (in.op == mrb::OP_EXEC && open_at < insns.size() && opens(insns[open_at]) && insns[open_at].args[0] == in.args[0]) continue;
      }
      if (in.op == mrb::OP_SSEND || in.op == mrb::OP_SSEND0 || in.op == mrb::OP_SSENDB) {
        // named, so that a report sorts it by the method (a gem's delegate, mruby's define_method, ...)
        const std::string why = std::string("refused: ") + in.name + " of method '" + sym_at(irep, in.args[1], in.pc) +
                                "' in a class << body (whose self the lowering does not make) is not lowered yet (pc " +
                                std::to_string(in.pc) + ")";
        if (g_report == nullptr && lenient_mode()) {
          sh.lenient_why[{&irep, in.pc}] = why;
          continue;
        }
        refuse_or_record(fname, mname, why);
        continue;
      }
      const std::string why2 = std::string("refused: a class << body with ") + in.name +
                                         " (defs, attr_reader, attr_writer and attr_accessor of symbols, alias, alias_method of"
                                         " symbols, private, public or protected with no arguments, constants of a class << self"
                                         " and code that does not use self are lowered; pc " + std::to_string(in.pc) + ")";
      if (g_report == nullptr && lenient_mode()) {
        sh.lenient_why[{&irep, in.pc}] = why2;
        continue;
      }
      refuse_or_record(fname, mname, why2);
    }
  }
  // A define_method body (Shared::dm_bodies) and the blocks in it run as the method's body, with its receiver as self. Its super
  // is the defined method's (mrbbc_dm_super), a zsuper CRuby's RuntimeError (mrbbc_dm_zsuper); a yield and block_given? read
  // the block of the method the body was made in, as any block's do (CRuby's), and a break in the body itself leaves the
  // method, as a lambda's does (the body is a lambda body).
  const mrb::Irep *dm_body = kind == Kind::Block ? dm_home(sh, &irep) : nullptr;
  std::set<std::size_t> starts;
  for (const mrb::Insn &in : insns) starts.insert(in.pc);
  std::set<std::size_t> ends;  // a jump may go to the end of the iseq (a fall-off return)
  ends.insert(irep.iseq.size());
  // Mixed mode (split_catches): an ensure, alone or with the rescue of its body, and further rescues (extra), each a region of
  // nested mode. The clause of an extra rescue is [its handler, the target of the jump at its region's end): its EXCEPT,
  // RESCUE and RAISEIF are lowered as nested mode's, with the error record nerr (see ntok below), not the ensure's.
  struct XClause {
    std::size_t rt, end;
  };
  std::vector<XClause> xclauses;
  // the clauses of the extra rescues, checked: "" when they are lowered, else the reason
  auto prepare_extras = [&]() -> std::string {
    xclauses.clear();
    for (const mrb::Catch &h : extra_catches) {
      std::size_t ce = 0;
      for (const mrb::Insn &in : insns) {
        if (in.pc == h.end && in.op == mrb::OP_JMP) ce = jump_target(in, s16(in.args[0]));
      }
      if (!(h.begin < h.end && h.end <= h.target && ce > h.target)) {
        return "a rescue whose clause end is not known, with an ensure, is not lowered yet";
      }
      xclauses.push_back({h.target, ce});
    }
    for (const mrb::Catch &a : extra_catches) {
      for (const mrb::Catch &b : extra_catches) {
        if (&a == &b) continue;
        const bool disjoint = a.end <= b.begin || b.end <= a.begin;
        const bool nested = (b.begin <= a.begin && a.end <= b.end) || (a.begin <= b.begin && b.end <= a.end);
        if (!disjoint && !nested) return "rescues with an ensure that are neither nested nor disjoint are not lowered yet";
      }
    }
    return "";
  };
  // the innermost clause of an extra rescue that holds pc (nullptr: none)
  auto xclause_at = [&](std::size_t pc) -> const XClause * {
    const XClause *best = nullptr;
    for (const XClause &k : xclauses) {
      if (pc >= k.rt && pc < k.end && (best == nullptr || k.end - k.rt < best->end - best->rt)) best = &k;
    }
    return best;
  };
  bool mixed = split && !extra_catches.empty();
  if (mixed) {
    const std::string why = prepare_extras();
    if (!why.empty()) {
      refuse_or_record(fname, mname, "refused: " + why);
      mixed = false;
    }
  }
  // A rescue inside an ensure (two catches) is lowered with two regions, if its shape is the one rescue_ensure_shape checks.
  // A rescue that only starts where the ensure does (`begin; v = begin x rescue y end; ...; ensure ...`) is not that shape: it
  // is an extra rescue of the ensure alone.
  RescueEnsure two_pcs;
  bool two = split && base_catches.size() == 2 && (mixed || extra_catches.empty());
  if (two) {
    const std::string why = rescue_ensure_shape(base_catches, insns, starts,
                                                [&](std::size_t pc) { return xclause_at(pc) != nullptr; }, two_pcs);
    if (!why.empty()) {
      two = false;
      extra_catches.push_back(base_catches[1]);
      base_catches.pop_back();
      const std::string why2 = prepare_extras();
      mixed = why2.empty();
      if (!mixed) refuse_or_record(fname, mname, "refused: " + why);
    }
  }
  // an ensure alone with further rescues
  const bool ensure_mixed = mixed && base_catches.size() == 1;
  if (!mixed) xclauses.clear();
  // Nested mode: several rescue catches, one region each (nested_regions), with the regions of catches inside others nested.
  const bool nest = nested_regions(irep, kind);
  // the word of a region's record that holds its error record's address (nested mode): word 64, or 88 in a block, whose
  // words 40..80 hold the block's argc, frame, home, disp, retval and rethome (emit_protect)
  const std::size_t errw = kind == Kind::Block ? 88 : 64;
  // A block with a def or a visibility call (`included do ... begin; def ...`): its regions reach the block's visibility slot
  // through word 120 of the record, which is then 128 bytes.
  bool block_vis = false;
  for (const mrb::Insn &in : insns) {
    if (kind != Kind::Block || block_vis) break;
    if (in.op == mrb::OP_DEF || in.op == mrb::OP_TDEF) {
      block_vis = true;
    } else if (in.op == mrb::OP_SSEND || in.op == mrb::OP_SSENDB || in.op == mrb::OP_SEND || in.op == mrb::OP_SENDB) {
      const std::string called = sym_at(irep, in.args[1], in.pc);
      block_vis = called == "private" || called == "public" || called == "protected" || called == "module_function" ||
                  called.compare(0, 4, "attr") == 0;
    }
  }
  const std::size_t rec_size = block_vis ? 128 : 96, carrier_size = block_vis ? 128 : 120;
  // The protected regions. A rescue (or an ensure) of the method is region 1: the body [rb, re), whose handler is at rt. Its
  // code is a separate function (fname_r) that mrbbc_protect runs. With two, region 2 is the rescue clause's [rb2, re2) (fname_r2),
  // which the handler starts before. The ensure clause is at ens (for an ensure alone, ens is the handler, rt).
  const bool rescue = two || ensure_mixed || rescue_region(irep, kind);
  const bool ensure = two || ensure_mixed || ensure_region(irep, kind);
  // a plain rescue (no ensure, nested or second region) with --gc-split keeps its error in a slot of one pointer that a raise
  // fills (mrbbc_protect_p) instead of a whole record on the stack: the deepest stacks hold rescues
  const bool err_slot = g_gc_split && rescue && !ensure && !two && !nest && !mixed;
  std::size_t rb = 0, re = 0, rt = 0, ens = 0;
  if (two) {
    rb = two_pcs.rb;
    re = two_pcs.re;
    rt = two_pcs.rt;
    ens = two_pcs.ens;
  } else if (rescue) {
    const mrb::Catch &h0 = ensure_mixed ? base_catches[0] : irep.catches[0];
    rb = h0.begin;
    re = h0.end;
    rt = h0.target;
    ens = ensure ? rt : 0;
    // a method's or a block's pc 0 is its ENTER; a class body or the main program may open the region at once
    if (!((rb > 0 || kind == Kind::Class || kind == Kind::Main) && rb < re && re <= rt) || !starts.count(rb) || !(starts.count(re) || re == irep.iseq.size()) ||
        !starts.count(rt)) {
      throw std::runtime_error("malformed: the handler of " + fname + " does not bound instructions");
    }
  }

  // The frame: the irep's registers, and the register a TDEF writes (mruby's VM has room past nregs for it, as the class
  // bodies that define methods show, where TDEF writes R(1) with nregs 1).
  // mruby's codegen does not count every register a call names: a zsuper in a class body is `LOADNIL 2` and `SUPER 1 0` with
  // nregs 2 (vm.c's stack has room past nregs), so the frame has a few registers past the irep's count.
  unsigned frame_regs = irep.nregs + kRegSlack;
  for (const mrb::Insn &in : insns) {
    if (in.op == mrb::OP_TDEF && in.args[0] + 1u > frame_regs) frame_regs = in.args[0] + 1u;
  }
  // a method and a block keep their block in R(bslot), where the VM's caller leaves it (a zsuper or a super reads it from there)
  if ((kind == Kind::Method || kind == Kind::Block) && frame_regs < static_cast<unsigned>(bslot) + 1u) {
    frame_regs = static_cast<unsigned>(bslot) + 1u;
  }
  // (past every register the irep names, whose numbers lower_super_core maps)
  const unsigned super_regs = kind == Kind::Method && !g_module_mode && core_super_scope(sh, irep) ? super_ext_regs(insns, static_cast<unsigned>(bslot)) : 0;
  const unsigned super_ext = super_regs != 0 ? std::max(frame_regs, static_cast<unsigned>(bslot) + super_regs) : 0;
  if (super_ext != 0) frame_regs = super_ext + super_regs;
  // a rest parameter that does not escape (vrest_plan): its elements and a call vector's scratch in registers past the others
  VrestPlan vrest = vrest_plan(sh, irep, kind, pr);
  if (vrest.on) vrest.ext = frame_regs, frame_regs += kVrestMax + 2;
  // OWN_MATCH: the body's last match while its callees run
  const std::map<std::size_t, int> own_match = match_plan(sh, irep, insns, kind == Kind::Block);
  const unsigned match_slot = own_match.empty() ? 0 : frame_regs++;
  // --source-positions: the line of the function's last call, in a register past the others (its regions write it too)
  if (g_source_positions) frame_regs += 1;

  Ctx c(sh, irep, kind, frame_regs);
  c.super_ext = super_ext;
  c.super_block = static_cast<unsigned>(bslot);
  c.vrest_ext = vrest.ext;
  if (kind == Kind::Method && multi_ret(sh, irep) != 0) {
    c.mret = c.fresh();
  }
  if (kind == Kind::Method && flt_ret(sh, irep)) c.fret = c.fresh();
  if (kind == Kind::Method) sret_setup(c, irep);  // (objects a callee makes in its caller's slot)
  if (kind == Kind::Block && flt_blk(sh, irep).ret) c.fret = c.fresh();  // (Float block results)
  if (kind == Kind::Method && c.fret.empty() && fret_reader_body(irep)) c.fret = c.fresh();  // (Float readers)
  emit_vargs_fill(c, sh, irep);
  // a method, the main program, a class body or a block whose own closures keep its frame: the frame is on the heap, owned by the record, so
  // the closures outlive the call. Its regions (rescue, ensure, nested catches) run in functions that take the frame from the
  // protect record (emit_protect), which names the frame as the body does, so they use the heap frame too.
  // builtin iterators run as loops here (iter_inline): their BLOCK is made only on the call's other path, and a frame whose
  // every closure is such a block stays on the stack (iter_stack_frame)
  std::map<std::size_t, IterSite> iter_sites = iter_inline_sites(sh, irep, insns, kind);
  std::set<std::size_t> iter_blocks;
  for (const auto &e : iter_sites) iter_blocks.insert(e.second.block_pc);
  const std::set<std::size_t> clo_reuse = clo_reuse_sites(sh, irep, insns);  // lambdas reused in a loop
  c.heap = makes_frame_closure(irep) && !iter_stack_frame(irep, vrest_stack_sites(iter_sites, vrest)) &&
           !iter_open_frame(c, irep, iter_sites);
  c.owns = c.heap;
  if (!c.heap && !c.open_frame && kind != Kind::Class && iter_open_below(sh, irep)) c.open_frame = true;  // (map frames of blocks)
  if (c.heap && kind == Kind::Block) sh.heap_blocks.insert(number_of(sh.block_ids, irep, "block"));
  for (unsigned i = 0; i < frame_regs; ++i) {
    c.line("(let " + c.reg(i) + " (ptr unsigned_char) (offset $\"frame\" " + num(kV() * i) + "))");
  }
  if (pr.kd != 0) c.kdict = static_cast<unsigned>(len + 1);
  if (kind == Kind::Method || kind == Kind::Block) {
    // R(0) is self. mrbbc_bind writes the parameters as vm.c's ENTER binds them: R(1..len) and the keyword hash R(len+1) when
    // there are keyword parameters, from the arguments the call gave (argv[1..argc] and, for a method, the keyword flag %4).
    // It returns the count of optional parameters given, which the ENTER jumps choose the defaults by. A method's arguments are
    // checked by the runtime (mrbbc_find); a block's are not (non-strict, and a splatted array argument is one of them).
    const bool method = kind == Kind::Method;
    // (a block that BLOCK_ENTER covers gets self with its parameters)
    const bool block_enter = !method && !c.heap && !g_enter_inline && !g_rc_counts && !vrest.on && pr.kd == 0;
    if ((!method || c.heap) && !block_enter) c.line("(copy " + vsize() + " " + c.reg(0) + " %1)");
    // vm.c's ENTER for a `&nil` parameter: a block given to the method is an ArgumentError (before the parameters are bound)
    if (pr.noblock) c.line("(eval (call void &\"mrbbc_noblock\" %2))");
    c.given = c.fresh();
    // a define_method body of keyword parameters takes the keywords of the method's call (mrbbc_dm_kw, from mrbbc_dm_call)
    std::string kwop = method ? "%4" : "(const long 0)";
    // and so does any block of keyword parameters that instance_exec runs with keywords (mrbbc_instance_exec_kw); the flag is 0
    // for any other yield
    if (!method && pr.kd != 0) {
      kwop = c.fresh();
      c.line("(let " + kwop + " long (call long &\"mrbbc_dm_kw\"))");
    }
    // a ruby2_keywords method: the call's keyword Hash, the last element of the rest parameter, is a flagged copy
    // (a line of its own before the bind, so the bind stays out of the frame's entry call)
    const bool r2k = method && g_r2k && pr.rest != 0 && pr.kd == 0;
    if (r2k) {
      c.line("(eval (call void &\"mrbbc_r2k_enter\" %1 %3 %4 (const long " + num(number_of(sh.method_ids, irep, "method")) + ")))");
    }
    const unsigned long strict_f = (method || sh.dm_bodies.count(&irep) != 0 || sh.lambda_bodies.count(&irep) != 0 || kernel_lambda_body(sh, &irep)) ? 1UL : 0UL;
    const unsigned long fast_f = fast_params(pr) ? 1UL : 0UL;
    const unsigned long shape = static_cast<unsigned long>(req & 0x3f) |
                                (static_cast<unsigned long>(opt & 0x3f) << 6) |
                                (static_cast<unsigned long>(pr.post & 0x3f) << 12) |
                                (static_cast<unsigned long>(pr.rest & 1) << 18) |
                                (static_cast<unsigned long>(pr.kd & 1) << 19) |
                                (strict_f << 20) |
                                (fast_f << 21) |
                                // KW_REC: of a body with keyword parameters, which has no fast bit: its keyword register
                                // may be a record, so a call without keywords needs no Hash (mrbbc_bind)
                                ((method && kw_rec_on() && kw_direct_body(irep) ? 1UL : 0UL) << 21);
    if (vrest.on) {
      // a rest parameter that is not made (vrest_plan): its count, and its elements in the extra registers
      c.line("(let " + c.given + " long (call long &\"mrbbc_vrest_bind\" " + c.reg(1) + " " + c.reg(vrest.ext) + " %1 %3 " +
             kwop + " (const long " + std::to_string(shape) + ")))");
    } else if (block_enter || (method && !c.heap && !pr.noblock && !r2k)) {
      c.enter_given = c.given;
      c.enter_shape = shape;
      if (!method) c.line(kBlockBindMark);
    } else if (!method && g_enter_inline && word_layout() && !g_rc_counts && !g_rc_heap && kwop == "(const long 0)" &&
               ((shape >> 6) & 0x3fffUL) == 0 && req <= 8) {
      // mrbbc_bind's common case in place (as ENTER_INLINE binds a method): a block with only required parameters that
      // is given as many copies them; any other count (an Array to spread, a short yield) calls the runtime
      const std::string same = c.fresh(), full = c.fresh();
      c.line("(let " + c.given + " long (const long 0))");
      // (a block without parameters takes any count: mrbbc_bind's second case, `240.times { ... }`)
      if (req == 0) c.line("(let " + same + " bool (const bool 1))");
      else c.line("(let " + same + " bool (eq long %2 (const long " + std::to_string(req) + ")))");
      c.line("(if " + same + " (then");
      for (unsigned i = 1; i <= static_cast<unsigned>(req); ++i) {
        const std::string sp = c.fresh();
        // (a word's load and store: the C emitter has no copy statement inside a branch)
        c.line("  (let " + sp + " (ptr unsigned_char) (offset %1 " + num(static_cast<long>(i) * kV()) + "))");
        const std::string w = load_word(c, sp), dp = c.fresh();
        c.line("  (let " + dp + " (ptr " + wty() + ") (offset " + c.reg(i) + " 0))");
        c.line("  (store " + wty() + " " + dp + " " + w + ")");
      }
      c.line(") (else");
      c.line("  (let " + full + " long (call long &\"mrbbc_bind\" " + c.reg(1) + " %1 %2 " + kwop + " (const long " +
             std::to_string(shape) + ")))");
      c.line("  (set " + c.given + " " + full + ")))");
    } else {
      c.line("(let " + c.given + " long (call long &\"mrbbc_bind\" " + c.reg(1) + " %1 " + (method ? "%3" : "%2") + " " +
             kwop + " (const long " + std::to_string(shape) + ")))");
    }
    // (a copy nothing reads is left out: the register stays nil, and a C compiler passes no block to a function that ignores it)
    if (method && (pr.noblock || g_rc_counts || block_slot_read(irep, insns, static_cast<unsigned>(bslot))))
      c.line("(copy " + vsize() + " " + c.reg(static_cast<unsigned>(bslot)) + " %2)");
    // a block's &b: the block its yield was handed (`pr.call(args) { }`, mrbbc_call_any_blk), else nil (mrbbc_blk_param)
    if (!method && pr.blk) c.line("(eval (call void &\"mrbbc_blk_param\" " + c.reg(static_cast<unsigned>(bslot)) + "))");
    pblk_entry_prologue(c, irep, kind);  // a second entry reads its block's record (pblk_*)
    // IVAR_DIRECT: the guard, for a body with a site it serves. A body with regions has sites in other functions, which
    // do not see the guard's register.
    const auto self_cls = g_ivar_self.find(&irep);
    if (ivar_direct_on() && irep.catches.empty() && self_cls != g_ivar_self.end() && g_ivar_fam.count(self_cls->second) != 0) {
      long need = 0;
      for (const mrb::Insn &in : insns) {
        if (in.op != mrb::OP_GETIV && in.op != mrb::OP_SETIV) continue;
        need = std::max(need, ivar_family_slot(self_cls->second, sym_at(irep, in.args[1], in.pc)) + 1);
      }
      // (and the variables of the small methods its sends may inline, CALL_INLINE: their self may be this one)
      if (g_inline_calls && g_coverage_map.empty()) {
        for (const mrb::Insn &in : insns) {
          if (in.op != mrb::OP_SEND && in.op != mrb::OP_SSEND) continue;
          const auto named = sh.methods_named.find(sym_at(irep, in.args[1], in.pc));
          if (named == sh.methods_named.end()) continue;
          for (const int m : named->second) {
            const Shared::InlCallee *e = inline_callee(sh, m);
            if (e == nullptr) continue;
            for (const mrb::Insn &q : e->insns) {
              if (q.op != mrb::OP_GETIV && q.op != mrb::OP_SETIV) continue;
              need = std::max(need, ivar_family_slot(self_cls->second, sym_at(*e->body, q.args[1], q.pc)) + 1);
            }
          }
        }
      }
      // FE_SELF_SITE: and those of the small methods whose fast code its calls on self may have in place (fe_inline), which
      // then count no slots themselves. Only a body that has a guard anyway: a slot every layout of the family has.
      if (need > 0 && g_fe_self_site && g_fast_entry && g_fe_inline_on && g_fe_calls) {
        for (const mrb::Insn &in : insns) {
          if (in.op != mrb::OP_SSEND && in.op != mrb::OP_SSEND0) continue;
          const auto named = sh.methods_named.find(sym_at(irep, in.args[1], in.pc));
          if (named == sh.methods_named.end()) continue;
          for (const int m : named->second) {
            if (m < g_method_base || static_cast<std::size_t>(m - g_method_base) >= sh.methods.size()) continue;
            const mrb::Irep *callee = method_body(sh, m);
            if (callee == nullptr || sh.pruned.count(callee) != 0 || sh.instance_defs.count(callee) == 0 ||
                g_ivar_self.count(callee) == 0)
              continue;
            std::vector<mrb::Insn> qs;
            try {
              qs = decode_lowered(*callee);
            } catch (const std::exception &) {
              continue;
            }
            if (static_cast<int>(qs.size()) > kFeInlineInsns) continue;
            for (const mrb::Insn &q : qs) {
              if (q.op != mrb::OP_GETIV && q.op != mrb::OP_SETIV) continue;
              need = std::max(need, ivar_family_slot(self_cls->second, sym_at(*callee, q.args[1], q.pc)) + 1);
            }
          }
        }
      }
      if (need > 0) {
        c.ivar_need = need;
        c.ivar_cref = self_cls->second;
        c.ivar_ok = ivar_direct_guard(c, g_ivar_fam.at(self_cls->second), need,
                                      g_rt_direct && need <= kIvPoisonSlots ? &c.ivar_obj : nullptr);
        // FE_GATE: the word of the budgets of the body's call sites with fast code in place (fast_body), read here once.
        // Not in a body with a loop: its sites would follow their budgets only at the body's next call, and a read at the
        // loop's head costs the loop more than its sites' loads (the CPU's loop of optcarrot).
        bool sends = false, loops = false;
        for (const mrb::Insn &in : insns) {
          sends = sends || ((in.op == mrb::OP_SEND || in.op == mrb::OP_SSEND || in.op == mrb::OP_SEND0 || in.op == mrb::OP_SSEND0) &&
                            sh.methods_named.count(sym_at(irep, in.args[1], in.pc)) != 0);
          if (in.op == mrb::OP_JMP || cond_jump(in.op))
            loops = loops || jump_target(in, s16(in.args.at(in.op == mrb::OP_JMP ? 0 : 1))) <= in.pc;
        }
        if (sends && !loops && g_fe_gate && g_fast_entry && g_fe_inline_on && g_fe_calls && g_rt_direct && word_layout() && g_value_bytes == 8 &&
            g_pointer_bytes == 8) {
          c.fe_gate_cell = "@\"mrbbc_feg" + std::to_string(g_fe_gates++) + "\"";
          c.fe_gate = c.fresh();
          c.fe_gate_ok = c.fresh();
          c.line("(let " + c.fe_gate + " long (load long " + c.fe_gate_cell + "))");
          c.line("(let " + c.fe_gate_ok + " long " + c.fe_gate + ")");
          c.line("(if " + c.ivar_ok + " (then) (else (set " + c.fe_gate_ok + " (const long -1))))");
          sh.data << "(global " << c.fe_gate_cell.substr(1) << " (array 8 char) 8 8 (static)" << cache_cell_tls() << " (init (zero 0 8)))\n";
        }
      }
    }
  }
  if (kind == Kind::Class) {
    // R(0) is self; a class body takes no parameters
    c.line("(copy " + vsize() + " " + c.reg(0) + " %1)");
  }
  if (kind == Kind::Main) {
    // R(0) is the main object, self of the top level (mruby's main: an Object that prints as "main")
    // the name says whether the frame records hold source positions (mrbrt.h): a runtime of the other kind does not link
    c.line(std::string("(eval (call void &\"") + (!g_source_positions ? "mrbbc_main_object" : g_gc_split ? "mrbbc_main_object_srcpos_split" : "mrbbc_main_object_srcpos") +
           "\" " + c.reg(0) + "))");
    const std::string reqkw = reqkw_table(sh);
    if (!reqkw.empty()) {
      add_data(sh, "mrbbc_reqkw_names", reqkw);
      c.line("(eval (call void &\"mrbbc_reqkw\" @\"mrbbc_reqkw_names\"))");
    }
    const std::string kwd = kw_direct_table(sh);  // KW_REC: the methods that take their keywords from a record
    if (!kwd.empty()) {
      add_data(sh, "mrbbc_kw_direct_names", kwd);
      c.line("(eval (call void &\"mrbbc_kw_direct\" @\"mrbbc_kw_direct_names\"))");
    }
    if (!sh.cslot_id.empty()) {
      // STATIC_CONST: the slots of the constants (mrbbc_getconst_ds), zeroed: nothing is defined yet
      const std::string bytes = std::to_string(sh.cslot_id.size() * static_cast<std::size_t>(g_value_bytes));
      sh.data << "(global \"mrbbc_cslots\" (array " << bytes << " char) " << bytes << " 8 (static) (init (zero 0 " << bytes << ")))\n";
      c.line("(eval (call void &\"mrbbc_cslots_init\" @\"mrbbc_cslots\" (const int " + std::to_string(sh.cslot_id.size()) + ")))");
      // --closed-native: the core and host constants the program reads by name, each one global read once now
      for (const auto &[key, id] : sh.cslot_id) {
        if (key.compare(0, 8, "\x01native:") != 0) continue;
        const std::string p = c.fresh();
        c.line("(let " + p + " (ptr unsigned_char) (offset @\"mrbbc_cslots\" " + std::to_string(static_cast<long>(id) * g_value_bytes) + "))");
        const std::string path = g_closed_native.at(key.substr(8));
        std::size_t at = 0;
        bool first = true;
        while (at <= path.size()) {
          std::size_t sep = path.find("::", at);
          if (sep == std::string::npos) sep = path.size();
          const std::string seg = path.substr(at, sep - at);
          if (first) c.line("(eval (call void &\"" + sym_str_fn("mrbbc_getconst") + "\" " + p + " " + sym_str_arg(sh, seg) + "))");
          else c.line("(eval (call void &\"" + sym_str_fn("mrbbc_getmcnst") + "\" " + p + " " + p + " " + sym_str_arg(sh, seg) + "))");
          first = false;
          at = sep + 2;
        }
      }
    }
    // mrbgem layers: the classes of the removed gems (their constants NameError), and the methods of the removed gems a
    // dynamic send or respond_to? of a program symbol may name, with their tokens: static tables (gem_name_table), sorted
    // by name, handed to the runtime in one call (mrbbc_gem_tables)
    if (sh.gems) {
      std::vector<std::string> hidden(sh.gems->hidden_classes().begin(), sh.gems->hidden_classes().end());
      std::vector<std::pair<std::string, std::string>> layers;
      for (const std::string &name : sh.program_syms) {
        const std::string &tokens = sh.gems->tokens(name);
        if (!tokens.empty()) layers.emplace_back(name, " " + tokens + " ");
      }
      std::sort(hidden.begin(), hidden.end());
      hidden.erase(std::unique(hidden.begin(), hidden.end()), hidden.end());
      std::sort(layers.begin(), layers.end());
      layers.erase(std::unique(layers.begin(), layers.end(), [](const auto &a, const auto &b) { return a.first == b.first; }),
                   layers.end());
      if (!hidden.empty() || !layers.empty()) {
        std::vector<std::string> names, tokens;
        for (const auto &l : layers) {
          names.push_back(l.first);
          tokens.push_back(l.second);
        }
        // an empty table's operand is the other table's address: the runtime reads none of a table of 0 names, and
        // not every backend takes a null pointer operand (pathb-c-emit.rb)
        std::string h = gem_name_table(sh, "mrbbc_gemh", hidden), n = gem_name_table(sh, "mrbbc_gemn", names),
                    t = gem_name_table(sh, "mrbbc_gemt", tokens);
        if (hidden.empty()) h = n;
        if (layers.empty()) n = t = h;
        c.line("(eval (call void &\"mrbbc_gem_tables\" " + h + " (const long " + std::to_string(hidden.size()) + ") " + n +
               " " + t + " (const long " + std::to_string(layers.size()) + ")))");
      }
    }
  }
  // a block (including class_blocks and Concern class_methods/included blocks) has public default visibility at its start
  if (g_closed_consts && kind == Kind::Method && !g_closed_host.empty()) {
    // --closed-host: the host's constants exist now (the entry runs after it sets them), each one global read once
    const auto mn = sh.method_names.find(&irep);
    const auto lx = sh.lexical.find(&irep);
    if (mn != sh.method_names.end() && mn->second == "initialize" && lx != sh.lexical.end() && lx->second == "RPG2k") {
      for (const auto &[key, id] : sh.cslot_id) {
        if (key.compare(0, 6, "\x01host:") != 0) continue;
        const std::string p = c.fresh();
        c.line("(let " + p + " (ptr unsigned_char) (offset @\"mrbbc_cslots\" " + std::to_string(static_cast<long>(id) * g_value_bytes) + "))");
        c.line("(eval (call void &\"" + sym_str_fn("mrbbc_getconst") + "\" " + p + " " + sym_str_arg(sh, key.substr(6)) + "))");
      }
    }
  }
  if (kind == Kind::Block) {
    c.add_slot("visibility", kV());
    store_int_const(c, "$\"visibility\"", 0);
  }
  if (kind == Kind::Main || kind == Kind::Class) {
    c.add_slot("visibility", kV());
    if (kind == Kind::Main) store_int_const(c, "$\"visibility\"", 1);
  }
  // The ensure clause's trailing RETURN: the first RETURN after the first RAISEIF at or past the ensure clause. The clause's
  // normal path ends with it; a return out of the body reaches it with retpend set and keeps the value already in ret.
  // A block's ensure clause is entered with the RAISEIF that ends it (the first past the handler): the code after that
  // RAISEIF runs only for a pending return or break, which leaves at once (emit_pending_exit), so no trailing RETURN is needed.
  std::size_t ensure_end = 0, ensure_raise = 0;
  if (ensure) {
    bool past_raise = false;
    for (const mrb::Insn &in : insns) {
      if (in.pc < ens) continue;
      // (the RAISEIF of a rescue in the ensure clause, mixed mode, is that rescue's)
      if (in.op == mrb::OP_RAISEIF && ensure_raise == 0 && xclause_at(in.pc) == nullptr) ensure_raise = in.pc, past_raise = true;
      else if (past_raise && kind != Kind::Block && (in.op == mrb::OP_RETURN || in.op == mrb::OP_RETURN_BLK)) {
        ensure_end = in.pc;
        break;
      }
    }
    // A method whose code after the clause ends with no RETURN (a RETNIL past a loop the ensure is in) has no trailing RETURN:
    // ensure_end stays 0, and a pending return leaves at the clause's RAISEIF (emit_pending_exit), as a block's does.
    if (ensure_raise == 0) throw std::runtime_error("malformed: the ensure handler of " + fname + " has no raise");
  }
  // A jump out of a rescue inside an ensure (a method, two regions): the bodies jump past the ensure clause, and the clause runs
  // first. The jump is held in retpend as target + 2 (0 and 1 are the normal exit and a return) and the clause's exit jump, the
  // one after its RAISEIF (pend_leave), takes it. pend_targets are the targets outside the construct that a body jumps to.
  std::size_t pend_leave = 0;
  std::set<std::size_t> pend_targets;
  // A jump out of an ensure-protected body (a method or a block, with a rescue as well or the ensure alone) and the main
  // program's ensure alone: the body's break or next past the clause is held the same way, and the clause's exit jump
  // (after its RAISEIF) takes it.
  if (((two || ensure) && (kind == Kind::Method || kind == Kind::Block)) || (ensure && !two && kind == Kind::Main)) {
    // (the ensure alone's clause may fall through to the code after it: its exit is that instruction, any op)
    for (std::size_t i = 0; i + 1 < insns.size(); ++i) {
      if (insns[i].pc == ensure_raise && (insns[i + 1].op == mrb::OP_JMP || !two)) pend_leave = insns[i + 1].pc;
    }
    std::size_t leave_end = 0;  // the end of the clause's exit jump: a target at or past it is outside the construct
    for (const mrb::Insn &in : insns) {
      if (pend_leave != 0 && in.pc == pend_leave) leave_end = in.pc + in.len;
    }
    for (const mrb::Insn &in : insns) {
      if (pend_leave == 0 || in.pc < rb || in.pc >= ens) continue;
      if (in.op != mrb::OP_JMP && in.op != mrb::OP_JMPUW && in.op != mrb::OP_JMPIF && in.op != mrb::OP_JMPNOT) continue;
      const std::size_t t = jump_target(in, s16(in.args[0]));
      if (t < rb || t >= leave_end) pend_targets.insert(t);
    }
  }
  Ctx &oc = c;
  // A protected region keeps a pending return or break in this frame while its ensure clause runs (retval holds the
  // value, a root of the collector; rethome the home, a word); the region's epilogue writes them (root_frame).
  if (rescue || nest) c.add_slot("retval", kV());
  // The register frame in the region: the function's own (fpv), where its registers are. The region's `$"frame"` is its
  // slot of collector roots, not the frame, so the body's `$"frame"` (a block's creator frame, a unwind's identity) is fpv.
  const std::string kData = "%900000000";  // the region function's parameter: its data record
  Region reg1, reg2, reg3;
  reg1.ctx = std::make_unique<Ctx>(sh, irep, kind, frame_regs);
  reg2.ctx = std::make_unique<Ctx>(sh, irep, kind, frame_regs);
  reg3.ctx = std::make_unique<Ctx>(sh, irep, kind, frame_regs);
  for (Ctx *rc : {reg1.ctx.get(), reg2.ctx.get(), reg3.ctx.get()}) {
    rc->given = c.given;
    rc->kdict = c.kdict;
    rc->owns = c.owns;  // (a closure made in a region owns the function's heap frame, as one made outside it)
  }
  std::vector<Region *> regions;  // the regions of this irep, in pc order
  // nested mode: one region per catch; its parent is the smallest region containing it (none: the function), and its depth the
  // number of its ancestors. The record slot of its protect call is rec (rdata_<begin>), its error pointer local is errp.
  std::vector<std::unique_ptr<Region>> owned;
  if (nest) {
    for (const mrb::Catch &h : irep.catches) {
      auto r = std::make_unique<Region>();
      r->begin = h.begin;
      r->end = h.end;
      r->fail = h.target;
      r->fn = fname + "_r" + std::to_string(h.begin) + "_" + std::to_string(owned.size());
      r->dispatch = "\"rs" + std::to_string(h.begin) + "_" + std::to_string(owned.size()) + "\"";
      r->rec = "rdata_" + std::to_string(h.begin);
      r->errp = err_reg(h.begin);  // a local of the region's own function (numbered apart from registers)
      r->ens = h.type == 1;
      r->tag = std::to_string(h.begin) + "_" + std::to_string(owned.size());
      r->ctx = std::make_unique<Ctx>(sh, irep, kind, frame_regs);
      r->ctx->given = c.given;
      r->ctx->kdict = c.kdict;
      r->ctx->owns = c.owns;
      owned.push_back(std::move(r));
    }
    for (auto &r : owned) {
      for (auto &p : owned) {
        if (p.get() == r.get() || !(p->begin <= r->begin && r->end <= p->end)) continue;
        if (r->parent == nullptr || p->end - p->begin < r->parent->end - r->parent->begin) r->parent = p.get();
      }
      for (const Region *q = r->parent; q != nullptr; q = q->parent) ++r->depth;
      regions.push_back(r.get());
    }
  }
  if (rescue) {
    reg1.begin = rb;
    reg1.end = re;
    reg1.fail = rt;  // a raise in the body goes to the handler (for an ensure alone, to the ensure clause, which is rt)
    reg1.fn = fname + "_r";
    reg1.dispatch = "\"rs" + std::to_string(rb) + "\"";
    regions.push_back(&reg1);
  }
  if (two) {
    reg2.begin = two_pcs.rb2;
    reg2.end = two_pcs.re2;
    reg2.fail = ens;  // a raise in the rescue clause runs the ensure clause with the error pending
    reg2.fn = fname + "_r2";
    reg2.dispatch = "\"rs" + std::to_string(two_pcs.rb2) + "\"";
    regions.push_back(&reg2);
    if (two_pcs.els != 0) {
      // the else clause [els, ens): its own region, whose raise runs the ensure clause with the error pending, as the rescue
      // clause's does (in mruby the ensure catch covers it); the body's exit jump enters it
      reg3.begin = two_pcs.els;
      reg3.end = ens;
      reg3.fail = ens;
      reg3.fn = fname + "_r3";
      reg3.dispatch = "\"rs" + std::to_string(two_pcs.els) + "\"";
      regions.push_back(&reg3);
    }
  }
  // Mixed mode: the extra rescues are regions of nested mode after the ensure's own (base) regions, so a protect call of a base
  // region comes before that of an extra region that starts at the same pc. A base region gets an error pointer too (errp): the
  // record of its extra regions' errors, which is nerr, not the ensure's rerr.
  std::vector<Region *> base_regions(regions.begin(), regions.end());
  // A rescue around the whole ensure (`begin; begin b ensure e end; rescue; h; end`, or a method's rescue around it): the
  // smallest extra region that holds every base region and the ensure clause up to its exit is the ensure's host. The base
  // regions are its children: their protect calls, their dispatch, the ensure clause and its exit checks are in the host's
  // function, which reaches the function's records (retpend, rdata, rerr, retval, rethome) through words 96 to 112 of its
  // record and 72, 80 (carriers below). A raise out of the ensure clause leaves the host to its handler; a held exit (a return,
  // a break or next past the clause) leaves the host through its trampolines (a return is the host's status 1).
  Region *host = nullptr;
  std::set<const Region *> carriers;  // the host and the extra regions around it: their records carry the function's records
  if (mixed) {
    for (Region *b : base_regions) b->errp = err_reg(b->begin);
    std::vector<Region *> xs;
    for (const mrb::Catch &h : extra_catches) {
      auto r = std::make_unique<Region>();
      r->begin = h.begin;
      r->end = h.end;
      r->fail = h.target;
      r->fn = fname + "_r" + std::to_string(h.begin) + "_" + std::to_string(owned.size());
      r->dispatch = "\"rs" + std::to_string(h.begin) + "_" + std::to_string(owned.size()) + "\"";
      r->rec = "rdata_" + std::to_string(h.begin);
      r->errp = err_reg(h.begin);
      r->ctx = std::make_unique<Ctx>(sh, irep, kind, frame_regs);
      r->ctx->given = c.given;
      r->ctx->kdict = c.kdict;
      r->ctx->owns = c.owns;
      xs.push_back(r.get());
      owned.push_back(std::move(r));
    }
    // the base handlers' own instructions (EXCEPT, RAISEIF) are in no extra region
    std::vector<std::size_t> base_handler_pcs{rt, ens, ensure_raise};
    if (two) base_handler_pcs.push_back(two_pcs.nomatch);
    // the construct's extent: its first pc to the end of the ensure clause's RAISEIF
    std::size_t lo = SIZE_MAX, hi = 0;
    for (Region *b : base_regions) lo = std::min(lo, b->begin), hi = std::max(hi, b->end);
    for (const mrb::Insn &in : insns) {
      if (in.pc == ensure_raise) hi = std::max(hi, in.pc + in.len);
    }
    for (Region *r : xs) {
      // a block's ensure clause leaves with a held exit at its RAISEIF, which a host does as a method's (emit_pending_exit)
      if (r->begin <= lo && hi <= r->end && xclause_at(lo) == nullptr && xclause_at(ensure_raise) == nullptr &&
          (host == nullptr || r->end - r->begin < host->end - host->begin)) {
        host = r;
      }
    }
    if (host != nullptr) {
      for (Region *r : xs) {
        if (r->begin <= host->begin && host->end <= r->end) carriers.insert(r);
      }
    }
    for (Region *r : xs) {
      if (carriers.count(r) != 0) continue;
      for (Region *b : base_regions) {
        const bool inside = b->begin <= r->begin && r->end <= b->end, disjoint = r->end <= b->begin || b->end <= r->begin;
        if (!inside && !disjoint) {
          throw Refused("refused: a rescue across the regions of an ensure (pc " + std::to_string(r->begin) + " to " +
                        std::to_string(r->end) + ") is not lowered yet");
        }
      }
      for (std::size_t h : base_handler_pcs) {
        if ((h >= r->begin && h < r->end) || xclause_at(h) != nullptr) {
          throw Refused("refused: a rescue around the clauses of an ensure (pc " + std::to_string(r->begin) + " to " +
                        std::to_string(r->end) + ") is not lowered yet");
        }
      }
    }
    std::vector<Region *> all(base_regions);
    all.insert(all.end(), xs.begin(), xs.end());
    for (Region *r : xs) {
      // the parent: the smallest region (an extra one, or one of the ensure's) that holds it
      for (Region *p : all) {
        if (p == r || !(p->begin <= r->begin && r->end <= p->end)) continue;
        if (r->parent == nullptr || p->end - p->begin < r->parent->end - r->parent->begin) r->parent = p;
      }
    }
    if (host != nullptr) {
      // the base regions are the host's children (an extra region inside a base one already has the base as its parent)
      for (Region *b : base_regions) b->parent = host;
      for (Region *b : base_regions) {
        for (const Region *q = b->parent; q != nullptr; q = q->parent) ++b->depth;
      }
    }
    for (Region *r : xs) {
      for (const Region *q = r->parent; q != nullptr; q = q->parent) ++r->depth;
      regions.push_back(r);
    }
  }
  // the code the ensure's machinery is in: the host's function, or the function's own
  Ctx &hc = host != nullptr ? *host->ctx : oc;
  // The region holding pc, or nullptr for the code of the function (oc).
  auto region_at = [&](std::size_t pc) -> Region * {
    Region *best = nullptr;
    for (Region *r : regions) {
      if (pc >= r->begin && pc < r->end && (best == nullptr || r->end - r->begin < best->end - best->begin)) best = r;
    }
    return best;
  };
  // several_ensures: each ensure's clause is EXCEPT R(a) at its target, then the clause's code, then the first RAISEIF R(a) past
  // it (mruby's codegen keeps R(a) for the clause: a construct nested in the clause uses higher registers). The clause is in the
  // region's parent, whose function holds its records (esave, the root eexc).
  std::vector<std::pair<std::size_t, std::size_t>> ensure_clauses;  // [target, the end of the RAISEIF) of each ensure
  for (Region *r : nest ? regions : std::vector<Region *>()) {
    if (!r->ens) continue;
    const mrb::Insn *ex = nullptr;
    for (const mrb::Insn &in : insns) {
      if (in.pc == r->fail) ex = &in;
    }
    if (ex == nullptr || ex->op != mrb::OP_EXCEPT) throw std::runtime_error("malformed: an ensure clause of " + fname + " does not start with EXCEPT");
    r->ereg = ex->args[0];
    r->elen = ex->len;
    std::size_t end = 0;
    for (const mrb::Insn &in : insns) {
      if (in.pc <= r->fail || r->eraise != 0) continue;
      if ((in.op == mrb::OP_EXCEPT || in.op == mrb::OP_RAISEIF) && in.args[0] == r->ereg) {
        if (in.op == mrb::OP_EXCEPT) throw Refused("refused: an ensure clause that reuses its EXCEPT register is not lowered yet (pc " + std::to_string(in.pc) + ")");
        r->eraise = in.pc;
        end = in.pc + in.len;
      }
    }
    if (r->eraise == 0) throw std::runtime_error("malformed: the ensure handler of " + fname + " has no raise");
    if (region_at(r->eraise) != r->parent || region_at(r->fail) != r->parent) {
      throw Refused("refused: an ensure clause outside its protected region's parent (pc " + std::to_string(r->fail) + ")");
    }
    for (const Region *q : regions) {
      if (q->begin < end && r->fail < q->end && !(r->fail <= q->begin && q->end <= end) && !(q->begin <= r->fail && end <= q->end)) {
        throw Refused("refused: a protected region across an ensure clause (pc " + std::to_string(q->begin) + ")");
      }
    }
    ensure_clauses.push_back({r->fail, end});
    Ctx &pcx = r->parent != nullptr ? *r->parent->ctx : oc;
    pcx.add_slot("eexc_" + r->tag, kV());
  }
  // the ensure (several_ensures) whose clause starts or ends at pc: its EXCEPT or its RAISEIF
  auto ensure_at = [&](std::size_t pc) -> const Region * {
    for (const Region *r : regions) {
      if (r->ens && (r->fail == pc || r->eraise == pc)) return r;
    }
    return nullptr;
  };
  // The code of a rescue clause is [rt, clause_end): for a single rescue, the body's exit jump at re goes past the clause, to
  // the code after the begin block, which is where the clause ends (0 when the body has no such jump, and the clause is not
  // known); with two regions (a rescue inside an ensure), the clause ends at the ensure clause. A bare `raise` in the clause
  // re-raises the rescued error (rerr, which mrbbc_protect recorded), as CRuby's raise re-raises $!.
  std::size_t clause_end = 0;
  if (two) {
    clause_end = two_pcs.els != 0 ? two_pcs.els : ens;
  } else if (rescue) {
    for (const mrb::Insn &in : insns) {
      if (in.pc == re && in.op == mrb::OP_JMP) clause_end = jump_target(in, s16(in.args[0]));
    }
    if (clause_end <= rt) clause_end = 0;
  }

  // $! (mrbbc_errinfo_*): a rescue clause [rt, end) pushes its exception when it starts (EXCEPT) and pops on every edge that leaves
  // it: a jump to a pc outside, a return, a break, and the fall-through at its end (pops). A raise out of it is undone by
  // mrbbc_protect. A single rescue has one clause; nested mode (nested_regions) has one per catch, and a clause inside another is
  // popped by the edges that leave each. Two regions (a rescue inside an ensure) and a clause whose end is unknown are not covered:
  // $! there is refused.
  const bool single = rescue && !two && !ensure && clause_end != 0;
  // An ensure alone in a method or the main program: its clause [rt, the end of its RAISEIF) pushes the pending error when the body
  // raised, or the $! the clause started with otherwise (mrbbc_ensure_enter, at EXCEPT), and pops on the same edges as a rescue's
  // clause. A block's ensure keeps its own pending exits, and is refused.
  // (rescue is also true for an ensure alone, rescue_region takes a type 1 catch too: the ensure alone is `ensure && !two`)
  const bool ensure_pops = ensure && kind != Kind::Block && ensure_raise != 0;
  std::size_t ensure_clause_end = 0;
  if (ensure_pops) {
    for (const mrb::Insn &in : insns) {
      if (in.pc == ensure_raise) ensure_clause_end = in.pc + in.len;
    }
  }
  // Nested mode (several rescue catches, nested_regions): every catch's clause is tracked the same way. A catch whose body has no
  // exit jump past its clause has an unknown end: its $! and bare raise are refused (unknown_rt, the lowest such handler).
  struct Clause {
    std::size_t rt, end;
  };
  std::vector<Clause> clauses;
  std::size_t unknown_rt = SIZE_MAX;
  if (single) clauses.push_back({rt, clause_end});
  else if (rescue && !two && !ensure) unknown_rt = rt;
  if (ensure_pops) clauses.push_back({ens, ensure_clause_end});
  if (nest) {
    for (const Region *r : regions) {
      if (r->ens) continue;  // an ensure's clause tracks no $! (it is refused there, see GETGV)
      std::size_t ce = 0;
      for (const mrb::Insn &in : insns) {
        if (in.pc == r->end && in.op == mrb::OP_JMP) ce = jump_target(in, s16(in.args[0]));
      }
      if (ce > r->fail) clauses.push_back({r->fail, ce});
      else unknown_rt = std::min(unknown_rt, r->fail);
    }
  }
  // mixed mode: the extra rescues' clauses (their ends are known, see xclauses)
  for (const XClause &k : xclauses) clauses.push_back({k.rt, k.end});
  // The error record of nested mode's regions: rerr in nested mode; in mixed mode nerr, apart from the ensure's rerr (a rescue
  // in the ensure's body must not leave its error for the ensure clause, nor one in the clause clear the pending error). With
  // a rescue inside the ensure it is rsave, which holds the body's error only until the rescue clause's class tests are done
  // (a bare raise in that clause, which reads it later, is refused when an extra rescue is in the clause). The frame roots
  // rerr and this record (mrbbc_error_roots).
  const std::string ntok = mixed ? (two ? "$\"rsave\"" : "$\"nerr\"") : "$\"rerr\"";
  // the pops of an edge from pc to `to` (SIZE_MAX: a leave of the function): one for each clause the edge leaves
  auto pops = [&](std::size_t from, std::size_t to) {
    int n = 0;
    for (const Clause &k : clauses) {
      const bool in_from = from >= k.rt && from < k.end;
      const bool in_to = to != SIZE_MAX && to >= k.rt && to < k.end;
      if (in_from && !in_to) ++n;
    }
    return n;
  };
  auto emit_pops = [](Ctx &c, int n) {
    for (int i = 0; i < n; ++i) c.line("(eval (call void &\"mrbbc_errinfo_pop\"))");
  };
  // several_ensures: $! (and a bare raise) in an ensure clause, outside a rescue clause in it, is the pending error, which
  // the clause does not push: refused
  auto ensure_errinfo_unknown = [&](std::size_t pc) {
    for (const auto &e : ensure_clauses) {
      if (pc < e.first || pc >= e.second) continue;
      bool rescued = false;
      for (const Clause &k : clauses) rescued = rescued || (k.rt >= e.first && k.rt <= pc && pc < k.end);
      if (!rescued) return true;
    }
    return false;
  };
  auto clause_starts_at = [&](std::size_t pc) {
    for (const Clause &k : clauses) {
      if (k.rt == pc) return true;
    }
    return false;
  };

  // The protect call of a region (in oc): the data record gets the status (0) and the function's frame, ret, argv, blk, argc
  // and kw, then mrbbc_protect runs the region. A raise goes to r.fail; otherwise dispatch (r.dispatch, after the loop).
  auto emit_protect = [&](const Region &r, Ctx &oc) {
    auto at = [&](std::size_t off) {
      const std::string q = oc.fresh();
      oc.line("(let " + q + " (ptr unsigned_char) (offset $\"rdata\" " + num(off) + "))");
      return q;
    };
    oc.line("(store long " + at(0) + " (const long 0))");
    const std::string fr = oc.fresh();
    oc.line("(let " + fr + " (ptr unsigned_char) (offset $\"frame\" 0))");
    oc.line("(store (ptr unsigned_char) " + at(16) + " " + fr + ")");
    oc.line("(store (ptr (struct \"MV\")) " + at(24) + " %0)");
    // A main program has no argument vector, block, count or keyword flag: the region reads none of them (it has no
    // block, and its arguments are the program's none), so they are the ret slot (a valid pointer) and zeros.
    const bool top = kind == Kind::Main;
    oc.line("(store (ptr (struct \"MV\")) " + at(32) + " " + (top ? std::string("%0") : std::string("%1")) + ")");
    if (kind == Kind::Block) {
      // a block's words: argc (%2), the creator's frame (%3), its home (%4) and disp (%5); then the addresses of the slots a
      // pending return or break is held in (retval, rethome: the region's epilogue writes them, see root_frame)
      oc.line("(store long " + at(40) + " %2)");
      oc.line("(store (ptr (struct \"MV\")) " + at(48) + " %3)");
      oc.line("(store (ptr (struct \"MV\")) " + at(56) + " %4)");
      oc.line("(store (ptr (struct \"MV\")) " + at(64) + " %5)");
      if (block_vis) oc.line("(store (ptr unsigned_char) " + at(120) + " $\"visibility\")");
    } else if (kind == Kind::Class) {
      // a class body's words: blk (%2), and the address of its visibility slot, which the region's defs read ($"visibility"
      // in a region function is word 48, see the region functions)
      oc.line("(store (ptr (struct \"MV\")) " + at(40) + " %2)");
      oc.line("(store (ptr unsigned_char) " + at(48) + " $\"visibility\")");
      oc.line("(store long " + at(56) + " (const long 0))");
    } else {
      oc.line("(store (ptr (struct \"MV\")) " + at(40) + " " + (top ? std::string("%0") : std::string("%2")) + ")");
      if (top) {
        // the main program's word 48 is the address of its visibility slot, which the region's defs read (as a class body's)
        oc.line("(store (ptr unsigned_char) " + at(48) + " $\"visibility\")");
      } else {
        oc.line("(store long " + at(48) + " %3)");
      }
      oc.line("(store long " + at(56) + " " + (top ? std::string("(const long 0)") : std::string("%4")) + ")");
    }
    {
      const std::string rv = oc.fresh(), rh = oc.fresh();
      oc.line("(let " + rv + " (ptr unsigned_char) (offset $\"retval\" 0))");
      oc.line("(store (ptr unsigned_char) " + at(72) + " " + rv + ")");
      oc.line("(let " + rh + " (ptr unsigned_char) (offset $\"rethome\" 0))");
      oc.line("(store (ptr unsigned_char) " + at(80) + " " + rh + ")");
    }
    if (ensure) {
      // no return out of the body is pending yet (the handler's trailing RETURN checks it)
      const std::string rp = oc.fresh();
      oc.line("(let " + rp + " (ptr unsigned_char) (offset $\"retpend\" 0))");
      oc.line("(store long " + rp + " (const long 0))");
    }
    if (two && &r == &reg2) {
      // the rescue clause's region: the address of rsave (the rescued error, word 8), which a bare raise in it re-raises
      oc.line("(store (ptr unsigned_char) " + at(8) + " $\"rsave\")");
    }
    // mixed mode: the error record of the extra regions inside this one
    if (mixed) oc.line("(store (ptr unsigned_char) " + at(errw) + " " + ntok + ")");
    const std::string pd = oc.fresh(), pe = oc.fresh(), ps = oc.fresh(), okf = oc.fresh();
    oc.line("(let " + pd + " (ptr unsigned_char) (offset $\"rdata\" 0))");
    oc.line("(let " + pe + " (ptr unsigned_char) (offset $\"rerr\" 0))");
    oc.line("(let " + ps + " int (call int &\"mrbbc_protect\" &\"" + r.fn + "\" " + pd + " " + pe + "))");
    pblk_region_drop(oc);  // (a record of the region's function is gone)
    // mrbbc_protect returns 1 when the region completed and 0 when it raised (its error is in rerr)
    oc.line("(let " + okf + " bool (eq int " + ps + " (const int 1)))");
    oc.line("(if " + okf + " (then (goto " + r.dispatch + ")))");
    oc.line("(goto " + lbl(r.fail) + ")");
  };

  // nested mode: the protect call of region r is in its parent's function (the outer function, or the parent region's own
  // function, whose record r's words are copied into the parent's %0..%4 by emit_protect). The error record is the outer
  // function's rerr, handed down as word 64 of each record, so a region's handler reads the same record (errp).
  auto emit_protect_nested = [&](const Region &r) {
    Ctx &pc = r.parent != nullptr ? *r.parent->ctx : oc;
    const bool in_fn = r.parent == nullptr;
    if (region_at(r.fail) != r.parent) {
      throw Refused("refused: a handler outside its protected region's parent (pc " + std::to_string(r.fail) + ")");
    }
    auto at = [&](std::size_t off) {
      const std::string q = pc.fresh();
      pc.line("(let " + q + " (ptr unsigned_char) (offset $\"" + r.rec + "\" " + num(off) + "))");
      return q;
    };
    pc.line("(store long " + at(0) + " (const long 0))");
    const std::string fr = pc.fresh();
    pc.line("(let " + fr + " (ptr unsigned_char) (offset $\"frame\" 0))");
    pc.line("(store (ptr unsigned_char) " + at(16) + " " + fr + ")");
    pc.line("(store (ptr (struct \"MV\")) " + at(24) + " %0)");
    const bool top = kind == Kind::Main;
    pc.line("(store (ptr (struct \"MV\")) " + at(32) + " " + (top ? std::string("%0") : std::string("%1")) + ")");
    if (kind == Kind::Block) {
      // a block's words (emit_protect): argc (%2), the creator's frame (%3), home (%4), disp (%5), then the addresses of retval
      // and rethome: the block function's slots, or the parent region's own words 72 and 80 (its data record, kData)
      pc.line("(store long " + at(40) + " %2)");
      pc.line("(store (ptr (struct \"MV\")) " + at(48) + " %3)");
      pc.line("(store (ptr (struct \"MV\")) " + at(56) + " %4)");
      pc.line("(store (ptr (struct \"MV\")) " + at(64) + " %5)");
      if (block_vis) pc.line("(store (ptr unsigned_char) " + at(120) + " $\"visibility\")");
    } else if (kind == Kind::Class) {
      pc.line("(store (ptr (struct \"MV\")) " + at(40) + " %2)");
      pc.line("(store (ptr unsigned_char) " + at(48) + " $\"visibility\")");
      pc.line("(store long " + at(56) + " (const long 0))");
    } else {
      pc.line("(store (ptr (struct \"MV\")) " + at(40) + " " + (top ? std::string("%0") : std::string("%2")) + ")");
      if (top) {
        // the main program's word 48 is the address of its visibility slot, which the region's defs read (as a class body's)
        pc.line("(store (ptr unsigned_char) " + at(48) + " $\"visibility\")");
      } else {
        pc.line("(store long " + at(48) + " %3)");
      }
      pc.line("(store long " + at(56) + " " + (top ? std::string("(const long 0)") : std::string("%4")) + ")");
    }
    {
      const std::string rv = pc.fresh(), rh = pc.fresh();
      if (in_fn) {
        pc.line("(let " + rv + " (ptr unsigned_char) (offset $\"retval\" 0))");
        pc.line("(let " + rh + " (ptr unsigned_char) (offset $\"rethome\" 0))");
      } else {
        const std::string qv = pc.fresh(), qh = pc.fresh();
        pc.line("(let " + qv + " (ptr (ptr unsigned_char)) (offset " + kData + " 72))");
        pc.line("(let " + rv + " (ptr unsigned_char) (load (ptr unsigned_char) " + qv + "))");
        pc.line("(let " + qh + " (ptr (ptr unsigned_char)) (offset " + kData + " 80))");
        pc.line("(let " + rh + " (ptr unsigned_char) (load (ptr unsigned_char) " + qh + "))");
      }
      pc.line("(store (ptr unsigned_char) " + at(72) + " " + rv + ")");
      pc.line("(store (ptr unsigned_char) " + at(80) + " " + rh + ")");
    }
    if (carriers.count(&r) != 0) {
      // the ensure's host or a region around it: the addresses of the function's retpend, rdata and rerr (in a carrier's
      // parent that is a carrier itself, the tokens are its own words, see the region functions)
      for (const auto &[tok, off] : std::vector<std::pair<std::string, std::size_t>>{{"retpend", 96}, {"rdata", 104}, {"rerr", 112}}) {
        const std::string v = pc.fresh();
        pc.line("(let " + v + " (ptr unsigned_char) (offset $\"" + tok + "\" 0))");
        pc.line("(store (ptr unsigned_char) " + at(off) + " " + v + ")");
      }
    }
    const std::string errsrc = in_fn ? ntok : r.parent->errp;
    const std::string pd = pc.fresh(), pe = pc.fresh(), ps = pc.fresh(), okf = pc.fresh(), eword = pc.fresh();
    pc.line("(let " + pd + " (ptr unsigned_char) (offset $\"" + r.rec + "\" 0))");
    pc.line("(let " + pe + " (ptr unsigned_char) (offset " + errsrc + " 0))");
    pc.line("(let " + eword + " (ptr unsigned_char) (offset $\"" + r.rec + "\" " + std::to_string(errw) + "))");
    pc.line("(store (ptr unsigned_char) " + eword + " " + pe + ")");
    pc.line("(let " + ps + " int (call int &\"mrbbc_protect\" &\"" + r.fn + "\" " + pd + " " + pe + "))");
    pblk_region_drop(pc);
    pc.line("(let " + okf + " bool (eq int " + ps + " (const int 1)))");
    pc.line("(if " + okf + " (then (goto " + r.dispatch + ")))");
    if (r.ens) {
      // an ensure's body raised: its error is kept in esave (its exception rooted by eexc) while the clause runs, which is
      // entered past its EXCEPT with R(a) true; no exit is pending (status 0), and the RAISEIF re-raises it
      const std::string sp = pc.fresh();
      pc.line("(let " + sp + " (ptr unsigned_char) (offset $\"" + r.rec + "\" 0))");
      pc.line("(store long " + sp + " (const long 0))");
      pc.line("(eval (call void &\"mrbbc_ensure_save\" " + pc.reg(r.ereg) + " $\"eexc_" + r.tag + "\" $\"esave_" + r.tag +
              "\" " + pe + "))");
      // (the clause's code may start with a region of its own: its protect call, before which "p<pc>" is)
      std::string into = lbl(r.fail + r.elen);
      for (const Region *x : regions) {
        if (x->begin == r.fail + r.elen && x->parent == r.parent) into = "\"p" + std::to_string(x->begin) + "\"";
      }
      pc.line("(goto " + into + ")");
      return;
    }
    pc.line("(goto " + lbl(r.fail) + ")");
  };

  // A RETURN (or RETURN_BLK in a method). In a region it leaves the region's function with its status set (the dispatch
  // takes it). In the ensure clause it is the clause's own return, which clears retpend, unless it is the trailing RETURN,
  // which keeps the value already in ret when a return out of the body is pending. Elsewhere it is the copy.
  auto emit_return = [&](Ctx &c, std::size_t pc, const std::string &val) {
    if (!ensure || &c != &hc) {
      emit_pops(c, pops(pc, SIZE_MAX));
      c.line("(copy " + vsize() + " %0 " + val + ")");
      c.line("(return)");
      return;
    }
    if (pc >= rt && pc < ens) {
      throw Refused("refused: a return in a rescue clause outside its body is not lowered yet (pc " + std::to_string(pc) + ")");
    }
    const std::string rp = c.fresh();
    c.line("(let " + rp + " (ptr unsigned_char) (offset $\"retpend\" 0))");
    if (kind == Kind::Block) {
      // a return in a block's ensure clause overrides the pending exit, which is not held any more
      c.line("(store long " + rp + " (const long 0))");
    } else if (ensure_end != 0 && pc == ensure_end) {
      const std::string v = c.fresh(), pend = c.fresh();
      c.line("(let " + v + " long (load long " + rp + "))");
      c.line("(let " + pend + " bool (eq long " + v + " (const long 1)))");
      c.line("(if " + pend + " (then (return)))");
    } else {
      c.line("(store long " + rp + " (const long 0))");
    }
    emit_pops(c, pops(pc, SIZE_MAX));
    c.line("(copy " + vsize() + " %0 " + val + ")");
    c.line("(return)");
  };
  // After an ensure's RAISEIF, a pending return (1) leaves with the
  // value already in ret; a held return or break (2, 3) is put back (mrbbc_unwind_release) and leaves.
  auto emit_pending_exit = [&](Ctx &c) {
    const std::string rp = c.fresh(), v = c.fresh(), p1 = c.fresh();
    c.line("(let " + rp + " (ptr unsigned_char) (offset $\"retpend\" 0))");
    c.line("(let " + v + " long (load long " + rp + "))");
    c.line("(let " + p1 + " bool (eq long " + v + " (const long 1)))");
    c.line("(if " + p1 + " (then");
    if (ensure_pops) emit_pops(c, 1);
    c.line("  (return)))");
    for (long k : {2L, 3L}) {
      const std::string hit = c.fresh();
      c.line("(let " + hit + " bool (eq long " + v + " (const long " + std::to_string(k) + ")))");
      c.line("(if " + hit + " (then");
      if (ensure_pops) emit_pops(c, 1);
      c.line("  (eval (call void &\"mrbbc_unwind_release\" (const long " + std::to_string(k) + ") $\"retval\" $\"rethome\"))");
      c.line("  (return)))");
    }
  };
  // the held jumps of pend_targets, taken at the ensure clause's exit (pend_leave): a jump whose retpend is target + 2 goes there
  // The label of pc in the host's function: its own code, the entry of a region it holds, or an exit through its trampolines
  // (finish_region; the host's dispatch in its parent takes it).
  auto host_go = [&](std::size_t pc) -> std::string {
    const Region *t = region_at(pc);
    if (t == host) return lbl(pc);
    for (const Region *x : regions) {
      if (x->begin == pc && x->parent == host) return "\"p" + std::to_string(pc) + "\"";
    }
    if (t != nullptr && region_inside(t, host)) {
      throw Refused("refused: a jump held by an ensure into a protected region (to pc " + std::to_string(pc) + ")");
    }
    host->exits.insert(pc);
    return "\"x" + std::to_string(pc) + "\"";
  };
  auto pend_leave_check = [&](Ctx &c) {
    const std::string rp = c.fresh(), v = c.fresh();
    c.line("(let " + rp + " (ptr unsigned_char) (offset $\"retpend\" 0))");
    c.line("(let " + v + " long (load long " + rp + "))");
    // A body that returned (retpend 1) leaves through the trailing RETURN, not the code after the clause: a loop's back edge
    // there would drop the return. When the clause's exit is that RETURN itself (no code between), it checks retpend already.
    if (ensure_end != 0 && pend_leave != ensure_end) {
      const std::string ret = c.fresh();
      c.line("(let " + ret + " bool (eq long " + v + " (const long 1)))");
      // (a RETURN in a region, mixed mode, is the region's: the value is in ret already, and the function returns)
      c.line("(if " + ret + " (then " + (region_at(ensure_end) == host ? "(goto " + lbl(ensure_end) + ")" : std::string("(return)")) + "))");
    }
    for (std::size_t t : pend_targets) {
      const std::string hit = c.fresh();
      c.line("(let " + hit + " bool (eq long " + v + " (const long " + std::to_string(t + 2) + ")))");
      if (host != nullptr) {
        c.line("(if " + hit + " (then (goto " + host_go(t) + ")))");
        continue;
      }
      // a target in the function's code, or the first pc of a region there (mixed mode: before its protect call)
      std::string to = lbl(t);
      if (const Region *tr = region_at(t); tr != nullptr) {
        bool entry = false;
        for (const Region *x : regions) entry = entry || (x->begin == t && x->parent == nullptr);
        if (!entry) throw Refused("refused: a jump held by an ensure into a protected region (to pc " + std::to_string(t) + ")");
        to = "\"p" + std::to_string(t) + "\"";
      }
      c.line("(if " + hit + " (then (goto " + to + ")))");
    }
  };
  // Whether a region of the ensure (or the single rescue) may leave to target: an ensure alone leaves its body only at its end
  // (the normal exit, the fall-out of the clause). The body of a rescue inside an ensure leaves it at its end; the rescue clause
  // leaves it to the ensure clause, to its unmatched RAISEIF, or at its end; the else clause at its end, the ensure clause. A
  // held jump (pend_targets) is an exit too: the dispatch runs the ensure clause first.
  auto base_exit_ok = [&](const Region *b, std::size_t target) {
    bool exit_ok = !ensure || target == re;
    if (two) {
      exit_ok = b == &reg1   ? target == re
                : b == &reg3 ? target == ens
                             : (target == two_pcs.nomatch || target == ens || target == reg2.end ||
                                // a `retry` in the rescue clause: the JMPUW back to the start of the body, where the body's region
                                // is entered again (the ensure clause does not run)
                                target == two_pcs.rb);
    }
    return exit_ok || pend_targets.count(target) != 0;
  };
  // the registers that hold a method's block parameter (b.call on them is a yield, see the SEND case)
  const BlockFlow blk_flow = kind == Kind::Method ? block_flow(irep, pr) : BlockFlow{};
  // def_run: the TDEFs after insns[idx] that one table call defines with it (rows has its row): the same a, no jump target,
  // handler boundary, region change or ensure exit at them, and a row each that the per-def path would lower as plainly
  // (no refusal, def_row_fits). Returns the index past the run; def_run_end is the end of the run being skipped.
  std::size_t def_run_end = 0;
  // Whether insns[k], which runs right after a def, sets R[a] without reading it or raising: the def's symbol in R[a] is
  // not read then, and is not stored.
  auto reg_overwritten = [&](std::size_t k, std::uint32_t a) {
    if (k >= insns.size() || insns[k].args.empty() || insns[k].args[0] != a) return false;
    switch (insns[k].op) {
      case mrb::OP_MOVE: return insns[k].args[1] != a;
      case mrb::OP_LOADI8: case mrb::OP_LOADINEG: case mrb::OP_LOADI__1: case mrb::OP_LOADI_0: case mrb::OP_LOADI_1:
      case mrb::OP_LOADI_2: case mrb::OP_LOADI_3: case mrb::OP_LOADI_4: case mrb::OP_LOADI_5: case mrb::OP_LOADI_6:
      case mrb::OP_LOADI_7: case mrb::OP_LOADI16: case mrb::OP_LOADI32: case mrb::OP_LOADSYM: case mrb::OP_LOADNIL:
      case mrb::OP_LOADSELF: case mrb::OP_LOADTRUE: case mrb::OP_LOADFALSE: case mrb::OP_TDEF:
        return true;
      default:
        return false;
    }
  };
  // R[a] = self (the MOVE or LOADSELF before each SDEF of `def self.name` in a run)
  auto self_copy = [&](const mrb::Insn &m, std::uint32_t a) {
    if (sh.sclass_bodies.count(&irep) != 0) return false;
    return (m.op == mrb::OP_MOVE && m.args[0] == a && m.args[1] == 0) || (m.op == mrb::OP_LOADSELF && m.args[0] == a);
  };
  std::set<std::size_t> run_stops;
  bool run_stops_made = false;
  auto make_run_stops = [&]() {
    if (!run_stops_made) {
      run_stops_made = true;
      for (const mrb::Insn &j : insns) {
        if (j.op == mrb::OP_JMP || j.op == mrb::OP_JMPUW) run_stops.insert(jump_target(j, s16(j.args[0])));
        else if (is_jump_op(j.op)) run_stops.insert(jump_target(j, s16(j.args[1])));
      }
      for (const mrb::Catch &h : irep.catches) {
        run_stops.insert(h.begin);
        run_stops.insert(h.end);
        run_stops.insert(h.target);
      }
      if (pend_leave != 0) run_stops.insert(pend_leave);
    }
  };
  // A singleton definition on self wins lookup until another instruction can change it.
  auto direct_self_def = [&](std::size_t at, const std::string &name, unsigned argc, unsigned recv) -> int {
    if (sh.sclass_bodies.count(&irep) != 0) return -1;
    make_run_stops();
    const auto *region = region_at(insns[at].pc);
    while (at != 0 && run_stops.count(insns[at].pc) == 0) {
      const auto &prev = insns[--at];
      if (region_at(prev.pc) != region || prev.args.empty() || prev.args.front() == 0) break;
      if (prev.op == mrb::OP_SDEF) {
        if (prev.args[0] == recv || at == 0 || run_stops.count(prev.pc) != 0 ||
            !self_copy(insns[at - 1], prev.args[0])) break;
        if (sym_at(irep, prev.args[1], prev.pc) != name) continue;
        if (recv != 0) break;
        const auto &target = child_at(irep, prev.args[2], prev.pc);
        const auto params = params_of(target);
        return fast_params(params) && params.req == static_cast<long>(argc) && sh.pruned.count(&target) == 0
                   ? sh.method_ids.at(&target)
                   : -1;
      }
      if (!reg_overwritten(at, prev.args[0]) || prev.op == mrb::OP_TDEF) break;
      if (prev.args[0] == recv) {
        if (prev.op == mrb::OP_MOVE) recv = prev.args[1];
        else if (prev.op == mrb::OP_LOADSELF) recv = 0;
        else break;
      }
    }
    return -1;
  };
  auto emit_direct_self_def = [&](std::size_t idx, const std::string &name, unsigned reg, unsigned n, unsigned recv) {
    if (!c.spec_fargs.empty()) return false;
    const int id = direct_self_def(idx, name, n, recv);
    if (id >= 0) {
      const auto ca = emit_call_args(c, "argv" + std::to_string(insns[idx].pc), c.reg(0), reg, n, 0, true);
      const auto blk = nil_block(c, "nil" + std::to_string(insns[idx].pc));
      c.line(alias_owner_clear_ir());
      const std::string target = "(const int " + num(id) + ")";
      esc_send_hook(c, target, name, reg, n);
      stk_send_hook(c, target, name, reg, n, ca.argv);
      c.line(method_call(sh, id, ca.argv, c.reg(reg) + " " + ca.argv + " " + blk + " " + ca.argc + " " + ca.kw));
      emit_unwind_check(c);
      return true;
    }
    return false;
  };
  auto def_run = [&](std::size_t idx, std::vector<DefRow> &rows) {
    if (!def_row_fits(rows[0])) return idx + 1;
    make_run_stops();
    const std::uint32_t a = insns[idx].args[0];
    const Region *first = region_at(insns[idx].pc);
    const bool sdef = insns[idx].op == mrb::OP_SDEF;
    std::size_t j = idx + 1;
    for (; j < insns.size(); j += sdef ? 2 : 1) {
      std::size_t at = j;
      if (sdef) {
        if (j + 1 >= insns.size() || !self_copy(insns[j], a) || run_stops.count(insns[j].pc) != 0 || region_at(insns[j].pc) != first) break;
        at = j + 1;
      }
      const mrb::Insn &d = insns[at];
      if (d.op != insns[idx].op || d.args[0] != a || run_stops.count(d.pc) != 0 || region_at(d.pc) != first) break;
      const std::string name = sym_at(irep, d.args[1], d.pc);
      if (!plain_symbol(name) && !operator_symbol(name)) break;
      const mrb::Irep &body = child_at(irep, d.args[2], d.pc);
      Params bp;
      if (!body_params(body, bp) || !block_param_unread(body, bp, true)) break;
      const DefRow r{name, number_of(sh.method_ids, body, "method"), bp.req + bp.post, bp.rest != 0 ? -1L : bp.len(),
                     static_cast<int>(bp.kd) | (fast_params(bp) ? 2 : 0)};
      if (!def_row_fits(r)) break;
      rows.push_back(r);
    }
    return j;
  };
  // lit_run: a straight run of literal loads at insns[idx] in a class body or the main program (code run once) as one
  // mrbbc_lit_run call over a byte code of them (lit_code), when it has 4 or more; the same stops as def_run. Returns the
  // index past the run (idx when there is none); lit_run_end is the end of the run being skipped.
  std::size_t lit_run_end = 0;
  // the LOADSYMs of an attr_* call whose accessors are the class body's rows and whose value nothing reads
  // (attr_value_dead): no code reads the symbols, a call's arguments being temporaries
  std::set<std::size_t> dead_syms;
  for (std::size_t i = 0; kind == Kind::Class && i < insns.size(); ++i) {
    const mrb::Insn &call = insns[i];
    if (call.op != mrb::OP_SSEND || sh.attr_sites.count({&irep, call.pc}) == 0) continue;
    const std::string called = sym_at(irep, call.args.at(1), call.pc);
    // (a method of the program's own by that name reads them)
    if (called.compare(0, 5, "attr_") != 0) continue;
    if (sh.own_attr < 0) sh.own_attr = own_attr_call(sh) ? 1 : 0;
    if (sh.own_attr != 0 || !attr_value_dead(sh.root, irep, insns, i)) continue;
    std::vector<std::size_t> pcs;
    std::size_t k = i;
    for (std::uint32_t arg = call.args.at(2) & 0xff; arg > 0; --arg) {
      while (k > 0 && ext_prefix(insns[k - 1])) --k;
      if (k == 0 || insns[k - 1].op != mrb::OP_LOADSYM || insns[k - 1].args.at(0) != call.args.at(0) + arg) break;
      pcs.push_back(insns[--k].pc);
    }
    if (pcs.size() == (call.args.at(2) & 0xff)) dead_syms.insert(pcs.begin(), pcs.end());
  }
  // the immediates the run's ops put in registers so far (CONST_ROM: a SETCONST of one of them takes a static node)
  std::map<std::uint32_t, std::uint64_t> lit_words;
  const bool const_rom = const_rom_body(sh, irep, kind);
  const std::set<std::size_t> rom_landing = const_rom ? landing_pcs(irep, insns) : std::set<std::size_t>();
  // STATIC_CONST: the SETCONST d just coded also sets its constant's slot (mrbbc_getconst_ds)
  auto lit_cslot = [&](std::string &code, const mrb::Insn &d) {
    const auto site = sh.def_site.find({&irep, d.pc});
    const auto slot = site == sh.def_site.end() ? sh.cslot_id.end() : sh.cslot_id.find(site->second);
    if (slot == sh.cslot_id.end()) return;
    g_const_census.slots_set.insert(slot->second);
    code += static_cast<char>(MRBBC_LIT_CSLOT_);
    code += static_cast<char>(d.args[0]);
    code += static_cast<char>(slot->second & 0xff);
    code += static_cast<char>(slot->second >> 8);
  };
  auto lit_code = [&](const mrb::Insn &d, std::string &code) {
    if (d.ext != 0) return false;
    const auto &y = d.args;
    if (!y.empty() && d.op != mrb::OP_SETCONST && d.op != mrb::OP_ARYPUSH && d.op != mrb::OP_HASHADD) {
      // what the op leaves in its register: an immediate's word, or no word the run knows
      std::uint64_t w = 0;
      long long v = 0;
      const bool known_word = (loadi_value(d, v) && const_rom_word(v, true, w)) ||
                              (d.op == mrb::OP_LOADNIL && const_rom_word(4, false, w)) ||
                              (d.op == mrb::OP_LOADTRUE && const_rom_word(20, false, w)) ||
                              (d.op == mrb::OP_LOADFALSE && const_rom_word(0, false, w));
      const auto from = d.op == mrb::OP_MOVE ? lit_words.find(y[1]) : lit_words.end();
      if (known_word) lit_words[y[0]] = w;
      else if (from != lit_words.end()) lit_words[y[0]] = from->second;
      else lit_words.erase(y[0]);
    }
    auto regs_ok = [&](std::uint32_t lo, std::uint32_t n) { return lo < 256 && lo + n <= frame_regs && lo + n <= 256; };
    auto u16 = [&](unsigned v) { code += static_cast<char>(v & 0xff); code += static_cast<char>(v >> 8); };
    auto int_op = [&](long long v) {
      if (v >= -128 && v <= 127) {
        code += static_cast<char>(MRBBC_LIT_I8_);
        code += static_cast<char>(y[0]);
        code += static_cast<char>(static_cast<signed char>(v));
      } else if (v >= INT32_MIN && v <= INT32_MAX) {
        code += static_cast<char>(MRBBC_LIT_I32_);
        code += static_cast<char>(y[0]);
        const auto u = static_cast<std::uint32_t>(static_cast<std::int32_t>(v));
        for (int k = 0; k < 4; ++k) code += static_cast<char>((u >> (8 * k)) & 0xff);
      } else {
        return false;
      }
      return true;
    };
    if (y.empty() || !regs_ok(y[0], 1)) return false;
    switch (d.op) {
      case mrb::OP_LOADI8: return int_op(y[1]);
      case mrb::OP_LOADINEG: return int_op(-static_cast<long long>(y[1]));
      case mrb::OP_LOADI__1: case mrb::OP_LOADI_0: case mrb::OP_LOADI_1: case mrb::OP_LOADI_2: case mrb::OP_LOADI_3:
      case mrb::OP_LOADI_4: case mrb::OP_LOADI_5: case mrb::OP_LOADI_6: case mrb::OP_LOADI_7:
        return int_op(static_cast<long long>(d.op) - mrb::OP_LOADI_0);
      case mrb::OP_LOADI16: return int_op(s16(y[1]));
      case mrb::OP_LOADI32: return int_op(static_cast<std::int32_t>((y[1] << 16) + y[2]));
      case mrb::OP_LOADL:
        if (y[1] >= irep.pool.size() || irep.pool[y[1]].kind != mrb::Pool::Kind::Int) return false;
        return int_op(irep.pool[y[1]].i);
      case mrb::OP_LOADSYM: {
        const std::string &name = sym_at(irep, y[1], d.pc);
        if (name.find('\0') != std::string::npos) return false;
        // (the run makes the Symbol from its string, so the name keeps it: a method of that name has the same Symbol)
        if (g_no_sym_names) sh.str_sym_names.insert(name);
        const int k = lit_name(sh, symbol_data(sh, name));
        if (k > 0xffff) return false;
        code += static_cast<char>(MRBBC_LIT_SYM_);
        code += static_cast<char>(y[0]);
        u16(static_cast<unsigned>(k));
        return true;
      }
      case mrb::OP_LOADNIL: case mrb::OP_LOADTRUE: case mrb::OP_LOADFALSE:
        code += static_cast<char>(d.op == mrb::OP_LOADNIL ? MRBBC_LIT_NIL_ : d.op == mrb::OP_LOADTRUE ? MRBBC_LIT_TRUE_ : MRBBC_LIT_FALSE_);
        code += static_cast<char>(y[0]);
        return true;
      case mrb::OP_STRING: case mrb::OP_FSTRING: {
        if (y[1] >= irep.pool.size() || irep.pool[y[1]].kind != mrb::Pool::Kind::Str || irep.pool[y[1]].s.size() > 0xffff) return false;
        const int k = lit_name(sh, string_data(sh, irep.pool[y[1]].s));
        if (k > 0xffff) return false;
        code += static_cast<char>(d.op == mrb::OP_STRING ? MRBBC_LIT_STR_ : MRBBC_LIT_FSTR_);
        code += static_cast<char>(y[0]);
        u16(static_cast<unsigned>(k));
        u16(static_cast<unsigned>(irep.pool[y[1]].s.size()));
        return true;
      }
      case mrb::OP_MOVE:
        if (!regs_ok(y[1], 1)) return false;
        code += static_cast<char>(MRBBC_LIT_MOVE_);
        code += static_cast<char>(y[0]);
        code += static_cast<char>(y[1]);
        return true;
      case mrb::OP_HASH:
        if (!regs_ok(y[0], 2 * y[1] + 1) || y[1] > 255) return false;
        code += static_cast<char>(MRBBC_LIT_HASH_);
        code += static_cast<char>(y[0]);
        code += static_cast<char>(y[1]);
        return true;
      case mrb::OP_ARRAY: case mrb::OP_ARRAY2: {
        const std::uint32_t src = d.op == mrb::OP_ARRAY ? y[0] : y[1], n = d.op == mrb::OP_ARRAY ? y[1] : y[2];
        if (!regs_ok(src, n) || n > 255) return false;
        code += static_cast<char>(MRBBC_LIT_ARRAY_);
        code += static_cast<char>(y[0]);
        code += static_cast<char>(src);
        code += static_cast<char>(n);
        return true;
      }
      case mrb::OP_SETCONST: {
        // as the SETCONST case lowers it in the main program and in a class body (not a `class << self` one)
        const bool main = kind == Kind::Main;
        if (sh.defined.count("const_added") != 0) return false;  // (its hook runs after each one)
        if (!main && (kind != Kind::Class || sh.sclass_self.count(&irep) != 0 || sh.sclass_bodies.count(&irep) != 0)) return false;
        if (sets_own_array(sh, irep, insns, static_cast<std::size_t>(&d - insns.data()))) return false;
        const std::string cname = sym_at(irep, y[1], d.pc);
        const auto w = const_rom ? lit_words.find(y[0]) : lit_words.end();
        Shared::RomObj obj;
        const bool is_obj = const_rom && w == lit_words.end() &&
                            const_rom_object(sh, irep, insns, rom_landing, static_cast<std::size_t>(&d - insns.data()), obj);
        const bool rom = (w != lit_words.end() || is_obj) && sh.const_rom_sites.size() <= 0xffff;
        // (0xffff: the node says the name, which has no string)
        const int k = rom && !const_names_read(sh) ? 0xffff : lit_name(sh, symbol_data(sh, cname));
        if (k > 0xffff || (k == 0xffff && !(rom && !const_names_read(sh)))) return false;
        if (rom) {
          // the name, then the node's index in mrbbc_crom (const_rom_data)
          code += static_cast<char>(main ? MRBBC_LIT_SETCONST_OBJ_ROM_ : MRBBC_LIT_SETCONST_ROM_);
          code += static_cast<char>(y[0]);
          u16(static_cast<unsigned>(k));
          u16(static_cast<unsigned>(is_obj ? const_rom_obj_site(sh, irep, kind, d.pc, cname, std::move(obj))
                                           : const_rom_site(sh, irep, kind, d.pc, cname, w->second)));
          lit_cslot(code, d);
          return true;
        }
        code += static_cast<char>(main ? MRBBC_LIT_SETCONST_OBJ_ : MRBBC_LIT_SETCONST_);
        code += static_cast<char>(y[0]);
        u16(static_cast<unsigned>(k));
        lit_cslot(code, d);
        return true;
      }
      case mrb::OP_ARYPUSH: case mrb::OP_HASHADD:
        if (!regs_ok(y[0], (d.op == mrb::OP_HASHADD ? 2 : 1) * y[1] + 1) || y[1] > 255) return false;
        code += static_cast<char>(d.op == mrb::OP_ARYPUSH ? MRBBC_LIT_ARYPUSH_ : MRBBC_LIT_HASHADD_);
        code += static_cast<char>(y[0]);
        code += static_cast<char>(y[1]);
        return true;
      default:
        return false;
    }
  };
  // register facts (KnownInts and Fused, above lower_irep)
  const std::set<std::size_t> landing = ver_landing(landing_pcs(irep, insns), ver);
  const KnownInts known = known_ints(insns, landing);
  // type facts (type_facts, above lower_irep); a build without mruby-complex has no Complex value
  bool no_complex = false;
  if (sh.gems != nullptr) {
    for (const std::string &h : sh.gems->hidden_classes()) no_complex = no_complex || h == "Complex";
  }
  TypeFacts tym, tys;
  const TypeFacts tyf = g_report != nullptr
      ? TypeFacts(insns.size())
      : type_facts(irep, insns, no_complex, &ver.facts, sh.spec.seed_irep == &irep ? &sh.spec.seed : nullptr, &tym, &tys);
  if (g_report != nullptr) {
    tym.resize(insns.size());
    tys.resize(insns.size());
  }
  oc.maybe_facts = &tym;
  oc.site_regs = &tys;
  auto ty_of = [&](std::size_t idx, std::uint32_t r) {
    const auto it = tyf[idx].find(r);
    return it == tyf[idx].end() ? static_cast<int>(kTyNone) : it->second;
  };
  // FRAME_DEAD: the frame is a slot of this function that nothing else addresses between two calls (the 8-byte layout)
  const bool own_frame = g_frame_dead && g_value_bytes == 8 && g_pointer_bytes == 8 && !c.heap && !c.frame_in_gcf && irep.catches.empty();
  const LiveClears live_nil = [&] {
    LiveClears lc = g_report != nullptr ? LiveClears{} : live_clears(irep, insns, c.heap || !iter_blocks.empty());
    if (!own_frame) lc.dead.clear();
    return lc;
  }();
  std::size_t fused_pc = SIZE_MAX;  // the JMPIF or JMPNOT that tests fused_var instead of its register
  std::string fused_var;
  const Ctx *fused_ctx = nullptr;
  std::size_t elided_pc = SIZE_MAX;  // a SEND or GETIDX that its ARRAY did already (a literal array that does not escape)
  // a STRING left to the EQ right after it (the comparison of a String with the literal, mrbbc_eq_strlit): the EQ's index
  // and the literal's data item and length
  std::size_t strlit_eq_idx = SIZE_MAX;
  CaseLitSite case_site;  // the `when` of a literal whose === is being lowered (CASE_LIT)
  std::string strlit_item;
  std::size_t strlit_len = 0;
  bool strlit_frozen = false;  // the STRING is a FSTRING (mrbbc_eq_fstrlit)
  // Unboxed Floats: the temporaries whose Float the operator that wrote them left in a double (Unboxed). float_unbox(idx)
  // tells whether the + - * or / at idx may: its register R is a temporary (no block can see it), and the next instruction
  // that reads R is a Float operator (+ - * / < <= > >=) in the same straight-line code, after which R is written before
  // it is read again. In between and after it, until that write, come only loads, MOVEs, those operators and ADDI/SUBI,
  // none of them reading R, with no jump landing there and no protected region starting there. R keeps its old value until
  // then, so the collector sees a valid value in it.
  std::map<unsigned, Unboxed> unboxed;
  std::map<std::string, unsigned> farg_src;  // an unboxed temporary's double -> the local a MOVE copied it from
  auto float_operator = [](int op) {
    return op == mrb::OP_ADD || op == mrb::OP_SUB || op == mrb::OP_MUL || op == mrb::OP_DIV || op == mrb::OP_LT ||
           op == mrb::OP_LE || op == mrb::OP_GT || op == mrb::OP_GE;
  };
  auto loads = [](int op) {
    return op == mrb::OP_LOADL || op == mrb::OP_LOADNIL || op == mrb::OP_LOADTRUE || op == mrb::OP_LOADFALSE ||
           op == mrb::OP_LOADSELF || op == mrb::OP_LOADSYM || op == mrb::OP_LOADI__1 || op == mrb::OP_LOADI8 ||
           op == mrb::OP_LOADINEG || op == mrb::OP_LOADI16 || op == mrb::OP_LOADI32 ||
           (op >= mrb::OP_LOADI_0 && op <= mrb::OP_LOADI_7);
  };
  auto plain_pc = [&](std::size_t from, std::size_t pc) {
    if (landing.count(pc) != 0 || region_at(pc) != region_at(from)) return false;
    for (const Region *r : regions) {
      if (r->begin == pc) return false;
    }
    return true;
  };
  // self calls that pass literal arrays as runs of values (vargs_sites)
  VargsSites vsites = vargs_sites(sh, irep, insns, [&](std::size_t from, std::size_t pc) {
    return plain_pc(from, pc) && pc != pend_leave;
  }, kind == Kind::Method);
  vrest_pass_sites(sh, vrest, irep, insns, vsites);  // and the calls that pass a rest parameter on (vrest_pass_site)
  // Liveness of the temporaries, in a function with no catch table: live[i] are the registers some path from insns[i]
  // reads before it writes them. A load writes its register, MOVE reads one and writes one, the operators read their
  // operands and write R[a], the jumps and the returns read their operand; any other instruction reads every register
  // (and writes none), so the sets are never too small. The edges are the fallthroughs, the jumps and ENTER's entries;
  // without a catch table there is no other. (A local may also be read by a block after the return; dead_from asks only
  // of temporaries, which no block sees.)
  std::vector<std::vector<bool>> live;
  // Float locals of a function with one rescue (flt_catch_mode): the same liveness with each protected pc's edge to its
  // handler, which unbox_local asks of a local at the handler
  const bool flt_catch = flt_catch_mode(irep, kind, rescue && !ensure && !two && !nest && !mixed && host == nullptr &&
                                                       regions.size() == 1 && region_at(rt) == nullptr);
  // (a Float returned from the protected region: the operator at its end, and the region's own request)
  const std::size_t flt_rret = flt_catch && kind == Kind::Method && !oc.fret.empty() ? flt_ret_region(irep, insns) : SIZE_MAX;
  const std::string flt_rfret = flt_rret != SIZE_MAX ? flt_region_take(*regions[0]->ctx) : std::string();
  if ((irep.catches.empty() || flt_catch) && flt_inline()) {
    const std::size_t n = insns.size();
    const std::size_t nr = std::max<std::size_t>(irep.nregs, 1) + kRegSlack;
    std::map<std::size_t, std::size_t> at;
    for (std::size_t i = 0; i < n; ++i) at[insns[i].pc] = i;
    std::vector<std::vector<std::size_t>> succ(n);
    for (std::size_t i = 0; i < n; ++i) {
      const mrb::Insn &in = insns[i];
      auto edge = [&](std::size_t pc) {
        const auto it = at.find(pc);
        if (it != at.end()) succ[i].push_back(it->second);
      };
      if (in.op == mrb::OP_RETURN || in.op == mrb::OP_RETURN_BLK || in.op == mrb::OP_RETSELF || in.op == mrb::OP_RETNIL ||
          in.op == mrb::OP_RETTRUE || in.op == mrb::OP_RETFALSE || in.op == mrb::OP_BREAK || in.op == mrb::OP_STOP)
        continue;
      if (in.op == mrb::OP_JMP || in.op == mrb::OP_JMPUW) {
        edge(jump_target(in, s16(in.args.at(0))));
        continue;
      }
      if (in.op == mrb::OP_JMPIF || in.op == mrb::OP_JMPNOT || in.op == mrb::OP_JMPNIL) {
        edge(jump_target(in, s16(in.args.at(1))));
      }
      if (in.op == mrb::OP_ENTER) {
        for (std::size_t j = i + 1; j < n; ++j) {
          edge(insns[j].pc);
          if (insns[j].op != mrb::OP_JMP) break;
        }
      }
      for (const mrb::Catch &h : flt_catch ? irep.catches : std::vector<mrb::Catch>()) {
        if (in.pc >= h.begin && in.pc < h.end) edge(h.target);  // (a raise goes to the handler)
      }
      if (i + 1 < n) succ[i].push_back(i + 1);
    }
    live.assign(n, std::vector<bool>(nr, false));
    for (bool more = true; more;) {
      more = false;
      for (std::size_t k = n; k-- > 0;) {
        const mrb::Insn &in = insns[k];
        std::vector<bool> l(nr, false);
        for (std::size_t s2 : succ[k]) {
          for (std::size_t r = 0; r < nr; ++r) l[r] = l[r] || live[s2][r];
        }
        const unsigned a = in.args.empty() ? 0 : in.args[0];
        auto def = [&](unsigned r) { if (r < nr) l[r] = false; };
        auto use = [&](unsigned r) { if (r < nr) l[r] = true; };
        if (ext_prefix(in) || in.op == mrb::OP_NOP || in.op == mrb::OP_JMP) {
        } else if (loads(in.op)) {
          def(a);
        } else if (in.op == mrb::OP_MOVE) {
          def(a);
          use(in.args.at(1));
        } else if (float_operator(in.op) || in.op == mrb::OP_EQ) {
          use(a);
          use(a + 1);
        } else if (in.op == mrb::OP_ADDI || in.op == mrb::OP_SUBI || in.op == mrb::OP_ADDILV || in.op == mrb::OP_SUBILV ||
                   in.op == mrb::OP_JMPIF || in.op == mrb::OP_JMPNOT || in.op == mrb::OP_JMPNIL ||
                   in.op == mrb::OP_RETURN || in.op == mrb::OP_RETURN_BLK || in.op == mrb::OP_BREAK) {
          use(a);
        } else if (in.op == mrb::OP_RETSELF || in.op == mrb::OP_RETNIL || in.op == mrb::OP_RETTRUE ||
                   in.op == mrb::OP_RETFALSE || in.op == mrb::OP_STOP) {
        } else if (flt_window_op(in)) {
          const RegUse u = flt_reg_use(in);
          for (unsigned r : u.def) def(r);
          for (unsigned r : u.use) use(r);
        } else if (flt_catch && flt_catch_use(in, def, use)) {
        } else {
          l.assign(nr, true);
        }
        if (l != live[k]) {
          live[k] = std::move(l);
          more = true;
        }
      }
    }
  }
  // R is written before it is read, from the instruction at j on
  auto dead_from = [&](std::size_t from, std::size_t j, unsigned R) {
    if (!live.empty()) return j >= insns.size() || (R < live[j].size() && !live[j][R]);
    for (; j < insns.size(); ++j) {
      const mrb::Insn &in = insns[j];
      if (!plain_pc(from, in.pc) || ext_prefix(in)) return false;
      const unsigned a = in.args.empty() ? 0 : in.args[0];
      if (float_operator(in.op) || in.op == mrb::OP_ADDI || in.op == mrb::OP_SUBI) {
        if (a == R || (float_operator(in.op) && a + 1 == R)) return false;
      } else if (in.op == mrb::OP_MOVE) {
        if (in.args.at(1) == R) return false;
        if (a == R) return true;
      } else if (loads(in.op)) {
        if (a == R) return true;
      } else if (flt_window_op(in)) {
        const RegUse u = flt_reg_use(in);
        if (reg_in(u.use, R)) return false;
        if (reg_in(u.def, R)) return true;
      } else {
        return false;
      }
    }
    return false;
  };
  // Unboxed Float locals (the JIT's unboxed doubles kept across a loop's back edge, MMC's mrb_float2 locals): a local L of
  // a function with no catch table, which no block reads or sets (no GETUPVAR or SETUPVAR of it in a nested irep), may
  // keep its Float in a double dL with a bool fL that says it is there (a function-wide pair, made before the first
  // instruction, so the flag is right on every path whatever the joins). While fL is set, L's slot keeps an older value,
  // which the collector may still see. The pair is set by a MOVE into L of an operator's unboxed result (float_unbox: the
  // MOVE is that result's reader) or of another such local, and copied by a MOVE of L into a temporary whose reader is a
  // Float operator (move_unbox: the temporary is unboxed for it, as an operator's result is). Every other instruction that
  // may read L boxes it into its slot first (materialize): any instruction but the loads, MOVE, NOP, JMP and the Float and
  // integer operators boxes them all, and those box the locals they read. A load or another MOVE into L clears fL.
  const bool local_unbox = g_report == nullptr && flt_inline() && (irep.catches.empty() || flt_catch) && kind != Kind::Class;
  std::set<std::uint32_t> upvar_regs;  // the registers a nested irep reads or sets
  if (local_unbox) {
    std::function<void(const mrb::Irep &)> scan = [&](const mrb::Irep &ir) {
      for (const mrb::Irep &child : ir.reps) {
        if (!g_block_ireps.empty() && g_block_ireps.count(&child) == 0) continue;
        for (const mrb::Insn &in : decode_lowered(child)) {
          if (in.op == mrb::OP_GETUPVAR || in.op == mrb::OP_SETUPVAR) upvar_regs.insert(in.args.at(1));
          if (in.op == mrb::OP_ARGARY)  // (a zsuper reads every parameter)
            for (std::uint32_t r = 1; r < irep.nlocals; ++r) upvar_regs.insert(r);
        }
        scan(child);
      }
    };
    scan(irep);
  }
  // (flt_catch_mode: L is dead where each handler starts)
  auto flt_catch_dead = [&](std::uint32_t L) {
    for (const mrb::Catch &h : irep.catches) {
      for (std::size_t i = 0; i < insns.size(); ++i) {
        if (insns[i].pc == h.target && (live.empty() || L >= live[i].size() || live[i][L])) return false;
      }
    }
    return !live.empty();
  };
  auto unbox_local = [&](std::uint32_t L) {
    return local_unbox && L >= 1 && L < irep.nlocals && upvar_regs.count(L) == 0 && (!flt_catch || flt_catch_dead(L));
  };
  // Floats across calls (docs/notes/mrbbc-pathb.md): a GETIV into a temporary whose reader is a Float operator takes the
  // double of an instance variable that holds one unboxed (emit_getiv's give); a SETIV of an operator's unboxed result keeps
  // the double in the node (mrbbc_setiv_flt); and the new of a class with a simple initializer (esc_new_fast) of
  // arguments some of which an operator left unboxed tries the simple new with those doubles first (fnew_site,
  // emit_fnew_fast), and boxes them for the call's other paths.
  auto fnew_site = [&](std::size_t j) {
    const mrb::Insn &in = insns[j];
    if (in.op != mrb::OP_SEND || !flt_inline() || in.args.at(1) >= irep.syms.size()) return false;
    const unsigned n = in.args.at(2) & 0x0f, k = in.args.at(2) >> 4;
    return n >= 1 && n <= 8 && k == 0 && sym_at(irep, in.args.at(1), in.pc) == "new" && sh.methods_named.count("new") == 0 &&
           sh.defined.count("new") == 0 && sh.struct_sites.count({&irep, in.pc}) == 0 && esc_has_sinit(sh, n) &&
           in.pc != pend_leave;
  };
  // Float items of Arrays (docs/notes/mrbbc-pathb.md): the SETIDX at k may store an operator's unboxed result R[a+2] as an
  // unboxed item (emit_ary_set_flt) when the inline path runs (ary_index_inline, no []= of the program) and neither R[a+2] nor
  // R[a] (where SETIDX leaves its value) is read after it before it is written; fset_move: the MOVE at j copies an operator's
  // result into a temporary T that only such a SETIDX reads next, as `w[j] += x` does, across instructions that neither read
  // nor write T. Only an operator's result: it has no box, so the item's box, made when a read needs a value, is its only
  // one (a local's Float may have one already).
  auto fset_at = [&](std::size_t k) {
    const mrb::Insn &in = insns[k];
    if (in.op != mrb::OP_SETIDX || !flt_inline() || !ary_index_plain(sh, "[]="))
      return false;
    const unsigned a = in.args.at(0);
    return a >= irep.nlocals && dead_from(in.pc, k + 1, a) && dead_from(in.pc, k + 1, a + 2);
  };
  auto fset_move = [&](std::size_t j) {
    const mrb::Insn &mv = insns[j];
    if (mv.op != mrb::OP_MOVE || mv.args.at(0) < irep.nlocals || mv.args.at(0) == mv.args.at(1)) return false;
    const unsigned T = mv.args.at(0);
    for (std::size_t k = j + 1; k < insns.size(); ++k) {
      const mrb::Insn &in = insns[k];
      if (!plain_pc(mv.pc, in.pc) || ext_prefix(in)) return false;
      const unsigned a = in.args.empty() ? 0 : in.args[0];
      if (in.op == mrb::OP_SETIDX && a + 2 == T) return fset_at(k);
      if (in.op == mrb::OP_MOVE) {
        if (a == T || in.args.at(1) == T) return false;
      } else if (loads(in.op)) {
        if (a == T) return false;
      } else if (flt_window_op(in)) {
        const RegUse u = flt_reg_use(in);
        if (reg_in(u.use, T) || reg_in(u.def, T)) return false;
      } else {
        return false;
      }
    }
    return false;
  };
  // The index of the instruction after insns[idx] that reads its register R (the operator's result, or the temporary a MOVE
  // wrote), when that reader may take R unboxed: a Float operator in the same straight-line code, after which R is written
  // before it is read again, or (to_local) a MOVE of R into a local that unbox_local allows, with the same condition after
  // it. SIZE_MAX otherwise.
  // Wider Float returns (flt_ret_wide): a JMP to a RETURN of a temporary, and the fallthrough into such a RETURN that a jump
  // lands on, are the return itself (fret_fold) where an unboxed value reaches them
  const FretFold fret_fold(insns, irep, landing, kind == Kind::Method && !oc.fret.empty());
  // A RETURN of R[r - 1] folded into a jump or a fallthrough (FretFold): given when the value is unboxed there
  auto fret_fold_emit = [&](Ctx &c, unsigned r) {
    if (r == 0 || &c != &oc) return false;
    const auto u = unboxed.find(r - 1);
    if (u == unboxed.end()) return false;
    emit_fret_give(c, oc.fret, c.reg(r - 1), u->second);
    unboxed.erase(u);
    emit_return(c, SIZE_MAX, c.reg(r - 1));
    return true;
  };
  // Float arguments passed unboxed (spec_farg_site): the call at j may pass its argument R as a double
  auto farg_at = [&](std::size_t j, unsigned R) {
    return insns[j].pc != pend_leave && vsites.calls.count(j) == 0 && spec_farg_site(oc, insns[j], tyf[j], R);
  };
  // straight: the instruction at j runs after the one at i in the same straight-line code (no jump lands there, no protected
  // region starts or ends between them, not the ensure clause's exit), and has no ext prefix.
  auto straight = [&](std::size_t i, std::size_t j) {
    return !ext_prefix(insns[j]) && plain_pc(insns[i].pc, insns[j].pc) && insns[j].pc != pend_leave;
  };
  // passes: the instruction m neither reads nor writes R[r], a temporary (which no block sees), so a rule may look past it
  // for R[r]'s reader: a move, a load, arithmetic, or a call or a literal whose registers are all above R[r].
  auto passes = [&](const mrb::Insn &m, unsigned r) {
    if (m.args.empty()) return false;
    const unsigned u = m.args[0];
    switch (m.op) {
      case mrb::OP_MOVE: return u != r && m.args.at(1) != r;
      case mrb::OP_ADDI: case mrb::OP_SUBI: return u != r;
      case mrb::OP_ADD: case mrb::OP_SUB: case mrb::OP_MUL: case mrb::OP_DIV: case mrb::OP_EQ: case mrb::OP_LT: case mrb::OP_LE:
      case mrb::OP_GT: case mrb::OP_GE: return u != r && u + 1 != r;
      case mrb::OP_SEND0: case mrb::OP_SEND: case mrb::OP_SSEND0: case mrb::OP_SSEND: case mrb::OP_GETIDX: case mrb::OP_ARRAY:
        return u > r;
      case mrb::OP_ARRAY2: return u > r && m.args.at(1) > r;
      case mrb::OP_GETIDX0: return u > r && m.args.at(1) != r;
      case mrb::OP_STRING: case mrb::OP_FSTRING: case mrb::OP_STRCAT: case mrb::OP_GETIV: case mrb::OP_GETCONST:
      case mrb::OP_GETUPVAR: case mrb::OP_SENDB: case mrb::OP_SSENDB: case mrb::OP_BLOCK: return u > r;
      default: return loads(m.op) && u != r;
    }
  };
  // core_op: the name of the operator or of the blockless one-argument call at `at`, when its method is the core's for the
  // receivers the runtime answers for (ary_operand_core, a closed-world rule), else empty. != asks == as well.
  auto core_op = [&](std::size_t at) {
    const mrb::Insn &m = insns[at];
    const std::string name = m.op == mrb::OP_EQ ? "==" : m.op == mrb::OP_ADD ? "+" : m.op == mrb::OP_GETIDX ? "[]"
                             : m.op == mrb::OP_SEND && m.args.at(2) == 1 ? sym_at(irep, m.args.at(1), m.pc) : std::string();
    const bool core = !name.empty() && ary_operand_core(sh, name) && (name != "!=" || ary_operand_core(sh, "=="));
    return core ? name : std::string();
  };
  // Where the values of the temporaries go, over jumps too (straight and passes see one run of instructions only)
  RegFlow flow(irep, insns);
  // OWN_SUM: the ADDs whose left operand is a String or an Array that nothing else holds. The STRING of `"(" + x + ")"`, or
  // the ARRAY of `[a] + x + [b]`, makes a new one in a temporary; the sum with a core + (core_op, a closed-world rule) is a
  // new one again, or raises, and so is an interpolation (STRCAT). own_defs are the instructions that leave such a value in
  // a temporary which only the left operands of such ADDs and STRCATs read. An ADD whose left operand always comes from them,
  // on every path that gets there (flow), may append to it in place of making the sum.
  std::set<std::size_t> own_add;
  {
    auto left_of = [&](unsigned r) {
      return [&, r](std::size_t q) {
        const mrb::Insn &m = insns[q];
        return (m.op == mrb::OP_STRCAT && m.args[0] == r) || (m.op == mrb::OP_ADD && m.args[0] == r && core_op(q) == "+");
      };
    };
    std::set<std::size_t> own_defs, sums;  // (sums: the ADDs and STRCATs that read one of them)
    std::vector<std::size_t> rd;
    bool any = false;
    for (std::size_t i = 0; i < insns.size() && !any; ++i) any = insns[i].op == mrb::OP_ADD && core_op(i) == "+";
    auto own_def = [&](std::size_t i) {
      if (!flow.reads(i, insns[i].args.at(0), rd, left_of(insns[i].args.at(0))) || rd.empty()) return false;
      sums.insert(rd.begin(), rd.end());
      return own_defs.insert(i).second;
    };
    for (std::size_t i = 0; any && i < insns.size(); ++i) {
      if (insns[i].op != mrb::OP_STRING && insns[i].op != mrb::OP_ARRAY && insns[i].op != mrb::OP_ARRAY2) continue;
      if (ext_prefix(insns[i]) || insns[i].args.at(0) < irep.nlocals) continue;
      own_def(i);
    }
    // (the sums that were taken so far may be the only thing that a later one waited for)
    std::set<std::size_t> taken;
    for (bool more = any; more;) {
      more = false;
      const std::vector<std::size_t> now(sums.begin(), sums.end());
      for (std::size_t q : now) {
        if (taken.count(q) != 0 || ext_prefix(insns[q]) || insns[q].pc == pend_leave ||
            !flow.only_from(q, insns[q].args[0], own_defs)) continue;
        taken.insert(q);
        if (insns[q].op == mrb::OP_ADD) own_add.insert(q);
        own_def(q);
        more = true;
      }
    }
  }
  // PIECE and JOIN_OWN past a jump: the ADD, STRCAT or << that takes R[b], which the instruction at idx makes, as its right
  // operand when it is not the next instruction of the same straight-line code: `x + (c ? "a" : "b")`, whose first arm jumps
  // to the operator and whose second falls into it, where the first arm lands. Nothing else reads the value, and nothing runs
  // on the way but the jump. SIZE_MAX otherwise. (In a function with no catch table: the way out is a jump.)
  auto far_append = [&](std::size_t idx) -> std::size_t {
    const mrb::Insn &in = insns[idx];
    if (!irep.catches.empty() || !regions.empty() || host != nullptr || pend_leave != 0 || idx + 1 >= insns.size()) return SIZE_MAX;
    const unsigned b = in.args.empty() ? 0 : in.args[0];
    if (b == 0 || b - 1 < irep.nlocals || ext_prefix(in) || ext_prefix(insns[idx + 1])) return SIZE_MAX;
    std::size_t at = idx + 1;
    if (insns[at].op == mrb::OP_JMP) {
      if (landing.count(insns[at].pc) != 0) return SIZE_MAX;
      const std::size_t to = jump_target(insns[at], s16(insns[at].args.at(0)));
      for (++at; at < insns.size() && insns[at].pc != to;) ++at;
    } else if (landing.count(insns[at].pc) == 0) {
      return SIZE_MAX;
    }
    if (at >= insns.size() || ext_prefix(insns[at]) || insns[at].args.empty() || insns[at].args[0] != b - 1) return SIZE_MAX;
    const mrb::Insn &m = insns[at];
    if (m.op != mrb::OP_STRCAT && m.op != mrb::OP_ADD && (m.op != mrb::OP_SEND || m.args.at(2) != 1)) return SIZE_MAX;
    if (vsites.calls.count(at) != 0 || farg_at(at, b)) return SIZE_MAX;
    std::vector<std::size_t> rd;
    return flow.reads(idx, b, rd, [&](std::size_t q) { return q == at; }) && rd.size() == 1 ? at : SIZE_MAX;
  };
  // (an ADD that such a literal may answer: its result is a String)
  std::set<std::size_t> far_adds;
  for (std::size_t i = 0; i < insns.size(); ++i) {
    if (insns[i].op != mrb::OP_STRING && insns[i].op != mrb::OP_FSTRING && insns[i].op != mrb::OP_SEND && insns[i].op != mrb::OP_SEND0) continue;
    if (const std::size_t at = far_append(i); at != SIZE_MAX && insns[at].op == mrb::OP_ADD) far_adds.insert(at);
  }
  // `x + [...]` and `x + "lit"`: an ADD of the literal right before it, and a sum of OWN_SUM. Its result is never a Float, and neither is an x it
  // takes, so neither is kept unboxed for it. (These rules also jump past the ADD, whose code would set the pair.)
  auto ary_rhs = [&](std::size_t j) {
    if (own_add.count(j) != 0 || far_adds.count(j) != 0) return true;
    return j > 0 && insns[j].op == mrb::OP_ADD &&
           (insns[j - 1].op == mrb::OP_ARRAY || insns[j - 1].op == mrb::OP_STRING || insns[j - 1].op == mrb::OP_FSTRING) &&
           insns[j - 1].args.at(0) == insns[j].args.at(0) + 1 && plain_pc(insns[j - 1].pc, insns[j].pc);
  };
  auto unboxed_reader = [&](std::size_t idx, unsigned R, bool to_local, bool ops_only = false) -> std::size_t {
    const mrb::Insn &p = insns[idx];
    if (ary_rhs(idx)) return SIZE_MAX;
    const bool fset_prod = !ops_only && (p.op == mrb::OP_ADD || p.op == mrb::OP_SUB || p.op == mrb::OP_MUL ||
                                         p.op == mrb::OP_DIV);  // (Float items of Arrays: fset_at)
    for (std::size_t j = idx + 1; j < insns.size(); ++j) {
      const mrb::Insn &in = insns[j];
      if (!ops_only && fret_fold.fall(j, oc.esc) == R + 1) return j;  // (flt_ret_wide)
      if (!ops_only && idx == flt_rret && j == idx + 1 && p.args.at(0) == R) return j;  // (flt_ret_region)
      if (!plain_pc(p.pc, in.pc) || ext_prefix(in)) return SIZE_MAX;
      const unsigned a = in.args.empty() ? 0 : in.args[0];
      if (float_operator(in.op)) {
        if (ary_rhs(j) && (a == R || a + 1 == R)) return SIZE_MAX;
        if (a == R) return j;                       // the reader writes R too
        if (a + 1 == R) return dead_from(p.pc, j + 1, R) ? j : SIZE_MAX;
      } else if (in.op == mrb::OP_ADDI || in.op == mrb::OP_SUBI) {
        if (a == R) return SIZE_MAX;
      } else if (in.op == mrb::OP_MOVE) {
        if (to_local && in.args.at(1) == R && a != R && unbox_local(a)) return dead_from(p.pc, j + 1, R) ? j : SIZE_MAX;
        if (fset_prod && in.args.at(1) == R && fset_move(j)) return dead_from(p.pc, j + 1, R) ? j : SIZE_MAX;
        if (a == R || in.args.at(1) == R) return SIZE_MAX;
      } else if (loads(in.op)) {
        if (a == R) return SIZE_MAX;
      } else if (in.op == mrb::OP_SETIV && a == R && !g_no_ic && !ops_only) {
        return dead_from(p.pc, j + 1, R) ? j : SIZE_MAX;  // (Floats across calls)
      } else if (fset_prod && in.op == mrb::OP_SETIDX && a + 2 == R && fset_at(j)) {
        return j;  // (Float items of Arrays)
      } else if (!ops_only && a == R && in.pc != pend_leave && fconv_code(sh, irep, in) >= 0) {
        return j;  // (FLT_CONV: the send writes R too)
      } else if (!ops_only && a == R && in.pc != pend_leave && fround_kind(sh, irep, in) != 0) {
        return j;  // (FLT_ROUND: the send writes R too)
      } else if (!ops_only && fnew_site(j) && R > a && R <= a + (in.args.at(2) & 0x0f)) {
        return dead_from(p.pc, j + 1, R) ? j : SIZE_MAX;
      } else if (!ops_only && in.op == mrb::OP_SETUPVAR && a == R && kind == Kind::Block &&
                 !pvf_frame(sh, irep, in).empty()) {  // (Float upvars: pvf_set)
        const bool ret = j + 1 < insns.size() && insns[j + 1].op == mrb::OP_RETURN && insns[j + 1].args.at(0) == R &&
                         plain_pc(p.pc, insns[j + 1].pc);
        return ret || dead_from(p.pc, j + 1, R) ? j : SIZE_MAX;
      } else if (!ops_only && farg_at(j, R)) {
        return dead_from(p.pc, j + 1, R) ? j : SIZE_MAX;  // (Float arguments passed unboxed)
      } else if (flt_window_op(in)) {
        const RegUse u = flt_reg_use(in);
        if (reg_in(u.use, R) || reg_in(u.def, R)) return SIZE_MAX;
      } else if (in.op == mrb::OP_RETURN && !oc.fret.empty() && a == R && !ops_only && region_at(in.pc) == nullptr) {
        return j;  // a method that gives its Float unboxed when asked (flt_ret)
      } else if (!ops_only && fret_fold.jump(j, oc.esc) == R + 1) {
        return j;  // (flt_ret_wide)
      } else {
        return SIZE_MAX;
      }
    }
    return SIZE_MAX;
  };
  auto float_unbox = [&](std::size_t idx) {
    const unsigned R = insns[idx].args.at(0);
    if (!flt_inline() || R < irep.nlocals) return false;
    return unboxed_reader(idx, R, true) != SIZE_MAX;
  };
  // Floats returned unboxed (flt_ret): a call without a block of a name some body of which may give its Float unboxed,
  // whose value (a temporary) a Float operator reads as an operator's result would be read (float_unbox)
  // (kFretMeth: a body of the name may give its Float, which any of these readers takes; kFretAcc: an attr_reader of the name
  // gives the double of an instance variable, only to a Float operator, so that the variable's own box, made when another
  // read needs a value, is the only box of that Float, as mruby's Floats are the same object when they are equal)
    auto fret_site = [&](std::size_t idx) -> int {
    const mrb::Insn &in = insns[idx];
    if (in.op != mrb::OP_SEND && in.op != mrb::OP_SSEND && in.op != mrb::OP_SEND0 && in.op != mrb::OP_SSEND0) return 0;
    if (!flt_inline() || in.args.at(0) < irep.nlocals || in.args.at(1) >= irep.syms.size()) return 0;
    const auto named = sh.methods_named.find(sym_at(irep, in.args.at(1), in.pc));
    if (named == sh.methods_named.end() || named->first == "initialize") return 0;
    bool meth = false, acc = false;
    for (int m : named->second) {
      const auto a = sh.accessors.find(m);
      meth = meth || fret_target(sh, m);
      acc = acc || fret_reader(sh, m);  // (Float readers)
      acc = acc || (a != sh.accessors.end() && !a->second.second && !g_no_ic);
    }
    int out = 0;
    if (meth && unboxed_reader(idx, in.args.at(0), true) != SIZE_MAX) out |= kFretMeth;
    if (acc && unboxed_reader(idx, in.args.at(0), false, true) != SIZE_MAX) out |= kFretAcc;
    return out;
  };
  auto getiv_site = [&](std::size_t idx) {
    const mrb::Insn &in = insns[idx];
    return in.op == mrb::OP_GETIV && flt_inline() && !g_no_ic && in.args.at(0) >= irep.nlocals &&
           unboxed_reader(idx, in.args.at(0), false, true) != SIZE_MAX;
  };
  // Float items of Arrays: a GETIDX or GETIDX0 into a temporary whose reader is a Float operator takes the double of an
  // unboxed item (emit_ary_fitem's give), only to such an operator, as for an instance variable
  auto fidx_site = [&](std::size_t idx) {
    const mrb::Insn &in = insns[idx];
    return (in.op == mrb::OP_GETIDX || in.op == mrb::OP_GETIDX0) && sh.fitems && flt_inline() && ary_index_plain(sh, "[]") && in.args.at(0) >= irep.nlocals &&
           unboxed_reader(idx, in.args.at(0), false, true) != SIZE_MAX;
  };
  // the locals that may hold an unboxed Float (the MOVEs into them that carry one), each with its double and its flag
  std::set<std::uint32_t> flt_locals;
  for (std::size_t i = 0; local_unbox && i < insns.size(); ++i) {
    const mrb::Insn &in = insns[i];
    const bool arith = in.op == mrb::OP_ADD || in.op == mrb::OP_SUB || in.op == mrb::OP_MUL || in.op == mrb::OP_DIV;
    if (arith ? !float_unbox(i) : (fret_site(i) & kFretMeth) == 0) continue;
    const std::size_t j = unboxed_reader(i, in.args.at(0), true);
    if (insns[j].op == mrb::OP_MOVE && unbox_local(insns[j].args.at(0))) flt_locals.insert(insns[j].args.at(0));
  }
  const bool fpin = local_unbox && kind == Kind::Block && flt_blk(sh, irep).fpin;  // (Float block results: inject's accumulator in R1)
  if (fpin && !unbox_local(1)) throw std::runtime_error("internal: the accumulator of " + fname + " is not an unboxed local");
  if (fpin) flt_locals.insert(1);
  const std::vector<unsigned> fparams = local_unbox ? spec_farg_params(sh, irep, kind) : std::vector<unsigned>{};  // (Float arguments passed unboxed)
  for (unsigned i : fparams) {
    if (!unbox_local(i)) throw std::runtime_error("internal: parameter " + std::to_string(i) + " of " + fname + " is not unboxed");
    flt_locals.insert(i);
  }
  for (bool more = !flt_locals.empty(); more;) {
    more = false;
    for (const mrb::Insn &in : insns) {
      if (in.op == mrb::OP_MOVE && flt_locals.count(in.args.at(1)) != 0 && unbox_local(in.args.at(0)) &&
          flt_locals.insert(in.args.at(0)).second)
        more = true;
    }
  }
  // (made at the very start of the body, before anything that may jump into it)
  std::map<std::uint32_t, Unboxed> flt_local;
  std::string pairs;
  for (std::uint32_t L : flt_locals) {
    const Unboxed u{oc.fresh(), oc.fresh()};
    pairs += "  (let " + u.d + " double (i2f double (const " + wty() + " 0)))\n";
    pairs += "  (let " + u.flag + " bool (const bool 0))\n";
    flt_local[L] = u;
  }
  if (fpin) pairs += flt_fpin_take(oc, flt_local.at(1));
  pairs += spec_farg_take(oc, flt_local, fparams);
  prepend_body(oc, pairs);
  // (flt_catch_mode: each function, the region's too, has its own pairs; flt_local is the pairs of the code being lowered)
  std::map<const Ctx *, std::map<std::uint32_t, Unboxed>> flt_ctx_pairs;
  if (flt_catch && !flt_local.empty()) flt_ctx_pairs = flt_catch_pairs(oc, regions, flt_local);
  auto flt_switch = [&](const Ctx &x) {
    if (const auto it = flt_ctx_pairs.find(&x); it != flt_ctx_pairs.end()) flt_local = it->second;
  };
  // Objects that do not escape (esc_plan): the flags and the epoch, at the very start too
  EscPlan esc = esc_plan(sh, irep, oc);
  if (!esc.prologue.empty()) {
    prepend_body(oc, esc.prologue);
    oc.esc = &esc;
  }
  StkPlan stk = stk_plan(sh, irep, oc);  // Objects kept on the stack (stk_plan)
  if (!stk.prologue.empty() || !stk.news.empty() || !stk.sites.empty() || !stk.pre.empty() || !stk.srets.empty()) {
    const std::string prologue = oc.body.str();
    oc.body.str(std::string());
    oc.body << stk.prologue << prologue;
    oc.stk = &stk;
  }
  // a MOVE of an unboxed local into a temporary that a Float operator reads (unboxed_reader)
  auto move_unbox = [&](std::size_t idx) {
    const mrb::Insn &in = insns[idx];
    return in.op == mrb::OP_MOVE && flt_local.count(in.args.at(1)) != 0 && in.args.at(0) >= irep.nlocals &&
           unboxed_reader(idx, in.args.at(0), false) != SIZE_MAX;
  };
  const std::map<std::uint32_t, std::vector<std::uint32_t>> flt_partners =
      spec_farg_partners(flt_local_partners(insns, flt_local), fparams);
  // boxes the Float of a local whose flag is set into its slot
  auto materialize = [&](Ctx &c, std::uint32_t L) {
    const auto it = flt_local.find(L);
    if (it == flt_local.end()) return;
    if (reg_in(fparams, L)) return c.line(spec_farg_materialize(c, L, it->second));  // (Float arguments passed unboxed)
    c.line("(if " + it->second.flag + " (then " + flt_local_box(c, L, it->second.d, flt_partners) + " (set " +
           it->second.flag + " (const bool 0))");
    flt_local_share(c, L, it->second.d, flt_partners, flt_local);
    c.line("))");
  };
  // (flt_catch_mode) a protect call, or a region's exit, boxes the locals of the function it is in
  // (only the locals live at the pc it goes on at: the region's first, or an exit's target)
  auto flt_region_edge = [&](Ctx &x, std::size_t to) {
    if (flt_ctx_pairs.empty()) return;
    flt_switch(x);
    std::size_t k = 0;
    while (k < insns.size() && insns[k].pc != to) ++k;
    for (const auto &e : flt_local) {
      if (k >= insns.size() || live.empty() || e.first >= live[k].size() || live[k][e.first]) materialize(x, e.first);
    }
  };
  // Float upvars of blocks (pvf_all): this body's pvf locals, whose slot may hold a private box
  const std::set<std::uint32_t> *pvf_own = nullptr;
  if (const auto &pa = pvf_all(sh); pa.find(&irep) != pa.end()) pvf_own = &pa.at(&irep);
  // (the SETUPVAR whose register the RETURN right after it gives: its index, the slot's address and the double)
  std::size_t pvf_pend = SIZE_MAX;
  std::string pvf_pend_slot;
  std::size_t pvf_held_until = SIZE_MAX;  // (the Float operator that reads a GETUPVAR's private box: Ctx::pvf_held)
  // a GETUPVAR or SETUPVAR of a pvf local: true when lowered here
  auto pvf_upvar = [&](Ctx &x, std::size_t idx) {
    const mrb::Insn &in = insns[idx];
    const std::string fr = kind == Kind::Block ? pvf_frame(sh, irep, in) : std::string();
    if (fr.empty()) return false;
    const unsigned R = in.args.at(0);
    const std::string p = x.fresh();
    x.line("(let " + p + " (ptr unsigned_char) (offset " + fr + " " + num(kV() * static_cast<long long>(in.args.at(1))) + "))");
    if (in.op == mrb::OP_GETUPVAR) {
      unboxed.erase(R);
      x.line("(copy " + vsize() + " " + x.reg(R) + " " + p + ")");
      const std::size_t j = unboxed_reader(idx, R, false, true);
      if (j != SIZE_MAX) {  // a Float operator reads it: the box stays private unless an operator takes its slow path
        x.pvf_held = x.reg(R);
        pvf_held_until = j;
      } else {
        x.line("(eval (call void &\"mrbbc_pvf_expose\" " + x.reg(R) + "))");
      }
      return true;
    }
    const auto u = unboxed.find(R);
    if (u == unboxed.end()) {
      x.line("(copy " + vsize() + " " + p + " " + x.reg(R) + ")");
      return true;
    }
    x.line("(if " + u->second.flag + " (then");
    pvf_set(x, p, u->second.d);
    x.line(") (else " + pvf_word_copy(x, p, x.reg(R)) + "))");
    if (idx + 1 < insns.size() && insns[idx + 1].op == mrb::OP_RETURN && insns[idx + 1].args.at(0) == R) {
      pvf_pend = idx + 1;
      pvf_pend_slot = p;
    } else {
      unboxed.erase(u);
    }
    return true;
  };
  // the RETURN right after such a SETUPVAR: asked (c.fret, a loop of flt_blk), the double; for a caller that drops the value
  // (the word 8 in the ret slot, pvf_drops), nothing (the register's older value is returned); else the slot's box, which
  // the value exposes
  auto pvf_return = [&](Ctx &x, std::size_t idx) {
    if (idx != pvf_pend) return;
    pvf_pend = SIZE_MAX;
    const unsigned R = insns[idx].args.at(0);
    const auto u = unboxed.find(R);
    if (u == unboxed.end()) return;
    const std::string drop = x.fresh(), dw = load_word(x, "%0");
    x.line("(let " + drop + " bool (eq " + wty() + " " + dw + " " + wconst(8) + "))");
    std::string own = "(if " + drop + " (then) (else " + pvf_word_copy(x, x.reg(R), pvf_pend_slot) +
                      " (eval (call void &\"mrbbc_pvf_expose\" " + x.reg(R) + "))))";
    if (!x.fret.empty() && &x == &oc) {
      const std::string asked = x.fresh();
      x.line("(let " + asked + " bool (ne long " + x.fret + " (const long 0)))");
      own = "(if " + asked + " (then (eval (call void &\"mrbbc_fret_give\" " + u->second.d + "))) (else " + own + "))";
    }
    x.line("(if " + u->second.flag + " (then " + own + "))");
    unboxed.erase(u);
  };
  // the body's own reads of its pvf locals copy the value out: each makes the box an ordinary Float first
  auto pvf_expose_reads = [&](Ctx &x, const mrb::Insn &in, const std::set<std::uint32_t> &own) {
    if (ext_prefix(in)) return;
    const RegUse u = reg_use(in);
    for (std::uint32_t L : own) {
      if (u.all || reg_in(u.use, L)) x.line("(eval (call void &\"mrbbc_pvf_expose\" " + x.reg(L) + "))");
    }
  };
  std::map<std::size_t, std::pair<std::string, unsigned>> far_getidx;  // a far GETIDX's pc -> the slot of its items, n
  AryIncState ary_inc;
  // Temporaries that are not made (ARY_OPERAND, ARY_INCLUDE, CHR_EQ, RANGE_INDEX, PIECE). The rules rest on the same two
  // questions, temp_read and core_op.
  // temp_read: the value that the instruction at idx leaves in R[b] is only read by the operator at `at`, in the same
  // straight-line code: as its operand R[a+1], or (left) as its R[a]. Both registers are temporaries, which die there. Not
  // where another rule gives the operator a form of its own or lets a register stand for something else (values passed to a
  // method or read from a rest parameter, an outer literal array's index or include?, a Float left unboxed), and, unless the
  // rule emits them itself (clears), not where registers are cleared in between (live_clears). A rule that answers a [] for a
  // Hash only (hash) takes a parameter that may stand for values: it is no Hash then, and the ordinary code reads it. A rule
  // whose form of a [] comes before that of an unboxed Float item (item) takes such a [] too.
  enum TempRead : int { kTempOperand = 0, kTempLeft = 1, kTempClears = 2, kTempHash = 4, kTempItem = 8 };
  auto temp_read = [&](std::size_t idx, unsigned b, std::size_t at, int how = kTempOperand) {
    const unsigned a = (how & kTempLeft) != 0 ? b : b - 1;
    if (b == 0 || a < irep.nlocals || at >= insns.size()) return false;
    for (std::size_t j = idx + 1; j <= at; ++j) {
      if (!straight(idx, j)) return false;
      if ((how & kTempClears) == 0 && live_nil.fall.count(insns[j].pc) != 0) return false;
    }
    const mrb::Insn &m = insns[at];
    if (m.args.empty() || m.args[0] != a || unboxed.count(a) != 0) return false;
    if (vsites.calls.count(at) != 0 || ary_inc.far.count(m.pc) != 0 || far_getidx.count(m.pc) != 0) return false;
    if (fret_site(at) != 0 || (m.op == mrb::OP_GETIDX && (how & kTempItem) == 0 && fidx_site(at))) return false;
    if ((how & kTempHash) != 0) return true;
    if (vrest.on && vrest.getidx.count(m.pc) != 0) return false;
    return m.op != mrb::OP_GETIDX || vargs_body(sh, irep).uses.count(m.pc) == 0;
  };
  // Literal arrays that do not escape (AryFuse): the ARRAY or ARRAY2 at idx (n > 0 values into R[a]) whose only use is
  //  - send: a blockless zero-argument min, max, sum, first, last, size, length or empty? of R[a] right after it, which
  //    writes R[a], when the program, its gems and its native methods define no method of that name: the call is the
  //    builtin's, which runs no program code and keeps no reference to the array;
  //  - near: a GETIDX of R[a] after one instruction that sets the index R[a+1]: a LOADI of a small integer (konst, k) or a
  //    MOVE from another register than R[a];
  //  - far: a GETIDX of R[a] (at insns[at]) after up to 16 instructions that do not touch R[a], a temporary (passes).
  //  - inc: a blockless `include?` of R[a] with one argument (at insns[at]), when the name is the core's Array#include? for
  //    a literal Array (core_op, a closed-world rule), after the instructions a far GETIDX allows, which set
  //    the argument R[a+1]: one MOVE, or what works it out. The argument is read where the SEND was, as the SEND read it.
  // GETIDX of an Array runs no program code (mrbbc_getidx). In every case the call or the GETIDX is at a plain pc (no jump
  // lands there, no protected region starts there, not the ensure clause's exit).
  auto ary_fuse = [&](std::size_t idx) {
    AryFuse f;
    const mrb::Insn &in = insns[idx];
    if (in.op != mrb::OP_ARRAY && in.op != mrb::OP_ARRAY2) return f;
    const unsigned a = in.args.at(0), n = in.op == mrb::OP_ARRAY ? in.args.at(1) : in.args.at(2);
    if (n == 0 || idx + 1 >= insns.size()) return f;
    const mrb::Insn &nx = insns[idx + 1];
    if ((nx.op == mrb::OP_SEND0 || (nx.op == mrb::OP_SEND && nx.args.at(2) == 0)) && nx.args.at(0) == a && straight(idx, idx + 1)) {
      static const std::set<std::string> fused = {"min", "max", "sum", "first", "last", "size", "length", "empty?"};
      const std::string name = sym_at(irep, nx.args.at(1), nx.pc);
      if (fused.count(name) != 0 && sh.defined.count(name) == 0 && sh.native_names.count(name) == 0 &&
          (!sh.gems || sh.gems->tokens(name).empty())) {
        f.kind = AryFuse::kSend;
        f.name = name;
        f.at = idx + 1;
      }
      return f;
    }
    if (idx + 2 < insns.size() && straight(idx, idx + 1)) {
      const mrb::Insn &gx = insns[idx + 2];
      long long k = 0;
      const bool konst = loadi_value(nx, k) && nx.args.at(0) == a + 1;
      const bool moved = nx.op == mrb::OP_MOVE && nx.args.at(0) == a + 1 && nx.args.at(1) != a;
      if ((konst || moved) && gx.op == mrb::OP_GETIDX && gx.args.at(0) == a && straight(idx, idx + 2)) {
        f.kind = AryFuse::kNear;
        f.at = idx + 2;
        f.konst = konst;
        f.k = k;
        return f;
      }
    }
    std::size_t at = idx + 1;
    while (at < insns.size() && at <= idx + 17 && straight(idx, at) && passes(insns[at], a)) ++at;
    if (at == idx + 1 || at > idx + 17 || !temp_read(idx, a, at, kTempLeft | kTempClears | kTempItem)) return f;
    // (not a call whose argument is a Float passed unboxed, farg_at)
    if (insns[at].op == mrb::OP_GETIDX) f.kind = AryFuse::kFar;
    else if (core_op(at) == "include?" && !farg_at(at, a + 1)) f.kind = AryFuse::kInc;
    f.at = at;
    return f;
  };
  // ARY_INCLUDE of String literals: the STRING (or FSTRING) at idx is the first item of a literal array that is only asked
  // `include?` (ary_fuse's inc kind), every item a STRING right before the ARRAY in the same straight-line code. The
  // STRINGs then make nothing, and the `include?` reads the literals' bytes in a packed table (mrbbc_strs_include). Returns
  // the ARRAY's index, or SIZE_MAX. Not in the main program or a class body (whose literal runs take the loads), and not
  // with unboxed Floats about (as a STRING left to its EQ).
  // ARY_OPERAND: what the instruction right after the ARRAY at idx does with its array, when that is all that is done with it:
  // the array is the operand of an EQ, an ADD or a GETIDX, or the one argument of a blockless !=, key?, has_key?, include?,
  // member? or concat (temp_read, core_op). The items' registers die there too.
  std::map<std::size_t, AryOperand> ary_opnds;  // by the operator's pc
  std::string opnd_done;                        // the label past the operator being lowered, when its operand may answer
  auto ary_operand = [&](std::size_t idx) {
    static const std::map<std::string, AryOperand::Op> ops = {
        {"==", AryOperand::kEq}, {"!=", AryOperand::kNe}, {"+", AryOperand::kAdd}, {"[]", AryOperand::kAref},
        {"key?", AryOperand::kKeyP}, {"has_key?", AryOperand::kKeyP}, {"include?", AryOperand::kInclude},
        {"member?", AryOperand::kInclude}, {"concat", AryOperand::kConcat}};
    AryOperand o;
    const mrb::Insn &in = insns[idx];
    if (in.op != mrb::OP_ARRAY || vsites.arrays.count(idx) != 0 || !temp_read(idx, in.args.at(0), idx + 1, kTempHash)) return o;
    const auto op = ops.find(core_op(idx + 1));
    if (op != ops.end()) o.op = op->second;
    o.n = in.args.at(1);
    return o;
  };
  // the clears of the registers that die before the instruction at idx (live_clears), for a jump past it: whole lines, with the next one's indent (no line
  // inside a function begins with "(", see the emitters' --stream)
  auto piece_clear = [&](std::size_t idx) {
    const auto lv = live_nil.fall.find(insns[idx].pc);
    return lv == live_nil.fall.end() || region_at(insns[idx].pc) != nullptr ? std::string() : nil_stores(oc, lv->second) + "\n  ";
  };
  // PIECE: the instruction at idx makes a String in a temporary R[b] that only the instruction right after reads, which
  // appends it to R[b - 1] or adds it: a literal of an interpolation (STRCAT, which calls no method for a String), of `<<`
  // or of `+`, and Integer#chr of a `<<` (temp_read, core_op).
  Piece piece;
  // the operator that takes the value of the instruction at idx: the next one (temp_read), or one past a jump (far_append)
  auto piece_op = [&](std::size_t idx) -> std::size_t {
    if (temp_read(idx, insns[idx].args.at(0), idx + 1, kTempClears)) return idx + 1;
    const std::size_t at = far_append(idx);
    return at != SIZE_MAX && fret_site(at) == 0 && unboxed.empty() && flt_local.empty() ? at : SIZE_MAX;
  };
  auto piece_next = [&](std::size_t idx) {
    const mrb::Insn &in = insns[idx];
    const bool lit = in.op == mrb::OP_STRING || in.op == mrb::OP_FSTRING;
    if (!lit && ((in.op != mrb::OP_SEND0 && in.op != mrb::OP_SEND) || (in.op == mrb::OP_SEND && in.args.at(2) != 0) ||
                 sym_at(irep, in.args.at(1), in.pc) != "chr" || fret_site(idx) != 0 || !ary_operand_core(sh, "chr")))
      return Piece::kNone;
    if (in.pc == pend_leave || !unboxed.empty() || !flt_local.empty() || idx + 1 < def_run_end || idx + 1 < lit_run_end)
      return Piece::kNone;
    const std::size_t at = piece_op(idx);
    if (at == SIZE_MAX) return Piece::kNone;
    if (lit && insns[at].op == mrb::OP_STRCAT) return Piece::kStrcat;
    const std::string op = core_op(at);
    if (op == "<<") return lit ? Piece::kAppend : Piece::kChr;
    return lit && insns[at].op == mrb::OP_ADD && op == "+" ? Piece::kAdd : Piece::kNone;
  };
  // WORD_STORE: the ARRAY at idx is the [v] of `s.bytesplice(at, n, [v].pack("V"))`, the pack and the bytesplice the core's, and
  // nothing but these four instructions sees the temporaries: the format's size in bytes, else 0.
  auto word_store = [&](std::size_t idx) {
    const mrb::Insn &in = insns[idx];
    if (g_compact || in.op != mrb::OP_ARRAY || in.args.at(1) != 1 || idx + 3 >= insns.size() || in.pc == pend_leave) return 0;
    const unsigned a = in.args.at(0);
    if (a < 3 || a - 3 < irep.nlocals || idx + 3 < def_run_end || idx + 3 < lit_run_end) return 0;
    // (the runtime reads R[a - 3] to R[a] from the frame: none of them may be held unboxed. Unboxed Floats elsewhere do not matter)
    for (unsigned r = a - 3; r <= a; ++r) {
      if (unboxed.count(r) != 0 || flt_local.count(r) != 0) return 0;
    }
    for (std::size_t j = idx + 1; j <= idx + 3; ++j) {
      if (!straight(idx, j) || vsites.calls.count(j) != 0 || fret_site(j) != 0) return 0;
    }
    const mrb::Insn &lit = insns[idx + 1], &pack = insns[idx + 2], &splice = insns[idx + 3];
    if ((lit.op != mrb::OP_STRING && lit.op != mrb::OP_FSTRING) || lit.args.at(0) != a + 1 || pack.op != mrb::OP_SEND ||
        pack.args.at(0) != a || pack.args.at(2) != 1 || splice.op != mrb::OP_SEND || splice.args.at(0) != a - 3 ||
        splice.args.at(2) != 3 || vsites.arrays.count(idx) != 0)
      return 0;
    if (sym_at(irep, pack.args.at(1), pack.pc) != "pack" || sym_at(irep, splice.args.at(1), splice.pc) != "bytesplice" ||
        !ary_operand_core(sh, "pack") || !ary_operand_core(sh, "bytesplice"))
      return 0;
    const std::string format = pool_at(irep, lit.args.at(1), lit.pc).s;
    return format == "V" || format == "L<" || format == "l<" ? 4 : format == "Q<" || format == "q<" ? 8 : 0;
  };
  // WORD_LOAD: the SEND at idx is the byteslice of `s.byteslice(at, n).unpack1("V")`, the byteslice and the unpack1 the core's
  // (a String of a program's subclass is refused where it is read), and nothing but these three instructions sees the
  // temporaries: the format's size in bytes, plus 0x100 for a signed one, else 0. Not where a word is 4 bytes (a 32-bit
  // Integer is not always inline there).
  auto word_load = [&](std::size_t idx) {
    const mrb::Insn &in = insns[idx];
    if (g_compact || !ary_index_inline() || g_value_bytes == 4 || in.op != mrb::OP_SEND || in.args.at(2) != 2 ||
        idx + 2 >= insns.size() || in.pc == pend_leave || ext_prefix(in))
      return 0;
    const unsigned a = in.args.at(0);
    if (a < irep.nlocals || idx < def_run_end || idx < lit_run_end || vsites.calls.count(idx) != 0 || fret_site(idx) != 0) return 0;
    for (unsigned r = a; r <= a + 2; ++r) {
      if (unboxed.count(r) != 0 || flt_local.count(r) != 0) return 0;
    }
    for (std::size_t j = idx + 1; j <= idx + 2; ++j) {
      if (!straight(idx, j) || vsites.calls.count(j) != 0 || fret_site(j) != 0) return 0;
    }
    const mrb::Insn &lit = insns[idx + 1], &unpack = insns[idx + 2];
    if ((lit.op != mrb::OP_STRING && lit.op != mrb::OP_FSTRING) || lit.args.at(0) != a + 1 || unpack.op != mrb::OP_SEND ||
        unpack.args.at(0) != a || unpack.args.at(2) != 1)
      return 0;
    if (sym_at(irep, in.args.at(1), in.pc) != "byteslice" || sym_at(irep, unpack.args.at(1), unpack.pc) != "unpack1" ||
        !ary_operand_core(sh, "byteslice") || !ary_operand_core(sh, "unpack1"))
      return 0;
    const std::string format = pool_at(irep, lit.args.at(1), lit.pc).s;
    return format == "v" ? 2 : format == "V" || format == "L<" ? 4 : format == "l<" ? 0x104 : format == "Q<" ? 8 : format == "q<" ? 0x108 : 0;
  };
  // WORD_LOADS: the SEND at idx is the byteslice of `a, b, c = s.byteslice(at, n).unpack("q<q<q<")`: the byteslice, the format
  // and the unpack as WORD_LOAD's three instructions, the format two to eight of its words, and right after them one AREF
  // for each word in order, into registers that are not the temporaries. Nothing else reads the Array: its register is
  // written again before anything reads it, on every way from the last AREF (reg_dead_after). The words' sizes in bytes, each
  // plus 0x100 for a signed one, or none.
  std::map<std::size_t, std::size_t> wl_index;  // pc -> index, made at the first candidate
  auto reg_dead_after = [&](std::size_t from, unsigned r) {
    if (wl_index.empty()) {
      for (std::size_t i = 0; i < insns.size(); ++i) wl_index[insns[i].pc] = i;
    }
    std::set<std::size_t> seen;
    std::vector<std::size_t> work{from};
    auto to_pc = [&](std::size_t pc) {
      const auto it = wl_index.find(pc);
      if (it == wl_index.end()) return false;
      work.push_back(it->second);
      return true;
    };
    while (!work.empty()) {
      const std::size_t i = work.back();
      work.pop_back();
      if (i >= insns.size()) continue;  // (the end of the code)
      if (!seen.insert(i).second) continue;
      const mrb::Insn &m = insns[i];
      const RegUse u = reg_use(m);
      if (u.all || std::find(u.use.begin(), u.use.end(), r) != u.use.end()) return false;
      if (std::find(u.def.begin(), u.def.end(), r) != u.def.end()) continue;
      switch (m.op) {
        case mrb::OP_JMP:
          if (!to_pc(jump_target(m, s16(m.args.at(0))))) return false;
          break;
        case mrb::OP_JMPIF: case mrb::OP_JMPNOT: case mrb::OP_JMPNIL:
          if (!to_pc(jump_target(m, s16(m.args.at(1))))) return false;
          work.push_back(i + 1);
          break;
        case mrb::OP_RETURN: case mrb::OP_RETURN_BLK: case mrb::OP_RETSELF: case mrb::OP_RETNIL: case mrb::OP_RETTRUE:
        case mrb::OP_RETFALSE: case mrb::OP_BREAK: case mrb::OP_ERR: case mrb::OP_STOP:
          break;
        case mrb::OP_ENTER: case mrb::OP_JMPUW:
          return false;
        default:
          work.push_back(i + 1);
          break;
      }
    }
    return true;
  };
  auto word_loads = [&](std::size_t idx) {
    std::vector<int> words;
    const mrb::Insn &in = insns[idx];
    if (g_compact || !ary_index_inline() || g_value_bytes == 4 || in.op != mrb::OP_SEND || in.args.at(2) != 2 ||
        idx + 4 >= insns.size() || in.pc == pend_leave || ext_prefix(in) || !irep.catches.empty())
      return words;
    const unsigned a = in.args.at(0);
    if (a < irep.nlocals || idx < def_run_end || idx < lit_run_end || vsites.calls.count(idx) != 0 || fret_site(idx) != 0) return words;
    for (unsigned r = a; r <= a + 2; ++r) {
      if (unboxed.count(r) != 0 || flt_local.count(r) != 0) return words;
    }
    for (std::size_t j = idx + 1; j <= idx + 2; ++j) {
      if (!straight(idx, j) || vsites.calls.count(j) != 0 || fret_site(j) != 0) return words;
    }
    const mrb::Insn &lit = insns[idx + 1], &unpack = insns[idx + 2];
    if ((lit.op != mrb::OP_STRING && lit.op != mrb::OP_FSTRING) || lit.args.at(0) != a + 1 || unpack.op != mrb::OP_SEND ||
        unpack.args.at(0) != a || unpack.args.at(2) != 1)
      return words;
    if (sym_at(irep, in.args.at(1), in.pc) != "byteslice" || sym_at(irep, unpack.args.at(1), unpack.pc) != "unpack" ||
        !ary_operand_core(sh, "byteslice") || !ary_operand_core(sh, "unpack"))
      return words;
    const std::string format = pool_at(irep, lit.args.at(1), lit.pc).s;
    std::vector<int> found;
    for (std::size_t at = 0; at < format.size();) {
      const bool le = at + 1 < format.size() && format[at + 1] == '<';
      const char d = format[at];
      const int word = d == 'v' && !le ? 2 : d == 'V' && !le ? 4 : d == 'L' && le ? 4 : d == 'l' && le ? 0x104 : d == 'Q' && le ? 8 :
                       d == 'q' && le ? 0x108 : 0;
      if (word == 0) return words;
      found.push_back(word);
      at += le ? 2 : 1;
    }
    if (found.size() < 2 || found.size() > 8 || idx + 2 + found.size() >= insns.size()) return words;
    for (std::size_t w = 0; w < found.size(); ++w) {
      const std::size_t j = idx + 3 + w;
      const mrb::Insn &aref = insns[j];
      if (aref.op != mrb::OP_AREF || aref.args.at(1) != a || aref.args.at(2) != w || !straight(idx, j)) return words;
      const unsigned d = aref.args.at(0);
      if ((d >= a && d <= a + 2) || d == 0 || d >= irep.nregs || unboxed.count(d) != 0 || flt_local.count(d) != 0) return words;
      if (vsites.calls.count(j) != 0 || fret_site(j) != 0) return words;
    }
    if (!reg_dead_after(idx + 3 + found.size(), a)) return words;
    return found;
  };
  // RANGE_INDEX: the RANGE at idx is only the index of the GETIDX right after, `x[a..b]` (temp_read, core_op).
  std::string range_got;
  auto range_site = [&](std::size_t idx) {
    const mrb::Insn &in = insns[idx];
    return (in.op == mrb::OP_RANGE_INC || in.op == mrb::OP_RANGE_EXC) && temp_read(idx, in.args.at(0), idx + 1) &&
           insns[idx + 1].op == mrb::OP_GETIDX && !core_op(idx + 1).empty();
  };
  // CHR_EQ: the operator that is all that reads the value of the GETIDX or GETIDX0 at idx, a temporary R[b]: `R[b] == lit` or
  // `R[b] != lit` with the literal loaded just before it, or `R[b - 1].include?(R[b])` (temp_read, core_op).
  ChrSite chr;
  ChrLocals chrl;
  auto chr_site = [&](std::size_t idx) {
    ChrSite s;
    const mrb::Insn &in = insns[idx];
    const unsigned b = in.args.at(0);
    const bool local = in.op == mrb::OP_MOVE && chrl.var.count(in.args.at(1)) != 0;
    if ((in.op != mrb::OP_GETIDX && in.op != mrb::OP_GETIDX0 && !local) || kind == Kind::Main || kind == Kind::Class) return s;
    if (idx + 1 >= insns.size() || fidx_site(idx) || far_getidx.count(in.pc) != 0 || !ary_operand_core(sh, "[]")) return s;
    if (idx > 0 && (insns[idx - 1].op == mrb::OP_RANGE_INC || insns[idx - 1].op == mrb::OP_RANGE_EXC)) return s;  // (s[a..b])
    const mrb::Insn &lit = insns[idx + 1];
    const bool cmp = lit.op == mrb::OP_STRING || lit.op == mrb::OP_FSTRING;
    const std::size_t at = cmp ? idx + 2 : idx + 1;
    if (!temp_read(idx, b, at, cmp ? kTempLeft : kTempOperand)) return s;
    const std::string op = core_op(at);
    if (cmp) {
      if (lit.args.at(0) != b + 1 || irep.pool.at(lit.args.at(1)).kind != mrb::Pool::Kind::Str) return s;
      if (op != "==" && op != "!=") return s;
      s.op = op == "==" ? ChrSite::kEq : ChrSite::kNe;
      s.lit = irep.pool.at(lit.args.at(1)).s;
    } else {
      if (op != "include?" || farg_at(at, b)) return s;
      s.op = ChrSite::kInclude;
    }
    s.at = at;
    s.reg = b;
    s.zero = in.op == mrb::OP_GETIDX0;
    if (s.zero) s.src = in.args.at(1);
    if (local) s.local = in.args.at(1);
    return s;
  };
  // CHR_LOCAL (ChrLocals). chr_answers: the byte's String is asked nothing else by the MOVE of a local at idx, whose copy the
  // jump right after tests (and nothing reads again, on the side a String takes).
  auto chr_answers = [&](std::size_t idx) {
    const mrb::Insn &in = insns[idx];
    if (idx + 1 >= insns.size() || in.op != mrb::OP_MOVE || in.args[0] < irep.nlocals || !straight(idx, idx + 1)) return false;
    const mrb::Insn &m = insns[idx + 1];
    if ((m.op != mrb::OP_JMPNOT && m.op != mrb::OP_JMPNIL && m.op != mrb::OP_JMPIF) || m.args[0] != in.args[0]) return false;
    std::size_t to = idx + 2;
    if (m.op == mrb::OP_JMPIF) {
      const std::size_t pc = jump_target(m, s16(m.args.at(1)));
      for (to = 0; to < insns.size() && insns[to].pc != pc;) ++to;
    }
    return !live.empty() && to < insns.size() && dead_from(idx, to, in.args[0]);
  };
  // The `when`s of String literals that read R[t], which the instruction at `from` sets, when nothing but `when`s of literals
  // (true aside: it is what the register of a byte holds) reads that value and no other value of R[t] gets there; else none.
  // one: whether a literal is of one byte (when there are any).
  auto chr_whens = [&](std::size_t from, unsigned t, bool &one) {
    std::vector<std::size_t> lits, rd;
    one = false;
    if (!case_eq_is_core(sh) || !word_layout() || g_no_ic) return lits;
    auto when = [&](std::size_t i) {
      const mrb::Insn &mv = insns[i];
      if (i == 0 || i + 1 >= insns.size() || mv.op != mrb::OP_MOVE || !straight(i - 1, i) || !straight(i - 1, i + 1)) return false;
      const mrb::Insn &ld = insns[i - 1], &sd = insns[i + 1];
      return case_lit_kind(irep, ld) != kCaseNone && ld.op != mrb::OP_LOADTRUE && ld.args[0] > t && mv.args[0] == ld.args[0] + 1 &&
             sd.op == mrb::OP_SEND && sd.args[0] == ld.args[0] && sd.args[2] == 1 && sym_at(irep, sd.args[1], sd.pc) == "===";
    };
    if (!flow.reads(from, t, rd, when)) return lits;
    for (std::size_t i : rd) {
      if (!flow.only_from(i, t, {from})) return std::vector<std::size_t>();
      if (case_lit_kind(irep, insns[i - 1]) != kCaseStr) continue;
      lits.push_back(i - 1);
      one = one || pool_at(irep, insns[i - 1].args[1], insns[i - 1].pc).s.size() == 1;
    }
    return lits;
  };
  auto chr_make = [&](Ctx &x, unsigned r, const std::string &v) {
    const std::string has = x.fresh();
    x.line("(let " + has + " bool (ne int " + v + " (const int -1)))");
    x.line("(if " + has + " (then (eval (call void &\"mrbbc_chr_make\" " + x.reg(r) + " " + v + ")) (set " + v + " (const int -1))))");
  };
  if (local_unbox && irep.catches.empty() && host == nullptr && regions.empty() && (kind == Kind::Method || kind == Kind::Block) &&
      ary_operand_core(sh, "[]")) {
    std::map<std::size_t, std::vector<std::size_t>> subjects;  // (a subject with a literal of one byte -> its String literals)
    for (std::size_t i = 0; i + 1 < insns.size(); ++i) {
      const mrb::Insn &in = insns[i], &mv = insns[i + 1];
      if ((in.op != mrb::OP_GETIDX && in.op != mrb::OP_GETIDX0) || in.args[0] < irep.nlocals || fidx_site(i)) continue;
      if (i > 0 && (insns[i - 1].op == mrb::OP_RANGE_INC || insns[i - 1].op == mrb::OP_RANGE_EXC || insns[i - 1].op == mrb::OP_LOADSYM ||
                    insns[i - 1].op == mrb::OP_STRING || insns[i - 1].op == mrb::OP_FSTRING)) continue;
      bool one = false;
      if (const auto lits = chr_whens(i, in.args[0], one); one && !lits.empty()) {
        subjects[i] = lits;
        continue;
      }
      if (mv.op != mrb::OP_MOVE || mv.args[1] != in.args[0] || !straight(i, i + 1) || !dead_from(i, i + 2, in.args[0])) continue;
      if (!unbox_local(mv.args[0]) || flt_local.count(mv.args[0]) != 0) continue;
      chrl.take[i] = mv.args[0];
      chrl.var[mv.args[0]];
    }
    std::set<unsigned> useful;  // the locals compared with a character
    for (std::size_t i = 0; !chrl.var.empty() && i < insns.size(); ++i) {
      if (insns[i].op != mrb::OP_MOVE || chrl.var.count(insns[i].args[1]) == 0) continue;
      const ChrSite s = chr_site(i);
      if (s.op != ChrSite::kNone || chr_answers(i)) chrl.group.insert(i);
      if (s.op == ChrSite::kInclude || (s.op != ChrSite::kNone && s.lit.size() == 1)) useful.insert(insns[i].args[1]);
      bool one = false;
      if (chrl.group.count(i) != 0 || insns[i].args[0] < irep.nlocals) continue;
      if (const auto lits = chr_whens(i, insns[i].args[0], one); one && !lits.empty()) {
        subjects[i] = lits;
        chrl.group.insert(i);
        useful.insert(insns[i].args[1]);
      }
    }
    std::string vars;
    for (auto l = chrl.var.begin(); l != chrl.var.end();) {
      if (useful.count(l->first) == 0) {
        l = chrl.var.erase(l);
        continue;
      }
      l->second = oc.fresh();
      vars += "  (let " + l->second + " int (const int -1))\n";
      ++l;
    }
    for (auto t = chrl.take.begin(); t != chrl.take.end();) t = chrl.var.count(t->second) == 0 ? chrl.take.erase(t) : std::next(t);
    for (auto g = chrl.group.begin(); g != chrl.group.end();) {
      g = chrl.var.count(insns[*g].args[1]) == 0 ? chrl.group.erase(g) : std::next(g);
    }
    for (const auto &subject : subjects) {
      const std::string v = oc.fresh();
      vars += "  (let " + v + " int (const int -1))\n";
      chrl.subject[subject.first] = v;
      for (std::size_t lit : subject.second) chrl.when[lit] = v;
    }
    prepend_body(oc, vars);
  }
  // JOIN_OWN: the join at idx (of the core, with a separator or none) whose value only the instruction right after reads, which
  // appends it to R[b - 1], a String nothing else holds: an interpolation's (STRCAT) or a sum's (OWN_SUM)
  auto join_own = [&](std::size_t idx) {
    const mrb::Insn &in = insns[idx];
    if ((in.op != mrb::OP_SEND0 && in.op != mrb::OP_SEND) || (in.op == mrb::OP_SEND && in.args.at(2) > 1)) return false;
    if (kind == Kind::Main || kind == Kind::Class || idx + 1 >= insns.size() || sym_at(irep, in.args.at(1), in.pc) != "join") return false;
    if (insns[idx + 1].op != mrb::OP_JMP && insns[idx + 1].op != mrb::OP_STRCAT && own_add.count(idx + 1) == 0) return false;
    const std::size_t at = piece_op(idx);
    if (at == SIZE_MAX || (insns[at].op != mrb::OP_STRCAT && own_add.count(at) == 0)) return false;
    return in.pc != pend_leave && unboxed.empty() && flt_local.empty() && vsites.calls.count(idx) == 0 && far_getidx.count(in.pc) == 0 &&
           ary_operand_core(sh, "join");
  };
  // STR_ARG: the STRING at idx is only read by a call, as its receiver or an argument (ARG_USE), in the same straight-line code.
  // Then it is the site's one frozen String (kStrShared), or it is for a receiver that the runtime has to look at first
  // (kStrRecvStr, kStrRecvAry: mrbbc_str_new_arg).
  auto str_arg = [&](std::size_t idx) -> StrArg {
    const unsigned b = insns[idx].args.at(0);
    if (insns[idx].op != mrb::OP_STRING || b < irep.nlocals || g_module_mode) return kStrNew;
    // the first literal of split(sep, limit), and of start_with? and end_with? of more than one, past the loads and literals of
    // the arguments after it
    static const std::set<std::string> more = {"split", "start_with?", "end_with?"};
    std::size_t at = idx + 1;
    while (at < insns.size() && at <= idx + 14 && straight(idx, at) && (loads(insns[at].op) || insns[at].op == mrb::OP_STRING) &&
           insns[at].args.at(0) == b + (at - idx)) ++at;
    if (at > idx + 1 && at < insns.size() && straight(idx, at) && insns[at].op == mrb::OP_SEND && insns[at].args.at(0) >= irep.nlocals &&
        insns[at].args.at(0) + 1 == b && insns[at].args.at(2) == at - idx) {
      const std::string name = sym_at(irep, insns[at].args.at(1), insns[at].pc);
      if (more.count(name) != 0 && (name != "split" || insns[at].args.at(2) == 2) && ary_operand_core(sh, name) && vsites.calls.count(at) == 0)
        return kStrRecvStr;
    }
    for (std::size_t j = idx + 1; j < insns.size() && straight(idx, j); ++j) {
      const mrb::Insn &m = insns[j];
      const RegUse u = reg_use(m);
      if (u.all) return kStrNew;
      if (!reg_in(u.use, b)) {
        if (reg_in(u.def, b)) return kStrNew;
        continue;
      }
      const bool self = m.op == mrb::OP_SSEND, zero = m.op == mrb::OP_SEND0;
      if ((m.op != mrb::OP_SEND && !self && !zero) || (!zero && (m.args.at(2) >> 4) != 0)) return kStrNew;
      const unsigned a = m.args[0], n = zero ? 0 : m.args[2], t = b - a;
      if (a > b || a < irep.nlocals || n >= 15 || t > n) return kStrNew;
      const std::string name = sym_at(irep, m.args.at(1), m.pc);
      if (t == 0) return !self && (core_use(name) & kRecvStr) != 0 && ary_operand_core(sh, name) ? kStrShared : kStrNew;
      if (!self && j == idx + 1 && n == 1 && (core_use(name) & (kArgStr | kArgAry)) != 0) {
        if (!ary_operand_core(sh, name) || !temp_read(idx, b, j, kTempClears)) return kStrNew;
        return (core_use(name) & kArgAry) != 0 ? kStrRecvAry : kStrRecvStr;
      }
      return program_only_reads(sh, irep, m, n, t) ? kStrShared : kStrNew;
    }
    return kStrNew;
  };
  auto inc_strs = [&](std::size_t idx) -> std::size_t {
    if (kind == Kind::Main || kind == Kind::Class || !unboxed.empty() || !flt_local.empty()) return SIZE_MAX;
    const unsigned r0 = insns[idx].args.at(0);
    std::size_t j = idx;
    while (j < insns.size() && (insns[j].op == mrb::OP_STRING || insns[j].op == mrb::OP_FSTRING) && insns[j].ext == 0 &&
           insns[j].args.at(0) == r0 + (j - idx)) {
      const mrb::Insn &m = insns[j];
      if (m.args.at(1) >= irep.pool.size() || irep.pool[m.args.at(1)].kind != mrb::Pool::Kind::Str) return SIZE_MAX;
      if (j > idx && (!plain_pc(insns[idx].pc, m.pc) || m.pc == pend_leave)) return SIZE_MAX;
      ++j;
    }
    if (j >= insns.size() || insns[j].op != mrb::OP_ARRAY || insns[j].ext != 0 || insns[j].args.at(0) != r0 ||
        insns[j].args.at(1) != j - idx || !plain_pc(insns[idx].pc, insns[j].pc) || insns[j].pc == pend_leave) {
      return SIZE_MAX;
    }
    if (vsites.arrays.count(j) != 0 || vsites.calls.count(j) != 0) return SIZE_MAX;
    // (ARY_OPERAND: the literals of `x == ["a", "b"]`, all frozen or none)
    if (const auto o = ary_operand(j).op; o != AryOperand::kNone) {
      for (std::size_t k = idx; k < j; ++k) {
        if (insns[k].op != insns[idx].op) return SIZE_MAX;
      }
      return o == AryOperand::kEq || o == AryOperand::kNe ? j : SIZE_MAX;
    }
    const AryFuse f = ary_fuse(j);
    return f.kind == AryFuse::kInc ? j : SIZE_MAX;
  };
  // A self call at idx whose value is only destructured right after into n >= 2 values (multi_ret): the AREFs of R[a] for
  // 0 .. n-1 at plain pcs, none writing R[a] .. R[a+n-1] (temporaries), which are then written before they are read in the
  // straight-line code after them (moves, loads, sends above them). Returns n (0 for none) and in ids the numbers of the
  // methods of the name whose bodies give n values.
  auto mret_site = [&](std::size_t idx, const std::string &name, std::set<int> &ids) -> unsigned {
    const mrb::Insn &in = insns[idx];
    if (in.op != mrb::OP_SSEND || (in.args.at(2) >> 4) != 0) return 0;
    const unsigned a = in.args.at(0);
    if (a < irep.nlocals) return 0;
    unsigned nv = 0;
    std::size_t j = idx + 1;
    for (; j < insns.size() && insns[j].op == mrb::OP_AREF && insns[j].args.at(1) == a && insns[j].args.at(2) == nv; ++j) {
      if (!plain_pc(in.pc, insns[j].pc) || insns[j].pc == pend_leave) return 0;
      ++nv;
    }
    if (nv < 2 || a + nv > frame_regs) return 0;
    for (std::size_t q = idx + 1; q < j; ++q) {
      if (insns[q].args.at(0) < a + nv && insns[q].args.at(0) >= a) return 0;
    }
    std::set<unsigned> live;
    for (unsigned r = a; r < a + nv; ++r) live.insert(r);
    for (; j < insns.size() && !live.empty(); ++j) {
      const mrb::Insn &m = insns[j];
      if (!plain_pc(in.pc, m.pc) || ext_prefix(m) || m.args.empty()) return 0;
      const unsigned u = m.args[0];
      if (m.op == mrb::OP_MOVE) {
        if (live.count(m.args.at(1)) != 0) return 0;
      } else if (m.op == mrb::OP_SEND || m.op == mrb::OP_SEND0 || m.op == mrb::OP_SSEND || m.op == mrb::OP_SSEND0) {
        const bool has_c = m.op == mrb::OP_SEND || m.op == mrb::OP_SSEND;
        const unsigned na = has_c ? (m.args.at(2) & 0x0f) : 0, nk = has_c ? (m.args.at(2) >> 4) : 0;
        const unsigned lo = m.op == mrb::OP_SEND || m.op == mrb::OP_SEND0 ? u : u + 1;
        const unsigned hi = u + (na == 15 ? 1 : na) + (nk == 15 ? 1 : 2 * nk) + 1;
        for (unsigned r : live) {
          if (r >= lo && r <= hi) return 0;
        }
      } else if (!loads(m.op)) {
        return 0;
      }
      live.erase(u);
    }
    if (!live.empty()) return 0;
    auto named = sh.methods_named.find(name);
    if (named == sh.methods_named.end()) return 0;
    for (int m : named->second) {
      if (m < g_method_base || m >= method_end(sh) || method_body(sh, m) == nullptr) continue;
      if (sh.accessors.count(m) != 0 || sh.pruned.count(method_body(sh, m)) != 0) continue;
      if (multi_ret(sh, *method_body(sh, m)) == nv) ids.insert(m);
    }
    return ids.empty() ? 0 : nv;
  };
  std::map<std::size_t, unsigned> mret_arefs;  // an AREF of a multi_ret site's value -> its register (R[a+k])
  // a forwarding call of a rest parameter that is not made (vrest_plan): lowered with the count, then checked
  // (vrest_send_ok); when its lowering read the splat another way, it is lowered again after making the Array
  std::size_t vr_site = SIZE_MAX, vr_slots = 0;
  std::string::size_type vr_pos = 0;
  std::set<std::size_t> vr_failed;
  auto vrest_step = [&](std::size_t idx) {
    if (vr_site != SIZE_MAX) {
      const bool ok = vrest_send_ok(oc, oc.body.text().substr(vr_pos), vrest.splat_send.at(insns[vr_site].pc));
      oc.vrest_x = 0;
      const std::size_t site = vr_site;
      vr_site = SIZE_MAX;
      if (!ok) {
        oc.body.cut(vr_pos, false);
        oc.slots.resize(vr_slots);
        vr_failed.insert(insns[site].pc);
        idx = site;
      }
    }
    if (idx < insns.size() && vrest.splat_send.count(insns[idx].pc) != 0 && vr_failed.count(insns[idx].pc) == 0) {
      vr_site = idx;
      vr_pos = oc.body.size();
      vr_slots = oc.slots.size();
      oc.vrest_x = vrest.splat_send.at(insns[idx].pc);
      oc.vrest_used = false;
    }
    return idx;
  };
  // CMP_DIRECT: the comparison being lowered (cmp_direct), and the label past its jump
  struct {
    CmpDirect at;
    bool always = false;
    std::string done;
    Ctx *ctx = nullptr;
  } cmpd;
  IcondSite icnd;  // INLINE_COND: the last call before a jump that tests it
  // the plans lower_insn reads, tied once (lower_insn binds them in this order)
  auto plans = std::tie(ary_fuse, base_exit_ok, blk_flow, clause_end, clause_starts_at, clo_reuse, def_run, def_run_end, dm_body, elided_pc, emit_direct_self_def, emit_pending_exit, emit_pops, emit_protect, emit_protect_nested, emit_return, ends, ens, ensure, ensure_at, ensure_end, ensure_errinfo_unknown, ensure_pops, ensure_raise, esc, far_getidx, farg_at, farg_src, fidx_site, float_operator, float_unbox, flt_local, flt_region_edge, flt_rfret, flt_rret, flt_switch, fname, fnew_site, fparams, fpin, frame_regs, fret_fold, fret_fold_emit, fret_site, fset_move, fused_ctx, fused_pc, fused_var, getiv_site, hc, host, insns, irep, iter_blocks, iter_sites, kind, known, landing, lit_code, lit_run_end, live_nil, loads, make_run_stops, materialize, mixed, mname, move_unbox, mret_arefs, mret_site, nest, ntok, oc, opt, pend_leave, pend_leave_check, pend_targets, pops, pr, pvf_expose_reads, pvf_held_until, pvf_own, pvf_return, pvf_upvar, reg2, reg_overwritten, region_at, regions, rescue, rt, run_stops, self_copy, sh, single, starts, strlit_eq_idx, strlit_frozen, strlit_item, strlit_len, two, two_pcs, ty_of, tyf, unboxed, unknown_rt, ver, vr_failed, vrest, vsites, xclause_at, lit_words, const_rom, case_site, ary_inc, inc_strs, ary_operand, ary_opnds, opnd_done, chr_site, chr, range_site, range_got, piece, piece_next, piece_clear, own_add, chrl, chr_answers, chr_make, join_own, str_arg, far_append, piece_op, own_match, match_slot, cmpd, icnd, dead_syms, word_store, word_load, word_loads, vec);
  for (std::size_t idx = 0; idx < insns.size(); ++idx) {
    if (vrest.on) idx = vrest_step(idx);
    lower_insn(plans, idx);
    if (cmpd.at.jump == 0 || (!cmpd.always && idx < cmpd.at.jump)) continue;
    // CMP_DIRECT: past the jump. (always: the comparison stands for all of its instructions, which nothing jumps to)
    idx = cmpd.at.jump;
    cmpd.ctx->line("(label " + cmpd.done + ")");
    cmpd.at = CmpDirect{};
  }
  if (vrest.on && vrest_step(insns.size()) != insns.size()) {
    throw std::runtime_error("malformed: the forwarding call of " + fname + " ends the body");
  }
  // Each region's end: the code past its last instruction falls out with status -1, and each exit is a trampoline that sets its
  // status (the pc + 2, or -1 for the region's end, which the outer function reads as the fall-through).
  auto finish_region = [&](Region &r) {
    Ctx &rc = *r.ctx;
    auto set_status = [&](long long status) {
      const std::string sp = rc.fresh();
      rc.line("(let " + sp + " (ptr unsigned_char) (offset " + kData + " 0))");
      rc.line("(store long " + sp + " (const long " + std::to_string(status) + "))");
    };
    flt_region_edge(rc, r.end);  // (flt_catch_mode: the code after the region reads the slots)
    set_status(-1);
    rc.line("(return)");
    for (std::size_t k : r.exits) {
      rc.body << "  (label \"x" << k << "\")\n";
      flt_region_edge(rc, k);
      set_status(k == r.end ? -1 : static_cast<long long>(k) + 2);
      rc.line("(return)");
    }
  };
  if (!nest && !mixed) for (Region *r : regions) finish_region(*r);

  // A jump to the end of the iseq returns; the ret slot keeps the nil the driver put there.
  c.body << "  (label " << lbl(irep.iseq.size()) << ")\n";
  c.line("(return)");
  // The dispatch after a protect call (emit_protect): a return left status 1 with ret written, which runs the ensure clause
  // (with retpend set) or returns; -1 goes to the region's end; each exit pc is taken from its status. A status that no exit
  // set falls to the region's end.
  // The dispatch of a base region (the ensure's, or a single rescue's): in the function's code, or in its host's function.
  std::set<const Region *> terminated;  // the parents whose body already ends (before their first nested dispatch)
  // a region's body must not fall through into a dispatch: its end is a fall-out (status -1, as finish_region's tail)
  auto terminate = [&](Region *par) {
    if (par == nullptr || !terminated.insert(par).second) return;
    Ctx &dc = *par->ctx;
    const std::string sp = dc.fresh();
    dc.line("(let " + sp + " (ptr unsigned_char) (offset " + kData + " 0))");
    dc.line("(store long " + sp + " (const long -1))");
    dc.line("(return)");
  };
  auto emit_dispatch_base = [&](Region *r) {
    Ctx &dc = r->parent != nullptr ? *r->parent->ctx : oc;
    terminate(r->parent);
    auto go = [&](std::size_t pc) {
      if (host != nullptr) return host_go(pc);
      // a retry (base_exit_ok): the body's first pc is the entry of its region, before the protect call
      if (two && pc == two_pcs.rb && r == &reg2) return std::string("\"p") + std::to_string(pc) + "\"";
      return lbl(pc);
    };
    dc.body << "  (label " << r->dispatch << ")\n";
    const std::string sp = dc.fresh(), st = dc.fresh(), back = dc.fresh(), fell = dc.fresh();
    dc.line("(let " + sp + " (ptr unsigned_char) (offset $\"rdata\" 0))");
    dc.line("(let " + st + " long (load long " + sp + "))");
    dc.line("(let " + back + " bool (eq long " + st + " (const long 1)))");
    {
      // A region leaves with status 2 (a return) or 3 (a break) when it held a pending exit (the region's epilogue, and
      // the value and home are in retval and rethome). Without an ensure clause the exit goes on at once; with one, it is
      // held (retpend 2 or 3) while the clause runs, and the clause's RAISEIF puts it back (emit_pending_exit).
      const std::string h2 = dc.fresh(), h3 = dc.fresh();
      dc.line("(let " + h2 + " bool (eq long " + st + " (const long 2)))");
      dc.line("(let " + h3 + " bool (eq long " + st + " (const long 3)))");
      if (ensure) {
        const std::string rp = dc.fresh();
        dc.line("(let " + rp + " (ptr unsigned_char) (offset $\"retpend\" 0))");
        dc.line("(if " + back + " (then (store long " + rp + " (const long 1)) (goto " + go(ens) + ")))");
        dc.line("(if " + h2 + " (then (store long " + rp + " (const long 2)) (goto " + go(ens) + ")))");
        dc.line("(if " + h3 + " (then (store long " + rp + " (const long 3)) (goto " + go(ens) + ")))");
      } else {
        dc.line("(if " + back + " (then (return)))");
        dc.line("(if " + h2 + " (then (eval (call void &\"mrbbc_unwind_release\" (const long 2) $\"retval\" $\"rethome\"))");
        dc.line("  (return)))");
        dc.line("(if " + h3 + " (then (eval (call void &\"mrbbc_unwind_release\" (const long 3) $\"retval\" $\"rethome\"))");
        dc.line("  (return)))");
      }
    }
    dc.line("(let " + fell + " bool (eq long " + st + " (const long -1)))");
    dc.line("(if " + fell + " (then (goto " + go(r->end) + ")))");
    for (std::size_t k : r->exits) {
      if (k == r->end) continue;
      const std::string hit = dc.fresh();
      dc.line("(let " + hit + " bool (eq long " + st + " (const long " + std::to_string(k + 2) + ")))");
      if (pend_targets.count(k) != 0) {
        const std::string rp = dc.fresh();
        dc.line("(let " + rp + " (ptr unsigned_char) (offset $\"retpend\" 0))");
        dc.line("(if " + hit + " (then (store long " + rp + " (const long " + std::to_string(k + 2) + ")) (goto " + go(ens) + ")))");
        continue;
      }
      dc.line("(if " + hit + " (then (goto " + go(k) + ")))");
    }
    dc.line("(goto " + go(r->end) + ")");
  };
  if (nest || mixed) {
    // nested mode: a region's dispatch is in its parent's function. The deepest regions go first: a dispatch can add an exit
    // to its parent, whose trampolines are written last.
    auto emit_dispatch_nested = [&](Region &r) {
      Region *par = r.parent;
      Ctx &dc = par != nullptr ? *par->ctx : oc;
      terminate(par);
      // the label of a target pc, valid in the parent's function: its own code, a nested region's entry, or an exit
      auto go = [&](std::size_t pc) -> std::string {
        Region *t = region_at(pc);
        if (t == par) return lbl(pc);
        if (t != nullptr && t->parent == par && pc == t->begin) return std::string("\"p") + std::to_string(pc) + "\"";
        for (const Region *x : regions) {
          if (x->begin == pc && x->parent == par) return std::string("\"p") + std::to_string(pc) + "\"";
        }
        if (par == nullptr) throw Refused("refused: a nested region's exit to pc " + std::to_string(pc) + " is not lowered yet");
        if (par->rec.empty() && !base_exit_ok(par, pc)) {
          throw Refused("refused: a jump out of an ensure-protected body (to pc " + std::to_string(pc) + ")");
        }
        par->exits.insert(pc);
        return std::string("\"x") + std::to_string(pc) + "\"";
      };
      dc.body << "  (label " << r.dispatch << ")\n";
      if (r.ens) {
        // several_ensures: every exit of the body runs the clause first, its status kept in the record (the fall-out, -1, and
        // an exit to the clause itself are none), and the clause's RAISEIF takes it here (emit_ensure_resume's labels)
        dc.line("(goto " + go(r.end) + ")");
        dc.body << "  (label \"eq" << r.tag << "\")\n";
      }
      const std::string sp = dc.fresh(), st = dc.fresh(), back = dc.fresh();
      dc.line("(let " + sp + " (ptr unsigned_char) (offset $\"" + r.rec + "\" 0))");
      dc.line("(let " + st + " long (load long " + sp + "))");
      dc.line("(let " + back + " bool (eq long " + st + " (const long 1)))");
      if (par == nullptr) {
        dc.line("(if " + back + " (then (return)))");
      } else {
        // a return out of the nested region is a return out of its parent: its status is 1 (the region's epilogue keeps it)
        const std::string pp = dc.fresh();
        dc.line("(let " + pp + " (ptr unsigned_char) (offset " + kData + " 0))");
        dc.line("(if " + back + " (then (store long " + pp + " (const long 1)) (return)))");
      }
      {
        // A pending return (2) or break (3) that the region held (its epilogue's mrbbc_unwind_hold, with the value and home in
        // the words 72 and 80 of its record) goes back into the global state, and this function leaves with it: the parent
        // holds it again in its own epilogue, and a block's function leaves with it for its caller (the single-region dispatch).
        const std::string h2 = dc.fresh(), h3 = dc.fresh();
        std::string val = "$\"retval\"", home = "$\"rethome\"";
        if (par != nullptr) {
          const std::string qv = dc.fresh(), qh = dc.fresh(), vv = dc.fresh(), hv = dc.fresh();
          dc.line("(let " + qv + " (ptr (ptr unsigned_char)) (offset " + kData + " 72))");
          dc.line("(let " + vv + " (ptr unsigned_char) (load (ptr unsigned_char) " + qv + "))");
          dc.line("(let " + qh + " (ptr (ptr unsigned_char)) (offset " + kData + " 80))");
          dc.line("(let " + hv + " (ptr unsigned_char) (load (ptr unsigned_char) " + qh + "))");
          val = vv;
          home = hv;
        }
        dc.line("(let " + h2 + " bool (eq long " + st + " (const long 2)))");
        dc.line("(let " + h3 + " bool (eq long " + st + " (const long 3)))");
        dc.line("(if " + h2 + " (then (eval (call void &\"mrbbc_unwind_release\" (const long 2) " + val + " " + home + "))");
        dc.line("  (return)))");
        dc.line("(if " + h3 + " (then (eval (call void &\"mrbbc_unwind_release\" (const long 3) " + val + " " + home + "))");
        dc.line("  (return)))");
      }
      const std::string fell = dc.fresh();
      const std::string after = r.ens ? "\"ec" + r.tag + "\"" : go(r.end);
      dc.line("(let " + fell + " bool (eq long " + st + " (const long -1)))");
      dc.line("(if " + fell + " (then (goto " + after + ")))");
      for (std::size_t k : r.exits) {
        if (k == r.end) continue;
        const std::string hit = dc.fresh();
        dc.line("(let " + hit + " bool (eq long " + st + " (const long " + std::to_string(k + 2) + ")))");
        dc.line("(if " + hit + " (then (goto " + go(k) + ")))");
      }
      dc.line("(goto " + after + ")");
    };
    std::vector<Region *> order;
    for (Region *r : regions) {
      // nested mode's regions (in mixed mode, the extra ones), and with a host the base regions, its children
      if (!r->rec.empty() || host != nullptr) order.push_back(r);
    }
    std::stable_sort(order.begin(), order.end(), [](const Region *a, const Region *b) { return a->depth > b->depth; });
    for (Region *r : order) {
      if (r->rec.empty()) emit_dispatch_base(r);
      else emit_dispatch_nested(*r);
    }
    for (Region *r : regions) finish_region(*r);
  }
  if (host == nullptr) {
    for (Region *r : nest ? std::vector<Region *>() : base_regions) emit_dispatch_base(r);
  }
  if (g_report != nullptr) return;

  const std::size_t frame_values = static_cast<std::size_t>(frame_regs) + slot_values(c);
  close_unwind_exit(c);
  std::string body = rc_overwrites(c, expand_copies(c, root_frame(c, frame_regs, c.body.text(), "", rescue || nest, two ? "rsave" : mixed ? "nerr" : "rerr")));
  if (err_slot) {
    for (const char *call : {"mrbbc_error_roots", "mrbbc_protect", "mrbbc_rescue_class", "mrbbc_reraise"}) {
      const std::string from = std::string("&\"") + call + "\"", to = std::string("&\"") + call + "_p\"";
      for (std::size_t at = body.find(from); at != std::string::npos; at = body.find(from, at + to.size())) body.replace(at, from.size(), to);
    }
  }
  IrText fn;
  fn << "(function \"" << fname << "\" (ret " << (kind == Kind::Method ? "int" : "void") << ") (params (param %0 \"ret\" (ptr (struct \"MV\")))";
  if (kind == Kind::Method) {
    fn << kMethodParams;
  } else if (kind == Kind::Class) {
    fn << " (param %1 \"argv\" (ptr (struct \"MV\"))) (param %2 \"blk\" (ptr (struct \"MV\")))";
  } else if (kind == Kind::Block) {
    fn << " (param %1 \"argv\" (ptr (struct \"MV\"))) (param %2 \"argc\" long) (param %3 \"frame\" (ptr (struct \"MV\")))"
       << " (param %4 \"home\" (ptr (struct \"MV\"))) (param %5 \"disp\" (ptr (struct \"MV\")))";
  }
  fn << ")\n";
  if (!c.heap && !c.frame_in_gcf) fn << "  (slot \"frame\" (struct \"MV\") " << kV() * frame_values << " " << kAlign() << ")\n";
  fn << gc_frame_slot(c.frame_in_gcf ? kV() * frame_values : 0, frame_needs_tail(body));
  for (const auto &s : c.raw_slots) fn << "  (slot \"" << s.first << "\" (struct \"MV\") " << s.second << " 8)\n";
  if (rescue) {
    // the record mrbbc_protect's region reads and writes (96 bytes: status, the frame, ret, argv, then the kind's words: blk,
    // argc, kw for a method; argc, frame, home, disp and the addresses of retval and rethome for a block) and the error
    // mrbbc_protect records (MrbbcCallError, 96 + 256 bytes and one value); rsave keeps the body's error while the rescue clause runs
    fn << "  (slot \"rdata\" (struct \"MV\") " << rec_size << " 8)\n";
    fn << "  (slot \"rerr\" (struct \"MV\") " << (err_slot ? static_cast<std::size_t>(g_pointer_bytes) : g_call_error_bytes + kV()) << " 8)\n";
    if (ensure) fn << "  (slot \"retpend\" (struct \"MV\") 8 8)\n";
    if (two) fn << "  (slot \"rsave\" (struct \"MV\") " << g_call_error_bytes + kV() << " 8)\n";
    fn << "  (slot \"rethome\" (struct \"MV\") 8 8)\n";
  }
  if (nest) {
    fn << "  (slot \"rerr\" (struct \"MV\") " << g_call_error_bytes + kV() << " 8)\n";
    fn << "  (slot \"rethome\" (struct \"MV\") 8 8)\n";
  }
  if (mixed && !two) fn << "  (slot \"nerr\" (struct \"MV\") " << g_call_error_bytes + kV() << " 8)\n";
  if (nest || mixed) {
    for (const Region *ch : regions) {
      if (ch->parent == nullptr && !ch->rec.empty()) fn << "  (slot \"" << ch->rec << "\" (struct \"MV\") " << (carriers.count(ch) != 0 ? carrier_size : rec_size) << " 8)\n";
      if (ch->parent == nullptr && ch->ens) fn << "  (slot \"esave_" << ch->tag << "\" (struct \"MV\") " << g_call_error_bytes + kV() << " 8)\n";
    }
  }
  if (kind == Kind::Method) fn << kMethodCount;
  if (own_frame && !c.heap && !c.frame_in_gcf && regions.empty()) fn << "  (own \"frame\")\n";
  // No return is pending in a call that never enters the ensure's region (`if block_given?` around the begin): the trailing
  // RETURN reads retpend there too, and the region's entry, which clears it, has not run.
  if (rescue && ensure) fn << "  (store long $\"retpend\" (const long 0))\n";
  fn << body << ")\n";
  sh.functions += fn.text();

  for (Region *r : regions) {
    // The region's function: the record's words (the frame pointer at 16, ret at 24, argv at 32, blk at 40, argc at 48,
    // kw at 56) become %0..%4 and the frame's registers, then the region's code runs with its own GC record and slots.
    Ctx &rc = *r->ctx;
    IrText pre;
    const std::string fpv = rc.fresh();  // this region function's register frame, named in its own context
    const std::string fpp = rc.fresh();
    pre << "  (let " << fpp << " (ptr (ptr unsigned_char)) (offset " << kData << " 16))\n";
    pre << "  (let " << fpv << " (ptr unsigned_char) (load (ptr unsigned_char) " << fpp << "))\n";
    auto word = [&](std::size_t off, const std::string &name, const std::string &ty) {
      const std::string q = rc.fresh();
      pre << "  (let " << q << " (ptr " << ty << ") (offset " << kData << " " << off << "))\n";
      pre << "  (let " << name << " " << ty << " (load " << ty << " " << q << "))\n";
    };
    word(24, "%0", "(ptr (struct \"MV\"))");
    word(32, "%1", "(ptr (struct \"MV\"))");
    if (kind == Kind::Block) {
      // a block: argc, the creator's frame, the home and the disp (emit_protect)
      word(40, "%2", "long");
      word(48, "%3", "(ptr (struct \"MV\"))");
      word(56, "%4", "(ptr (struct \"MV\"))");
      word(64, "%5", "(ptr (struct \"MV\"))");
    } else if (kind == Kind::Class || kind == Kind::Main) {
      // a class body: blk, and the address of the body's visibility slot; the main program: ret, and the same address
      word(40, "%2", "(ptr (struct \"MV\"))");
      word(48, "%3", "(ptr unsigned_char)");
    } else {
      word(40, "%2", "(ptr (struct \"MV\"))");
      word(48, "%3", "long");
      word(56, "%4", "long");
    }
    if (nest || mixed) {
      pre << "  (let " << r->errp << " (ptr unsigned_char) (load (ptr unsigned_char) (offset " << kData << " " << errw << ")))\n";
    }
    for (unsigned i = 0; i < frame_regs; ++i) {
      pre << "  (let %" << (kFirstReg + static_cast<int>(i)) << " (ptr unsigned_char) (offset " << fpv << " " << kV() * i
          << "))\n";
    }
    const std::size_t region_values = slot_values(rc);
    IrText rfn;
    rfn << "(function \"" << r->fn << "\" (ret void) (params (param " << kData << " \"data\" (ptr unsigned_char)))\n";
    rfn << "  (slot \"frame\" (struct \"MV\") " << kV() * std::max<std::size_t>(region_values, 1) << " " << kAlign() << ")\n";
    rfn << "  (slot \"gcf\" (struct \"MV\") @@GCF@@ " << g_pointer_bytes << ")\n";
    // (a site's record in this region's code, pblk_block; a region's calls take the fast code of methods that write too:
    // an undo log of its own, fe_wrap's felog; and a call of the region that passes Float arguments unboxed gives them
    // in a slot of the region's function, spec_farg_call)
    for (const auto &rs : rc.raw_slots) rfn << "  (slot \"" << rs.first << "\" (struct \"MV\") " << rs.second << " 8)\n";
    if (nest || mixed) {
      for (const Region *ch : regions) {
        if (ch->parent == r && !ch->rec.empty()) rfn << "  (slot \"" << ch->rec << "\" (struct \"MV\") " << (carriers.count(ch) != 0 ? carrier_size : rec_size) << " 8)\n";
        if (ch->parent == r && ch->ens) rfn << "  (slot \"esave_" << ch->tag << "\" (struct \"MV\") " << g_call_error_bytes + kV() << " 8)\n";
      }
    }
    rfn << pre.str();
    // the body's `$"frame"` is the function's register frame (fpv, see above); the region's own slot named frame is its roots
    close_unwind_exit(rc, true);
    std::string rbody = rc.body.str();
    const std::string frame_tok = "$\"frame\"";
    for (std::size_t at = rbody.find(frame_tok); at != std::string::npos; at = rbody.find(frame_tok, at + fpv.size())) {
      rbody.replace(at, frame_tok.size(), fpv);
    }
    if (two && r == &reg2) {
      // the rescue clause's region: rsave is the outer function's (word errw of the record, emit_protect)
      const std::string sv = rc.fresh(), rsave_tok = "$\"rsave\"";
      rfn << "  (let " << sv << " (ptr unsigned_char) (load (ptr unsigned_char) (offset " << kData << " 8)))\n";
      for (std::size_t at = rbody.find(rsave_tok); at != std::string::npos; at = rbody.find(rsave_tok, at + 1)) {
        rbody.replace(at, rsave_tok.size(), sv);
      }
    }
    if (kind == Kind::Class || kind == Kind::Main || block_vis) {
      // a class body's (or the main program's) visibility slot is the outer function's (word 48 of the record, %3), and a
      // block's too (word 120)
      const std::string vis_tok = "$\"visibility\"", slot = block_vis ? rc.fresh() : std::string("%3");
      if (block_vis) rfn << "  (let " << slot << " (ptr unsigned_char) (load (ptr unsigned_char) (offset " << kData << " 120)))\n";
      for (std::size_t at = rbody.find(vis_tok); at != std::string::npos; at = rbody.find(vis_tok, at + slot.size())) {
        rbody.replace(at, vis_tok.size(), slot);
      }
    }
    if (nest || mixed) {
      // the error record of nested mode's regions (ntok: rerr, or mixed mode's nerr or rsave) is the record's errp
      for (std::size_t at = rbody.find(ntok); at != std::string::npos; at = rbody.find(ntok, at + r->errp.size())) {
        rbody.replace(at, ntok.size(), r->errp);
      }
    }
    if (carriers.count(r) != 0) {
      // the ensure's host and the regions around it: the function's records are words of the record (emit_protect_nested)
      for (const auto &[tok, off] : std::vector<std::pair<std::string, int>>{
               {"$\"retval\"", 72}, {"$\"rethome\"", 80}, {"$\"retpend\"", 96}, {"$\"rdata\"", 104}, {"$\"rerr\"", 112}}) {
        const std::string v = rc.fresh();
        rfn << "  (let " << v << " (ptr unsigned_char) (load (ptr unsigned_char) (offset " << kData << " " << off << ")))\n";
        for (std::size_t at = rbody.find(tok); at != std::string::npos; at = rbody.find(tok, at + v.size())) {
          rbody.replace(at, tok.size(), v);
        }
      }
    }
    const std::string rframe = rc_overwrites(rc, expand_copies(rc, root_frame(rc, 0, rbody, kData)));
    rfn << rframe << ")\n";
    {
      std::string rtext = rfn.str();
      const std::string gcf_token = "@@GCF@@";
      rtext.replace(rtext.find(gcf_token), gcf_token.size(), std::to_string(gc_frame_words(frame_needs_tail(rframe)) * g_pointer_bytes));
      rfn.str("");
      rfn << rtext;
    }
    sh.functions += rfn.text();
  }
}

// The function of an accessor (Shared::accessors), with a method's parameters: the reader gives self's instance variable
// (nil when it is not set) and the writer sets it to its argument and gives that. The call's count was checked by the
// lookup (mrbbc_def_in's 0 or 1), and the values are in the caller's frame, so the accessor needs no frame of its own.
void lower_accessor(Shared &sh, int id) {
  const auto &acc = sh.accessors.at(id);
  const long fslot = ivar_flat_slot_accessor(sh, id);
  if (fslot >= 0) {
    const std::string j = "(const int " + std::to_string(fslot) + ")";
    IrText fn;
    fn << "(function \"mrb_m" << id << "\" (ret int) (params (param %0 \"ret\" (ptr (struct \"MV\")))"
       << kMethodParams << ")\n";
    if (acc.second) {
      fn << "  (eval (call void &\"mrbbc_method_frame\" (const long 0)))\n"
         << "  (let %6 (ptr unsigned_char) (offset %1 " << kV() << "))\n"
         << "  (eval (call void &\"mrbbc_setiv_f\" %1 %6 " << j << "))\n";
      if (!g_rc_counts && (kV() == 4 || kV() == 8)) {
        const std::string ty = kV() == 4 ? "int" : "long";
        fn << "  (let %7 " << ty << " (load " << ty << " %6))\n"
           << "  (store " << ty << " %0 %7)\n"
           << "  (return (const int 0)))\n";
      } else {
        fn << "  (copy " << vsize() << " %0 %6)\n"
           << "  (return (const int 0)))\n";
      }
    } else {
      fn << "  (eval (call void &\"mrbbc_getiv_f\" %0 %1 " << j << "))\n"
         << "  (return (const int 0)))\n";
    }
    sh.functions += fn.text();
    return;
  }
  const std::string ivar = sym_iv_arg(sh, acc.first);
  long slot = accessor_slot(sh, id);  // (--ivar-slot-hints: mrbbc_getiv_s and mrbbc_setiv_s check the receiver's layout)
  if (slot < 0 && g_no_ic && g_accessor_slot_hints) slot = module_slot_hint(sh, module_of_accessor(sh, id), acc.first);  // IVAR_MODULE
  const std::string hint = slot >= 0 ? " (const int " + std::to_string(slot) + ")" : std::string();
  IrText fn;
  fn << "(function \"mrb_m" << id << "\" (ret int) (params (param %0 \"ret\" (ptr (struct \"MV\")))"
     << kMethodParams << ")\n";
  const std::string whole = attr_fn(sh, id);
  if (!whole.empty()) {
    fn << "  (let %6 int (call int &\"" << whole << "\" %0 %1 " << ivar << "))\n  (return %6))\n";
    sh.functions += fn.text();
    return;
  }
  fn << "  (eval (call void &\"mrbbc_method_frame\" (const long 0)))\n";
  if (acc.second) {
    const std::string setter = slot >= 0 ? std::string("mrbbc_setiv_s") : sym_iv_fn(sh, acc.first, "mrbbc_setiv");
    fn << "  (let %6 (ptr unsigned_char) (offset %1 " << kV() << "))\n"
       << "  (eval (call void &\"" << setter << "\" %1 " << ivar << " %6" << hint << "))\n";
    if (!g_rc_counts && (kV() == 4 || kV() == 8)) {
      const std::string ty = kV() == 4 ? "int" : "long";
      fn << "  (let %7 " << ty << " (load " << ty << " %6))\n"
         << "  (store " << ty << " %0 %7)\n"
         << "  (return (const int 0)))\n";
      sh.functions += fn.text();
      return;
    }
  }
  const std::string getter = slot >= 0 ? std::string("mrbbc_getiv_s") : sym_iv_fn(sh, acc.first, "mrbbc_getiv");
  fn << "  (eval (call void &\"" << getter << "\" %0 %1 " << ivar << hint << "))\n"
     << "  (return (const int 0)))\n";
  sh.functions += fn.text();
}

// The function of the run-time reader or writer (Shared::dyn_reader, dyn_writer), with a method's parameters: the lookup that
// chose it gave the runtime the accessor's instance variable, which mrbbc_dyn_attr_call reads or sets (see lower_accessor).
void lower_dyn_accessor(Shared &sh, int id, bool writer) {
  IrText fn;
  fn << "(function \"mrb_m" << id << "\" (ret int) (params (param %0 \"ret\" (ptr (struct \"MV\")))"
     << kMethodParams << ")\n";
  fn << "  (eval (call void &\"mrbbc_method_frame\" (const long 0)))\n";
  fn << "  (eval (call void &\"mrbbc_dyn_attr_call\" %0 %1 (const int " << (writer ? 1 : 0) << ")))\n"
     << "  (return (const int 0)))\n";
  sh.functions += fn.text();
}

// The function of the define_method body (Shared::dm_id), with a method's parameters: the lookup that chose it gave the runtime
// the block of the method, which mrbbc_dm_call runs with the receiver as self (see mrbbc_define_method).
void lower_dm_body(Shared &sh, int id) {
  IrText fn;
  fn << "(function \"mrb_m" << id << "\" (ret int) (params (param %0 \"ret\" (ptr (struct \"MV\")))"
     << kMethodParams << ")\n";
  fn << "  (eval (call void &\"mrbbc_method_frame\" (const long 0)))\n";
  fn << kMethodCount << "  (eval (call void &\"mrbbc_dm_call\" %0 %1 %2 %3 %4))\n" << kMethodFlag;
  sh.functions += fn.text();
}

// The embedding owns the argument vector, nil block and protected runtime scope.
void emit_entry_points(Shared &sh, const LowerOptions &options) {
  std::set<std::string> symbols;
  for (const std::string &entry : options.entry_points) {
    const auto separator = entry.find('#');
    if (separator == std::string::npos)
      throw Refused("refused: expected Owner#method for entry point '" + entry + "'");
    const std::string owner = entry.substr(0, separator);
    const auto slash = entry.find('/', separator + 1);
    const std::string name = entry.substr(separator + 1, slash - separator - 1);
    if (!attr_ident(owner) || !attr_ident(name))
      throw Refused("refused: expected Owner#method for entry point '" + entry + "'");
    const std::string symbol = "mrbbc_entry_" + owner + "_" + name;
    if (!symbols.insert(symbol).second)
      throw Refused("refused: duplicate entry point symbol '" + symbol + "'");
    int target = -1;
    for (const mrb::Irep *body : sh.instance_defs) {
      const auto scope = sh.lexical.find(body);
      if (sh.method_names.at(body) != name || scope == sh.lexical.end() || scope->second != owner ||
          sh.pruned.count(body) != 0)
        continue;
      if (target != -1) throw Refused("refused: ambiguous entry point '" + entry + "'");
      target = sh.method_ids.at(body);
    }
    if (target == -1) throw Refused("refused: missing entry point '" + entry + "'");
    const Params params = params_of(*method_body(sh, target));
    if (!fast_params(params))
      throw Refused("refused: entry point '" + entry + "' needs fixed required arguments");
    if (slash != std::string::npos && entry.substr(slash + 1) != std::to_string(params.req))
      throw Refused("refused: entry point '" + entry + "' has " + std::to_string(params.req) + " arguments");
    const std::string argc = "(const long " + std::to_string(params.req) + ")";
    IrText out;
    out << "(function \"" << symbol << "\" (ret void)"
        << " (params (param %0 \"ret\" (ptr (struct \"MV\"))) (param %1 \"argv\" (ptr (struct \"MV\")))"
        << " (param %2 \"blk\" (ptr (struct \"MV\"))))\n"
        << "  " << alias_owner_clear_ir() << "\n"
        << "  " << method_call(sh, target, "%1", "%0 %1 %2 " + argc + " (const long 0)")
        << "\n  (return))\n";
    sh.functions += out.text();
  }
}

// An explicit native i64 boundary, plus the vector thunk consumed by the shared boxed-call adapter.
// The Ruby body retains its existing MV ABI and dynamic definition lookup; no speculative type inference is implied.
void emit_i64_exports(Shared &sh, const LowerOptions &options) {
  std::set<std::string> seen;
  for (const std::string &name : options.i64_exports) {
    const auto letter = [](char ch) { return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_'; };
    bool valid = !name.empty() && letter(name[0]);
    for (char ch : name) valid = valid && (letter(ch) || (ch >= '0' && ch <= '9'));
    if (!valid || !seen.insert(name).second) throw Refused("refused: invalid or duplicate i64 export '" + name + "'");
    auto found = sh.top_methods.find(name);
    if (found == sh.top_methods.end()) throw Refused("refused: i64 export '" + name + "' is not a top-level method");
    const long arity = params_of(*found->second.front()).req;
    for (const mrb::Irep *body : found->second) {
      const Params p = params_of(*body);
      if (!fast_params(p) || p.req != arity)
        throw Refused("refused: i64 export '" + name + "' needs a fixed required-argument signature");
    }
    IrText out;
    out << "(function \"mrbbc_i64_" << name << "\" (ret long_long) (params";
    for (long i = 0; i < arity; i++) out << " (param %" << i << " \"a" << i << "\" long_long)";
    out << ")\n  (slot \"boxed\" (struct \"MV\") " << (arity + 3) * kV() << " " << kAlign() << ")\n"
        << gc_frame_slot(0, false);
    long next = arity;
    auto fresh = [&]() { return "%" + std::to_string(next++); };
    const std::string blk = fresh(), ret = fresh();
    out << "  (let " << blk << " (ptr unsigned_char) (offset $\"boxed\" " << (arity + 1) * kV() << "))\n"
        << "  (let " << ret << " (ptr unsigned_char) (offset $\"boxed\" " << (arity + 2) * kV() << "))\n"
        << "  (eval (call void &\"mrbbc_gc_enter\" $\"gcf\" $\"boxed\" (const long " << arity + 3 << ")))\n";
    for (long i = 0; i < arity; i++) {
      const std::string arg = fresh();
      out << "  (let " << arg << " (ptr unsigned_char) (offset $\"boxed\" " << (i + 1) * kV() << "))\n"
          << "  (eval (call void &\"mrbbc_int_new\" " << arg << " %" << i << "))\n";
    }
    const std::string id = fresh(), result = fresh();
    out << "  (let " << id << " int (call int &\"mrbbc_find\" $\"boxed\" @\"" << symbol_data(sh, name)
        << "\" (const long " << arity << ") (const long 0)))\n"
        << "  (eval (call void &\"mrbbc_user_call\" " << id << " " << ret << " $\"boxed\" " << blk
        << " (const long " << arity << ")))\n"
        << "  (let " << result << " long_long (call long_long &\"mrbbc_int_require\" " << ret << "))\n"
        << "  (eval (call void &\"mrbbc_gc_leave\" $\"gcf\"))\n  (return " << result << "))\n";
    out << "(function \"mrbbc_i64v_" << name << "\" (ret long_long)"
        << " (params (param %0 \"closure\" (ptr void)) (param %1 \"args\" (ptr long_long)))\n";
    std::vector<std::string> args;
    next = 2;
    for (long i = 0; i < arity; i++) {
      const std::string ptr = fresh(), arg = fresh();
      out << "  (let " << ptr << " (ptr long_long) (offset %1 " << i * 8 << "))\n"
          << "  (let " << arg << " long_long (load long_long " << ptr << "))\n";
      args.push_back(arg);
    }
    const std::string value = fresh();
    out << "  (let " << value << " long_long (call long_long &\"mrbbc_i64_" << name << "\"";
    for (const std::string &arg : args) out << " " << arg;
    out << "))\n  (return " << value << "))\n";
    sh.functions += out.text();
  }
}

// The parameter list of a block or a method body, for Proc#arity, parameters and lambda? and Method#arity and parameters
// (mrbbc_proc_query): "L" (a lambda's or a method's), "P" (a proc's) or "U" (a form it does not describe: `&nil`), then
// " kind" or " kind:name" per parameter in order, the kinds and names of CRuby's Method#parameters (req, opt, rest, keyreq,
// key, keyrest, nokey, block; a destructured parameter has no name). The keywords are the body's KARGs in order, a keyword
// without a KEY_P test of its name being required.
std::string param_shape(const mrb::Irep *body, bool lambda) {
  if (body == nullptr) return "U";
  std::string out = lambda ? "L" : "P";
  Params p;
  if (!body_params(*body, p)) {
    // no ENTER: a block with no parameters (one with any has an ENTER first)
    for (const mrb::Insn &in : decode_lowered(*body)) {
      if (in.op == mrb::OP_ENTER) return "U";
    }
    return out;
  }
  if (p.noblock) return "U";
  auto name_of = [&](long reg) -> std::string {
    const std::size_t i = static_cast<std::size_t>(reg - 1);
    if (i >= body->lv.size() || body->lv[i].empty()) return "";
    const std::string &s = body->lv[i];
    for (char ch : s) {
      if (ch == ' ' || ch == '\n' || ch == ':') return "";
    }
    return ":" + s;
  };
  long reg = 1;
  for (long i = 0; i < p.req; ++i) out += " req" + name_of(reg++);
  for (long i = 0; i < p.opt; ++i) out += " opt" + name_of(reg++);
  if (p.rest != 0) {
    // (the rest that `|a,|` stands for is no parameter)
    const std::string nm = name_of(reg++);
    if (nm != ":,") out += " rest" + nm;
  }
  for (long i = 0; i < p.post; ++i) out += " req" + name_of(reg++);
  if (p.kd != 0) {
    std::set<std::string> optional;
    std::vector<std::pair<std::uint32_t, std::string>> kargs;
    for (const mrb::Insn &in : decode_lowered(*body)) {
      if (in.op == mrb::OP_KEY_P) optional.insert(sym_at(*body, in.args[1], in.pc));
      if (in.op == mrb::OP_KARG) kargs.emplace_back(in.args[0], sym_at(*body, in.args[1], in.pc));
    }
    // the required keywords first, then the optional ones (CRuby's order)
    for (const auto &ka : kargs) {
      if (optional.count(ka.second) == 0) out += " keyreq:" + ka.second;
    }
    for (const auto &ka : kargs) {
      if (optional.count(ka.second) != 0) out += " key:" + ka.second;
    }
    if (nokey_body(*body)) {
      out += " nokey";
    } else if (p.kdict) {
      const std::string nm = name_of(reg);
      out += " keyrest" + (nm.empty() ? std::string(":**") : nm);
    }
  }
  if (p.blk) {
    // the block's register, or the local a MOVE copies it to (where keyword parameters come between)
    std::string nm = name_of(p.block_slot());
    for (const mrb::Insn &in : decode_lowered(*body)) {
      if (!nm.empty()) break;
      if (in.op == mrb::OP_MOVE && in.args[1] == static_cast<std::uint32_t>(p.block_slot())) nm = name_of(in.args[0]);
    }
    out += " block" + (nm.empty() ? std::string(":&") : nm);
  }
  return out;
}

// A parameter-list data item (shape_line in mrbrt.c): the count of numbers and the index of each number's line among the
// distinct lines, as little-endian 32-bit words (a large program has more than 65535 methods and blocks), then the distinct
// lines, each ended by a newline.
std::string shape_table(const std::vector<std::string> &lines) {
  std::map<std::string, unsigned> index;
  std::string head, text;
  auto u32 = [&](std::size_t v) {
    for (int shift = 0; shift < 32; shift += 8) head += static_cast<char>((v >> shift) & 0xff);
  };
  u32(lines.size());
  for (const std::string &l : lines) {
    const unsigned next = static_cast<unsigned>(index.size());
    const auto [it, added] = index.emplace(l, next);
    if (added) text += l + "\n";
    u32(it->second);
  }
  return head + text;
}

// The data items of the parameter lists (param_shape, shape_table): mrbbc_blk_shapes, a line per block by its number, and
// mrbbc_meth_shapes, a line per method by its number (U for an accessor or a body the lowering makes itself).
void param_shapes_data(Shared &sh) {
  // a module's numbers start at its bases: the lines of the numbers below are another module's, unknown here (U)
  std::vector<std::string> blocks(static_cast<std::size_t>(g_block_base), "U"), methods(static_cast<std::size_t>(g_method_base), "U");
  for (const mrb::Irep *b : sh.blocks) {
    const bool lambda = sh.lambda_bodies.count(b) != 0 || kernel_lambda_body(sh, b);
    blocks.push_back(param_shape(b, lambda));
  }
  for (std::size_t m = 0; m < sh.methods.size(); ++m) {
    const int id = g_method_base + static_cast<int>(m);
    const bool special = id == sh.dm_id || id == sh.dyn_reader || id == sh.dyn_writer;
    methods.push_back(special ? std::string("U") : param_shape(sh.methods[m], true));
  }
  add_data(sh, "mrbbc_blk_shapes", shape_table(blocks));
  add_data(sh, "mrbbc_meth_shapes", shape_table(methods));
}

void collect_define_methods(Shared &sh) {
  // Resolve define_method sites whose name used a parameter of an enclosing method when all call sites passed literals.
  for (const auto &site : sh.dm_param_sites) {
    const auto mn = sh.method_names.find(site.method);
    if (mn == sh.method_names.end()) {
      sh.dm_names.emplace_back(site.cref, "*");
      continue;
    }
    const auto cal = sh.call_arg_literals.find({mn->second, site.param});
    if (cal == sh.call_arg_literals.end() || cal->second.any_non_literal || cal->second.literals.empty()) {
      sh.dm_names.emplace_back(site.cref, "*");
      continue;
    }
    for (const std::string &lit_val : cal->second.literals) {
      std::string expanded;
      const std::string esc = escape_pattern_stars(lit_val);
      for (char ch : site.pattern) {
        if (ch == '\x01') expanded += esc;
        else expanded += ch;
      }
      sh.dm_names.emplace_back(site.cref, std::move(expanded));
    }
  }
  // define_method and define_singleton_method of a program that defines no method of that name (Shared::dm_id): their literal
  // blocks are method bodies (a return leaves the block, as a lambda's does), and their literal names are names the program
  // defines (a self call or a receiver's call of one dispatches to the define_method body)
  std::set<std::string> names;
  for (const auto &cand : sh.dm_candidates) {
    const mrb::Irep *body = std::get<2>(cand);
    if (sh.defined.count(std::get<3>(cand)) != 0 || body == nullptr) continue;
    sh.dm_bodies.insert(body);
    sh.lambda_bodies.insert(body);
    sh.dm_sites[{std::get<0>(cand), std::get<1>(cand)}] = body;
  }
  for (const auto &nc : sh.dm_name_candidates) {
    if (sh.defined.count(nc.second) == 0) names.insert(nc.first);
  }
  for (const std::string &name : names) {
    sh.defined.insert(name);
    sh.in_class.insert(name);
  }
  // class_eval and the others (eval_block_site) of a program that defines no method of the name, on self or a program type
  for (const auto &cand : sh.eval_candidates) {
    if (sh.defined.count(cand.name) != 0) {
      // the program defines the name (CodeGenerator::MethodSet#class_eval): the call looks up the receiver's method first and the
      // builtin runs on a miss (eval_blk_dyn), so a block of a receiver known only at run time is a class block (its defs, alias
      // and undef act on the class that is its self) as the builtin runs it
      if (cand.receiver == "?" && !cand.needs_class_self && sh.dm_bodies.count(cand.block) == 0) sh.class_blocks.insert(cand.block);
      continue;
    }
    if (!cand.receiver.empty() && cand.receiver != "?" && sh.type_names.count(cand.receiver) == 0) continue;
    if (cand.needs_class_self && sh.class_blocks.count(cand.caller) == 0) continue;
    if (sh.class_blocks.count(cand.block) != 0 || sh.dm_bodies.count(cand.block) != 0) continue;
    sh.eval_sites[{cand.caller, cand.pc}] = cand.kind;
    sh.class_blocks.insert(cand.block);
  }
}
