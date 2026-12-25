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
  if (g_flow.ivar_none.count(iv) != 0 || g_flow.covered.count(id) == 0) return kTyNone;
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

// The kind of what a send of name to a receiver of kind recv gives (kTyNone: anything)
int flow_result(const Shared &sh, int recv, const std::string &name) {
  if (recv == kTyBot) return kTyBot;
  if (sh.methods_named.count(name) == 0) return kTyNone;
  auto known = g_flow.bindable.find(name);
  if (known == g_flow.bindable.end())
    known = g_flow.bindable.emplace(name, bindable_name(sh, name, true) && !is_foreign_singleton(name)).first;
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

// The instance variables each class's initialize sets in straight-line code before self can reach any other code
void flow_assured(const Shared &sh) {
  std::map<int, const mrb::Irep *> inits;
  std::set<int> twice;
  for (const mrb::Irep *body : sh.instance_defs) {
    const auto mn = sh.method_names.find(body);
    const auto sf = g_self_fact.find(body);
    if (mn == sh.method_names.end() || mn->second != "initialize" || sf == g_self_fact.end()) continue;
    if (!inits.emplace((sf->second - kTyObj) / 2, body).second) twice.insert((sf->second - kTyObj) / 2);
  }
  std::map<int, std::set<std::string>> own;
  std::function<const std::set<std::string> &(int, int)> of = [&](int id, int depth) -> const std::set<std::string> & {
    if (const auto it = own.find(id); it != own.end()) return it->second;
    std::set<std::string> set;
    const auto chain = g_class_chain.find(g_fact_classes[static_cast<std::size_t>(id)]);
    const int up = chain == g_class_chain.end() || chain->second.size() < 2 || kCoreSuper.count(chain->second[1]) != 0 || depth > 64
                       ? -1
                       : fact_class(chain->second[1]);
    const auto init = inits.find(id);
    if (init == inits.end()) {
      if (up >= 0) set = of(up, depth + 1);
    } else if (twice.count(id) == 0) {
      const mrb::Irep &body = *init->second;
      for (const mrb::Insn &in : decode_lowered(body)) {
        long long v = 0;
        if (in.op == mrb::OP_SETIV) {
          set.insert(sym_at(body, in.args.at(1), in.pc));
          continue;
        }
        if (in.op == mrb::OP_SUPER) {
          if (up < 0) break;
          const std::set<std::string> &more = of(up, depth + 1);
          set.insert(more.begin(), more.end());
          break;  // (the superclass's initialize may have given self away)
        }
        // no jump, and nothing that holds self: LOADSELF, a self call and a block end it. A call on another object runs code
        // that has no self to read
        if (loadi_value(in, v) || in.op == mrb::OP_NOP || (in.op == mrb::OP_ENTER && in.pc == 0) ||
            (in.op == mrb::OP_MOVE && in.args.at(1) != 0) || in.op == mrb::OP_LOADNIL || in.op == mrb::OP_LOADTRUE ||
            in.op == mrb::OP_LOADFALSE || in.op == mrb::OP_LOADSYM || in.op == mrb::OP_LOADL || in.op == mrb::OP_LOADI8 ||
            in.op == mrb::OP_LOADINEG || in.op == mrb::OP_LOADI16 || in.op == mrb::OP_LOADI32 || in.op == mrb::OP_STRING ||
            in.op == mrb::OP_FSTRING || in.op == mrb::OP_ARRAY || in.op == mrb::OP_ARRAY2 || in.op == mrb::OP_HASH ||
            in.op == mrb::OP_GETCONST || in.op == mrb::OP_GETMCNST || in.op == mrb::OP_GETIV || in.op == mrb::OP_SEND ||
            in.op == mrb::OP_SEND0 || in.op == mrb::OP_GETIDX || arith_op(in.op) || in.op == mrb::OP_ADDI || in.op == mrb::OP_SUBI)
          continue;
        break;
      }
      // (an initialize with optional parameters starts with a jump table)
      if (params_of(body).opt != 0) set.clear();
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
    const std::vector<unsigned> def = reg_use(w).def;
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
    const std::vector<unsigned> def = reg_use(insns[--d]).def;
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

// Why the program has no type flow, or null. Facts need every call and every store of an instance variable to be code the
// lowering sees: no method called by a computed name (send, a Symbol made at run time given as a block or to inject), no
// reflection on instance variables, and for a program with natives the names their sources spell (--native-names).
// Natives, Marshal and another image's code are why --type-flow-in names the classes: only the program handles those.
const char *flow_refusal(const Shared &sh, const std::vector<const mrb::Irep *> &all, const LowerOptions &options,
                         std::set<std::string> &names) {
  if (!g_type_flow || g_module_mode || !g_direct_static_sends) return "off";
  if (sh.direct_disabled || g_self_fact.empty()) return "a rebinding of methods";
  if (g_subclass_unknown || g_chain_unknown_global) return "a class not known";
  if (sh.dm_id >= 0 || sh.dyn_reader >= 0 || sh.dyn_writer >= 0) return "methods defined at run time";
  if (sh.defined.count("method_missing") != 0 || sh.native_names.count("method_missing") != 0) return "method_missing";
  const bool named = options.native_names_given && !sh.native_owners.empty() && !options.type_flow_in.empty();
  if (!sh.native_names.empty() && !named) return "natives of unknown calls";
  static const std::set<std::string> computed = {
      "send", "__send__", "public_send", "method", "public_method", "instance_method", "public_instance_method", "unbind",
      "singleton_method", "define_method", "define_singleton_method", "instance_variable_set", "remove_instance_variable",
      "allocate", "each_object", "eval", "instance_eval", "instance_exec", "class_eval", "class_exec", "module_eval",
      "module_exec", "binding", "callcc"};
  static const std::set<std::string> sends = {"send", "__send__", "public_send"};
  std::set<std::string> computed_names;
  // (a self call: x.load is Marshal's or the program's own)
  static const std::set<std::string> loads = {"require", "require_relative", "load", "autoload"};
  for (const mrb::Irep *irep : all) {
    const std::vector<mrb::Insn> insns = decode_lowered(*irep);
    for (std::size_t i = 0; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      if ((in.op == mrb::OP_SSEND || in.op == mrb::OP_SSEND0 || in.op == mrb::OP_SSENDB) &&
          loads.count(sym_at(*irep, in.args.at(1), in.pc)) != 0)
        return "code loaded at run time";
      if (is_send(in.op)) {
        const std::string name = sym_at(*irep, in.args.at(1), in.pc);
        // (type_class_prepare's blockless_raising_eval: an eval with no block runs no Ruby)
        const bool raises = in.op != mrb::OP_SENDB && in.op != mrb::OP_SSENDB &&
                            (name == "eval" || name == "instance_eval" || name == "class_eval" || name == "module_eval");
        if (const auto at = computed.find(name); at != computed.end() && !raises) {
          // (the prelude's own inject sends the Symbol it was given, which its calls have tested)
          const auto home = sh.frame_owner.find(irep);
          const mrb::Irep *body = home == sh.frame_owner.end() ? irep : home->second;
          const auto mn = sh.method_names.find(body);
          const auto lex = sh.lexical.find(body);
          const bool given = sends.count(name) != 0 && mn != sh.method_names.end() && kFlowBySymbol.count(mn->second) != 0 &&
                             lex != sh.lexical.end() && (lex->second == "Enumerable" || lex->second == "Array");
          if (!given) return at->c_str();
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

  for (const char *hook : {"coerce", "method_added", "singleton_method_added", "method_removed", "method_undefined", "to_ary", "to_hash",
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
  std::map<int, std::vector<int>> writer;  // an attr_writer's number -> the kind given it (one element)
  std::map<int, std::vector<int> *> params_of_method;
  std::set<int> loose;  // the methods that take more than their required parameters
  for (const auto &[name, ids] : sh.methods_named) {
    if (is_open(name)) continue;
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
      // the leading required parameters take a call's first arguments whatever follows them (optional ones, a rest, keywords)
      if (p.req == 0 || p.post != 0) continue;
      if (p.opt != 0 || p.rest != 0 || p.kd != 0 || p.kdict) loose.insert(m);
      if (name == "initialize") {
        const auto own = fl.owner.find(m);
        if (new_open || own == fl.owner.end() || fl.covered.count(own->second) == 0) continue;
        bool native = false;
        for (const int d : fl.related[static_cast<std::size_t>(own->second)])
          native = native || sh.native_owners.count(last_name_segment(g_fact_classes[static_cast<std::size_t>(d)])) != 0;
        if (native) continue;
      }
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
    if (sh.pruned.count(irep) == 0 && sh.pruned.count(top) == 0) bodies.push_back(std::move(b));
  }
  flow_assured(sh);
  for (const auto &m : sh.method_ids) {
    const mrb::Irep *body = m.first;
    if (body == nullptr || sh.pruned.count(body) != 0) continue;
    fl.ret[m.second] = body->catches.empty() ? kTyBot : static_cast<int>(kTyNone);
  }

  for (const auto &w : open_writes) {
    if (fl.ivar_none.count(w.first) == 0) fl.writes[w.first][w.second] = kTyNone;
  }
  fl.on = true;
  bool changed = true;
  auto add = [&](int &to, int k) {
    const int j = ty_join(to, k);
    if (j == to) return;
    to = j;
    changed = true;
  };
  // args: the call's positional arguments, when it has no splat (known). With keywords (kw) their Hash may be the next one.
  auto pass = [&](int m, const std::vector<int> &args, bool known, bool kw) {
    const auto at = params_of_method.find(m);
    if (at == params_of_method.end()) return;
    std::vector<int> &to = *at->second;
    if (known && !kw && (loose.count(m) != 0 ? args.size() < to.size() : args.size() != to.size())) return;  // (an ArgumentError)
    for (std::size_t i = 0; i < to.size(); ++i) add(to[i], known && i < args.size() ? args[i] : static_cast<int>(kTyNone));
  };
  for (g_flow_rounds = 0;; ++g_flow_rounds) {
    changed = false;
    // (the lattice is finite and the kinds only go up, so this ends; the bound is for a fault of the rule itself)
    if (g_flow_rounds > 200) {
      g_flow = TypeFlow{};
      g_flow_off = "no fixpoint";
      std::fprintf(stderr, "type_flow: off (%s)\n", g_flow_off);
      return;
    }
    for (const Body &b : bodies) {
      const mrb::Irep &irep = *b.irep;
      std::vector<bool> reached;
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
          if (mine != method_of.end()) add(fl.ret[mine->second], k);
        };
        if (in.op == mrb::OP_RETURN_BLK || (method_body && in.op == mrb::OP_RETURN)) give(kind(in.args.at(0)));
        else if (method_body && in.op == mrb::OP_RETSELF) give(kind(0));
        else if (method_body && (in.op == mrb::OP_RETTRUE || in.op == mrb::OP_RETFALSE)) give(kTyBool);
        else if (method_body && in.op == mrb::OP_RETNIL) give(kTyNil);
        else if (in.op == mrb::OP_SETIV && b.self != kTyNone) {
          const std::string iv = sym_at(irep, in.args.at(1), in.pc);
          if (fl.ivar_none.count(iv) == 0)
            add(fl.writes[iv].emplace((b.self - kTyObj) / 2, static_cast<int>(kTyBot)).first->second, kind(in.args.at(0)));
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
          if (recv == kTyBot) continue;
          if (!sup && name == "new") {
            // Class#new runs initialize: that of the constant's class, else any
            if (!ty_is_cls(recv) && !self_send && const_known) {
              const std::string cn = flow_const_name(irep, b.insns, i, in.args[0]);
              if (!cn.empty() && assigned.count(last_name_segment(cn)) == 0) {
                for (const int id : const_class[last_name_segment(cn)]) {
                  for (const int m : flow_targets(sh, ty_inst_x(id), "initialize")) pass(m, args, positional, kw);
                }
                continue;
              }
            }
            recv = ty_is_cls(recv)             ? ty_inst_x((recv - kTyObj - 1) / 2)
                   : self_send && b.cls >= 0 ? ty_inst(b.cls)
                                             : static_cast<int>(kTyNone);
            name = "initialize";
          }
          // (code apart holds no object of the covered classes, so a receiver nothing is known of is none)
          if (b.apart && flow_class(recv) < 0 && !ty_is_cls(recv) && !ty_is_mod(recv)) continue;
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
        }
      }
    }
    for (const auto &[m, kinds] : writer) {
      const auto own = fl.owner.find(m);
      const std::string &iv = sh.accessors.at(m).first;
      if (own != fl.owner.end() && fl.ivar_none.count(iv) == 0)
        add(fl.writes[iv].emplace(own->second, static_cast<int>(kTyBot)).first->second, kinds[0]);
    }
    if (changed) continue;
    // a parameter no call gives a value: a method nothing calls, or one the rules above missed; its body proves nothing
    for (auto &p : fl.params) {
      for (int &k : p.second) {
        if (k == kTyBot) add(k, kTyNone);
      }
    }
    if (!changed) break;
  }
}
