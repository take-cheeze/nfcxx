// TYPE_FLOW (docs/notes/mrbbc-pathb.md, "Type flow"): the kinds of parameters, instance variables and method results over the
// whole program, a least fixpoint: everything starts at kTyBot, each round runs type_facts_raw over every body and joins in
// what its sends pass, its SETIVs store and its returns give, until nothing changes. Included by mrb_lower.cpp.

// The class id a method's or accessor's owner is, or -1 (a module's, a singleton's, a Struct member, a core class's)
int flow_owner(const Shared &sh, int m) {
  std::string home = method_home_raw(sh, m);
  for (char &ch : home) {
    if (ch == '|') ch = ':';
  }
  return home.empty() || g_class_chain.count(home) == 0 || kCoreSuper.count(home) != 0 ||
                 g_const_set_names.count(last_name_segment(home)) != 0
             ? -1
             : fact_class(home);
}

// The kind of iv read on an instance of class id or of a subclass: what the methods of any class on its chain or below store
int flow_ivar(int id, const std::string &iv) {
  struct Quiet {
    Quiet() { ++g_arrs.quiet; }
    ~Quiet() { --g_arrs.quiet; }
  } quiet;
  if (g_flow.ivar_none.count(iv) != 0 || g_flow.covered.count(id) == 0 || g_flow.ivar_all) return kTyNone;
  // (IVAR_SET: a method of a class the object may be of stores variables of names it computes)
  for (const int d : g_flow.related[static_cast<std::size_t>(id)]) {
    if (g_flow.ivar_any.count(d) != 0) return kTyNone;
  }
  int k = g_flow.assured.count({id, iv}) != 0 ? kTyBot : kTyNil;
  if (const auto w = g_flow.writes.find(iv); w != g_flow.writes.end()) {
    for (const int d : g_flow.related[static_cast<std::size_t>(id)]) {
      if (const auto it = w->second.find(d); it != w->second.end()) k = ty_join(k, it->second);
    }
  }
  return k;
}

// The class id of an instance kind (exact or not, nil or not), or -1
int flow_class(int k) {
  k = ty_strip_nil(k);
  return ty_is_inst(k) ? (k - kTyObj) / 2 : ty_is_inst_x(k) ? inst_x_id(k) : -1;
}

// RUNTIME_READERS: whether a receiver of kind recv may be an instance of a class with readers made at run time
// (g_flow.dyn_classes) or of a subclass of one: not a number, a boolean, nil, a class or a module itself, nor an instance
// of a class that is neither above nor below one of them.
bool flow_dyn_reach(int recv) {
  if (g_flow.dyn_classes.empty()) return false;
  const int k = ty_strip_nil(recv);
  if (recv == kTyNil || k == kTyBot || k == kTyInt || k == kTySmall || k == kTyFlt || k == kTyBool || ty_is_cls(k) || ty_is_cls_sub(k) ||
      ty_is_mod(k))
    return false;
  const int id = flow_class(recv);
  if (id < 0 || static_cast<std::size_t>(id) >= g_flow.related.size()) return true;
  for (const int d : g_flow.dyn_classes) {
    if (d == id || g_flow.related[static_cast<std::size_t>(id)].count(d) != 0) return true;
  }
  return false;
}

// The methods of name a receiver of kind recv may run: all of them, less those of classes an instance's class has nothing to
// do with. A singleton method is no instance's, but a `def obj.name` is.
std::vector<int> flow_targets(const Shared &sh, int recv, const std::string &name) {
  const auto named = sh.methods_named.find(name);
  if (named == sh.methods_named.end()) return {};
  const int id = flow_class(recv);
  if (id < 0) return named->second;
  std::vector<int> out;
  const std::string &cls = g_fact_classes[static_cast<std::size_t>(id)];
  if (kCoreSuper.count(cls) != 0) {
    // a core class's instance runs no method of the program's own classes, unless it is one of a subclass
    const bool exact = ty_is_inst_x(ty_strip_nil(recv));
    for (const int m : named->second) {
      const auto own = g_flow.owner.find(m);
      if (own != g_flow.owner.end()) {
        const auto chain = g_class_chain.find(g_fact_classes[static_cast<std::size_t>(own->second)]);
        if (exact || (chain != g_class_chain.end() && std::count(chain->second.begin(), chain->second.end(), cls) == 0)) continue;
      }
      out.push_back(m);
    }
    return out;
  }
  if (static_cast<std::size_t>(id) >= g_flow.related.size() || g_flow.related[static_cast<std::size_t>(id)].empty())
    return named->second;
  for (const int m : named->second) {
    const auto own = g_flow.owner.find(m);
    if (own != g_flow.owner.end()) {
      if (g_flow.related[static_cast<std::size_t>(id)].count(own->second) == 0) continue;
    } else if (m >= 0 && static_cast<std::size_t>(m) < sh.methods.size() && sh.methods[static_cast<std::size_t>(m)] != nullptr &&
               sh.singleton_bodies.count(sh.methods[static_cast<std::size_t>(m)]) != 0 && !is_foreign_singleton(name)) {
      continue;
    }
    out.push_back(m);
  }
  return out;
}

// The class or module that declares method m ("" when the lowering names none)
std::string flow_home(const Shared &sh, int m) {
  std::string home = method_home_raw(sh, m);
  for (char &ch : home) {
    if (ch == '|') ch = ':';
  }
  return home;
}

// The superclasses of class cls and every module they include or prepend (unknown: one of them has a mixin the lowering
// could not name)
std::set<std::string> flow_ancestors(const std::string &cls, bool &unknown) {
  std::set<std::string> seen;
  std::vector<std::string> todo{cls};
  if (const auto chain = g_class_chain.find(cls); chain != g_class_chain.end()) todo = chain->second;
  while (!todo.empty()) {
    const std::string at = todo.back();
    todo.pop_back();
    if (!seen.insert(at).second) continue;
    unknown = unknown || (g_chain_unknown.count(at) != 0 && kCoreSuper.count(at) == 0);
    for (const auto *mixed : {&g_includes, &g_prepends}) {
      if (const auto it = mixed->find(at); it != mixed->end()) todo.insert(todo.end(), it->second.begin(), it->second.end());
    }
  }
  return seen;
}

// METHOD_MISSING: whether a send of name to a receiver of kind recv may run the program's method_missing: the receiver may be
// an instance of a class that has one (g_flow.mm_classes) and no public method of the name on its chain. Only instance
// methods of the program's own classes and modules get here (mm_local), so a class object's or a core value's send never does.
bool flow_mm_reach(const Shared &sh, int recv, const std::string &name) {
  if (g_flow.mm_classes.empty()) return false;
  const int k = ty_strip_nil(recv);
  if (k == kTyBot || ty_exact_core(k) || ty_is_cls(k) || ty_is_cls_sub(k) || ty_is_mod(k)) return false;
  const int id = flow_class(recv);
  const auto named = sh.methods_named.find(name);
  for (const auto &[cls, chain] : g_flow.mm_classes) {
    if (id >= 0) {
      const std::string &want = g_fact_classes[static_cast<std::size_t>(id)];
      if (ty_is_inst_x(k) ? cls != want : chain.count(want) == 0) continue;
    }
    bool defines = false;
    if (named != sh.methods_named.end()) {
      for (const int m : named->second) {
        const mrb::Irep *body = m >= 0 && static_cast<std::size_t>(m) < sh.methods.size() ? sh.methods[static_cast<std::size_t>(m)] : nullptr;
        if (body != nullptr && sh.singleton_bodies.count(body) != 0) continue;
        const std::string home = flow_home(sh, m);
        // (a private or protected method is method_missing's for a send with a receiver)
        defines = defines || (chain.count(home) != 0 && !direct_visibility_blocked(sh, home, name));
      }
    }
    if (!defines) return true;
  }
  return false;
}

// Whether every method_missing is an instance method that a class or module of the program declares, so that only the sends
// flow_mm_reach names can run one
bool flow_mm_local(const Shared &sh) {
  if (sh.native_names.count("method_missing") != 0 || sh.top.count("method_missing") != 0 || sh.direct_no_bind.count("method_missing") != 0)
    return false;
  for (const auto &al : sh.aliases) {
    if (al.first == "method_missing" || al.second == "method_missing") return false;
  }
  const auto named = sh.methods_named.find("method_missing");
  if (named == sh.methods_named.end()) return false;  // (defined some way the lowering does not list)
  for (const int m : named->second) {
    if (m < 0 || static_cast<std::size_t>(m) >= sh.methods.size() || sh.accessors.count(m) != 0) return false;
    const mrb::Irep *body = sh.methods[static_cast<std::size_t>(m)];
    if (body == nullptr || sh.instance_defs.count(body) == 0 || sh.singleton_bodies.count(body) != 0) return false;
    const std::string home = flow_home(sh, m);
    if (home.empty() || kCoreSuper.count(home) != 0) return false;
    // (included in Object, Kernel or another core class, it would answer every object)
    bool unknown = false;
    for (const auto &core : kCoreSuper) {
      if (flow_ancestors(core.first, unknown).count(home) != 0) return false;
    }
  }
  return true;
}

// The kind of what a send of name to a receiver of kind recv gives (kTyNone: anything), with argc arguments (-1: any number)
int flow_result(const Shared &sh, int recv, const std::string &name, long argc) {
  struct Quiet {
    Quiet() { ++g_arrs.quiet; }
    ~Quiet() { --g_arrs.quiet; }
  } quiet;
  if (recv == kTyBot) return kTyBot;
  // RUNTIME_READERS: a call with no argument (argc -1: of a count not known) may be a reader's made at run time
  // (RUNTIME_WRITERS: and one of a name= with an argument a writer's)
  if ((argc <= 0 || (g_flow.dyn_writers && argc == 1 && !name.empty() && name.back() == '=')) && flow_dyn_reach(recv))
    return kTyNone;
  if (sh.methods_named.count(name) == 0 || flow_mm_reach(sh, recv, name)) return kTyNone;
  auto known = g_flow.bindable.find(name);
  if (known == g_flow.bindable.end())
    known = g_flow.bindable.emplace(name, bindable_name(sh, name, true, !g_flow.dyn_classes.empty()) && !is_foreign_singleton(name)).first;
  if (!known->second) return kTyNone;
  const int id = flow_class(recv);
  if (id < 0) {
    if (ty_exact_core(ty_strip_nil(recv)) || mruby_builtin_name(name) || sh.native_names.count(name) != 0) return kTyNone;
  } else {
    // the lookup from the class ends at a program method, before a builtin's or a native's of the name
    const std::string &cls = g_fact_classes[static_cast<std::size_t>(id)];
    bool found = false;
    for (const int m : sh.methods_named.at(name)) {
      const auto own = g_flow.owner.find(m);
      if (own == g_flow.owner.end()) continue;
      const std::string &home = g_fact_classes[static_cast<std::size_t>(own->second)];
      const auto chain = g_class_chain.find(cls);
      if (chain == g_class_chain.end() || std::count(chain->second.begin(), chain->second.end(), home) == 0) continue;
      found = found || guard_native_free(sh, cls, name, home);
    }
    if (!found && (mruby_builtin_name(name) || sh.native_names.count(name) != 0)) return kTyNone;
    // nil answers a builtin name itself
    if (ty_has_nil(recv) && mruby_builtin_name(name)) return kTyNone;
    if (sh.native_names.count(name) != 0) {
      for (const int d : g_flow.related[static_cast<std::size_t>(id)]) {
        if (sh.native_owners.count(last_name_segment(g_fact_classes[static_cast<std::size_t>(d)])) != 0) return kTyNone;
      }
    }
  }
  int k = kTyBot;
  bool any = false;
  for (const int m : flow_targets(sh, recv, name)) {
    any = true;
    if (const auto acc = sh.accessors.find(m); acc != sh.accessors.end()) {
      const auto own = g_flow.owner.find(m);
      if (own == g_flow.owner.end() || acc->second.second) return kTyNone;
      const std::set<int> &mine = g_flow.related[static_cast<std::size_t>(own->second)];
      k = ty_join(k, flow_ivar(id >= 0 && mine.count(id) != 0 ? id : own->second, acc->second.first));
    } else {
      const auto r = g_flow.ret.find(m);
      k = ty_join(k, r == g_flow.ret.end() ? static_cast<int>(kTyNone) : r->second);
    }
    if (k == kTyNone) return k;
  }
  return any ? k : static_cast<int>(kTyNone);
}

// CORE_RESULTS (docs/notes/mrbbc-pathb.md, "Type flow"): the kind a builtin's send gives, by the lines of
// tests/mrbbc/runtime/mrbbc_core_results.inc. A line of ANY receiver holds whatever the receiver is, when only core has a
// method of the name: the program defines none (a method, an accessor, a Struct member, an alias) and no native of the
// program's spells it. A line of a core class holds for a receiver the flow proves of that class itself, when no method of
// the program answers the name there (core_class_name). A receiver that may have readers made at run time, which may have
// any name, is not one; the caller keeps method_missing out (flow_mm_reach).
enum CoreRecv { kCoreANY, kCoreINTEGER, kCoreFLOAT, kCoreSTRING, kCoreARRAY, kCoreHASH };
enum CoreArg { kCoreNOARG, kCoreANYARG, kCoreINTARG, kCoreFLTARG };
struct CoreResult {
  CoreRecv recv;
  const char *name;
  long argc;
  CoreArg arg;
  int kind;
};
constexpr int kCoreKindINT = kTyInt, kCoreKindFLT = kTyFlt, kCoreKindBOOL = kTyBool, kCoreKindSTR = kTyStr, kCoreKindARR = kTyArr;
const CoreResult kCoreResults[] = {
#define CORE_RESULT(recv, name, argc, arg, result) {kCore##recv, name, argc, kCore##arg, kCoreKind##result},
#include "../../tests/mrbbc/runtime/mrbbc_core_results.inc"
#undef CORE_RESULT
};

bool core_alone(const Shared &sh, const std::string &name) {
  return sh.defined.count(name) == 0 && sh.native_names.count(name) == 0 && sh.methods_named.count(name) == 0;
}
// Whether the builtin of a core class is what a value of the class itself runs for name (arrs_core_name for any of them)
bool core_class_name(const Shared &sh, const std::string &name, CoreRecv recv) {
  static const char *const classes[] = {nullptr, "Integer", "Float", "String", "Array", "Hash"};
  if (sh.top.count(name) != 0) return false;
  const bool native = sh.native_names.count(name) != 0;
  if (!native && sh.defined.count(name) == 0 && sh.methods_named.count(name) == 0) return true;
  if (native && (!g_no_core_natives || g_no_sym_names)) return false;
  return core_program_free(sh, name, native, true, classes[recv], false, false, true);
}
// The line's receiver of a kind: kCoreANY for one of no class a line names (an unknown one, nil or it, a program's object)
CoreRecv core_recv_of(int recv) {
  if (recv == kTyInt || recv == kTySmall) return kCoreINTEGER;
  if (recv == kTyFlt) return kCoreFLOAT;
  if (recv == kTyStr) return kCoreSTRING;
  if (recv == kTyArr) return kCoreARRAY;
  if (recv == kTyHsh) return kCoreHASH;
  if (arrs_class(recv) >= 0 && !ty_has_nil(recv)) return arrs_is_hash(recv) ? kCoreHASH : kCoreARRAY;
  return kCoreANY;
}
// arg: the kind of the first argument's register (read only when argc is 1 or more)
int flow_core_result(const Shared &sh, int recv, const std::string &name, long argc, int arg) {
  if (!g_flow_core_results) return kTyNone;
  static const std::multimap<std::string, const CoreResult *> lines = [] {
    std::multimap<std::string, const CoreResult *> m;
    for (const CoreResult &r : kCoreResults) m.emplace(r.name, &r);
    return m;
  }();
  const auto [from, to] = lines.equal_range(name);
  for (auto it = from; it != to; ++it) {
    const CoreResult &r = *it->second;
    if (r.argc != argc) continue;
    if (r.recv == kCoreANY) {
      if (!core_alone(sh, name) || (argc == 0 && flow_dyn_reach(recv))) continue;
      return recv == kTyBot ? static_cast<int>(kTyBot) : r.kind;
    }
    // (a receiver or an argument not known yet: neither is what the result is)
    if (recv != kTyBot && core_recv_of(recv) != r.recv) continue;
    const bool arg_bot = (r.arg == kCoreINTARG || r.arg == kCoreFLTARG) && arg == kTyBot;
    if (r.arg == kCoreINTARG && !arg_bot && arg != kTyInt && arg != kTySmall) continue;
    if (r.arg == kCoreFLTARG && !arg_bot && arg != kTyFlt) continue;
    // (an Integer's bit operators and % by an Integer are INT_OPS' rule, flow_int_op: it knows when the result is small, and
    // --no-flow-int-ops turns it off; these lines are still what CORE_RESULTS_CHECK asserts)
    if (r.recv == kCoreINTEGER && r.arg == kCoreINTARG && (name == "&" || name == "|" || name == "^" || name == "<<" || name == ">>" || name == "%")) continue;
    if (!core_class_name(sh, name, r.recv)) continue;
    return recv == kTyBot || arg_bot ? static_cast<int>(kTyBot) : r.kind;
  }
  return kTyNone;
}

// CORE_RESULTS_CHECK: which of the lines of name and argc hold at a send (mrbbc_check_result's mask; 0: no check)
int core_result_mask(const Shared &sh, const std::string &name, long argc) {
  int mask = 0;
  for (const CoreResult &r : kCoreResults) {
    if (r.argc != argc || name != r.name) continue;
    if (r.recv == kCoreANY ? core_alone(sh, name) : core_class_name(sh, name, r.recv))
      mask |= r.recv == kCoreANY ? 1 : 1 << r.recv;
  }
  // (an object of the program may answer the name by method_missing or by a reader made at run time)
  if (mask != 0 && (sh.defined.count("method_missing") != 0 || sh.native_names.count("method_missing") != 0 ||
                    (argc == 0 && !g_flow.dyn_classes.empty())))
    mask |= 64;
  return mask;
}

// UNPACK1_KINDS (docs/notes/mrbbc-pathb.md, "Type flow"): what `x.unpack1(format)` of a literal format of one number
// directive gives: the directive's number, or nil where the String is too short (mrbrt_gem_pack.c: unpack_into). Only
// String has the builtin (any other receiver raises), where no method of the program or of a native has the name; the caller
// has proved that no method_missing takes the send. The format is the literal that fills the argument's register in the
// same straight line. kTyNone: anything.
int flow_unpack1_kind(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t at,
                      const std::set<std::size_t> &landing, int recv) {
  if (!g_unpack1_kinds) return kTyNone;
  const mrb::Insn &send = insns[at];
  if (send.op != mrb::OP_SEND || send.args.at(2) != 1 || sym_at(irep, send.args.at(1), send.pc) != "unpack1" ||
      !core_alone(sh, "unpack1") || landing.count(send.pc) != 0)
    return kTyNone;
  const std::uint32_t reg = send.args.at(0) + 1;
  std::string format;
  for (std::size_t j = at;;) {
    if (j == 0) return kTyNone;
    const mrb::Insn &w = insns[--j];
    if (is_jump_op(w.op)) return kTyNone;
    if (ext_prefix(w)) continue;
    const RegUse u = reg_use(w);
    if (!u.all && std::count(u.def.begin(), u.def.end(), reg) != 0) {
      if ((w.op != mrb::OP_STRING && w.op != mrb::OP_FSTRING) || w.args.at(0) != reg || w.args.at(1) >= irep.pool.size() ||
          irep.pool[w.args[1]].kind != mrb::Pool::Kind::Str)
        return kTyNone;
      format = irep.pool[w.args[1]].s;
      break;
    }
    // (a call's frame starts at its register, so one at or below reg may write it)
    if (u.all || ((is_send(w.op) || w.op == mrb::OP_SUPER) && w.args.at(0) <= reg) || landing.count(w.pc) != 0) return kTyNone;
  }
  if (format.empty()) return kTyNone;
  const char d = format[0];
  int kind = kTyNone;
  if (d != '\0' && std::strchr("cCsSvn", d) != nullptr) kind = kTySmall;
  else if (d != '\0' && std::strchr("lLiIqQjJVNU", d) != nullptr) kind = kTyInt;
  else if (d != '\0' && std::strchr("eEfFdDgG", d) != nullptr) kind = kTyFlt;
  else return kTyNone;
  // (nothing but modifiers and one count may follow: the first value is this directive's, or nil)
  std::size_t i = 1;
  while (i < format.size() && format[i] != '\0' && std::strchr("_!<>", format[i]) != nullptr) ++i;
  if (i < format.size() && format[i] == '*') ++i;
  else
    while (i < format.size() && format[i] >= '0' && format[i] <= '9') ++i;
  if (i != format.size()) return kTyNone;
  return recv == kTyBot ? static_cast<int>(kTyBot) : ty_maybe(kind);
}

// INT_ITER_DROP (docs/notes/mrbbc-pathb.md, "Type flow"): a block given to `times`, `upto` or `downto` on a receiver of no
// known kind has its value dropped, where no method of the program or of a native has the name and no method_missing is
// defined: then the builtin that runs is Integer's (String's upto), which keeps none, and any other receiver raises.
bool flow_int_iter_drops(const Shared &sh, const std::string &name) {
  return g_int_iter_drop && (name == "times" || name == "upto" || name == "downto") && core_alone(sh, name) &&
         sh.defined.count("method_missing") == 0 && sh.native_names.count("method_missing") == 0 &&
         sh.methods_named.count("method_missing") == 0;
}

// ARRAY_NEW (docs/notes/mrbbc-pathb.md, "Type flow"): whether insns[at] is `Array.new` of up to two arguments on the core's
// Array: the constant is one no class or assignment of the program's could have replaced (g_core_new_const, what binds the
// builtin with no lookup), nothing writes its register or jumps in between, and the program has no `new` of its own. A
// block must be the literal one written at the call and must not `break`, whose value the send would give.
bool flow_array_new(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t at) {
  if (!g_array_new || !g_new_safe || g_core_new_const.empty()) return false;
  const mrb::Insn &send = insns[at];
  if (send.op != mrb::OP_SEND && send.op != mrb::OP_SEND0 && send.op != mrb::OP_SENDB) return false;
  const unsigned c = send.op == mrb::OP_SEND0 ? 0 : send.args.at(2);
  const unsigned n = c & 0x0f, k = (c >> 4) & 0x0f;
  if (n > 2 || k != 0 || sym_at(irep, send.args.at(1), send.pc) != "new") return false;
  const std::uint32_t a = send.args.at(0);
  if (send.op == mrb::OP_SENDB) {
    const std::uint32_t breg = a + n + 1;
    const mrb::Irep *block = nullptr;
    for (std::size_t j = at; j-- > 0;) {
      if (insns[j].args.empty() || insns[j].args[0] != breg) continue;
      if (insns[j].op == mrb::OP_BLOCK && insns[j].args.at(1) < irep.reps.size()) block = &irep.reps[insns[j].args.at(1)];
      break;
    }
    if (block == nullptr) return false;
    for (const mrb::Insn &in : decode_lowered(*block)) {
      if (in.op == mrb::OP_BREAK) return false;
    }
  }
  for (std::size_t j = at; j-- > 0 && at - j <= 6;) {
    const mrb::Insn &w = insns[j];
    if (is_jump_op(w.op)) return false;
    if (w.op == mrb::OP_GETCONST && !w.args.empty() && w.args[0] == a) {
      const auto it = g_core_new_const.find({&irep, w.pc});
      if (it == g_core_new_const.end() || it->second != 3) return false;
      for (const auto &ch : irep.catches) {
        if (ch.target > w.pc && ch.target <= send.pc) return false;
      }
      for (const mrb::Insn &u : insns) {
        if (!is_jump_op(u.op) || u.args.empty()) continue;
        const std::size_t to =
            static_cast<std::size_t>(static_cast<std::ptrdiff_t>(u.pc + u.len) + static_cast<std::int16_t>(u.args.back()));
        if (to > w.pc && to <= send.pc) return false;
      }
      return true;
    }
    if (is_send(w.op) && !w.args.empty() && w.args[0] <= a) return false;
    if (!w.args.empty() && w.args[0] == a) return false;
  }
  return false;
}

// CORE_RESULTS for ==, <, <=, > and >=: two numbers compare to true or false. Of other operands, == of a name only core has
// is true or false; an ordered comparison may be nil too (Module#< of unrelated classes), and a program with method_missing
// may answer it for a receiver that has none.
int flow_compare_result(const Shared &sh, const std::string &name, int a, int b) {
  if (!g_flow_core_results) return kTyNone;
  if (a == kTyBot || b == kTyBot) return kTyBot;
  if (ty_num(a) && ty_num(b)) return kTyBool;
  if (!core_alone(sh, name)) return kTyNone;
  if (name == "==") return kTyBool;
  return sh.defined.count("method_missing") == 0 && sh.native_names.count("method_missing") == 0 ? ty_maybe(kTyBool)
                                                                                                  : static_cast<int>(kTyNone);
}

// UNPACK_KINDS (docs/notes/mrbbc-pathb.md, "Type flow"): the constants that are one frozen Array literal. A constant's name
// has one assignment in the program, `ARRAY`, `freeze`, `SETCONST` in a straight line, and no const_set, remove_const or
// autoload is anywhere (the closed constants; freeze is the builtin's). The elements' kinds are the flow's to find.
void flow_unpack_prepare(const Shared &sh, const std::vector<const mrb::Irep *> &all) {
  if (!g_unpack_kinds || !sh.closed_world_consts || sh.defined.count("freeze") != 0 || sh.native_names.count("freeze") != 0 ||
      !core_freeze_ok(sh))
    return;
  std::map<std::string, int> sets;
  std::map<std::string, std::pair<const mrb::Irep *, std::size_t>> at;
  for (const mrb::Irep *irep : all) {
    const std::vector<mrb::Insn> &insns = decode_lowered(*irep);
    for (std::size_t i = 0; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      if (is_send(in.op) || in.op == mrb::OP_LOADSYM) {
        const std::string name = sym_at(*irep, in.args.at(1), in.pc);
        if (name == "const_set" || name == "remove_const" || name == "autoload" || name == "const_missing") return;
      }
      if (in.op != mrb::OP_SETCONST && in.op != mrb::OP_SETMCNST) continue;
      const std::string name = last_name_segment(sym_at(*irep, in.args.at(1), in.pc));
      ++sets[name];
      if (in.op == mrb::OP_SETCONST) at[name] = {irep, i};
    }
  }
  for (const auto &c : at) {
    if (sets[c.first] != 1) continue;
    const mrb::Irep *irep = c.second.first;
    const std::vector<mrb::Insn> &insns = decode_lowered(*irep);
    const std::size_t set = c.second.second;
    if (set < 2) continue;
    const mrb::Insn &fr = insns[set - 1], &ar = insns[set - 2];
    const std::uint32_t r = insns[set].args.at(0);
    if ((ar.op != mrb::OP_ARRAY && ar.op != mrb::OP_ARRAY2) || ar.args.at(0) != r || (fr.op != mrb::OP_SEND0 && fr.op != mrb::OP_SEND) ||
        fr.args.at(0) != r || (fr.op == mrb::OP_SEND && fr.args.at(2) != 0) || sym_at(*irep, fr.args.at(1), fr.pc) != "freeze")
      continue;
    const std::set<std::size_t> landing = landing_pcs(*irep, insns);
    if (landing.count(fr.pc) != 0 || landing.count(insns[set].pc) != 0) continue;
    const std::size_t count = ar.op == mrb::OP_ARRAY ? ar.args.at(1) : ar.args.at(2);
    g_flow.unpack_consts[c.first] = {irep, set - 2, set, std::vector<int>(count, static_cast<int>(kTyBot))};
  }
}

// UNPACK_KINDS: the kind of what the AREF at insns[at] gives, or kTyNone. Its Array is in a register that is written, with no
// jump landing in between, by an Array literal no instruction since has used (but other reads of its elements), that no
// block reads or writes; or by a read of a frozen constant Array (flow_unpack_prepare). An index past the end gives nil.
// (An element that is a site's Array has no kind: ARRAY_ELEMS does not follow this path.)
int flow_unpack_kind(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t at,
                     const std::set<std::size_t> &landing, const std::set<std::uint32_t> &captured, const std::vector<RegFacts> &facts) {
  if (!g_unpack_kinds) return kTyNone;
  const mrb::Insn &aref = insns[at];
  const std::uint32_t src = aref.args.at(1), index = aref.args.at(2);
  if (captured.count(src) != 0 || landing.count(aref.pc) != 0) return kTyNone;
  std::size_t j = at;
  bool literal = false;
  while (true) {
    if (j == 0) return kTyNone;
    const mrb::Insn &w = insns[--j];
    if (is_jump_op(w.op)) return kTyNone;
    if (ext_prefix(w)) continue;
    const RegUse u = reg_use(w);
    if (std::count(u.def.begin(), u.def.end(), src) != 0) {
      if (w.args.empty() || w.args[0] != src) return kTyNone;
      literal = w.op == mrb::OP_ARRAY || w.op == mrb::OP_ARRAY2;
      if (!literal && w.op != mrb::OP_GETCONST && w.op != mrb::OP_GETMCNST) return kTyNone;
      break;
    }
    // (a call's frame starts at its register, so one at or below src may write it)
    if ((is_send(w.op) || w.op == mrb::OP_SUPER) && w.args.at(0) <= src) return kTyNone;
    if (std::count(u.use.begin(), u.use.end(), src) != 0 && !(w.op == mrb::OP_AREF && w.args.at(1) == src)) return kTyNone;
    if (landing.count(w.pc) != 0) return kTyNone;
  }
  const mrb::Insn &from = insns[j];
  int k = kTyNil;
  if (literal) {
    std::function<bool(const mrb::Irep &)> shared = [&](const mrb::Irep &ir) {
      for (const mrb::Irep &child : ir.reps) {
        for (const mrb::Insn &in : decode_lowered(child)) {
          if ((in.op == mrb::OP_GETUPVAR || in.op == mrb::OP_SETUPVAR) && in.args.at(1) == src) return true;
        }
        if (shared(child)) return true;
      }
      return false;
    };
    if (shared(irep)) return kTyNone;
    const std::uint32_t count = from.op == mrb::OP_ARRAY ? from.args.at(1) : from.args.at(2);
    const std::uint32_t first = from.op == mrb::OP_ARRAY ? from.args.at(0) : from.args.at(1);
    if (index < count) {
      const auto it = facts[j].find(first + index);
      k = it == facts[j].end() ? static_cast<int>(kTyNone) : it->second;
    }
  } else {
    const std::string name = sym_at(irep, from.args.at(1), from.pc);
    const auto c = g_flow.unpack_consts.find(last_name_segment(name));
    if (c == g_flow.unpack_consts.end()) return kTyNone;
    const CRes r = const_resolve(sh, irep, name);
    if (from.op != mrb::OP_GETCONST || (r.kind != CKind::Lexical && r.kind != CKind::Top) || sh.def_nonclass.count(r.def) == 0)
      return kTyNone;
    if (index < c->second.elems.size()) k = c->second.elems[index];
  }
  return k != kTyBot && arrs_class(ty_strip_nil(k)) >= 0 ? static_cast<int>(kTyNone) : k;
}

// BLOCK_UPVARS, the parameters of a block a builtin runs and INIT_HELPERS: the builtins of Array, Hash, String, Integer and
// Range that call their block before they return and keep it nowhere
const std::set<std::string> kFlowRunsNow = {
    "each", "each_with_index", "each_index", "reverse_each", "each_with_object", "times", "upto", "downto", "step", "each_char",
    "each_byte", "each_key", "each_value", "each_pair", "any?", "all?", "none?", "one?", "select", "filter", "reject", "find",
    "detect", "find_all", "partition", "count", "find_index", "index", "rindex", "take_while", "drop_while", "delete_if",
    "keep_if", "select!", "filter!", "reject!", "map", "collect", "flat_map", "collect_concat", "sort_by", "min_by", "max_by",
    "group_by", "sum", "inject", "reduce", "map!", "collect!", "sort", "sort!", "uniq", "fetch", "delete", "each_slice",
    "each_cons", "transform_values", "filter_map"};

// INIT_HELPERS (docs/notes/mrbbc-pathb.md, "Type flow"): which instance variables every path through a class's initialize
// has set before any other code can read the object. The walk follows the jumps of the body (a variable counts when every path
// to a return sets it), a self call to the one method the object can have by the name (the callee's body, with what the call
// passes: a literal true, false, nil, Symbol or `key: literal` Hash, so that `opt.fetch(:key, default)` of such a Hash has
// its value and a jump on it one way), and a block given at once to a builtin of kFlowRunsNow on a literal Array, Hash,
// Range or Integer, when the block's body cannot hand self on. Anything else that holds self ends it (escaped): what is set
// after that is not counted. A read of a variable in a body the walk covers is not nil where every path to it has set the
// variable (g_flow.init_bad has the others); a body it does not cover reads nil-or-kind, as before.
struct InitAv {
  int kind = 0;  // 1 nil, 2 true, 3 false, 4 a Symbol, 5 a literal Integer, 6 Range, 7 Array, 8 String, 9 Hash
  std::string sym;
  std::map<std::string, int> pairs;  // a Hash of `key: nil/true/false` alone (whole: every pair is here)
  bool whole = false;
  bool operator==(const InitAv &o) const { return kind == o.kind && sym == o.sym && pairs == o.pairs && whole == o.whole; }
};
struct InitState {
  bool esc = false;   // self may be held by other code
  bool open = false;  // a closure of this body may set its registers
  std::set<std::string> set, sure;  // set on every path; and before esc
  std::map<unsigned, InitAv> regs;
};
void init_join(InitState &a, const InitState &b) {
  a.esc = a.esc || b.esc;
  a.open = a.open || b.open;
  for (auto it = a.set.begin(); it != a.set.end();) it = b.set.count(*it) != 0 ? std::next(it) : a.set.erase(it);
  for (auto it = a.sure.begin(); it != a.sure.end();) it = b.sure.count(*it) != 0 ? std::next(it) : a.sure.erase(it);
  for (auto it = a.regs.begin(); it != a.regs.end();) {
    const auto o = b.regs.find(it->first);
    it = o != b.regs.end() && o->second == it->second ? std::next(it) : a.regs.erase(it);
  }
}
bool init_same(const InitState &a, const InitState &b) {
  return a.esc == b.esc && a.open == b.open && a.set == b.set && a.sure == b.sure && a.regs == b.regs;
}
// Whether a send of name with arguments to a literal of a core class (a Hash's `fetch(key, default)`) runs the builtin: the
// program's methods of the name are all instance methods of its own classes, which no core value is an instance of. (A
// run-time accessor takes no such call: a reader has no argument, a writer's name ends in `=`.)
bool literal_core_send(const Shared &sh, const std::string &name) {
  if (sh.top.count(name) != 0 || sh.native_names.count(name) != 0 || sh.direct_no_bind.count(name) != 0 ||
      g_binding.foreign_singletons.count(name) != 0)
    return false;
  for (const auto &al : sh.aliases) {
    if (al.first == name || al.second == name) return false;
  }
  const auto named = sh.methods_named.find(name);
  if (named == sh.methods_named.end()) return sh.defined.count(name) == 0;
  for (const int m : named->second) {
    if (g_flow.owner.count(m) == 0) return false;
  }
  return true;
}
struct InitWalk {
  explicit InitWalk(const Shared &s) : sh(s) {}
  const Shared &sh;
  bool failed = false;  // a recursion or too much work: nothing of this walk holds
  long budget = 100000;
  int id = -1;  // the class whose initialize runs
  const char *why = nullptr;
  std::vector<const mrb::Irep *> stack;
  std::set<const mrb::Irep *> bodies;                     // the method bodies walked
  std::set<const mrb::Irep *> blocks, blocks_out;         // the blocks read as run at once; and those some walk could not
  std::map<const mrb::Irep *, std::set<std::size_t>> bad;  // the GETIVs that some path reaches before the variable is set
  std::function<const std::set<std::string> &(int)> super_set;

  void note(const mrb::Irep &irep, std::size_t pc, const char *what) const {
    if (why == nullptr || id < 0 || g_fact_classes[static_cast<std::size_t>(id)] != why) return;
    const auto mn = sh.method_names.find(&irep);
    std::fprintf(stderr, "type_flow: initialize of %s: self escapes in %s pc %zu (%s)\n", why,
                 mn == sh.method_names.end() ? "a block" : mn->second.c_str(), pc, what);
  }
  // Whether a block's body only reads and stores through self's variables: no self as a value, no call on self, no closure
  // and no return of its method
  static bool block_inert(const mrb::Irep &blk) {
    if (!blk.catches.empty()) return false;
    for (const mrb::Insn &in : decode_lowered(blk)) {
      if (!plain_op(in) && in.op != mrb::OP_GETUPVAR && in.op != mrb::OP_SETUPVAR && in.op != mrb::OP_RETURN &&
          in.op != mrb::OP_BREAK && in.op != mrb::OP_ENTER && !is_jump_op(in.op) && in.op != mrb::OP_GETIV &&
          in.op != mrb::OP_SETIV && in.op != mrb::OP_RETNIL && in.op != mrb::OP_RETTRUE && in.op != mrb::OP_RETFALSE)
        return false;
    }
    return true;
  }
  // The instructions that run no code with self and make no value of it (a call on another object runs code that has no
  // self to read)
  static bool plain_op(const mrb::Insn &in) {
    long long v = 0;
    switch (in.op) {
      case mrb::OP_NOP: case mrb::OP_LOADL: case mrb::OP_LOADSYM: case mrb::OP_LOADNIL: case mrb::OP_LOADTRUE:
      case mrb::OP_LOADFALSE: case mrb::OP_GETGV: case mrb::OP_GETCONST: case mrb::OP_GETMCNST: case mrb::OP_GETIDX:
      case mrb::OP_GETIDX0: case mrb::OP_SETIDX: case mrb::OP_ADD: case mrb::OP_SUB: case mrb::OP_MUL: case mrb::OP_DIV:
      case mrb::OP_ADDI: case mrb::OP_SUBI: case mrb::OP_ADDILV: case mrb::OP_SUBILV: case mrb::OP_EQ: case mrb::OP_LT:
      case mrb::OP_LE: case mrb::OP_GT: case mrb::OP_GE: case mrb::OP_ARRAY: case mrb::OP_ARRAY2: case mrb::OP_ARYCAT:
      case mrb::OP_ARYPUSH: case mrb::OP_ARYSPLAT: case mrb::OP_AREF: case mrb::OP_ASET: case mrb::OP_APOST:
      case mrb::OP_INTERN: case mrb::OP_SYMBOL: case mrb::OP_STRING: case mrb::OP_FSTRING: case mrb::OP_STRCAT:
      case mrb::OP_HASH: case mrb::OP_HASHADD: case mrb::OP_HASHCAT: case mrb::OP_RANGE_INC: case mrb::OP_RANGE_EXC:
      case mrb::OP_SEND: case mrb::OP_SEND0:
        return true;
      case mrb::OP_MOVE: return in.args.at(1) != 0;
      default: return loadi_value(in, v);
    }
  }
  // INIT_FREE_BLOCKS: whether a block never sees self: no instance variable, no call on self, no self as a value, no closure
  // and no return of its method. Whoever is given it, and whenever it runs, the object is not handed on through it.
  static bool block_self_free(const mrb::Irep &blk) {
    if (!blk.catches.empty() || !blk.reps.empty()) return false;
    for (const mrb::Insn &in : decode_lowered(blk)) {
      if (in.op == mrb::OP_RETURN || in.op == mrb::OP_BREAK) {
        if (in.args.at(0) == 0) return false;
      } else if ((in.op == mrb::OP_GETIDX0 || in.op == mrb::OP_GETUPVAR) && in.args.at(1) == 0) {
        return false;  // (register 0 is self)
      } else if (!plain_op(in) && in.op != mrb::OP_GETUPVAR && in.op != mrb::OP_SETUPVAR && in.op != mrb::OP_ENTER &&
                 !is_jump_op(in.op) && in.op != mrb::OP_RETNIL && in.op != mrb::OP_RETTRUE && in.op != mrb::OP_RETFALSE) {
        return false;
      }
    }
    return true;
  }
  // INIT_FREE_BLOCKS: a self call of Kernel's that is given no self and calls nothing on the caller
  bool self_free_call(const std::string &name) const {
    return g_init_free_blocks && (name == "warn" || name == "puts" || name == "print" || name == "p") && core_alone(sh, name) &&
           sh.defined.count("method_missing") == 0 && sh.native_names.count("method_missing") == 0;
  }
  // Whether a body with optional parameters starts with their jump table: a JMP for each, and one more past the last default
  static bool opt_table(const mrb::Irep &body, const Params &p) {
    const std::vector<mrb::Insn> &insns = decode_lowered(body);
    if (p.opt == 0) return true;
    if (insns.size() < static_cast<std::size_t>(p.opt) + 2) return false;
    for (long j = 1; j <= p.opt + 1; ++j) {
      if (insns[static_cast<std::size_t>(j)].op != mrb::OP_JMP) return false;
    }
    return true;
  }
  // The method a self call of name runs on any object whose initialize this is, when there is one alone: a method of a
  // class on the chain, that no subclass, module or singleton has another of
  const mrb::Irep *helper(const std::string &name) const {
    if (id < 0 || sh.native_names.count(name) != 0 || flow_mm_reach(sh, ty_inst(id), name)) return nullptr;
    const std::vector<int> targets = flow_targets(sh, ty_inst(id), name);
    if (targets.size() != 1 || sh.accessors.count(targets[0]) != 0) return nullptr;
    const int m = targets[0];
    const auto own = g_flow.owner.find(m);
    const auto chain = g_class_chain.find(g_fact_classes[static_cast<std::size_t>(id)]);
    if (own == g_flow.owner.end() || chain == g_class_chain.end() || m < 0 || static_cast<std::size_t>(m) >= sh.methods.size() ||
        std::count(chain->second.begin(), chain->second.end(), g_fact_classes[static_cast<std::size_t>(own->second)]) == 0)
      return nullptr;
    const mrb::Irep *body = sh.methods[static_cast<std::size_t>(m)];
    return body != nullptr && sh.instance_defs.count(body) != 0 && g_self_fact.count(body) != 0 && sh.pruned.count(body) == 0 ? body
                                                                                                                         : nullptr;
  }
  // Walks body from the instructions at `starts` with state `in`; gives the join of the states at its returns (false: none)
  bool run(const mrb::Irep &body, const InitState &entry, const std::vector<std::size_t> &starts, bool top, InitState &out) {
    const std::vector<mrb::Insn> &insns = decode_lowered(body);
    std::map<std::size_t, std::size_t> at;
    for (std::size_t i = 0; i < insns.size(); ++i) at[insns[i].pc] = i;
    std::vector<InitState> state(insns.size());
    std::vector<char> live(insns.size(), 0);
    std::vector<std::size_t> todo;
    auto reach = [&](std::size_t i, const InitState &s) {
      if (i >= insns.size()) return;
      if (!live[i]) {
        live[i] = 1;
        state[i] = s;
        todo.push_back(i);
        return;
      }
      InitState joined = state[i];
      init_join(joined, s);
      if (init_same(joined, state[i])) return;
      state[i] = std::move(joined);
      todo.push_back(i);
    };
    for (const std::size_t i : starts) reach(i, entry);
    bool any = false;
    auto leave = [&](const InitState &s) {
      if (!any) out = s;
      else init_join(out, s);
      any = true;
    };
    while (!todo.empty() && !failed) {
      const std::size_t i = todo.back();
      todo.pop_back();
      if (--budget < 0) {
        failed = true;
        break;
      }
      const mrb::Insn &in = insns[i];
      InitState s = state[i];
      auto escape = [&](const char *what) {
        if (!s.esc) note(body, in.pc, what);
        s.esc = true;
      };
      auto jump = [&](std::uint32_t off) {
        const auto to = at.find(jump_target(in, s16(off)));
        if (to == at.end()) failed = true;
        else reach(to->second, s);
      };
      // (a Hash another instruction may change, through any register that holds it, is no literal's any more)
      const RegUse use = reg_use(in);
      const bool fetch = (in.op == mrb::OP_SEND) && sym_at(body, in.args.at(1), in.pc) == "fetch";
      if (in.op != mrb::OP_MOVE && !fetch) {
        bool touched = use.all;
        for (const unsigned r : use.use) touched = touched || (r != 0 && s.regs.count(r) != 0 && s.regs[r].kind == 9);
        if (touched) {
          for (auto it = s.regs.begin(); it != s.regs.end();) it = it->second.kind == 9 ? s.regs.erase(it) : std::next(it);
        }
      }
      auto drop_from = [&](unsigned lo) {
        for (auto it = s.regs.begin(); it != s.regs.end();) it = it->first >= lo ? s.regs.erase(it) : std::next(it);
      };
      long long v = 0;
      bool next = true;
      const unsigned a = in.args.empty() ? 0 : in.args[0];
      if (in.op == mrb::OP_ENTER) {
      } else if (in.op == mrb::OP_SETIV) {
        const std::string &iv = sym_at(body, in.args.at(1), in.pc);
        s.set.insert(iv);
        if (!s.esc) s.sure.insert(iv);
      } else if (in.op == mrb::OP_GETIV) {
        if (s.set.count(sym_at(body, in.args.at(1), in.pc)) == 0) bad[&body].insert(in.pc);
        s.regs.erase(a);
      } else if (in.op == mrb::OP_MOVE && in.args.at(1) != 0) {
        const auto from = s.regs.find(in.args[1]);
        if (from == s.regs.end()) {
          s.regs.erase(a);
        } else {
          const InitAv av = from->second;
          s.regs[a] = av;
        }
      } else if (in.op == mrb::OP_LOADNIL || in.op == mrb::OP_LOADTRUE || in.op == mrb::OP_LOADFALSE) {
        s.regs[a] = InitAv{in.op == mrb::OP_LOADNIL ? 1 : in.op == mrb::OP_LOADTRUE ? 2 : 3, "", {}, false};
      } else if (in.op == mrb::OP_LOADSYM) {
        s.regs[a] = InitAv{4, sym_at(body, in.args.at(1), in.pc), {}, false};
      } else if (loadi_value(in, v)) {
        s.regs[a] = InitAv{5, "", {}, false};
      } else if (in.op == mrb::OP_RANGE_INC || in.op == mrb::OP_RANGE_EXC || in.op == mrb::OP_ARRAY || in.op == mrb::OP_STRING) {
        s.regs[a] = InitAv{in.op == mrb::OP_ARRAY ? 7 : in.op == mrb::OP_STRING ? 8 : 6, "", {}, false};
      } else if (in.op == mrb::OP_HASH) {
        InitAv h{9, "", {}, true};
        for (unsigned j = 0; j < in.args.at(1); ++j) {
          const auto key = s.regs.find(a + 2 * j), val = s.regs.find(a + 2 * j + 1);
          if (key == s.regs.end() || key->second.kind != 4 || val == s.regs.end() || val->second.kind < 1 || val->second.kind > 3) {
            h.whole = false;
            h.pairs.clear();
            break;
          }
          h.pairs[key->second.sym] = val->second.kind;
        }
        s.regs[a] = h;
      } else if (in.op == mrb::OP_JMP) {
        jump(in.args.at(0));
        next = false;
      } else if (cond_jump(in.op)) {
        const auto t = s.regs.find(a);
        const int k = t == s.regs.end() ? 0 : t->second.kind;
        // (JMPIF: a true value; JMPNOT: nil or false; JMPNIL: nil)
        const int taken = k == 0 ? -1 : in.op == mrb::OP_JMPIF ? (k != 1 && k != 3) : in.op == mrb::OP_JMPNOT ? (k == 1 || k == 3) : k == 1;
        if (taken != 0) jump(in.args.at(1));
        next = taken != 1;
      } else if (in.op == mrb::OP_RETURN || in.op == mrb::OP_RETNIL || in.op == mrb::OP_RETTRUE || in.op == mrb::OP_RETFALSE) {
        leave(s);
        next = false;
      } else if (in.op == mrb::OP_SEND || in.op == mrb::OP_SEND0) {
        // `h.fetch(:key, literal)` of a Hash of literals: the value of the key, or the literal
        const auto h = s.regs.find(a);
        InitAv got;
        if (fetch && in.args.at(2) == 2 && h != s.regs.end() && h->second.kind == 9 && h->second.whole && literal_core_send(sh, "fetch")) {
          const auto key = s.regs.find(a + 1), dflt = s.regs.find(a + 2);
          if (key != s.regs.end() && key->second.kind == 4 && dflt != s.regs.end() && dflt->second.kind >= 1 && dflt->second.kind <= 3) {
            const auto p = h->second.pairs.find(key->second.sym);
            got.kind = p == h->second.pairs.end() ? dflt->second.kind : p->second;
          }
        }
        drop_from(a);
        if (got.kind != 0) s.regs[a] = got;
      } else if (in.op == mrb::OP_SSEND || in.op == mrb::OP_SSEND0) {
        const std::string &name = sym_at(body, in.args.at(1), in.pc);
        const unsigned c = in.op == mrb::OP_SSEND0 ? 0 : in.args.at(2), n = c & 0x0f, k = c >> 4;
        const mrb::Irep *callee = nullptr;
        Params p;
        if (name == "eval" && n >= 1 && n <= 4 && k == 0 && sh.defined.count(name) == 0) {
          next = false;  // (Kernel#eval of a String raises: mrbbc_eval_string)
        } else if (!s.esc && n != 15 && k != 15 && (callee = helper(name)) != nullptr && callee->catches.empty() &&
                   (decode_lowered(*callee).empty() || decode_lowered(*callee)[0].op != mrb::OP_ENTER || body_params(*callee, p)) &&
                   p.rest == 0 && p.post == 0 && p.kd == 0 && !p.kdict && static_cast<long>(n + (k != 0 ? 1 : 0)) >= p.req &&
                   static_cast<long>(n + (k != 0 ? 1 : 0)) <= p.req + p.opt) {
          if (std::count(stack.begin(), stack.end(), callee) != 0) {
            failed = true;
            break;
          }
          InitState inner;
          inner.set = s.set;
          inner.sure = s.sure;
          for (unsigned r = 1; r <= n; ++r) {
            if (const auto av = s.regs.find(a + r); av != s.regs.end()) inner.regs[r] = av->second;
          }
          if (k != 0) {  // (the keywords of a call to a method that declares none: one Hash, its last argument)
            InitAv h{9, "", {}, true};
            for (unsigned j = 0; j < k; ++j) {
              const auto key = s.regs.find(a + 1 + n + 2 * j), val = s.regs.find(a + 1 + n + 2 * j + 1);
              if (key == s.regs.end() || key->second.kind != 4 || val == s.regs.end() || val->second.kind < 1 || val->second.kind > 3) {
                h.whole = false;
                h.pairs.clear();
                break;
              }
              h.pairs[key->second.sym] = val->second.kind;
            }
            inner.regs[n + 1] = h;
          }
          const bool enter = !decode_lowered(*callee).empty() && decode_lowered(*callee)[0].op == mrb::OP_ENTER;
          const std::size_t start = enter ? 1 + (p.opt != 0 ? static_cast<std::size_t>(n + (k != 0 ? 1 : 0) - p.req) : 0) : 0;
          if (!opt_table(*callee, p)) {
            failed = true;
            break;
          }
          InitState done;
          stack.push_back(callee);
          bodies.insert(callee);
          const bool returns = run(*callee, inner, {start}, false, done);
          stack.pop_back();
          if (failed) break;
          if (!returns) {
            next = false;
          } else {
            s.set = std::move(done.set);
            s.sure = std::move(done.sure);
            if (done.esc) escape("in the method it calls");
          }
        } else if (callee == nullptr && n != 15 && k != 15 && self_free_call(name)) {
          // (INIT_FREE_BLOCKS: Kernel's own, which the arguments' to_s alone calls back)
        } else {
          escape("a call on self");
        }
        drop_from(a);
      } else if (in.op == mrb::OP_BLOCK && i + 1 < insns.size() && insns[i + 1].op == mrb::OP_SENDB &&
                 in.args.at(1) < body.reps.size()) {
        // a block for the builtin of a literal: it runs before the call returns, any number of times
        const mrb::Insn &call = insns[i + 1];
        const unsigned c = call.args.at(2), n = c & 0x0f, k = c >> 4;
        const std::string &name = sym_at(body, call.args.at(1), call.pc);
        const auto recv = s.regs.find(call.args[0]);
        const int rk = recv == s.regs.end() ? 0 : recv->second.kind;
        const mrb::Irep &blk = body.reps[in.args[1]];
        const bool core = rk == 7 || rk == 9 ? arrs_core_name(sh, name, rk == 9)
                                             : (rk == 5 || rk == 6) && sh.top.count(name) == 0 && sh.defined.count(name) == 0 &&
                                                   sh.native_names.count(name) == 0;
        // (ARRAY_NEW: `Array.new(n) { }` runs its block before it returns too)
        const bool array_new = block_reg(call.args[0], n, k) == a && flow_array_new(body, insns, i + 1);
        if (n != 15 && k == 0 && block_reg(call.args[0], n, k) == a &&
            ((core && kFlowRunsNow.count(name) != 0) || array_new) && block_inert(blk)) {
          blocks.insert(&blk);
          for (const mrb::Insn &r : decode_lowered(blk)) {
            if (r.op == mrb::OP_GETIV && s.set.count(sym_at(blk, r.args.at(1), r.pc)) == 0) bad[&blk].insert(r.pc);
          }
        } else if (g_init_free_blocks && block_self_free(blk)) {
          // (INIT_FREE_BLOCKS: nothing to hand on, whatever the send does with the block)
        } else {
          blocks_out.insert(&blk);
          escape("a block");
        }
        // (the block may set the registers of this body, and the call leaves nothing above its receiver)
        s.regs.clear();
        reach(i + 2, s);
        next = false;
      } else if (in.op == mrb::OP_SUPER && top) {
        const std::set<std::string> &more = super_set(id);
        if (!s.esc) s.sure.insert(more.begin(), more.end());
        s.set.insert(more.begin(), more.end());
        escape("super");  // (the superclass's initialize may have given self away)
        s.regs.clear();
      } else if (in.op == mrb::OP_JMPUW) {
        failed = true;
      } else if (in.op == mrb::OP_ARGARY || in.op == mrb::OP_KEY_P || in.op == mrb::OP_KARG || in.op == mrb::OP_KEYEND) {
        s.regs.clear();  // (the arguments of the method: no self among them)
      } else if (in.op == mrb::OP_GETCONST || in.op == mrb::OP_GETMCNST || in.op == mrb::OP_GETGV || in.op == mrb::OP_LOADL ||
                 in.op == mrb::OP_NOP) {
        if (in.op != mrb::OP_NOP) s.regs.erase(a);
      } else if (plain_op(in)) {
        s.regs.clear();  // (an operator, an index, a destructuring: what it sets is not followed)
      } else {
        escape("an instruction that holds self");
        s.regs.clear();
        if (in.op == mrb::OP_BLOCK || in.op == mrb::OP_LAMBDA || in.op == mrb::OP_METHOD) {
          s.open = true;
          if (in.args.at(1) < body.reps.size()) blocks_out.insert(&body.reps[in.args[1]]);
        }
        if (in.op == mrb::OP_RETSELF) leave(s);
        if (ends_op(in.op)) next = false;
      }
      if (s.open) s.regs.clear();
      if (next) reach(i + 1, s);
    }
    return any && !failed;
  }
};

void flow_assured(const Shared &sh) {
  std::map<int, const mrb::Irep *> inits;
  std::set<int> twice;
  for (const mrb::Irep *body : sh.instance_defs) {
    const auto mn = sh.method_names.find(body);
    const auto sf = g_self_fact.find(body);
    if (mn == sh.method_names.end() || mn->second != "initialize" || sf == g_self_fact.end()) continue;
    if (!inits.emplace((sf->second - kTyObj) / 2, body).second) twice.insert((sf->second - kTyObj) / 2);
  }
  // (an initialize of a module, or of a class the chains do not have, may be the one a `super` or a class without its own
  // runs: then nothing is counted from above)
  bool foreign_init = false;
  if (const auto named = sh.methods_named.find("initialize"); named != sh.methods_named.end()) {
    for (const int m : named->second) {
      const std::string home = flow_home(sh, m);
      foreign_init = foreign_init || (g_class_chain.count(home) == 0 && kCoreSuper.count(home) == 0);
    }
  }
  InitWalk walk(sh);
  walk.why = std::getenv("MRBBC_FLOW_INIT");
  std::set<const mrb::Irep *> walked, undone;  // every body a walk entered; those of a walk that failed
  std::map<int, std::set<std::string>> own;
  static const std::set<std::string> none;
  std::function<const std::set<std::string> &(int, int)> of = [&](int id, int depth) -> const std::set<std::string> & {
    if (const auto it = own.find(id); it != own.end()) return it->second;
    // (a prepended module's initialize runs in place of the class's own)
    if (foreign_init && !g_prepends.empty()) return none;
    std::set<std::string> set;
    const auto chain = g_class_chain.find(g_fact_classes[static_cast<std::size_t>(id)]);
    const int up = chain == g_class_chain.end() || chain->second.size() < 2 || kCoreSuper.count(chain->second[1]) != 0 || depth > 64 ||
                           foreign_init
                       ? -1
                       : fact_class(chain->second[1]);
    const auto init = inits.find(id);
    if (init == inits.end()) {
      if (up >= 0) set = of(up, depth + 1);
    } else if (twice.count(id) == 0 && init->second->catches.empty()) {
      // (a body with a rescue or an ensure may leave a store undone and go on: nothing of it is counted)
      const mrb::Irep &body = *init->second;
      const bool was_failed = walk.failed;
      const long was_budget = walk.budget;
      const int was_id = walk.id;
      const std::vector<const mrb::Irep *> was_stack = walk.stack;
      const std::set<const mrb::Irep *> was_bodies = walk.bodies;
      const std::function<const std::set<std::string> &(int)> was_super = walk.super_set;
      walk.failed = false;
      walk.budget = 100000;
      walk.stack = {&body};
      walk.bodies = {&body};
      walk.id = id;
      walk.super_set = [&of, up, depth](int) -> const std::set<std::string> & { return up < 0 ? none : of(up, depth + 1); };
      const std::vector<mrb::Insn> &insns = decode_lowered(body);
      std::vector<std::size_t> starts{0};
      Params p;
      if (!insns.empty() && insns[0].op == mrb::OP_ENTER && body_params(body, p)) {
        // (an initialize with optional parameters starts with a jump table, one entry more than it has of them)
        starts.clear();
        for (long j = 0; j <= p.opt; ++j) starts.push_back(static_cast<std::size_t>(1 + j));
        if (!InitWalk::opt_table(body, p)) walk.failed = true;
      }
      InitState out;
      if (!walk.failed && walk.run(body, InitState{}, starts, true, out)) set = out.sure;
      walked.insert(walk.bodies.begin(), walk.bodies.end());
      if (walk.failed) undone.insert(walk.bodies.begin(), walk.bodies.end());
      walk.failed = was_failed;
      walk.budget = was_budget;
      walk.id = was_id;
      walk.stack = was_stack;
      walk.bodies = was_bodies;
      walk.super_set = was_super;
    }
    return own[id] = set;
  };
  for (std::size_t id = 0; id < g_flow.related.size(); ++id) {
    if (g_flow.covered.count(static_cast<int>(id)) == 0) continue;
    std::set<std::string> all = of(static_cast<int>(id), 0);
    const std::string &cls = g_fact_classes[id];
    for (const int d : g_flow.related[id]) {
      const std::vector<std::string> &chain = g_class_chain.at(g_fact_classes[static_cast<std::size_t>(d)]);
      if (static_cast<std::size_t>(d) == id || std::count(chain.begin(), chain.end(), cls) == 0) continue;  // (a superclass)
      const std::set<std::string> &sub = of(d, 0);
      for (auto it = all.begin(); it != all.end();) it = sub.count(*it) != 0 ? std::next(it) : all.erase(it);
    }
    for (const std::string &iv : all) g_flow.assured.insert({static_cast<int>(id), iv});
  }
  // every body walked, and every block under one, reads a variable as nil-or-kind unless a whole walk saw it set before
  for (const mrb::Irep *body : walked) {
    for (const mrb::Irep *irep : irep_tree(*body)) g_flow.init.insert(irep);
    if (undone.count(body) == 0) g_flow.init_read[body] = walk.bad[body];
  }
  for (const mrb::Irep *blk : walk.blocks) {
    const auto home = sh.frame_owner.find(blk);
    if (walk.blocks_out.count(blk) == 0 && home != sh.frame_owner.end() && undone.count(home->second) == 0)
      g_flow.init_read[blk] = walk.bad[blk];
  }
}

// The builtins that call a Symbol they are given (their first argument alone for the last two)
const std::set<std::string> kFlowBySymbol = {"inject", "reduce", "to_enum", "enum_for"};

// Whether register reg of body only ever holds a literal or a parameter whose callers have the test below: the block, and any
// one of a method of a kFlowBySymbol name. names gets the Symbols.
bool flow_param_value(const Shared &sh, const mrb::Irep *body, std::uint32_t reg, std::set<std::uint32_t> &seen,
                      std::set<std::string> &names) {
  if (body == nullptr || sh.method_ids.count(body) == 0) return false;
  if (!seen.insert(reg).second) return true;
  std::function<bool(const mrb::Irep &)> set_by_block = [&](const mrb::Irep &ir) {
    for (const mrb::Irep &rep : ir.reps) {
      for (const mrb::Insn &w : decode_lowered(rep)) {
        if (w.op == mrb::OP_SETUPVAR && w.args.at(1) == reg) return true;
      }
      if (set_by_block(rep)) return true;
    }
    return false;
  };
  if (set_by_block(*body)) return false;
  bool written = false;
  for (const mrb::Insn &w : decode_lowered(*body)) {
    const auto def = reg_use(w).def;
    if (w.op == mrb::OP_ENTER || std::count(def.begin(), def.end(), reg) == 0) continue;
    written = true;
    if (w.op == mrb::OP_LOADSYM) names.insert(sym_at(*body, w.args.at(1), w.pc));
    if (w.op == mrb::OP_LOADSYM || w.op == mrb::OP_LOADNIL) continue;
    if (w.op != mrb::OP_MOVE || !flow_param_value(sh, body, w.args.at(1), seen, names)) return false;
  }
  if (written) return true;  // (a local: nil before its first write)
  const auto mn = sh.method_names.find(body);
  const long slot = params_of(*body).block_slot();
  return static_cast<long>(reg) == slot ||
         (reg >= 1 && static_cast<long>(reg) < slot && mn != sh.method_names.end() && kFlowBySymbol.count(mn->second) != 0);
}

// Whether the value a call reads from register r at insns[i] may be a Symbol that no literal gives, which the runtime then calls
// as a method (`&sym`, inject(sym)): anything but a literal and what flow_param_value
// takes. names gets the Symbols the literals give.
bool flow_unknown_symbol(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t i,
                         std::uint32_t r, std::set<std::string> &names) {
  const std::set<std::size_t> landing = landing_pcs(irep, insns);
  std::set<std::uint32_t> seen;
  for (std::size_t j = i; j-- > 0;) {
    if (landing.count(insns[j + 1].pc) != 0) return true;
    const mrb::Insn &w = insns[j];
    if (is_jump_op(w.op) || w.args.empty()) return true;
    if (w.args[0] != r) {
      if (is_send(w.op) && w.args[0] < r) return true;  // (it leaves nothing known above its receiver)
      continue;
    }
    long long v = 0;
    if (w.op == mrb::OP_LOADSYM) names.insert(sym_at(irep, w.args.at(1), w.pc));
    if (w.op == mrb::OP_SYMBOL && w.args.at(1) < irep.pool.size()) names.insert(irep.pool[w.args[1]].s);
    if (w.op == mrb::OP_BLOCK || w.op == mrb::OP_LAMBDA || w.op == mrb::OP_LOADSYM || w.op == mrb::OP_LOADNIL ||
        w.op == mrb::OP_BLKPUSH || w.op == mrb::OP_SYMBOL || w.op == mrb::OP_LOADL || w.op == mrb::OP_ARRAY ||
        w.op == mrb::OP_ARRAY2 || w.op == mrb::OP_HASH || w.op == mrb::OP_STRING || loadi_value(w, v))
      return false;
    if (w.op == mrb::OP_MOVE) return !flow_param_value(sh, &irep, w.args.at(1), seen, names);
    // `__method__` of a program that defines none: the lowering's literal, the name of the method the body is of or is a
    // block of, or nil (lower_irep's Kernel#__method__)
    if ((w.op == mrb::OP_SSEND0 || (w.op == mrb::OP_SSEND && w.args.at(2) == 0)) && sh.defined.count("__method__") == 0 &&
        sym_at(irep, w.args.at(1), w.pc) == "__method__") {
      const auto blk = sh.block_method.find(&irep);
      const mrb::Irep *home = sh.method_ids.count(&irep) != 0 ? &irep : blk != sh.block_method.end() ? blk->second : nullptr;
      if (const auto mn = sh.method_names.find(home); home != nullptr && mn != sh.method_names.end()) names.insert(mn->second);
      return false;
    }
    if (w.op == mrb::OP_GETUPVAR) {
      const mrb::Irep *up = &irep;
      for (std::uint32_t level = 0; level <= w.args.at(2) && up != nullptr; ++level) {
        const auto made = sh.creator.find(up);
        up = made == sh.creator.end() ? nullptr : made->second;
      }
      return !flow_param_value(sh, up, w.args.at(1), seen, names);
    }
    return true;
  }
  return true;
}

// The last name of the constant every path to insns[i] has in register r, or "" (the receiver of a `X.new(...)`)
std::string flow_const_name(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t i, std::uint32_t r) {
  std::size_t d = i;
  while (d > 0) {
    const auto def = reg_use(insns[--d]).def;
    if (std::count(def.begin(), def.end(), r) == 0) continue;
    if (insns[d].op != mrb::OP_GETCONST && insns[d].op != mrb::OP_GETMCNST) return std::string();
    // nothing outside of insns[d+1..i] jumps into it
    auto inside = [&](std::size_t pc) { return pc > insns[d].pc && pc <= insns[i].pc; };
    for (const mrb::Catch &h : irep.catches) {
      if (inside(h.target)) return std::string();
    }
    for (const mrb::Insn &w : insns) {
      if (inside(w.pc) && w.pc != insns[i].pc) continue;
      if ((w.op == mrb::OP_JMP || w.op == mrb::OP_JMPUW) && inside(jump_target(w, s16(w.args.at(0))))) return std::string();
      if ((w.op == mrb::OP_JMPIF || w.op == mrb::OP_JMPNOT || w.op == mrb::OP_JMPNIL) && inside(jump_target(w, s16(w.args.at(1)))))
        return std::string();
    }
    return sym_at(irep, insns[d].args.at(1), insns[d].pc);
  }
  return std::string();
}

// The sends flow_refusal refuses by their name: a call by a name or of a body the lowering does not see, a store of an
// instance variable it does not see, an object no initialize made
const std::set<std::string> kFlowComputed = {
    "send", "__send__", "public_send", "method", "public_method", "instance_method", "public_instance_method", "unbind",
    "singleton_method", "define_method", "define_singleton_method", "instance_variable_set", "remove_instance_variable",
    "allocate", "each_object", "eval", "instance_eval", "instance_exec", "class_eval", "class_exec", "module_eval",
    "module_exec", "binding", "callcc"};

// COMPUTED_SEND_GUARD: the names a computed send may not select in a program whose facts allow for computed sends
// (mrbbc_send_guard_init; the runtime refuses them where it looks a computed name up). They are the names the flow reads at
// the sends that spell them, which a computed send does not:
//  - strict, refused whatever method the receiver has of the name: flow_refusal's own names (kFlowComputed, kFlowBySymbol
//    and to_proc, which it refuses or checks the arguments of whoever defines them), and initialize, whose parameters have
//    the kinds the `new` sites give;
//  - the others, refused when the receiver has no method of the program's of the name (one it has is a method as any
//    other, flow_send_names): the builtins that load code (flow_refusal's loads), make an object (new: Class#new, and
//    Struct's and Class's, which make classes), change a class's ancestors or define accessors at run time (the class
//    chains and the accessors the facts read are those of the program's text), and hand out an instance variable's value
//    under a computed name.
std::vector<std::string> flow_guard_names(bool strict) {
  std::set<std::string> out;
  if (strict) {
    out = kFlowComputed;
    out.insert(kFlowBySymbol.begin(), kFlowBySymbol.end());
    out.insert({"to_proc", "initialize", "alias_method"});
  } else {
    out = {"require", "require_relative", "load", "autoload", "new", "include", "extend", "prepend", "attr", "attr_reader",
           "attr_writer", "attr_accessor", "instance_variable_get"};
  }
  return std::vector<std::string>(out.begin(), out.end());
}
bool flow_guarded_name(const std::string &name) {
  for (const bool strict : {true, false}) {
    const std::vector<std::string> names = flow_guard_names(strict);
    if (std::binary_search(names.begin(), names.end(), name)) return true;
  }
  return false;
}

// ITER_PARAMS (docs/notes/mrbbc-pathb.md, "Type flow"): the kind of what the builtin of the call at `at` gives its block,
// when it is an Integer: Integer#times, upto, downto and step of a receiver (and for step a limit and a step) proved
// Integers, and an element of a Range literal made just before with two Integer ends. Small when every one of them is. The
// caller has found that the call runs the builtin and nothing of the program's; tf has the facts before each instruction.
template <class Facts>
int flow_yielded_int(const Shared &sh, const std::vector<mrb::Insn> &insns, const std::set<std::size_t> &landing, std::size_t at,
                     const std::string &name, int recv, const Facts &tf) {
  const mrb::Insn &call = insns[at];
  const std::uint32_t a = call.args.at(0);
  const unsigned n = call.args.at(2) & 0x0f;
  bool small = true, waiting = false;  // (waiting: an operand is not known yet, so neither is what is yielded)
  auto integer = [&](std::size_t i, std::uint32_t r) {
    const auto it = tf[i].find(r);
    const int k = it == tf[i].end() ? static_cast<int>(kTyNone) : it->second;
    waiting = waiting || k == kTyBot;
    small = small && (k == kTySmall || k == kTyBot);
    return k == kTyInt || k == kTySmall || k == kTyBot;
  };
  auto yields = [&] { return waiting ? static_cast<int>(kTyBot) : small ? static_cast<int>(kTySmall) : static_cast<int>(kTyInt); };
  const int plain = ty_strip_nil(recv);
  if (plain == kTyRng) {
    if (!flow_class_core(sh, "each", "Range")) return kTyNone;  // (Enumerable's methods yield what each does)
    const std::size_t made = flow_made_at(insns, landing, at, a);
    if (made == static_cast<std::size_t>(-1) || (insns[made].op != mrb::OP_RANGE_INC && insns[made].op != mrb::OP_RANGE_EXC))
      return kTyNone;
    const std::uint32_t r = insns[made].args.at(0);
    return integer(made, r) && integer(made, r + 1) ? yields() : static_cast<int>(kTyNone);
  }
  if (plain != kTyInt && plain != kTySmall) return kTyNone;
  small = plain == kTySmall;
  if (name == "times" && n == 0) return small ? kTySmall : kTyInt;
  // (a limit of another kind: upto and downto still count from the receiver in steps of one, past the small range too)
  if ((name == "upto" || name == "downto") && n == 1) return integer(at, a + 1) ? yields() : static_cast<int>(kTyInt);
  if (name == "step" && (n == 1 || n == 2)) {
    for (unsigned q = 1; q <= n; ++q) {
      if (!integer(at, a + q)) return kTyNone;  // (a Float step or limit makes Floats)
    }
    return yields();
  }
  return kTyNone;
}

// COMPUTED_SEND_GUARD: the methods a computed send to a receiver of kind recv may select with argc arguments (-1: any
// number, a splat or keywords): those the receiver may have (flow_targets) of every name, or of the names the send's name
// is one of (names; "" alone: any), that take the count. A strict guarded name selects none: the runtime refuses it.
std::vector<int> flow_send_names(const Shared &sh, int recv, const std::set<std::string> &names, long argc) {
  static const std::vector<std::string> strict = flow_guard_names(true);
  const bool any = names.count(std::string()) != 0;
  std::vector<int> out;
  // (a number or a boolean: a class with no subclass that has instances, and no singleton methods)
  const int plain = ty_strip_nil(recv);
  const bool core = plain == kTyInt || plain == kTySmall || plain == kTyFlt || plain == kTyBool;
  auto of_name = [&](const std::string &name) {
    if (std::binary_search(strict.begin(), strict.end(), name)) return;
    for (const int m : flow_targets(sh, recv, name)) {
      // (a core value has no method of the program's own classes)
      if (const auto own = g_flow.owner.find(m);
          core && own != g_flow.owner.end() && kCoreSuper.count(g_fact_classes[static_cast<std::size_t>(own->second)]) == 0)
        continue;
      bool takes = argc < 0 || m < 0 || static_cast<std::size_t>(m) >= sh.methods.size();
      if (const auto acc = sh.accessors.find(m); !takes && acc != sh.accessors.end()) {
        takes = argc == (acc->second.second ? 1 : 0);
      } else if (!takes) {
        // (a body with no ENTER takes any number; a Hash may be the keywords)
        const mrb::Irep *body = sh.methods[static_cast<std::size_t>(m)];
        Params p;
        takes = body == nullptr || !body_params(*body, p) ||
                (argc >= p.req + p.post && (p.rest != 0 || argc <= p.req + p.opt + p.post + (p.kd != 0 || p.kdict ? 1 : 0)));
      }
      if (takes) out.push_back(m);
    }
  };
  if (any) {
    for (const auto &named : sh.methods_named) of_name(named.first);
  } else {
    for (const std::string &name : names) of_name(name);
  }
  return out;
}

// RUNTIME_READERS: whether the program's accessors of names known at run time are readers alone, each made in the body of a
// class of the program's (or in a block of the body that runs with the class as self): g_flow.dyn_classes gets the classes.
// A reader made anywhere else (a method's or a module's body, a `class <<` body, a receiver other than self, a computed
// send of attr_reader) is on a class the lowering does not know.
// A site in a `def self.name` of such a class's body (or a block of it with the method's self) is one too: self there is
// the class or a subclass of it, never a singleton class.
// RUNTIME_WRITERS: with a writer among them (attr_writer, attr_accessor), a store of no known kind to any variable of
// those classes (g_flow.ivar_any, as an instance_variable_set of a computed name in self).
bool flow_dyn_readers(const Shared &sh) {
  if (sh.dyn_other_scope || sh.dyn_attr_send || sh.dyn_attr_ireps.empty()) return false;
  std::map<const mrb::Irep *, std::string> self_defs;
  for (const auto &entry : g_binding.singletons) {
    for (const mrb::Irep *body : entry.second) self_defs.emplace(body, entry.first.first);
  }
  std::set<int> classes;
  for (const mrb::Irep *irep : sh.dyn_attr_ireps) {
    const auto home = sh.frame_owner.find(irep);
    const mrb::Irep *top = home == sh.frame_owner.end() ? irep : home->second;
    if (top != irep && (sh.block_unsafe_all || sh.block_unsafe.count(irep) != 0)) return false;
    std::string name;
    if (const auto def = self_defs.find(top); def != self_defs.end()) {
      name = def->second;
    } else {
      if (std::count(sh.classes.begin(), sh.classes.end(), top) == 0 || sh.sclass_bodies.count(top) != 0) return false;
      const auto lex = sh.lexical.find(top);
      if (lex == sh.lexical.end() || lex->second.empty()) return false;
      for (char ch : lex->second) name += ch == '|' ? ':' : ch;
    }
    if (g_class_chain.count(name) == 0 || kCoreSuper.count(name) != 0) return false;
    classes.insert(fact_class(name));
  }
  g_flow.dyn_classes = classes;
  g_flow.dyn_writers = sh.dyn_writer >= 0;
  if (g_flow.dyn_writers) g_flow.ivar_any.insert(classes.begin(), classes.end());
  return true;
}

// IVAR_SET: the classes self may be an instance of in body (a method's or a block of it that runs with the method's self), into
// g_flow.ivar_any: the method's class, or for a method of a module every class that has the module among its ancestors
// or a mixin the lowering could not name, in a program that extends no object. False when self is not known so.
bool flow_ivar_set_self(const Shared &sh, const std::vector<const mrb::Irep *> &all, const mrb::Irep *body) {
  const auto home = sh.frame_owner.find(body);
  const mrb::Irep *top = home == sh.frame_owner.end() ? body : home->second;
  if (top != body && (sh.block_unsafe_all || sh.block_unsafe.count(body) != 0)) return false;
  if (const auto sf = g_self_fact.find(top); sf != g_self_fact.end() && sh.instance_defs.count(top) != 0) {
    g_flow.ivar_any.insert((sf->second - kTyObj) / 2);
    return true;
  }
  const auto id = sh.method_ids.find(top);
  const auto in_body = sh.method_class.find(top);
  if (id == sh.method_ids.end() || in_body == sh.method_class.end() || sh.singleton_bodies.count(top) != 0 ||
      sh.sclass_bodies.count(in_body->second) != 0 ||
      std::count(sh.module_bodies.begin(), sh.module_bodies.end(), in_body->second) == 0)
    return false;
  const std::string mod = flow_home(sh, id->second);
  if (mod.empty() || g_class_chain.count(mod) != 0) return false;
  for (const mrb::Irep *irep : all) {
    for (const mrb::Insn &in : decode_lowered(*irep)) {
      if ((is_send(in.op) || in.op == mrb::OP_LOADSYM) && sym_at(*irep, in.args.at(1), in.pc) == "extend") return false;
    }
  }
  for (const auto &chain : g_class_chain) {
    bool unknown = false;
    if (flow_ancestors(chain.first, unknown).count(mod) != 0 || unknown) g_flow.ivar_any.insert(fact_class(chain.first));
  }
  return true;
}

// Why the program has no type flow, or null. Facts need every call and every store of an instance variable to be code the
// lowering sees: no method called by a computed name (send, a Symbol made at run time given as a block or to inject), no
// reflection on instance variables, and for a program with natives the names their sources spell (--native-names).
// Natives, Marshal and another image's code are why --type-flow-in names the classes: only the program handles those.
const char *flow_refusal(const Shared &sh, const std::vector<const mrb::Irep *> &all, const LowerOptions &options,
                         std::set<std::string> &names) {
  if (!g_type_flow || g_module_mode || !g_direct_static_sends) return "off";
  if (sh.direct_disabled || g_self_fact.empty()) return "a rebinding of methods";
  if (g_subclass_unknown || g_chain_unknown_global) return "a class not known";
  if (sh.dm_id >= 0 || ((sh.dyn_reader >= 0 || sh.dyn_writer >= 0) && !flow_dyn_readers(sh))) return "methods defined at run time";
  // ALIAS_BY_NAME: an alias of a name the flow reads at the sends that spell it (the guarded names, and the loads) is that
  // call under a name the flow does not read; so is an alias of such an alias. An alias_method the lowering does not read
  // the two names of (computed names, another receiver's) may be one, and gives a body a name no send of it was read under.
  auto by_name = [&](const std::string &old) {
    return flow_guarded_name(old) || old == "require" || old == "require_relative" || old == "load" || old == "autoload" ||
           old == "alias_method";
  };
  {
    std::set<std::string> bad;
    for (bool more = true; more;) {
      more = false;
      for (const auto &al : sh.aliases) {
        if ((by_name(al.second) || bad.count(al.second) != 0) && bad.insert(al.first).second) more = true;
      }
    }
    if (!bad.empty()) return "an alias of a call by name";
  }
  if ((sh.defined.count("method_missing") != 0 || sh.native_names.count("method_missing") != 0) && !flow_mm_local(sh))
    return "method_missing";
  const bool named = options.native_names_given && !sh.native_owners.empty() && !options.type_flow_in.empty();
  if (!sh.native_names.empty() && !named) return "natives of unknown calls";
  const std::set<std::string> &computed = kFlowComputed;
  const bool guard = g_send_guard && g_static_dyn_sends;
  static const std::set<std::string> sends = {"send", "__send__", "public_send"};
  std::set<std::string> computed_names;
  // (a self call: x.load is Marshal's or the program's own. With MRBBC_CLOSED_REQUIRES every file a require names is compiled in, as
  // rebinding_prepare has it, so only Kernel's load brings in code: a program's own load is no such thing)
  const bool closed_requires = std::getenv("MRBBC_CLOSED_REQUIRES") != nullptr;
  const std::set<std::string> loads = closed_requires ? (sh.defined.count("load") != 0 ? std::set<std::string>{}
                                                                                       : std::set<std::string>{"load"})
                                                      : std::set<std::string>{"require", "require_relative", "load", "autoload"};
  for (const mrb::Irep *irep : all) {
    const std::vector<mrb::Insn> &insns = decode_lowered(*irep);
    for (std::size_t i = 0; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      if ((in.op == mrb::OP_SSEND || in.op == mrb::OP_SSEND0 || in.op == mrb::OP_SSENDB) &&
          loads.count(sym_at(*irep, in.args.at(1), in.pc)) != 0)
        return "code loaded at run time";
      if (in.op == mrb::OP_ALIAS && by_name(sym_at(*irep, in.args.at(1), in.pc))) return "an alias of a call by name";
      if (is_send(in.op)) {
        const std::string name = sym_at(*irep, in.args.at(1), in.pc);
        if (name == "alias_method") {
          std::string fresh, old;
          const bool read = in.op == mrb::OP_SSEND && (in.args.at(2) & 0x0f) == 2 && ((in.args[2] >> 4) & 0x0f) == 0 &&
                            alias_method_names(*irep, insns, i, fresh, old);
          if (!read) return "an alias of a computed name";
          if (by_name(old)) return "an alias of a call by name";
        }
        // (type_class_prepare's blockless_raising_eval: an eval with no block runs no Ruby)
        const bool raises = in.op != mrb::OP_SENDB && in.op != mrb::OP_SSENDB &&
                            (name == "eval" || name == "instance_eval" || name == "class_eval" || name == "module_eval");
        // IVAR_SET: instance_variable_set of a literal name leaves the variables of that name with no kind, in every
        // class; of a computed name in self, every variable of the classes self may be of. Any other receiver's class
        // is the fixpoint's to find (g_flow.ivar_sites).
        if (name == "instance_variable_set" && (in.op == mrb::OP_SEND || in.op == mrb::OP_SSEND) && in.args.at(2) == 2) {
          std::string lit;
          if (literal_name(*irep, insns, i, in.args[0] + 1, lit)) {
            if (lit.size() > 1 && lit[0] == '@' && lit[1] != '@') {
              g_flow.ivar_none.insert(lit);
              continue;
            }
          } else {
            if (in.op != mrb::OP_SSEND || !flow_ivar_set_self(sh, all, irep)) g_flow.ivar_sites.insert({irep, in.pc});
            continue;
          }
        }
        // METHOD_LITERAL: `method(:name)` of a literal name that only methods of the program have. The Method object runs
        // one of them, on a receiver and with arguments the facts do not follow, as a `&:name` does: the name is open.
        if ((name == "method" || name == "public_method") && (in.op == mrb::OP_SEND || in.op == mrb::OP_SSEND) &&
            in.args.at(2) == 1) {
          std::string lit;
          // (METHOD_BUILTIN: or a builtin's that reads or stores an element, compares or counts: the Method runs it
          // on the receiver, whose Array the fixpoint gives up as for any call it does not know, or a method of the
          // program's of the name)
          static const std::set<std::string> plain = {"[]", "[]=", "<<", "push", "fetch", "key?", "include?", "size", "length",
                                                      "+", "-", "*", "/", "%", "==", "<", ">", "<=", ">=", "<=>", "to_s",
                                                      "to_i", "inspect"};
          if (literal_name(*irep, insns, i, in.args[0] + 1, lit) &&
              ((sh.methods_named.count(lit) != 0 && !mruby_builtin_name(lit)) || plain.count(lit) != 0) &&
              sh.native_names.count(lit) == 0 && computed.count(lit) == 0 && kFlowBySymbol.count(lit) == 0 && lit != "to_proc" &&
              lit != "new" && lit != "initialize") {
            names.insert(lit);
            continue;
          }
          // METHOD_COMPUTED: `method(name)` of a name no literal gives is a computed send made later, by the Method's
          // callers: the methods the name may select take anything (the fixpoint's send_sites) and the runtime refuses
          // a guarded name where it makes the Method (mrbbc_method_new).
          if (guard && name == "method" && !literal_name(*irep, insns, i, in.args[0] + 1, lit)) {
            g_flow.send_sites[{irep, in.pc}] = {std::string()};
            g_flow.method_sites.insert({irep, in.pc});
            continue;
          }
        }
        if (const auto at = computed.find(name); at != computed.end() && !raises) {
          // (the prelude's own inject sends the Symbol it was given, which its calls have tested)
          const auto home = sh.frame_owner.find(irep);
          const mrb::Irep *body = home == sh.frame_owner.end() ? irep : home->second;
          const auto mn = sh.method_names.find(body);
          const auto lex = sh.lexical.find(body);
          const bool given = sends.count(name) != 0 && mn != sh.method_names.end() && kFlowBySymbol.count(mn->second) != 0 &&
                             lex != sh.lexical.end() && (lex->second == "Enumerable" || lex->second == "Array");
          if (!given) {
            // COMPUTED_SEND_GUARD: a send of a name no literal gives. The methods it may select take anything
            // (flow_send_names) and the runtime refuses the guarded names. A name that is one of a few literals
            // (reaching_names, which the lowering may bind without the runtime's lookup) is none of the guarded ones.
            std::string lit;
            std::set<std::string> reach;
            const bool family = guard && sends.count(name) != 0 && (in.op == mrb::OP_SEND || in.op == mrb::OP_SSEND ||
                                                                    in.op == mrb::OP_SENDB || in.op == mrb::OP_SSENDB);
            if (!family || (in.args.at(2) & 0x0f) == 0) return at->c_str();
            if ((in.args[2] & 0x0f) != 15 && literal_name(*irep, insns, i, in.args[0] + 1, lit)) {
              // LITERAL_SEND: the one name the send selects (type_class_prepare's static_literal_send)
              if (flow_guarded_name(lit)) return at->c_str();
              reach = {lit};
            } else if ((in.args[2] & 0x0f) != 15 && reaching_names(*irep, insns, i, in.args[0] + 1, reach)) {
              for (const std::string &s : reach) {
                if (flow_guarded_name(s)) return at->c_str();
              }
            } else {
              reach = {std::string()};
            }
            g_flow.send_sites[{irep, in.pc}] = reach;
          }
        }
        const bool zero = in.op == mrb::OP_SEND0 || in.op == mrb::OP_SSEND0;
        const unsigned n = zero ? 0 : in.args.at(2) & 0x0f, k = zero ? 0 : (in.args.at(2) >> 4) & 0x0f;
        if ((in.op == mrb::OP_SENDB || in.op == mrb::OP_SSENDB) &&
            flow_unknown_symbol(sh, *irep, insns, i, block_reg(in.args[0], n, k), names))
          return "a computed block argument";
        // (a self call that finds the program's method on its class's chain is no builtin's)
        bool own = false;
        const auto self = g_self_fact.find(irep);
        const auto named_so = sh.methods_named.find(name);
        if (in.op == mrb::OP_SSEND && self != g_self_fact.end() && kFlowBySymbol.count(name) != 0 && named_so != sh.methods_named.end()) {
          const std::vector<std::string> &chain =
              g_class_chain.at(g_fact_classes.at(static_cast<std::size_t>((self->second - kTyObj) / 2)));
          for (const int m : named_so->second) {
            const int home = flow_owner(sh, m);
            own = own || (home >= 0 && std::count(chain.begin(), chain.end(), g_fact_classes[static_cast<std::size_t>(home)]) != 0);
          }
        }
        if (name == "to_proc") return "a computed Symbol";
        if (kFlowBySymbol.count(name) != 0 && !own) {
          if (n == 15) return "a computed Symbol";
          const unsigned last = name == "to_enum" || name == "enum_for" ? std::min(n, 1u) : n;  // (then the method's arguments)
          for (unsigned r = 1; r <= last; ++r) {
            if (flow_unknown_symbol(sh, *irep, insns, i, in.args[0] + r, names)) return "a computed Symbol";
          }
        }
      }
      if (in.op == mrb::OP_LOADSYM && (computed.count(sym_at(*irep, in.args.at(1), in.pc)) != 0 ||
                                       kFlowBySymbol.count(sym_at(*irep, in.args.at(1), in.pc)) != 0 ||
                                       sym_at(*irep, in.args.at(1), in.pc) == "to_proc"))
        computed_names.insert(sym_at(*irep, in.args.at(1), in.pc));
      if ((in.op == mrb::OP_GETCONST || in.op == mrb::OP_GETMCNST) && sym_at(*irep, in.args.at(1), in.pc) == "Marshal" &&
          !named)
        return "Marshal";
    }
  }
  // (`&:send` calls a method by a name it is given)
  for (const std::string &name : names) {
    if (computed_names.count(name) != 0) return "a computed call";
  }
  return nullptr;
}

void type_flow_prepare(Shared &sh, const mrb::Irep &root, const LowerOptions &options) {
  g_flow = TypeFlow{};
  g_arrs = ArraySites{};
  g_sflow = StructFlow{};
  g_flow_sh = &sh;
  g_flow_off = nullptr;
  const std::vector<const mrb::Irep *> all = irep_tree(root);
  std::set<std::string> open;  // the names some code the facts do not model may call with arguments of its own
  g_flow_off = flow_refusal(sh, all, options, open);
  if (g_flow_off != nullptr) {
    if (g_type_flow && !options.type_flow_in.empty()) std::fprintf(stderr, "type_flow: off (%s)\n", g_flow_off);
    return;
  }
  bool no_complex = false;
  if (sh.gems != nullptr) {
    for (const std::string &h : sh.gems->hidden_classes()) no_complex = no_complex || h == "Complex";
  }
  TypeFlow &fl = g_flow;

  auto within = [](const std::string &scope, const std::vector<std::string> &roots) {
    for (const std::string &in : roots) {
      if (scope.compare(0, in.size(), in) != 0) continue;
      if (scope.size() == in.size() || scope[in.size()] == ':' || scope[in.size()] == '|') return true;
    }
    return false;
  };
  auto covered = [&](const std::string &scope) { return options.type_flow_in.empty() || within(scope, options.type_flow_in); };
  // the program's classes whose instances the program alone makes: below Object, not through a core class
  for (const auto &kv : g_class_chain) fact_class(kv.first);
  fl.related.resize(g_fact_classes.size());
  auto plain = [&](const std::vector<std::string> &chain) {
    for (const std::string &s : chain) {
      if (kCoreSuper.count(s) != 0 ? s != "Object" && s != "BasicObject"
                                   : !covered(s) || g_const_set_names.count(last_name_segment(s)) != 0)
        return false;
    }
    return kCoreSuper.count(chain[0]) == 0;
  };
  for (const auto &a : g_class_chain) {
    if (kCoreSuper.count(a.first) != 0) continue;
    const int id = fact_class(a.first);
    if (plain(a.second)) fl.covered.insert(id);
    for (const std::string &s : a.second) {
      if (kCoreSuper.count(s) != 0) continue;
      fl.related[static_cast<std::size_t>(id)].insert(fact_class(s));
      fl.related[static_cast<std::size_t>(fact_class(s))].insert(id);
    }
  }
  for (const auto &[name, ids] : sh.methods_named) {
    for (const int m : ids) {
      if (const int id = flow_owner(sh, m); id >= 0) fl.owner[m] = id;
    }
  }

  for (const char *hook : {"method_missing", "coerce", "method_added", "singleton_method_added", "method_removed", "method_undefined", "to_ary", "to_hash",
                           "respond_to_missing?", "prepended", "const_added", "deconstruct", "deconstruct_keys", "append_features",
                           "prepend_features", "extend_object"})
    open.insert(hook);
  // every name the runtime itself may call. (It makes objects of an exception's class alone, never a covered one, but for a
  // Class#new, which is a send of new)
  for (const char *name : mrbbc_runtime_names) {
    if (std::strcmp(name, "initialize") != 0 && std::strcmp(name, "new") != 0) open.insert(name);
  }
  for (const auto &al : sh.aliases) {
    open.insert(al.first);
    open.insert(al.second);
  }
  auto is_open = [&](const std::string &name) {
    // (a native makes instances of the classes it names only: native_owners, below)
    return open.count(name) != 0 || sh.top.count(name) != 0 ||
           (name != "initialize" && (options.native_names.count(name) != 0 || mruby_builtin_name(name)));
  };
  const bool new_open = !g_new_safe || open.count("new") != 0;
  // METHOD_MISSING: the classes whose instances may run one
  if (sh.defined.count("method_missing") != 0) {
    std::set<std::string> owners;
    for (const int m : sh.methods_named.at("method_missing")) owners.insert(flow_home(sh, m));
    for (const auto &chain : g_class_chain) {
      if (kCoreSuper.count(chain.first) != 0) continue;
      bool unknown = false;
      std::set<std::string> up = flow_ancestors(chain.first, unknown);
      bool has = unknown;  // (a mixin of no name may bring one)
      for (const std::string &home : owners) has = has || up.count(home) != 0;
      if (has) fl.mm_classes.emplace_back(chain.first, std::move(up));
    }
  }
  std::map<int, std::vector<int>> writer;  // an attr_writer's number -> the kind given it (one element)
  std::map<int, std::vector<int> *> params_of_method;
  std::set<int> loose;  // the methods that take more than their required parameters
  std::map<int, std::pair<std::map<std::string, int> *, long>> kw_of_method;  // -> the kinds, and the most positional arguments
  const char *open_why = std::getenv("MRBBC_FLOW_WHY");  // (with MRBBC_FLOW_STATS: why a name's parameters have no kinds)
  for (const auto &[name, ids] : sh.methods_named) {
    if (is_open(name)) {
      if (open_why != nullptr && name == open_why)
        std::fprintf(stderr, "type_flow: %s is open:%s%s%s%s\n", open_why, open.count(name) != 0 ? " the runtime's or an alias's" : "",
                     sh.top.count(name) != 0 ? " a top-level def" : "", options.native_names.count(name) != 0 ? " a native's" : "",
                     mruby_builtin_name(name) ? " a builtin's" : "");
      continue;
    }
    for (const int m : ids) {
      if (m < 0 || static_cast<std::size_t>(m) >= sh.methods.size()) continue;
      const mrb::Irep *def = sh.methods[static_cast<std::size_t>(m)];
      const auto lex = sh.lexical.find(def);
      if (def != nullptr && !covered(lex == sh.lexical.end() ? std::string() : lex->second)) continue;
      if (const auto acc = sh.accessors.find(m); acc != sh.accessors.end()) {
        if (acc->second.second) params_of_method[m] = &(writer[m] = {static_cast<int>(kTyBot)});
        continue;
      }
      const mrb::Irep *body = sh.methods[static_cast<std::size_t>(m)];
      if (body == nullptr || sh.pruned.count(body) != 0) continue;
      const Params p = params_of(*body);
      if (name == "initialize") {
        const auto own = fl.owner.find(m);
        if (new_open || own == fl.owner.end() || fl.covered.count(own->second) == 0) continue;
        bool native = false;
        for (const int d : fl.related[static_cast<std::size_t>(own->second)])
          native = native || sh.native_owners.count(last_name_segment(g_fact_classes[static_cast<std::size_t>(d)])) != 0;
        if (native) continue;
      }
      // the keyword parameters, each from the calls that name it (not of a method with a rest: a Hash after it may be them)
      if (p.kd != 0 && p.rest == 0 && p.post == 0) {
        std::map<std::string, int> &slots = fl.kw[body];
        for (const mrb::Insn &in : decode_lowered(*body)) {
          if (in.op == mrb::OP_KARG) slots[sym_at(*body, in.args.at(1), in.pc)] = kTyBot;
        }
        kw_of_method[m] = {&slots, p.req + p.opt};
      }
      // the leading required parameters take a call's first arguments whatever follows them (optional ones, a rest, keywords)
      if (p.req == 0 || p.post != 0) continue;
      if (p.opt != 0 || p.rest != 0 || p.kd != 0 || p.kdict) loose.insert(m);
      params_of_method[m] = &(fl.params[body] = std::vector<int>(static_cast<std::size_t>(p.req), static_cast<int>(kTyBot)));
    }
  }

  // The classes of the program a constant of a last name may hold. Any one the program does not assign holds one of that name,
  // or a native's class.
  std::map<std::string, std::vector<int>> const_class;
  std::set<std::string> assigned;
  bool const_known = sh.defined.count("const_missing") == 0;
  for (const auto &a : g_class_chain) {
    if (kCoreSuper.count(a.first) == 0) const_class[last_name_segment(a.first)].push_back(fact_class(a.first));
  }
  for (const mrb::Irep *irep : all) {
    for (const mrb::Insn &in : decode_lowered(*irep)) {
      if (in.op == mrb::OP_SETCONST || in.op == mrb::OP_SETMCNST)
        assigned.insert(last_name_segment(sym_at(*irep, in.args.at(1), in.pc)));
      if ((is_send(in.op) || in.op == mrb::OP_LOADSYM) && sym_at(*irep, in.args.at(1), in.pc) == "const_set") const_known = false;
    }
  }

  // self in the blocks of instance methods, and what a store of an instance variable without a known self rules out
  std::map<const mrb::Irep *, int> method_of;  // a body or a block of it -> the method's number
  struct Body {
    const mrb::Irep *irep;
    std::vector<mrb::Insn> insns;
    int self;
    bool apart;  // (--type-flow-apart)
    int cls;     // the class id self is, or a subclass of it, in a `def self.name` (-1: not known)
    bool no_instance = false;  // self is a class or a module itself: its variables are no instance's
  };
  std::vector<Body> bodies;
  for (const std::string &n : options.native_names) {
    if (!n.empty() && n[0] == '@') fl.ivar_none.insert(n);
  }
  // An attr_writer that code outside the flow may call stores anything: in its class's family when it has one, else (a
  // module's, which any class may include) in every class's variable of the name. A Struct member is no instance variable.
  std::vector<std::pair<std::string, int>> open_writes;
  for (const auto &acc : sh.accessors) {
    if (!acc.second.second) continue;
    const auto own = fl.owner.find(acc.first);
    if (own != fl.owner.end()) {
      if (writer.count(acc.first) == 0) open_writes.push_back({acc.second.first, own->second});
      continue;
    }
    bool member = false;
    for (const auto &site : sh.struct_sites)
      for (const auto &mem : site.second) member = member || std::get<1>(mem) == acc.first || std::get<2>(mem) == acc.first;
    if (!member) fl.ivar_none.insert(acc.second.first);
  }
  for (const mrb::Irep *irep : all) {
    const auto home = sh.frame_owner.find(irep);
    const mrb::Irep *top = home == sh.frame_owner.end() ? irep : home->second;
    int self = kTyNone;
    if (const auto sf = g_self_fact.find(top); sf != g_self_fact.end() && sh.instance_defs.count(top) != 0) {
      if (top == irep) self = sf->second;
      else if (!sh.block_unsafe_all && sh.block_unsafe.count(irep) == 0) self = fl.block_self[irep] = sf->second;
      const auto mn = sh.method_names.find(top);
      if (mn != sh.method_names.end() && mn->second == "initialize") fl.init.insert(irep);
    }
    if (const auto id = sh.method_ids.find(top); id != sh.method_ids.end()) method_of[irep] = id->second;
    const auto lex = sh.lexical.find(top);
    Body b{irep, decode_lowered(*irep), self, lex != sh.lexical.end() && within(lex->second, options.type_flow_apart), -1};
    const auto def = sh.method_names.find(top);
    const auto in_body = sh.method_class.find(top);
    const bool sclass = in_body != sh.method_class.end() && sh.sclass_self.count(in_body->second) != 0;  // (class << self)
    const bool sdef = sh.singleton_bodies.count(top) != 0 && def != sh.method_names.end() && !is_foreign_singleton(def->second);
    if ((sclass || sdef) && lex != sh.lexical.end() && (top == irep || (!sh.block_unsafe_all && sh.block_unsafe.count(irep) == 0))) {
      std::string home;
      for (char ch : lex->second) home += ch == '|' ? ':' : ch;
      if (sclass && home.size() > 4 && home.compare(home.size() - 4, 4, "::<<") == 0) home.resize(home.size() - 4);
      if (g_class_chain.count(home) != 0) b.cls = fact_class(home);
    }
    // (a `def obj.name` stores in an instance; a `def self.name`, a method of a `class << self` and a class's or a module's
    // body in the class or the module itself, whose variables no instance reads)
    const bool own_block = top == irep || (!sh.block_unsafe_all && sh.block_unsafe.count(irep) == 0);
    const bool module_self = own_block && (sclass || sdef || std::count(sh.classes.begin(), sh.classes.end(), top) != 0);
    if (self == kTyNone && b.cls < 0 && !module_self) {
      for (const mrb::Insn &in : b.insns) {
        if (in.op == mrb::OP_SETIV) fl.ivar_none.insert(sym_at(*irep, in.args.at(1), in.pc));
      }
    }
    b.no_instance = module_self;
    if (sh.pruned.count(irep) == 0 && sh.pruned.count(top) == 0) bodies.push_back(std::move(b));
  }
  flow_assured(sh);
  // (RUNTIME_READERS: a reader made at run time may be the method a call in an initialize runs, a helper's or initialize itself)
  for (auto it = fl.assured.begin(); it != fl.assured.end();)
    it = flow_dyn_reach(ty_inst(it->first)) ? fl.assured.erase(it) : std::next(it);
  for (const auto &m : sh.method_ids) {
    const mrb::Irep *body = m.first;
    if (body == nullptr || sh.pruned.count(body) != 0) continue;
    fl.ret[m.second] = kTyBot;  // (also of a body with handlers: a handler's facts start anew, and its RETURN has them)
  }

  for (const auto &w : open_writes) {
    if (fl.ivar_none.count(w.first) == 0) fl.writes[w.first][w.second] = kTyNone;
  }
  flow_unpack_prepare(sh, all);
  fl.on = true;
  // ARRAY_ELEMS: not in a program that finds objects by their class (ObjectSpace.each_object)
  g_arrs.on = g_array_elems;
  g_arrs.stats = std::getenv("MRBBC_FLOW_STATS") != nullptr;
  for (const mrb::Irep *irep : all) {
    // (an alias in a class's or a module's own body is that class's; anywhere else it is of whatever self's class is)
    const bool own = irep == &root || std::count(sh.classes.begin(), sh.classes.end(), irep) != 0;
    const std::string scope = irep == &root ? std::string("Object") : own ? body_cref(sh, irep) : std::string("*");
    const std::vector<mrb::Insn> &insns = decode_lowered(*irep);
    for (std::size_t i = 0; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      std::string fresh, old;
      if (in.op == mrb::OP_ALIAS) {
        fresh = sym_at(*irep, in.args[0], in.pc);
        old = sym_at(*irep, in.args[1], in.pc);
      } else if (!is_send(in.op) || sym_at(*irep, in.args.at(1), in.pc) != "alias_method" ||
                 !alias_method_names(*irep, insns, i, fresh, old)) {
        continue;
      }
      g_arrs.alias_scopes[fresh].insert(scope.empty() || scope == "?" ? std::string("*") : scope);
      g_arrs.alias_scopes[old].insert(scope.empty() || scope == "?" ? std::string("*") : scope);
    }
  }
  for (const mrb::Irep *irep : all) {
    for (const mrb::Insn &in : decode_lowered(*irep)) {
      if (g_arrs.on && is_send(in.op) && sym_at(*irep, in.args.at(1), in.pc) == "each_object") g_arrs.on = false;
    }
  }
  struct_flow_prepare(sh, all);
  bool changed = true;
  std::size_t edits = 0;  // (the changes of a round, counted: epoch)
  auto add = [&](int &to, int k) {
    const int j = ty_join(to, k);
    if (j == to) return;
    to = j;
    changed = true;
    ++edits;
  };
  // ARRAY_ELEMS: a number that changes whenever a kind does. A check of facts against the kinds is good while it is what it
  // was when the facts were made.
  auto epoch = [&] { return edits + g_arrs.changed; };
  std::size_t facts_epoch = 0;
  // args: the call's positional arguments, when it has no splat (known). With keywords (kw) their Hash may be the next one.
  std::map<int, std::set<int>> ret_arrs;  // ARRAY_ELEMS: a method -> the sites' Arrays it gives back beside other kinds (give)
  const char *flow_why = std::getenv("MRBBC_FLOW_WHY");
  std::map<int, std::string> name_of;
  for (const auto &[name, ids] : sh.methods_named) {
    for (const int m : ids) name_of[m] = name;
  }
  std::size_t passes = 0;  // (ARRAY_ELEMS: the calls of pass, to see a send that reached none)
  // the keywords of the send being passed: (name, kind), "" for a key that is no literal Symbol; and whether they are a `**`
  std::vector<std::pair<std::string, int>> kws;
  bool kw_splat = false;
  auto pass = [&](int m, const std::vector<int> &args, bool known, bool kw) {
    ++passes;
    const auto at = params_of_method.find(m);
    // a keyword's value goes to the parameter of its name; a call that may give keywords some other way (a splat, a `**`, a
    // Hash past the positional parameters, a key that is no literal) gives every one of them anything
    if (const auto kt = kw_of_method.find(m); kt != kw_of_method.end()) {
      std::map<std::string, int> &slots = *kt->second.first;
      bool any = !known || kw_splat || static_cast<long>(args.size()) > kt->second.second;
      for (const auto &kv : kws) any = any || kv.first.empty();
      for (auto &slot : slots) {
        if (any) add(slot.second, kTyNone);
      }
      for (const auto &kv : kws) {
        const auto slot = slots.find(kv.first);
        if (slot == slots.end() || any) arrs_lose(kv.second);
        else add(slot->second, kv.second);
      }
    } else {
      for (const auto &kv : kws) arrs_lose(kv.second);
    }
    // ARRAY_ELEMS: an argument that is in no parameter with a kind (a method anyone may call, an optional parameter, a
    // rest) is an Array the flow does not follow
    if (at == params_of_method.end()) {
      for (const int k : args) arrs_lose(k);
    }
    if (at == params_of_method.end()) return;
    std::vector<int> &to = *at->second;
    for (std::size_t i = to.size(); i < args.size(); ++i) arrs_lose(args[i]);
    if (known && !kw && (loose.count(m) != 0 ? args.size() < to.size() : args.size() != to.size())) return;  // (an ArgumentError)
    for (std::size_t i = 0; i < to.size(); ++i) {
      const int was = to[i];
      add(to[i], known && i < args.size() ? args[i] : static_cast<int>(kTyNone));
      // MRBBC_FLOW_WHY=NAME: the call that leaves a parameter of a method of that name with no kind
      if (flow_why != nullptr && to[i] == kTyNone && was != kTyNone && name_of.count(m) != 0 && name_of.at(m) == flow_why) {
        const auto home = sh.frame_owner.find(g_arrs.at);
        const auto mn = sh.method_names.find(home == sh.frame_owner.end() ? g_arrs.at : home->second);
        const auto own = fl.owner.find(m);
        std::fprintf(stderr, "type_flow: %s#%s parameter %zu: no kind from %s%s pc %ld (given %d, had %d)\n",
                     own == fl.owner.end() ? "?" : g_fact_classes.at(static_cast<std::size_t>(own->second)).c_str(), flow_why, i,
                     mn == sh.method_names.end() ? "?" : mn->second.c_str(), home == sh.frame_owner.end() ? "" : " (a block)",
                     g_arrs.pc, known && i < args.size() ? args[i] : -1, was);
      }
    }
  };
  // ARRAY_ELEMS: what the methods of a name may hand back: the results of the bodies, the variables of the readers
  // (apart: in code that holds no object of the covered classes, a receiver nothing is known of has none of their methods)
  auto arrs_results = [&](int recv, const std::string &name, bool apart, const std::function<void(int)> &each) {
    const int id = flow_class(recv);
    const bool none_covered = apart && id < 0 && !ty_is_cls(recv) && !ty_is_cls_sub(recv) && !ty_is_mod(recv);
    for (const int m : flow_targets(sh, recv, name)) {
      if (const auto own = fl.owner.find(m); none_covered && own != fl.owner.end() && fl.covered.count(own->second) != 0) continue;
      if (const auto acc = sh.accessors.find(m); acc != sh.accessors.end()) {
        if (acc->second.second) continue;
        const auto w = fl.writes.find(acc->second.first);
        if (w == fl.writes.end()) continue;
        // the stores of the receiver's family when the reader is one of its own, else of the reader's (flow_result); of
        // every class for a reader with no class
        const auto own = fl.owner.find(m);
        const std::set<int> *family = nullptr;
        if (own != fl.owner.end()) {
          const std::set<int> &mine = fl.related[static_cast<std::size_t>(own->second)];
          family = &fl.related[static_cast<std::size_t>(id >= 0 && mine.count(id) != 0 ? id : own->second)];
        }
        for (const auto &c : w->second) {
          if (family == nullptr || family->count(c.first) != 0) each(c.second);
        }
      } else {
        if (const auto r = fl.ret.find(m); r != fl.ret.end()) each(r->second);
        if (const auto r = ret_arrs.find(m); r != ret_arrs.end()) {
          for (const int k : r->second) each(k);
        }
      }
    }
  };
  // ARRAY_ELEMS: the blocks whose value the builtin they are given to does not keep (it tests it, or drops it), as the last
  // round found them, and as this one does
  std::set<const mrb::Irep *> value_dropped, value_dropped_now;
  // MAP_SITES: the blocks of a literal's map, whose values are the elements of the new Array: block -> (the body, its pc)
  std::map<const mrb::Irep *, std::pair<const mrb::Irep *, std::size_t>> map_blocks;
  if (g_arrs.on) {
    for (const mrb::Irep *irep : all) {
      const std::vector<mrb::Insn> &insns = decode_lowered(*irep);
      std::set<std::size_t> landing;
      bool have = false;
      for (std::size_t i = 0; i < insns.size(); ++i) {
        if (insns[i].op != mrb::OP_SENDB) continue;
        if (!have) landing = landing_pcs(*irep, insns), have = true;
        if (!flow_map_site(sh, *irep, insns, landing, i)) continue;
        const std::size_t made = flow_made_at(insns, landing, i, insns[i].args[0] + 1);
        map_blocks[&irep->reps[insns[made].args.at(1)]] = {irep, insns[i].pc};
      }
    }
  }
  static const std::set<std::string> drops_value = {
      "each", "each_with_index", "each_index", "reverse_each", "each_with_object", "times", "upto", "downto", "step", "each_char",
      "each_byte", "each_key", "each_value", "each_pair", "any?", "all?", "none?", "one?", "select", "filter", "reject", "find",
      "detect", "find_all", "partition", "count", "find_index", "index", "rindex", "take_while", "drop_while", "delete_if",
      "keep_if", "select!", "filter!", "reject!"};
  // BLOCK_UPVARS and the parameters of a block a builtin runs: the builtins of Array, Hash, String, Integer and Range that
  // call their block before they return and keep it nowhere
  static const std::set<std::string> &runs_now = kFlowRunsNow;
  // (an Array's builtins that give the block one element; a Hash's that give it a key and a value)
  static const std::set<std::string> yields_elem = {
      "each", "reverse_each", "map", "collect", "select", "filter", "reject", "find", "detect", "find_all", "any?", "all?", "none?",
      "one?", "count", "find_index", "index", "take_while", "drop_while", "delete_if", "keep_if", "select!", "reject!", "filter!",
      "partition", "group_by", "min_by", "max_by", "sort_by", "flat_map", "sum", "map!", "collect!", "filter_map"};
  static const std::set<std::string> yields_pair = {
      "each", "each_pair", "select", "filter", "reject", "any?", "all?", "none?", "find", "detect", "count", "delete_if", "keep_if",
      "map", "collect", "flat_map", "select!", "reject!", "filter!", "find_all", "partition", "min_by", "max_by", "sort_by",
      "group_by", "sum", "filter_map"};
  std::map<const mrb::Irep *, std::set<std::uint32_t>> set_below, read_by;  // (upvar_sets, by body)
  std::set<const mrb::Irep *> iter_params;                                 // the blocks whose parameters have kinds
  // the registers of a body its blocks set (at any depth), and those of its body a block reads itself
  auto regs_set_below = [&](const mrb::Irep &ir) -> const std::set<std::uint32_t> & {
    const auto have = set_below.find(&ir);
    if (have != set_below.end()) return have->second;
    std::set<std::uint32_t> &out = set_below[&ir];
    // (a SETUPVAR's last operand counts the bodies between: 0 in a block of ir's own, 1 in a block of that one)
    std::function<void(const mrb::Irep &, std::uint32_t)> scan = [&](const mrb::Irep &at, std::uint32_t depth) {
      for (const mrb::Irep &child : at.reps) {
        for (const mrb::Insn &in : decode_lowered(child)) {
          if (in.op == mrb::OP_SETUPVAR && in.args.at(2) == depth) out.insert(in.args.at(1));
        }
        scan(child, depth + 1);
      }
    };
    scan(ir, 0);
    return out;
  };
  // the parameters of a body that none of its instructions sets after the ENTER
  std::map<const mrb::Irep *, std::set<std::uint32_t>> fixed_regs;
  auto regs_fixed = [&](const mrb::Irep &ir, const std::vector<mrb::Insn> &insns) -> const std::set<std::uint32_t> & {
    const auto have = fixed_regs.find(&ir);
    if (have != fixed_regs.end()) return have->second;
    std::set<std::uint32_t> &out = fixed_regs[&ir];
    Params p;
    if (insns.empty() || insns[0].op != mrb::OP_ENTER || !body_params(ir, p)) return out;
    for (std::uint32_t r = 1; r <= static_cast<std::uint32_t>(p.req); ++r) out.insert(r);
    for (std::size_t i = 1; i < insns.size() && !out.empty(); ++i) {
      // (what reg_use has no rule for and sets only its own registers, far above the parameters, or none)
      const int op = insns[i].op;
      if (op == mrb::OP_BLKPUSH || op == mrb::OP_ARGARY || op == mrb::OP_KARG || op == mrb::OP_KEY_P || op == mrb::OP_KEYEND) {
        out.erase(insns[i].args.empty() ? 0 : insns[i].args[0]);
        continue;
      }
      const RegUse u = reg_use(insns[i]);
      if (u.all) out.clear();
      for (const unsigned r : u.def) out.erase(r);
    }
    return out;
  };
  auto regs_read_by = [&](const mrb::Irep &block) -> const std::set<std::uint32_t> & {
    const auto have = read_by.find(&block);
    if (have != read_by.end()) return have->second;
    std::set<std::uint32_t> &out = read_by[&block];
    for (const mrb::Insn &in : decode_lowered(block)) {
      if (in.op == mrb::OP_GETUPVAR && in.args.at(2) == 0) out.insert(in.args.at(1));
    }
    return out;
  };
  // BLOCK_UPVARS: whether a method of the program runs the block it is given only before it returns: it has no `&block`
  // parameter, so all it can do with the block is yield to it (BLKPUSH, then `call` on that register), and it hands it to no
  // super and makes no Proc of it
  // A `&block` parameter is as good while the method only calls it, tests it, or gives it as the block of a call that runs
  // it at once in turn (a builtin of runs_now, methods of the program that do), and no block of the method reads it.
  std::map<int, bool> yields_only;
  std::function<bool(int)> runs_block_now;
  auto passes_block_on = [&](const mrb::Irep &body, std::uint32_t slot) {
    const std::vector<mrb::Insn> &insns = decode_lowered(body);
    // the registers that hold the block: its slot, and the locals it is copied to (which nothing else is stored in)
    std::set<std::uint32_t> held = {slot};
    for (bool grew = true; grew;) {
      grew = false;
      for (const mrb::Insn &in : insns) {
        if (in.op == mrb::OP_MOVE && held.count(in.args.at(1)) != 0 && in.args.at(0) < body.nlocals && held.insert(in.args.at(0)).second)
          grew = true;
      }
    }
    for (const std::uint32_t r : held) {
      if (regs_set_below(body).count(r) != 0) return false;
      for (const mrb::Irep &child : body.reps) {
        if (regs_read_by(child).count(r) != 0) return false;
      }
    }
    // a call that takes the block in register r as its block, and runs it at once
    auto given_on = [&](std::size_t from, std::uint32_t r) {
      for (std::size_t j = from; j < insns.size(); ++j) {
        const mrb::Insn &call = insns[j];
        const RegUse cu = reg_use(call);
        if (!cu.all && std::count(cu.use.begin(), cu.use.end(), r) == 0 && std::count(cu.def.begin(), cu.def.end(), r) == 0) continue;
        if (call.op != mrb::OP_SENDB && call.op != mrb::OP_SSENDB) return false;
        const std::uint32_t cc = call.args.at(2);
        if ((cc & 0x0f) == 15 || ((cc >> 4) & 0x0f) != 0 || call.args[0] + (cc & 0x0f) + 1 != r) return false;
        const std::string name = sym_at(body, call.args.at(1), call.pc);
        const bool builtin = mruby_builtin_name(name) || sh.native_names.count(name) != 0;
        bool ok = !builtin || (runs_now.count(name) != 0 && sh.native_names.count(name) == 0);
        if (const auto named = sh.methods_named.find(name); named != sh.methods_named.end()) {
          for (const int m : named->second) ok = ok && sh.accessors.count(m) == 0 && runs_block_now(m);
        } else {
          ok = ok && builtin;
        }
        return ok;
      }
      return false;
    };
    for (std::size_t i = 0; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      if (in.op == mrb::OP_ENTER || in.op == mrb::OP_KARG || in.op == mrb::OP_KEY_P || in.op == mrb::OP_KEYEND ||
          in.op == mrb::OP_JMP || in.op == mrb::OP_JMPUW)
        continue;
      const RegUse u = reg_use(in);
      if (u.all) return false;
      for (const std::uint32_t r : held) {
        const bool defs = std::count(u.def.begin(), u.def.end(), r) != 0, uses = std::count(u.use.begin(), u.use.end(), r) != 0;
        if (defs && !(in.op == mrb::OP_MOVE && held.count(in.args.at(1)) != 0)) return false;
        if (!uses || cond_jump(in.op)) continue;
        if ((in.op == mrb::OP_SEND || in.op == mrb::OP_SEND0) && in.args.at(0) == r && sym_at(body, in.args.at(1), in.pc) == "call")
          continue;
        if (in.op == mrb::OP_BLKCALL && in.args.at(0) == r) continue;
        if (in.op != mrb::OP_MOVE) return false;
        // a copy to a local is another holder; one to a temporary has one use, as the block of a call
        if (held.count(in.args.at(0)) == 0 && !given_on(i + 1, in.args.at(0))) return false;
      }
    }
    return true;
  };
  runs_block_now = [&](int m) {
    const auto have = yields_only.find(m);
    if (have != yields_only.end()) return have->second;
    yields_only[m] = true;  // (a method that passes its block to itself)
    bool ok = m >= 0 && static_cast<std::size_t>(m) < sh.methods.size() && sh.methods[static_cast<std::size_t>(m)] != nullptr;
    Params p;
    if (ok) ok = body_params(*sh.methods[static_cast<std::size_t>(m)], p);
    if (ok && p.blk) ok = passes_block_on(*sh.methods[static_cast<std::size_t>(m)], static_cast<std::uint32_t>(p.block_slot()));
    std::function<void(const mrb::Irep &)> scan = [&](const mrb::Irep &ir) {
      const std::vector<mrb::Insn> &insns = decode_lowered(ir);
      for (std::size_t i = 0; ok && i < insns.size(); ++i) {
        const mrb::Insn &in = insns[i];
        if (in.op == mrb::OP_SUPER || in.op == mrb::OP_ARGARY) ok = false;
        if (is_send(in.op)) {
          const std::string name = sym_at(ir, in.args.at(1), in.pc);
          if (name == "proc" || name == "lambda" || name == "binding" || name == "block_given?") ok = ok && name == "block_given?";
        }
        if (in.op != mrb::OP_BLKPUSH) continue;
        // the pushed block's one use: the receiver of the `call` that follows
        bool called = false;
        for (std::size_t j = i + 1; j < insns.size(); ++j) {
          const RegUse u = reg_use(insns[j]);
          const std::uint32_t r = in.args.at(0);
          if (!u.all && std::count(u.use.begin(), u.use.end(), r) == 0 && std::count(u.def.begin(), u.def.end(), r) == 0) continue;
          called = insns[j].args.at(0) == r &&
                   (insns[j].op == mrb::OP_BLKCALL || ((insns[j].op == mrb::OP_SEND || insns[j].op == mrb::OP_SEND0) &&
                                                       sym_at(ir, insns[j].args.at(1), insns[j].pc) == "call"));
          break;
        }
        ok = ok && called;
      }
      for (const mrb::Irep &child : ir.reps) {
        if (ok) scan(child);
      }
    };
    if (ok) scan(*sh.methods[static_cast<std::size_t>(m)]);
    if (!ok) {
      // (an answer found while this one was taken for granted may rest on it: asked again)
      for (auto it = yields_only.begin(); it != yields_only.end();) it = it->second ? yields_only.erase(it) : std::next(it);
    }
    return yields_only[m] = ok;
  };
  // ARRAY_ELEMS: whether a method that runs its block at once (runs_block_now) also keeps none of the block's values: the
  // result of each yield, and of each call of its `&block`, is read by nothing, and a block it passes on goes to such a
  // method or builtin
  std::map<int, bool> value_unused;
  std::function<bool(int)> block_value_unused = [&](int m) {
    const auto have = value_unused.find(m);
    if (have != value_unused.end()) return have->second;
    value_unused[m] = true;  // (a method that passes its block to itself)
    bool ok = runs_block_now(m);
    Params p;
    if (ok) ok = body_params(*sh.methods[static_cast<std::size_t>(m)], p);
    std::function<void(const mrb::Irep &, bool)> scan = [&](const mrb::Irep &ir, bool top) {
      if (!ok) return;
      const std::vector<mrb::Insn> &insns = decode_lowered(ir);
      const std::vector<std::vector<bool>> &live = arrs_liveness(ir, insns);
      std::set<std::uint32_t> held;
      if (top && p.blk) {
        held.insert(static_cast<std::uint32_t>(p.block_slot()));
        for (bool grew = true; grew;) {
          grew = false;
          for (const mrb::Insn &in : insns) {
            if (in.op == mrb::OP_MOVE && held.count(in.args.at(1)) != 0 && in.args.at(0) < ir.nlocals && held.insert(in.args.at(0)).second)
              grew = true;
          }
        }
      }
      for (std::size_t i = 0; ok && i < insns.size(); ++i) {
        const mrb::Insn &in = insns[i];
        const std::uint32_t r = in.args.empty() ? 0 : in.args[0];
        const bool yields = in.op == mrb::OP_BLKCALL ||
                            ((in.op == mrb::OP_SEND || in.op == mrb::OP_SEND0) && sym_at(ir, in.args.at(1), in.pc) == "call");
        if (yields && r < live[i + 1].size() && live[i + 1][r]) ok = false;
        if (in.op != mrb::OP_SENDB && in.op != mrb::OP_SSENDB) continue;
        // a block passed on: the copy of a held register that fills the call's block register
        const std::uint32_t cc = in.args.at(2);
        if ((cc & 0x0f) == 15 || ((cc >> 4) & 0x0f) != 0) continue;
        const std::uint32_t breg = r + (cc & 0x0f) + 1;
        bool passed = false;
        for (std::size_t j = i; j-- > 0;) {
          if (insns[j].args.empty() || insns[j].args[0] != breg) continue;
          passed = insns[j].op == mrb::OP_MOVE && held.count(insns[j].args.at(1)) != 0;
          break;
        }
        if (!passed) continue;
        const std::string name = sym_at(ir, in.args.at(1), in.pc);
        if ((mruby_builtin_name(name) || sh.native_names.count(name) != 0) && drops_value.count(name) == 0) ok = false;
        if (const auto named = sh.methods_named.find(name); named != sh.methods_named.end()) {
          for (const int t : named->second) ok = ok && block_value_unused(t);
        }
      }
      for (const mrb::Irep &child : ir.reps) scan(child, false);
    };
    if (ok) scan(*sh.methods[static_cast<std::size_t>(m)], true);
    if (!ok) {
      for (auto it = value_unused.begin(); it != value_unused.end();) it = it->second ? value_unused.erase(it) : std::next(it);
    }
    return value_unused[m] = ok;
  };
  static const std::set<std::string> compares = {"==", "!=", "equal?", "eql?", "===", "<=>", "include?", "member?", "index",
                                                 "rindex", "count", "key?", "has_key?", "is_a?", "kind_of?", "instance_of?"};
  static const std::set<std::string> with_array = {"==", "!=", "equal?", "eql?", "<=>", "+", "-", "&", "|", "zip", "include?",
                                                   "member?", "index", "rindex", "count", "delete"};
  for (g_flow_rounds = 0;; ++g_flow_rounds) {
    changed = false;
    g_arrs.changed = 0;
    // (the lattice is finite and the kinds only go up, so this ends; the bound is for a fault of the rule itself)
    if (g_flow_rounds > 200) {
      g_flow = TypeFlow{};
      g_arrs = ArraySites{};
      g_sflow = StructFlow{};
      g_flow_off = "no fixpoint";
      std::fprintf(stderr, "type_flow: off (%s)\n", g_flow_off);
      return;
    }
    for (const Body &b : bodies) {
      const mrb::Irep &irep = *b.irep;
      std::vector<bool> reached;
      g_arrs.at = &irep;
      g_arrs.pc = -1;
      g_arrs.op = "facts";
      facts_epoch = epoch();
      const TypeFacts tf = type_facts_raw(irep, b.insns, no_complex, nullptr, nullptr, &reached);
      const auto mine = method_of.find(&irep);
      const bool method_body = mine != method_of.end() && sh.method_ids.count(&irep) != 0;
      for (std::size_t i = 0; i < b.insns.size(); ++i) {
        if (!reached[i]) continue;
        const mrb::Insn &in = b.insns[i];
        auto kind = [&](std::uint32_t r) {
          const auto it = tf[i].find(r);
          return it == tf[i].end() ? static_cast<int>(kTyNone) : it->second;
        };
        auto give = [&](int k) {
          // (ARRAY_ELEMS: a method anyone may call hands its Array to code the flow does not follow)
          const auto home = sh.frame_owner.find(&irep);
          const auto nm = sh.method_names.find(home == sh.frame_owner.end() ? &irep : home->second);
          if (mine == method_of.end() || nm == sh.method_names.end() || is_open(nm->second) || fl.sent.count(mine->second) != 0)
            arrs_lose(k);
          if (mine == method_of.end()) return;
          // (ARRAY_ELEMS: a site's Array among results of other kinds is kept apart, in ret_arrs: a call whose result nothing
          // reads does not lose it, and one whose result is read finds no such fact and does: arrives)
          int &ret = fl.ret[mine->second];
          const bool plain = [](int r) { return r == kTyBot || r == kTyNil || arrs_class(r) >= 0; }(ret);
          if (g_arrs.on && arrs_class(k) >= 0 && !plain) {
            if (ret_arrs[mine->second].insert(kTyArrS + arrs_class(k)).second) {
              changed = true;
              ++edits;
            }
            return;
          }
          if (g_arrs.on && arrs_class(ret) >= 0 && arrs_class(k) < 0 && k != kTyBot && k != kTyNil) {
            ret_arrs[mine->second].insert(kTyArrS + arrs_class(ret));
            ret = ty_has_nil(ret) ? static_cast<int>(kTyNil) : static_cast<int>(kTyBot);
            changed = true;
            ++edits;
          }
          add(ret, k);
        };
        // the kind of register r after the instruction, where the next one is reached from it alone or joins it
        auto after = [&](std::uint32_t r) {
          if (i + 1 >= b.insns.size() || !reached[i + 1]) return static_cast<int>(kTyNone);
          const auto it = tf[i + 1].find(r);
          return it == tf[i + 1].end() ? static_cast<int>(kTyNone) : it->second;
        };
        // ARRAY_ELEMS: a kind that may come into register r here must be its kind after, or the site is lost
        // (checked while no kind has changed since the facts were made: they are then of the kinds as they are now. The last
        // round changes nothing at all, so it checks everything.)
        auto arrives = [&](std::uint32_t r, int k) {
          if (epoch() != facts_epoch || arrs_class(k) < 0 || arrs_class(after(r)) == arrs_class(k)) return;
          // (a register nothing reads again holds it to no effect)
          if (i + 1 < b.insns.size()) {
            const std::vector<bool> &live = arrs_liveness(irep, b.insns)[i + 1];
            if (r < live.size() && !live[r]) return;
          }
          // (read at once and by nothing else, as the receiver of a builtin of its own that neither stores in it nor gives it
          // back: whatever else the register may hold, the site's Array is where the flow sees it)
          for (std::size_t j = i + 1; j < b.insns.size(); ++j) {
            const mrb::Insn &use = b.insns[j];
            if (is_jump_op(use.op) || ends_op(use.op)) break;
            const RegUse uu = reg_use(use);
            if (!uu.all && std::count(uu.use.begin(), uu.use.end(), r) == 0 && std::count(uu.def.begin(), uu.def.end(), r) == 0) continue;
            const bool send = use.op == mrb::OP_SEND || use.op == mrb::OP_SEND0 || use.op == mrb::OP_SENDB;
            if (!(send || use.op == mrb::OP_GETIDX) || use.args.at(0) != r || struct_of(k) >= 0) break;
            const std::uint32_t cc = use.op == mrb::OP_GETIDX ? 1 : use.op == mrb::OP_SEND0 ? 0 : use.args.at(2);
            // (the arguments are not the Array itself)
            bool again = false;
            for (const unsigned q : uu.use) again = again || (q != r && arrs_class(kind(q)) == arrs_class(k));
            if (again) break;
            const std::string name = send ? sym_at(irep, use.args.at(1), use.pc) : std::string("[]");
            const ArrUse how = site_use(sh, k, name, cc & 0x0f, (cc >> 4) & 0x0f, use.op == mrb::OP_SENDB, false);
            // (one that gives it back, into a register nothing reads)
            const std::vector<std::vector<bool>> &lv = arrs_liveness(irep, b.insns);
            const bool back_unread = (how == kArrSelf || how == kArrSelfNil) && j + 1 < lv.size() && r < lv[j + 1].size() && !lv[j + 1][r];
            if (how != kArrPure && how != kArrElem && !back_unread) break;
            arrs_show(k);
            return;
          }
          // (the value of a block whose caller drops it)
          if (!method_body && i + 1 < b.insns.size() && b.insns[i + 1].op == mrb::OP_RETURN && b.insns[i + 1].args.at(0) == r &&
              (value_dropped.count(&irep) != 0 || value_dropped_now.count(&irep) != 0))
            return;
          // (the method's own result, given straight on: among its results as it was among the callee's, see give)
          if (method_body && i + 1 < b.insns.size() && b.insns[i + 1].op == mrb::OP_RETURN && b.insns[i + 1].args.at(0) == r &&
              mine != method_of.end()) {
            const auto home = sh.frame_owner.find(&irep);
            const auto nm = sh.method_names.find(home == sh.frame_owner.end() ? &irep : home->second);
            if (nm != sh.method_names.end() && !is_open(nm->second) && fl.sent.count(mine->second) == 0) {
              if (ret_arrs[mine->second].insert(kTyArrS + arrs_class(k)).second) {
                changed = true;
                ++edits;
              }
              return;
            }
          }
          arrs_lose(k);
        };
        // STRUCT_FLOW: an instance of a followed class as the receiver of GETIDX, SETIDX or a send it keeps in view
        auto struct_step = [&](int recv, const StructSend &how) {
          const int ci = struct_of(recv);
          StructClass &sc = g_sflow.classes[static_cast<std::size_t>(ci)];
          const std::uint32_t a = in.args.at(0);
          switch (how.use) {
            case kStRead:
              if (how.member >= 0) arrives(a, struct_member_kind(ci, static_cast<std::size_t>(how.member)));
              else struct_spill_members(ci);
              break;
            case kStWrite: {
              const int v = kind(how.value);
              for (std::size_t m = 0; m < sc.members.size(); ++m) {
                if (how.member < 0 || static_cast<int>(m) == how.member) struct_store(ci, m, v);
              }
              // (the value of `s[k] = v` is in no register the facts follow)
              if (in.op == mrb::OP_SETIDX) arrs_lose(v);
              else arrives(a, v);
              break;
            }
            case kStSelf: arrives(a, ty_strip_nil(recv)); break;
            case kStValues: struct_spill_members(ci); break;
            default: break;
          }
        };
        if (g_arrs.on) {
          g_arrs.pc = static_cast<long>(in.pc);
          if (g_arrs.stats)
            g_arrs.op = std::string(mrb::op_name(in.op)) + (is_send(in.op) ? " " + sym_at(irep, in.args.at(1), in.pc) : std::string());
          const RegUse u = reg_use(in);
          auto lose_used = [&] {
            for (const unsigned r : u.use) arrs_lose(kind(r));
          };
          const std::uint32_t a = in.args.empty() ? 0 : in.args[0];
          switch (in.op) {
            case mrb::OP_AREF:
              struct_spill_elems(kind(in.args.at(1)));
              if (struct_of(kind(in.args.at(1))) >= 0) arrs_lose(kind(in.args.at(1)));
              arrs_show(kind(in.args.at(1)));  // (one element, read)
              break;
            case mrb::OP_EXCEPT: case mrb::OP_RESCUE: case mrb::OP_RAISEIF:  // (an exception and a class: no site's)
            case mrb::OP_KARG: case mrb::OP_KEY_P: case mrb::OP_KEYEND:  // (the keywords' own Hash, which is no site's)
            case mrb::OP_MOVE: case mrb::OP_JMP: case mrb::OP_JMPUW: case mrb::OP_JMPIF: case mrb::OP_JMPNOT: case mrb::OP_JMPNIL:
            case mrb::OP_EQ: case mrb::OP_LT: case mrb::OP_LE: case mrb::OP_GT: case mrb::OP_GE:
            case mrb::OP_RETURN: case mrb::OP_RETURN_BLK: case mrb::OP_SETIV: case mrb::OP_GETIV:
            case mrb::OP_SEND: case mrb::OP_SEND0: case mrb::OP_SENDB: case mrb::OP_SSEND: case mrb::OP_SSEND0: case mrb::OP_SSENDB:
            case mrb::OP_SUPER: case mrb::OP_ADDI: case mrb::OP_SUBI: case mrb::OP_ADDILV: case mrb::OP_SUBILV:
              break;  // (a copy, a test, a comparison of the builtin's, a number's sum; the others below)
            case mrb::OP_ADD: case mrb::OP_SUB: case mrb::OP_MUL: case mrb::OP_DIV:
              struct_spill_elems(kind(a));
              struct_spill_elems(kind(a + 1));
              if (struct_of(kind(a)) >= 0) arrs_lose(kind(a));
              arrs_show(kind(a));  // (the elements go into a new Array)
              arrs_show(kind(a + 1));
              if (!arrs_core_name(sh, in.op == mrb::OP_ADD ? "+" : in.op == mrb::OP_SUB ? "-" : in.op == mrb::OP_MUL ? "*" : "/"))
                lose_used();
              break;
            case mrb::OP_ARRAY: case mrb::OP_ARRAY2: {
              const int site = arrs_site(irep, in.pc);
              const std::uint32_t lo = in.op == mrb::OP_ARRAY ? a : in.args.at(1);
              const std::uint32_t cnt = in.op == mrb::OP_ARRAY ? in.args.at(1) : in.args.at(2);
              for (std::uint32_t r = lo; r < lo + cnt; ++r) arrs_store(site, kind(r));
              break;
            }
            case mrb::OP_BLOCK: case mrb::OP_LAMBDA: {
              // BLOCK_UPVARS: the block's reads of this body's registers have the registers' kinds at the call the block is
              // given to, when that is a builtin that runs it at once (a receiver of a core class itself, runs_now) and no
              // block sets the register. Any other block may run at any time: what it reads holds no site.
              if (in.args.at(1) >= irep.reps.size()) break;
              const mrb::Irep &block = irep.reps[in.args.at(1)];
              int verdict = 0;  // 1: such a call, at b.insns[at]; -1: a call not reached yet
              std::size_t at = 0;
              for (std::size_t j = i + 1; in.op == mrb::OP_BLOCK && j < b.insns.size(); ++j) {
                const mrb::Insn &call = b.insns[j];
                const RegUse cu = reg_use(call);
                const bool touches = cu.all || std::count(cu.use.begin(), cu.use.end(), a) != 0 ||
                                     std::count(cu.def.begin(), cu.def.end(), a) != 0;
                if (is_jump_op(call.op) || ends_op(call.op)) break;
                if (!touches) continue;
                if (call.op != mrb::OP_SENDB || !reached[j]) break;
                const std::uint32_t cc = call.args.at(2);
                const unsigned cn = cc & 0x0f, ck = (cc >> 4) & 0x0f;
                if (cn == 15 || ck != 0 || call.args[0] + cn + 1 != a) break;
                const auto rk = tf[j].find(call.args[0]);
                const int recv = rk == tf[j].end() ? static_cast<int>(kTyNone) : rk->second;
                const std::string name = sym_at(irep, call.args.at(1), call.pc);
                at = j;
                if (ty_strip_nil(recv) == kTyBot) {
                  verdict = -1;
                } else if (runs_now.count(name) != 0 && ty_exact_core(ty_strip_nil(recv)) &&
                           (arrs_class(recv) >= 0 ? arrs_core_name(sh, name, arrs_is_hash(recv))
                                                  : sh.defined.count(name) == 0 && sh.native_names.count(name) == 0)) {
                  verdict = 1;
                } else if (!mruby_builtin_name(name) && sh.native_names.count(name) == 0 && name != "new") {
                  // a method of the program's: each one the call may reach only yields
                  const std::vector<int> targets = flow_targets(sh, recv, name);
                  verdict = targets.empty() || flow_mm_reach(sh, recv, name) ? 0 : 1;
                  bool unused = verdict == 1;
                  for (const int m : targets) {
                    if (sh.accessors.count(m) != 0 || !runs_block_now(m)) verdict = 0;
                    unused = unused && verdict == 1 && block_value_unused(m);
                  }
                  if (unused) value_dropped_now.insert(&block);
                  if (flow_why != nullptr && verdict == 0) {
                    const auto home = sh.frame_owner.find(&irep);
                    const auto mn = sh.method_names.find(home == sh.frame_owner.end() ? &irep : home->second);
                    if (mn != sh.method_names.end() && mn->second == flow_why)
                      std::fprintf(stderr, "type_flow: %s pc %zu: the block given to %s may be kept (%zu methods)\n", flow_why, in.pc,
                                   name.c_str(), targets.size());
                  }
                }
                break;
              }
              const std::set<std::uint32_t> &set = regs_set_below(irep);
              for (const std::uint32_t r : regs_read_by(block)) {
                int &up = g_arrs.upval.emplace(std::make_pair(&block, r), static_cast<int>(kTyBot)).first->second;
                if (verdict == 1 && set.count(r) == 0) {
                  const auto rk = tf[at].find(r);
                  add(up, rk == tf[at].end() ? static_cast<int>(kTyNone) : rk->second);
                } else if (verdict == 0) {
                  // (a register nothing sets after the body's ENTER, a parameter, holds one value whenever the block runs)
                  const bool fixed = set.count(r) == 0 && arrs_class(kind(r)) < 0 && regs_fixed(irep, b.insns).count(r) != 0;
                  add(up, fixed ? kind(r) : static_cast<int>(kTyNone));
                  arrs_lose(kind(r));
                  if (g_arrs.unsafe_regs.insert({&irep, r}).second) {
                    changed = true;
                    ++edits;
                  }
                } else if (verdict == 1) {
                  add(up, kTyNone);  // (a register a block sets: its Array is lost in type_facts_raw)
                }
              }
              // the block's parameters: an element of the Array, a value of the Hash (the element may be nil)
              Params bp;
              if (!body_params(block, bp) || bp.req == 0 || bp.opt != 0 || bp.rest != 0 || bp.post != 0) break;
              if (verdict == 1 || iter_params.count(&block) != 0 || (verdict == -1 && !g_sflow.classes.empty())) {
                const auto rk = verdict == 1 ? tf[at].find(b.insns[at].args[0]) : tf[at].end();
                const int recv = verdict == 1 && rk != tf[at].end() ? rk->second : static_cast<int>(kTyNone);
                const std::string name = verdict == 1 ? sym_at(irep, b.insns[at].args.at(1), b.insns[at].pc) : std::string();
                std::vector<int> kinds(static_cast<std::size_t>(bp.req), static_cast<int>(kTyNone));
                if (arrs_class(recv) >= 0 && !arrs_is_hash(recv)) {
                  if (bp.req == 1 && (yields_elem.count(name) != 0 || name == "each_with_index" || name == "each_with_object"))
                    kinds[0] = arrs_read(recv);
                  if (bp.req == 2 && (name == "each_with_index" || name == "each_with_object")) kinds[0] = arrs_read(recv);
                  if (bp.req == 2 && name == "each_with_index") kinds[1] = kTySmall;
                } else if (arrs_class(recv) >= 0) {
                  if (bp.req == 2 && yields_pair.count(name) != 0) kinds[1] = arrs_read(recv);
                  if (bp.req == 1 && (name == "each_value" || name == "transform_values")) kinds[0] = arrs_read(recv);
                }
                // ITER_PARAMS: what a count or a Range literal yields is an Integer
                if (verdict == 1 && g_flow_iter_params) {
                  const int yielded = flow_yielded_int(sh, b.insns, landing_pcs(irep, b.insns), at, name, recv, tf);
                  if (yielded != kTyNone) {
                    const bool range = ty_strip_nil(recv) == kTyRng;
                    if (bp.req == 1 && (!range || yields_elem.count(name) != 0 || name == "each_with_index")) kinds[0] = yielded;
                    if (bp.req == 2 && range && name == "each_with_index") kinds = {yielded, kTySmall};
                  }
                }
                bool any = iter_params.count(&block) != 0;
                for (const int kd : kinds) any = any || kd != kTyNone;
                // (STRUCT_FLOW: a call not known yet leaves the parameters not known yet, not unknown: a method given one of
                // them would lose the kind for good)
                any = any || (verdict == -1 && !g_sflow.classes.empty());
                // (STRUCT_FLOW: the call whose block takes the element in a parameter with a kind)
                if (verdict == 1 && struct_elems(recv) &&
                    ((bp.req == 1 && (yields_elem.count(name) != 0 || name == "each_with_index" || name == "each_with_object")) ||
                     (bp.req == 2 && (name == "each_with_index" || name == "each_with_object"))))
                  g_sflow.typed_blocks.insert({&irep, b.insns[at].pc});
                if (any) {
                  iter_params.insert(&block);
                  std::vector<int> &to = fl.params[&block];
                  if (to.empty()) to.assign(kinds.size(), static_cast<int>(kTyBot));
                  for (std::size_t q = 0; q < to.size(); ++q) add(to[q], verdict == -1 ? static_cast<int>(kTyBot) : kinds[q]);
                }
              }
              break;
            }
            case mrb::OP_HASH: case mrb::OP_HASHADD: {
              // HASH: R[a] = {R[a] => R[a+1], ...}; HASHADD: the pairs after R[a] go into it. A key is kept, not followed.
              const bool add = in.op == mrb::OP_HASHADD;
              const int into = add ? kind(a) : arrs_site(irep, in.pc, true);
              if (add && !arrs_is_hash(into)) {
                lose_used();
                break;
              }
              for (std::uint32_t j = 0; j < in.args.at(1); ++j) {
                const std::uint32_t key = a + (add ? 1 : 0) + 2 * j;
                arrs_lose(kind(key));
                arrs_store(into, kind(key + 1));
              }
              break;
            }
            case mrb::OP_ARYPUSH:
              if (arrs_class(kind(a)) >= 0) {
                for (std::uint32_t r = a + 1; r <= a + in.args.at(1); ++r) arrs_store(kind(a), kind(r));
              } else {
                lose_used();
              }
              break;
            case mrb::OP_GETIDX: case mrb::OP_GETIDX0: {
              // (the element or a copy; an Array as the index is kept by nothing. A `[]` of the program's may hand one back)
              const int recv = kind(in.op == mrb::OP_GETIDX ? a : in.args.at(1));
              if (struct_of(recv) >= 0) {
                const StructSend how = struct_send(sh, irep, b.insns, i, recv);
                struct_step(recv, how);
                break;
              }
              if (struct_elems(recv)) {
                if (in.op == mrb::OP_GETIDX0 || ty_num(ty_strip_nil(kind(a + 1)))) arrives(a, arrs_read(recv));
                else if (kind(a + 1) != kTyBot) struct_spill_elems(recv);
              }
              const bool core = arrs_class(recv) >= 0 && arrs_core_name(sh, "[]", arrs_is_hash(recv));
              arrs_show(recv);
              if (arrs_class(recv) >= 0 ? !core : !ty_exact_core(ty_strip_nil(recv))) {
                arrs_lose(recv);
                if (in.op == mrb::OP_GETIDX) arrs_lose(kind(a + 1));
              }
              if (!core) arrs_results(recv, "[]", b.apart, [&](int k) { arrives(a, k); });
              break;
            }
            case mrb::OP_SETIDX:
              if (struct_of(kind(a)) >= 0) {
                struct_step(kind(a), struct_send(sh, irep, b.insns, i, kind(a)));
              } else if (arrs_class(kind(a)) >= 0 && arrs_core_name(sh, "[]=", arrs_is_hash(kind(a)))) {
                if (arrs_is_hash(kind(a)) || ty_num(kind(a + 1))) arrs_store(kind(a), kind(a + 2));
                else arrs_lose(kind(a));  // (an Array's Range: its elements come out of the value)
                arrs_lose(kind(a + 1));
                arrs_lose(kind(a + 2));
              } else {
                lose_used();
              }
              break;
            default:
              if (u.all) {
                for (const auto &e : tf[i]) arrs_lose(e.second);
              } else {
                lose_used();
              }
              break;
          }
          // MAP_SITES: a value of a literal's map's block is an element of the map's Array
          const auto mapped = method_body ? map_blocks.end() : map_blocks.find(&irep);
          if (mapped != map_blocks.end() && (in.op == mrb::OP_RETURN || in.op == mrb::OP_RETSELF || in.op == mrb::OP_RETNIL ||
                                             in.op == mrb::OP_RETTRUE || in.op == mrb::OP_RETFALSE)) {
            const int v = in.op == mrb::OP_RETURN    ? kind(a)
                          : in.op == mrb::OP_RETSELF ? b.self
                          : in.op == mrb::OP_RETNIL  ? static_cast<int>(kTyNil)
                                                     : static_cast<int>(kTyBool);
            arrs_store(arrs_site(*mapped->second.first, mapped->second.second), v);
          }
          // (a block's value goes to whoever called it: lost, unless that is a builtin that keeps none. Checked as arrives is.)
          if (in.op == mrb::OP_RETURN && !method_body && mapped == map_blocks.end() && value_dropped.count(&irep) == 0 &&
              value_dropped_now.count(&irep) == 0 && epoch() == facts_epoch)
            arrs_lose(kind(a));
          // (RUNTIME_READERS: a reader made at run time hands the variable's Array out)
          if (in.op == mrb::OP_SETIV && (b.self == kTyNone || fl.ivar_none.count(sym_at(irep, in.args.at(1), in.pc)) != 0 ||
                                         flow_dyn_reach(b.self)))
            arrs_lose(kind(a));
          if (in.op == mrb::OP_GETIV) {
            // every store the read may see: of the class's family, or of every class when self is not known
            const auto w = fl.writes.find(sym_at(irep, in.args.at(1), in.pc));
            if (w != fl.writes.end()) {
              const int id = ty_is_inst(b.self) ? (b.self - kTyObj) / 2 : -1;
              for (const auto &c : w->second) {
                if (id < 0 || fl.related[static_cast<std::size_t>(id)].count(c.first) != 0) {
                  if (id >= 0) arrives(a, c.second);
                  else if (!b.no_instance) arrs_lose(c.second);
                }
              }
            }
          }
        }
        if (in.op == mrb::OP_SETCONST) {  // (UNPACK_KINDS: the elements of a frozen constant Array's literal)
          for (auto &c : fl.unpack_consts) {
            if (c.second.irep != &irep || c.second.set != i) continue;
            const mrb::Insn &ar = b.insns[c.second.array];
            const std::uint32_t first = ar.op == mrb::OP_ARRAY ? ar.args.at(0) : ar.args.at(1);
            for (std::size_t e = 0; e < c.second.elems.size(); ++e) {
              const auto it = tf[c.second.array].find(first + static_cast<std::uint32_t>(e));
              add(c.second.elems[e], it == tf[c.second.array].end() ? static_cast<int>(kTyNone) : it->second);
            }
          }
        }
        if (in.op == mrb::OP_RETURN_BLK || (method_body && in.op == mrb::OP_RETURN)) give(kind(in.args.at(0)));
        else if (method_body && in.op == mrb::OP_RETSELF) give(kind(0));
        else if (method_body && (in.op == mrb::OP_RETTRUE || in.op == mrb::OP_RETFALSE)) give(kTyBool);
        else if (method_body && in.op == mrb::OP_RETNIL) give(kTyNil);
        else if (in.op == mrb::OP_SETIV && b.self != kTyNone) {
          const std::string iv = sym_at(irep, in.args.at(1), in.pc);
          if (fl.ivar_none.count(iv) == 0) {
            int &slot = fl.writes[iv].emplace((b.self - kTyObj) / 2, static_cast<int>(kTyBot)).first->second;
            // (MRBBC_FLOW_WHY=@name: the store that leaves a variable with no kind)
            if (flow_why != nullptr && iv == flow_why && slot != kTyNone && ty_join(slot, kind(in.args.at(0))) == kTyNone) {
              const auto home = sh.frame_owner.find(&irep);
              const auto mn = sh.method_names.find(home == sh.frame_owner.end() ? &irep : home->second);
              std::fprintf(stderr, "type_flow: %s of %s: no kind from %s pc %zu (given %d, had %d)\n", flow_why,
                           g_fact_classes.at(static_cast<std::size_t>((b.self - kTyObj) / 2)).c_str(),
                           mn == sh.method_names.end() ? "?" : mn->second.c_str(), in.pc, kind(in.args.at(0)), slot);
            }
            add(slot, kind(in.args.at(0)));
          }
        } else if (is_send(in.op) || in.op == mrb::OP_SUPER) {
          const bool sup = in.op == mrb::OP_SUPER, zero = in.op == mrb::OP_SEND0 || in.op == mrb::OP_SSEND0;
          const bool self_send = in.op == mrb::OP_SSEND || in.op == mrb::OP_SSEND0 || in.op == mrb::OP_SSENDB;
          const std::uint32_t c = zero ? 0 : sup ? in.args.at(1) : in.args.at(2);
          const unsigned n = c & 0x0f, k = (c >> 4) & 0x0f;
          std::vector<int> args;
          const bool positional = n < 15, kw = k != 0;
          for (unsigned r = 1; positional && r <= n; ++r) args.push_back(kind(in.args[0] + r));
          int recv = sup || self_send ? b.self : kind(in.args[0]);
          std::string name;
          if (sup) {
            const auto home = sh.frame_owner.find(&irep);
            const auto mn = sh.method_names.find(home == sh.frame_owner.end() ? &irep : home->second);
            if (mn != sh.method_names.end()) name = mn->second;
            recv = kTyNone;  // (a superclass's or a module's, below)
          } else {
            name = sym_at(irep, in.args.at(1), in.pc);
          }
          // ARRAY_NEW: a new Array of the site's. Its items are the second argument; nil with a size alone; anything with a block
          // (whose values the flow does not follow, and loses) or with one argument that may be an Array to copy.
          if (!sup && !self_send && g_arrs.on && name == "new" && flow_array_new(irep, b.insns, i)) {
            const int site = arrs_site(irep, in.pc);
            if (in.op == mrb::OP_SENDB) {
              arrs_store(site, kTyNone);
              for (const int v : args) arrs_show(v);
            } else if (n == 2) {
              arrs_store(site, args[1]);
            } else if (n == 1 && args[0] != kTyBot && args[0] != kTyInt && args[0] != kTySmall) {
              struct_spill_elems(args[0]);
              arrs_show(args[0]);
              arrs_store(site, kTyNone);
            }
            continue;
          }
          kws.clear();
          kw_splat = k == 15 || sup;  // (a super may pass the method's own keywords on)
          for (unsigned j = 0; positional && k != 15 && j < k; ++j) {
            const std::uint32_t key = in.args[0] + n + 1 + 2 * j;
            std::string kname;
            for (std::size_t d = i; d-- > 0;) {
              if (b.insns[d].args.empty() || b.insns[d].args[0] != key) continue;
              if (b.insns[d].op == mrb::OP_LOADSYM) kname = sym_at(irep, b.insns[d].args.at(1), b.insns[d].pc);
              break;
            }
            kws.push_back({kname, kind(key + 1)});
          }
          if (recv == kTyBot) {
            // (not reached yet: its block's value goes nowhere so far)
            if (g_arrs.on && (in.op == mrb::OP_SENDB || in.op == mrb::OP_SSENDB)) {
              const std::uint32_t breg = in.args[0] + (n == 15 ? 1 : n) + (k == 15 ? 1 : 2 * k) + 1;
              for (std::size_t j = i; j-- > 0;) {
                if (b.insns[j].args.empty() || b.insns[j].args[0] != breg) continue;
                if (b.insns[j].op == mrb::OP_BLOCK && b.insns[j].args.at(1) < irep.reps.size())
                  value_dropped_now.insert(&irep.reps[b.insns[j].args.at(1)]);
                break;
              }
            }
            continue;
          }
          if (!g_sflow.classes.empty() && !sup && !self_send) {
            // STRUCT_FLOW: a followed class's `new` fills its members from the arguments
            if (const auto at = g_sflow.new_sites.find({&irep, in.pc}); at != g_sflow.new_sites.end()) {
              if (const int made = struct_kind(at->second); made != kTyNone) {
                StructClass &sc = g_sflow.classes[static_cast<std::size_t>(at->second)];
                const bool plain = positional && !kw;
                for (std::size_t m = 0; m < sc.members.size(); ++m)
                  struct_store(at->second, m, !plain ? static_cast<int>(kTyNone) : m < args.size() ? args[m] : static_cast<int>(kTyNil));
                for (const unsigned r : reg_use(in).use) {
                  if (r > in.args[0] && (!plain || r - in.args[0] > sc.members.size())) arrs_lose(kind(r));
                }
                arrives(in.args[0], made);
                continue;
              }
            }
            if (struct_of(recv) >= 0) {
              const StructSend how = struct_send(sh, irep, b.insns, i, recv);
              if (how.handled) {
                struct_step(recv, how);
                continue;
              }
              if (!how.own) arrs_lose(recv);
              recv = kTyNone;
            }
          }
          // IVAR_SET: instance_variable_set of a computed name in a receiver that is not a method's self: the variables of
          // the receiver's class (and by flow_ivar of the classes above and below it) have no kind; of a receiver of no
          // known class, or a class or module itself, no variable has one.
          if (!sup && recv != kTyBot && fl.ivar_sites.count({&irep, in.pc}) != 0) {
            const int rk = ty_strip_nil(recv);
            const int id = ty_is_cls(rk) || ty_is_cls_sub(rk) || ty_is_mod(rk) ? -1 : flow_class(recv);
            if (id >= 0 && static_cast<std::size_t>(id) < fl.related.size() ? fl.ivar_any.insert(id).second
                                                                           : !std::exchange(fl.ivar_all, true)) {
              changed = true;
              ++edits;
            }
            if (g_arrs.on) arrs_lose(kind(in.args[0] + 2));
          }
          // COMPUTED_SEND_GUARD: the methods the send may select get arguments the flow does not follow, and their results
          // go to this send, which has no kind. (The send itself is the builtin's, or the program's own send: below.)
          if (const auto site = sup ? fl.send_sites.end() : fl.send_sites.find({&irep, in.pc}); site != fl.send_sites.end()) {
            if (g_arrs.on) {
              for (const unsigned r : reg_use(in).use) {
                if (r >= in.args[0]) arrs_lose(kind(r));
              }
            }
            const long argc = positional && !kw && fl.method_sites.count({&irep, in.pc}) == 0 ? static_cast<long>(n) - 1 : -1;
            const std::vector<std::pair<std::string, int>> held = kws;
            const bool held_splat = kw_splat;
            kws.clear();
            kw_splat = true;
            for (const int m : flow_send_names(sh, recv, site->second, argc)) {
              if (fl.sent.insert(m).second) {
                changed = true;
                ++edits;
              }
              pass(m, {}, false, true);
            }
            kws = held;
            kw_splat = held_splat;
          }
          // (RUNTIME_WRITERS: a writer made at run time keeps its argument in a variable the flow gives no kind)
          if (g_arrs.on && fl.dyn_writers && !sup && positional && !kw && n == 1 && !name.empty() && name.back() == '=' &&
              flow_dyn_reach(recv))
            arrs_lose(kind(in.args[0] + 1));
          const std::size_t passed = passes;
          bool arrs_args_kept = false;  // (the arguments are in parameters with kinds, or the builtin keeps none)
          if (g_arrs.on) {
            const bool has_blk = in.op == mrb::OP_SENDB || in.op == mrb::OP_SSENDB;
            const std::uint32_t a = in.args[0];
            auto lose_args = [&] {
              for (const unsigned r : reg_use(in).use) {
                if (r > a) arrs_lose(kind(r));
              }
            };
            if (has_blk && !sup && !self_send && k == 0 && n < 15 && drops_value.count(name) != 0 &&
                ((ty_exact_core(ty_strip_nil(recv)) &&
                  (arrs_class(recv) >= 0 ? arrs_core_name(sh, name, arrs_is_hash(recv))
                                         : sh.defined.count(name) == 0 && sh.native_names.count(name) == 0)) ||
                 (recv == kTyNone && flow_int_iter_drops(sh, name)))) {
              // the block of the call: the BLOCK that fills its register
              const std::uint32_t breg = a + n + 1;
              for (std::size_t j = i; j-- > 0;) {
                if (b.insns[j].args.empty() || b.insns[j].args[0] != breg) continue;
                if (b.insns[j].op == mrb::OP_BLOCK && b.insns[j].args.at(1) < irep.reps.size())
                  value_dropped_now.insert(&irep.reps[b.insns[j].args.at(1)]);
                break;
              }
            }
            const bool on_site = !sup && !self_send && arrs_class(recv) >= 0;
            const ArrUse use = on_site ? site_use(sh, recv, name, n, k, has_blk, n >= 1 && n < 15 && ty_num(args[0])) : kArrLose;
            // what the program's methods of the name may hand back (none on a site's Array the builtin answers)
            if (name != "new" && (!on_site || use == kArrLose))
              arrs_results(sup ? static_cast<int>(kTyNone) : recv, name, b.apart && !sup, [&](int k) { arrives(a, k); });
            if (on_site) {
              // (every builtin but a store and a question of its size or its identity reads the elements)
              static const std::set<std::string> blind = {"size", "length", "empty?", "nil?", "frozen?", "class", "object_id", "is_a?",
                                                          "kind_of?", "instance_of?", "respond_to?", "!", "key?", "has_key?",
                                                          "equal?", "clear", "freeze"};
              if (use != kArrPush && use != kArrInsert && use != kHshStore && blind.count(name) == 0) arrs_show(recv);
              // STRUCT_FLOW: struct elements stay in view through one element read, a store, a block whose parameter got the
              // element's kind, and what reads no element out
              {
                static const std::set<std::string> walks = {"each", "each_with_index", "reverse_each", "map", "collect", "flat_map",
                                                            "any?", "all?", "none?", "count", "find_index", "index", "sum",
                                                            "filter_map", "each_with_object"};
                static const std::set<std::string> compare = {"include?", "index", "rindex", "==", "!=", "count"};
                const bool kept = use == kArrElem || use == kArrPush || use == kArrInsert || use == kArrConcat ||
                                  blind.count(name) != 0 ||
                                  (has_blk ? walks.count(name) != 0 && g_sflow.typed_blocks.count({&irep, in.pc}) != 0
                                           : use == kArrSelf || compare.count(name) != 0);
                if (!kept) struct_spill_elems(recv);
                if (use == kArrElem && struct_elems(recv)) arrives(a, arrs_read(recv));
                if (use != kArrConcat && compare.count(name) == 0) {
                  for (const int v : args) struct_spill_elems(v);
                }
              }
              arrs_args_kept = true;
              switch (use) {
                case kArrLose:
                  arrs_lose(recv);
                  lose_args();
                  break;
                case kArrPush:
                  for (const int v : args) arrs_store(recv, v);
                  break;
                case kArrInsert:
                  for (std::size_t j = 1; j < args.size(); ++j) arrs_store(recv, args[j]);
                  break;
                case kHshStore:
                  arrs_lose(args[0]);
                  arrs_store(recv, args[1]);
                  break;
                case kArrConcat:
                  for (const int v : args) {
                    const int c = arrs_class(v);
                    arrs_show(v);
                    if (c < 0 || arrs_is_hash(v) != arrs_is_hash(recv)) arrs_lose(recv);
                    else if (g_arrs.elem[static_cast<std::size_t>(c)] != kTyBot) arrs_store(recv, g_arrs.elem[static_cast<std::size_t>(c)]);
                  }
                  break;
                default:
                  if (with_array.count(name) == 0) lose_args();
                  break;
              }
            } else if (!sup && !self_send && compares.count(name) != 0 && n == 1 && k == 0 &&
                       (ty_exact_core(ty_strip_nil(recv)) || ty_is_cls(recv) || ty_is_mod(recv)) && arrs_core_name(sh, name)) {
              arrs_args_kept = true;  // (a builtin that compares)
            } else if (k == 15 || n == 15 || mruby_builtin_name(name) || sh.native_names.count(name) != 0) {
              lose_args();  // (a builtin or a native may take it, or it is in a splat)
              arrs_args_kept = true;
            }
          }
          if (!sup && name == "new") {
            // Class#new runs initialize: that of the constant's class, else any
            if (!ty_is_cls(recv) && !ty_is_cls_sub(recv) && !self_send && const_known) {
              const std::string cn = flow_const_name(irep, b.insns, i, in.args[0]);
              if (!cn.empty() && assigned.count(last_name_segment(cn)) == 0) {
                for (const int id : const_class[last_name_segment(cn)]) {
                  for (const int m : flow_targets(sh, ty_inst_x(id), "initialize")) pass(m, args, positional, kw);
                }
                if (passes == passed && !arrs_args_kept) {
                  for (const int v : args) arrs_lose(v);
                  for (const auto &kv : kws) arrs_lose(kv.second);
                }
                continue;
              }
            }
            recv = ty_is_cls(recv)             ? ty_inst_x((recv - kTyObj - 1) / 2)
                   : ty_is_cls_sub(recv)     ? ty_inst(recv - kTyClsSub)
                   : self_send && b.cls >= 0 ? ty_inst(b.cls)
                                             : static_cast<int>(kTyNone);
            name = "initialize";
          }
          // (code apart holds no object of the covered classes, so a receiver nothing is known of is none)
          if (b.apart && flow_class(recv) < 0 && !ty_is_cls(recv) && !ty_is_cls_sub(recv) && !ty_is_mod(recv)) {
            if (!arrs_args_kept) {
              for (const int v : args) arrs_lose(v);
              for (const auto &kv : kws) arrs_lose(kv.second);
            }
            continue;
          }
          const auto up = sup && b.self != kTyNone ? g_class_chain.find(g_fact_classes[static_cast<std::size_t>((b.self - kTyObj) / 2)])
                                                   : g_class_chain.end();
          for (const int m : flow_targets(sh, recv, name)) {
            const auto own = fl.owner.find(m);
            // super reaches the classes above the one its method is in
            if (up != g_class_chain.end() && own != fl.owner.end() &&
                std::count(up->second.begin() + 1, up->second.end(), g_fact_classes[static_cast<std::size_t>(own->second)]) == 0)
              continue;
            pass(m, args, positional, kw);
          }
          // (ARRAY_ELEMS: no method of the program takes the arguments: a NoMethodError, or code the flow does not see)
          // (METHOD_MISSING: it may take them too, whatever the builtin of the name would keep)
          if ((passes == passed && !arrs_args_kept) || (!sup && flow_mm_reach(sh, recv, name))) {
            for (const int v : args) arrs_lose(v);
            for (const auto &kv : kws) arrs_lose(kv.second);
          }
        }
      }
    }
    if (value_dropped_now != value_dropped) {
      value_dropped = value_dropped_now;
      changed = true;
    }
    value_dropped_now.clear();
    // ARRAY_ELEMS: a reader anyone may call hands its variable's Array out
    if (g_arrs.on) {
      for (const auto &acc : sh.accessors) {
        const auto nm = name_of.find(acc.first);
        if (acc.second.second || (nm != name_of.end() && !is_open(nm->second) && fl.sent.count(acc.first) == 0)) continue;
        const auto w = fl.writes.find(acc.second.first);
        if (w == fl.writes.end()) continue;
        for (const auto &c : w->second) arrs_lose(c.second);
      }
    }
    for (const auto &[m, kinds] : writer) {
      const auto own = fl.owner.find(m);
      const std::string &iv = sh.accessors.at(m).first;
      if (own != fl.owner.end() && fl.ivar_none.count(iv) == 0)
        add(fl.writes[iv].emplace(own->second, static_cast<int>(kTyBot)).first->second, kinds[0]);
      if (g_arrs.on && own != fl.owner.end() && flow_dyn_reach(ty_inst(own->second))) arrs_lose(kinds[0]);
    }
    if (changed || g_arrs.changed != 0) continue;
    // (UNPACK_KINDS: a constant the flow never saw assigned has no kinds)
    for (auto &c : fl.unpack_consts) {
      for (int &k : c.second.elems) {
        if (k == kTyBot) add(k, kTyNone);
      }
    }
    // a parameter no call gives a value: a method nothing calls, or one the rules above missed; its body proves nothing
    for (auto &p : fl.params) {
      for (int &k : p.second) {
        if (k == kTyBot) add(k, kTyNone);
      }
    }
    for (auto &p : fl.kw) {
      for (auto &slot : p.second) {
        if (slot.second == kTyBot) add(slot.second, kTyNone);
      }
    }
    if (!changed && g_arrs.changed == 0) break;
  }
  g_arrs.frozen = true;
  g_arrs.live.clear();
  if (std::getenv("MRBBC_FLOW_STATS") != nullptr) {
    std::size_t kept = 0;
    for (std::size_t q = 0; q < g_arrs.parent.size(); ++q) kept += g_arrs.elem[static_cast<std::size_t>(arrs_find(static_cast<int>(q)))] != kTyNone;
    std::fprintf(stderr, "type_flow: %d rounds; array sites %zu, with elements known %zu\n", g_flow_rounds, g_arrs.parent.size(), kept);
    for (std::size_t q = 0; q < g_sflow.classes.size(); ++q) {
      const StructClass &sc = g_sflow.classes[q];
      std::string line;
      std::size_t known = 0;
      for (std::size_t m = 0; sc.off == nullptr && m < sc.members.size(); ++m) {
        const int k = struct_member_kind(static_cast<int>(q), m);
        known += k != kTyNone && k != kTyBot;
        const int plain = ty_strip_nil(k);
        line += " " + sc.members[m] + "=" + (ty_has_nil(k) && k != kTyNil ? "maybe:" : "") +
                (k == kTyNone ? std::string("?") : k == kTyNil ? std::string("nil") : arrs_class(plain) >= 0 ? std::string("site")
                                                                                                           : std::to_string(plain));
      }
      std::fprintf(stderr, "type_flow: struct %s: %zu members, %zu with a kind%s:%s\n", sc.full.c_str(), sc.members.size(), known,
                   sc.off != nullptr ? (std::string(" (not followed: ") + sc.off + ")").c_str()
                   : sc.site < 0     ? " (never made)"
                   : g_arrs.escaped[static_cast<std::size_t>(sc.site)] ? " (escaped)" : "",
                   line.c_str());
      if (sc.site >= 0) {
        if (const auto y = g_arrs.why_escaped.find(sc.site); y != g_arrs.why_escaped.end()) {
          const mrb::Irep *at = std::get<0>(y->second);
          const auto home = sh.frame_owner.find(at);
          const auto mn = sh.method_names.find(home == sh.frame_owner.end() ? at : home->second);
          std::fprintf(stderr, "type_flow:   out of view at %s pc %ld %s\n", mn == sh.method_names.end() ? "?" : mn->second.c_str(),
                       std::get<1>(y->second), std::get<2>(y->second).c_str());
        }
      }
    }
    for (const int c : g_flow.ivar_any)
      std::fprintf(stderr, "type_flow: %s: stores of computed names (instance_variable_set, writers made at run time)\n", g_fact_classes[static_cast<std::size_t>(c)].c_str());
    if (g_flow.ivar_all) std::fprintf(stderr, "type_flow: an instance_variable_set of a computed name in a receiver of no known class\n");
    for (const int c : g_flow.dyn_classes)
      std::fprintf(stderr, "type_flow: %s: readers made at run time\n", g_fact_classes[static_cast<std::size_t>(c)].c_str());
    // the instance variables of each class: how many have a kind, and how many of those may be nil
    {
      std::map<int, std::set<std::string>> vars;
      for (const auto &w : g_flow.writes) {
        for (const auto &c : w.second) vars[c.first].insert(w.first);
      }
      for (const auto &c : vars) {
        std::size_t kinds = 0, maybe = 0;
        for (const std::string &iv : c.second) {
          const int k = flow_ivar(c.first, iv);
          kinds += k != kTyNone;
          maybe += k != kTyNone && ty_has_nil(k);
        }
        std::fprintf(stderr, "type_flow: %s: %zu instance variables, %zu with a kind (%zu of them nil or it)\n",
                     g_fact_classes[static_cast<std::size_t>(c.first)].c_str(), c.second.size(), kinds, maybe);
      }
    }
    // MRBBC_FLOW_BODY=NAME: the facts before each instruction of the methods of that name (and of their blocks)
    if (const char *want = std::getenv("MRBBC_FLOW_BODY"); want != nullptr) {
      std::function<std::string(int)> show = [&](int k) -> std::string {
        if (k == kTyBot) return "bot";
        if (k == kTyNil) return "nil";
        if (ty_has_nil(k)) return "maybe:" + show(ty_strip_nil(k));
        if (arrs_class(k) >= 0) {
          const int e = g_arrs.elem[static_cast<std::size_t>(arrs_class(k))];
          std::string lost = "?";
          if (const auto y = g_arrs.why.find(arrs_class(k)); y != g_arrs.why.end()) {
            const mrb::Irep *at = std::get<0>(y->second);
            const auto home = sh.frame_owner.find(at);
            const auto mn = sh.method_names.find(home == sh.frame_owner.end() ? at : home->second);
            lost += " " + (mn == sh.method_names.end() ? std::string("?") : mn->second) + "@" + std::to_string(std::get<1>(y->second)) +
                    " " + std::get<2>(y->second);
          }
          return std::string(arrs_is_hash(k) ? "hash" : "array") + std::to_string(arrs_class(k)) + "<" +
                 (e == kTyNone ? lost : show(e)) + ">";
        }
        static const char *plain[] = {"none", "int", "small", "flt", "bool", "Array", "String", "Hash", "Range", "9"};
        if (k >= 0 && k < 10) return plain[k];
        if (ty_is_inst_x(k)) return "=" + g_fact_classes.at(static_cast<std::size_t>(inst_x_id(k)));
        if (ty_is_mod(k)) return "mod:" + g_fact_classes.at(static_cast<std::size_t>(k - kTyModBase));
        if (ty_is_cls_sub(k)) return "class<=:" + g_fact_classes.at(static_cast<std::size_t>(k - kTyClsSub));
        return (ty_is_inst(k) ? "" : "class:") + g_fact_classes.at(static_cast<std::size_t>((k - kTyObj) / 2));
      };
      for (const Body &b : bodies) {
        const auto home = sh.frame_owner.find(b.irep);
        const auto mn = sh.method_names.find(home == sh.frame_owner.end() ? b.irep : home->second);
        if (mn == sh.method_names.end() || mn->second != want) continue;
        const TypeFacts tf = type_facts_raw(*b.irep, b.insns, no_complex, nullptr, nullptr, nullptr);
        const auto mid = method_of.find(b.irep);
        const auto rk = mid == method_of.end() ? fl.ret.end() : fl.ret.find(mid->second);
        std::fprintf(stderr, "type_flow: %s%s%s\n", want, home == sh.frame_owner.end() ? "" : " (a block)",
                     rk == fl.ret.end() ? "" : (" gives " + show(rk->second)).c_str());
        for (std::size_t i = 0; i < b.insns.size(); ++i) {
          std::string line;
          for (const auto &e : tf[i]) line += " r" + std::to_string(e.first) + "=" + show(e.second);
          std::string args;
          for (const std::uint32_t x : b.insns[i].args) args += " " + std::to_string(x);
          const bool named = is_send(b.insns[i].op) || b.insns[i].op == mrb::OP_GETIV || b.insns[i].op == mrb::OP_SETIV;
          std::fprintf(stderr, "type_flow:   %zu %s%s%s |%s\n", b.insns[i].pc, mrb::op_name(b.insns[i].op), args.c_str(),
                       named ? (" " + sym_at(*b.irep, b.insns[i].args.at(1), b.insns[i].pc)).c_str() : "", line.c_str());
        }
      }
    }
    std::string refused;
    for (const char *name : {"[]", "[]=", "size", "length", "empty?", "push", "<<", "pop", "shift", "unshift", "insert", "first", "last",
                             "clear", "each", "each_with_index", "map", "select", "reject", "find", "any?", "all?", "include?",
                             "index", "delete", "delete_at", "concat", "dup", "sort", "sort_by", "join", "freeze", "==", "+", "-",
                             "min", "max", "sum", "count", "reverse", "compact", "uniq", "flatten", "inject", "fill", "replace"}) {
      if (!arrs_core_name(sh, name)) refused += std::string(" ") + name;
    }
    std::fprintf(stderr, "type_flow: names not Array's alone:%s\n", refused.c_str());
    // each instance variable that holds a site's Array: what its Arrays hold, or where the flow lost them
    for (const auto &w : fl.writes) {
      for (const auto &c : w.second) {
        const int cls = arrs_class(c.second);
        if (cls < 0) continue;
        const int e = g_arrs.elem[static_cast<std::size_t>(cls)];
        const bool esc = g_arrs.escaped[static_cast<std::size_t>(cls)];
        std::string what = esc ? "escaped" : e == kTyNone ? "elements unknown" : e == kTyBot ? "empty" : "kind " + std::to_string(e);
        const auto &whys = esc ? g_arrs.why_escaped : g_arrs.why;
        if (const auto y = whys.find(cls); (esc || e == kTyNone) && y != whys.end()) {
          const mrb::Irep *at = std::get<0>(y->second);
          const auto home = sh.frame_owner.find(at);
          const mrb::Irep *top = home == sh.frame_owner.end() ? at : home->second;
          const auto lex = sh.lexical.find(top);
          const auto mn = sh.method_names.find(top);
          what += " at " + (lex == sh.lexical.end() ? std::string("?") : lex->second) + "#" +
                  (mn == sh.method_names.end() ? std::string("?") : mn->second) + (top == at ? "" : " (a block)") + " pc " +
                  std::to_string(std::get<1>(y->second)) +
                  " " + std::get<2>(y->second);
        }
        std::fprintf(stderr, "type_flow: %s %s: %s\n", g_fact_classes.at(static_cast<std::size_t>(c.first)).c_str(), w.first.c_str(),
                     what.c_str());
      }
    }
  }
}
