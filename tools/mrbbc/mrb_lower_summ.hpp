// ARG_USE (docs/notes/mrbbc-pathb.md, "What a method does with an argument"): whether a String literal that is an argument, or
// the receiver, of a call may be the site's one frozen String. It may when the method only reads its bytes: any other use shows
// that the String is not a new one. Included by mrb_lower.cpp after mrb_lower_plans.hpp.

enum ArgUse : unsigned {
  kUseReads = 0,
  kUseKeeps = 1,    // stored in an object, a variable or a block's frame
  kUseReturns = 2,  // given back to the caller
  kUseOther = 4,    // changed, asked for its identity or its frozen state, or passed to code that is not known
};

// What the core's method of a name does, in the runtime's code. Each entry holds for a call with no block and no keywords,
// whatever the program's classes are; the caller asks that the method is the core's.
enum CoreUse : unsigned {
  kRecvStr = 1,  // on a String receiver: it only reads the receiver, and its value is another object
  kArgStr = 2,   // on a String receiver: it only reads its arguments, runs no code of the program with them, and gives none back
  kArgAry = 4,   // the same for an Array receiver
};
unsigned core_use(const std::string &name) {
  static const std::map<std::string, unsigned> uses = {
      // mrbbc_str_any, and the String methods of mrbbc_send1 (MRBBC_S_*): a found separator is a copy
      {"start_with?", kRecvStr | kArgStr}, {"end_with?", kRecvStr | kArgStr}, {"include?", kRecvStr | kArgStr},
      {"delete_prefix", kRecvStr | kArgStr}, {"delete_suffix", kRecvStr | kArgStr}, {"partition", kRecvStr | kArgStr},
      {"rpartition", kRecvStr | kArgStr}, {"casecmp", kRecvStr | kArgStr}, {"casecmp?", kRecvStr | kArgStr},
      // (a Regexp argument leaves the receiver in $~, so only the argument is free)
      {"index", kArgStr}, {"rindex", kArgStr}, {"split", kArgStr}, {"count", kArgStr}, {"delete", kArgStr},
      // Array#join copies the separator, Array#pack reads the template; the items' methods see neither. Array#index, count,
      // delete and include? call the items' == with the argument
      {"join", kArgAry}, {"pack", kArgAry},
      // numbers, Symbols, true and false, and new Strings and Arrays (MRBBC_M_*)
      {"b", kRecvStr}, {"size", kRecvStr}, {"length", kRecvStr}, {"bytesize", kRecvStr}, {"empty?", kRecvStr}, {"to_sym", kRecvStr},
      {"intern", kRecvStr}, {"bytes", kRecvStr}, {"chars", kRecvStr}, {"getbyte", kRecvStr}, {"ord", kRecvStr}, {"nil?", kRecvStr}};
  const auto it = uses.find(name);
  return it == uses.end() ? 0u : it->second;
}

// The program's bodies that a call of the name may run, or none when it may run anything else: a method of the core or of a
// gem, one that is made at run time, an accessor or method_missing.
std::vector<const mrb::Irep *> only_program_bodies(const Shared &sh, const std::string &name) {
  if (g_module_mode || g_chain_unknown_global || sh.basic_object || sh.direct_disabled || sh.dm_id >= 0 || sh.dm_dynamic || sh.dyn_names ||
      sh.dyn_reader >= 0 || sh.dyn_writer >= 0 || sh.singleton_alias_dyn || name.empty() || name.back() == '=' || mruby_builtin_name(name))
    return {};
  if (name == "call" || name == "new" || name == "respond_to_missing?" || name.rfind("initialize", 0) == 0) return {};
  for (const char *const n : {name.c_str(), "method_missing"}) {
    if (sh.native_names.count(n) != 0 || (sh.gems && !sh.gems->tokens(n).empty())) return {};
  }
  if (sh.defined.count("method_missing") != 0 || sh.direct_no_bind.count(name) != 0) return {};
  for (const auto &al : sh.aliases) {
    if (al.first == name || al.second == name) return {};
  }
  for (const auto &dm : sh.dm_names) {
    if (glob_match(dm.second, name)) return {};
  }
  for (const auto &dm : sh.dm_name_candidates) {
    if (dm.first == name) return {};
  }
  const auto named = sh.methods_named.find(name);
  if (named == sh.methods_named.end()) return {};
  std::vector<const mrb::Irep *> bodies;
  for (int m : named->second) {
    const mrb::Irep *body = m >= 0 && static_cast<std::size_t>(m) < sh.methods.size() && sh.accessors.count(m) == 0 ? sh.methods[m] : nullptr;
    if (body == nullptr) return {};
    bodies.push_back(body);
  }
  for (const auto &[body, mname] : sh.method_names) {
    if (mname == name && std::find(bodies.begin(), bodies.end(), body) == bodies.end()) return {};
  }
  return bodies;
}

// The use of argument t (1: the first) of n by the bodies. Parameters are solved together (Shared::arg_open), as one that is
// passed on has the use of the callee's.
unsigned param_use(Shared &sh, const std::vector<const mrb::Irep *> &bodies, unsigned n, unsigned t) {
  unsigned use = bodies.empty() ? kUseOther : kUseReads;
  for (const mrb::Irep *body : bodies) {
    Params p;
    if (!body_params(*body, p) || p.kd != 0 || p.kdict || static_cast<long>(n) < p.req + p.post ||
        static_cast<long>(t) > p.req + (p.post == 0 ? p.opt : 0))
      return kUseOther;
    const auto key = std::make_pair(body, t);
    if (const auto k = sh.arg_known.find(key); k != sh.arg_known.end()) use |= k->second;
    else use |= sh.arg_open[key];  // (kUseReads until the scan finds more)
  }
  return use;
}

// The use of argument t of n of the call `in` of the irep, which has no block, keywords or splat, by the program's methods.
unsigned call_use(Shared &sh, const mrb::Irep &irep, const mrb::Insn &in, unsigned n, unsigned t) {
  const std::string name = sym_at(irep, in.args.at(1), in.pc);
  return param_use(sh, only_program_bodies(sh, name), n, t);
}

// Whether a call of the name is the core's for every receiver: the program, its gems and its natives have none.
bool only_core(const Shared &sh, const std::string &name) {
  if (g_module_mode || sh.dm_dynamic || sh.dyn_names || sh.singleton_alias_dyn || !name_is_builtin_only(sh, name) ||
      sh.native_names.count(name) != 0 || (sh.gems && !sh.gems->tokens(name).empty()))
    return false;
  for (const auto &dm : sh.dm_names) {
    if (glob_match(dm.second, name)) return false;
  }
  for (const auto &dm : sh.dm_name_candidates) {
    if (dm.first == name) return false;
  }
  return true;
}

// What the body does with the String that its parameter r holds on entry: a walk over the paths with the set of registers that
// hold it. A register of a frame that a block reads or writes, a rescue, and an instruction that is not listed are kUseOther.
unsigned scan_param(Shared &sh, const mrb::Irep &body, unsigned r) {
  if (!body.catches.empty() || sh.pruned.count(&body) != 0) return kUseOther;
  const std::vector<mrb::Insn> &insns = decode_lowered(body);
  const std::size_t n = insns.size();
  std::set<unsigned> shared;  // the registers that a block of the body names
  std::vector<std::pair<const mrb::Irep *, unsigned>> todo;
  for (const mrb::Irep &k : body.reps) todo.push_back({&k, 0});
  while (!todo.empty()) {
    const auto [b, depth] = todo.back();
    todo.pop_back();
    for (const mrb::Insn &m : decode_lowered(*b)) {
      if ((m.op == mrb::OP_GETUPVAR || m.op == mrb::OP_SETUPVAR) && m.args.at(2) == depth) shared.insert(m.args.at(1));
      if (m.op == mrb::OP_ARGARY || m.op == mrb::OP_SUPER) return kUseOther;
      if (m.op == mrb::OP_SEND || m.op == mrb::OP_SEND0 || m.op == mrb::OP_SENDB || m.op == mrb::OP_SSEND || m.op == mrb::OP_SSEND0 ||
          m.op == mrb::OP_SSENDB) {
        const std::string name = sym_at(*b, m.args.at(1), m.pc);  // (a block's binding has the method's locals)
        if (name == "binding" || name == "eval" || name == "local_variables") return kUseOther;
      }
    }
    for (const mrb::Irep &k : b->reps) todo.push_back({&k, depth + 1});
  }
  std::map<std::size_t, std::size_t> at;
  for (std::size_t i = 0; i < n; ++i) at[insns[i].pc] = i;
  std::vector<std::set<unsigned>> in(n);
  std::vector<std::size_t> work;
  auto flow = [&](std::size_t to, const std::set<unsigned> &held) {
    if (to >= n || held.empty()) return;
    const std::size_t had = in[to].size();
    in[to].insert(held.begin(), held.end());
    if (in[to].size() != had) work.push_back(to);
  };
  auto jump = [&](const mrb::Insn &m, unsigned arg, const std::set<unsigned> &held) {
    const auto to = at.find(jump_target(m, s16(m.args.at(arg))));
    if (to != at.end()) flow(to->second, held);
  };
  flow(0, {r});
  while (!work.empty()) {
    const std::size_t i = work.back();
    work.pop_back();
    const mrb::Insn &m = insns[i];
    const auto &x = m.args;
    std::set<unsigned> held = in[i];
    for (unsigned h : held) {
      if (shared.count(h) != 0) return kUseOther;
    }
    auto has = [&](unsigned q) { return held.count(q) != 0; };
    switch (m.op) {
      case mrb::OP_ENTER:  // (to the jump of the count of optional parameters given)
        for (std::size_t j = i + 1; j < n; ++j) {
          flow(j, held);
          if (insns[j].op != mrb::OP_JMP) break;
        }
        continue;
      case mrb::OP_MOVE:
        if (has(x[1])) held.insert(x[0]);
        else held.erase(x[0]);
        break;
      case mrb::OP_JMP: jump(m, 0, held); continue;
      case mrb::OP_JMPIF: case mrb::OP_JMPNOT: case mrb::OP_JMPNIL: jump(m, 1, held); break;
      case mrb::OP_RETURN:
        if (has(x[0])) return kUseReturns;
        continue;
      case mrb::OP_RETSELF: case mrb::OP_RETNIL: case mrb::OP_RETTRUE: case mrb::OP_RETFALSE: continue;
      case mrb::OP_STRCAT:  // (its to_s is itself)
        if (has(x[0]) || (has(x[0] + 1) && !ary_operand_core(sh, "to_s"))) return kUseOther;
        break;
      case mrb::OP_ADD: case mrb::OP_EQ: {
        const char *const op = m.op == mrb::OP_ADD ? "+" : "==";
        if ((has(x[0]) && !ary_operand_core(sh, op)) || (has(x[0] + 1) && !only_core(sh, op))) return kUseOther;
        held.erase(x[0]);
        break;
      }
      case mrb::OP_GETIDX0:  // (a GETIDX may have a Regexp, which leaves the String in $~, and a Hash may show its key)
        if (has(x[1]) && !ary_operand_core(sh, "[]")) return kUseOther;
        held.erase(x[0]);
        break;
      case mrb::OP_SEND: case mrb::OP_SEND0: case mrb::OP_SSEND: case mrb::OP_SSEND0: {
        const bool self = m.op == mrb::OP_SSEND || m.op == mrb::OP_SSEND0;
        const unsigned c = m.op == mrb::OP_SEND0 || m.op == mrb::OP_SSEND0 ? 0 : x.at(2), a = x[0], argc = c & 15u;
        const std::string name = sym_at(body, x.at(1), m.pc);
        if (name == "binding" || name == "eval" || name == "local_variables") return kUseOther;
        const unsigned regs = (argc == 15 ? 1 : argc) + ((c >> 4) == 15 ? 1 : 2 * (c >> 4));
        for (unsigned t = self ? 1 : 0; t <= regs; ++t) {
          if (!has(a + t)) continue;
          if (argc == 15 || (c >> 4) != 0) return kUseOther;
          if (t == 0) {
            if (((core_use(name) & kRecvStr) == 0 && !(name == "!=" && ary_operand_core(sh, "=="))) || !ary_operand_core(sh, name)) return kUseOther;
          } else if (name == "===" && !self && argc == 1 && i >= 2 && insns[i - 1].op == mrb::OP_MOVE && insns[i - 1].args[0] == a + 1 &&
                     case_lit_kind(body, insns[i - 2]) != kCaseNone && insns[i - 2].args[0] == a && landing_pcs(body, insns).count(insns[i - 1].pc) == 0 &&
                     landing_pcs(body, insns).count(m.pc) == 0) {  // a `when` of a literal
            if (!case_eq_is_core(sh)) return kUseOther;
          } else if (name == "!=" && !self) {
            if (!only_core(sh, "!=") || !only_core(sh, "==")) return kUseOther;
          } else if ((name == "start_with?" || name == "end_with?") && !self) {  // (every class that has them only reads it)
            if (!only_core(sh, name)) return kUseOther;
          } else if (const unsigned use = call_use(sh, body, m, argc, t); use != kUseReads) {
            return use;
          }
        }
        held.erase(a);
        break;
      }
      default: {
        const RegUse u = reg_use(m);
        for (unsigned h : held) {
          if (u.all || (h != 0 && reg_in(u.use, h))) return kUseKeeps | kUseOther;
        }
        for (unsigned d : u.def) held.erase(d);
        break;
      }
    }
    flow(i + 1, held);
  }
  return kUseReads;
}

// Whether argument t of n of the call `in`, which has no block, keywords or splat, is only read by the method, one of the
// program's.
bool program_only_reads(Shared &sh, const mrb::Irep &irep, const mrb::Insn &in, unsigned n, unsigned t) {
  const std::vector<const mrb::Irep *> bodies = only_program_bodies(sh, sym_at(irep, in.args.at(1), in.pc));
  if (bodies.empty()) return false;
  param_use(sh, bodies, n, t);
  for (bool more = !sh.arg_open.empty(); more;) {
    more = false;
    std::vector<std::pair<const mrb::Irep *, unsigned>> keys;
    for (const auto &o : sh.arg_open) keys.push_back(o.first);
    for (const auto &key : keys) {
      const unsigned was = sh.arg_open[key];
      if (was != kUseReads) continue;
      const std::size_t had = sh.arg_open.size();
      const unsigned now = scan_param(sh, *key.first, key.second);
      sh.arg_open[key] = now;
      more = more || now != was || sh.arg_open.size() != had;
    }
  }
  sh.arg_known.insert(sh.arg_open.begin(), sh.arg_open.end());
  sh.arg_open.clear();
  return param_use(sh, bodies, n, t) == kUseReads;
}

// How the String of a STRING is made (lower_irep's str_arg).
enum StrArg { kStrNew = 0, kStrShared, kStrRecvStr, kStrRecvAry };
