std::string attr_site_learn_ir(Ctx &c, const std::string &args);  // (mrb_lower_send.hpp)
// Part of mrb_lower.cpp (included there, inside its anonymous namespace): the whole-program passes that run before any
// function is lowered (collect and the *_prepare family: constants, instance variable layouts, direct and static sends,
// inlined callees) and the emitters they share.

// The names of the base of the CLASS or MODULE insns[i] when it is a constant chain, `A::B` of `class A::B::C`: GETCONST A and GETMCNST B
// into R[a], after which only the superclass R[a+1] is loaded. Empty for a class of no base, or another one.
std::vector<std::string> class_base_chain(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t i) {
  const mrb::Insn &in = insns[i];
  std::size_t j = before(insns, i);
  while (j < insns.size() && (insns[j].op == mrb::OP_LOADNIL || insns[j].op == mrb::OP_GETCONST || insns[j].op == mrb::OP_GETMCNST ||
                              insns[j].op == mrb::OP_OCLASS) &&  // (`< ::C`: OCLASS R[a+1], then GETMCNST)
         insns[j].args[0] == in.args[0] + 1 && in.op == mrb::OP_CLASS)
    j = before(insns, j);
  std::vector<std::string> chain;
  while (j < insns.size() && insns[j].op == mrb::OP_GETMCNST && insns[j].args[0] == in.args[0]) {
    chain.insert(chain.begin(), sym_at(irep, insns[j].args[1], insns[j].pc));
    j = before(insns, j);
  }
  if (j >= insns.size() || insns[j].op != mrb::OP_GETCONST || insns[j].args[0] != in.args[0]) return {};
  chain.insert(chain.begin(), sym_at(irep, insns[j].args[1], insns[j].pc));
  return chain;
}

// Shared::type_paths: the constants that the class and module bodies and the top level of the program make, by full name (a base is
// taken as a constant of the scope the class is written in).
void collect_type_paths(Shared &sh, const mrb::Irep &irep, const std::string &scope) {
  const std::vector<mrb::Insn> &insns = decode_lowered(irep);
  std::map<std::uint32_t, std::string> pending;
  for (std::size_t i = 0; i < insns.size(); ++i) {
    const mrb::Insn &in = insns[i];
    if (in.op == mrb::OP_SETCONST) {
      const std::string path = (scope.empty() ? "" : scope + "::") + sym_at(irep, in.args[1], in.pc);
      sh.type_paths.insert(path);
      sh.not_factories.insert(path);
    } else if (in.op == mrb::OP_CLASS || in.op == mrb::OP_MODULE) {
      std::string path = scope.empty() ? "" : scope + "::";
      for (const std::string &part : class_base_chain(irep, insns, i)) path += part + "::";
      pending[in.args[0]] = path + sym_at(irep, in.args[1], in.pc);
      sh.type_paths.insert(pending[in.args[0]]);
      const std::size_t sup = before(insns, i);
      const bool has_sup = in.op == mrb::OP_CLASS && sup < insns.size() && insns[sup].args.size() > 0 && insns[sup].args[0] == in.args[0] + 1;
      if (has_sup && insns[sup].op == mrb::OP_GETCONST && sym_at(irep, insns[sup].args[1], insns[sup].pc) == "Struct")
        sh.struct_factories.insert(pending[in.args[0]]);
      else if (!has_sup || insns[sup].op != mrb::OP_LOADNIL)
        sh.not_factories.insert(pending[in.args[0]]);
    } else if (in.op == mrb::OP_SDEF) {
      if (sym_at(irep, in.args[1], in.pc) == "new") sh.not_factories.insert(scope);
    } else if (in.op == mrb::OP_SCLASS) {
      pending.erase(in.args[0]);
      for (const mrb::Irep &body : irep.reps)  // (a `class << self` that defines new)
        for (const mrb::Insn &d : decode_lowered(body))
          if (d.op == mrb::OP_TDEF && sym_at(body, d.args[1], d.pc) == "new") sh.not_factories.insert(scope);
    } else if (in.op == mrb::OP_EXEC && pending.count(in.args[0]) != 0) {
      collect_type_paths(sh, child_at(irep, in.args[1], in.pc), pending[in.args[0]]);
    }
  }
}

// g_struct_factory_sites: each constant read whose lexical scopes find, innermost first, a class of Struct with no members
void mark_struct_factories(const Shared &sh, const mrb::Irep &irep, const std::string &scope) {
  const std::vector<mrb::Insn> &insns = decode_lowered(irep);
  std::map<std::uint32_t, std::string> pending;
  std::map<std::size_t, std::string> inner;  // child -> the scope its class body opens
  std::map<std::size_t, std::string> path_at;  // a constant read -> the full name of what it reads (A, then A::B of the GETMCNST after it)
  const auto factory = [&](std::size_t i, const std::string &path) {
    path_at[i] = path;
    if (sh.struct_factories.count(path) != 0 && sh.not_factories.count(path) == 0) g_struct_factory_sites.insert({&irep, insns[i].pc});
  };
  for (std::size_t i = 0; i < insns.size(); ++i) {
    const mrb::Insn &in = insns[i];
    if (in.op == mrb::OP_GETCONST) {
      const std::string name = sym_at(irep, in.args[1], in.pc);
      for (std::string at = scope;;) {
        const std::string path = at.empty() ? name : at + "::" + name;
        if (sh.type_paths.count(path) != 0) {
          factory(i, path);
          break;
        }
        if (at.empty()) break;
        const std::size_t cut = at.rfind("::");
        at = cut == std::string::npos ? std::string() : at.substr(0, cut);
      }
    } else if (in.op == mrb::OP_GETMCNST) {
      const std::size_t base = before(insns, i);
      if (base < insns.size() && path_at.count(base) != 0 && insns[base].args[0] == in.args[0])
        factory(i, path_at[base] + "::" + sym_at(irep, in.args[1], in.pc));
    } else if (in.op == mrb::OP_CLASS || in.op == mrb::OP_MODULE) {
      std::string path = scope.empty() ? "" : scope + "::";
      for (const std::string &part : class_base_chain(irep, insns, i)) path += part + "::";
      pending[in.args[0]] = path + sym_at(irep, in.args[1], in.pc);
    } else if (in.op == mrb::OP_SCLASS) {
      pending.erase(in.args[0]);
    } else if (in.op == mrb::OP_EXEC && pending.count(in.args[0]) != 0) {
      inner[in.args[1]] = pending[in.args[0]];
    }
  }
  for (std::size_t r = 0; r < irep.reps.size(); ++r) mark_struct_factories(sh, irep.reps[r], inner.count(r) != 0 ? inner[r] : scope);
}

// The call a send instruction makes, as the passes that list a program's declarations read it. A send, __send__ or
// public_send of a literal name is the call of that name (lower_send_family, after drop_name): its operands are one
// register up (R[base+1] is the first), and its receiver is not known to be self.
struct CallShape {
  std::string name;
  unsigned base, n, k;
  bool self_call;
};
CallShape call_shape(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t i) {
  const mrb::Insn &in = insns[i];
  const bool zero = in.op == mrb::OP_SEND0 || in.op == mrb::OP_SSEND0;
  CallShape cs{sym_at(irep, in.args[1], in.pc), in.args[0], zero ? 0 : (in.args[2] & 0x0f), zero ? 0 : (in.args[2] >> 4),
               in.op == mrb::OP_SSEND || in.op == mrb::OP_SSEND0 || in.op == mrb::OP_SSENDB};
  for (std::string lit; (cs.name == "send" || cs.name == "__send__" || cs.name == "public_send") && cs.k == 0 && cs.n >= 1 &&
                        cs.n != 15 && literal_name(irep, insns, i, cs.base + 1, lit);) {
    cs.name = lit;
    --cs.n;
    ++cs.base;
    cs.self_call = false;
  }
  return cs;
}

// The call at insns[i] that leaves the program without closed constants and constant slots, "" for any other (a literal send
// of one is that call). CONST_NARROW (--no-const-narrow turns it off): const_get only reads the constant tables, which every
// definition still fills (what it can run, an autoload or a const_missing of the program's, is its own reason), and const_set
// or remove_const of a literal name changes the constants of that name alone, which go to `names` (const_dynamic). A name
// no literal gives (a computed one, a splat, keywords) still switches them all off. A Method, an alias, a Symbol's to_proc or
// a computed send of either is refused by the runtime (static_dyn_check, mrbbc_method_new).
std::string const_rebind(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t i,
                         std::set<std::string> *names = nullptr) {
  if (!is_send(insns[i].op)) return std::string();
  const CallShape cs = call_shape(irep, insns, i);
  if (cs.name == "const_missing" || cs.name == "autoload") return cs.name;
  if (cs.name == "const_get") return g_const_narrow ? std::string() : cs.name;
  if (cs.name != "const_set" && cs.name != "remove_const") return std::string();
  std::string lit;
  if (!g_const_narrow || cs.k != 0 || cs.n < 1 || cs.n == 15 || !literal_name(irep, insns, i, cs.base + 1, lit)) return cs.name;
  if (names != nullptr) names->insert(lit);
  return std::string();
}

// CONST_NARROW: whether a const_set or remove_const of the program names the constant `def` (a full name, perhaps with a
// "\x01native:" or "\x01host:" mark) or a class or module it is read through, so that its reads stay lookups.
bool const_dynamic(const Shared &sh, const std::string &def) {
  if (sh.dyn_consts.empty()) return false;
  std::size_t at = def.empty() || def[0] != '\x01' ? 0 : def.find(':') + 1;
  while (at <= def.size()) {
    std::size_t sep = def.find("::", at);
    if (sep == std::string::npos) sep = def.size();
    if (sh.dyn_consts.count(def.substr(at, sep - at)) != 0) return true;
    at = sep + 2;
  }
  return false;
}

// CONST_NARROW: the names, from every body of the program
void const_names_prepare(Shared &sh, const mrb::Irep &root) {
  sh.dyn_consts.clear();
  std::vector<const mrb::Irep *> todo{&root};
  for (std::size_t q = 0; q < todo.size(); ++q) {
    const std::vector<mrb::Insn> &insns = decode_lowered(*todo[q]);
    for (std::size_t i = 0; i < insns.size(); ++i) const_rebind(*todo[q], insns, i, &sh.dyn_consts);
    for (const mrb::Irep &child : todo[q]->reps) todo.push_back(&child);
  }
}

// Whether a program has the name, as a symbol or a string.
bool names_anywhere(const mrb::Irep &irep, const std::string &name) {
  for (std::size_t i = 0; i < irep.syms.size(); ++i)
    if (irep.syms[i] == name) return true;
  for (const auto &p : irep.pool)
    if (p.kind == mrb::Pool::Kind::Str && p.s == name) return true;
  return std::any_of(irep.reps.begin(), irep.reps.end(), [&](const mrb::Irep &r) { return names_anywhere(r, name); });
}

// The lexical scope of an irep as the runtime's constant lookup takes it: its name, then "#" and the bodies (scope_chain).
std::string const_scope(const Shared &sh, const mrb::Irep &irep) {
  const auto scope = sh.lexical.find(&irep);
  if (scope == sh.lexical.end() || scope->second.empty()) return std::string();
  const auto chain = sh.scope_chain.find(&irep);
  return chain == sh.scope_chain.end() || chain->second.empty() ? scope->second : scope->second + "#" + chain->second;
}

void collect(Shared &sh, const mrb::Irep &irep, Kind kind, bool home_main, bool home_prog, const mrb::Irep *method) {
  if (kind == Kind::Main && sh.type_paths.empty()) {
    collect_type_paths(sh, irep, std::string());
    g_struct_factory_sites.clear();
    if (!g_module_mode && !sh.struct_factories.empty()) mark_struct_factories(sh, irep, std::string());
  }
  // what each child is: a method body (TDEF), a block body (BLOCK) or a class body (EXEC), and for a block whether its home
  // is not a method (the block is made by the main program, a class body, or a block of one of those)
  const bool child_home_main = kind == Kind::Main || kind == Kind::Class || (kind == Kind::Block && home_main);
  // whether the home of a child block is the main program (not a class body, nor a method)
  const bool child_home_prog = kind == Kind::Main || (kind == Kind::Block && home_prog);
  std::vector<bool> child_prog(irep.reps.size(), false);
  const mrb::Irep *own = kind == Kind::Method ? &irep : method;  // the method the blocks of this irep are made in
  std::vector<std::pair<Kind, bool>> child_kind(irep.reps.size(), std::make_pair(Kind::Method, false));
  const std::vector<mrb::Insn> &insns = decode_lowered(irep);
  fitem_scan(sh, insns);
  fitem_map_scan(sh, irep, insns);  // (Float block results)
  // singleton: a def obj.name (SDEF), a method of the receiver's singleton class, dispatched like a name of a class body
  // and never a top-level method
  auto add_def = [&](std::uint32_t child, std::uint32_t sym, std::size_t pc, bool singleton) {
    const mrb::Irep *body = &child_at(irep, child, pc);
    if (sh.method_ids.count(body) == 0) {
      sh.method_ids[body] = next_method_id(sh);
      sh.methods.push_back(body);
    }
    const std::string name = sym_at(irep, sym, pc);
    sh.defined.insert(name);
    if (name == "freeze" && !singleton) {
      if (kind == Kind::Class && sh.sclass_bodies.count(&irep) == 0) sh.freeze_bodies.insert(&irep);
      else if (kind != Kind::Class) sh.freeze_other = true;  // (a class << self body's is a singleton's)
    }
    sh.method_names[body] = name;
    if (singleton) sh.singleton_bodies.insert(body);
    if (kind == Kind::Class) sh.method_class[body] = &irep;
    if (kind == Kind::Block && !singleton) sh.block_defs.insert(body);
    if (!singleton && kind == Kind::Class && sh.sclass_bodies.count(&irep) == 0) {
      sh.instance_defs.insert(body);
      sh.class_defined[&irep].insert(name);
    }
    if (singleton || kind == Kind::Class || kind == Kind::Block) sh.in_class.insert(name);
    if (!singleton && kind == Kind::Main) {
      sh.top.insert(name);
      sh.top_methods[name].push_back(body);
    }
    child_kind[child] = std::make_pair(Kind::Method, false);
  };
  // the class or module name each register was given by a CLASS or MODULE in this body, for the EXEC that runs its body
  std::map<std::uint32_t, std::string> pending_cls;
  std::map<std::uint32_t, std::string> child_name;  // child index -> the class name its body runs under
  std::map<std::uint32_t, bool> pending_hash_sub;    // the register of a CLASS whose superclass is Hash
  std::map<std::uint32_t, std::string> pending_super;  // the register of a CLASS -> its superclass (class_super)
  std::set<std::uint32_t> pending_module;             // the registers a MODULE gave the body they run (module_bodies)
  std::set<std::uint32_t> sclass_child;              // the children that are `class << self` bodies (sclass_self)
  std::map<std::uint32_t, std::string> sclass_const;  // the children that are `class << Const` bodies: the constant
  for (std::size_t i = 0; i < insns.size(); ++i) {
    const mrb::Insn &in = insns[i];
    if ((in.op == mrb::OP_SDEF || in.op == mrb::OP_SCLASS) && i > 0) {
      const std::size_t p = before(insns, i);
      if (p < insns.size() && insns[p].op == mrb::OP_GETCONST && insns[p].args.at(0) == in.args.at(0))
        sh.sdef_consts.insert(sym_at(irep, insns[p].args.at(1), insns[p].pc));
      if (p < insns.size() && insns[p].op == mrb::OP_GETCONST && in.op == mrb::OP_SDEF)
        sh.const_sdefs.insert(&child_at(irep, in.args.at(2), in.pc));
    }
    if (in.op == mrb::OP_RETURN_BLK && kind == Kind::Block && home_prog) sh.top_return = true;
    if (in.op == mrb::OP_SSENDB || in.op == mrb::OP_SENDB) {
      const std::string call = sym_at(irep, in.args[1], in.pc);
      if (call == "lambda" || call == "define_method" || call == "define_singleton_method") {
        const std::size_t prev = before(insns, i);
        const unsigned breg = block_reg(in.args[0], in.args[2] & 0x0fu, in.args[2] >> 4);
        if (prev < insns.size() && insns[prev].op == mrb::OP_BLOCK && insns[prev].args[0] == breg)
          sh.literal_block_of[&child_at(irep, insns[prev].args[1], insns[prev].pc)] = call;
      }
    }
    if (in.op == mrb::OP_CLASS || in.op == mrb::OP_MODULE) {
      if (in.op == mrb::OP_MODULE) pending_module.insert(in.args[0]);
      else pending_module.erase(in.args[0]);
      pending_cls[in.args[0]] = sym_at(irep, in.args[1], in.pc);
      // `class X < Hash` (or `< Array`): the superclass R[a+1] is GETCONST Hash (Array), just before the CLASS
      const std::size_t sup = before(insns, i);
      const std::string sup_name = in.op == mrb::OP_CLASS && sup < insns.size() && insns[sup].op == mrb::OP_GETCONST &&
                                   insns[sup].args[0] == in.args[0] + 1 ? sym_at(irep, insns[sup].args[1], insns[sup].pc) : "";
      pending_hash_sub[in.args[0]] = sup_name == "Hash" || sup_name == "Array";
      if (in.op == mrb::OP_CLASS && sup < insns.size() && insns[sup].args[0] == in.args[0] + 1) {
        // a constant (GETCONST), or a constant path: GETCONST of the base into the register, then GETMCNST of each further name
        // into it (the names joined by "::", as written); anything else is "?"
        std::string path;
        std::vector<std::string> dmembers;
        if (insns[sup].op == mrb::OP_GETCONST) {
          path = sym_at(irep, insns[sup].args[1], insns[sup].pc);
        } else if (insns[sup].op == mrb::OP_GETMCNST) {
          std::vector<std::string> names;
          std::size_t j = sup;
          while (j < insns.size() && insns[j].op == mrb::OP_GETMCNST && insns[j].args[0] == in.args[0] + 1) {
            names.insert(names.begin(), sym_at(irep, insns[j].args[1], insns[j].pc));
            j = before(insns, j);
          }
          if (j < insns.size() && insns[j].op == mrb::OP_GETCONST && insns[j].args[0] == in.args[0] + 1) {
            path = sym_at(irep, insns[j].args[1], insns[j].pc);
            for (const std::string &nm : names) path += "::" + nm;
          } else {
            path = "?";
          }
        } else if (insns[sup].op == mrb::OP_LOADNIL) {
          path = "";
        } else if (!struct_names(irep, insns, sup).empty()) {
          path = "Struct";
        } else if (data_names(irep, insns, sup, dmembers)) {
          path = "Data";
        } else {
          path = "?";
        }
        pending_super[in.args[0]] = path;
        if (path == "BasicObject") sh.basic_object = true;
      }
      // `class A::B` (or `class A::B::C`): the base R[a] is a constant chain. The body's cref is the one class A::B, not A then B:
      // the scope is written "A|B" (`|` joins the names of one cref; the runtime reads it as `::` and never walks out to A). In a
      // scope M the base is M's own constant A when the program makes one there or nowhere it could be seen from (M::A may be a module
      // that Zeitwerk makes for a directory): "M::A|B". A base of an outer scope has no such name, and keeps the last one.
      const std::vector<std::string> chain = class_base_chain(irep, insns, i);
      if (!chain.empty()) {
        const auto lx = sh.lexical.find(&irep);
        std::string outer = lx == sh.lexical.end() ? std::string() : lx->second;
        for (std::size_t bar = outer.find('|'); bar != std::string::npos; bar = outer.find('|', bar)) outer.replace(bar, 1, "::");
        bool own = outer.empty() || (outer.find("<<") == std::string::npos && sh.type_paths.count(outer + "::" + chain[0]) != 0);
        if (!own && outer.find("<<") == std::string::npos) {
          own = true;
          for (std::string at = outer; !at.empty() && own;) {
            const std::size_t cut = at.rfind("::");
            at = cut == std::string::npos ? std::string() : at.substr(0, cut);
            own = sh.type_paths.count(at.empty() ? chain[0] : at + "::" + chain[0]) == 0;
          }
        }
        if (own) {
          std::string base;
          for (const std::string &part : chain) base += part + "|";
          pending_cls[in.args[0]] = base + pending_cls[in.args[0]];
        }
      }
    }
    if (in.op == mrb::OP_CLASS || in.op == mrb::OP_MODULE) sh.const_names.insert(sym_at(irep, in.args[1], in.pc));
    if (kind == Kind::Class && (in.op == mrb::OP_SSEND || in.op == mrb::OP_SEND || in.op == mrb::OP_SSENDB || in.op == mrb::OP_SENDB)) {
      const std::string call = sym_at(irep, in.args[1], in.pc);
      if (call == "include" || call == "prepend" || call == "extend") sh.mixin_bodies.insert(&irep);
    }
    if (in.op == mrb::OP_SETCONST || in.op == mrb::OP_SETMCNST) {
      const std::string cname = sym_at(irep, in.args[1], in.pc);
      sh.const_names.insert(cname);
      const_string_scan(sh, irep, insns, i, cname);
      std::vector<std::string> elems;
      if (sh.const_string_arrays_bad.count(cname) == 0 && literal_string_array(sh, irep, insns, i, in.args[0], elems) &&
          (sh.const_string_arrays.count(cname) == 0 || sh.const_string_arrays[cname] == elems)) {
        sh.const_string_arrays[cname] = std::move(elems);
      } else {
        sh.const_string_arrays.erase(cname);
        sh.const_string_arrays_bad.insert(cname);
      }
    }
    if ((in.op == mrb::OP_GETCONST || in.op == mrb::OP_SSEND) && sym_at(irep, in.args[1], in.pc) == "URI") sh.uses_uri = true;
    if ((in.op == mrb::OP_GETCONST || in.op == mrb::OP_GETMCNST) && sym_at(irep, in.args[1], in.pc) == "WeakRef") sh.weakref = true;
    if ((in.op == mrb::OP_GETCONST || in.op == mrb::OP_GETMCNST) && sym_at(irep, in.args[1], in.pc) == "Enumerable") sh.enumerable = true;
    if (in.op == mrb::OP_GETCONST && sym_at(irep, in.args[1], in.pc) == "Struct") sh.structs = true;
    if (in.op == mrb::OP_GETCONST && sym_at(irep, in.args[1], in.pc) == "Enumerator") sh.enumerator = true;
    // (a block's ALIAS declares its name too: lower_insn lowers the ones of a block of no method and of a class block)
    if (in.op == mrb::OP_ALIAS) {
      const std::string name = sym_at(irep, in.args[0], in.pc);
      sh.aliases.emplace_back(name, sym_at(irep, in.args[1], in.pc));
      if (name != sym_at(irep, in.args[1], in.pc)) {
        sh.defined.insert(name);
        if (name == "freeze") sh.freeze_other = true;
        if (kind == Kind::Main) sh.top.insert(name);
        else sh.in_class.insert(name);
      }
    }
    // alias_method with two literal names is the same declaration as ALIAS with static names: later calls of the new
    // name dispatch to the source's bodies, while the runtime copies the definition visible when it executes
    // (in a method or a block too: alias_method acts on self's class there)
    if (in.op == mrb::OP_SSEND &&
        (in.args[2] & 0x0f) == 2 && ((in.args[2] >> 4) & 0x0f) == 0 && sym_at(irep, in.args[1], in.pc) == "alias_method") {
      std::string fresh, old;
      if (alias_method_names(irep, insns, i, fresh, old)) {
        sh.aliases.emplace_back(fresh, old);
        if (fresh != old) {  // (an alias of its own name: the name's def, if the program has one, declares it)
          sh.defined.insert(fresh);
          if (fresh == "freeze") sh.freeze_other = true;
          if (kind == Kind::Main) sh.top.insert(fresh);
          else sh.in_class.insert(fresh);
        }
      } else {
        sh.dyn_names = true;  // a name known only at run time: send looks a literal name up (lower_send_family)
      }
    }
    if (kind == Kind::Class && in.op == mrb::OP_SSEND && !attr_call_name(irep, insns, i).empty()) {
      const std::string call = attr_call_name(irep, insns, i);
      auto &site = sh.attr_sites[{&irep, in.pc}];
      for (const std::string &attr : attr_names(irep, insns, i)) {
        for (bool writer : {false, true}) {
          if (writer ? call == "attr_reader" : call == "attr_writer") continue;
          const std::string mname = writer ? attr + "=" : attr;
          const int id = next_method_id(sh);
          sh.methods.push_back(nullptr);
          sh.accessors[id] = {"@" + attr, writer};
          site.emplace_back(mname, id, writer);
          sh.defined.insert(mname);
          if (mname == "freeze") sh.freeze_other = true;
          sh.in_class.insert(mname);
          if (sh.sclass_bodies.count(&irep) == 0) {
            sh.class_defined[&irep].insert(mname);
            if (const auto it = sh.lexical.find(&irep); it != sh.lexical.end() && !it->second.empty())
              sh.acc_owners[id] = it->second;
          }
        }
      }
      if (site.empty()) sh.attr_sites.erase({&irep, in.pc});
    }
    // an attr_* whose names are known only at run time (dyn_attr_site): the run-time reader and writer bodies it needs
    if (dyn_attr_site(sh, irep, kind, insns, i)) {
      if (kind == Kind::Class) sh.dyn_attr_calls.emplace_back(&irep, i);
      sh.dyn_attr_ireps.insert(&irep);
      if (kind == Kind::Method) sh.dyn_any_scope = true;  // (self is any class or module)
      const auto scope = sh.lexical.find(&irep);
      if (scope != sh.lexical.end() && !scope->second.empty()) sh.dyn_scopes.insert(scope->second);
      const std::string call = sym_at(irep, in.args[1], in.pc);
      if (call != "attr_writer" && sh.dyn_reader < 0) {
        sh.dyn_reader = next_method_id(sh);
        sh.methods.push_back(nullptr);
      }
      if (call != "attr_reader" && call != "attr" && sh.dyn_writer < 0) {
        sh.dyn_writer = next_method_id(sh);
        sh.methods.push_back(nullptr);
      }
    }
    // an attr_reader, attr_writer or attr_accessor of an explicit receiver (a singleton class value's: mrbbc_mod_op): the run-time
    // reader and writer bodies it needs
    // (a literal send of one is that call: call_shape)
    if (in.op == mrb::OP_SEND && (in.args[2] >> 4) == 0 && (in.args[2] & 0x0f) >= 1 && (in.args[2] & 0x0f) != 15) {
      const CallShape acs = call_shape(irep, insns, i);
      const std::string &call = acs.name;
      if (acs.n >= 1 && (call == "attr_reader" || call == "attr_writer" || call == "attr_accessor")) {
        sh.dyn_any_scope = sh.dyn_other_scope = true;
        if (call != "attr_writer" && sh.dyn_reader < 0) {
          sh.dyn_reader = next_method_id(sh);
          sh.methods.push_back(nullptr);
        }
        if (call != "attr_reader" && sh.dyn_writer < 0) {
          sh.dyn_writer = next_method_id(sh);
          sh.methods.push_back(nullptr);
        }
      }
    }
    // a computed send in code that has a String of "attr_..." (`public_send("attr_#{type}", name)`: ActiveSupport's attr_internal)
    if (attr_send_site(irep, insns, i)) {
      sh.dyn_any_scope = sh.dyn_other_scope = sh.dyn_attr_send = true;
      for (int *id : {&sh.dyn_reader, &sh.dyn_writer}) {
        if (*id >= 0) continue;
        *id = next_method_id(sh);
        sh.methods.push_back(nullptr);
      }
    }
    // an alias_method of two names on a receiver that is not a pattern (mrbbc_mod_op: a singleton class value's): the new name is
    // known at run time, so a call of a name no def has is looked up at run time (as singleton_alias_dyn's are)
    // (two literal names on self are in sh.aliases, above; a literal send of alias_method is that call: call_shape)
    if (is_send(in.op)) {
      const CallShape cs = call_shape(irep, insns, i);
      const bool sent = cs.base != in.args[0];
      std::string fresh, old;
      if ((in.op == mrb::OP_SEND || in.op == mrb::OP_SSEND || sent) && cs.k == 0 && cs.n == 2 && cs.name == "alias_method" &&
          (sent || !alias_method_names(irep, insns, i, fresh, old)))
        sh.singleton_alias_dyn = sh.dyn_names = true;
    }
    // the ffi extension's Function#attach(mod, name), and FFI::Library's attach_function(name, ...) that calls it, define a native
    // method: calls of a literal name are looked up at run time also where the name is a builtin's (abs, close); with a computed
    // name, those of a name no def has are, as above
    if ((in.op == mrb::OP_SEND || in.op == mrb::OP_SSEND) && sh.native_names.count("attach") != 0) {
      const std::string &call = sym_at(irep, in.args[1], in.pc);
      const unsigned given = in.args[2] & 0x0f;
      if ((call == "attach" && given == 2) || (call == "attach_function" && given >= 3)) {
        std::string fresh;
        if (given != 15 && literal_name(irep, insns, i, in.args[0] + (call == "attach" ? 2 : 1), fresh)) sh.native_names.insert(fresh);
        else sh.dyn_names = true;
      }
    }
    // Struct.new of literal member names: each member is a reader and a writer, accessors of method numbers fixed here
    // (the call defines them, see lower_send)
    int scl = -1;
    if (const std::size_t j = singleton_alias_site(irep, insns, i, &scl)) {
      sh.singleton_class_sites.insert({&irep, in.pc});
      sh.singleton_pairs.push_back({&irep, in.pc, insns[j].pc, sym_at(irep, insns[j].args[1], insns[j].pc),
                                    scl == kSclEval ? &child_at(irep, insns[j - 1].args[1], insns[j - 1].pc) : nullptr});
      if (scl == kSclAlias) {
        sh.singleton_alias_sites.insert({&irep, insns[j].pc});
        sh.singleton_alias_dyn = sh.dyn_names = true;
      } else {
        sh.singleton_calls[{&irep, insns[j].pc}] = scl;
        if (scl == kSclEval)
          sh.instance_blocks[&child_at(irep, insns[j - 1].args[1], insns[j - 1].pc)] = sym_at(irep, insns[j].args[1], insns[j].pc);
      }
    }
    if ((in.op == mrb::OP_SENDB || in.op == mrb::OP_SSENDB) && i > 0 && insns[i - 1].op == mrb::OP_BLOCK) {
      const std::string &call = sym_at(irep, in.args[1], in.pc);
      if ((call == "instance_eval" || call == "instance_exec") && (in.args[2] >> 4) == 0 &&
          insns[i - 1].args[0] == block_reg(in.args[0], in.args[2] & 0x0f, 0))
        sh.instance_blocks[&child_at(irep, insns[i - 1].args[1], insns[i - 1].pc)] = call;
    }
    if (regexp_class_send(irep, insns, i)) sh.regexp_class_sites.insert({&irep, in.pc});
    if (const mrb::Irep *cb = class_exec_site(irep, insns, i)) {
      sh.class_exec_sites.insert({&irep, in.pc});
      sh.class_blocks.insert(cb);
    }
    // Data.define of literal members: each member is a reader (an accessor of its own number, which reads the member by
    // its plain name: a Data instance has no instance variables) and its literal block a class block
    std::vector<std::string> data_members;
    if (data_names(irep, insns, i, data_members)) {
      auto &site = sh.data_sites[{&irep, in.pc}];
      for (const std::string &m : data_members) {
        const int get = next_method_id(sh);
        sh.methods.push_back(nullptr);
        sh.accessors[get] = {m, false};
        site.emplace_back(m, get);
        sh.defined.insert(m);
        if (m == "freeze") sh.freeze_other = true;
        sh.in_class.insert(m);
      }
      if (in.op == mrb::OP_SENDB) sh.class_blocks.insert(&child_at(irep, insns[i - 1].args[1], insns[i - 1].pc));
    }
    // class_eval and the others with a literal block: kept (collect_define_methods) when the receiver is known
    {
      const mrb::Irep *eb = nullptr;
      std::string erecv;
      const int ek = eval_block_site(irep, insns, i, eb, erecv);
      const bool class_body = kind == Kind::Class && sh.sclass_bodies.count(&irep) == 0;
      // a receiver of any other value too ("?": `m = Module.new; m.module_eval { def x; end }`): the block's self is the
      // receiver at run time, which mrbbc_eval_blk checks is a class or a module
      // (not `x.singleton_class.class_eval`, whose defs are x's singleton methods: singleton_alias_site's kSclEval)
      bool scl_eval = false;
      for (std::size_t k = 0; k < i && erecv == "?" && !scl_eval; ++k) {
        int sk = 0;
        scl_eval = singleton_alias_site(irep, insns, k, &sk) == i && sk == kSclEval;
      }
      if (ek >= 0 && !scl_eval && (erecv.empty() ? class_body || kind == Kind::Block : true)) {
        sh.eval_candidates.push_back({&irep, in.pc, eb, ek, erecv, sym_at(irep, in.args[1], in.pc),
                                      erecv.empty() && !class_body});
      }
    }
    // the program's classes and modules: CLASS, MODULE, and a constant set to what a Class.new, Module.new, Struct.new or
    // Data.define site makes (the call right before the SETCONST)
    if (in.op == mrb::OP_CLASS || in.op == mrb::OP_MODULE) sh.type_names.insert(sym_at(irep, in.args[1], in.pc));
    if (in.op == mrb::OP_SETCONST && i > 0 && insns[i - 1].args.size() > 0 && insns[i - 1].args[0] == in.args[0] &&
        (sh.class_exec_sites.count({&irep, insns[i - 1].pc}) != 0 || sh.data_sites.count({&irep, insns[i - 1].pc}) != 0 ||
         sh.struct_sites.count({&irep, insns[i - 1].pc}) != 0 || sh.struct_dyn_sites.count({&irep, insns[i - 1].pc}) != 0 ||
         ((insns[i - 1].op == mrb::OP_SEND || insns[i - 1].op == mrb::OP_SEND0) &&
          sym_at(irep, insns[i - 1].args[1], insns[i - 1].pc) == "new" && i > 1 && insns[i - 2].op == mrb::OP_GETCONST &&
          (sym_at(irep, insns[i - 2].args[1], insns[i - 2].pc) == "Class" ||
           sym_at(irep, insns[i - 2].args[1], insns[i - 2].pc) == "Module"))))
      sh.type_names.insert(sym_at(irep, in.args[1], in.pc));
    if (in.op == mrb::OP_SEND || in.op == mrb::OP_SENDB) {
      int kwinit = 0;
      std::vector<std::string> members = struct_names(irep, insns, i, &kwinit);
      if (members.empty()) {
        // Struct.packed of literal members and types (packed_names): a Struct site, and its members' type codes
        std::vector<int> kinds;
        members = packed_names(irep, insns, i, &kinds);
        if (!members.empty()) sh.struct_packed[{&irep, in.pc}] = kinds;
      }
      // (member names known at run time: the run-time reader and writer are theirs)
      if (struct_dyn_site(irep, insns, i)) {
        sh.struct_dyn_sites.insert({&irep, in.pc});
        sh.dyn_any_scope = sh.dyn_other_scope = true;
        if (sh.dyn_reader < 0) {
          sh.dyn_reader = next_method_id(sh);
          sh.methods.push_back(nullptr);
        }
        if (sh.dyn_writer < 0) {
          sh.dyn_writer = next_method_id(sh);
          sh.methods.push_back(nullptr);
        }
      }
      if (!members.empty()) {
        if (kwinit != 0) sh.struct_kwinit[{&irep, in.pc}] = kwinit;
        auto &site = sh.struct_sites[{&irep, in.pc}];
        const auto pk = sh.struct_packed.find({&irep, in.pc});
        const std::size_t pk_site = pk == sh.struct_packed.end() ? 0 : sh.packed_index.emplace(pk->first, sh.packed_index.size()).first->second;
        long pk_end = 0, pk_align = 1;
        std::size_t pk_at = 0;
        for (const std::string &m : members) {
          const int get = next_method_id(sh);
          sh.methods.push_back(nullptr);
          sh.accessors[get] = {"@" + m, false};
          const int set = next_method_id(sh);
          sh.methods.push_back(nullptr);
          sh.accessors[set] = {"@" + m, true};
          site.emplace_back(m, get, set);
          sh.struct_acc.insert({get, set});
          if (pk != sh.struct_packed.end()) {  // (the offsets are mrbbc_struct_pack's)
            const int kind = pk->second.at(pk_at++);
            const long size = packed_bytes(kind), off = (pk_end + size - 1) / size * size;
            sh.packed_acc[get] = sh.packed_acc[set] = {pk_site, off, kind};
            pk_end = off + size;
            pk_align = std::max(pk_align, size);
            if (sh.packed_size.size() <= pk_site) sh.packed_size.resize(pk_site + 1);
            sh.packed_size[pk_site] = (pk_end + pk_align - 1) / pk_align * pk_align;
          }
          sh.defined.insert(m);
          if (m == "freeze") sh.freeze_other = true;
          sh.defined.insert(m + "=");
          sh.in_class.insert(m);
          sh.in_class.insert(m + "=");
        }
      }
    }
    // define_method and define_singleton_method (a self call, a receiver's, or a send of the family with the literal name):
    // the program has the define_method body (Shared::dm_id); a literal block (BLOCK just before the call, into its block
    // register) is a candidate method body, and a literal name a candidate name (lower_module keeps them when the program
    // defines no method of the call's name)
    if (in.op == mrb::OP_SSEND || in.op == mrb::OP_SSENDB || in.op == mrb::OP_SEND || in.op == mrb::OP_SENDB) {
      const unsigned dn = in.args[2] & 0x0f, dk = in.args[2] >> 4;
      std::string call = sym_at(irep, in.args[1], in.pc), lit;
      unsigned first = in.args[0] + 1, nargs = dn;
      if ((call == "send" || call == "__send__" || call == "public_send") && dn >= 1 && dn != 15 &&
          literal_name(irep, insns, i, first, lit)) {
        call = lit;
        ++first;
        --nargs;
      }
      if (call == "instance_method" || call == "public_instance_method") sh.um_source = true;
      if (in.op == mrb::OP_SENDB && call == "each" && dk == 0 && dn == 0) {
        const std::size_t p = before(insns, i);
        if (p < insns.size() && insns[p].op == mrb::OP_BLOCK && insns[p].args[0] == block_reg(in.args[0], dn, dk)) {
          std::vector<std::string> elems;
          if (literal_string_array(sh, irep, insns, i, in.args[0], elems)) {
            sh.block_each_names[&child_at(irep, insns[p].args[1], insns[p].pc)] = std::move(elems);
          }
        }
      }
      if (dk == 0 && dn != 15 && nargs >= 1 && call != "define_method" && call != "define_singleton_method") {
        for (unsigned argi = 0; argi < nargs; ++argi) {
          auto &cal = sh.call_arg_literals[{call, argi + 1}];
          if (cal.any_non_literal) continue;
          std::string lit_arg;
          if (literal_string_elem(irep, insns, i, first + argi, lit_arg)) {
            cal.literals.push_back(lit_arg);
          } else {
            cal.any_non_literal = true;
            cal.literals.clear();
          }
        }
      }
      if (call == "send" || call == "__send__" || call == "public_send") {
        // Dynamic send could call a helper method with a non-literal; if it has a literal target we already unwrapped it above.
        if (sym_at(irep, in.args[1], in.pc) == call && !(dn >= 1 && dn != 15 && literal_name(irep, insns, i, in.args[0] + 1, lit))) {
          for (auto &[key, cal] : sh.call_arg_literals) {
            cal.any_non_literal = true;
            cal.literals.clear();
          }
        }
      }
      std::string sname;
      const mrb::Irep *sbody = kind == Kind::Class && call == "define_method" ? static_dm_body(sh, irep, insns, i, sname) : nullptr;
      if (sbody != nullptr) {
        // a static define_method: the body is a method of the class body (as a def's), defined at the site (lower_define_method)
        const std::size_t bi = insns[before(insns, i)].args[1];
        child_kind[bi] = std::make_pair(Kind::Method, false);
        sh.method_ids[sbody] = next_method_id(sh);
        sh.methods.push_back(sbody);
        sh.method_names[sbody] = sname;
        sh.defined.insert(sname);
        sh.instance_defs.insert(sbody);
        sh.in_class.insert(sname);
        sh.static_dm[{&irep, in.pc}] = sbody;
        sh.static_dm_blocks.insert({&irep, insns[before(insns, i)].pc});
      } else if ((call == "define_method" || call == "define_singleton_method") && dk == 0 && dn != 15 && nargs >= 1) {
        if (sh.dm_id < 0) {
          sh.dm_id = next_method_id(sh);
          sh.methods.push_back(nullptr);
        }
        const mrb::Irep *body = nullptr;
        if ((in.op == mrb::OP_SSENDB || in.op == mrb::OP_SENDB) && nargs == 1) {
          const std::size_t p = before(insns, i);
          if (p < insns.size() && insns[p].op == mrb::OP_BLOCK && insns[p].args[0] == block_reg(in.args[0], dn, dk))
            body = &child_at(irep, insns[p].args[1], insns[p].pc);
        } else if ((in.op == mrb::OP_SSEND || in.op == mrb::OP_SEND) && nargs == 2 && sym_at(irep, in.args[1], in.pc) == call) {
          // define_method(:name, ->(x) { super(x) }): a literal lambda that nothing else holds is the method's body, as a block is
          const std::size_t p = before(insns, i);
          if (p < insns.size() && insns[p].op == mrb::OP_LAMBDA && insns[p].args[0] == static_cast<unsigned>(in.args[0]) + 2)
            body = &child_at(irep, insns[p].args[1], insns[p].pc);
        }
        // UM_PLAIN: a body that is a value (no literal lambda) may be an UnboundMethod
        if (call == "define_method" && nargs == 2 && body == nullptr) sh.dm_value_body = true;
        sh.dm_candidates.emplace_back(&irep, in.pc, body, call);
        std::string mname;
        if (literal_name(irep, insns, i, first, mname)) sh.dm_name_candidates.emplace_back(mname, call);
        else {
          sh.dm_dynamic = sh.dyn_names = true;
        }
        std::string pattern = "*";
        unsigned dm_param = 0;
        if (!name_pattern(irep, insns, i, first, pattern, &dm_param)) pattern = "*";
        const auto lx = sh.lexical.find(&irep);
        const std::string cref = lx == sh.lexical.end() ? std::string("?") : lx->second;
        if (dm_param > 0) {
          if (kind == Kind::Block && dm_param == 1 && sh.block_each_names.count(&irep) != 0) {
            for (const std::string &elem : sh.block_each_names.at(&irep)) {
              std::string expanded;
              const std::string esc = escape_pattern_stars(elem);
              for (char ch : pattern) {
                if (ch == '\x01') expanded += esc;
                else expanded += ch;
              }
              sh.dm_names.emplace_back(cref, std::move(expanded));
              // (a hint, as hint_const_attr_names': a call of the name looks a method up first, so the run-time name is no
              // name the lowering calls as a builtin; a name the loop never defines is dispatched as any program name)
              if (pattern == "\x01") sh.dm_name_candidates.emplace_back(elem, call);
            }
          } else if (kind == Kind::Method) {
            sh.dm_param_sites.push_back({&irep, dm_param, cref, pattern, call});
          } else {
            sh.dm_names.emplace_back(cref, "*");
          }
        } else {
          sh.dm_names.emplace_back(cref, pattern);
        }
      }
    }
    if (g_um_plain && sh.dm_value_body && sh.um_source && !sh.um_plain) sh.um_plain = sh.singleton_alias_dyn = sh.dyn_names = true;
    if (in.op == mrb::OP_TDEF) {
      add_def(in.args[2], in.args[1], in.pc, false);
    } else if (in.op == mrb::OP_SDEF) {
      add_def(in.args[2], in.args[1], in.pc, true);
    } else if (const mrb::Insn *def = wide_def(insns, i)) {
      add_def(in.args[1], def->args[1], in.pc, wide_sdef(insns, i));
    } else if (in.op == mrb::OP_BLOCK || in.op == mrb::OP_LAMBDA) {
      const mrb::Irep *body = &child_at(irep, in.args[1], in.pc);
      if (in.op == mrb::OP_LAMBDA) sh.lambda_bodies.insert(body);
      if (sh.block_ids.count(body) == 0) {
        sh.block_ids[body] = next_block_id(sh);
        sh.blocks.push_back(body);
      }
      if (child_home_main) sh.top_blocks.insert(body);
      if (child_home_prog) sh.main_blocks.insert(body);
      child_prog[in.args[1]] = child_home_prog;
      if (own != nullptr) sh.block_method[body] = own;
      if (kind == Kind::Method) sh.method_blocks.insert(body);
      // a block made by a block takes the frame of its creator's home (BLOCK passes %4 on), so its depth and that frame
      // are the creator's: the frame of the body the chain starts in
      sh.depth[body] = kind == Kind::Block ? sh.depth.at(&irep) + 1 : 1;
      sh.creator[body] = &irep;
      sh.frame_owner[body] = kind == Kind::Block ? sh.frame_owner.at(&irep) : &irep;
      child_kind[in.args[1]] = std::make_pair(Kind::Block, child_home_main);
    } else if (in.op == mrb::OP_EXEC) {
      const mrb::Irep *body = &child_at(irep, in.args[1], in.pc);
      if (pending_cls.count(in.args[0]) != 0) child_name[in.args[1]] = pending_cls[in.args[0]];
      if (pending_super.count(in.args[0]) != 0) sh.class_super[body] = pending_super[in.args[0]];
      if (pending_module.count(in.args[0]) != 0) sh.module_bodies.insert(body);
      if (pending_hash_sub.count(in.args[0]) != 0 && pending_hash_sub[in.args[0]])
        sh.hash_subclass_bodies.insert(&child_at(irep, in.args[1], in.pc));
      if (sh.class_ids.count(body) == 0) {
        sh.class_ids[body] = static_cast<int>(sh.classes.size());
        sh.classes.push_back(body);
      }
      child_kind[in.args[1]] = std::make_pair(Kind::Class, false);
      // `class << obj` is SCLASS R[a] then EXEC R[a] of the body (an EXT before it for child 256 or later): a body run this way
      // defines singleton methods
      const std::size_t open_at = before(insns, i);
      if (open_at < insns.size() && insns[open_at].op == mrb::OP_SCLASS && insns[open_at].args[0] == in.args[0]) {
        const mrb::Insn *obj = open_at > 0 ? &insns[open_at - 1] : nullptr;  // the instruction that made R[a]
        sh.sclass_bodies.insert(body);
        // `class << self` in a class body: LOADSELF R[a]; SCLASS R[a]; EXEC R[a] (sclass_self)
        // (or `class << Time` in `class Time`: GETCONST of the class's own name, the same class)
        const bool is_class_like =
            (kind == Kind::Class && sh.lexical.count(&irep) != 0 && !sh.lexical.at(&irep).empty() &&
             sh.sclass_bodies.count(&irep) == 0) ||
            (kind == Kind::Block && sh.class_blocks.count(&irep) != 0);
        if (is_class_like && obj != nullptr && !obj->args.empty() && obj->args[0] == in.args[0] &&
            (obj->op == mrb::OP_LOADSELF || (obj->op == mrb::OP_MOVE && obj->args.size() >= 2 && obj->args[1] == 0) ||
             (kind == Kind::Class && obj->op == mrb::OP_GETCONST &&
              sym_at(irep, obj->args[1], obj->pc) == cref_last(sh.lexical.at(&irep))))) {
          sh.sclass_self.insert(body);
          sclass_child.insert(in.args[1]);
        } else if (kind == Kind::Main && obj != nullptr && obj->op == mrb::OP_GETCONST && obj->args[0] == in.args[0] &&
                   (sh.lexical.count(&irep) == 0 || sh.lexical.at(&irep).empty())) {
          // `class << Time` at the top level (R[a] = the top-level constant; SCLASS R[a]; EXEC R[a]): self of the body is that
          // class, as in a `class << self` body of it (a constant of its singleton class), scoped as "Time::<<"
          sh.sclass_self.insert(body);
          sclass_child.insert(in.args[1]);
          sclass_const[in.args[1]] = sym_at(irep, obj->args[1], obj->pc);
        }
      }
    }
  }
  // the lexical scope of each child: a class body runs under its own name, and a method or block under its creator's scope
  const std::string own_scope = sh.lexical.count(&irep) != 0 ? sh.lexical.at(&irep) : std::string();
  for (std::size_t i = 0; i < irep.reps.size(); ++i) {
    std::string scope = own_scope;
    if (child_name.count(i) != 0) scope = own_scope.empty() ? child_name[i] : own_scope + "::" + child_name[i];
    if (sclass_child.count(static_cast<std::uint32_t>(i)) != 0)
      scope = sclass_const.count(static_cast<std::uint32_t>(i)) != 0 ? sclass_const[static_cast<std::uint32_t>(i)] + "::<<" : own_scope + "::<<";
    sh.lexical[&irep.reps[i]] = scope;
    if (sh.scope_bodies) {
      const std::string own_chain = sh.scope_chain[&irep];
      std::string chain = own_chain;
      if (!own_scope.empty() && own_chain.empty()) chain.clear();
      else if (sclass_child.count(static_cast<std::uint32_t>(i)) != 0)
        chain = own_chain.empty() || own_chain[0] == '^' ? "" : "^" + own_chain.substr(0, own_chain.find(',')) + "," + own_chain;
      else if (child_name.count(i) != 0)
        chain = num(static_cast<long long>(sh.scope_chain.size())) + (own_chain.empty() ? "" : "," + own_chain);
      sh.scope_chain[&irep.reps[i]] = chain;
    }
    const Kind ck = child_kind[i].first;
    const mrb::Irep *cm = ck == Kind::Method ? &irep.reps[i] : ck == Kind::Block ? own : nullptr;
    if (ck == Kind::Method && sh.pruned.count(&irep.reps[i]) != 0) continue;  // never runs: its blocks are not lowered
    collect(sh, irep.reps[i], ck, child_kind[i].second, child_prog[i], cm);
  }
}

// The body an upvar of `level` in the block `irep` reads: level 0 is the body that made the block (its creator), level 1 the
// creator's creator, and so on up to the method or the main program that starts the chain.
const mrb::Irep *upvar_body(const Shared &sh, const mrb::Irep &irep, unsigned level) {
  const mrb::Irep *b = &irep;
  for (unsigned i = 0; i <= level; ++i) {
    auto it = sh.creator.find(b);
    if (it == sh.creator.end()) throw std::runtime_error("malformed: an upvar level past the outermost body");
    b = it->second;
  }
  return b;
}

// The guard of a send of name on the receiver register recv when the program's build leaves out a gem that defines it
// (mrb_gems.hpp): NoMethodError for a receiver whose class finds the name only in removed gems and the program defines no
// method of the name for it (mrbbc_gem_guard). Nothing for a name no removed gem defines.
void emit_gem_guard(Ctx &c, const std::string &recv, const std::string &name) {
  if (!c.sh.gems) return;
  const std::string &tokens = c.sh.gems->tokens(name);
  if (tokens.empty()) return;
  const std::string toks = symbol_data(c.sh, " " + tokens + " "), sym = symbol_data(c.sh, name);  // (in this order: EVAL_ORDER)
  c.line("(eval (call void &\"mrbbc_gem_guard\" " + recv + " @\"" + sym + "\" @\"" + toks + "\"))");
}

// Jumps to the function's unwind exit when pending (a bool) holds; close_unwind_exit places the exit.
void emit_unwind_exit(Ctx &c, const std::string &pending) {
  c.unwind_exit = true;
  c.line("(if " + pending + " (then (goto " + (c.unwind_to.empty() ? "\"unwind_exit\"" : c.unwind_to) + ")))");
}

// The end of a body whose checks jump to the unwind exit: there a pending return whose home is this frame is taken into %0
// (what each check did in place before), and the function returns. The body itself returns before it.
// The function's exit takes it instead (mrbbc_gc_leave_take, root_frame) when leave_takes_unwind holds.
std::string spec_farg_leave(const Ctx &c);
bool leave_takes_unwind(const Ctx &c) {
  return c.unwind_exit && !g_rt_direct && !g_rc_counts && !c.open_frame && c.kind != Kind::Main && spec_farg_leave(c).empty();
}
void close_unwind_exit(Ctx &c, bool region = false) {
  if (!c.unwind_exit) return;
  if (!region && leave_takes_unwind(c)) {
    c.line("(return)");
    c.line("(label \"unwind_exit\")");
    c.line("(return)");
    return;
  }
  const char *fn = c.kind == Kind::Main ? "mrbbc_unwind_top_check" : "mrbbc_unwind_check";
  c.line("(return)");
  c.line("(label \"unwind_exit\")");
  c.line("(let " + c.fresh() + " bool (call bool &\"" + std::string(fn) + "\" %0 $\"frame\"))");
  c.line("(return)");
}

// Whether the value of a call's result must be checked for a `return` leaving a block: the calls of a method or a block
// may run a block that returns out of the method, and the check (mrbbc_unwinding) passes the pending return on.
// Every check of a function jumps to one exit that takes the pending exit (root_frame), so a check site passes no arguments.
void emit_unwind_check(Ctx &c) {
  if (c.kind == Kind::Main && !c.sh.top_return) return;
  std::string p = c.fresh();
  if (g_rt_direct) {
    // (mrbbc_unwinding's flag, read in place)
    const std::string u = c.fresh();
    c.line("(let " + u + " int (load int @\"mrbbc_rt_unwind_pending\"))");
    c.line("(let " + p + " bool (ne int " + u + " (const int 0)))");
  } else {
    c.line("(let " + p + " bool (call bool &\"mrbbc_unwinding\"))");
  }
  emit_unwind_exit(c, p);
}

// The class whose variables @@x names in a body: a class body's self, else the class or module the method or block is written
// in (mrbbc_cvar_scope), whatever self is. At the top level it is self.
std::string emit_cvar_scope(Ctx &c, Shared &sh, const mrb::Irep &irep) {
  const auto scope = sh.lexical.find(&irep);
  if (g_module_mode || c.kind == Kind::Class || scope == sh.lexical.end() || scope->second.empty()) return c.reg(0);
  c.add_slot("cvscope", kV());
  c.line("(eval (call void &\"" + sym_str_fn("mrbbc_cvar_scope") + "\" $\"cvscope\" " + c.reg(0) + " " + sym_str_arg(sh, scope->second) + "))");
  return "$\"cvscope\"";
}

// The block of a call given as &x, x neither a literal block or Symbol nor the block parameter: mrbbc_to_block makes a
// Hash's Proc, or calls the object's to_proc, as the call takes a Proc, a Symbol or nil.
template <class Regs>
void emit_to_block(Ctx &c, const std::vector<mrb::Insn> &insns, std::size_t idx, unsigned breg, const Regs &blk_holds) {
  const std::size_t prev = before(insns, idx);
  if (blk_holds.count(breg) != 0) return;
  if (prev < insns.size() && !insns[prev].args.empty() && insns[prev].args[0] == breg) {
    const int op = insns[prev].op;
    if (op == mrb::OP_BLOCK || op == mrb::OP_LAMBDA || op == mrb::OP_LOADSYM || op == mrb::OP_SYMBOL || op == mrb::OP_LOADNIL ||
        op == mrb::OP_BLKPUSH)
      return;
  }
  c.line("(eval (call void &\"mrbbc_to_block\" " + c.reg(breg) + "))");
  emit_unwind_check(c);
}

// A runtime call that an unwind check follows: F_u (mrbrt.h) instead of F, whose result is the unwind flag, tested in place
// of a call of mrbbc_unwinding. args are the call's operands.
void emit_call_checked(Ctx &c, const std::string &fn, const std::string &args) {
  if (c.kind == Kind::Main && !c.sh.top_return) {
    c.line("(eval (call void &\"" + fn + "\" " + args + "))");
    return;
  }
  const std::string r = c.fresh(), p = c.fresh();
  c.line("(let " + r + " int (call int &\"" + fn + "_u\" " + args + "))");
  c.line("(let " + p + " bool (ne int " + r + " (const int 0)))");
  emit_unwind_exit(c, p);
}

// argv[i] = R[a+i] for i in 1..n (argv[0] is the caller's).
void emit_args(Ctx &c, const std::string &argv, unsigned a, unsigned n) {
  for (unsigned i = 1; i <= n; ++i) {
    std::string p = c.fresh();
    c.line("(let " + p + " (ptr unsigned_char) (offset $\"" + argv + "\" " + num(kV() * i) + "))");
    c.line("(copy " + vsize() + " " + p + " " + c.reg(a + i) + ")");
  }
}

// The argument vector of a call with a receiver: argv[0] is the receiver (self of the method), then the arguments.
void emit_arg_vector(Ctx &c, const std::string &argv, const std::string &self, unsigned a, unsigned n) {
  c.line("(copy " + vsize() + " $\"" + argv + "\" " + self + ")");
  emit_args(c, argv, a, n);
}

// The block of a call that has none (or another nil operand): one slot of the frame that nothing writes. Every entry sets
// the frame's slots to nil (mrbbc_gc_enter, mrbbc_method_enter_bind, ENTER_INLINE's stores), so it holds nil without a
// store, and the calls only read it.
std::string nil_block(Ctx &c, const std::string &) {
  // (looked up, not remembered: a lowering that is redone drops the slots it added, vrest_step)
  if (std::none_of(c.slots.begin(), c.slots.end(), [](const auto &s) { return s.first == "nilblk"; })) c.add_slot("nilblk", kV());
  return "$\"nilblk\"";
}

// The keyword flag of a call: 1 when it has keyword arguments (its hash is argv[n+1], see emit_kwargs), else 0. k = 15 is a
// `**h` splat, whose hash is R[kidx]: vm.c passes it as keywords only when it has a key (an empty one is no argument), so the
// flag is computed by the runtime. Call after emit_kwargs.
std::string kw_flag(Ctx &c, unsigned k, unsigned kidx) {
  if (k == 0) return "(const long 0)";
  if (k != 15) return "(const long 1)";
  const std::string f = c.fresh();
  c.line("(let " + f + " long (call long &\"mrbbc_kw_flag\" " + c.reg(kidx) + "))");
  return f;
}

// The size of a call's argument vector: self and the n arguments, and the keyword hash after them when the call has keyword
// arguments (k pairs, at R[a+n+1]).
std::size_t argv_slots(unsigned n, unsigned k) { return static_cast<std::size_t>(n) + 1 + (k != 0 ? 1 : 0); }

// The keyword arguments of a call with k pairs at R[kidx] (kidx = a+n+1): a hash of the pairs (in order, as mruby's HASH
// makes it), built in a slot of its own and copied to argv[n+1], where the callee finds it. The registers are the call's,
// and they are left as they are. k = 15: R[kidx] is already the hash (a `**h` splat, built by HASH and HASHCAT as vm.c's
// codegen does, so the callee may take its keys out of it), and it is copied as it is.
void emit_kwargs(Ctx &c, const std::string &argv, unsigned n, unsigned kidx, unsigned k) {
  if (k == 15) {
    std::string p = c.fresh();
    c.line("(let " + p + " (ptr unsigned_char) (offset $\"" + argv + "\" " + num(kV() * (static_cast<long long>(n) + 1)) + "))");
    c.line("(copy " + vsize() + " " + p + " " + c.reg(kidx) + ")");
    return;
  }
  const std::string h = "kwhash" + std::to_string(c.pc);
  const std::size_t kw_at = static_cast<std::size_t>(c.body.tellp());
  c.add_slot(h, kV());
  c.line("(eval (call void &\"mrbbc_hash_lit\" $\"" + h + "\" $\"" + h + "\" " + c.reg(kidx) + " (const long " + num(k) + ")))");
  std::string p = c.fresh();
  c.line("(let " + p + " (ptr unsigned_char) (offset $\"" + argv + "\" " + num(kV() * (static_cast<long long>(n) + 1)) + "))");
  c.line("(copy " + vsize() + " " + p + " $\"" + h + "\")");
  // KW_REC: where this code is, for a compact send that takes the pairs themselves (kw_rec_send)
  c.kw_pc = SIZE_MAX;
  if (g_report == nullptr && kw_at <= c.body.size() && static_cast<std::size_t>(c.body.tellp()) == c.body.size()) {
    c.kw_pc = c.pc;
    c.kw_at = kw_at;
    c.kw_code = c.body.text().substr(kw_at);
    c.kw_argv = argv;
    c.kw_idx = kidx;
    c.kw_k = k;
  }
}

// IVAR_MODULE (module_slot_hint, defined with the layouts): the slot a module's instance method or accessor reads its
// instance variable at, in the layouts of every class that can receive it, or -1 (see there). module_of_body and
// module_of_accessor give the program module a method body or an accessor is defined in, or "".
long module_slot_hint(const Shared &sh, const std::string &mod, const std::string &raw);
std::string module_of_body(const mrb::Irep *body);
std::string module_of_accessor(const Shared &sh, int m);

// One branch per method of the module named `name`: when id is N, the function of method N runs with (ret, argv, blk, argc,
// kw). The runtime's lookups of a name (mrbbc_find and the others) give only numbers that a def of that name registered
// (mrbbc_def, mrbbc_def_in), so the other methods need no branch; a call site costs the defs of its name, not every method.
// The operands are IR operands: argv is the argument vector (a slot, or a pointer the runtime made for a splat), argc the
// count of positional arguments (the callee's optional parameters depend on it), and kw is 1 when the call gave keyword
// arguments (its hash is argv[argc+1]).
long accessor_slot(const Shared &sh, int m);  // (defined with the layouts, IVAR_LAYOUT)
long ivar_flat_slot_accessor(const Shared &sh, int m);
long ivar_flat_slot_classes(const Shared &sh, const std::vector<std::string> &classes, const std::string &raw);

// The runtime function that is a whole accessor (mrbbc_attr_get_i, mrbbc_attr_set_i): under --no-ic, for an instance variable
// passed by its index and with no slot hint; empty otherwise.
std::string attr_fn(const Shared &sh, int m) {
  const auto &acc = sh.accessors.at(m);
  if (!g_no_ic || g_rc_counts || accessor_slot(sh, m) >= 0) return "";
  if (g_accessor_slot_hints && module_slot_hint(sh, module_of_accessor(sh, m), acc.first) >= 0) return "";
  const std::string fn = sym_iv_fn(sh, acc.first, acc.second ? "mrbbc_attr_set" : "mrbbc_attr_get");
  return fn.size() > 2 && fn.compare(fn.size() - 2, 2, "_i") == 0 ? fn : std::string();
}

// The body of an accessor's branch (Shared::accessors), inlined at the call site, as miura1729/mruby's JIT inlines a method
// of three instructions whose second is GETIV or SETIV ("アクセサのインライン化"): the instance variable of the receiver
// (argv[0]) through an inline-cache cell of this site (emit_getiv, mrbbc_setiv_ic) instead of a call of the accessor's
// function, whose shared mrbbc_getiv has no cell. The lookup chose the accessor and checked the count, as before; the
// accessor's mrbbc_method_frame (an alias's owner taken) still runs.
// PACKED_DIRECT: the packed member's accessor m on the object whose address is at argv, an instance of its class or of a
// subclass: the bytes read or written in place, after the object's header or where a view's pointer says (nslot is not 0; the
// runtime's PkRef), then a jump to done. What it leaves to the code after it, with nothing
// changed: an f32, an Integer outside the small
// range, a write to a frozen object, and a value the member does not take as it is.
constexpr int kPkF32 = 8, kPkF64 = 9, kPkRefPtr = 40;
constexpr int kGcObj = 5, kObjIv = 8, kObjSlots = 24, kObjSlotBytes = 16, kObjNslot = 16, kObjHi = 17, kObjOrdered = 18,
              kClsFam = 68;
constexpr long kIvPoisonSlots = 255;  // the slots of mrbbc_rt_iv_poison (mrbrt.c)
bool ivar_direct_on();
bool packed_direct(const Shared &sh, int m) {
  const auto it = sh.packed_acc.find(m);
  return it != sh.packed_acc.end() && it->second.kind != kPkF32 && ivar_direct_on() && !g_shared_dispatch;
}
void emit_packed_direct(Ctx &c, const Shared &sh, int m, const std::string &ret, const std::string &argv, const std::string &val,
                        bool give, const std::string &done, const std::string &rec = "") {
  const auto &pk = sh.packed_acc.at(m);
  const bool uns = pk.kind % 2 == 0;
  const long bytes = packed_bytes(pk.kind);
  const std::string pp = c.fresh(), o = c.fresh(), np = c.fresh(), ns = c.fresh(), own = c.fresh(), mp = c.fresh();
  std::string at = rec;  // (a reader's record, of no object: PACKED_ELEM)
  const auto let = [&](const std::string &r, const std::string &ty, const std::string &e) { c.line("(let " + r + " " + ty + " " + e + ")"); };
  const auto shift = [](int n) { return " (const int " + std::to_string(n) + ")"; };
  if (rec.empty()) {
  let(pp, "(ptr (ptr unsigned_char))", "(offset " + argv + " 0)");
  let(o, "(ptr unsigned_char)", "(load (ptr unsigned_char) " + pp + ")");
  let(np, "(ptr unsigned_char)", "(offset " + o + " " + num(kObjNslot) + ")");
  let(ns, "unsigned_char", "(load unsigned_char " + np + ")");
  let(own, "bool", "(eq unsigned_char " + ns + " (const unsigned_char 0))");
  const std::string rp = c.fresh(), r = c.fresh();
  at = c.fresh();
  let(at, "(ptr unsigned_char)", "(offset " + o + " " + num(kObjSlots) + ")");
  c.line("(if " + own + " (then) (else");
  let(rp, "(ptr (ptr unsigned_char))", "(offset " + o + " " + num(kPkRefPtr) + ")");
  let(r, "(ptr unsigned_char)", "(load (ptr unsigned_char) " + rp + ")");
  c.line("(set " + at + " " + r + ")))");
  }
  const std::string ty = pk.kind == kPkF64 ? "double" : bytes == 1 ? "unsigned_char" : bytes == 2 ? "short" : bytes == 4 ? "int" : "long";
  let(mp, "(ptr " + ty + ")", "(offset " + at + " " + num(pk.off) + ")");
  if (!sh.accessors.at(m).second) {
    const std::string raw = c.fresh();
    let(raw, ty, "(load " + ty + " " + mp + ")");
    if (pk.kind == kPkF64) {
      if (give) c.line(fret_give_ir(raw));
      else c.line("(eval (call void &\"mrbbc_flt_box\" " + ret + " " + raw + "))");
      c.line("(goto " + done + ")");
      return;
    }
    std::string v = raw;
    if (bytes < 8) {
      v = c.fresh();
      let(v, "long", "(iconv long " + raw + ")");
      if (bytes == 1 && !uns) {  // (a byte loads unsigned)
        const std::string up = c.fresh(), down = c.fresh();
        let(up, "long", "(wshl long " + v + shift(56) + ")");
        let(down, "long", "(cshr long " + up + shift(56) + ")");
        v = down;
      } else if (bytes > 1 && uns) {
        const std::string low = c.fresh();
        let(low, "long", "(and long " + v + " (const long " + (bytes == 2 ? "65535" : "4294967295") + "))");
        v = low;
      }
    } else {
      // (the word's range: an Integer outside it is a Bignum. A u64 with its top bit set is negative here)
      const std::string t = c.fresh(), in = c.fresh();
      if (uns) let(t, "long", "(wadd long " + v + " (const long 0))");
      else let(t, "long", "(wadd long " + v + " (const long 4611686018427387904))");
      if (uns) let(in, "bool", "(lt.u long " + t + " (const long 4611686018427387904))");
      else let(in, "bool", "(le.s long (const long 0) " + t + ")");
      c.line("(if " + in + " (then");
    }
    const std::string two = c.fresh(), w = c.fresh(), dp = c.fresh();
    let(two, "long", "(wshl long " + v + shift(1) + ")");
    let(w, "long", "(or long " + two + " (const long 1))");
    let(dp, "(ptr long)", "(offset " + ret + " 0)");
    c.line("(store long " + dp + " " + w + ") (goto " + done + ")");
    if (bytes == 8) c.line("))");
    return;
  }
  const std::string fp = c.fresh(), f = c.fresh(), fm = c.fresh(), thawed = c.fresh();
  let(fp, "(ptr unsigned_char)", "(offset " + o + " -" + std::to_string(kFlagsBeforeObject) + ")");
  let(f, "unsigned_char", "(load unsigned_char " + fp + ")");
  let(fm, "unsigned_char", "(and unsigned_char " + f + " (const unsigned_char 2))");
  let(thawed, "bool", "(eq unsigned_char " + fm + " (const unsigned_char 0))");
  c.line("(if " + thawed + " (then");
  const std::string w = load_word(c, val);
  if (pk.kind == kPkF64) {
    const std::string d = c.fresh();
    let(d, "double", "(i2f double (const long 0))");
    const std::string is = word_flt(c, val, w, d);
    c.line("(if " + is + " (then (store double " + mp + " " + d + ")");
  } else {
    const std::string is = word_is_int(c, w), i = c.fresh();
    c.line("(if " + is + " (then");
    let(i, "long", "(cshr long " + w + shift(1) + ")");
    std::string in;
    if (pk.kind != 7) {
      in = c.fresh();
      if (bytes == 8) {
        let(in, "bool", "(le.s long (const long 0) " + i + ")");
      } else {
        std::string at = i;
        const long long span = 1LL << (8 * bytes);
        if (!uns) {
          at = c.fresh();
          let(at, "long", "(wadd long " + i + " (const long " + std::to_string(span / 2) + "))");
        }
        let(in, "bool", "(lt.u long " + at + " (const long " + std::to_string(span) + "))");
      }
      c.line("(if " + in + " (then");
    }
    std::string raw = i;
    if (bytes < 8) {
      raw = c.fresh();
      let(raw, ty, "(iconv " + ty + " " + i + ")");
    }
    c.line("(store " + ty + " " + mp + " " + raw + ")");
  }
  const std::string dp = c.fresh();
  let(dp, "(ptr long)", "(offset " + ret + " 0)");
  c.line("(store long " + dp + " " + w + ") (goto " + done + ")");
  c.line(pk.kind == kPkF64 || pk.kind == 7 ? "))))" : "))))))");
}

void emit_accessor_inline(Ctx &c, Shared &sh, int m, const std::string &ret, const std::string &argv, bool give = false) {
  // (after a class test that failed the lookup found it on a subclass: rare, so the runtime's call alone)
  if (packed_direct(sh, m) && !c.packed_tested) {
    const std::string done = done_label(c), v = c.fresh();
    c.line("(eval (call void &\"mrbbc_method_frame\" (const long 0)))");
    if (sh.accessors.at(m).second) c.line("(let " + v + " (ptr unsigned_char) (offset " + argv + " " + std::to_string(kV()) + "))");
    emit_packed_direct(c, sh, m, ret, argv, v, give && flt_inline(), done);
    c.packed_tested = true;
    emit_accessor_inline(c, sh, m, ret, argv, give);
    c.packed_tested = false;
    c.line("(label " + done + ")");
    return;
  }
  const auto &acc = sh.accessors.at(m);
  const std::string sym = sym_ns_arg(sh, acc.first);
  const std::string whole = attr_fn(sh, m);
  if (!whole.empty()) {
    c.line("(eval (call int &\"" + whole + "\" " + ret + " " + argv + " " + sym_iv_arg(sh, acc.first) + "))");
    return;
  }
  if (g_no_ic) {
    const long fslot = ivar_flat_slot_accessor(sh, m);
    if (fslot >= 0) {
      const std::string j = "(const int " + std::to_string(fslot) + ")";
      if (acc.second) {
        c.line("(eval (call void &\"mrbbc_method_frame\" (const long 0)))");
        const std::string v = c.fresh();
        c.line("(let " + v + " (ptr unsigned_char) (offset " + argv + " " + std::to_string(kV()) + "))");
        c.line("(eval (call void &\"mrbbc_setiv_f\" " + argv + " " + v + " " + j + "))");
        c.line("(copy " + vsize() + " " + ret + " " + v + ")");
        return;
      }
      c.line("(eval (call void &\"mrbbc_getiv_f\" " + ret + " " + argv + " " + j + "))");
      return;
    }
  }
  c.line("(eval (call void &\"mrbbc_method_frame\" (const long 0)))");
  if (g_no_ic) {
    const std::string name = sym_iv_arg(sh, acc.first);
    // (--ivar-slot-hints: mrbbc_getiv_s checks the receiver's layout; a module's accessor has no layout of its own, IVAR_MODULE)
    long slot = accessor_slot(sh, m);
    if (slot < 0 && g_accessor_slot_hints) slot = module_slot_hint(sh, module_of_accessor(sh, m), acc.first);
    const std::string hint = slot >= 0 ? " (const int " + std::to_string(slot) + ")" : std::string();
    if (acc.second) {
      const std::string v = c.fresh();
      c.line("(let " + v + " (ptr unsigned_char) (offset " + argv + " " + std::to_string(kV()) + "))");
      const std::string fn = slot >= 0 ? std::string("mrbbc_setiv_s") : sym_iv_fn(sh, acc.first, "mrbbc_setiv");
      c.line("(eval (call void &\"" + fn + "\" " + argv + " " + name + " " + v + hint + "))");
      c.line("(copy " + vsize() + " " + ret + " " + v + ")");
      return;
    }
    const std::string fn = slot >= 0 ? std::string("mrbbc_getiv_s") : sym_iv_fn(sh, acc.first, "mrbbc_getiv");
    c.line("(eval (call void &\"" + fn + "\" " + ret + " " + argv + " " + name + hint + "))");
    return;
  }
  if (acc.second) {
    const std::string v = c.fresh();
    c.line("(let " + v + " (ptr unsigned_char) (offset " + argv + " " + std::to_string(kV()) + "))");
    c.line("(eval (call void &\"" + sym_ns_fn("mrbbc_setiv_ic") + "\" " + argv + " " + sym + " " + v + " " + accessor_ic(sh, m) + "))");
    c.line("(copy " + vsize() + " " + ret + " " + v + ")");
    return;
  }
  emit_getiv(c, accessor_ic(sh, m), ret, argv, sym, give);
}

// Returns whether the shared dispatcher ran the id (mrbbc_user_call_kw), which runs a native method's id too: the caller
// must not call the native hook again then, or a native method runs twice.
// The call of method number m with the IR arguments args (ret argv blk argc kw): its function, or for a body --prune-uncalled
// left out, NoMethodError on the receiver argv[0] (PRUNE_UNCALLED: only a send of a computed name gets there).
std::string method_call(Shared &sh, int m, const std::string &argv, const std::string &args) {
  if (m >= g_method_base && m < method_end(sh) && method_body(sh, m) != nullptr && sh.pruned.count(method_body(sh, m)) != 0) {
    if (g_no_sym_names) return "(eval (call void &\"mrbbc_no_method_i\" " + argv + " (const int -1)))";
    return "(eval (call void &\"mrbbc_no_method\" " + argv + " @\"" + symbol_data(sh, sh.method_names.at(method_body(sh, m))) + "\"))";
  }
  return "(eval (call void &\"mrb_m" + std::to_string(m) + "\" " + args + "))";
}

// The array of a fused argument (vargs_sites) made in dst: a literal's from its items' slot, and a parameter passed on
// (vargs_pass) from its slot when its caller fused it (mrbbc_vargs_make; else dst holds the array already).
// A rest parameter that is not made, passed on whole (vrest_pass_sites): the ask of an asked branch (mrbbc_vrest_ask, with
// the argument's register, a copy of R(rest), and the frame's extra registers), and the Array made in dst for any other
// path (mrbbc_vrest_make, which R(rest) keeps from then on). The names are the registers' (Ctx::reg's).
std::string vrest_pass_ask(const VargsArg &a) {
  auto r = [](unsigned i) { return "%" + std::to_string(kFirstReg + static_cast<int>(i)); };
  return "(eval (call void &\"mrbbc_vrest_ask\" (const long " + num(a.pos) + ") " + r(a.reg) + " " + r(a.vext) + "))";
}
std::string vrest_pass_make(const VargsArg &a, const std::string &dst) {
  auto r = [](unsigned i) { return "%" + std::to_string(kFirstReg + static_cast<int>(i)); };
  return "(eval (call void &\"mrbbc_vrest_make\" " + dst + " " + r(static_cast<unsigned>(a.vrest)) + " " + r(a.vext) + "))";
}

void emit_vargs_make(Ctx &c, const VargsArg &a, const std::string &dst) {
  if (a.vrest >= 0) {
    c.line(vrest_pass_make(a, dst));
  } else if (a.param < 0) {
    c.line("(eval (call void &\"mrbbc_ary_lit\" " + dst + " $\"" + a.slot + "\" (const long " + num(a.n) + ")))");
  } else if (!c.vmask.empty()) {  // (no mask: this body takes no request, dst holds the array)
    c.line("(eval (call void &\"mrbbc_vargs_make\" " + dst + " $\"" + a.slot + "\" " + c.vmask + " (const long " +
           num(1LL << a.param) + ")))");
  }
}

// Array arguments that do not escape (vargs_sites): before the branches of a call whose literal arrays were not made, the
// arrays are made in the argument vector (mrbbc_ary_lit of the items' slot) unless the id is one of the methods that take
// them as values (asked: the ids the branches ask; none when the shared dispatcher runs the call).
void emit_vargs_prelude(Ctx &c, const VargsCall &va, const std::string &id, const std::string &argv, const std::vector<int> &ids,
                        bool asked) {
  const std::string skip = "\"vs" + c.fresh().substr(1) + "\"";
  if (asked) {
    std::vector<int> kept;
    for (int m : ids)
      if (va.ids.count(m) != 0) kept.push_back(m);
    emit_id_in(c, id, kept, "(goto " + skip + ")");
  }
  for (const VargsArg &a : va.args) {
    const std::string p = c.fresh();
    c.line("(let " + p + " (ptr unsigned_char) (offset " + argv + " " + num(static_cast<long long>(kV() * a.pos)) + "))");
    emit_vargs_make(c, a, va.recv ? c.reg(a.reg) : p);
    if (va.recv) c.line("(copy " + vsize() + " " + p + " " + c.reg(a.reg) + ")");
  }
  c.line("(label " + skip + ")");
}

// The requests of a branch that asks method m for its array arguments as values (mrbbc_vargs_ask: a position, the items).
// A parameter passed on (vargs_pass) asks only when its caller fused it (mrbbc_vargs_pass: the length and items of its slot).
std::string vargs_asks(const VargsCall &va, const std::string &vmask) {
  std::string out;
  for (const VargsArg &a : va.args) {
    if (a.vrest >= 0) {
      out += vrest_pass_ask(a) + " ";
      continue;
    }
    if (a.param >= 0) {
      out += "(eval (call void &\"mrbbc_vargs_pass\" (const long " + num(a.pos) + ") $\"" + a.slot + "\" " + vmask +
             " (const long " + num(1LL << a.param) + "))) ";
      continue;
    }
    out += "(eval (call void &\"mrbbc_vargs_ask\" (const long " + num(a.pos) + ") $\"" + a.slot + "\" (const long " +
           num(a.n) + "))) ";
  }
  return out;
}

// mret: the methods asked for their values (multi_ret), whose branch sets the cell first and the bool spread after.
// va: a call whose literal array arguments were not made (vargs_sites); the branches of va's ids ask for them as values.
bool flt_ret(Shared &sh, const mrb::Irep &body);
// whether the method numbered m is a program body that may return a Float unboxed (flt_ret)
// Float readers (docs/notes/mrbbc-pathb.md, "Float block results and Float readers"): a method of no parameters whose body
// only returns an instance variable (`def x = @x`, ENTER, GETIV, RETURN), as an attr_reader does. Such a body takes the
// caller's request (root_frame) and, asked, gives the double of a variable that holds its Float unboxed (emit_getiv's give,
// emit_reader_getiv) and leaves its return value alone. Its callers ask only when the call's value is read by a Float
// operator (fret_site's kFretAcc), the attr_reader's rule, so the variable's own box, made when a read needs a value, stays
// the only box of that Float.
bool fret_reader_body(const mrb::Irep &body) {
  if (!body.catches.empty() || !flt_inline() || g_no_ic) return false;
  const std::vector<mrb::Insn> &insns = decode_lowered(body);
  std::size_t i = 0;
  if (i < insns.size() && insns[i].op == mrb::OP_ENTER) {
    if (insns[i].args.at(0) != 0) return false;
    ++i;
  }
  return insns.size() == i + 2 && insns[i].op == mrb::OP_GETIV && insns[i + 1].op == mrb::OP_RETURN && insns[i].ext == 0 &&
         insns[i + 1].args.at(0) == insns[i].args.at(0);
}
bool fret_reader(Shared &sh, int m) {
  return m >= 0 && static_cast<std::size_t>(m) < sh.methods.size() && sh.methods[m] != nullptr && sh.accessors.count(m) == 0 &&
         sh.pruned.count(sh.methods[m]) == 0 && fret_reader_body(*sh.methods[m]);
}
// The GETIV of such a body when its function took a request (c.fret): asked, the double of an unboxed variable is given
// IVAR_DIRECT: the guard of a body, a new bool that holds when self is an object (GC_OBJ) whose class has a family number
// in f's and that has `need` slots or more: slot j of self is then the variable the family's layouts name there, set or
// not (a class's layout only grows, and a variable with a slot is never on the object's list). The offsets are those
// mrbrt.c's IVL_DIRECT_OK checks before it gives any class a number. self does not change while the body runs.
// obj (RT_DIRECT): the object where the guard holds, else the runtime's mrbbc_rt_iv_poison, an object that is frozen and
// whose slots all read 12, so a site that reads or writes a slot of obj needs no test of the guard: its own tests of the
// slot's word and of the frozen flag send it to the runtime's call, which takes self.
std::string ivar_direct_guard(Ctx &c, const IvarFam &f, long need, std::string *obj = nullptr) {
  const std::string ok = c.fresh(), sw = load_word(c, c.reg(0)), w = wty();
  if (obj != nullptr) {
    *obj = c.fresh();
    const std::string none = c.fresh();
    c.line("(let " + none + " long (const long 0))");
    c.line("(let " + *obj + " (ptr unsigned_char) (i2p (ptr unsigned_char) " + none + "))");
  }
  const std::string m = c.fresh(), al = c.fresh(), nz = c.fresh(), pp = c.fresh(), o = c.fresh(), kp = c.fresh(), k = c.fresh(),
                    isobj = c.fresh(), cp = c.fresh(), cl = c.fresh(), fp = c.fresh(), fam = c.fresh(), lo = c.fresh(),
                    hi = c.fresh(), np = c.fresh(), ns = c.fresh(), few = c.fresh();
  c.line("(let " + ok + " bool (const bool 0))");
  c.line("(let " + m + " " + w + " (and " + w + " " + sw + " " + wconst(7) + "))");
  c.line("(let " + al + " bool (eq " + w + " " + m + " " + wconst(0) + "))");
  c.line("(let " + nz + " bool (ne " + w + " " + sw + " " + wconst(0) + "))");
  c.line("(if " + al + " (then (if " + nz + " (then");
  c.line("(let " + pp + " (ptr (ptr unsigned_char)) (offset " + c.reg(0) + " 0))");
  c.line("(let " + o + " (ptr unsigned_char) (load (ptr unsigned_char) " + pp + "))");
  c.line("(let " + kp + " (ptr unsigned_char) (offset " + o + " -" + std::to_string(kKindBeforeObject) + "))");
  c.line("(let " + k + " unsigned_char (load unsigned_char " + kp + "))");
  c.line("(let " + isobj + " bool (eq unsigned_char " + k + " (const unsigned_char " + num(kGcObj) + ")))");
  c.line("(if " + isobj + " (then");
  c.line("(let " + cp + " (ptr (ptr unsigned_char)) (offset " + o + " 0))");
  c.line("(let " + cl + " (ptr unsigned_char) (load (ptr unsigned_char) " + cp + "))");
  c.line("(let " + fp + " (ptr int) (offset " + cl + " " + num(kClsFam) + "))");
  c.line("(let " + fam + " int (load int " + fp + "))");
  // (outside the family's numbers: one test, of the one number or of the distance from the first)
  if (f.id == f.hi) {
    c.line("(let " + lo + " bool (ne int " + fam + " (const int " + num(f.id) + ")))");
  } else {
    c.line("(let " + hi + " int (wsub int " + fam + " (const int " + num(f.id) + ")))");
    c.line("(let " + lo + " bool (lt.u int (const int " + num(f.hi - f.id) + ") " + hi + "))");
  }
  c.line("(let " + np + " (ptr unsigned_char) (offset " + o + " " + num(kObjNslot) + "))");
  c.line("(let " + ns + " unsigned_char (load unsigned_char " + np + "))");
  c.line("(let " + few + " bool (lt.u unsigned_char " + ns + " (const unsigned_char " + num(need) + ")))");
  c.line("(if " + lo + " (then) (else (if " + few + " (then) (else (set " + ok + " (const bool 1))" +
         (obj != nullptr ? " (set " + *obj + " " + o + ")" : std::string()) + "))))");
  c.line("))))))");
  if (obj != nullptr) {
    const std::string ps = c.fresh();
    c.line("(if " + ok + " (then) (else (unlikely) (let " + ps + " (ptr unsigned_char) (load (ptr unsigned_char) " +
           rt_sym("mrbbc_rt_iv_poison") + ")) (set " + *obj + " " + ps + ")))");
  }
  return ok;
}

// CONST_SITE: a constant read in a lexical scope (mrbbc_getconst_lex) with a cell of the site: the runtime's table entry
// that answered the read last, taken here while the method epoch is the cell's and the entry still has the cell's keys
// (mrbbc_getconst_lex_c fills the cell; every change of a constant moves the epoch, as the table itself needs).
int g_const_sites = 0;
void emit_getconst_lex(Ctx &c, Shared &sh, const std::string &dst, const std::string &scope, const std::string &name) {
  if (!g_rt_direct || !word_layout() || g_value_bytes != 8 || g_pointer_bytes != 8 || g_rc_counts || g_rc_heap) {
    c.line("(eval (call void &\"" + sym_str_fn("mrbbc_getconst_lex") + "\" " + dst + " " + scope + " " + name + "))");
    return;
  }
  const std::string item = "mrbbc_csite" + std::to_string(g_const_sites++), cell = "@\"" + item + "\"";
  sh.data << "(global \"" << item << "\" (array 32 char) 32 8 (static)" << cache_cell_tls() << " (init (zero 0 32)))\n";
  const std::string done = done_label(c), ep = c.fresh(), cur = c.fresh(), now = c.fresh(), epp = c.fresh(), e = c.fresh(), ee = c.fresh(),
                    ks = c.fresh(), ksp = c.fresh(), es = c.fresh(), esp = c.fresh(), same_s = c.fresh(), kn = c.fresh(), knp = c.fresh(),
                    en = c.fresh(), enp = c.fresh(), same_n = c.fresh(), vp = c.fresh(), v = c.fresh(), dp = c.fresh();
  c.line("(let " + epp + " (ptr long) (offset " + cell + " 0))");
  c.line("(let " + ep + " long (load long " + epp + "))");
  c.line("(let " + cur + " long (load long @\"mrbbc_rt_meth_epoch\"))");
  c.line("(let " + now + " bool (eq long " + ep + " " + cur + "))");
  c.line("(if " + now + " (then");
  c.line("  (let " + ee + " (ptr (ptr unsigned_char)) (offset " + cell + " 8))");
  c.line("  (let " + e + " (ptr unsigned_char) (load (ptr unsigned_char) " + ee + "))");
  c.line("  (let " + esp + " (ptr long) (offset " + e + " 0))");
  c.line("  (let " + es + " long (load long " + esp + "))");
  c.line("  (let " + ksp + " (ptr long) (offset " + cell + " 16))");
  c.line("  (let " + ks + " long (load long " + ksp + "))");
  c.line("  (let " + same_s + " bool (eq long " + es + " " + ks + "))");
  c.line("  (if " + same_s + " (then");
  c.line("    (let " + enp + " (ptr long) (offset " + e + " 8))");
  c.line("    (let " + en + " long (load long " + enp + "))");
  c.line("    (let " + knp + " (ptr long) (offset " + cell + " 24))");
  c.line("    (let " + kn + " long (load long " + knp + "))");
  c.line("    (let " + same_n + " bool (eq long " + en + " " + kn + "))");
  c.line("    (if " + same_n + " (then");
  c.line("      (let " + vp + " (ptr long) (offset " + e + " 16))");
  c.line("      (let " + v + " long (load long " + vp + "))");
  c.line("      (let " + dp + " (ptr long) (offset " + dst + " 0))");
  c.line("      (store long " + dp + " " + v + ")");
  c.line("      (goto " + done + ")))))))");
  c.line("(eval (call void &\"" + sym_str_fn("mrbbc_getconst_lex_c") + "\" " + dst + " " + scope + " " + name + " " + cell + "))");
  c.line("(label " + done + ")");
}

void fe_place_done(Ctx &c) {
  for (const std::string &l : c.fe_done) c.line("(label " + l + ")");
  c.fe_done.clear();
}
std::string fe_wrap(Ctx &c, int m, const std::string &ret, const std::string &argv, const std::string &argc, const std::string &kw,
                    const std::string &call);  // (FAST_ENTRY, mrb_lower_plans.hpp)
// IVAR_DIRECT: a pointer to slot j of the object at self, under a guard.
// (base: the object the body's guard found, ivar_direct_guard's Ctx::ivar_obj, in place of the one read from self)
std::string ivar_direct_slot(Ctx &c, long j, const std::string &self, std::string &o, const std::string &base = std::string()) {
  const std::string pp = c.fresh(), vp = c.fresh();
  if (!base.empty()) {
    o = base;
    c.line("(let " + vp + " (ptr " + wty() + ") (offset " + o + " " + num(kObjSlots + kObjSlotBytes * j) + "))");
    return vp;
  }
  o = c.fresh();
  c.line("(let " + pp + " (ptr (ptr unsigned_char)) (offset " + self + " 0))");
  c.line("(let " + o + " (ptr unsigned_char) (load (ptr unsigned_char) " + pp + "))");
  c.line("(let " + vp + " (ptr " + wty() + ") (offset " + o + " " + num(kObjSlots + kObjSlotBytes * j) + "))");
  return vp;
}

// IVAR_DIRECT's GETIV of slot j of self into dst, under the guard ok: the slot's word, nil for an unset one; an unboxed Float
// is given to a Float reader (give), else left to `call`, which boxes it.
// (getiv_direct_open: the slot's read alone; the caller puts the slow read and the label it returns after it)
// (local: the site's own pair for the Float, which the read sets itself: the runtime's state is for calls)
std::string getiv_direct_open(Ctx &c, const std::string &ok, const std::string &self, long j, const std::string &dst,
                              bool give, const Unboxed *local = nullptr, const std::string &base = std::string()) {
  const std::string done = done_label(c), w = wty();
  std::string o;
  // (base: the guard's object, which is one whose slots all read 12 where the guard failed, so the slot's test is the guard's)
  if (base.empty()) c.line("(if " + ok + " (then");
  const std::string vp = ivar_direct_slot(c, j, self, o, base), v = c.fresh(), isf = c.fresh(), un = c.fresh(), dp = c.fresh();
  c.line("(let " + v + " " + w + " (load " + w + " " + vp + "))");
  if (give) {
    c.line("(let " + isf + " bool (eq " + w + " " + v + " " + wconst(8) + "))");
    const std::string fp = c.fresh(), fd = c.fresh();
    c.line("(if " + isf + " (then (let " + fp + " (ptr double) (offset " + o + " " + num(kObjSlots + kObjSlotBytes * j + 8) +
           ")) (let " + fd + " double (load double " + fp + ")) " +
           (local != nullptr ? "(set " + local->d + " " + fd + ") (set " + local->flag + " (const bool 1))" : fret_give_ir(fd)) +
           " (goto " + done + ")))");
  }
  // (the words 8, an unboxed Float, and 12, unset, are one test: both go to the slow read, which gives nil for an unset one)
  // (the word less 8 has no bit but the 4 then; behind the Float's own test above, only 12 is left)
  if (give) {
    c.line("(let " + un + " bool (eq " + w + " " + v + " " + wconst(12) + "))");
  } else {
    const std::string v8 = c.fresh(), v4 = c.fresh();
    c.line("(let " + v8 + " " + w + " (wsub " + w + " " + v + " " + wconst(8) + "))");
    c.line("(let " + v4 + " " + w + " (and " + w + " " + v8 + " " + wconst(-5) + "))");
    c.line("(let " + un + " bool (eq " + w + " " + v4 + " " + wconst(0) + "))");
  }
  c.line("(if " + un + " (then) (else");
  c.line("(let " + dp + " (ptr " + w + ") (offset " + dst + " 0))");
  c.line("(store " + w + " " + dp + " " + v + ")");
  c.line("(goto " + done + ")))" + (base.empty() ? "))" : ""));
  c.line("(unlikely)");
  return done;
}
// (local: `call` may give its Float through the runtime's state, which is taken into the pair right behind it, so the
// ways that called nothing read no state: emit_fret_got's steps)
void emit_getiv_direct(Ctx &c, const std::string &ok, const std::string &self, long j, const std::string &dst,
                       const std::string &call, bool give, const Unboxed *local = nullptr,
                       const std::string &base = std::string()) {
  const std::string done = getiv_direct_open(c, ok, self, j, dst, give, local, base);
  c.line(call);
  if (local != nullptr) {
    const std::string g = c.fresh(), gv = rt_sym("mrbbc_rt_fret_given"), dp = rt_sym("mrbbc_rt_fret_d");
    c.line("(let " + g + " long (load long " + gv + "))");
    c.line("(store long " + gv + " (const long 0))");
    const std::string gb = c.fresh(), gd = c.fresh();
    c.line("(let " + gb + " bool (ne long " + g + " (const long 0)))");
    c.line("(let " + gd + " double (load double " + dp + "))");
    c.line("(set " + local->flag + " " + gb + ")");
    c.line("(set " + local->d + " " + gd + ")");
  }
  c.line("(label " + done + ")");
}

// IVAR_DIRECT's SETIV of val into slot j of self, under the guard ok: stored when self is not frozen and either the slot is
// set already, or (first set in layout order) self is not stack-allocated/tenured, has no overflow IvList, is not ordered,
// and hi <= j (matching mrbbc_setiv_ic's fast path).
// (base: the guard's object; the one of a failed guard is frozen, so the test of that is the guard's)
std::string setiv_direct_open(Ctx &c, const std::string &ok, const std::string &self, long j, const std::string &val,
                              const std::string &base = std::string()) {
  const std::string done = done_label(c), w = wty();
  std::string o;
  if (base.empty()) c.line("(if " + ok + " (then");
  const std::string vp = ivar_direct_slot(c, j, self, o, base), fp = c.fresh(), f = c.fresh(), fm = c.fresh(), frozen = c.fresh(),
                    old = c.fresh(), un = c.fresh();
  c.line("(let " + fp + " (ptr unsigned_char) (offset " + o + " -" + std::to_string(kFlagsBeforeObject) + "))");
  c.line("(let " + f + " unsigned_char (load unsigned_char " + fp + "))");
  c.line("(let " + fm + " unsigned_char (and unsigned_char " + f + " (const unsigned_char 2)))");
  c.line("(let " + frozen + " bool (ne unsigned_char " + fm + " (const unsigned_char 0)))");
  c.line("(if " + frozen + " (then) (else");
  c.line("(let " + old + " " + w + " (load " + w + " " + vp + "))");
  c.line("(let " + un + " bool (eq " + w + " " + old + " " + wconst(12) + "))");
  c.line("(if " + un + " (then");
  if (j >= 0 && j < 255) {
    const std::string slm = c.fresh(), slok = c.fresh(), ivp = c.fresh(), iv = c.fresh(), ivok = c.fresh(),
                      ordp = c.fresh(), ord = c.fresh(), ordok = c.fresh(), hip = c.fresh(), hi = c.fresh(), hiok = c.fresh();
    // !HDR(o)->stack (bit 5 = 32) && !HDR(o)->listed (bit 6 = 64)
    c.line("(let " + slm + " unsigned_char (and unsigned_char " + f + " (const unsigned_char 96)))");
    c.line("(let " + slok + " bool (eq unsigned_char " + slm + " (const unsigned_char 0)))");
    c.line("(if " + slok + " (then");
    c.line("(let " + ivp + " (ptr " + w + ") (offset " + o + " " + num(kObjIv) + "))");
    c.line("(let " + iv + " " + w + " (load " + w + " " + ivp + "))");
    c.line("(let " + ivok + " bool (eq " + w + " " + iv + " " + wconst(0) + "))");
    c.line("(if " + ivok + " (then");
    c.line("(let " + ordp + " (ptr unsigned_char) (offset " + o + " " + num(kObjOrdered) + "))");
    c.line("(let " + ord + " unsigned_char (load unsigned_char " + ordp + "))");
    c.line("(let " + ordok + " bool (eq unsigned_char " + ord + " (const unsigned_char 0)))");
    c.line("(if " + ordok + " (then");
    c.line("(let " + hip + " (ptr unsigned_char) (offset " + o + " " + num(kObjHi) + "))");
    c.line("(let " + hi + " unsigned_char (load unsigned_char " + hip + "))");
    c.line("(let " + hiok + " bool (lt.u unsigned_char " + hi + " (const unsigned_char " + num(j + 1) + ")))");
    c.line("(if " + hiok + " (then");
    const std::string vw1 = load_word(c, val);
    c.line("(store unsigned_char " + hip + " (const unsigned_char " + num(j + 1) + "))");
    c.line("(store " + w + " " + vp + " " + vw1 + ")");
    c.line("(goto " + done + ")))))))))");
  }
  c.line(") (else");
  const std::string vw = load_word(c, val);
  c.line("(store " + w + " " + vp + " " + vw + ")");
  c.line("(goto " + done + ")))))" + (base.empty() ? "))" : ""));
  c.line("(unlikely)");
  return done;
}
void emit_setiv_direct(Ctx &c, const std::string &ok, const std::string &self, long j, const std::string &val,
                       const std::string &call, const std::string &base = std::string()) {
  const std::string done = setiv_direct_open(c, ok, self, j, val, base);
  c.line(call);
  c.line("(label " + done + ")");
}

bool emit_reader_getiv(Ctx &c, const std::string &ic, const std::string &dst, const std::string &sym) {
  if (c.kind != Kind::Method || c.fret.empty() || !fret_reader_body(c.irep)) return false;
  const std::string asked = c.fresh();
  c.line("(let " + asked + " bool (ne long " + c.fret + " (const long 0)))");
  c.line("(if " + asked + " (then");
  emit_getiv(c, ic, dst, c.reg(0), sym, true);
  c.line(") (else");
  emit_getiv(c, ic, dst, c.reg(0), sym, false);
  c.line("))");
  return true;
}

bool fret_target(Shared &sh, int m) {
  return m >= 0 && static_cast<std::size_t>(m) < sh.methods.size() && sh.methods[m] != nullptr && sh.accessors.count(m) == 0 &&
         sh.pruned.count(sh.methods[m]) == 0 && flt_ret(sh, *sh.methods[m]);
}

void spec_farg_prelude(Ctx &c, const std::string &name, const std::string &id, const std::string &argv,
                       const std::vector<int> &ids);
bool emit_method_branches(Ctx &c, Shared &sh, const std::string &name, const std::string &id, const std::string &ret,
                          const std::string &argv, const std::string &blk, const std::string &argc, const std::string &kw,
                          const std::set<int> *mret = nullptr, const std::string &spread = "",
                          const VargsCall *va = nullptr, const std::set<int> *only = nullptr) {
  if (g_report != nullptr) return false;
  std::vector<int> ids;
  auto named = sh.methods_named.find(name);
  if (named != sh.methods_named.end()) ids = named->second;
  // a run-time accessor of the name (attr_* of names known at run time) has the run-time reader's or writer's number
  const bool writer = !name.empty() && name.back() == '=';
  const std::string base = writer ? name.substr(0, name.size() - 1) : name;
  if (attr_ident(base)) {
    const int dyn = writer ? sh.dyn_writer : sh.dyn_reader;
    if (dyn >= 0) ids.push_back(dyn);
  }
  // a method define_method made has the define_method body's number, whatever its name (one known only at run time too)
  if (sh.dm_id >= 0) ids.push_back(sh.dm_id);
  const bool asked = !(g_shared_dispatch && ids.size() > 1) && !sh.singleton_alias_dyn;
  if (va != nullptr) emit_vargs_prelude(c, *va, id, argv, ids, asked);
  const PblkSite *pb = pblk_take(c, name);  // a literal block whose closure is a record (pblk_sites)
  if (pb != nullptr) pblk_prelude(c, *pb, id, ids, asked);
  if (pb == nullptr && va == nullptr) spec_farg_prelude(c, name, id, argv, ids);  // (Float arguments passed unboxed)
  // Call facts: the arms of methods off the receiver's class chain are never taken (call_facts_send_prepare)
  if (only != nullptr) ids.erase(std::remove_if(ids.begin(), ids.end(), [&](int m) { return only->count(m) == 0; }), ids.end());
  // (a name no def has may still be an alias_method's of names known at run time: the number the lookup finds is called)
  if (ids.empty() && !sh.singleton_alias_dyn) return false;
  std::sort(ids.begin(), ids.end());
  ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
  // the new of a class not proved may run any initialize of the program: past a few, their branches at every such site are
  // most of a large program's code, and the dispatcher searches the same numbers
  const bool many_inits = name == "initialize" && ids.size() > 16 && pb == nullptr && va == nullptr && !g_module_mode;
    // (an alias_method of names known at run time may make any number the name's: the number found is called as it is)
    if ((g_shared_dispatch && ids.size() > 1) || sh.singleton_alias_dyn || many_inits) {
      sh.user_call_kw = true;
      const std::string ok = c.fresh();
      c.line("(let " + ok + " bool (lt.s int (const int -1) " + id + "))");
      c.line("(if " + ok + " (then (eval (call void &\"mrbbc_user_call_kw\" " + id + " " + ret + " " + argv +
             " " + blk + " " + argc + " " + kw + "))))");
      return true;
    }
  auto emit_range = [&](auto &self, std::size_t lo, std::size_t hi) -> void {
    if (hi - lo <= 3) {
      std::vector<int> closes;
      for (std::size_t i = lo; i < hi; ++i) {
        const int m = ids[i];
        std::string hit = c.fresh();
        c.line("(let " + hit + " bool (eq int " + id + " (const int " + num(m) + ")))");
        std::string call = method_call(sh, m, argv, ret + " " + argv + " " + blk + " " + argc + " " + kw);
        const std::string whole = call;
        // (a run-time accessor's body is two calls of the runtime, lower_dyn_accessor's: they are made here, with no function between)
        const auto dyn_attr = [&](const std::string &made) {
          if (made != whole || (m != sh.dyn_reader && m != sh.dyn_writer) || made.find("\"mrb_m" + std::to_string(m) + "\"") == std::string::npos)
            return made;
          // (mrbbc_method_frame of no frame: the alias's owner is taken)
          // (ATTR_SITE: the site's cell learns the reader of the receiver's class, before the value replaces the receiver)
          std::string learn;
          if (!c.attr_cell.empty() && m == sh.dyn_reader)
            learn = attr_site_learn_ir(c, argv + " (const long 0) (const int " + num(m) + ")") + " ";
          return learn + std::string(g_rt_direct ? "(store long @\"mrbbc_rt_alias_owner\" (const long 0))"
                                         : "(eval (call void &\"mrbbc_method_frame\" (const long 0)))") +
                 " (eval (call void &\"mrbbc_dyn_attr_call\" " + ret + " " + argv +
                 " (const int " + (m == sh.dyn_writer ? "1" : "0") + ")))";
        };
        call = pblk_call(pb, m, ret + " " + argv + " " + blk + " " + argc + " " + kw, call);
        const std::string plain = call;
        if (pb == nullptr && va == nullptr) call = spec_call(c, m, name, argc, ret + " " + argv + " " + blk + " " + argc + " " + kw, call);
        // FAST_ENTRY: the method's fast code first, where the call is the plain one (its arguments are values in the vector)
        const bool fe_site = call == plain && pb == nullptr && va == nullptr && mret == nullptr && c.spec_name != name;
        if (mret != nullptr && mret->count(m) != 0) {
          call = "(eval (call void &\"mrbbc_mret_ask\")) " + call + " (set " + spread + " (const bool 1))";
        }
        if (va != nullptr && va->ids.count(m) != 0) call = vargs_asks(*va, c.vmask) + call;
        if (c.fret_meth && c.fret_name == name && fret_target(sh, m)) call = fret_ask_ir() + " " + call;
        call = sret_ask(c, m, name) + call;  // (objects a callee makes in its caller's slot)
        if (c.fret_acc && c.fret_name == name && fret_reader(sh, m)) call = fret_ask_ir() + " " + call;
        if (sh.accessors.count(m) != 0) {
          c.line("(if " + hit + " (then");
          if (!c.attr_cell.empty() && !sh.accessors.at(m).second && sh.packed_acc.count(m) == 0) {
            c.line(attr_site_learn_ir(c, argv + " @\"" + symbol_data(sh, sh.accessors.at(m).first) + "\" (const int " + num(m) + ")"));
          }
          emit_accessor_inline(c, sh, m, ret, argv, c.fret_acc && c.fret_name == name);
          if (i + 1 == hi) {
            c.line("))");
          } else {
            c.line(") (else");
            closes.push_back(1);
          }
        } else {
          // (a call with no fast code is one line, which fold_direct_unwind reads; fast code's results go behind the call, or
          // behind the site's test for an unwinding where the site places them, fe_defer)
          const std::size_t pending = c.fe_done.size();
          if (fe_site) call = fe_wrap(c, m, ret, argv, argc, kw, call);
          call = dyn_attr(call);
          const char *close = i + 1 == hi ? "))" : ") (else";
          if (c.fe_done.size() == pending) {
            c.line("(if " + hit + " (then " + call + close);
          } else {
            c.line("(if " + hit + " (then " + call);
            if (!c.fe_defer) fe_place_done(c);
            c.line(close);
          }
          if (i + 1 != hi) closes.push_back(1);
        }
      }
      for (std::size_t i = 0; i < closes.size(); ++i) c.line("))");
      return;
    }
    const std::size_t mid = lo + (hi - lo) / 2;
    std::string lt = c.fresh();
    c.line("(let " + lt + " bool (lt.s int " + id + " (const int " + num(ids[mid]) + ")))");
    c.line("(if " + lt + " (then");
    self(self, lo, mid);
    c.line(") (else");
    self(self, mid, hi);
    c.line("))");
  };
  emit_range(emit_range, 0, ids.size());
  return false;
}

// The argument vector and count of a call, as IR operands. A call with n arguments (k keyword pairs at R[a+n+1]) has them in
// a slot of its own named `key` (self, then the arguments, then the keyword hash), and the count is n. A splat (n = 15: the
// arguments are the elements of the array in R[a+1]) is built by the runtime: its vector is self then the elements, and the
// count is the array's length. A splat with keywords appends the keyword hash to the vector. `self` is the receiver's operand.
struct CallArgs {
  std::string argv, argc, kw;
};

CallArgs vrest_call_args(Ctx &c, const std::string &key, const std::string &self, unsigned a, unsigned k, bool r2k = false);

// in_place: a call of a program method (or a native one) without keywords or a splat takes R[a] .. R[a+n] as its vector, as
// vm.c's SEND does (a self call puts self in R[a] first, as its SSEND does). The callee binds the vector before it writes
// *ret (mrbbc_bind; a native hook reads its arguments first, MrbbcNativeHook's contract), and the registers past R[a] are
// the call's own, dead after it.
CallArgs emit_call_args(Ctx &c, const std::string &key, const std::string &self, unsigned a, unsigned n, unsigned k,
                        bool in_place = false, bool passes_kw = false) {
  const bool r2k = g_r2k && n == 15 && k == 0 && (in_place || passes_kw);
  if (n == 15 && c.vrest_x != 0 && a + 1 == c.vrest_x) return vrest_call_args(c, key, self, a, k, r2k);
  CallArgs r;
  if (r2k) {
    // the last element may be the flagged Hash of a ruby2_keywords method: the call's keywords, where it is in the vector
    r.kw = c.fresh();
    c.line("(let " + r.kw + " long (call long &\"mrbbc_r2k_splat\" " + c.reg(a + 1) + "))");
    r.argv = c.fresh();
    c.line("(let " + r.argv + " (ptr unsigned_char) (call (ptr unsigned_char) &\"mrbbc_splat_argv\" " + self + " " + c.reg(a + 1) +
           "))");
    r.argc = c.fresh();
    c.line("(let " + r.argc + " long (call long &\"mrbbc_r2k_argc\" " + c.reg(a + 1) + " " + r.kw + "))");
    return r;
  }
  if (in_place && n != 15 && k == 0) {
    if (self != c.reg(a)) c.line("(copy " + vsize() + " " + c.reg(a) + " " + self + ")");
    r.kw = kw_flag(c, 0, 0);
    r.argv = c.reg(a);
    r.argc = "(const long " + num(n) + ")";
    return r;
  }
  if (n == 15 && k != 0) {
    // a splat with keyword arguments (`f(*a, k: 1)`, a zsuper of a method with keyword parameters): the vector is self, the
    // elements, then the keyword hash (the k pairs at R[a+2], made into a hash in a slot, or the hash of a `**h`, k = 15)
    std::string kw = c.reg(a + 2);
    if (k != 15) {
      const std::string h = key + "_kw";
      c.add_slot(h, kV());
      c.line("(eval (call void &\"mrbbc_hash_lit\" $\"" + h + "\" $\"" + h + "\" " + c.reg(a + 2) + " (const long " + num(k) + ")))");
      kw = "$\"" + h + "\"";
    }
    r.kw = kw_flag(c, k, a + 2);
    r.argv = c.fresh();
    c.line("(let " + r.argv + " (ptr unsigned_char) (call (ptr unsigned_char) &\"mrbbc_splat_argv_kw\" " + self + " " +
           c.reg(a + 1) + " " + kw + "))");
    r.argc = c.fresh();
    c.line("(let " + r.argc + " long (call long &\"mrbbc_ary_len\" " + c.reg(a + 1) + "))");
    return r;
  }
  if (n == 15) {
    r.kw = kw_flag(c, 0, 0);
    r.argv = c.fresh();
    c.line("(let " + r.argv + " (ptr unsigned_char) (call (ptr unsigned_char) &\"mrbbc_splat_argv\" " + self + " " + c.reg(a + 1) +
           "))");
    r.argc = c.fresh();
    c.line("(let " + r.argc + " long (call long &\"mrbbc_ary_len\" " + c.reg(a + 1) + "))");
    return r;
  }
  c.add_slot(key, kV() * argv_slots(n, k));
  emit_arg_vector(c, key, self, a, n);
  if (k != 0) emit_kwargs(c, key, n, a + n + 1, k);
  r.kw = kw_flag(c, k, a + n + 1);
  r.argv = "$\"" + key + "\"";
  r.argc = "(const long " + num(n) + ")";
  return r;
}

// A blockless builtin iterator (times, each_byte, each_char, each_line) whose value is kept, not consumed by the next call: the
// Enumerator of to_enum(:name) on the receiver R[a] (mrbbc_to_enum; the name is a producer the runtime knows, enumbi_known),
// left in R[a]. The Symbol goes to R[a+1], the call's own register.
void emit_blockless_enum(Ctx &c, Shared &sh, const std::string &name, unsigned a, std::size_t pc) {
  c.line("(eval (call void &\"" + sym_str_fn("mrbbc_sym") + "\" " + c.reg(a + 1) + " " + sym_str_arg(sh, name) + "))");
  const CallArgs ca = emit_call_args(c, "tmargv" + std::to_string(pc), c.reg(a), a, 1, 0);
  c.line("(eval (call void &\"mrbbc_to_enum\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + "))");
}

// The vector of a forwarding call `f(*a)` of a rest parameter that is not made (vrest_plan): R[a+1] holds the count, the
// elements are in the frame's extra registers, and mrbbc_vrest_argv makes them the vector (self in the register before them,
// the keyword hash after them). R[a+1] is read through a name of its own, so the caller can tell that nothing else read it.
CallArgs vrest_call_args(Ctx &c, const std::string &key, const std::string &self, unsigned a, unsigned k, bool r2k) {
  c.vrest_used = true;
  CallArgs r;
  const std::string rx = c.fresh(), ext = c.fresh();
  c.line("(let " + rx + " (ptr unsigned_char) (offset $\"frame\" " + num(kV() * (a + 1)) + "))");
  c.line("(let " + ext + " (ptr unsigned_char) (offset $\"frame\" " + num(kV() * c.vrest_ext) + "))");
  r.argv = c.fresh();
  if (k != 0) {
    std::string kw = c.reg(a + 2);
    if (k != 15) {
      const std::string h = key + "_kw";
      c.add_slot(h, kV());
      c.line("(eval (call void &\"mrbbc_hash_lit\" $\"" + h + "\" $\"" + h + "\" " + c.reg(a + 2) + " (const long " + num(k) + ")))");
      kw = "$\"" + h + "\"";
    }
    r.kw = kw_flag(c, k, a + 2);
    c.line("(let " + r.argv + " (ptr unsigned_char) (call (ptr unsigned_char) &\"mrbbc_vrest_argv_kw\" " + self + " " + rx + " " +
           ext + " " + kw + "))");
  } else {
    r.kw = r2k ? c.fresh() : kw_flag(c, 0, 0);
    if (r2k) c.line("(let " + r.kw + " long (call long &\"mrbbc_r2k_vrest\" " + rx + " " + ext + "))");
    c.line("(let " + r.argv + " (ptr unsigned_char) (call (ptr unsigned_char) &\"mrbbc_vrest_argv\" " + self + " " + rx + " " +
           ext + "))");
  }
  r.argc = c.fresh();
  c.line("(let " + r.argc + " long (call long &\"" + (r2k ? "mrbbc_r2k_argc" : "mrbbc_vrest_argc") + "\" " + rx +
         (r2k ? " " + r.kw : std::string()) + "))");
  return r;
}

// The register after the arguments of a call: the block (SENDB, SSENDB, SUPER) is R[a+nreg+kreg+1], where a splat takes one
// register (mrb_bidx: n = 15 is one register) and the keyword pairs two each (a splat of keyword arguments, k = 15, one).
unsigned block_reg(unsigned a, unsigned n, unsigned k) {
  return a + (n == 15 ? 1 : n) + (k == 15 ? 1 : 2 * k) + 1;
}

// Whether the block register breg of the call at insns[i] holds a block, a Symbol or nil for sure: a literal block, `&:name`, or the
// method's own &block parameter, which nothing else writes
bool own_block_value(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t i, unsigned breg) {
  const std::size_t at = before(insns, i);
  if (at == insns.size() || insns[at].args.empty() || insns[at].args[0] != breg) return false;
  switch (insns[at].op) {
    case mrb::OP_BLOCK: case mrb::OP_BLKPUSH: case mrb::OP_LOADSYM: case mrb::OP_LOADNIL: return true;
    case mrb::OP_MOVE: {
      if (insns[0].op != mrb::OP_ENTER || (insns[0].args[0] & 1) == 0) return false;
      const unsigned src = insns[at].args[1], slot = static_cast<unsigned>(params_of(irep).block_slot());
      return src == slot && std::none_of(insns.begin() + 1, insns.end(), [&](const mrb::Insn &p) {
               return p.op == mrb::OP_MOVE && p.args[0] == slot;
             });
    }
    default: return false;
  }
}

// The last name of a lexical scope ("A::String" -> "String"; "" at the top level).
std::string core_scope_last(const std::string &scope) {
  const std::size_t at = scope.rfind("::");
  return at == std::string::npos ? scope : scope.substr(at + 2);
}

// The classes whose values const_rom_strings_kept follows (a String, its containers, what a builtin makes of them) and the
// ones every value has the methods of.
bool core_value_class(const std::string &name) {
  static const std::set<std::string> names = {"String",  "Array",    "Hash",    "Symbol",    "Comparable", "Enumerable",
                                              "Enumerator", "Set",   "Struct",  "Range",     "Proc",       "MatchData",
                                              "Regexp",  "Integer",  "Float",   "Numeric",   "NilClass",   "TrueClass",
                                              "FalseClass"};
  return names.count(name) != 0;
}
bool core_root_class(const std::string &name) {
  static const std::set<std::string> names = {"Object", "Kernel", "BasicObject", "Module", "Class"};
  return names.count(name) != 0;
}

// CONST_ROM: whether the program may change the methods of a core class (String, Array, Hash, Symbol, Kernel, Object,
// Comparable, Enumerable and the others above) in a way const_rom_strings_kept does not read. That rule knows a plain
// `def` in a class body of a core name or at the top level (it refuses a send of such a name to a tainted value); it takes
// every other method of those classes for the builtin. So this answers yes, and no constant's Strings are static, for:
//   - a mixin, an alias, a removal, an accessor, a define_method or a block eval that may reach a core class: `prepend`,
//     `include`, `alias_method`, `remove_method`, `undef_method`, `attr*`, `define_method`, `class_eval`, `module_eval`,
//     `class_exec`, `module_exec` sent to a core class's constant, to a value that is no constant, or to self anywhere but
//     in the scope of a class of the program (the top level is Object's); `alias` and `undef` there; a send by name of one
//     of those, or any send by name to a core class's constant; `refine` and `using` anywhere;
//   - a core class under another name (`S = String`);
//   - a method of a builtin's name defined in a value class (String#upcase, Array#each: a builtin may call it on its own),
//     and one of a name builtins send to any object (to_s, ==, hash, each, to_ary, coerce and the like) defined on Object,
//     Kernel or at the top level.
// A String's `prepend("text")` is told from a module's by its argument (a constant that names a class or module body).
// Not seen: a send whose name is computed (the rule answers no for those by itself) and a prepend whose class and module
// both come from variables.
bool core_methods_changed(Shared &sh, const std::vector<const mrb::Irep *> &all) {
  if (sh.core_changed >= 0) return sh.core_changed != 0;
  static const std::set<std::string> mutators = {"prepend", "include", "class_eval", "module_eval", "class_exec",
                                                 "module_exec", "define_method", "alias_method", "remove_method",
                                                 "undef_method", "attr", "attr_reader", "attr_writer", "attr_accessor",
                                                 "append_features", "prepend_features"};
  static const std::set<std::string> by_name = {"send", "__send__", "public_send"};
  static const std::set<std::string> evals = {"instance_eval", "instance_exec"};
  // the names builtins send on their own to a value they are given
  static const std::set<std::string> implicit = {
      "to_ary", "to_a", "to_str", "to_s", "to_proc", "to_hash", "to_h", "to_sym", "to_int", "to_i", "to_f", "coerce", "each",
      "hash", "eql?", "==", "!=", "equal?", "<=>", "===", "=~", "inspect", "respond_to?", "respond_to_missing?", "nil?", "!",
      "dup", "clone", "initialize_copy", "is_a?", "kind_of?", "instance_of?", "frozen?", "freeze", "call", "succ", "size",
      "length", "class", "itself", "then", "object_id"};
  std::uint64_t send_mask = name_note("refine") | name_note("using");
  for (const auto *names : {&mutators, &by_name, &evals})
    for (const std::string &n : *names) send_mask |= name_note(n);
  bool changed = false;
  // the class and module bodies by the name that opens them, and the names of all of them
  std::map<const mrb::Irep *, int> class_body;  // -> 0, or opened under a core name: 1 a value class's, 2 a root class's
  std::set<std::string> body_names = {"Comparable", "Enumerable", "Kernel"};
  for (const mrb::Irep *b : all) {
    const std::vector<mrb::Insn> &ins = decode_lowered(*b);
    for (std::size_t i = 0; i < ins.size(); ++i) {
      const mrb::Insn &in = ins[i];
      if ((in.op != mrb::OP_CLASS && in.op != mrb::OP_MODULE) || in.args.size() < 2) continue;
      const std::string name = sym_at(*b, in.args[1], in.pc);
      body_names.insert(name);
      for (std::size_t j = i + 1; j < ins.size() && j - i <= 4; ++j) {
        if (ins[j].op != mrb::OP_EXEC || ins[j].args.size() < 2 || ins[j].args[0] != in.args[0]) continue;
        int &core = class_body[&child_at(*b, ins[j].args[1], ins[j].pc)];
        core = std::max(core, core_value_class(name) ? 1 : core_root_class(name) ? 2 : 0);
        break;
      }
    }
  }
  // a method the rule cannot leave to the builtin
  for (const auto &[body, mname] : sh.method_names) {
    const auto lx = sh.lexical.find(body);
    const std::string scope = lx == sh.lexical.end() ? std::string() : core_scope_last(lx->second);
    if (core_value_class(scope) && core_method_name(mname)) changed = true;
    if ((scope.empty() || core_root_class(scope)) && implicit.count(mname) != 0) changed = true;
  }
  for (const mrb::Irep *b : all) {
    if (changed) break;
    const std::vector<mrb::Insn> &ins = decode_lowered(*b);
    // whether self here is a class of the program: its body, or a method or block in its scope
    const auto kind = class_body.find(b);
    const auto lx = sh.lexical.find(b);
    const std::string scope = lx == sh.lexical.end() ? std::string() : core_scope_last(lx->second);
    const bool own_class = kind != class_body.end() ? kind->second == 0
                                                    : !scope.empty() && !core_value_class(scope) && !core_root_class(scope);
    // (a method defined here is a value class's: in its body, or in a method or block of its scope)
    const bool value_scope = kind != class_body.end() ? kind->second == 1 : core_value_class(scope);
    const bool sends = (body_notes(*b).sends & send_mask) != 0;
    std::set<std::size_t> landings;
    bool landings_known = false;
    // the instruction that wrote register reg before instruction at, when no jump lands between; else ins.size()
    auto writer = [&](std::size_t at, std::uint32_t reg) {
      if (!landings_known) landings = landing_pcs(*b, ins), landings_known = true;
      for (std::size_t j = at; j-- > 0 && at - j <= 32;) {
        if (landings.count(ins[j + 1].pc) != 0) return ins.size();
        if (!ins[j].args.empty() && ins[j].args[0] == reg) return j;
      }
      return ins.size();
    };
    // 0: not a constant; 1: a core class's; 2: another constant
    auto constant_of = [&](std::size_t at, std::uint32_t reg, std::string &name) {
      const std::size_t w = writer(at, reg);
      if (w == ins.size() || (ins[w].op != mrb::OP_GETCONST && ins[w].op != mrb::OP_GETMCNST)) return 0;
      name = sym_at(*b, ins[w].args[1], ins[w].pc);
      return core_value_class(name) || core_root_class(name) ? 1 : 2;
    };
    for (std::size_t i = 0; i < ins.size() && !changed; ++i) {
      const mrb::Insn &in = ins[i];
      if ((in.op == mrb::OP_TDEF || in.op == mrb::OP_DEF) && in.args.size() >= 2) {
        // a plain def outside the program's own classes: the rule refuses a send of the name to a tainted value, and a
        // builtin must not call it on its own
        if (own_class) continue;
        const std::string name = sym_at(*b, in.args[1], in.pc);
        sh.core_def_names.insert(name);
        if (value_scope ? core_method_name(name) : implicit.count(name) != 0) changed = true;
      } else if (in.op == mrb::OP_ALIAS || in.op == mrb::OP_UNDEF) {
        if (!own_class) changed = true;
      } else if (in.op == mrb::OP_SETCONST || in.op == mrb::OP_SETMCNST) {
        std::string name;
        if (!in.args.empty() && constant_of(i, in.args[0], name) == 1) changed = true;
      } else if (sends && is_send(in.op) && in.args.size() >= 2) {
        const std::string name = sym_at(*b, in.args[1], in.pc);
        if (name == "refine" || name == "using") {
          changed = true;
          continue;
        }
        const bool mut = mutators.count(name) != 0, named = by_name.count(name) != 0, eval = evals.count(name) != 0;
        if (!mut && !named && !eval) continue;
        const std::uint32_t a = in.args[0];
        const unsigned n = in.op == mrb::OP_SEND0 || in.op == mrb::OP_SSEND0 ? 0 : in.args[2] & 15;
        bool self_send = in.op == mrb::OP_SSEND || in.op == mrb::OP_SSEND0 || in.op == mrb::OP_SSENDB;
        int recv = 0;  // (as constant_of)
        if (!self_send) {
          const std::size_t w = writer(i, a);
          std::string cls;
          if (w != ins.size() && ins[w].op == mrb::OP_LOADSELF) self_send = true;
          else recv = constant_of(i, a, cls);
        }
        // the first argument: a Symbol literal's name, or a constant's
        std::string arg_sym, arg_const;
        bool arg_is_const = false;
        if (n >= 1 && n != 15) {
          const std::size_t w = writer(i, a + 1);
          if (w != ins.size() && ins[w].op == mrb::OP_LOADSYM) arg_sym = sym_at(*b, ins[w].args[1], ins[w].pc);
          if (w != ins.size() && (ins[w].op == mrb::OP_GETCONST || ins[w].op == mrb::OP_GETMCNST)) {
            arg_is_const = true;
            arg_const = sym_at(*b, ins[w].args[1], ins[w].pc);
          }
        }
        if (named) {
          // a send by name: to a core class any; else one of the mutators, at a place where they would count
          if (recv == 1) changed = true;
          else if (mutators.count(arg_sym) != 0 && !(recv == 2 || (self_send && own_class))) changed = true;
        } else if (eval) {
          if (recv == 1) changed = true;  // (on another value it defines singleton methods: a tainted one refuses it)
        } else if (self_send) {
          if (!own_class) changed = true;
        } else if (recv == 1) {
          changed = true;
        } else if (recv == 0) {
          // a value that is no constant: a String's prepend takes no module (`include` is a Module's only)
          if (name == "prepend") changed = n == 15 || (arg_is_const && body_names.count(arg_const) != 0);
          else changed = true;
        }
      }
    }
  }
  sh.core_changed = changed ? 1 : 0;
  return changed;
}

// CONST_ROM: whether the program leaves the Strings of the constant name as they are, so a frozen Array or Hash literal of
// it may hold static Strings that are not frozen (a write would fault). A taint over the closed world, by register and
// regardless of order. A value's taint is a set of kinds (the bits are described at item_of below): a flat container (the
// constant's reads, GETCONST and GETMCNST of the name; an Array of its Strings), an element (one of the Strings: what an
// index, a `first`, an iteration's block parameter give of a flat Array), a deep container (its items may be containers of
// the Strings: a partition, a zip, a slice, an Array literal that holds the constant, a Hash made from tainted values) and
// a holder (what a builtin made from a tainted argument). A value of several kinds must be allowed as each of them. A
// container may go to the builtins c_class lists, whose result and block parameters are classified there (an item of a
// deep container is anything again, so a value read out of a nested one is still followed); an element to the String
// builtins that make a new value (or give itself, which stays an element); either may be an argument a program method
// takes (its parameter is followed) or the value of a method (the sends of its name get it) or of a block (the send that
// took the block gets it). Anything else a tainted value reaches (a store, a mutating or unknown send, a yield, a lambda's
// value, a native method, an instruction not known here) answers no.
// A flat Array for certain (the kind asked about is an Array and the value has that bit alone) gives elements only: its
// `first`, `min`, `find` with no argument, its block parameters. A Hash's give pairs too, and so does every other value.
// The answer is kept by name and kind: a Hash and an Array of one name are asked apart.
bool const_rom_strings_kept(Shared &sh, const std::string &cname, bool hash) {
  const std::string memo_key = hash ? cname + "\001hash" : cname;
  const auto memo = sh.strings_kept.find(memo_key);
  if (memo != sh.strings_kept.end()) return memo->second;
  bool ok = sh.root != nullptr;
  // an element's methods that make a new value (with a block some give the receiver back: each_char, scan)
  static const std::set<std::string> e_new = {
      "+", "*", "%", "==", "!=", "===", "eql?", "equal?", "hash", "<=>", "=~", "match", "match?", "size", "length",
      "bytesize", "empty?", "start_with?", "end_with?", "include?", "index", "rindex", "upcase", "downcase", "capitalize",
      "swapcase", "to_sym", "intern", "to_i", "to_f", "split", "sub", "gsub", "tr", "strip", "lstrip", "rstrip", "chomp",
      "chop", "[]", "slice", "byteslice", "ord", "bytes", "chars", "lines", "each_char", "each_byte", "encoding",
      "valid_encoding?", "inspect", "dump", "unpack", "unpack1", "casecmp", "casecmp?", "dup", "-@", "nil?",
      "is_a?", "kind_of?", "instance_of?", "class", "frozen?", "center", "ljust", "rjust", "count", "delete", "squeeze",
      "succ", "next", "reverse", "ascii_only?", "b", "getbyte", "scan", "partition", "rpartition", "each_line", "sum",
      "hex", "oct", "crypt", "to_r", "to_c", "!"};
  // the ones that give the element itself (+@ of a String that is not frozen)
  static const std::set<std::string> e_self = {"to_s", "to_str", "itself", "then", "+@"};
  // the ones of e_new that no Array, Hash or Enumerator has: sent to a value that may be a container, they raise
  static const std::set<std::string> e_only = {
      "%", "=~", "match", "match?", "bytesize", "start_with?", "end_with?", "upcase", "downcase", "capitalize", "swapcase",
      "to_sym", "intern", "to_i", "to_f", "split", "sub", "gsub", "tr", "strip", "lstrip", "rstrip", "chomp", "chop",
      "byteslice", "ord", "bytes", "chars", "lines", "each_char", "each_byte", "encoding", "valid_encoding?", "dump",
      "unpack", "unpack1", "casecmp", "casecmp?", "-@", "center", "ljust", "rjust", "squeeze", "succ", "ascii_only?", "b",
      "getbyte", "scan", "rpartition", "each_line", "hex", "oct", "crypt", "to_r", "to_c"};
  // A container's methods by what they give (c: the receiver's container bits; item: what an item of it may be):
  //   kP          nothing of the container (a count, a bool, a new String)
  //   kItem       an item (`[]` of a Range or of two arguments, and `slice`: a part of the container too)
  //   kEnumItem   an item, or for a Hash a pair; with an argument a part of the container (first(n), min(n))
  //   kSame       a container of the same items, no deeper (a copy, a selection, the receiver)
  //   kEnumSame   the same, but of a Hash an Array of pairs
  //   kNest       a container of containers of the items
  //   kAny        an item, a container of them or the block's value (inject, sum)
  //   kMap        a new Array of the block's values
  //   kHashMap    a Hash of the block's values (to_h without a block: of the receiver's pairs)
  //   kThen       the block's value
  enum { kP, kItem, kEnumItem, kSame, kEnumSame, kNest, kAny, kMap, kHashMap, kThen };
  static const std::map<std::string, int> c_class = {
      {"size", kP}, {"length", kP}, {"empty?", kP}, {"include?", kP}, {"member?", kP}, {"key?", kP}, {"has_key?", kP},
      {"value?", kP}, {"has_value?", kP}, {"index", kP}, {"rindex", kP}, {"find_index", kP}, {"count", kP}, {"join", kP},
      {"frozen?", kP}, {"==", kP}, {"!=", kP}, {"===", kP}, {"eql?", kP}, {"equal?", kP}, {"<=>", kP}, {"hash", kP},
      {"inspect", kP}, {"to_s", kP}, {"nil?", kP}, {"is_a?", kP}, {"kind_of?", kP}, {"instance_of?", kP}, {"class", kP},
      {"any?", kP}, {"all?", kP}, {"none?", kP}, {"!", kP}, {"each_with_object", kP},
      {"[]", kItem}, {"slice", kItem}, {"fetch", kItem}, {"at", kItem}, {"dig", kItem}, {"key", kItem},
      {"first", kEnumItem}, {"last", kEnumItem}, {"min", kEnumItem}, {"max", kEnumItem}, {"sample", kEnumItem},
      {"find", kEnumItem}, {"detect", kEnumItem}, {"min_by", kEnumItem}, {"max_by", kEnumItem},
      {"dup", kSame}, {"itself", kSame}, {"each", kSame}, {"each_index", kSame}, {"each_with_index", kSame}, {"each_pair", kSame},
      {"each_key", kSame}, {"each_value", kSame}, {"select", kSame}, {"filter", kSame}, {"reject", kSame},
      {"compact", kSame}, {"reverse", kSame}, {"rotate", kSame}, {"+", kSame}, {"-", kSame}, {"&", kSame}, {"|", kSame},
      {"values", kSame}, {"keys", kSame}, {"values_at", kSame}, {"invert", kSame}, {"merge", kSame}, {"flatten", kSame},
      {"to_a", kEnumSame}, {"sort", kEnumSame}, {"sort_by", kEnumSame}, {"take", kEnumSame}, {"drop", kEnumSame},
      {"take_while", kEnumSame}, {"drop_while", kEnumSame}, {"uniq", kEnumSame},
      {"partition", kNest}, {"zip", kNest}, {"each_slice", kNest}, {"each_cons", kNest}, {"group_by", kNest},
      {"product", kNest},
      {"sum", kAny}, {"inject", kAny}, {"reduce", kAny},
      {"map", kMap}, {"collect", kMap}, {"flat_map", kMap}, {"filter_map", kMap},
      {"transform_values", kHashMap}, {"to_h", kHashMap},
      {"then", kThen}};
  // the ones that give an Enumerator without a block: what it yields may be pairs, so it counts as kNest
  static const std::set<std::string> enum_blockless = {
      "each", "each_with_index", "each_pair", "each_key", "each_value", "each_index", "select", "filter", "reject", "map",
      "collect", "flat_map", "filter_map", "each_with_object", "sort_by", "min_by", "max_by", "group_by", "partition",
      "take_while", "drop_while", "find", "detect", "each_slice", "each_cons", "transform_values", "then"};
  // a tainted argument refuses these: they keep it in the receiver, send it on, call a Proc with it or raise it
  static const std::set<std::string> arg_unsafe = {"<<", "push", "append", "unshift", "prepend", "insert", "concat", "replace",
                                                   "[]=", "store", "add", "add?", "merge!", "update", "fill", "send", "__send__",
                                                   "public_send", "instance_variable_set", "define_method", "instance_exec",
                                                   "instance_eval", "class_eval", "module_eval", "const_set", "freeze",
                                                   "method_missing", "extend", "tap", "then", "yield_self", "call", "yield",
                                                   "to_proc", "curry", "instance_variable_get", "define_singleton_method",
                                                   "method", "instance_method", "public_method", "proc", "lambda", "raise",
                                                   "fail", "throw", "resume", "enq", "bind_call", "class_exec",
                                                   "module_exec", "class_variable_set", "local_variable_set",
                                                   "make_shareable", "define_finalizer"};
  // a read into a buffer writes its String argument (the one after the length)
  static const std::set<std::string> buffer_reads = {"read", "readpartial", "sysread", "read_nonblock", "pread", "recv",
                                                     "recvfrom", "gets", "readline"};
  // the builtins that look nothing up in a Hash by their argument: a default block does not take it
  static const std::set<std::string> no_lookup = {
      "start_with?", "end_with?", "include?", "member?", "key?", "has_key?", "value?", "has_value?", "==", "!=", "===",
      "eql?", "equal?", "<=>", "+", "-", "*", "%", "<", ">", "<=", ">=", "=~", "match", "match?", "index", "rindex",
      "find_index", "count", "fetch", "join", "puts", "print", "p", "pp", "warn", "format", "sprintf", "printf", "split",
      "sub", "gsub", "tr", "delete", "squeeze", "casecmp", "casecmp?", "partition", "rpartition", "scan", "center",
      "ljust", "rjust", "chomp", "delete_prefix", "delete_suffix", "expand_path", "basename", "dirname", "extname",
      "exist?", "file?", "directory?", "read", "binread", "readlines", "zip", "product", "is_a?", "kind_of?",
      "instance_of?", "respond_to?", "Integer", "Float", "String", "Array", "new", "&", "|", "abort", "system",
      "require", "require_relative", "mtime", "size", "glob", "mkdir_p", "rm_f", "rm_rf", "write", "binwrite", "unlink",
      "delete_at", "each_with_object", "encode", "unpack", "unpack1", "pack", "to_i", "to_s", "round", "key", "rename"};
  // the builtins that compare their argument with nothing but a String or themselves (the others may send ==, eql?, <=>
  // or === to a program's object with it)
  static const std::set<std::string> no_compare = {
      "start_with?", "end_with?", "+", "*", "%", "=~", "match", "match?", "join", "puts", "print", "p", "pp", "warn",
      "format", "sprintf", "printf", "split", "sub", "gsub", "tr", "squeeze", "casecmp", "casecmp?", "partition",
      "rpartition", "scan", "center", "ljust", "rjust", "chomp", "delete_prefix", "delete_suffix", "expand_path",
      "basename", "dirname", "extname", "exist?", "file?", "directory?", "read", "binread", "readlines", "zip", "product",
      "is_a?", "kind_of?", "instance_of?", "respond_to?", "Integer", "Float", "String", "Array", "new", "abort", "system",
      "require", "require_relative", "mtime", "size", "glob", "mkdir_p", "rm_f", "rm_rf", "write", "binwrite", "unlink",
      "each_with_object", "encode", "unpack", "unpack1", "to_i", "to_s", "round", "rename"};
  // a container's builtins that compare its items with each other or with an argument
  static const std::set<std::string> container_compares = {"include?", "member?", "index", "rindex", "find_index", "count",
                                                           "==", "!=", "eql?", "<=>", "-", "&", "|", "sort", "min", "max",
                                                           "uniq", "key", "value?", "has_value?", "===", "any?", "all?",
                                                           "none?", "sum", "inject", "reduce", "hash"};
  // the methods an instruction that is no send calls: a program's one that returns a tainted value is not followed
  static const std::set<std::string> op_names = {"+", "-", "*", "/", "==", "<", "<=", ">", ">=", "[]", "[]="};
  // the names the program defines on a core class or module (a builtin of the name may be the program's then)
  std::set<std::string> core_defs;
  for (const auto &[body, mname] : sh.method_names) {
    const auto lx = sh.lexical.find(body);
    // (a method at the top level is Object's)
    const std::string scope = lx == sh.lexical.end() ? std::string() : core_scope_last(lx->second);
    if (scope.empty() || core_value_class(scope) || core_root_class(scope)) core_defs.insert(mname);
  }
  if (sh.dm_dynamic || sh.defined.count("method_missing") != 0) ok = false;  // (a send may reach a body the taint does not see)
  // The taint is per body and per point, by a forward pass over each body until nothing changes: a body's entry has its
  // parameters' taint (a program method's caller, a builtin's yield); a jump target the union of its sources; a rescue's
  // target the union of the whole body. An upvar is read and written as the union over its body's points.
  using State = std::map<std::uint32_t, int>;  // register -> bits (1 kFlat, 2 an element, 4 kDeep, 8 kHolder; below)
  std::map<const mrb::Irep *, State> entry, any;  // a body's entry taint; the union of its points
  std::map<const mrb::Irep *, State> upvar_set;   // what a body's blocks wrote to its locals: read at every point of it
  std::set<const mrb::Irep *> queue_set;
  std::vector<const mrb::Irep *> queue;
  auto insns_of = [&](const mrb::Irep *b) -> const std::vector<mrb::Insn> & { return decode_lowered(*b); };
  auto touch = [&](const mrb::Irep *b) {
    if (queue_set.insert(b).second) queue.push_back(b);
  };
  auto merge = [](State &into, const State &from) {
    bool changed = false;
    for (const auto &[r, v] : from) {
      int &t = into[r];
      if ((t | v) != t) {
        t |= v;
        changed = true;
      }
    }
    return changed;
  };
  auto add_entry = [&](const mrb::Irep *b, std::uint32_t r, int bits) {
    int &t = entry[b][r];
    if ((t | bits) == t) return;
    t |= bits;
    touch(b);
  };
  // the bodies that read the constant
  std::vector<const mrb::Irep *> all;
  std::function<void(const mrb::Irep &)> walk = [&](const mrb::Irep &b) {
    all.push_back(&b);
    for (const mrb::Irep &c : b.reps) walk(c);
  };
  if (ok) walk(*sh.root);
  if (ok && core_methods_changed(sh, all)) ok = false;
  core_defs.insert(sh.core_def_names.begin(), sh.core_def_names.end());
  // (BODY_NOTES: this runs once for each constant, so a body that reads no constant of a name with the bit and sends no
  // const_get is not read again; neither line below does anything in one)
  const std::uint64_t cname_note = name_note(cname), const_get_note = name_note("const_get");
  for (const mrb::Irep *b : all) {
    if (sh.pruned.count(b) != 0) continue;
    const BodyNotes &notes = body_notes(*b);
    if ((notes.consts & cname_note) == 0 && (notes.sends & const_get_note) == 0) continue;
    const std::vector<mrb::Insn> &ins = insns_of(b);
    for (std::size_t i = 0; i < ins.size(); ++i) {
      const mrb::Insn &in = ins[i];
      if ((in.op == mrb::OP_GETCONST || in.op == mrb::OP_GETMCNST) && sym_at(*b, in.args[1], in.pc) == cname) touch(b);
      // (a const_get reaches a constant by a name the taint does not see, unless it is another literal name)
      if ((in.op == mrb::OP_SEND || in.op == mrb::OP_SSEND || in.op == mrb::OP_SENDB || in.op == mrb::OP_SSENDB) &&
          sym_at(*b, in.args[1], in.pc) == "const_get") {
        std::string lit;
        if (!literal_name(*b, ins, i, in.args[0] + 1, lit) || lit == cname) ok = false;
      }
    }
  }
  // a block literal's body that register br holds before instruction at, or nullptr
  auto block_body = [&](const mrb::Irep *b, std::size_t at, std::uint32_t br) -> const mrb::Irep * {
    const std::vector<mrb::Insn> &ins = insns_of(b);
    for (std::size_t i = at; i-- > 0 && at - i <= 64;) {
      if (ins[i].args.empty() || ins[i].args[0] != br) continue;
      if (ins[i].op == mrb::OP_BLOCK || ins[i].op == mrb::OP_LAMBDA) return &child_at(*b, ins[i].args[1], ins[i].pc);
      return nullptr;
    }
    return nullptr;
  };
  // The bits of a value. 1: a flat container, whose items are the Strings and no container of them (the constant; an Array
  // of elements). 2: an element, one of the Strings. 4: a container whose items may be containers of the Strings too (a
  // partition, a zip, a Hash made from them, an Enumerator). 8: an object a builtin made from a tainted argument, which
  // may hold it (a Set, a Struct): as 4, and no method is taken for a String's on it. A value with several bits may be any
  // of them, so a method must be allowed for each. An item of a container: of a flat one an element, of the others anything.
  auto item_of = [](int c) { return (c & 8 ? 15 : 0) | (c & 4 ? 7 : 0) | (c & 1 ? 2 : 0); };
  // a new container that holds a value of bits x
  auto wrap = [](int x) { return x & 8 ? 8 : x & 5 ? 4 : x & 2 ? 1 : 0; };
  // a block's value goes to the send it was given to (block_ret; a break's is the send's own, block_brk): a builtin's result
  // gets what its class says (another method is refused); a method's return value goes to the result of every send of its
  // name, of its aliases, of a send by name and of a `&:name` block
  std::map<const mrb::Irep *, int> block_ret, block_brk;
  std::set<const mrb::Irep *> lambdas;  // the bodies a LAMBDA makes: their value goes to a call the taint does not see
  int any_ret = 0;                      // the union of method_ret
  int method_objects = -1, set_used = -1;  // (found when asked: the program names method objects; Set)
  std::map<const mrb::Irep *, const mrb::Irep *> block_creator;
  std::map<std::string, int> method_ret;
  // a name -> the bodies that send it or load its Symbol (a `&:name` block, a send by name), found when a method of the
  // name first returns a tainted value
  std::map<std::string, std::set<const mrb::Irep *>> senders;
  auto senders_of = [&](const std::string &name) -> const std::set<const mrb::Irep *> & {
    const auto known = senders.find(name);
    if (known != senders.end()) return known->second;
    std::set<const mrb::Irep *> &found = senders[name];
    for (const mrb::Irep *b : all) {
      if (std::find(b->syms.begin(), b->syms.end(), name) == b->syms.end()) continue;
      for (const mrb::Insn &in : insns_of(b)) {
        if (!(is_send(in.op) || in.op == mrb::OP_LOADSYM) || in.args.size() < 2 || sym_at(*b, in.args[1], in.pc) != name) continue;
        found.insert(b);
        break;
      }
    }
    return found;
  };
  auto names_symbol = [&](std::initializer_list<const char *> names) {
    for (const mrb::Irep *b : all)
      for (const char *n : names)
        if (std::find(b->syms.begin(), b->syms.end(), n) != b->syms.end()) return true;
    return false;
  };
  // A Hash's default block (`Hash.new { |h, k| ... }`) takes the key of any lookup: once a tainted value is an argument of
  // a builtin (arg_escaped), the block of every `new` has tainted parameters.
  bool arg_escaped = false;
  auto escapes = [&] {
    if (arg_escaped) return;
    arg_escaped = true;
    if (names_symbol({"default_proc=", "default_proc"})) ok = false;
    for (const mrb::Irep *s2 : senders_of("new")) touch(s2);
  };
  // A builtin that compares its argument with other values (include?, a Hash lookup, sort) sends ==, eql?, <=> and the
  // like to them with it: once a tainted value is such an argument (or an item of a container compared with others, when
  // the program defines to_str), the first parameter of each program method of those names is tainted.
  bool arg_compared = false;
  auto compared = [&] {
    if (arg_compared) return;
    arg_compared = true;
    for (const char *cmp : {"==", "!=", "eql?", "equal?", "<=>", "===", "=~", "coerce", "<", "<=", ">", ">="}) {
      const auto defs = sh.methods_named.find(cmp);
      if (defs == sh.methods_named.end()) continue;
      for (int id : defs->second) {
        const mrb::Irep *body = sh.methods.at(static_cast<std::size_t>(id));
        Params bp;
        if (body == nullptr || !body_params(*body, bp) || bp.rest != 0 || bp.post != 0 || bp.len() < 1) ok = false;
        else add_entry(body, 1, 15);
      }
    }
  };
  int to_str_defined = -1;
  auto has_to_str = [&] {
    if (to_str_defined < 0) to_str_defined = sh.methods_named.count("to_str") != 0 || sh.defined.count("to_str") != 0;
    return to_str_defined != 0;
  };
  // whether the program may hold a Proc or a Method in a value (a lambda, a `&blk` parameter, the methods that make one):
  // `value[x]` calls it then
  int procs = -1;
  auto procs_possible = [&] {
    if (procs >= 0) return procs != 0;
    procs = names_symbol({"proc", "lambda", "Proc", "to_proc", "method", "instance_method", "public_method", "curry",
                          "default_proc", "Method", "UnboundMethod"}) ? 1 : 0;
    for (const mrb::Irep *b : all) {
      if (procs != 0) break;
      for (const mrb::Insn &in : insns_of(b))
        if (in.op == mrb::OP_LAMBDA || (in.op == mrb::OP_ENTER && !in.args.empty() && (in.args[0] & 1) != 0)) procs = 1;
    }
    return procs != 0;
  };
  // the bodies with a `super`: its value is the value of a method of the body's name
  std::set<const mrb::Irep *> super_bodies;
  bool super_known = false;  // (found when a method first returns a tainted value)
  auto method_of = [&](const mrb::Irep *m) -> const mrb::Irep * {
    auto is_method = [&](const mrb::Irep *x) { return std::find(sh.methods.begin(), sh.methods.end(), x) != sh.methods.end(); };
    for (int up = 0; m != nullptr && !is_method(m) && up < 64; ++up) {
      const auto cr = sh.creator.find(m);
      m = cr == sh.creator.end() ? nullptr : cr->second;
    }
    return m != nullptr && is_method(m) ? m : nullptr;
  };
  // the method body m, named mname, returns a value of these bits
  auto returns_tainted = [&](const mrb::Irep *m, const std::string &mname, int bits) {
    std::vector<std::string> names{mname};
    const auto id = sh.method_ids.find(m);
    if (id != sh.method_ids.end()) {
      for (const auto &[alias, ids] : sh.methods_named)
        if (alias != mname && std::find(ids.begin(), ids.end(), id->second) != ids.end()) names.push_back(alias);
    }
    bool grew = false;
    for (const std::string &name : names) {
      // (a builtin sends these on its own: a conversion, an iteration)
      static const std::set<std::string> implicit = {"to_ary", "to_a", "to_hash", "to_h", "to_proc", "to_str", "coerce", "call",
                                                     "each"};
      if (op_names.count(name) != 0 || implicit.count(name) != 0) ok = false;
      if ((name == "to_s" || name == "to_str") && !senders_of("String").empty()) ok = false;  // (String(x) gives it)
      int &r = method_ret[name];
      if ((r | bits) == r) continue;
      r |= bits;
      grew = true;
      for (const mrb::Irep *s2 : senders_of(name)) touch(s2);
    }
    if (!grew) return;
    any_ret |= bits;
    if (!super_known) {
      super_known = true;
      for (const mrb::Irep *sb : all)
        for (const mrb::Insn &in : insns_of(sb))
          if (in.op == mrb::OP_SUPER) super_bodies.insert(sb);
    }
    for (const mrb::Irep *s2 : super_bodies) touch(s2);
    for (const char *by_name : {"send", "__send__", "public_send"})
      for (const mrb::Irep *s2 : senders_of(by_name)) touch(s2);
    // (a Method object's call is not followed)
    if (method_objects < 0) method_objects = names_symbol({"method", "instance_method", "public_method", "to_proc"}) ? 1 : 0;
    if (method_objects != 0) ok = false;
  };
  auto taint_params = [&](const mrb::Irep *body, int bits) {
    Params bp;
    if (!body_params(*body, bp) || bp.rest != 0 || bp.kd != 0) return false;
    for (long r = 1; r <= bp.len(); ++r) add_entry(body, static_cast<std::uint32_t>(r), bits);
    return true;
  };
  while (ok && !queue.empty()) {
    const mrb::Irep *b = queue.back();
    queue.pop_back();
    queue_set.erase(b);
    const std::vector<mrb::Insn> &ins = insns_of(b);
    const bool method_body = std::find(sh.methods.begin(), sh.methods.end(), b) != sh.methods.end();
    std::map<std::size_t, std::size_t> at_pc;  // pc -> index
    for (std::size_t i = 0; i < ins.size(); ++i) at_pc[ins[i].pc] = i;
    std::set<std::size_t> handlers;
    for (const mrb::Catch &h : b->catches) handlers.insert(h.target);
    std::set<std::size_t> landings;  // the jump targets (found when an index asks)
    bool landings_known = false;
    // whether the register reg holds an Integer, a Symbol or a String literal before instruction at: no Range, so an index
    // by it gives an item and no part of the container
    auto scalar_index = [&](std::size_t at, std::uint32_t reg) {
      if (!landings_known) landings = landing_pcs(*b, ins), landings_known = true;
      for (std::size_t j = at; j-- > 0 && at - j <= 8;) {
        if (landings.count(ins[j + 1].pc) != 0 || handlers.count(ins[j + 1].pc) != 0) return false;
        const mrb::Insn &w = ins[j];
        if (w.args.empty() || w.args[0] != reg) continue;
        switch (w.op) {
          case mrb::OP_LOADI8: case mrb::OP_LOADINEG: case mrb::OP_LOADI__1: case mrb::OP_LOADI_0: case mrb::OP_LOADI_1:
          case mrb::OP_LOADI_2: case mrb::OP_LOADI_3: case mrb::OP_LOADI_4: case mrb::OP_LOADI_5: case mrb::OP_LOADI_6:
          case mrb::OP_LOADI_7: case mrb::OP_LOADI16: case mrb::OP_LOADI32: case mrb::OP_LOADSYM: case mrb::OP_STRING:
          case mrb::OP_FSTRING: case mrb::OP_ADDI: case mrb::OP_SUBI:
            return true;
          default:
            return false;
        }
      }
      return false;
    };
    const State by_block = upvar_set[b];  // the taint this body's blocks gave its locals (a growth runs the body again)
    std::vector<State> in_state(ins.size() + 1);
    if (!ins.empty()) in_state[0] = entry[b];
    State everything = entry[b];
    bool changed = true;
    for (int pass = 0; ok && changed && pass < 64; ++pass) {
      changed = false;
      for (std::size_t i = 0; ok && i < ins.size(); ++i) {
        const mrb::Insn &in = ins[i];
        if (handlers.count(in.pc) != 0) changed = merge(in_state[i], everything) || changed;
        State st = in_state[i];
        auto t = [&](std::uint32_t r) {
          const auto it = st.find(r);
          const auto up = by_block.find(r);  // (a block may have written the local at any point)
          return (it == st.end() ? 0 : it->second) | (up == by_block.end() ? 0 : up->second);
        };
        bool falls = true;
        auto jump = [&](std::size_t pc) {
          const auto j = at_pc.find(pc);
          if (j == at_pc.end()) {
            ok = false;
            return;
          }
          changed = merge(in_state[j->second], st) || changed;
        };
        if (in.args.empty()) {  // (an instruction an EXT widens has its operands in the same order)
          if (in.op == mrb::OP_RETURN || in.op == mrb::OP_RETNIL || in.op == mrb::OP_RETSELF || in.op == mrb::OP_RETTRUE ||
              in.op == mrb::OP_RETFALSE || in.op == mrb::OP_STOP)
            falls = false;
        } else {
          const std::uint32_t a = in.args[0];
          auto set = [&](std::uint32_t r, int bits) {
            if (bits) st[r] = bits;
            else st.erase(r);
          };
          // the program's methods of the name take R[a+1] .. R[a+n] as their parameters
          auto pass_args = [&](const std::string &name, std::uint32_t a0, unsigned n) {
            const auto defs = sh.methods_named.find(name == "new" ? "initialize" : name);
            if (defs == sh.methods_named.end()) return;
            for (int id : defs->second) {
              const mrb::Irep *body = sh.methods.at(static_cast<std::size_t>(id));
              Params bp;
              // (with a rest or a required parameter after the optional ones the arguments are not the first registers)
              if (body == nullptr || !body_params(*body, bp) || bp.rest != 0 || bp.post != 0 || bp.kd != 0 || bp.kdict ||
                  bp.len() < static_cast<long>(n)) {
                ok = false;
                return;
              }
              for (std::uint32_t r = a0 + 1; r <= a0 + n; ++r)
                if (t(r)) add_entry(body, r - a0, t(r) | 1);
            }
          };
          switch (in.op) {
            case mrb::OP_NOP: case mrb::OP_DEBUG: case mrb::OP_ENTER:
              break;
            case mrb::OP_MOVE:
              set(a, t(in.args[1]));
              break;
            case mrb::OP_LOADL: case mrb::OP_LOADI8: case mrb::OP_LOADINEG: case mrb::OP_LOADI__1: case mrb::OP_LOADI_0:
            case mrb::OP_LOADI_1: case mrb::OP_LOADI_2: case mrb::OP_LOADI_3: case mrb::OP_LOADI_4: case mrb::OP_LOADI_5:
            case mrb::OP_LOADI_6: case mrb::OP_LOADI_7: case mrb::OP_LOADI16: case mrb::OP_LOADI32: case mrb::OP_LOADSYM:
            case mrb::OP_LOADNIL: case mrb::OP_LOADSELF: case mrb::OP_LOADTRUE: case mrb::OP_LOADFALSE: case mrb::OP_GETGV:
            case mrb::OP_GETSV: case mrb::OP_GETIV: case mrb::OP_GETCV: case mrb::OP_STRING: case mrb::OP_FSTRING:
            case mrb::OP_METHOD: case mrb::OP_EXCEPT: case mrb::OP_OCLASS:
            case mrb::OP_TCLASS: case mrb::OP_INTERN: case mrb::OP_SYMBOL: case mrb::OP_KEY_P: case mrb::OP_KARG:
            case mrb::OP_BLKPUSH: case mrb::OP_ADDI: case mrb::OP_SUBI:
              set(a, 0);
              break;
            case mrb::OP_EQ: case mrb::OP_LT: case mrb::OP_LE: case mrb::OP_GT: case mrb::OP_GE: case mrb::OP_DIV: {
              const char *op = in.op == mrb::OP_EQ ? "==" : in.op == mrb::OP_LT ? "<" : in.op == mrb::OP_LE ? "<="
                               : in.op == mrb::OP_GT ? ">" : in.op == mrb::OP_GE ? ">=" : "/";
              if ((t(a) | t(a + 1)) != 0 && core_defs.count(op) != 0) ok = false;
              if (t(a + 1)) pass_args(op, a, 1);  // (a program's operator takes the operand)
              if ((t(a) | t(a + 1)) != 0 && has_to_str()) compared();
              set(a, 0);
              break;
            }
            case mrb::OP_RANGE_INC: case mrb::OP_RANGE_EXC:  // (a Range would hold them)
              if (t(a) | t(a + 1)) ok = false;
              set(a, 0);
              break;
            case mrb::OP_ARGARY:  // (a zsuper passes the parameters on)
              for (const auto &[r, bits] : st) ok = ok && bits == 0;
              set(a, 0);
              break;
            case mrb::OP_LAMBDA: case mrb::OP_BLOCK: {
              const mrb::Irep *child = &child_at(*b, in.args[1], in.pc);
              const int given = block_ret[child] | block_brk[child];
              if (in.op == mrb::OP_LAMBDA) {
                lambdas.insert(child);
                if (given) ok = false;
              } else if (given) {
                // the send that takes the block looks at its value: one must follow
                bool taken = false;
                for (std::size_t j = i + 1; j < ins.size() && j - i <= 64 && !taken; ++j) {
                  const mrb::Insn &sd = ins[j];
                  taken = (sd.op == mrb::OP_SENDB || sd.op == mrb::OP_SSENDB) && sd.args.size() > 2 &&
                          block_reg(sd.args[0], sd.args[2] & 15, sd.args[2] >> 4) == a;
                }
                if (!taken) ok = false;
              }
              set(a, 0);
              break;
            }
            case mrb::OP_GETCONST: case mrb::OP_GETMCNST:
              set(a, sym_at(*b, in.args[1], in.pc) == cname ? 1 : 0);
              break;
            case mrb::OP_GETUPVAR: {
              const State &outer = any[upvar_body(sh, *b, in.args[2])];
              const auto it = outer.find(in.args[1]);
              set(a, it == outer.end() ? 0 : it->second);
              break;
            }
            case mrb::OP_SETUPVAR:
              if (t(a)) {
                const mrb::Irep *outer = upvar_body(sh, *b, in.args[2]);
                int &u = any[outer][in.args[1]];
                if ((u | t(a)) != u) {
                  u |= t(a);
                  upvar_set[outer][in.args[1]] |= t(a);
                  add_entry(outer, in.args[1], t(a));  // (an outer body's local: tainted from its entry on)
                }
                if ((upvar_set[outer][in.args[1]] | t(a)) != upvar_set[outer][in.args[1]]) {
                  upvar_set[outer][in.args[1]] |= t(a);
                  touch(outer);
                }
              }
              break;
            case mrb::OP_JMP: case mrb::OP_JMPUW:
              jump(jump_target(in, s16(in.args.at(0))));
              falls = false;
              break;
            case mrb::OP_JMPIF: case mrb::OP_JMPNOT: case mrb::OP_JMPNIL:
              jump(jump_target(in, s16(in.args.at(1))));
              break;
            case mrb::OP_RETURN: case mrb::OP_RETURN_BLK: case mrb::OP_BREAK:
              if (t(a)) {
                if (method_body || in.op == mrb::OP_RETURN_BLK) {
                  // the method the value leaves: this body, or for a block's `return` the one that made the block
                  const mrb::Irep *m = method_of(b);
                  const auto mn = m == nullptr ? sh.method_names.end() : sh.method_names.find(m);
                  if (mn == sh.method_names.end()) ok = false;
                  else returns_tainted(m, mn->second, t(a));
                } else {
                  // a block's value (the send it was given to takes it: see the SEND case), or the program's own
                  const auto cr = sh.creator.find(b);
                  if (cr == sh.creator.end() && b != sh.root) ok = false;  // (a class body's value, a body nothing is known of)
                  int &r = in.op == mrb::OP_BREAK ? block_brk[b] : block_ret[b];
                  if ((r | t(a)) != r) {
                    r |= t(a);
                    if (lambdas.count(b) != 0) ok = false;
                    if (cr != sh.creator.end()) touch(cr->second);
                    if (block_creator.count(b) != 0) touch(block_creator[b]);
                  }
                }
              }
              falls = false;
              break;
            case mrb::OP_ADD: case mrb::OP_SUB: case mrb::OP_MUL: {
              const char *op = in.op == mrb::OP_ADD ? "+" : in.op == mrb::OP_SUB ? "-" : "*";
              if ((t(a) | t(a + 1)) != 0 && core_defs.count(op) != 0) ok = false;
              if (t(a + 1)) pass_args(op, a, 1);
              if (in.op == mrb::OP_SUB && (t(a) | t(a + 1)) != 0) compared();  // (a difference compares the items)
              set(a, (t(a) | t(a + 1)) & 13);  // (of two containers: one of the items of both)
              break;
            }
            case mrb::OP_STRCAT:
              if (t(a) & 2) ok = false;
              set(a, 0);
              break;
            case mrb::OP_GETIDX: case mrb::OP_GETIDX0: {
              // (GETIDX0 a b: R[a] = R[b][0])
              const int recv = in.op == mrb::OP_GETIDX0 ? t(in.args[1]) : t(a), idx = in.op == mrb::OP_GETIDX0 ? 0 : t(a + 1);
              if ((recv | idx) != 0 && core_defs.count("[]") != 0) ok = false;
              const int c = recv & 13;
              if (idx != 0) {
                // (a Proc's [] calls it with the index; a program's [] takes it; a Hash's default block too)
                if (c == 0 && procs_possible()) ok = false;
                pass_args("[]", a, 1);
                if (c == 0 || (c & 8) != 0) escapes();  // (a container made here from tainted values has no default block)
                compared();  // (a Hash's keys are compared with the index)
              }
              // an item; a Range gives a part of the container (an element's index is a new String)
              int r = 0;
              if (c != 0) r = in.op == mrb::OP_GETIDX0 || scalar_index(i, a + 1) ? item_of(c) : (item_of(c) | c);
              if (idx != 0) r |= idx | 8;  // (a default block may give the key back)
              set(a, r);
              break;
            }
            case mrb::OP_SETIDX:  // (a key is kept as much as a value)
              if (t(a) & 2 || t(a + 1) || t(a + 2)) ok = false;
              break;
            case mrb::OP_ARRAY: case mrb::OP_ARRAY2: case mrb::OP_ARYPUSH: {
              // a literal Array: flat when what it is given are elements, deep when one of them is a container
              std::uint32_t lo = a, n = in.args[1];
              int bits = 0;
              if (in.op == mrb::OP_ARRAY2) lo = in.args[1], n = in.args[2];
              else if (in.op == mrb::OP_ARYPUSH) lo = a + 1, bits = t(a) & 13;
              for (std::uint32_t r = lo; r < lo + n; ++r) bits |= wrap(t(r));
              set(a, bits);
              break;
            }
            case mrb::OP_ARYCAT: {  // (a splat: the items of R[a+1], an Array of pairs when it is a Hash)
              const int x = t(a + 1);
              set(a, (t(a) & 13) | (x & 13) | (x & 2 ? 1 : 0) | (hash && (x & 1) ? 4 : 0));
              break;
            }
            case mrb::OP_HASH: case mrb::OP_HASHADD: case mrb::OP_HASHCAT: {
              // a Hash that holds a tainted value is never the flat kind: its `first` and its iterations give pairs
              int bits = in.op == mrb::OP_HASH ? 0 : t(a) & 13;
              if (in.op == mrb::OP_HASHCAT) {
                bits |= t(a + 1) & 13;
              } else {
                const std::uint32_t lo = in.op == mrb::OP_HASH ? a : a + 1;
                for (std::uint32_t r = lo; r < lo + 2 * in.args[1]; ++r) bits |= wrap(t(r));
              }
              set(a, bits != 0 ? (bits | 4) & ~1 : 0);
              break;
            }
            case mrb::OP_BLKCALL: case mrb::OP_SUPER: {
              const std::uint32_t n = in.op == mrb::OP_BLKCALL ? in.args[1] : (in.args[1] & 15) + 2 * (in.args[1] >> 4) + 1;
              for (std::uint32_t r = a; r <= a + n; ++r) ok = ok && t(r) == 0;
              int result = 0;
              if (in.op == mrb::OP_SUPER) {
                const mrb::Irep *m = method_of(b);
                const auto mn = m == nullptr ? sh.method_names.end() : sh.method_names.find(m);
                if (mn != sh.method_names.end() && method_ret.count(mn->second) != 0) result = method_ret[mn->second];
                else if (mn == sh.method_names.end() && any_ret != 0) ok = false;
              }
              set(a, result);
              break;
            }
            case mrb::OP_SEND: case mrb::OP_SEND0: case mrb::OP_SENDB: case mrb::OP_SSEND: case mrb::OP_SSEND0:
            case mrb::OP_SSENDB: {
              const bool self_send = in.op == mrb::OP_SSEND || in.op == mrb::OP_SSEND0 || in.op == mrb::OP_SSENDB;
              const bool has_blk = in.op == mrb::OP_SENDB || in.op == mrb::OP_SSENDB;
              const unsigned nk = (in.op == mrb::OP_SEND0 || in.op == mrb::OP_SSEND0) ? 0 : in.args[2];
              const unsigned n = nk & 15, k = nk >> 4;
              const std::string name = sym_at(*b, in.args[1], in.pc);
              const int recv = self_send ? 0 : t(a);
              int argbits = 0;
              const std::uint32_t last = (n == 15 ? a + 1 : a + n) + (k == 15 ? 1 : 2 * k);
              for (std::uint32_t r = a + 1; r <= last; ++r) argbits |= t(r);
              const std::uint32_t br = block_reg(a, n, k);
              int result = method_ret.count(name) != 0 ? method_ret[name] : 0;
              if (name == "send" || name == "__send__" || name == "public_send") result |= any_ret;  // (any method by name)
              const bool program_named =
                  sh.methods_named.count(name) != 0 || sh.native_names.count(name) != 0 || sh.defined.count(name) != 0;
              const int c = recv & 13;
              // the block: a literal one's body, or the name of a `&:name` one
              const mrb::Irep *blk = has_blk ? block_body(b, i, br) : nullptr;
              std::string blk_sym;
              if (has_blk && blk == nullptr && i > 0 && ins[i - 1].op == mrb::OP_LOADSYM && ins[i - 1].args[0] == br)
                blk_sym = sym_at(*b, ins[i - 1].args[1], ins[i - 1].pc);
              const bool sym_new = e_new.count(blk_sym) != 0 || e_self.count(blk_sym) != 0;  // (a String's method for an element)
              int ret = 0;  // what the block gives the method
              if (blk != nullptr) {
                block_creator[blk] = b;
                ret = block_ret[blk];
                result |= block_brk[blk];  // (a break's value is the send's)
                // a builtin's block for certain: the receiver is a tainted container or a literal Array or Hash
                bool literal = c != 0;
                for (std::size_t j = i; !literal && j-- > 0 && i - j <= 16;) {
                  if (ins[j].args.empty() || ins[j].args[0] != a) continue;
                  literal = ins[j].op == mrb::OP_ARRAY || ins[j].op == mrb::OP_ARRAY2 || ins[j].op == mrb::OP_HASH;
                  break;
                }
                const bool builtin = !self_send && (literal || !program_named);
                if (ret != 0 && !builtin) ok = false;
                // (a builtin that changes its receiver keeps the value there)
                if (ret != 0 && !name.empty() && (name.back() == '!' || name == "fill" || name == "update")) ok = false;
              } else if (!blk_sym.empty() && method_ret.count(blk_sym) != 0) {
                ret = method_ret[blk_sym];  // (the program's method of the name, sent to what the builtin yields)
                if (ret != 0 && (self_send || program_named)) ok = false;
              }
              if (recv != 0 && core_defs.count(name) != 0) ok = false;
              if (recv & 2) {
                if (e_self.count(name) != 0) {
                  result |= 2;
                  if (blk != nullptr) ok = ok && taint_params(blk, recv);  // (then: the block takes the receiver)
                  else if (has_blk && !sym_new) ok = false;
                } else if (e_new.count(name) != 0) {
                  if (has_blk) result |= 2;  // (each_char, scan and the like give the receiver back)
                } else if ((recv & 13) != 0 && c_class.count(name) != 0 && !program_named) {
                  // (a container's method that no String has: a value that is an element after all raises)
                } else {
                  ok = false;
                }
              }
              if (c != 0 && container_compares.count(name) != 0) {
                // The items are compared with each other or with the argument: the constant's own are Strings (and
                // immediates), but another container may hold an object of the program too, and an argument may be one
                // (`[obj, CONST[0]].sort`, `CONST.any?(obj)`): its ==, <=> or === takes an element then.
                // So only the constant itself, read right before the send, with no argument or a literal one, is left alone.
                std::size_t j = i;
                bool own = !hash && recv == 1 && n <= 1;
                if (own && n == 1) {
                  own = j > 0 && ins[j - 1].args.size() >= 1 && ins[j - 1].args[0] == a + 1 &&
                        (ins[j - 1].op == mrb::OP_STRING || ins[j - 1].op == mrb::OP_LOADSYM || ins[j - 1].op == mrb::OP_LOADNIL);
                  --j;
                }
                own = own && j > 0 && ins[j - 1].args.size() >= 2 && ins[j - 1].args[0] == a &&
                      (ins[j - 1].op == mrb::OP_GETCONST || ins[j - 1].op == mrb::OP_GETMCNST) &&
                      sym_at(*b, ins[j - 1].args[1], ins[j - 1].pc) == cname;
                if (own) {
                  if (!landings_known) landings = landing_pcs(*b, ins), landings_known = true;
                  for (std::size_t k = j; k <= i && own; ++k)
                    own = landings.count(ins[k].pc) == 0 && handlers.count(ins[k].pc) == 0;
                }
                if (!own || has_to_str()) compared();
              }
              if (c != 0) {
                const auto known = c_class.find(name);
                if (known == c_class.end()) {
                  // (a String's method that no container has raises on one; a holder may be anything)
                  if ((recv & 8) != 0 || e_only.count(name) == 0 || program_named) ok = false;
                } else {
                  const int cls = known->second;
                  const bool arrayish = !hash && c == 1;  // a flat Array for certain: an item is an element, never a pair
                  const int item = item_of(c);
                  if (has_blk) {
                    if (blk != nullptr) {
                      // the block's parameters: an item; a pair or a part of the container where it may be one
                      int pb = !arrayish ? (item | c | 1) : cls == kNest ? 3 : cls == kThen ? 1 : 2;
                      if (cls == kAny) pb |= ret;  // (inject's accumulator)
                      ok = ok && taint_params(blk, pb);
                    } else if (!sym_new || core_defs.count(blk_sym) != 0) {
                      ok = false;
                    } else {
                      // what the method of the name gives for an item
                      const bool raises = e_only.count(blk_sym) != 0 && sh.methods_named.count(blk_sym) == 0 &&
                                          sh.native_names.count(blk_sym) == 0 && sh.defined.count(blk_sym) == 0;
                      ret |= e_self.count(blk_sym) != 0 ? item : raises || arrayish ? 0 : 15;
                    }
                  }
                  if (!has_blk && (enum_blockless.count(name) != 0 || ((name == "index" || name == "find_index") && n == 0))) {
                    result |= c | 4;  // (an Enumerator)
                  } else {
                    switch (cls) {
                      case kP:
                        break;
                      case kItem:
                        if (name == "[]") result |= n == 1 && scalar_index(i, a + 1) ? item : n == 1 || n == 15 ? (item | c) : c;
                        else if (name == "slice") result |= n == 1 || n == 15 ? (item | c) : c;
                        else result |= item | ret;  // (fetch's block gives the value for a missing key)
                        break;
                      case kEnumItem:
                        result |= arrayish ? (n == 0 ? 2 : 3) : (item | c | 1 | (n != 0 ? 4 : 0));
                        break;
                      case kSame:
                        result |= c;
                        if (name == "merge" && ret != 0) result |= (wrap(ret) | 4) & ~1;  // (the block's value for a key of both)
                        break;
                      case kEnumSame:
                        result |= arrayish ? c : (c | 4);
                        break;
                      case kNest:
                        result |= c | 4 | (wrap(ret) & 8);
                        break;
                      case kAny:
                        result |= name == "sum" && arrayish ? (ret & 13) : (item | c | ret);
                        break;
                      case kMap:
                        result |= wrap(ret);
                        break;
                      case kHashMap:
                        if (has_blk) result |= ret != 0 ? (wrap(ret) | 4) & ~1 : 0;
                        else result |= c | (hash ? 0 : 4);
                        break;
                      case kThen:
                        result |= ret;
                        break;
                    }
                  }
                }
              } else if ((recv & 2) != 0 && e_self.count(name) != 0) {
                result |= ret;  // (then's block on an element)
              } else if (recv == 0 && ret != 0) {
                result |= ret | 4 | (wrap(ret) & 8);  // (a builtin of another receiver: the block's value, or what holds it)
              }
              if (argbits != 0) {
                static const std::set<std::string> compares = {"==", "!=", "===", "<=", ">="};
                const bool writes = !name.empty() && (name.back() == '!' || (name.back() == '=' && compares.count(name) == 0));
                if (name == "merge" && recv == 0 && set_used < 0) set_used = names_symbol({"Set", "to_set"}) ? 1 : 0;
                if (buffer_reads.count(name) != 0)
                  for (std::uint32_t r = a + 2; r <= last; ++r) ok = ok && t(r) == 0;
                if (n == 15 || k != 0 || writes || arg_unsafe.count(name) != 0 || sh.native_names.count(name) != 0 ||
                    (name == "[]" && c == 0 && procs_possible()) || (name == "merge" && recv == 0 && set_used != 0)) {
                  ok = false;
                } else if (name == "===" && !(i > 0 && !ins[i - 1].args.empty() && ins[i - 1].args[0] == a &&
                                                (ins[i - 1].op == mrb::OP_STRING || ins[i - 1].op == mrb::OP_FSTRING ||
                                                 ins[i - 1].op == mrb::OP_LOADSYM || ins[i - 1].op == mrb::OP_RANGE_INC ||
                                                 ins[i - 1].op == mrb::OP_RANGE_EXC))) {
                  ok = false;  // (a Proc's === runs it)
                } else if (sh.methods_named.count(name == "new" ? "initialize" : name) != 0) {
                  pass_args(name, a, n);
                } else if (name != "new" && sh.defined.count(name) != 0) {
                  ok = false;  // (a method the program defines in a way that gives no body here)
                }
                if (name == "!=") pass_args("==", a, n);
                if (no_lookup.count(name) == 0) escapes();
                if (no_compare.count(name) == 0) compared();
                // a builtin may yield an argument to its block
                if (blk != nullptr) ok = ok && taint_params(blk, 15);
                else if (has_blk && !sym_new) ok = false;
                result |= argbits | 8;  // (a builtin may give an argument back, or an object that holds it)
              }
              if (has_blk && t(br)) ok = false;
              if (has_blk && name == "new" && arg_escaped) {  // (a Hash's default block)
                if (blk != nullptr) ok = ok && taint_params(blk, 15);
                else ok = false;
              }
              set(a, result);
              break;
            }
            default:
              // any other instruction that reads a tainted register refuses; one that writes R[a] is not known here, so
              // its taint stays
              for (std::size_t j = 0; ok && j < in.args.size(); ++j)
                if (register_operand(in, j) && t(in.args[j])) ok = false;
              break;
          }
          if (ok && t(a) && (in.op == mrb::OP_SETIV || in.op == mrb::OP_SETGV || in.op == mrb::OP_SETCV ||
                             in.op == mrb::OP_SETCONST || in.op == mrb::OP_SETMCNST || in.op == mrb::OP_SETSV))
            ok = false;
        }
        merge(everything, st);
        if (merge(any[b], st)) {
          // (the blocks that read this body's locals see the new taint)
          for (const auto &[blk, creator] : sh.creator)
            if (creator == b) touch(blk);
        }
        if (falls && i + 1 < ins.size()) changed = merge(in_state[i + 1], st) || changed;
      }
    }
    if (changed) ok = false;  // (the passes did not settle)
  }
  sh.strings_kept[memo_key] = ok;
  return ok;
}

// After a call that passes a block (SENDB, SSENDB): a break out of the block makes the call return its value, to dst, and
// the code goes on after the call. Any other pending exit passes through this frame as in emit_unwind_check.
void emit_block_site(Ctx &c, const std::string &dst, std::size_t next_pc, const std::string &call = "") {
  // mrbbc_block_site (or call, which ends with it): 1 for the break it took, -2 for another pending exit, which the unwind
  // exit takes
  const std::string s = c.fresh(), b = c.fresh(), p = c.fresh();
  IrText outer;
  std::swap(c.body, outer);
  c.line("(let " + s + " int " + (call.empty() ? "(call int &\"mrbbc_block_site\" " + dst + " $\"frame\")" : call) + ")");
  c.line("(let " + b + " bool (eq int " + s + " (const int 1)))");
  c.line("(if " + b + " (then (goto " + (c.target ? c.target(next_pc) : lbl(next_pc)) + ")))");
  c.line("(let " + p + " bool (eq int " + s + " (const int -2)))");
  emit_unwind_exit(c, p);
  c.last_site = c.body.str();
  std::swap(c.body, outer);
  c.body << c.last_site;
}
// text without the block site it ends with: the caller emits one that every path reaches
std::string without_last_site(const Ctx &c, const std::string &text) {
  const std::string &l = c.last_site;
  const bool ends = !l.empty() && text.size() >= l.size() && text.compare(text.size() - l.size(), l.size(), l) == 0;
  return ends ? text.substr(0, text.size() - l.size()) : text;
}

// The call of a native method (its id, from the lookup) after the program's branches: mrbbc_native_user_call. A call with
// keyword arguments (k pairs, or a `**h` splat) passes their hash as one more positional argument (argv[argc+1], where
// emit_kwargs put it; mrbbc_native_user_call_kw counts it when the flag kw says the call gave keywords): what mruby's C API
// gives a function whose mrb_get_args format has no ':' (the hash is the last argument, as check_arity counts it too).
void emit_native_call(Ctx &c, const std::string &id, const std::string &ret, const std::string &argv, const std::string &blk,
                      const std::string &argc, const std::string &kw, unsigned k) {
  // (a splat whose last Hash ruby2_keywords flagged gives keywords with no pair at the site: kw is that flag then)
  const bool may_kw = k != 0 || kw.compare(0, 1, "%") == 0;
  const std::string call =
      !may_kw ? "(eval (call void &\"mrbbc_native_user_call\" " + id + " " + ret + " " + argv + " " + blk + " " + argc + "))"
             : "(eval (call void &\"mrbbc_native_user_call_kw\" " + id + " " + ret + " " + argv + " " + blk + " " + argc + " " +
                   kw + "))";
  if (!g_module_mode) {
    // (no method found: the runtime ignores the id, so the call is left out)
    const std::string found = c.fresh();
    c.line("(let " + found + " bool (le.s int (const int 0) " + id + "))");
    c.line("(if " + found + " (then " + call + "))");
    return;
  }
  // a module: the runtime's dispatch runs only a number outside the module's own (another module's method, or a native
  // one), as the branches before this ran the module's own; a number below 0 (none found) it ignores
  const std::string below = c.fresh(), inside = c.fresh();
  c.line("(let " + below + " bool (lt.s int " + id + " (const int " + num(g_method_base) + ")))");
  c.line("(if " + below + " (then " + call + "))");
  c.line("(let " + inside + " bool (lt.s int " + id + " (const int " + num(method_end(c.sh)) + ")))");
  c.line("(if " + inside + " (then) (else " + call + "))");
}

// R[a] = R[a].new(R[a+1] .. R[a+n]) for a class: the instance is made (mrbbc_alloc, which raises for another receiver), its
// initialize runs with the arguments (mrbbc_find_init: none when the class has no initialize, and then no argument is
// allowed), and the instance is the value.
// blk: the register of a block given to new (`Klass.new(args) { ... }`), passed to initialize; empty for none. With one, the
// receiver must be a program class or Set (mrbbc_new_blk_check): another builtin class's new would drop the block.
bool method_cannot_unwind(Shared &sh, int m);
void emit_new_alloc(Ctx &c, Shared &sh, unsigned a, unsigned n, unsigned k, const std::string &tag, const std::string &blk);
void emit_new(Ctx &c, Shared &sh, unsigned a, unsigned n, unsigned k, const std::string &tag, const std::string &blk) {
  // the new of a class whose initialize is a simple one (esc_new_fast) runs without the call, and otherwise as below; a new
  // with a block always calls initialize
  const bool fast = blk.empty() && esc_new_fast(c, a, n, k);
  emit_new_alloc(c, sh, a, n, k, tag, blk);
  if (fast) c.line("))");
}

void emit_new_alloc(Ctx &c, Shared &sh, unsigned a, unsigned n, unsigned k, const std::string &tag, const std::string &blk) {
  const auto initializers = sh.methods_named.find("initialize");
  const bool share = g_shared_dispatch && blk.empty() && c.new_kind < 0 && initializers != sh.methods_named.end() &&
                     initializers->second.size() > 1;
  auto call_init = [&](const std::string &argv, const std::string &argc, const std::string &kw, const std::string &ret) {
    if (share) {
      sh.shared_init = true;
      sh.user_call_kw = true;
      // its result is the unwind flag (as mrbbc_find_and_call_nb's NB_UNWIND), so no call of mrbbc_unwinding follows
      const std::string call = "(call int &\"mrbbc_shared_init\" " + ret + " " + argv + " " + argc + " " + kw + ")";
      if (c.kind == Kind::Main && !c.sh.top_return) {
        c.line("(eval " + call + ")");
      } else {
        const std::string r = c.fresh(), p = c.fresh();
        c.line("(let " + r + " int " + call + ")");
        c.line("(let " + p + " bool (ne int " + r + " (const int 0)))");
        emit_unwind_exit(c, p);
      }
      return;
    } else {
      const std::string id = c.fresh();
      if (c.new_m >= 0) {
        // the class is proved (recv_direct_prepare): its initialize is the one method of the name, with no lookup
        c.line("(let " + id + " int (const int " + num(c.new_m) + "))");
        g_direct_sites.insert({&c.irep, c.new_pc});
      } else {
        c.line("(let " + id + " int (call int &\"mrbbc_find_init\" " + argv + " " + argc + " " + kw + "))");
      }
      const std::string block = blk.empty() ? nil_block(c, "newnil" + tag) : blk;
      std::set<int> only_init;
      const std::set<int> *only = nullptr;
      if (c.new_m >= 0 && !g_module_mode) {
        only_init.insert(c.new_m);
        only = &only_init;
      }
      const bool shared = emit_method_branches(c, sh, "initialize", id, ret, argv, block, argc, kw, nullptr, "", nullptr, only);
      if (sh.native_names.count("initialize") != 0 && !shared && !(c.new_m >= 0 && !g_module_mode))
        emit_native_call(c, id, ret, argv, block, argc, kw, k);
    }
    if (!(c.new_m >= 0 && blk.empty() && !g_module_mode && method_cannot_unwind(sh, c.new_m)))
      emit_unwind_check(c);
  };
  if (!blk.empty()) c.line("(eval (call void &\"mrbbc_new_blk_check\" " + c.reg(a) + " " + blk + "))");
  if (n == 15) {
    // new with a splat (`Klass.new(x, *args)`: the arguments are the Array in R[a+1]): the instance is in a slot of its own,
    // and the argument vector is the instance then the elements (mrbbc_splat_argv), passed to initialize as a call's. The
    // builtin classes whose new the lowering runs with a fixed count are refused (mrbbc_alloc_splat).
    const std::string obj = "newobj" + tag;
    c.add_slot(obj, kV());
    c.line("(eval (call void &\"mrbbc_alloc_splat\" $\"" + obj + "\" " + c.reg(a) + "))");
    const CallArgs ca = emit_call_args(c, "newargv" + tag, "$\"" + obj + "\"", a, n, k, false, true);
    call_init(ca.argv, ca.argc, ca.kw, c.reg(a));
    c.line("(copy " + vsize() + " " + c.reg(a) + " $\"" + obj + "\")");
    return;
  }
  // Without keywords the instance goes to R[a] and R[a] .. R[a+n] is the argument vector, as a call's (emit_call_args's
  // in_place); initialize's value goes to the slot "newret", which every such new of the function shares.
  const bool in_place = k == 0;
  if (in_place && std::none_of(c.slots.begin(), c.slots.end(), [](const auto &s) { return s.first == "newret"; }))
    c.add_slot("newret", kV());
  const std::string argv = in_place ? "newret" : "newargv" + tag;
  if (!in_place) c.add_slot(argv, kV() * argv_slots(n, k));
  // the instance made in the slot argv names, then the vector: R[a] .. R[a+n] (in place) or the slot's copy of them
  auto alloc_args = [&]() {
    c.line("(eval (call void &\"mrbbc_alloc\" $\"" + argv + "\" " + c.reg(a) + "))");
    if (in_place) {
      c.line("(copy " + vsize() + " " + c.reg(a) + " $\"" + argv + "\")");
      return c.reg(a);
    }
    emit_args(c, argv, a, n);
    return "$\"" + argv + "\"";
  };
  auto finish = [&]() {
    if (!in_place) c.line("(copy " + vsize() + " " + c.reg(a) + " $\"" + argv + "\")");
  };
  // with a shared initialize, one call makes the value of any class (mrbbc_new_site) and answers the unwind flag
  if (share && in_place) {
    sh.shared_init = sh.new_site = sh.user_call_kw = true;
    const std::string call = "(call int &\"mrbbc_new_site\" " + c.reg(a) + " $\"newret\" (const long " + num(n) + "))";
    if (c.kind == Kind::Main && !c.sh.top_return) {
      c.line("(eval " + call + ")");
    } else {
      const std::string r = c.fresh(), p = c.fresh();
      c.line("(let " + r + " int " + call + ")");
      c.line("(let " + p + " bool (ne int " + r + " (const int 0)))");
      emit_unwind_exit(c, p);
    }
    return;
  }
  // Statically proved builtin new (Class.new, Hash.new(default), Array.new): bypass mrbbc_new_kind and mrbbc_find_init.
  if (blk.empty() && k == 0 && c.new_kind > 0) {
    if (c.new_kind == 1 && n <= 1) {
      c.line("(eval (call void &\"mrbbc_class_new\" " + c.reg(a) + " " + c.reg(a) + " (const long " + num(n) + ") " +
             c.reg(n == 1 ? a + 1 : a) + "))");
      g_direct_sites.insert({&c.irep, c.new_pc});
      return;
    }
    if (c.new_kind == 2 && n == 1) {
      c.line("(eval (call void &\"mrbbc_hash_new_dflt\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + "))");
      g_direct_sites.insert({&c.irep, c.new_pc});
      return;
    }
    if (c.new_kind == 3 && n <= 2) {
      c.line("(eval (call void &\"mrbbc_array_new\" " + c.reg(a) + " (const long " + num(n) + ") " +
             c.reg(n >= 1 ? a + 1 : a) + " " + c.reg(n == 2 ? a + 2 : a) + "))");
      g_direct_sites.insert({&c.irep, c.new_pc});
      return;
    }
  }
  // Statically proved plain program class with no initialize (0 args): only allocate.
  if (blk.empty() && k == 0 && n == 0 && c.new_no_init) {
    alloc_args();
    finish();
    g_direct_sites.insert({&c.irep, c.new_pc});
    return;
  }
  // Class.new(superclass) (or Class.new): a new anonymous class (mrbbc_class_new); any other receiver takes the path below.
  // Skipped when recv_direct_prepare proved the receiver is not one of mrbbc_new_kind's special builtin classes (new_kind == 0).
  if (k == 0 && n <= 2 && c.new_kind != 0) {
    // mrbbc_new_kind: 1 for Class.new, 2 for Hash.new(default) (one argument), 3 for Array.new (up to two arguments: the
    // size and the value, or an Array to copy), 0 for any other receiver
    const std::string isc = c.fresh();
    c.line("(let " + isc + " int (call int &\"mrbbc_new_kind\" " + c.reg(a) + " (const long " + num(n) + ")))");
    const std::string iscb = c.fresh();
    c.line("(let " + iscb + " bool (eq int " + isc + " (const int 1)))");
    c.line("(if " + iscb + " (then");
    c.line("(eval (call void &\"mrbbc_class_new\" " + c.reg(a) + " " + c.reg(a) + " (const long " + num(n) + ") " +
           c.reg(n == 1 ? a + 1 : a) + "))");
    c.line(") (else");
    const std::string isab = c.fresh();
    c.line("(let " + isab + " bool (eq int " + isc + " (const int 3)))");
    c.line("(if " + isab + " (then");
    c.line("(eval (call void &\"mrbbc_array_new\" " + c.reg(a) + " (const long " + num(n) + ") " + c.reg(n >= 1 ? a + 1 : a) + " " +
           c.reg(n == 2 ? a + 2 : a) + "))");
    c.line(") (else");
    const std::string ishb = c.fresh();
    if (n == 1) {
      c.line("(let " + ishb + " bool (eq int " + isc + " (const int 2)))");
      c.line("(if " + ishb + " (then");
      c.line("(eval (call void &\"mrbbc_hash_new_dflt\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + "))");
      c.line(") (else");
    }
    const std::string vec = alloc_args();
    const std::string kw0 = kw_flag(c, k, a + n + 1);
    call_init(vec, "(const long " + num(n) + ")", kw0, in_place ? "$\"newret\"" : c.reg(a));
    finish();
    if (n == 1) c.line("))");
    c.line("))");
    c.line("))");
    return;
  }
  const std::string vec = alloc_args();
  if (k != 0) emit_kwargs(c, argv, n, a + n + 1, k);
  const std::string kw = kw_flag(c, k, a + n + 1);
  call_init(vec, "(const long " + num(n) + ")", kw, in_place ? "$\"newret\"" : c.reg(a));
  finish();
}

// The operators as words, for the __super__ and __core__ names (the same table as core_word's in mrbrt.c)
const std::vector<std::pair<const char *, const char *>> kCoreOperators = {
    {"[]", "op_aref"}, {"[]=", "op_aset"}, {"<<", "op_lshift"}, {"+", "op_plus"}, {"-", "op_minus"}, {"*", "op_times"},
    {"&", "op_and"}, {"|", "op_or"}, {"==", "op_eq"}, {"!=", "op_neq"}, {"===", "op_eqq"}, {"<=>", "op_cmp"}, {"=~", "op_match"},
    {"<", "op_lt"}, {"<=", "op_le"}, {">", "op_gt"}, {">=", "op_ge"}, {"%", "op_mod"}, {"**", "op_pow"}};
// A call of __core__NAME (the __super__NAME methods of closed_world_prelude.rb): the runtime's own method NAME, whatever methods of
// the name the program defines. While the call is lowered the program has no method of the name, by a def or by a run-time
// definition; the call is no builtin call a later definition would have to reach, so it leaves sh.shadow as it was.
bool g_in_core_call = false;
struct CoreCall {
  Ctx &c;
  Shared &sh;
  std::string name;
  bool on, was_defined = false, was_native = false, was_top = false, was_shadow = false, dyn_names = false, alias_dyn = false;
  int dm_id = -1, dyn_reader = -1, dyn_writer = -1;
  decltype(Shared::dm_names) dm_names;
  std::vector<int> named;
  static constexpr const char *kPrefix = "__core__";
  CoreCall(Ctx &ctx, Shared &shared, const std::string &full, const std::string &recv)
      : c(ctx), sh(shared), name(full), on(full.rfind(kPrefix, 0) == 0) {
    if (!on) return;
    g_in_core_call = true;
    name = full.substr(std::strlen(kPrefix));
    for (const auto &op : kCoreOperators)
      if (name == op.second) name = op.first;
    was_defined = sh.defined.erase(name) != 0;
    was_native = sh.native_names.erase(name) != 0;
    was_top = sh.top.erase(name) != 0;
    was_shadow = sh.shadow.count(name) != 0;
    named.swap(sh.methods_named[name]);
    dm_names.swap(sh.dm_names);
    dyn_names = std::exchange(sh.dyn_names, false);
    alias_dyn = std::exchange(sh.singleton_alias_dyn, false);
    dm_id = std::exchange(sh.dm_id, -1);
    dyn_reader = std::exchange(sh.dyn_reader, -1);
    dyn_writer = std::exchange(sh.dyn_writer, -1);
    c.line("(eval (call void &\"mrbbc_core_enter\" " + recv + " " + sym_cstr(sh, name) + "))");
  }
  CoreCall(const CoreCall &) = delete;
  CoreCall &operator=(const CoreCall &) = delete;
  ~CoreCall() {
    if (!on) return;
    g_in_core_call = false;
    c.line("(eval (call void &\"mrbbc_core_leave\"))");
    if (was_defined) sh.defined.insert(name);
    if (was_native) sh.native_names.insert(name);
    if (was_top) sh.top.insert(name);
    if (!was_shadow) sh.shadow.erase(name);
    if (named.empty()) sh.methods_named.erase(name);
    else sh.methods_named[name].swap(named);
    dm_names.swap(sh.dm_names);
    sh.dyn_names = dyn_names;
    sh.singleton_alias_dyn = alias_dyn;
    sh.dm_id = dm_id;
    sh.dyn_reader = dyn_reader;
    sh.dyn_writer = dyn_writer;
  }
};

// The __super__ method of a core method's name, or "" when the program (closed_world_prelude.rb) has none
std::string core_super_name(const Shared &sh, const std::string &name) {
  std::string word = name;
  for (const auto &op : kCoreOperators)
    if (name == op.first) word = op.second;
  word = "__super__" + word;
  return sh.defined.count(word) != 0 ? word : std::string();
}

// An alias of a core method the program does not define, and a method that calls super, may reach the __super__ method of the name
// (closed_world_prelude.rb): both are listed as aliases of it, so a call of the name has its body among the ones it may run.
void core_super_aliases(Shared &sh) {
  const auto aliases = sh.aliases;
  std::set<std::pair<std::string, std::string>> added;
  for (const auto &al : aliases) added.insert({al.first, core_super_name(sh, al.second)});
  const std::function<bool(const mrb::Irep &)> has_super = [&](const mrb::Irep &irep) {
    for (const mrb::Insn &in : decode_lowered(irep))
      if (in.op == mrb::OP_SUPER) return true;
    for (const mrb::Irep &child : irep.reps)
      if (has_super(child)) return true;
    return false;
  };
  for (const mrb::Irep *body : sh.methods) {
    if (body == nullptr) continue;
    const auto named = sh.method_names.find(body);
    if (named == sh.method_names.end()) continue;
    const std::string target = core_super_name(sh, named->second);
    if (!target.empty() && added.count({named->second, target}) == 0 && has_super(*body)) added.insert({named->second, target});
  }
  for (const auto &al : aliases)
    if (al.second == "block_given?") sh.block_given_names.insert(al.first);
  for (const auto &al : added)
    if (!al.second.empty()) sh.aliases.push_back(al);
}

// How a call of a method finds it. kDirect is an explicit receiver's call: a top-level method is private, so the call is
// refused or raises. kSend is send and __send__: any method of the receiver, a top-level one included. kPublic is public_send:
// a top-level method is a NoMethodError (private).
// kSelf is a plain call whose receiver is provably self (self_receiver): it is a direct call, but a private method is found too.
enum class SendMode { kDirect, kSend, kPublic, kSelf };

// The methods of the send family (send, __send__, public_send): the call's first argument is the name of the method.
bool send_family(const std::string &name, SendMode &mode) {
  if (name == "send" || name == "__send__") mode = SendMode::kSend;
  else if (name == "public_send") mode = SendMode::kPublic;
  else return false;
  return true;
}

// The operands of the instance_variable_* and const_get builtins (the codes of the runtime's mrbbc_ivar_dyn, enum
// mrbbc_ivar_op).
constexpr int kIvarGet = 0, kIvarSet = 1, kIvarDefined = 2;

bool unknown_const_value(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t idx,
                         std::uint32_t reg, int depth = 0);

// Whether every value a local variable register R[reg] of irep is ever given is an unknown constant's (unknown_const_value):
// each instruction that names R[reg] first is a MOVE whose source is one at that point, there is at least one, R[reg] is no
// parameter (above those OP_ENTER takes, and the block's register), and no block below irep assigns an outer variable
// (SETUPVAR). `zs = Zlib::Inflate.new(-15); data = zs.inflate(data)` in optcarrot's zip_extract is that shape. (A read
// before the assignment would be nil; its send refuses at run time too, rather than NoMethodError.)
bool unknown_const_local(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::uint32_t reg,
                         int depth) {
  if (reg == 0 || insns.empty()) return false;
  if (insns[0].op == mrb::OP_ENTER && insns[0].ext == 0 && !insns[0].args.empty()) {
    const std::uint32_t aspec = insns[0].args[0];
    const std::uint32_t params = ((aspec >> 18) & 0x1f) + ((aspec >> 13) & 0x1f) + ((aspec >> 12) & 0x1) +
                                 ((aspec >> 7) & 0x1f) + ((aspec >> 2) & 0x1f) + ((aspec >> 1) & 0x1);
    if (reg <= params + 1) return false;
  }
  for (const mrb::Irep &child : irep.reps) {
    if (subtree_has(child, [](const mrb::Insn &i) { return i.op == mrb::OP_SETUPVAR; })) return false;
  }
  bool any = false;
  for (std::size_t i = 0; i < insns.size(); ++i) {
    const mrb::Insn &w = insns[i];
    if (ext_prefix(w) || w.args.empty() || w.args[0] != reg) continue;
    if (w.op != mrb::OP_MOVE || w.args.size() < 2 || w.args[1] == reg) return false;
    if (!unknown_const_value(sh, irep, insns, i, w.args[1], depth + 1)) return false;
    any = true;
  }
  return any;
}

// The constants each body may read from the program, for const_may_be_program (Ruby's lookup: the lexical crefs innermost
// first, then the ancestors of the innermost, then Object). A definition's full name is its body's cref and the name; one
// whose place the scan does not know (`A::B = x`, a `class A::B` in a class body, a singleton class body) is "?".
std::set<std::size_t> landing_pcs(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns);
void static_const_prepare_hook(Shared &sh, const mrb::Irep &root);
void const_scope_prepare(Shared &sh, const mrb::Irep &root) {
  auto full_scope = [&](const mrb::Irep &irep) {
    const auto lx = sh.lexical.find(&irep);
    std::string scope = lx == sh.lexical.end() ? std::string() : lx->second;
    std::string out;
    for (char ch : scope) {
      if (ch == '|') out += "::";
      else out += ch;
    }
    return out;
  };
  // the instruction before insns[i] that last wrote R[reg] in straight-line code, or insns.size()
  auto writer = [](const std::vector<mrb::Insn> &insns, std::size_t i, std::uint32_t reg) {
    for (std::size_t j = before(insns, i); j < insns.size(); j = before(insns, j)) {
      const mrb::Insn &w = insns[j];
      if (is_jump_op(w.op)) return insns.size();
      if (w.args.empty() || w.args[0] != reg) continue;
      return j;
    }
    return insns.size();
  };
  auto const_last = [&](const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t w) -> std::string {
    if (w >= insns.size() || (insns[w].op != mrb::OP_GETCONST && insns[w].op != mrb::OP_GETMCNST)) return std::string();
    return sym_at(irep, insns[w].args.at(1), insns[w].pc);
  };
  std::function<void(const mrb::Irep &)> walk = [&](const mrb::Irep &irep) {
    const std::vector<mrb::Insn> &insns = decode_lowered(irep);
    const std::string scope = full_scope(irep);
    const bool sclass = scope.find("<<") != std::string::npos;
    for (std::size_t i = 0; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      if (in.op == mrb::OP_CLASS || in.op == mrb::OP_MODULE) {
        const std::string name = sym_at(irep, in.args.at(1), in.pc);
        // the base R[a]: nil is the cref; at the top level a constant path names the class (its body's scope is "A|B")
        std::size_t b = writer(insns, i, in.args[0]);
        while (b < insns.size() && insns[b].op == mrb::OP_GETMCNST && insns[b].args[0] == in.args[0]) b = writer(insns, b, in.args[0]);
        std::string full = "?";
        if (!sclass && b < insns.size() && insns[b].op == mrb::OP_LOADNIL) full = scope.empty() ? name : scope + "::" + name;
        else if (!sclass && scope.empty() && b < insns.size() && insns[b].op == mrb::OP_GETCONST) {
          for (std::size_t e = i + 1; e < insns.size(); ++e) {
            if (insns[e].op != mrb::OP_EXEC || insns[e].args[0] != in.args[0]) continue;
            full = full_scope(irep.reps.at(insns[e].args[1]));
            break;
          }
        }
        sh.const_defs[name].insert(full);
        sh.def_site[{&irep, in.pc}] = full;
        ++sh.def_count[full];
        if (in.op == mrb::OP_CLASS) {
          // the superclass R[a+1]: none, a constant, or an anonymous class (Struct.new, Class.new, Data.define), which has no
          // constants of the program's
          const std::size_t w = writer(insns, i, in.args[0] + 1);
          const std::string sup = const_last(irep, insns, w);
          Shared::ClassDecl cd;
          cd.irep = &irep;
          cd.full = full;
          cd.at = i;
          cd.sup_at = w;
          if (w < insns.size() && insns[w].op == mrb::OP_GETCONST) cd.sup_state = 1, cd.sup = sup;
          else if (w < insns.size() && insns[w].op == mrb::OP_LOADNIL) cd.sup_state = 0;
          else if (sup.empty() && w < insns.size() && (insns[w].op == mrb::OP_SEND || insns[w].op == mrb::OP_SENDB)) cd.sup_state = 2;
          else cd.sup_state = 3;
          if (full != "?") sh.class_decls.push_back(cd);
          if (!sup.empty()) sh.ancestor_names.insert(sup);
          else if (w < insns.size() && insns[w].op == mrb::OP_LOADNIL) {
          } else if (w < insns.size() && (insns[w].op == mrb::OP_SEND || insns[w].op == mrb::OP_SENDB) &&
                     (sym_at(irep, insns[w].args.at(1), insns[w].pc) == "new" ||
                      sym_at(irep, insns[w].args.at(1), insns[w].pc) == "define")) {
            const std::string recv = const_last(irep, insns, writer(insns, w, insns[w].args[0]));
            if (recv != "Struct" && recv != "Class" && recv != "Data") sh.ancestors_unknown = true;
          } else {
            sh.ancestors_unknown = true;
          }
        }
      } else if (in.op == mrb::OP_SETCONST) {
        const std::string name = sym_at(irep, in.args.at(1), in.pc);
        const std::string full = (sclass && !g_closed_consts) ? std::string("?") : scope.empty() ? name : scope + "::" + name;
        sh.def_nonclass.insert(full);
        sh.const_defs[name].insert(full);
        sh.def_site[{&irep, in.pc}] = full;
        ++sh.def_count[full];
      } else if (in.op == mrb::OP_SETMCNST) {
        sh.const_defs[sym_at(irep, in.args.at(1), in.pc)].insert("?");
        sh.def_site[{&irep, in.pc}] = "?";
      } else if (is_send(in.op)) {
        const std::string call = sym_at(irep, in.args.at(1), in.pc);
        // a send of a name known only at run time may be an include, an extend or a prepend (`mod.send(method, module)`:
        // concurrent-ruby's ReInclude): the module facts that assume every include is seen are off
        if (call == "send" || call == "__send__" || call == "public_send") {
          std::string lit;
          const bool zero_args = in.op == mrb::OP_SEND0 || in.op == mrb::OP_SSEND0;
          const unsigned sn = zero_args ? 0 : (in.args.at(2) & 0x0fu);
          if (!sh.static_mixins && (sn == 15 || (sn >= 1 && !literal_name(irep, insns, i, in.args[0] + 1, lit)))) sh.inc_unknown = true;
        }
        if (call != "include" && call != "prepend") continue;
        const bool zero = in.op == mrb::OP_SEND0 || in.op == mrb::OP_SSEND0;
        const unsigned n = zero ? 0 : (in.args.at(2) & 0x0fu), k = zero ? 0 : (in.args.at(2) >> 4);
        if (call == "prepend" || sclass || (in.op != mrb::OP_SSEND && in.op != mrb::OP_SSEND0) || n == 15 || k != 0) sh.inc_unknown = true;
        else {
          Shared::IncDecl id;
          id.irep = &irep;
          id.cls = scope.empty() ? std::string("Object") : scope;
          for (unsigned m = 1; m <= n; ++m) {
            const std::size_t aw = writer(insns, i, in.args[0] + m);
            id.args.push_back(aw < insns.size() && insns[aw].op == mrb::OP_GETCONST ? const_last(irep, insns, aw) : std::string());
          }
          sh.inc_decls.push_back(id);
        }
        if (n == 15 || k != 0) {
          sh.ancestors_unknown = true;
          continue;
        }
        for (unsigned m = 1; m <= n; ++m) {
          const std::string arg = const_last(irep, insns, writer(insns, i, in.args[0] + m));
          if (arg.empty()) sh.ancestors_unknown = true;
          else sh.ancestor_names.insert(arg);
        }
      }
    }
    for (const mrb::Irep &child : irep.reps) walk(child);
  };
  walk(root);
  // an ancestor named by a constant the program assigns (`M2 = M; include M2`, `B = A; class K < B`): the module or class
  // it names is not the one its last name does, so the ancestor check by name cannot see it
  for (const std::string &a : sh.ancestor_names) {
    for (const std::string &full : sh.def_nonclass) {
      const std::size_t p = full.rfind("::");
      if ((p == std::string::npos ? full : full.substr(p + 2)) == a) sh.ancestors_unknown = true;
    }
  }
  static_const_prepare_hook(sh, root);
}

// Whether a GETCONST of `name` in `irep` may read a constant of the program (const_scope_prepare): one defined in a lexical
// cref of the body or at the top level, one whose place is not known, or one defined in a class or module that may be an
// ancestor. A name the program defines only elsewhere (LCF::File, read as File outside module LCF) is the core's.
// `top_only`: a `::name` read (Object's constant).
bool const_may_be_program(const Shared &sh, const mrb::Irep &irep, const std::string &name, bool top_only = false) {
  // a module's code runs with other modules' constants this lowering does not see
  if (g_module_mode) return sh.const_names.count(name) != 0;
  const auto d = sh.const_defs.find(name);
  if (d == sh.const_defs.end()) return false;
  const auto lx = sh.lexical.find(&irep);
  const std::string scope = lx == sh.lexical.end() ? std::string() : lx->second;
  if (!top_only && scope.find("<<") != std::string::npos) return true;
  // the crefs, innermost last: "A::B|C" is A, then the one class A::B::C
  std::set<std::string> crefs;
  if (!top_only) {
    std::string cref;
    std::size_t at = 0;
    while (at < scope.size()) {
      std::size_t sep = scope.find("::", at);
      if (sep == std::string::npos) sep = scope.size();
      std::string seg = scope.substr(at, sep - at);
      for (std::size_t bar = seg.find('|'); bar != std::string::npos; bar = seg.find('|')) seg.replace(bar, 1, "::");
      cref = cref.empty() ? seg : cref + "::" + seg;
      crefs.insert(cref);
      at = sep + 2;
    }
  }
  for (const std::string &full : d->second) {
    if (full == "?") return true;
    const std::string base = full.size() > name.size() + 2 ? full.substr(0, full.size() - name.size() - 2) : std::string();
    if (base.empty() || base == "Object") return true;
    if (top_only) continue;
    if (crefs.count(base) != 0 || sh.ancestors_unknown) return true;
    const std::size_t p = base.rfind("::");
    if (sh.ancestor_names.count(p == std::string::npos ? base : base.substr(p + 2)) != 0) return true;
  }
  return false;
}

// STATIC_CONST (LowerOptions::static_const): where the constant a GETCONST of `name` in `irep` reads comes from, by the
// program's whole definitions (const_scope_prepare). Ruby's order is the lexical crefs innermost first, then the ancestors of
// the innermost cref, then Object.
//  - Lexical: a cref defines it, at the sites const_scope_prepare found; no place the scan does not know defines the name.
//  - Top: no cref does, no ancestor can, and the program defines it at the top level.
//  - Native: the program never defines the name; the core's or a gem's.
//  - Ancestor: an ancestor of a cref may define it (a superclass or an included module of the program), or one is not known.
//  - Dynamic: a definition's place is not known ("?"), or the read is in a `class << x` body.
//  - Lenient: defined elsewhere only; the runtime may read it by its last name (mrbbc_getconst), which can change.
enum class CKind { Native, Lexical, Top, Ancestor, Dynamic, Lenient };
struct CRes {
  CKind kind = CKind::Dynamic;
  std::string def;  // the full name of the defining constant, for Lexical and Top
};
const char *const kCKindNames[] = {"native", "lexical", "top", "ancestor", "dynamic", "lenient"};

CRes const_resolve(const Shared &sh, const mrb::Irep &irep, const std::string &name) {
  CRes r;
  if (g_module_mode) return r;
  const auto lx = sh.lexical.find(&irep);
  const std::string scope = lx == sh.lexical.end() ? std::string() : lx->second;
  if (!g_closed_consts && scope.find("<<") != std::string::npos) return r;
  const auto d = sh.const_defs.find(name);
  if (d == sh.const_defs.end()) {
    r.kind = CKind::Native;
    return r;
  }
  if (d->second.count("?") != 0) return r;
  // the crefs, outermost first: "A::B|C" is A, then the one class A::B::C
  std::vector<std::string> crefs;
  {
    std::string cref;
    std::size_t at = 0;
    while (at < scope.size()) {
      std::size_t sep = scope.find("::", at);
      if (sep == std::string::npos) sep = scope.size();
      std::string seg = scope.substr(at, sep - at);
      for (std::size_t bar = seg.find('|'); bar != std::string::npos; bar = seg.find('|')) seg.replace(bar, 1, "::");
      cref = cref.empty() ? seg : cref + "::" + seg;
      crefs.push_back(cref);
      at = sep + 2;
    }
  }
  for (std::size_t i = crefs.size(); i-- > 0;) {
    const std::string full = crefs[i] + "::" + name;
    if (d->second.count(full) != 0) {
      r.kind = CKind::Lexical;
      r.def = full;
      return r;
    }
  }
  bool anc = sh.ancestors_unknown;
  bool top = false;
  for (const std::string &full : d->second) {
    const std::string base = full.size() > name.size() + 2 ? full.substr(0, full.size() - name.size() - 2) : std::string();
    if (base.empty() || base == "Object") {
      top = true;
      continue;
    }
    const std::size_t p = base.rfind("::");
    if (sh.ancestor_names.count(p == std::string::npos ? base : base.substr(p + 2)) != 0) anc = true;
  }
  if (anc) r.kind = CKind::Ancestor;
  else if (top) {
    r.kind = CKind::Top;
    r.def = name;
  } else r.kind = CKind::Lenient;
  return r;
}

// The definition a read of `name` in `irep` finds through the ancestors of its innermost cref (CKind::Ancestor), or "" and why.
std::string closed_ancestor_def(const Shared &sh, const mrb::Irep &irep, const std::string &name, std::string &why) {
  // the first definition of the name along the innermost cref's ancestors: its includes (the last first) and superclasses,
  // then Object's, which the program's declarations give whole (the world is closed: an include has run by any read)
  const auto lx = sh.lexical.find(&irep);
  const std::string scope = lx == sh.lexical.end() ? std::string() : lx->second;
  std::string cref;
  {
    std::string acc;
    std::size_t at = 0;
    while (at < scope.size()) {
      std::size_t sep = scope.find("::", at);
      if (sep == std::string::npos) sep = scope.size();
      std::string seg = scope.substr(at, sep - at);
      for (std::size_t bar = seg.find('|'); bar != std::string::npos; bar = seg.find('|')) seg.replace(bar, 1, "::");
      acc = acc.empty() ? seg : acc + "::" + seg;
      at = sep + 2;
    }
    cref = acc;
  }
  const auto defs = sh.const_defs.find(name);
  if (sh.inc_unknown || defs == sh.const_defs.end()) {
    why = "stays a lookup: ancestors not known";
    return std::string();
  }
  bool failed = false;
  int budget = 256;
  std::function<std::string(const std::string &)> scan = [&](const std::string &node) -> std::string {
    if (--budget < 0) {
      failed = true;
      return std::string();
    }
    const std::string full = node == "Object" ? name : node + "::" + name;
    if (defs->second.count(full) != 0) return full;
    const auto inc = sh.incs_of.find(node);
    if (inc != sh.incs_of.end()) {
      for (std::size_t k = inc->second.size(); k-- > 0;) {
        if (inc->second[k] == "?") {
          failed = true;
          return std::string();
        }
        const std::string got = scan(inc->second[k]);
        if (failed || !got.empty()) return got;
      }
    }
    return std::string();
  };
  std::string node = cref.empty() ? std::string("Object") : cref;
  for (int hops = 0; hops < 64 && !failed; ++hops) {
    const std::string got = scan(node);
    if (!got.empty()) return got;
    if (failed || node == "Object") break;
    const auto sup = sh.super_of.find(node);
    if (sup != sh.super_of.end() && sup->second == "?") failed = true;
    else node = (sup == sh.super_of.end() || sup->second.empty()) ? std::string("Object") : sup->second;
  }
  why = failed ? "stays a lookup: ancestors not known" : "stays a lookup: not in the ancestors";
  return std::string();
}

// STATIC_CONST: the constant `A::B` (a GETMCNST at insns[i]) reads when the program proves its receiver is the class of a constant
// it defines only by CLASS or MODULE (so the class never changes), through the GETCONST or the GETMCNST just before: the full
// name of B's definition, else "". A name some site defines at a place not known ("?") is not read so.
std::string mcnst_static_def(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns,
                             const std::set<std::size_t> &landing, std::size_t i, int depth = 0) {
  if (depth > 8 || g_module_mode || sh.private_constants || i == 0 || insns[i].op != mrb::OP_GETMCNST) return std::string();
  const std::size_t pi = (insns[i].ext != 0 && i > 1) ? i - 2 : i - 1;  // (an EXT prefix is an instruction of its own)
  const mrb::Insn &in = insns[i], &prev = insns[pi];
  if (prev.args.empty() || prev.args[0] != in.args[0] || landing.count(in.pc) != 0 || (pi + 1 != i && landing.count(insns[i - 1].pc) != 0))
    return std::string();
  const std::string name = sym_at(irep, in.args.at(1), in.pc);
  const auto d = sh.const_defs.find(name);
  if (d == sh.const_defs.end() || d->second.count("?") != 0) return std::string();
  std::string recv;
  if (prev.op == mrb::OP_GETCONST) {
    const std::string rname = sym_at(irep, prev.args.at(1), prev.pc);
    const CRes r = const_resolve(sh, irep, rname);
    if (r.kind == CKind::Lexical || r.kind == CKind::Top) recv = r.def;
    else if (g_closed_consts && r.kind == CKind::Ancestor) {
      std::string why;
      recv = closed_ancestor_def(sh, irep, rname, why);
    } else return std::string();
  } else if (prev.op == mrb::OP_GETMCNST) {
    recv = mcnst_static_def(sh, irep, insns, landing, pi, depth + 1);
  }
  if (recv.empty() || sh.def_count.count(recv) == 0 || sh.def_nonclass.count(recv) != 0) return std::string();
  const std::string target = recv + "::" + name;
  return d->second.count(target) != 0 ? target : std::string();
}

// --static-const-report: the GETCONST sites by kind, printed to stderr when the lowering ends
struct ConstCensus {
  std::map<std::string, int> sites;                              // kind -> GETCONST sites
  std::map<std::string, std::set<std::string>> keys;             // kind -> distinct (scope, name)
  std::map<std::string, std::map<std::string, int>> names;       // kind -> name -> sites
  std::set<std::string> defs;                                    // the constants a Lexical or Top read resolves to
  std::map<std::string, std::map<std::string, int>> closed_names;  // --closed-consts: the names of each read that stays a lookup
  std::map<std::string, int> closed_out;                          // --closed-consts: the reads by outcome
  std::set<int> slots_set;                                       // the slots some emitted site writes
  std::string extra;  // the facts the report adds (copied at the first site: the Shared is gone by the report)
  ~ConstCensus() {
    if (!g_const_census_on) return;
    int total = 0;
    for (const auto &[k, n] : sites) total += n;
    std::fprintf(stderr, "static-const census: %d GETCONST sites\n", total);
    for (const auto &[k, n] : sites)
      std::fprintf(stderr, "  %-9s %6d sites  %5zu distinct (scope,name)  %4zu distinct names\n", k.c_str(), n, keys[k].size(), names[k].size());
    std::fprintf(stderr, "  slots for lexical/top definitions: %zu\n", defs.size());
    for (const char *k : {"ancestor", "dynamic", "lenient"}) {
      std::vector<std::pair<int, std::string>> v;
      for (const auto &[nm, n] : names[k]) v.push_back({-n, nm});
      std::sort(v.begin(), v.end());
      std::fprintf(stderr, "  %s names:", k);
      for (std::size_t i = 0; i < v.size() && i < 25; ++i) std::fprintf(stderr, " %s(%d)", v[i].second.c_str(), -v[i].first);
      std::fprintf(stderr, "\n");
    }
    for (const auto &[why, n] : closed_out) std::fprintf(stderr, "  closed: %6d  %s\n", n, why.c_str());
    for (const auto &[why, nm] : closed_names) {
      std::vector<std::pair<int, std::string>> v;
      for (const auto &[name, n] : nm) v.push_back({-n, name});
      std::sort(v.begin(), v.end());
      std::fprintf(stderr, "  %s:", why.c_str());
      for (std::size_t i = 0; i < v.size() && i < 30; ++i) std::fprintf(stderr, " %s(%d)", v[i].second.c_str(), -v[i].first);
      std::fprintf(stderr, "\n");
    }
    std::fprintf(stderr, "  slots written by an emitted site: %zu\n", slots_set.size());
    std::fputs(extra.c_str(), stderr);
  }
} g_const_census;

// STATIC_CONST: a slot (mrbbc_getconst_ds) for each constant the Lexical and Top reads of the program's bodies resolve to, in the
// order they are first read. Off for a program that can change a constant other than by a CLASS, MODULE, SETCONST or SETMCNST
// site, or hand a lookup to a hook (const_missing). An eval of a String is no such change: it raises (mrbbc_eval_string) or is
// the program's or the host's own method (MV::JS.eval).
// the slot of constant `def`, made at its first use (-1: none: the list --static-const-only names does not have it, or the slots are full)
int cslot_make(Shared &sh, const std::string &def) {
  const auto it = sh.cslot_id.find(def);
  if (it != sh.cslot_id.end()) return it->second;
  if (!g_static_const_only.empty() && g_static_const_only.count(def) == 0) return -1;
  if (const_dynamic(sh, def)) return -1;
  const int id = static_cast<int>(sh.cslot_id.size());
  if (id > 0xfffe) return -1;  // (a lit run's op holds 16 bits)
  sh.cslot_id[def] = id;
  return id;
}

void static_const_prepare(Shared &sh, const mrb::Irep &root) {
  sh.cslot_id.clear();
  if (!g_static_const || g_module_mode || g_strip_symtab || !word_layout()) return;
  for (const char *hook : {"const_missing", "remove_const", "const_set"}) {
    if (sh.defined.count(hook) != 0 || sh.in_class.count(hook) != 0 || sh.top.count(hook) != 0) {
      std::fprintf(stderr, "static_const: off (the program defines %s)\n", hook);
      return;
    }
  }
  std::vector<const mrb::Irep *> todo{&root};
  // private_constant makes `A::B` raise where the lexical read of B does not: A::B stays a lookup then
  for (std::size_t q = 0; q < todo.size(); ++q) {
    const mrb::Irep *irep = todo[q];
    for (const mrb::Insn &in : decode_lowered(*irep)) {
      if (is_send(in.op) && sym_at(*irep, in.args.at(1), in.pc) == "private_constant")
        sh.private_constants = true;
    }
    for (const mrb::Irep &child : irep->reps) todo.push_back(&child);
  }
  todo.assign(1, &root);
  while (!todo.empty()) {
    const mrb::Irep *irep = todo.back();
    todo.pop_back();
    if (sh.pruned.count(irep) != 0) continue;
    const std::vector<mrb::Insn> &insns = decode_lowered(*irep);
    std::set<std::size_t> landing;
    bool have_landing = false;
    for (std::size_t i = 0; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      if (in.op == mrb::OP_GETMCNST) {
        if (!have_landing) landing = landing_pcs(*irep, insns), have_landing = true;
        const std::string def = mcnst_static_def(sh, *irep, insns, landing, i);
        if (!def.empty()) cslot_make(sh, def);
      } else if (in.op == mrb::OP_GETCONST) {
        const std::string name = sym_at(*irep, in.args.at(1), in.pc);
        const CRes r = const_resolve(sh, *irep, name);
        if (r.kind == CKind::Lexical || r.kind == CKind::Top) cslot_make(sh, r.def);
      } else if (const std::string call = const_rebind(*irep, insns, i); !call.empty()) {
        sh.cslot_id.clear();
        std::fprintf(stderr, "static_const: off (the program calls %s)\n", call.c_str());
        return;
      }
    }
    for (const mrb::Irep &child : irep->reps) todo.push_back(&child);
  }
  if (!g_static_const_list.empty()) {
    if (std::FILE *f = std::fopen(g_static_const_list.c_str(), "w")) {
      std::vector<const std::string *> by_id(sh.cslot_id.size());
      for (const auto &[def, id] : sh.cslot_id) by_id[static_cast<std::size_t>(id)] = &def;
      for (std::size_t i = 0; i < by_id.size(); ++i) std::fprintf(f, "%zu %s\n", i, by_id[i]->c_str());
      std::fclose(f);
    }
  }
}

// --closed-consts: the program is closed and no constant changes after its definitions have run, so a read is resolved when
// lowering. A constant whose one definition gives an Integer, nil, true or false is inlined at each read; a class or module (its
// definitions are all `class` and `module`) and any other single-assignment constant is a global the definition writes (cslot_id)
// and the read loads. A definition is taken only when every site of the constant is in the main program or a class body that
// runs once, unconditionally; a read in such a body must come after the first definition in the order the load runs them (a
// read in a method or a block is assumed to run after the load). What cannot be shown stays a lookup.
bool loadi_value(const mrb::Insn &in, long long &v);

const char *const kDynConstWhy = "stays a lookup: named by a const_set or remove_const";

ClosedRes closed_for_def(Shared &sh, const mrb::Irep &irep, std::size_t pc, const std::string &def) {
  ClosedRes r;
  const auto native = def.compare(0, 8, "\x01native:") == 0 ? g_closed_native.find(def.substr(8)) : g_closed_native.end();
  if (const_dynamic(sh, def) || (native != g_closed_native.end() && const_dynamic(sh, native->second))) {
    r.why = kDynConstWhy;
    return r;
  }
  if (def[0] == '\x01') {
    auto g = sh.cslot_id.find(def);
    if (g == sh.cslot_id.end()) g = sh.cslot_id.emplace(def, static_cast<int>(sh.cslot_id.size())).first;
    r.kind = 2;
    r.gid = g->second;
    return r;
  }
  const auto it = sh.closed.find(def);
  if (it == sh.closed.end()) {
    r.why = "not defined by a site the lowering knows";
    return r;
  }
  const Shared::ClosedDef &d = it->second;
  if (!d.eligible) {
    r.why = "stays a lookup: " + d.why;
    return r;
  }
  const auto u = sh.load_seq.find({&irep, pc});
  if (u != sh.load_seq.end() && u->second <= d.first) {
    r.why = "stays a lookup: read before its definition";
    return r;
  }
  if (d.imm) {
    r.kind = 1;
    r.imm_kind = d.imm_kind;
    r.word = d.word;
    r.sym = d.sym;
    return r;
  }
  auto g = sh.cslot_id.find(def);
  if (g == sh.cslot_id.end()) {
    if (sh.cslot_id.size() > 0xfffe) {
      r.why = "stays a lookup: too many globals";
      return r;
    }
    g = sh.cslot_id.emplace(def, static_cast<int>(sh.cslot_id.size())).first;
  }
  r.kind = 2;
  r.gid = g->second;
  return r;
}

ClosedRes closed_const(Shared &sh, const mrb::Irep &irep, std::size_t pc, const std::string &name) {
  const CRes r = const_resolve(sh, irep, name);
  std::string def;
  ClosedRes none;
  // (a constant const_set adds may come before the one the program's text gives, for a read of any scope)
  if (sh.dyn_consts.count(name) != 0) {
    none.why = kDynConstWhy;
    return none;
  }
  switch (r.kind) {
    case CKind::Lexical: def = r.def; break;
    case CKind::Top:
      // a core class the program reopens is read from the start's global, not from the reopening; one it assigns
      // (`String = Mine`) is the program's
      def = g_closed_native.count(name) != 0 && sh.def_nonclass.count(r.def) == 0 ? "\x01native:" + name : r.def;
      break;
    case CKind::Ancestor: def = closed_ancestor_def(sh, irep, name, none.why); break;
    case CKind::Native:
      if (g_closed_host.count(name) != 0) {
        // a read that runs while the program loads is before the host defines it
        if (sh.load_seq.count({&irep, pc}) != 0) {
          none.why = "stays a lookup: host constant read while loading";
          break;
        }
        def = "\x01host:" + name;
        break;
      }
      if (g_closed_native.count(name) != 0) {
        // read once at the start of the program (closed_native_init), by the name: the same global for every scope
        def = "\x01native:" + name;
        break;
      }
      none.why = "stays a lookup: native constant";
      break;
    case CKind::Dynamic: none.why = "stays a lookup: defined at an unknown place"; break;
    case CKind::Lenient:
      // (a name CORE_CONSTS added is the core's only where the resolution is sure of it)
      if (g_closed_native.count(name) != 0 && g_core_const_names.count(name) == 0) {
        def = "\x01native:" + name;
        break;
      }
      none.why = "stays a lookup: read by its last name";
      break;
  }
  if (def.empty()) return none;
  return closed_for_def(sh, irep, pc, def);
}

// The path of a constant `A::B` (a GETMCNST at insns[i]) whose receiver is a core or host constant of --closed-native or a class the
// program defines, and that the program does not define itself (a native member): read once at the start, like a closed native.
std::string closed_native_path(Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns,
                               const std::set<std::size_t> &landing, std::size_t i, int depth = 0) {
  if (depth > 8 || i == 0 || insns[i].op != mrb::OP_GETMCNST) return std::string();
  const std::size_t pi = (insns[i].ext != 0 && i > 1) ? i - 2 : i - 1;
  const mrb::Insn &in = insns[i], &prev = insns[pi];
  if (prev.args.empty() || prev.args[0] != in.args[0] || landing.count(in.pc) != 0 || (pi + 1 != i && landing.count(insns[i - 1].pc) != 0))
    return std::string();
  const std::string name = sym_at(irep, in.args.at(1), in.pc);
  std::string recv;
  if (prev.op == mrb::OP_GETCONST) {
    const std::string rname = sym_at(irep, prev.args.at(1), prev.pc);
    const CRes r = const_resolve(sh, irep, rname);
    const auto nat = g_closed_native.find(rname);
    if (nat != g_closed_native.end() && g_core_const_names.count(rname) == 0 &&
        (r.kind == CKind::Native || r.kind == CKind::Lenient || r.kind == CKind::Top))
      recv = nat->second;
    else if (r.kind == CKind::Lexical || r.kind == CKind::Top) recv = r.def;
    else if (r.kind == CKind::Ancestor) {
      std::string why;
      recv = closed_ancestor_def(sh, irep, rname, why);
    }
    if (!recv.empty() && sh.def_nonclass.count(recv) != 0) return std::string();
  } else if (prev.op == mrb::OP_GETMCNST) {
    recv = mcnst_static_def(sh, irep, insns, landing, pi);
    if (recv.empty()) recv = closed_native_path(sh, irep, insns, landing, pi, depth + 1);
    if (!recv.empty() && sh.def_nonclass.count(recv) != 0) return std::string();
  }
  if (recv.empty()) return std::string();
  const std::string target = recv + "::" + name;
  const auto d = sh.const_defs.find(name);
  if (d != sh.const_defs.end() && (d->second.count(target) != 0 || d->second.count("?") != 0)) return std::string();
  return target;
}

ClosedRes closed_mcnst(Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, const std::set<std::size_t> &landing,
                       std::size_t i) {
  std::string def = mcnst_static_def(sh, irep, insns, landing, i);
  {
    // `::Name`: the top level's constant
    const std::size_t pi = (insns[i].ext != 0 && i > 1) ? i - 2 : i - 1;
    if (def.empty() && i > 0 && insns[pi].op == mrb::OP_OCLASS && insns[pi].args[0] == insns[i].args[0] && landing.count(insns[i].pc) == 0) {
      const std::string name = sym_at(irep, insns[i].args.at(1), insns[i].pc);
      const auto d = sh.const_defs.find(name);
      if (g_closed_native.count(name) != 0 && sh.def_nonclass.count(name) == 0) def = "\x01native:" + name;
      else if (d != sh.const_defs.end() && d->second.count("?") == 0 && d->second.count(name) != 0) def = name;
    }
  }
  if (def.empty() && g_closed_native_listed) {
    const std::string path = closed_native_path(sh, irep, insns, landing, i);
    if (!path.empty()) {
      g_closed_native.emplace(path, path);
      def = "\x01native:" + path;
    }
  }
  if (def.empty()) {
    ClosedRes r;
    r.why = "stays a lookup: A::B of a receiver not proven";
    return r;
  }
  return closed_for_def(sh, irep, insns[i].pc, def);
}

// ISA_INLINE: the class the read at insns[i] (a GETCONST or a GETMCNST) gives: "\x01native:Name" for a core class of a name in
// `cores`, which the program may reopen but never defines anew, else the full name of the one definition the read finds, "" when
// that is not proven.
std::string class_read_def(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns,
                           const std::set<std::size_t> &landing, std::size_t i, const std::map<std::string, int> &cores) {
  const mrb::Insn &get = insns[i];
  if (get.op == mrb::OP_GETMCNST) return mcnst_static_def(sh, irep, insns, landing, i);
  if (get.op != mrb::OP_GETCONST) return std::string();
  const std::string name = sym_at(irep, get.args.at(1), get.pc);
  const CRes r = const_resolve(sh, irep, name);
  const bool core = cores.count(name) != 0;
  if (r.kind == CKind::Native) return core ? "\x01native:" + name : std::string();
  if (r.kind == CKind::Lexical || r.kind == CKind::Top)
    return core && r.def == name && sh.def_nonclass.count(name) == 0 ? "\x01native:" + name : r.def;
  std::string why;
  return r.kind == CKind::Ancestor ? closed_ancestor_def(sh, irep, name, why) : std::string();
}

// ISA_INLINE: whether no String, Array, Hash or Integer is of the class of the constant def, an instance of a subclass of theirs
// included, for a read at pc. def is the constant of a class statement or of one Struct.new, that CLOSED_CONSTS proves the read
// finds, and not of a core name (a `class String` reopens the core class). Its superclasses are such classes too, up to
// Object, a core exception class or a Struct.new. A superclass of any other expression (Class.new(String)) is not known, and
// neither is a constant the program assigns anything else to.
bool class_apart(const Shared &sh, const mrb::Irep &irep, std::size_t pc, const std::string &def) {
  const auto cd = sh.closed.find(def);
  if (cd == sh.closed.end() || !cd->second.eligible || cd->second.imm) return false;
  const auto u = sh.load_seq.find({&irep, pc});
  if (u != sh.load_seq.end() && u->second <= cd->second.first) return false;
  static const std::set<std::string> core = {"String", "Array", "Hash", "Integer", "Numeric", "Object", "BasicObject"};
  static const std::set<std::string> ends = {"", "Object", "Exception", "StandardError", "RuntimeError", "ArgumentError"};
  if (sh.struct_consts.count(def) != 0) return true;
  std::string at = def;
  for (int depth = 0; depth < 32; ++depth) {
    const std::size_t sep = at.rfind("::");
    if (core.count(sep == std::string::npos ? at : at.substr(sep + 2)) != 0 || sh.def_nonclass.count(at) != 0) return false;
    const auto up = sh.super_of.find(at);
    if (up == sh.super_of.end() || up->second == "?") return false;
    if (sh.expr_super.count(at) != 0) return false;
    if (ends.count(up->second) != 0 && sh.super_of.count(up->second) == 0) return true;
    at = up->second;
  }
  return false;
}

// ISA_INLINE: the test of a value's class that the send at insns[idx] is, x.is_a?(C) (or kind_of?) or C === x (or __case_eqq,
// a `when C`), when its answer for the common values is known from what C is: the core Array, String, Hash or Integer, or a
// class of the program that stands apart from them (class_apart). C is a constant (class_read_def) read just before an
// is_a?, or before the MOVE that sets the argument of a ===. Whether the method is the builtin is lower_send's question, which
// reaches the inline test only in its builtin branch.
ClassTest class_test(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns,
                     const std::set<std::size_t> &landing, std::size_t idx) {
  static const std::map<std::string, int> cores = {{"Array", kGcAry}, {"String", kGcStr}, {"Hash", kGcHash}, {"Integer", kGcSmallInt},
                                                   {"Symbol", kGcSym}};
  ClassTest t;
  if (!g_isa_inline || !sh.closed_world_consts || !word_layout() || g_value_bytes != g_pointer_bytes || idx == 0) return t;
  const mrb::Insn &in = insns[idx];
  if (in.op != mrb::OP_SEND || in.args.size() < 3 || in.args[2] != 1) return t;
  const std::string &name = sym_at(irep, in.args[1], in.pc);
  const bool eqq = name == "===" || name == "__case_eqq";
  if (!eqq && name != "is_a?" && name != "kind_of?") return t;
  const unsigned a = in.args[0];
  std::size_t i = before(insns, idx);
  if (eqq) {
    if (i >= insns.size()) return t;
    const mrb::Insn &mv = insns[i];
    if (mv.op != mrb::OP_MOVE || mv.args[0] != a + 1 || mv.args[1] == a) return t;
    i = before(insns, i);
  }
  if (i >= insns.size() || insns[i].args.empty() || insns[i].args[0] != (eqq ? a : a + 1)) return t;
  for (std::size_t j = i + 1; j <= idx; ++j)
    if (landing.count(insns[j].pc) != 0) return t;
  const std::string def = class_read_def(sh, irep, insns, landing, i, cores);
  if (def.empty() || const_dynamic(sh, def)) return t;
  if (def[0] == '\x01') t.kind = cores.at(def.substr(def.find(':') + 1));
  else if (class_apart(sh, irep, insns[i].pc, def)) t.kind = kClassApart;
  else return t;
  t.pc = in.pc;
  t.eqq = eqq;
  t.get = i;
  t.def = def;
  return t;
}

// ISA_INLINE: whether insns[i] is a Struct.new of literal members, of the core Struct, whose value the instruction at `to` right
// after it reads: always a new class under Struct. Not with a block that breaks, whose value is the call's.
bool struct_new_value(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t i, std::size_t to) {
  if (i >= insns.size() || before(insns, to) != i || (insns[i].op != mrb::OP_SEND && insns[i].op != mrb::OP_SENDB)) return false;
  if (struct_names(irep, insns, i).empty() || const_resolve(sh, irep, "Struct").kind != CKind::Native) return false;
  const std::set<std::size_t> landing = landing_pcs(irep, insns);
  for (std::size_t j = i; j <= to; ++j)
    if (landing.count(insns[j].pc) != 0) return false;
  if (insns[i].op == mrb::OP_SENDB) {
    for (const mrb::Insn &b : decode_lowered(child_at(irep, insns[i - 1].args[1], insns[i - 1].pc)))
      if (b.op == mrb::OP_BREAK) return false;
  }
  return true;
}

// Whether R[reg] at insns[at] is a constant that is always one frozen String literal (const_strings), read in the same
// straight-line code: a closed-world rule, off with a const_set, remove_const, const_missing or the like (closed_world_consts).
bool const_string_reg(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, const std::set<std::size_t> &landing,
                      std::size_t at, unsigned reg, std::string &out) {
  if (!sh.closed_world_consts) return false;
  const std::size_t j = straight_writer(insns, at, reg);
  if (j >= insns.size() || insns[j].op != mrb::OP_GETCONST) return false;
  for (std::size_t k = j + 1; k <= at; ++k)
    if (landing.count(insns[k].pc) != 0) return false;
  const std::string name = sym_at(irep, insns[j].args.at(1), insns[j].pc);
  const auto lit = sh.const_strings.find(name);
  if (lit == sh.const_strings.end()) return false;
  const CRes r = const_resolve(sh, irep, name);
  if ((r.kind != CKind::Lexical && r.kind != CKind::Top) || sh.def_nonclass.count(r.def) == 0 || const_dynamic(sh, r.def))
    return false;
  out = lit->second;
  return true;
}

// STR_CMP_IC: dst = the String literal that is compared with lhs and kept by neither: the site's frozen String when lhs is a
// String (from the site's cell, once mrbbc_str_new_cmp_ic has filled it), else a new one.
void emit_str_cmp(Ctx &c, Shared &sh, const std::string &dst, const std::string &lhs, const std::string &item, std::size_t len) {
  const std::string cell = "mrbbc_fstric" + std::to_string(sh.ivar_ics++), bytes = std::to_string(g_value_bytes), w = wty();
  sh.data << "(global \"" << cell << "\" (array " << bytes << " char) " << bytes << " " << bytes << " (static) (init (zero 0 " << bytes
          << ")))\n";
  const std::string cp = c.fresh(), cv = c.fresh(), nz = c.fresh(), rp = c.fresh(), done = done_label(c);
  c.line("(let " + cp + " (ptr " + w + ") (offset @\"" + cell + "\" 0))");
  c.line("(let " + cv + " " + w + " (load " + w + " " + cp + "))");
  c.line("(let " + nz + " bool (ne " + w + " " + cv + " " + wconst(0) + "))");
  c.line("(if " + nz + " (then");
  int opened = 1;
  open_if_kind(c, lhs, kGcStr, kTagStr, opened);
  c.line("(let " + rp + " (ptr " + w + ") (offset " + dst + " 0))");
  c.line(rc_count(cv) + "(store " + w + " " + rp + " " + cv + ")");
  c.line("(goto " + done + ")");
  close_ifs(c, opened);
  c.line("(eval (call void &\"mrbbc_str_new_cmp_ic\" " + dst + " @\"" + item + "\" (const long " + num(static_cast<long long>(len)) + ") " +
         lhs + " @\"" + cell + "\"))");
  c.line("(label " + done + ")");
}

// CHR_SET: the bool register of whether the byte in the int register b (0 to 255) is one of the bytes of set: a bit of the
// 32-bit mask of its 32 values, for each such range that the set has a byte in (two for white space).
std::string emit_chr_in(Ctx &c, const std::string &b, const std::string &set) {
  unsigned masks[8] = {};
  for (const char ch : set) {
    const unsigned u = static_cast<unsigned char>(ch);
    masks[u >> 5] |= 1u << (u & 31);
  }
  const std::string got = c.fresh(), hi = c.fresh(), lo = c.fresh(), hit = c.fresh();
  c.line("(let " + got + " int (const int 0))");
  c.line("(let " + hi + " int (cshr int " + b + " (const int 5)))");
  c.line("(let " + lo + " int (and int " + b + " (const int 31)))");
  for (int k = 0; k < 8; ++k) {
    if (masks[k] == 0) continue;
    const std::string in = c.fresh(), s = c.fresh(), bit = c.fresh();
    c.line("(let " + in + " bool (eq int " + hi + " (const int " + num(k) + ")))");
    c.line("(if " + in + " (then");
    c.line("(let " + s + " int (cshr int (const int " + num(static_cast<std::int32_t>(masks[k])) + ") " + lo + "))");
    c.line("(let " + bit + " int (and int " + s + " (const int 1)))");
    c.line("(set " + got + " " + bit + ")))");
  }
  c.line("(let " + hit + " bool (ne int " + got + " (const int 0)))");
  return hit;
}

void closed_const_prepare(Shared &sh, const mrb::Irep &root) {
  sh.closed_world_consts = false;
  if (!g_closed_consts) return;
  sh.closed.clear();
  sh.load_seq.clear();
  sh.cslot_id.clear();
  sh.super_of.clear();
  sh.expr_super.clear();
  sh.struct_consts.clear();
  sh.incs_of.clear();
  if (g_module_mode || !word_layout() || g_rc_counts) return;
  for (const char *hook : {"const_missing", "remove_const", "const_set"}) {
    if (sh.defined.count(hook) != 0 || sh.in_class.count(hook) != 0 || sh.top.count(hook) != 0) {
      std::fprintf(stderr, "closed_consts: off (the program defines %s)\n", hook);
      return;
    }
  }
  std::vector<const mrb::Irep *> todo{&root};
  for (std::size_t q = 0; q < todo.size(); ++q) {
    const mrb::Irep *irep = todo[q];
    const std::vector<mrb::Insn> &insns = decode_lowered(*irep);
    for (std::size_t i = 0; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      if (const std::string call = const_rebind(*irep, insns, i); !call.empty()) {
        std::fprintf(stderr, "closed_consts: off (the program calls %s)\n", call.c_str());
        return;
      }
      if (is_send(in.op) && sym_at(*irep, in.args.at(1), in.pc) == "private_constant") sh.private_constants = true;
    }
    for (const mrb::Irep &child : irep->reps) todo.push_back(&child);
  }
  sh.closed_world_consts = true;
  // CORE_CONSTS: the classes and modules of the core layer, which exist before the program's first instruction and stay
  // the objects they are, are read once at the start like --closed-native's names. A name the program assigns (in any
  // scope: `Array = x`) is left to the lookup.
  if (g_core_consts) {
    static const char *const core[] = {"Array", "BasicObject", "Class", "Comparable", "Enumerable", "Exception", "FalseClass",
                                       "Float", "Hash", "Integer", "Kernel", "Module", "NameError", "NilClass",
                                       "NoMethodError", "Numeric", "Object", "Proc", "Range", "StandardError", "String",
                                       "Symbol", "TrueClass"};
    // Math too, when its gem is in the build (the runtime defines the module before the program starts)
    std::vector<std::string> names(std::begin(core), std::end(core));
    bool math = true;
    if (sh.gems != nullptr) {
      for (const std::string &h : sh.gems->hidden_classes()) math = math && h != "Math";
    }
    if (math) names.push_back("Math");
    for (const std::string &name : names) {
      bool assigned = false;
      const std::string tail = std::string("::") + name;
      for (const std::string &full : sh.def_nonclass)
        assigned = assigned || full == name || (full.size() > tail.size() && full.compare(full.size() - tail.size(), tail.size(), tail) == 0);
      if (!assigned && !const_dynamic(sh, name) && g_closed_native.emplace(name, name).second) g_core_const_names.insert(name);
    }
  }
  // the program's superclasses and includes by the constants they name
  {
    auto def_of = [&](const mrb::Irep &irep, const std::string &name) -> std::string {
      if (name.empty()) return "?";
      const CRes r = const_resolve(sh, irep, name);
      std::string got = "?";
      if (r.kind == CKind::Lexical || r.kind == CKind::Top) got = r.def;
      else if (r.kind == CKind::Native) got = name;
      // a constant the program assigns holds whatever the assignment gave it (a module under another name): not known
      if (sh.def_nonclass.count(got) != 0 || const_dynamic(sh, got) || sh.dyn_consts.count(name) != 0) return "?";
      return got;
    };
    for (const Shared::ClassDecl &cd : sh.class_decls) {
      const std::string sup = cd.sup_state == 1 ? def_of(*cd.irep, cd.sup) : cd.sup_state == 3 ? std::string("?") : std::string();
      // (a Struct.new is a class under Struct alone: no core value is of it)
      if (cd.sup_state != 0 && cd.sup_state != 1 &&
          !(cd.sup_state == 2 && struct_new_value(sh, *cd.irep, decode_lowered(*cd.irep), cd.sup_at, cd.at)))
        sh.expr_super.insert(cd.full);
      const auto old = sh.super_of.find(cd.full);
      if (old == sh.super_of.end()) sh.super_of[cd.full] = sup;
      else if (old->second != sup) old->second = "?";
    }
    for (const Shared::IncDecl &id : sh.inc_decls) {
      for (const std::string &a : id.args) sh.incs_of[id.cls].push_back(def_of(*id.irep, a));
    }
  }
  // the load order, and each definition site's facts
  struct Site {
    int sites = 0, classes = 0, sets = 0, uncond = 0;
    std::size_t first = SIZE_MAX;
    bool imm = false;
    int imm_kind = 0;
    long long word = 0;
    std::string sym;
  };
  std::map<std::string, Site> sites;
  std::size_t counter = 0;
  std::function<void(const mrb::Irep &, bool)> walk = [&](const mrb::Irep &irep, bool ctx) {
    const std::vector<mrb::Insn> &insns = decode_lowered(irep);
    const std::set<std::size_t> landing = landing_pcs(irep, insns);
    struct Span {
      std::size_t lo, hi;
      bool loop;
    };
    std::vector<Span> spans;
    for (const mrb::Insn &j : insns) {
      std::size_t t;
      if (j.op == mrb::OP_JMP || j.op == mrb::OP_JMPUW) t = jump_target(j, s16(j.args.at(0)));
      else if (cond_jump(j.op)) t = jump_target(j, s16(j.args.at(1)));
      else continue;
      if (t > j.pc) spans.push_back({j.pc, t, false});
      else spans.push_back({t, j.pc, true});
    }
    auto conditional = [&](std::size_t pc) {
      for (const mrb::Catch &h : irep.catches) {
        if (h.begin <= pc && pc < h.end) return true;  // (the handler is past the jump that leaves the body: a span below)
      }
      for (const Span &sp : spans) {
        if (sp.loop ? (sp.lo <= pc && pc <= sp.hi) : (sp.lo < pc && pc < sp.hi)) return true;
      }
      return false;
    };
    for (std::size_t i = 0; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      const std::size_t seq = counter++;
      sh.load_seq[{&irep, in.pc}] = seq;
      const auto site = sh.def_site.find({&irep, in.pc});
      if (site != sh.def_site.end() && site->second != "?") {
        Site &st = sites[site->second];
        const bool uncond = ctx && !conditional(in.pc);
        ++st.sites;
        if (in.op == mrb::OP_SETCONST) {
          ++st.sets;
          const std::size_t w = before(insns, i);
          if (w < insns.size() && !insns[w].args.empty() && insns[w].args[0] == in.args[0] && struct_new_value(sh, irep, insns, w, i))
            sh.struct_consts.insert(site->second);
        } else {
          ++st.classes;
        }
        if (uncond) {
          ++st.uncond;
          st.first = std::min(st.first, seq);
        }
        long long v = 0;
        const std::size_t prev = before(insns, i);
        if (in.op == mrb::OP_SETCONST && prev < insns.size() && !insns[prev].args.empty() &&
            insns[prev].args[0] == in.args[0] && landing.count(in.pc) == 0 &&
            (prev + 1 == i || landing.count(insns[i - 1].pc) == 0)) {
          const mrb::Insn &w = insns[prev];
          if (loadi_value(w, v)) st.imm = true, st.imm_kind = 0, st.word = v;
          else if (w.op == mrb::OP_LOADNIL) st.imm = true, st.imm_kind = 1;
          else if (w.op == mrb::OP_LOADTRUE) st.imm = true, st.imm_kind = 2;
          else if (w.op == mrb::OP_LOADFALSE) st.imm = true, st.imm_kind = 3;
          else if (w.op == mrb::OP_LOADSYM) {
            std::string name = sym_at(irep, w.args.at(1), w.pc);
            if (name.find('\0') == std::string::npos) st.imm = true, st.imm_kind = 4, st.sym = std::move(name);
          }
        }
      }
      if (in.op == mrb::OP_EXEC) walk(irep.reps.at(in.args.at(1)), ctx && !conditional(in.pc));
    }
  };
  walk(root, true);
  for (const auto &[full, st] : sites) {
    Shared::ClosedDef &d = sh.closed[full];
    const std::size_t cut = full.rfind("::");
    const std::string last = cut == std::string::npos ? full : full.substr(cut + 2);
    const auto names = sh.const_defs.find(last);
    if (const_dynamic(sh, full)) d.why = "named by a const_set or remove_const";
    else if (names != sh.const_defs.end() && names->second.count("?") != 0) d.why = "the name is also defined at an unknown place";
    else if (st.sites != sh.def_count[full]) d.why = "defined in a block or a body that does not run once";
    else if (st.classes != 0 && st.sets != 0) d.why = "defined by a class and by an assignment";
    else if (st.classes != 0 && st.uncond != 0) d.eligible = true;
    else if (st.sets == 1 && st.uncond == 1) {
      d.eligible = true;
      d.imm = st.imm;
      d.imm_kind = st.imm_kind;
      d.word = st.word;
      d.sym = st.sym;
    } else if (st.sets > 1) d.why = "assigned more than once";
    else d.why = "defined conditionally";
    d.first = st.first;
  }
  // a global for each constant a read gets, before any body is lowered (the definitions write them)
  todo.assign(1, &root);
  while (!todo.empty()) {
    const mrb::Irep *irep = todo.back();
    todo.pop_back();
    if (sh.pruned.count(irep) != 0) continue;
    const std::vector<mrb::Insn> &insns = decode_lowered(*irep);
    const std::set<std::size_t> landing = landing_pcs(*irep, insns);
    for (std::size_t i = 0; i < insns.size(); ++i) {
      if (insns[i].op == mrb::OP_GETCONST) closed_const(sh, *irep, insns[i].pc, sym_at(*irep, insns[i].args.at(1), insns[i].pc));
      else if (insns[i].op == mrb::OP_GETMCNST) closed_mcnst(sh, *irep, insns, landing, i);
    }
    for (const mrb::Irep &child : irep->reps) todo.push_back(&child);
  }
}
void static_const_prepare_hook(Shared &sh, const mrb::Irep &root) {
  const_names_prepare(sh, root);
  if (!sh.dyn_consts.empty()) {
    std::string names;
    for (const std::string &name : sh.dyn_consts) names += " " + name;
    std::fprintf(stderr, "closed_consts: lookups for the names a const_set or remove_const gives:%s\n", names.c_str());
  }
  static_const_prepare(sh, root);
  closed_const_prepare(sh, root);
}

// Whether R[reg] at insns[idx] holds a value that a GETCONST of a constant the program never defines (CLASS, MODULE,
// SETCONST or SETMCNST of the name) gives, directly, through a nested constant of it (`Zlib::Inflate`, GETMCNST), as the
// receiver of a chain of sends (`Rails.logger.warn(...)`), or through a local variable that only such values are assigned
// (unknown_const_local): the instruction that last wrote R[reg] is found back in the same straight-line code (no jump into
// it, the instructions in between write only higher registers, as the arguments of a call do). Such a GETCONST raises
// NameError in a closed world unless the runtime itself has the constant (a core or host class), so a send on the value is
// lowered as a run-time refusal (mrbbc_send_unknown_const) rather than refused: `Rails.logger` in a method a production
// build never calls.
bool unknown_const_value(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t idx,
                         std::uint32_t reg, int depth) {
  if (depth > 8) return false;
  std::size_t j = idx;
  while (j > 0) {
    const mrb::Insn &w = insns[--j];
    if (is_jump_op(w.op)) return false;
    if (ext_prefix(w) || w.args.empty()) continue;
    if (w.args[0] > reg) continue;
    if (w.args[0] != reg) return false;
    for (const mrb::Insn &in : insns) {
      if (!is_jump_op(in.op)) continue;
      const std::uint32_t off = (in.op == mrb::OP_JMP || in.op == mrb::OP_JMPUW) ? in.args.at(0) : in.args.at(1);
      const std::size_t t = jump_target(in, s16(off));
      if (t > w.pc && t <= insns[idx].pc) return false;
    }
    if (w.op == mrb::OP_GETCONST) return sh.const_names.count(sym_at(irep, w.args.at(1), w.pc)) == 0;
    // `A::B` of a name the program defines nowhere (an autoloaded constant of a closed world: autoload :B in A): the lookup
    // raises NameError, as a GETCONST of an unknown name does
    if (w.op == mrb::OP_GETMCNST && sh.const_names.count(sym_at(irep, w.args.at(1), w.pc)) == 0) return true;
    if (w.op == mrb::OP_SEND || w.op == mrb::OP_SEND0 || w.op == mrb::OP_SENDB || w.op == mrb::OP_GETMCNST)
      return unknown_const_value(sh, irep, insns, j, reg, depth + 1);
    if (w.op == mrb::OP_MOVE && w.args.size() >= 2) return unknown_const_local(sh, irep, insns, w.args[1], depth + 1);
    return false;
  }
  return false;
}

// Whether R[reg] holds at insns[idx] what insns[def] wrote there, on every path: a walk back over the predecessors from idx
// (the instruction before, every jump that lands here, every instruction a handler here covers) meets def before any other
// write of R[reg] (an instruction whose first register is reg, or a lower one: a call's result and its arguments) and never
// the body's start.
bool held_on_every_path(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t def, std::size_t idx,
                        std::uint32_t reg) {
  std::map<std::size_t, std::vector<std::size_t>> jumps;  // target pc -> the jumps to it
  for (std::size_t i = 0; i < insns.size(); ++i) {
    if (!is_jump_op(insns[i].op)) continue;
    const std::uint32_t off = (insns[i].op == mrb::OP_JMP || insns[i].op == mrb::OP_JMPUW) ? insns[i].args.at(0) : insns[i].args.at(1);
    jumps[jump_target(insns[i], s16(off))].push_back(i);
  }
  std::vector<bool> seen(insns.size());
  std::vector<std::size_t> work{idx};
  bool ok = true;
  // p runs right before an instruction of the walk (`raised`: it may have raised before its write)
  auto from = [&](std::size_t p, bool raised) {
    if (p == def && !raised) return;
    const mrb::Insn &w = insns[p];
    if (p == def || w.op == mrb::OP_JMPUW) ok = false;  // (JMPUW runs ensure clauses on its way)
    else if (!is_jump_op(w.op) && !ext_prefix(w) && !w.args.empty() && w.args[0] <= reg) ok = false;
    else if (!seen[p]) {
      seen[p] = true;
      work.push_back(p);
    }
  };
  while (ok && !work.empty()) {
    const std::size_t i = work.back();
    work.pop_back();
    if (i == 0) return false;
    const int before = insns[i - 1].op;
    if (!ends_op(before) && before != mrb::OP_JMP && before != mrb::OP_JMPUW) from(i - 1, false);
    const auto at = jumps.find(insns[i].pc);
    if (at != jumps.end())
      for (const std::size_t p : at->second) from(p, false);
    for (const mrb::Catch &h : irep.catches) {
      if (h.target != insns[i].pc) continue;
      for (std::size_t p = 0; p < insns.size(); ++p)
        if (insns[p].pc >= h.begin && insns[p].pc < h.end) from(p, true);
    }
  }
  return ok;
}

// The host constant (File, Dir, IO, FileUtils, Process or Open3) that R[reg] holds at insns[idx], or "": the instruction that last wrote
// R[reg], found back as unknown_const_value finds it, is a GETCONST of that name (which the program does not define) or a
// GETMCNST of it on an OCLASS (`::File`). An argument may branch (`Marshal.dump([a, b && c])`), as long as every path to the
// send comes from the constant (held_on_every_path). A send on it of a class method the runtime has
// (host_class_method) is lowered as the host's call (mrbbc_host_const_send).
std::string host_const_name(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t idx,
                            std::uint32_t reg, std::string *maybe = nullptr) {
  std::size_t j = idx;
  while (j > 0) {
    const mrb::Insn &w = insns[--j];
    if (is_jump_op(w.op)) continue;
    if (ext_prefix(w) || w.args.empty()) continue;
    if (w.args[0] > reg) continue;
    if (w.args[0] != reg) return "";
    if (w.op != mrb::OP_GETCONST && w.op != mrb::OP_GETMCNST) return "";
    std::string name = sym_at(irep, w.args.at(1), w.pc);
    if (w.op == mrb::OP_GETMCNST && name == "SHA256") {
      // `Digest::SHA256`: the GETCONST right before it put the core's Digest in the same register
      if (j == 0 || insns[j - 1].op != mrb::OP_GETCONST || insns[j - 1].args[0] != reg ||
          sym_at(irep, insns[j - 1].args.at(1), insns[j - 1].pc) != "Digest" || !held_on_every_path(irep, insns, j, idx, reg) ||
          const_may_be_program(sh, irep, "Digest") || sh.native_names.count(sym_at(irep, insns[idx].args.at(1), insns[idx].pc)) != 0)
        return "";
      for (const mrb::Insn &in : insns) {  // (no jump to the GETMCNST)
        if (!is_jump_op(in.op)) continue;
        const std::uint32_t off = (in.op == mrb::OP_JMP || in.op == mrb::OP_JMPUW) ? in.args.at(0) : in.args.at(1);
        if (jump_target(in, s16(off)) == w.pc) return "";
      }
      return "Digest::SHA256";
    }
    if (name != "File" && name != "Dir" && name != "IO" && name != "FileUtils" && name != "Process" && name != "Open3" &&
        name != "Base64" && name != "SecureRandom" && name != "ObjectSpace" && name != "Marshal")
      return "";
    if (w.op == mrb::OP_GETMCNST) {
      // `::File`: the OCLASS right before it put Object in the same register
      if (j == 0 || insns[j - 1].op != mrb::OP_OCLASS || insns[j - 1].args.empty() || insns[j - 1].args[0] != reg) return "";
    }
    if (!held_on_every_path(irep, insns, j, idx, reg)) return "";
    if (const_may_be_program(sh, irep, name, w.op == mrb::OP_GETMCNST)) {
      if (maybe != nullptr) *maybe = name;
      return "";
    }
    // a gem's Marshal, whose methods are native, writes objects too: the send finds it at run time
    if (name == "Marshal" && sh.native_names.count(sym_at(irep, insns[idx].args.at(1), insns[idx].pc)) != 0) return "";
    return name;
  }
  return "";
}

// The class methods of File, Dir and FileUtils that the host's call (mrbbc_host_const_send) runs, by the argument count
// (15: a splat). The other forms of these names (File.basename of one argument, File.read, exist?, ...) are lowered
// elsewhere, and a name not here is a run-time refusal (mrbbc_send_unknown_const, NoMethodError for a name CRuby's class
// does not have either).
bool host_class_method(const std::string &cls, const std::string &name, unsigned n, unsigned k) {
  const bool any = n >= 1;  // one or more paths, or a splat
  if (cls == "Base64") {
    return (k == 0 && n == 1 && (name == "encode64" || name == "strict_encode64" || name == "decode64" ||
                                 name == "strict_decode64" || name == "urlsafe_decode64")) ||
           (k <= 1 && n == 1 && name == "urlsafe_encode64");
  }
  if (cls == "SecureRandom") {
    return (k == 0 && n <= 1 && (name == "hex" || name == "random_bytes" || name == "base64" || name == "random_number")) ||
           (k == 0 && n <= 2 && name == "urlsafe_base64") ||
           (k <= 1 && n <= 1 && name == "alphanumeric") ||
           (k == 0 && n == 0 && name == "uuid");
  }
  if (k != 0) return false;
  if (cls == "Digest::SHA256") return n == 1 && (name == "hexdigest" || name == "digest");
  if (cls == "Marshal") return (name == "dump" && (n == 1 || n == 2)) || (name == "load" && n == 1);
  if (cls == "File") {
    return (name == "dirname" && (n == 1 || n == 2)) || (name == "basename" && n == 2) || name == "join" ||
           (name == "split" && n == 1) || ((name == "expand_path" || name == "absolute_path") && (n == 1 || n == 2)) ||
           ((name == "absolute_path?" || name == "size" || name == "size?" || name == "zero?" || name == "empty?" ||
             name == "symlink?" || name == "readlines" || name == "realpath" || name == "readlink" || name == "stat" || name == "lstat" ||
             name == "mtime" ||
             name == "atime") && n == 1) ||
           (name == "utime" && n >= 2) ||
           ((name == "delete" || name == "unlink") && n != 0) || ((name == "rename" || name == "symlink" || name == "link") && n == 2) || (name == "chmod" && any && n != 1);
  }
  if (cls == "Dir") {
    return ((name == "entries" || name == "children" || name == "rmdir" || name == "delete" || name == "unlink" ||
             name == "empty?" || name == "glob") && n == 1) ||
           (name == "mkdir" && (n == 1 || n == 2)) || ((name == "pwd" || name == "getwd") && n == 0) || (name == "[]" && any) ||
           (name == "mktmpdir" && n == 1);
  }
  if (cls == "FileUtils") {
    return ((name == "mkdir_p" || name == "makedirs" || name == "mkpath" || name == "rm_rf" || name == "rm_r" ||
             name == "rmtree" || name == "rm_f" || name == "rm" || name == "remove" || name == "touch" || name == "mkdir") &&
            n == 1) ||
           ((name == "mv" || name == "move" || name == "cp" || name == "copy") && n == 2) ||
           ((name == "pwd" || name == "getwd") && n == 0);
  }
  return false;
}

bool unknown_const_recv(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t idx) {
  const mrb::Insn &in = insns[idx];
  if (in.op != mrb::OP_SEND && in.op != mrb::OP_SEND0 && in.op != mrb::OP_SENDB) return false;
  return unknown_const_value(sh, irep, insns, idx, in.args.at(0));
}

// A load or a move: writes one register and calls nothing.
bool is_load_or_move(int op) {
  switch (op) {
    case mrb::OP_LOADI_0: case mrb::OP_LOADI_1: case mrb::OP_LOADI_2: case mrb::OP_LOADI_3: case mrb::OP_LOADI_4:
    case mrb::OP_LOADI_5: case mrb::OP_LOADI_6: case mrb::OP_LOADI_7: case mrb::OP_LOADI__1: case mrb::OP_LOADI8:
    case mrb::OP_LOADI16: case mrb::OP_LOADI32: case mrb::OP_LOADINEG: case mrb::OP_LOADNIL: case mrb::OP_LOADSYM:
    case mrb::OP_LOADL: case mrb::OP_LOADTRUE: case mrb::OP_LOADFALSE:
    case mrb::OP_MOVE: case mrb::OP_STRING:
      return true;
    default:
      return false;
  }
}

// An iterator whose blockless call is always an Enumerator object (mrbbc_enum_kept): no Array stands for it.
// Whether a call of name may be a method that a class of the program gets from Enumerable (enumerable_name in mrbrt.c has the
// same list): the receiver then goes through mrbbc_enum_wrap first.
bool enumerable_call(const Shared &sh, const std::string &name) {
  static const std::set<std::string> names = {
      "all?", "any?", "chain", "chunk", "chunk_while", "collect", "collect_concat", "compact", "count", "cycle", "detect", "drop",
      "drop_while", "each_cons", "each_entry", "each_slice", "each_with_index", "each_with_object", "entries", "filter",
      "filter_map", "find", "find_all", "find_index", "first", "flat_map", "grep", "grep_v", "group_by", "include?", "inject",
      "lazy", "map", "max", "max_by", "member?", "min", "min_by", "minmax", "minmax_by", "none?", "one?", "partition", "reduce",
      "reject", "reverse_each", "select", "slice_after", "slice_before", "slice_when", "sort", "sort_by", "sum", "take",
      "take_while", "tally", "to_a", "to_h", "to_set", "uniq", "zip"};
  if (!g_enumerable_mixin) return false;
  if (sh.structs && (name == "each" || name == "each_pair" || name == "values" || name == "values_at")) return true;
  return (sh.enumerable || sh.structs) && names.count(name) != 0;
}

bool blockless_pick(const std::string &name) {
  static const std::set<std::string> names = {"each_pair", "select", "filter", "find_all", "reject", "filter_map", "flat_map",
                                              "collect_concat"};
  return names.count(name) != 0;
}

// The other core methods whose call without a block is an Enumerator, with the count of arguments of that form (a mask of the
// counts from 0). In a program with the prelude's __super__ methods, a call of one whose value is kept (kept_enum_site) asks
// mrbbc_enum_site for the Enumerator first; the call's own path stays for any other receiver.
int enum_site_args(const Shared &sh, const std::string &name) {
  static const std::map<std::string, int> names = {
      {"each", 1}, {"each_with_index", 1}, {"map", 1}, {"collect", 1}, {"each_entry", 1},
      {"each_slice", 2}, {"each_cons", 2}, {"each_with_object", 2}, {"reverse_each", 1}, {"each_index", 1}, {"each_key", 1},
      {"each_value", 1}, {"each_pair", 1}, {"select", 1}, {"filter", 1}, {"find_all", 1}, {"reject", 1}, {"filter_map", 1},
      {"flat_map", 1}, {"collect_concat", 1}, {"group_by", 1}, {"partition", 1}, {"sort_by", 1}, {"min_by", 3}, {"max_by", 3},
      {"minmax_by", 1}, {"find", 3}, {"detect", 3}, {"find_index", 1}, {"index", 1}, {"rindex", 1}, {"chunk", 1}, {"take_while", 1},
      {"drop_while", 1}, {"map!", 1}, {"collect!", 1}, {"select!", 1}, {"filter!", 1}, {"reject!", 1}, {"sort_by!", 1}, {"keep_if", 1},
      {"delete_if", 1}, {"combination", 2}, {"permutation", 3}, {"repeated_combination", 2}, {"repeated_permutation", 2},
      {"transform_values", 1}, {"transform_values!", 1}, {"transform_keys", 1}, {"transform_keys!", 1}, {"cycle", 3},
      {"each_char", 1}, {"each_byte", 1}, {"each_line", 3}, {"each_grapheme_cluster", 1}, {"times", 1}, {"upto", 6}, {"downto", 2},
      {"step", 7}};
  if (g_in_core_call || g_module_mode || sh.defined.count("__super__each_slice") == 0) return 0;
  const auto it = names.find(name);
  return it == names.end() ? 0 : it->second;
}

// Whether the value of the blockless iterator call at idx (each, each_with_index, each_entry, map) must be an Enumerator, not
// the Array that stands for it: the next instruction that uses its register keeps it (a local, an instance or other
// variable, an element of an Array or Hash literal), hands it on (a return, an argument) or asks what it is (kAsks), or is a
// with_index or each_with_index (the fused `map.with_index { }` is taken before). A chained block call
// (`xs.each_with_index.map { }`) keeps the Array. Either answer is a value the program can use: this is no soundness check.
bool kept_enum_site(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t idx) {
  static const std::set<std::string> kAsks = {"next", "peek", "rewind", "with_object", "size", "class", "inspect", "to_s",
                                              "is_a?", "kind_of?", "instance_of?", "+", "feed", "next_values",
                                              "peek_values", "lazy", "chain"};
  const std::uint32_t r = insns[idx].args[0];
  std::size_t j = idx + 1;
  for (int steps = 0; j < insns.size() && steps < 256; ++steps) {
    const mrb::Insn &nx = insns[j];
    if (nx.op == mrb::OP_JMP) {
      // the end of a branch (`c ? xs.each : nil`): the use is after the join
      const std::size_t to = jump_target(nx, s16(nx.args.at(0)));
      while (j < insns.size() && insns[j].pc < to) ++j;
      if (j >= insns.size() || insns[j].pc != to) return false;
      continue;
    }
    ++j;
    if (nx.args.empty()) return false;
    const std::uint32_t a = nx.args[0];
    if (nx.op == mrb::OP_MOVE && nx.args[1] == r) return true;
    if (is_send(nx.op)) {
      const bool zero = nx.op == mrb::OP_SEND0 || nx.op == mrb::OP_SSEND0;
      const std::uint32_t n = zero ? 0 : (nx.args[2] & 0x0f), k = zero ? 0 : (nx.args[2] >> 4);
      if (a > r) continue;
      if (a < r) return r < a + 1 + (n == 15 ? 1 : n) + (k == 15 ? 1 : 2 * k);
      const std::string nn = sym_at(irep, nx.args[1], nx.pc);
      // (in a program with the prelude, whose classes define chain, inspect and + too)
      if (enum_site_args(sh, "each") != 0 && nx.op != mrb::OP_SENDB && kAsks.count(nn) != 0) return true;
      if (nx.op != mrb::OP_SENDB && n == 0 && blockless_pick(nn)) return true;
      if (nx.op != mrb::OP_SENDB && n < 15 && k == 0 && ((enum_site_args(sh, nn) >> n) & 1) != 0) return true;
      if (sh.defined.count(nn) != 0) return false;
      return kAsks.count(nn) != 0 || nn == "with_index" || nn == "each_with_index";
    }
    if (a > r && !is_jump_op(nx.op)) continue;  // (an element or argument after it: it uses its own registers and those above)
    switch (nx.op) {
      case mrb::OP_RETURN: case mrb::OP_RETURN_BLK: case mrb::OP_BREAK: case mrb::OP_SETIV: case mrb::OP_SETGV:
      case mrb::OP_SETCV: case mrb::OP_SETCONST: case mrb::OP_SETUPVAR:
        return a == r;
      case mrb::OP_ADD:  // (Enumerator#+, not Array#+)
        return a == r && enum_site_args(sh, "each") != 0;
      case mrb::OP_ARRAY: case mrb::OP_HASH:
        if (a > r) continue;
        return r < a + (nx.op == mrb::OP_HASH ? 2 : 1) * nx.args[1];
      case mrb::OP_ARYPUSH: case mrb::OP_HASHADD:
        if (a > r) continue;
        return r > a && r <= a + (nx.op == mrb::OP_HASHADD ? 2 : 1) * nx.args[1];
      default:
        if ((nx.op == mrb::OP_BLOCK || is_load_or_move(nx.op)) && a != r) continue;
        if (nx.op == mrb::OP_GETCONST && a > r) continue;
        return false;
    }
  }
  return false;
}

// Whether the receiver register of the call at insns[idx] is self: the nearest instruction before the call that sets it is a
// LOADSELF, and no jump from outside that range lands in it. The arguments between (a call, a ternary) use higher registers.
// A private method may be called on self (`self.value = n + 1`, Ruby 2.7 and later).
bool self_receiver(const std::vector<mrb::Insn> &insns, std::size_t idx, unsigned reg) {
  std::size_t j = idx;
  bool found = false;
  while (j-- > 0) {
    const mrb::Insn &w = insns[j];
    if (is_jump_op(w.op) || ext_prefix(w) || w.args.empty()) continue;
    if (w.args[0] == reg) {
      found = true;
      break;
    }
  }
  if (!found || insns[j].op != mrb::OP_LOADSELF) return false;
  const std::size_t from = insns[j].pc, to = insns[idx].pc;
  for (const mrb::Insn &jmp : insns) {
    if (!is_jump_op(jmp.op) || (jmp.pc > from && jmp.pc < to)) continue;
    const std::uint32_t off = (jmp.op == mrb::OP_JMP || jmp.op == mrb::OP_JMPUW) ? jmp.args.at(0) : jmp.args.at(1);
    const std::size_t target = jump_target(jmp, s16(off));
    if (target > from && target <= to) return false;
  }
  return true;
}

// The name a send's first argument register reg holds when a LOADSYM or a STRING loaded it before the call (`obj.send(:foo)`,
// `obj.public_send("foo")`), as the name in `name`: true only when every path to the call runs that load. The load is the
// nearest instruction before the call that sets reg; the instructions between it and the call are not jumps and set only
// registers above reg (a write to reg or below could be a multi-register write from there), and no jump lands on them.
// Otherwise false, and the call dispatches on the name's value at run time (lower_send_family).
bool literal_name(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t idx, unsigned reg,
                  std::string &name) {
  std::size_t j = idx;
  bool found = false;
  while (j-- > 0) {
    const mrb::Insn &w = insns[j];
    if (is_jump_op(w.op) || ext_prefix(w) || w.args.empty()) continue;
    if (w.args[0] == reg) {
      found = true;
      break;
    }
  }
  if (!found) return false;
  const mrb::Insn &ld = insns[j];
  if (ld.op != mrb::OP_LOADSYM && ld.op != mrb::OP_SYMBOL && ld.op != mrb::OP_STRING && ld.op != mrb::OP_FSTRING) return false;
  for (std::size_t t = j + 1; t < idx; ++t) {
    const mrb::Insn &m = insns[t];
    if (is_jump_op(m.op)) return false;
    if (ext_prefix(m) || m.args.empty()) continue;
    if (m.args[0] <= reg) return false;
  }
  for (const mrb::Insn &in : insns) {
    if (!is_jump_op(in.op)) continue;
    const std::uint32_t off = (in.op == mrb::OP_JMP || in.op == mrb::OP_JMPUW) ? in.args.at(0) : in.args.at(1);
    const std::size_t target = jump_target(in, s16(off));
    if (target > ld.pc && target <= insns[idx].pc) return false;
  }
  if (ld.op == mrb::OP_LOADSYM) {
    name = sym_at(irep, ld.args.at(1), ld.pc);
  } else {
    const mrb::Pool &k = pool_at(irep, ld.args.at(1), ld.pc);
    if (k.kind != mrb::Pool::Kind::Str) return false;
    name = k.s;
  }
  return true;
}

// The loads that set reg on every path to the call insns[idx] (defs: their indices): false when a path reaches the
// entry (a parameter, unset), a catch handler (the program has any: a path can enter it from any instruction), or any
// other write of reg or of a lower register, which could be a multi-register write. A superset of the paths (the
// fall-through of a jump) only adds defs, so it is sound. The same proof as bc2cpp's names_at
// (tools/bc2cpp/block_self_world.rb), whose computed send refuses a name it cannot prove.
bool reaching_loads(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t idx, unsigned reg,
                    std::vector<std::size_t> &defs) {
  if (!irep.catches.empty()) return false;
  std::map<std::size_t, std::size_t> index_of_pc;
  for (std::size_t i = 0; i < insns.size(); ++i) index_of_pc[insns[i].pc] = i;
  // jumps_to[j]: the jump instructions that land on insns[j]
  std::vector<std::vector<std::size_t>> jumps_to(insns.size());
  for (std::size_t p = 0; p < insns.size(); ++p) {
    const mrb::Insn &jp = insns[p];
    if (!is_jump_op(jp.op)) continue;
    const std::uint32_t off = (jp.op == mrb::OP_JMP || jp.op == mrb::OP_JMPUW) ? jp.args.at(0) : jp.args.at(1);
    const auto it = index_of_pc.find(jump_target(jp, s16(off)));
    if (it != index_of_pc.end()) jumps_to[it->second].push_back(p);
  }
  std::vector<bool> seen(insns.size(), false);
  std::vector<std::size_t> todo{idx};  // instructions whose predecessors are still to be read
  while (!todo.empty()) {
    const std::size_t j = todo.back();
    todo.pop_back();
    if (j == 0) return false;
    std::vector<std::size_t> preds = jumps_to[j];
    preds.push_back(j - 1);
    for (const std::size_t p : preds) {
      if (seen[p]) continue;
      seen[p] = true;
      const mrb::Insn &w = insns[p];
      if (is_jump_op(w.op) || ext_prefix(w) || w.args.empty() || w.args[0] > reg) {
        todo.push_back(p);
        continue;
      }
      if (w.args[0] != reg) return false;
      defs.push_back(p);
    }
  }
  return !defs.empty();
}

// The Symbol and String names reg holds at the call insns[idx] when every load that reaches it is one of them
// (`obj.send(flag ? :a : :b)`): the names of reaching_loads' defs, else false.
bool reaching_names(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t idx, unsigned reg,
                    std::set<std::string> &names) {
  std::vector<std::size_t> defs;
  if (!reaching_loads(irep, insns, idx, reg, defs)) return false;
  for (const std::size_t p : defs) {
    const mrb::Insn &w = insns[p];
    if (w.op == mrb::OP_LOADSYM) {
      names.insert(sym_at(irep, w.args.at(1), w.pc));
    } else if (w.op == mrb::OP_STRING || w.op == mrb::OP_FSTRING) {
      const mrb::Pool &k = pool_at(irep, w.args.at(1), w.pc);
      if (k.kind != mrb::Pool::Kind::Str) return false;
      names.insert(k.s);
    } else {
      return false;
    }
  }
  return !names.empty();
}

// Whether the receiver of the call insns[idx] in R[reg] is self on every path: every load that reaches it is LOADSELF.
bool reaching_self(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t idx, unsigned reg) {
  std::vector<std::size_t> defs;
  if (!reaching_loads(irep, insns, idx, reg, defs)) return false;
  for (const std::size_t p : defs) {
    if (insns[p].op != mrb::OP_LOADSELF) return false;
  }
  return true;
}

// Moves the arguments of a send down one register (R[a+2] .. R[a+n] and the block after them to R[a+1] ..), over its name: a
// call of n counts the name, so after the move the call is of the method with receiver R[a] and n-1 arguments.
void drop_name(Ctx &c, unsigned a, unsigned n, bool has_blk) {
  const unsigned last = a + n + (has_blk ? 1 : 0);
  for (unsigned r = a + 2; r <= last; ++r) c.line("(copy " + vsize() + " " + c.reg(r - 1) + " " + c.reg(r) + ")");
}

// The builtins lower_send runs for a name with n arguments, without a block or keywords (zero_arg_method, binary_method,
// reflection_method, mod_query_method, str1_method, str_chomp_method, str_idx_method, acc_method in their ranges, <<,
// round, join with a separator, and new): the candidates of a dynamic name that are not program methods.
// The methods of mrbbc_set_send (by name, at run time): Ruby 4.0's core Set (add, add?, delete?, subset?, superset?, ...),
// to_set, eql?, Array#union/difference/intersection, and Mutex's and Monitor's (synchronize with a block, lock, unlock, ...)
// of a program on one thread; whether the call's shape is one of theirs.
bool set_send_method(const std::string &name, unsigned n, unsigned k, bool has_blk) {
  if (k != 0 || n == 15) return false;
  if (name == "synchronize" || name == "mon_synchronize") return n == 0 && has_blk;
  if (has_blk) return name == "to_set" && n == 0;
  if (name == "to_set" || name == "lock" || name == "unlock" || name == "try_lock" || name == "locked?" ||
      name == "owned?" || name == "mon_enter" || name == "mon_exit" || name == "mon_try_enter" || name == "mon_locked?" ||
      name == "mon_owned?" || name == "mon_initialize" || name == "num_waiting")
    return n == 0;
  if (name == "enq") return n == 1;
  if (name == "deq") return n <= 1;
  if (name == "add" || name == "add?" || name == "delete?" || name == "subset?" || name == "superset?" ||
      name == "proper_subset?" || name == "proper_superset?" || name == "disjoint?" || name == "subtract" ||
      name == "eql?")
    return n == 1;
  if (name == "union" || name == "difference" || name == "intersection") return n <= 14;
  return false;
}

bool pathname_send_method(const std::string &name, unsigned n, unsigned k, bool has_blk) {
  if (has_blk || k != 0 || n == 15) return false;
  if (name == "dirname" || name == "parent" || name == "extname" || name == "realpath" || name == "cleanpath" ||
      name == "to_path" || name == "exist?" || name == "readable?" || name == "writable?" ||
      name == "executable?" || name == "delete" || name == "unlink" || name == "mkpath" || name == "absolute?" ||
      name == "relative?" || name == "root?")
    return n == 0;
  if (name == "basename" || name == "expand_path") return n <= 1;
  if (name == "relative_path_from") return n == 1;
  if (name == "join") return n >= 1;
  return false;
}

bool lowered_builtin(const std::string &name, unsigned n) {
  int code = 0, op = 0, which = 0;
  if (n == 0 && (zero_arg_method(name, code) || str_mut_method(name, which))) return true;
  if (n == 1 && (binary_method(name, op) || reflection_method(name, which) || mod_query_method(name, which) ||
                 str1_method(name, which) || name == "<<" || name == "key?"))
    return true;
  int acode = 0;
  unsigned alo = 0, ahi = 0;
  if (acc_method(name, acode, alo, ahi) && n >= alo && n <= ahi) return true;
  if ((name == "round" || name == "scrub" || name == "scrub!") && n <= 1) return true;
  if (name == "join" && n <= 1) return true;
  if ((name == "chomp" || name == "chomp!") && n <= 1) return true;
  if (n >= 1 && n <= 2 && str_idx_method(name, which)) return true;
  if (n >= 1 && n <= 2 && str_just_method(name, which)) return true;
  if (n == 2 && name == "setbyte") return true;
  if (n == 3 && name == "bytesplice") return true;
  if (n == 2 && name == "const_defined?") return true;
  if (name == "tap" && n == 0) return true;
  if (name == "start_with?" || name == "end_with?") return true;
  // private, public and protected of names (mrbbc_mod_op: a class's or a singleton class value's), as `send(visibility, name)`
  if (n == 1 && (name == "private" || name == "public" || name == "protected")) return true;
  return name == "new" && n < 15;
}

// A Hash default proc (Hash.new { }) outlives the call that makes it, while its block is a closure of the frame that made it
// (mrbbc_block). The block is closed when its body needs no such frame: it reads and writes no local of that frame
// (GETUPVAR, SETUPVAR), yields to none (BLKPUSH), makes no block (BLOCK) and leaves by no RETURN_BLK or BREAK. Its unwind
// checks compare the frame's address only (mrbbc_unwind_take), so a stale address is never read.
// Whether a default proc of Hash.new (or the block of Array.new) can be the block: it returns, breaks and passes the block of
// its creator through no more than a block can. Its reads and writes of the creator's locals and its own blocks are fine: the
// creator's frame is on the heap (makes_frame_closure), and the closure owns it (mrbbc_clo_own_top, mrbbc_clo_own_nested).
bool hash_default_closed(const mrb::Irep &body) {
  for (const mrb::Insn &in : decode_lowered(body)) {
    if (in.op == mrb::OP_BLKPUSH || in.op == mrb::OP_RETURN_BLK || in.op == mrb::OP_BREAK) return false;
  }
  return true;
}

// Whether the block of the SENDB at insns[idx] is closed (hash_default_closed): the nearest BLOCK before it that writes R[blk].
// A block that is not made by a BLOCK before the call (a block passed from a yield) is not closed.
bool send_block_closed(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t idx, unsigned blk) {
  for (std::size_t j = idx; j-- > 0;) {
    const mrb::Insn &p = insns[j];
    if (p.op == mrb::OP_BLOCK && !p.args.empty() && p.args[0] == blk) return hash_default_closed(child_at(irep, p.args[1], p.pc));
  }
  return false;
}

// The methods of CRuby's uri library that a program reading the constant URI (or calling URI(...)) has lowered, with n
// arguments (mrbbc_uri_send): the module's (URI.parse, join, the www-form codecs, regexp), URI::DEFAULT_PARSER's (escape,
// unescape, make_regexp) and a URI's readers and setters. path, to_s, ==, +, merge, merge! and a one-argument join are the
// generic builtins' (the runtime hands a URI receiver to the URI code). A program without URI keeps these names refused: a
// request's host or a configuration's port is no URI. A URI's user (its reader) is not lowered: in Discourse that name is
// a User's far more often than a URI's.
bool uri_method(const std::string &name, unsigned n) {
  static const char *const readers[] = {"scheme", "host", "hostname", "port", "password", "userinfo", "query",
                                        "fragment", "opaque", "request_uri", "absolute?", "absolute", "relative?",
                                        "hierarchical?", "normalize", "normalize!", "default_port", "authority", "origin",
                                        "to_str", "decoded_user", "decoded_password"};
  static const char *const setters[] = {"scheme=", "host=", "hostname=", "port=", "path=", "query=", "fragment=",
                                        "user=", "password=", "userinfo=", "opaque="};
  static const char *const codecs[] = {"encode_www_form", "encode_www_form_component", "decode_www_form",
                                       "decode_www_form_component", "encode_uri_component", "decode_uri_component",
                                       "escape", "unescape"};
  if (n == 0) {
    for (const char *r : readers)
      if (name == r) return true;
  }
  if (n == 1) {
    for (const char *w : setters)
      if (name == w) return true;
  }
  if (n == 1 || n == 2) {
    for (const char *w : codecs)
      if (name == w) return true;
  }
  if (n == 1 && name == "parse") return true;
  if (n <= 1 && (name == "regexp" || name == "make_regexp")) return true;
  return n >= 2 && n <= 14 && name == "join";
}

// R[a] = R[a].name(R[a+1] .. R[a+n]) with an explicit receiver (SEND0, SEND, and SENDB with the block in R[a+n+1]). The
// program's methods of the name are looked up on the receiver's class (mrbbc_find_send), one branch per method of the name; when the
// receiver has none of them, the builtin of the name runs (new, and the SEND0 and binary methods), or else NoMethodError.
// Lookup enforces visibility for explicit receiver calls, including the program's top-level methods.
// define_method(name) { ... } (or define_method(name, body)) and define_singleton_method (singleton) on the receiver R[a],
// the name in R[a+1] (mrbbc_define_method; the program defines no method of that name). A literal block (Shared::dm_sites)
// gives the method's arity, read from its parameters; any other body (a block value, a lambda) is the runtime's (-1). vis is
// the visibility slot of the body (a class body's own; "(const long 0)" for public). The value is the name's Symbol.
void lower_define_method(Ctx &c, Shared &sh, const mrb::Insn &in, const std::string &name, unsigned a, unsigned n,
                         bool has_blk, bool singleton, const std::string &vis) {
  auto refuse = [&](const std::string &why) {
    throw Refused("refused: " + std::string(in.name) + " of method '" + name + "' " + why + " (pc " + std::to_string(in.pc) +
                  ")");
  };
  const auto stat = sh.static_dm.find({&c.irep, in.pc});
  if (stat != sh.static_dm.end()) {
    // a static define_method (static_dm_body): its def row in the class body's table, as a def's (how 0), and its name
    // as the call's value
    const mrb::Irep &body = *stat->second;
    Params bp;
    body_params(body, bp);
    const std::string mname = sh.method_names.at(&body);
    const std::vector<DefRow> rows{{mname, number_of(sh.method_ids, body, "method"), bp.req + bp.post,
                                    bp.rest != 0 ? -1L : bp.len(), static_cast<int>(bp.kd) | (fast_params(bp) ? 2 : 0)}};
    // (static_dm_body checked the counts and the flags; the method's number is known only now, and a program with more
    // than a row's 14 bits of methods defines it as a def in a class body does: mrbbc_def_in_mode)
    if (def_row_fits(rows[0])) {
      c.line(def_rows_call(c, sh, 0, rows, "$\"visibility\""));
    } else {
      c.line("(eval (call void &\"" + sym_str_fn("mrbbc_def_in_mode") + "\" " + c.reg(0) + " " + sym_str_arg(sh, mname) +
             " (const int " + num(rows[0].id) + ") (const long " + num(rows[0].min) + ") (const long " + num(rows[0].max) +
             ") (const int " + num(rows[0].flags) + ") $\"visibility\"))");
    }
    c.line("(eval (call void &\"" + sym_str_fn("mrbbc_sym") + "\" " + c.reg(a) + " " + sym_str_arg(sh, mname) + "))");
    return;
  }
  if (sh.dm_id < 0) throw std::runtime_error("malformed: define_method without its body (pc " + std::to_string(in.pc) + ")");
  const unsigned body = has_blk ? block_reg(a, n, 0) : a + 2;
  long min = -1, max = -1;
  bool kd = false;  // the literal block has keyword parameters: the call's keywords are its (mrbbc_dm_kw)
  auto site = sh.dm_sites.find({&c.irep, in.pc});
  if (site != sh.dm_sites.end()) {
    Params lp;
    const std::vector<mrb::Insn> &b = decode_lowered(*site->second);
    const bool enter = !b.empty() && b[0].op == mrb::OP_ENTER;
    if (enter && !body_params(*site->second, lp)) refuse("with a block whose parameters are not read is not lowered yet");
    if (lp.noblock) refuse("with a block of a &nil parameter is not lowered yet");
    min = lp.req + lp.post;
    max = lp.rest != 0 ? -1 : lp.len();
    kd = lp.kd != 0 || lp.kdict;
  }
  const std::string shadow = sh.dm_dynamic ? "@\"mrbbc_dyn_shadow\"" : "(const long 0)";
  c.line("(eval (call void &\"mrbbc_define_method\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " " + c.reg(body) +
         " (const int " + num(sh.dm_id) + ") (const long " + num(min) + ") (const long " + num(max) + ") (const int " +
         num((singleton ? 1 : 0) | (kd ? 2 : 0)) + ") " + vis + " " + shadow + "))");
}

// FILE_READ_IO: the runtime's methods of a File that File.open read whole (mrbrt.c's file_io_methods). Their ids are no program
// method's, so a call of one that dispatches hands its id to mrbbc_native_user_call, as a native method's does.
bool file_io_read(const std::string &name) {
  static const std::set<std::string> names = {"getbyte", "readbyte", "eof?", "eof",  "pos",      "tell",
                                              "pos=",    "seek",     "size", "read", "readline", "each_line", "getc"};
  return names.count(name) != 0;
}
// Whether the lookup of the name may answer a number of the runtime's own: file_io_read's, or in a program with WeakRefs the call
// a WeakRef passes to its object (weakref_id, mrbrt.c)
bool runtime_id(const Shared &sh, const std::string &name) { return sh.weakref || file_io_read(name); }

// A self call of a name in a method of a class binds to the one method of that name in the program
// with no lookup, when every condition below holds (the proof; the code is the caller's `id` set to the method's number):
//  - the caller is an instance method of a class body (not a block, which may run under instance_eval), and the target is
//    an instance method of the same class body (lexical scope equal), not pruned;
//  - the name has no other definition: methods_named, a run-time attr (dyn_*) and define_method (dm_id) give one number;
//  - no class or module of the same last name may be a subclass or include point (direct_no_subclass): a superclass
//    expression that is not a constant disables the rule, and so does any Class.new with an argument;
//  - no alias of the name (direct_no_bind: ALIAS, or alias_method of two literal names), and the program has no other
//    alias_method, refinement, prepend, extend, eval or method removal
//    (direct_disabled), so the lookup from self (its class or the class's instances) reaches the method first.
// The receiver of a self call in a method is an instance of its class: nothing else can be between it and the method.
std::string last_name_segment(const std::string &scope) {
  const std::size_t p = scope.find_last_of(":|");
  return p == std::string::npos ? scope : scope.substr(p + 1);
}

void direct_static_prepare(Shared &sh, const mrb::Irep &root) {
  sh.root_irep = &root;
  {
    const std::vector<mrb::Insn> &rinsns = decode_lowered(root);
    std::vector<std::pair<std::size_t, std::size_t>> skips;
    for (const mrb::Insn &in : rinsns) {
      if (!is_jump_op(in.op)) continue;
      const std::uint32_t off = (in.op == mrb::OP_JMP || in.op == mrb::OP_JMPUW) ? in.args.at(0) : in.args.at(1);
      const std::size_t to = jump_target(in, s16(off));
      if (to > in.pc) skips.push_back({in.pc, to});
    }
    for (const mrb::Catch &h : root.catches) {
      if (h.target > h.begin) skips.push_back({h.begin, h.target});
    }
    auto mark_blocks = [&](auto &self, const mrb::Irep &blk, std::size_t pc) -> void {
      auto it = sh.root_block_pc.find(&blk);
      if (it == sh.root_block_pc.end() || pc < it->second) sh.root_block_pc[&blk] = pc;
      for (const mrb::Irep &sub : blk.reps) self(self, sub, pc);
    };
    for (const mrb::Insn &in : rinsns) {
      if (in.op == mrb::OP_TDEF && in.args.size() >= 2 && in.args[1] < root.syms.size()) {
        bool skipped = false;
        for (const auto &s : skips) {
          if (s.first < in.pc && in.pc < s.second) { skipped = true; break; }
        }
        if (!skipped) {
          const std::string name = sym_at(root, in.args[1], in.pc);
          sh.top_def_pc.emplace(name, in.pc);
        }
      } else if ((in.op == mrb::OP_BLOCK || in.op == mrb::OP_LAMBDA || in.op == mrb::OP_METHOD) &&
                 in.args.size() >= 2 && in.args[1] < root.reps.size()) {
        mark_blocks(mark_blocks, root.reps[in.args[1]], in.pc);
      }
    }
  }
  static const std::set<std::string> disabling = {"refine",   "using",        "prepend",     "extend",       "eval",
                                                  "instance_eval", "class_eval", "module_eval", "remove_method",
                                                  "undef_method",  "singleton_class"};
  // The String eval forms lower to mrbbc_eval_string, which raises NotImplementedError, so they never redefine a method;
  // they cannot invalidate the table proof. Only a block form runs code, so the disabling set applies to those.
  auto raising_eval = [&sh](const mrb::Insn &in, const std::string &name) {
    const bool has_blk = in.op == mrb::OP_SENDB || in.op == mrb::OP_SSENDB;
    return !has_blk && (name == "eval" || name == "instance_eval" || name == "class_eval" || name == "module_eval") &&
           sh.defined.count(name) == 0;
  };
  // MIXIN_ONLY: these change which of two methods of a name a receiver finds, but give a name no method of their own. A name
  // with one def in the program keeps it (sole_self_target). When only prepend/extend appear (direct_pure_mixin_only), a name
  // that no module body (nor core module) defines as an instance method cannot be added or overridden by prepend/extend, so
  // bindable_name still holds for it.
  static const std::set<std::string> mixing = {"prepend", "extend", "instance_eval", "class_eval", "module_eval", "singleton_class"};
  static const std::set<std::string> pure_mixing = {"prepend", "extend"};
  bool mixes = false, other_mixes = false;
  bool class_const = false, new_with_arg = false, alias_method_def = false, alias_method_call = false;
  for (const mrb::Irep *irep : irep_tree(root)) {
    const std::vector<mrb::Insn> &insns = decode_lowered(*irep);
    const auto lexical_scope = sh.lexical.find(irep);
    std::string vis_scope = lexical_scope == sh.lexical.end() ? std::string() : lexical_scope->second;
    for (char &ch : vis_scope) {
      if (ch == '|') ch = ':';
    }
    bool jumps = false, hidden = false, bare_hides = false;
    for (const mrb::Insn &w : insns) {
      jumps = jumps || w.op == mrb::OP_JMP || cond_jump(w.op);
    }
    for (std::size_t i = 0; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      if ((in.op == mrb::OP_SSEND || in.op == mrb::OP_SEND || in.op == mrb::OP_SSENDB || in.op == mrb::OP_SENDB) &&
          sym_at(*irep, in.args[1], in.pc) == "include")
        sh.include_calls = true;
      if (in.op == mrb::OP_SSEND0 || in.op == mrb::OP_SSEND) {
        const std::string name = sym_at(*irep, in.args[1], in.pc);
        const unsigned n = in.op == mrb::OP_SSEND0 ? 0 : (in.args[2] & 0x0f);
        if (n == 0 && (name == "private" || name == "protected" || name == "module_function")) hidden = bare_hides = true;
        if (n == 0 && name == "public") hidden = false;
        if (hidden && (name == "attr_reader" || name == "attr_writer" || name == "attr_accessor" || name == "attr")) {
          for (unsigned arg = 1; arg <= n && n < 15; ++arg) {
            for (std::size_t j = i; j-- > 0;) {
              if (insns[j].args.empty() || insns[j].args[0] != in.args[0] + arg) continue;
              if (insns[j].op == mrb::OP_LOADSYM) {
                const std::string attr = sym_at(*irep, insns[j].args[1], insns[j].pc);
                sh.hidden_methods.insert({vis_scope, attr});
                sh.hidden_methods.insert({vis_scope, attr + "="});
              } else {
                sh.visibility_complex.insert(vis_scope);
              }
              break;
            }
          }
          if (n >= 15) sh.visibility_complex.insert(vis_scope);
        }
      } else if (hidden && (in.op == mrb::OP_TDEF || in.op == mrb::OP_DEF)) {
        sh.hidden_methods.insert({vis_scope, sym_at(*irep, in.args.at(1), in.pc)});
      }
      if (bare_hides && jumps) sh.visibility_complex.insert(vis_scope);
      switch (in.op) {
        case mrb::OP_CLASS: {
          // the superclass R[a+1]: LOADNIL (none), or a constant whose last name a subclass would name
          const unsigned sup = in.args[0] + 1;
          bool known = false;
          for (std::size_t j = i; j-- > 0 && i - j <= 6 && !known;) {
            const mrb::Insn &w = insns[j];
            if (w.args.empty() || w.args[0] != sup) continue;
            known = true;
            if (w.op == mrb::OP_LOADNIL) break;
            if (w.op == mrb::OP_GETCONST || w.op == mrb::OP_GETMCNST) {
              sh.direct_no_subclass.insert(sym_at(*irep, w.args[1], w.pc));
            } else {
              sh.direct_disabled = true;
            }
          }
          if (!known) sh.direct_disabled = true;
          break;
        }
        case mrb::OP_MODULE:
          sh.direct_no_subclass.insert(sym_at(*irep, in.args[1], in.pc));
          break;
        case mrb::OP_RETSELF:
          // (class << x; self; end): the singleton class as a value, as singleton_class gives it
          if (sh.sclass_bodies.count(irep) != 0) sh.direct_disabled = true;
          break;
        case mrb::OP_ALIAS:
          sh.direct_no_bind.insert(sym_at(*irep, in.args[0], in.pc));
          break;
        case mrb::OP_UNDEF:
          sh.direct_disabled = true;
          break;
        case mrb::OP_TDEF: case mrb::OP_SDEF: case mrb::OP_DEF: {
          const std::string dname = sym_at(*irep, in.args.at(1), in.pc);
          alias_method_def = alias_method_def || dname == "alias_method";
          if (in.op != mrb::OP_SDEF &&
              (sh.module_bodies.count(irep) != 0 || sh.class_blocks.count(irep) != 0 || sh.class_ids.count(irep) == 0))
            sh.module_defined_names.insert(dname);
          break;
        }
        case mrb::OP_SETCONST: case mrb::OP_SETMCNST: {
          // a constant bound to another class (C = D): a subclass through C is a subclass of D, so D's name is poisoned
          for (std::size_t j = i; j-- > 0 && i - j <= 6;) {
            if (insns[j].args.empty() || insns[j].args[0] != in.args[0]) continue;
            if (insns[j].op == mrb::OP_GETCONST || insns[j].op == mrb::OP_GETMCNST)
              sh.direct_no_subclass.insert(sym_at(*irep, insns[j].args[1], insns[j].pc));
            break;
          }
          break;
        }
        case mrb::OP_GETCONST:
          if (sym_at(*irep, in.args[1], in.pc) == "Class") class_const = true;
          break;
        case mrb::OP_SEND: case mrb::OP_SENDB: case mrb::OP_SSEND: case mrb::OP_SSENDB:
        case mrb::OP_SEND0: case mrb::OP_SSEND0: {
          // (a literal send of a declaration is that declaration: call_shape)
          const CallShape cs = call_shape(*irep, insns, i);
          const std::string &name = cs.name;
          const unsigned n = cs.n, k = cs.k, base = cs.base;
          const bool self_call = cs.self_call && in.op != mrb::OP_SSENDB;
          if (disabling.count(name) != 0 && !raising_eval(in, name)) {
            if (pure_mixing.count(name) != 0) mixes = true;
            else if (mixing.count(name) != 0) mixes = other_mixes = true;
            else sh.direct_disabled = true;
          }
          if (self_call && (sh.module_bodies.count(irep) != 0 || sh.class_blocks.count(irep) != 0) &&
              (name == "attr_reader" || name == "attr_writer" || name == "attr_accessor" || name == "attr")) {
            for (const std::string &an : attr_names(*irep, insns, i)) {
              if (name != "attr_writer") sh.module_defined_names.insert(an);
              if (name == "attr_writer" || name == "attr_accessor") sh.module_defined_names.insert(an + "=");
            }
          }
          if (name == "alias_method") {
            // two literal names on self are an ALIAS (collect lists them in sh.aliases); any other form names no alias here
            alias_method_call = true;
            std::string fresh, old;
            if (self_call && n == 2 && k == 0 && alias_method_names(*irep, insns, i, fresh, old))
              sh.direct_no_bind.insert(fresh);
            else
              sh.direct_disabled = true;
          }
          // a send of a name known only at run time may be an extend, a prepend or an alias_method (concurrent-ruby's ReInclude)
          // (an explicit receiver and a name with an argument: `mod.send(method, module)`)
          if ((name == "send" || name == "__send__" || name == "public_send") && (in.op == mrb::OP_SEND || in.op == mrb::OP_SENDB)) {
            std::string lit;
            if (!sh.static_mixins && (n == 15 || (n >= 2 && !literal_name(*irep, insns, i, in.args[0] + 1, lit))))
              sh.direct_disabled = true;
          }
          if (name == "new" && (n != 0 || k != 0)) new_with_arg = true;
          if (name == "private" || name == "protected" || name == "module_function" || name == "private_class_method") {
            if (n == 0 && k == 0 && self_call) {
              const auto sc = sh.lexical.find(irep);
              if (sc == sh.lexical.end() || sc->second.empty()) {
                sh.visibility_all = true;
              } else {
                std::string scope = sc->second;
                for (char &ch : scope) {
                  if (ch == '|') ch = ':';
                }
                sh.visibility_scopes.insert(scope);
              }
            } else if (n >= 1 && n < 15 && k == 0) {
              bool all_syms = true;
              for (unsigned arg = 1; arg <= n && all_syms; ++arg) {
                const unsigned reg = base + arg;
                bool found_sym = false;
                for (std::size_t j = i; j-- > 0 && i - j <= n + 10;) {
                  const mrb::Insn &w = insns[j];
                  if (is_jump_op(w.op)) break;
                  if (w.args.empty() || w.args[0] != reg) continue;
                  if (w.op == mrb::OP_LOADSYM) {
                    sh.visibility_names.insert(sym_at(*irep, w.args[1], w.pc));
                    // (a private Class#new or allocate is a singleton method the runtime runs, ALIAS_BUILTIN: a call of the name looks it up)
                    const std::string core = sym_at(*irep, w.args[1], w.pc);
                    if (core == "new" || core == "allocate") sh.native_names.insert(core);
                    found_sym = true;
                  }
                  break;
                }
                if (!found_sym) all_syms = false;
              }
              if (!all_syms) sh.visibility_all = true;
            } else {
              sh.visibility_all = true;
            }
          }
          break;
        }
        default:
          break;
      }
    }
  }
  if (class_const && new_with_arg) sh.direct_disabled = true;  // Class.new(superclass): a subclass of any class
  if (alias_method_def && alias_method_call) sh.direct_disabled = true;  // the program's own alias_method may alias any names
  if (mixes && !sh.direct_disabled) {
    sh.direct_disabled = sh.direct_mixin_only = true;
    sh.direct_pure_mixin_only = !other_mixes;
  }
}

// Receiver-class facts (type_facts): the sites the program proves to hold a class's instance or class object. The proofs:
//  - self in a method defined directly in a class body (instance_defs): an instance of that class. A def's method runs only
//    on a receiver of its class (the lookup and UnboundMethod#bind check kind_of), so this holds for every subclass too;
//  - a GETCONST at the top level of a name the program declares once, as a top-level class: the class object (a constant
//    the program assigns, or a module, is not one);
//  - Class#new of a class object: an instance of it, while the program defines or aliases no `new`.
// Any program that can rebind a method or a constant at run time (the list below) has no facts at all.
// A computed send (send, __send__ or public_send whose name no literal of the lowering gives) does
// not block the facts. Soundness: closed world (the program's code adds no method, constant or class except through the
// rebinders type_class_prepare lists) plus the runtime check: mrbbc_find_dyn refuses
// before any lookup a name that is a rebinder or not a static name, so a computed send reaches no rebinder. A literal name
// stays checked by the list; a send of any other name is not in the family.
// block_self_prepare: the blocks that may run with self set by the caller, not by the frame that created them. The closed
// world rebinds self only through the rebinding sends (instance_eval and the exec forms, define_method): a literal block
// of one of those calls runs under the receiver (or under the class it defines the method on), not under the creator's
// self, and a block not written as a literal of one of those calls, or one nested in such a block, may still be one. The
// proof that binds a block's self call to a method of the creating class relies on the block never running under another
// self, so these are named and refused rather than assumed safe. A rebinding call with no literal block anywhere in its
// body takes an arbitrary proc, so the whole program's blocks are unsafe.
void block_self_prepare(Shared &sh, const mrb::Irep &root) {
  static const std::set<std::string> rebinding = {"instance_eval", "instance_exec",
                                                  "class_eval",   "module_eval",
                                                  "class_exec",   "module_exec",
                                                  "define_method", "define_singleton_method"};
  // a depth-first walk that carries the enclosing block's unsafe flag; the irep tree and its children are scanned once
  std::vector<std::pair<const mrb::Irep *, bool>> stack{{&root, false}};
  while (!stack.empty()) {
    const std::pair<const mrb::Irep *, bool> top = stack.back();
    stack.pop_back();
    const mrb::Irep &irep = *top.first;
    const bool parent_unsafe = top.second;
    const std::vector<mrb::Insn> &insns = decode_lowered(irep);
    std::set<std::size_t> unsafe_children; // the irep-children a rebinding call takes a block of
    bool rebind_without_literal = false;   // a rebinding call with no literal block in this body
    for (std::size_t i = 0; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      if (in.op != mrb::OP_SENDB && in.op != mrb::OP_SSENDB) continue;
      if (rebinding.count(sym_at(irep, in.args[1], in.pc)) == 0) continue;
      const unsigned breg = block_reg(in.args[0], in.args[2] & 0x0fu, in.args[2] >> 4);
      const std::size_t prev = before(insns, i);
      if (prev < insns.size() && insns[prev].op == mrb::OP_BLOCK && insns[prev].args[0] == breg)
        unsafe_children.insert(insns[prev].args[1]);
      else
        rebind_without_literal = true;
    }
    if (rebind_without_literal) sh.block_unsafe_all = true;
    for (std::size_t r = 0; r < irep.reps.size(); ++r) {
      const bool unsafe = parent_unsafe || unsafe_children.count(r) != 0 || rebind_without_literal;
      const mrb::Irep *child = &irep.reps[r];
      if (unsafe) sh.block_unsafe.insert(child);
      stack.push_back({child, unsafe});
    }
  }
}

bool static_dyn_computed(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t i, const std::string &op) {
  if (!g_static_dyn_sends || (op != "send" && op != "__send__" && op != "public_send")) return false;
  std::string literal;
  return !literal_name(irep, insns, i, insns[i].args.at(0) + 1, literal);
}

// LITERAL_SEND: a send, __send__ or public_send of a literal name is the call of that name (call_shape; it is lowered as
// one, lower_send_family). It is no rebinding site for the facts when a computed send is none (static_dyn_computed) and
// the name is neither a rebinder's (`rebinding`: send(:define_method, ...) is that define_method) nor one the facts read
// at the sends that spell it (flow_guarded_name: new, instance_variable_set, a require...): a computed send may select
// any other name of the program, with any receiver and arguments, so the facts already hold with such a call in the
// program; its arguments have no kinds for the type flow (flow_refusal's send_sites).
bool flow_guarded_name(const std::string &name);  // (mrb_lower_type_flow.hpp)
bool static_literal_send(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t i, const std::string &op,
                         const std::set<std::string> &rebinding) {
  if (!g_static_dyn_sends || !g_send_guard || (op != "send" && op != "__send__" && op != "public_send")) return false;
  const CallShape cs = call_shape(irep, insns, i);
  if (cs.name == "send" || cs.name == "__send__" || cs.name == "public_send") return false;  // (no literal name)
  return rebinding.count(cs.name) == 0 && !flow_guarded_name(cs.name);
}

// Whether the program names ruby2_keywords or Hash.ruby2_keywords_hash (g_r2k), called or sent
bool r2k_program(const mrb::Irep &root) {
  for (const mrb::Irep *irep : irep_tree(root)) {
    for (const auto &s : irep->syms) {
      if (s == "ruby2_keywords" || s == "ruby2_keywords_hash") return true;
    }
  }
  return false;
}

void type_class_prepare(Shared &sh, const mrb::Irep &root) {
  g_self_fact.clear();
  g_const_set_names.clear();
  g_const_fact.clear();
  g_core_new_const.clear();
  g_ivar_pool.clear();
  g_init_ireps.clear();
  g_const_val_pool.clear();
  g_unique_ret_fact.clear();
  g_class_ret_fact.clear();
  g_new_safe = false;
  g_new_exact = false;
  g_includes.clear();
  g_prepends.clear();
  g_chain_unknown.clear();
  g_chain_unknown_global = false;
  g_reopened.clear();
  g_reopened_after_call.clear();
  g_reopened_unsafe.clear();
  g_reopened_mixin_later.clear();
  g_reopen_first_defs.clear();
  g_visibility_used = false;
  g_loads_code = false;
  g_class_chain.clear();
  g_subclass_unknown = false;
  g_ary_sub_unknown = true;
  g_ary_sub_names.clear();
  collect_gvar_aliases(root);
  g_r2k = r2k_program(root);
  if (g_module_mode) return;
  static const std::set<std::string> rebinding = {
      "eval",       "instance_eval", "class_eval", "module_eval", "class_exec", "module_exec", "instance_exec", "const_set",
      "remove_const", "const_missing", "refine",  "using",       "prepend",    "extend",      "remove_method", "undef_method",
      "alias_method", "singleton_class", "define_method", "define_singleton_method", "send", "__send__", "public_send"};
  const std::vector<const mrb::Irep *> all = irep_tree(root);
  // require, require_relative and autoload are no-ops of the lowered program (mrbbc_require: every source it runs is compiled in),
  // so only Kernel's load (a self call of a program that defines no load) may bring in code that is not compiled in
  // (MRBBC_CLOSED_REQUIRES: the build is a list of sources, every file a require names among them; a single script's require
  // may name a file the program lacks, which a self call of an undefined name then needs: the program is not closed)
  static const bool closed_requires = std::getenv("MRBBC_CLOSED_REQUIRES") != nullptr;
  static const std::set<std::string> loads_closed = {"load"};
  static const std::set<std::string> loads_open = {"require", "require_relative", "load", "autoload"};
  const std::set<std::string> &loads = closed_requires ? loads_closed : loads_open;
  bool self_loads = false;  // (x.load, Marshal's or a program's, loads no code)
  for (const mrb::Irep *irep : all) {
    for (const mrb::Insn &in : decode_lowered(*irep)) {
      if ((in.op == mrb::OP_SSEND || in.op == mrb::OP_SSEND0 || in.op == mrb::OP_SSENDB) && loads.count(sym_at(*irep, in.args[1], in.pc)) != 0)
        self_loads = true;
      if (closed_requires) {
        if ((in.op == mrb::OP_SSEND || in.op == mrb::OP_SSEND0 || in.op == mrb::OP_SSENDB) &&
            loads.count(sym_at(*irep, in.args[1], in.pc)) != 0 && sh.defined.count("load") == 0)
          g_loads_code = true;
      } else if (is_send(in.op) && loads.count(sym_at(*irep, in.args[1], in.pc)) != 0) {
        g_loads_code = true;
      }
    }
  }
  auto scope_of = [&](const mrb::Irep *irep) {
    const auto it = sh.lexical.find(irep);
    std::string scope = it == sh.lexical.end() ? std::string() : it->second;
    for (char &ch : scope) {
      if (ch == '|') ch = ':';
    }
    return scope;
  };
  std::set<std::string> class_full, module_full, assigned;  // full names; a last name the program assigns or reopens as a module
  std::set<std::string> body_seen;  // full names with a class/module body already scanned (g_reopened on the second)
  bool reads_class = false;
  std::set<std::string> setconst_names;  // last names a SETCONST/SETMCNST assigns (a module's own name is in assigned)
  // a CLASS's superclass as the program states it: kind 0 none (Object), 1 not a constant the scan reads (refused), 2 a constant
  struct SuperDecl {
    std::string full, scope, name;
    int kind;
  };
  std::vector<SuperDecl> supers;
  std::vector<std::pair<const mrb::Irep *, std::vector<mrb::Insn>>> decoded;
  for (const mrb::Irep *irep : all) {
    std::vector<mrb::Insn> insns = decode_lowered(*irep);
    const std::string scope = scope_of(irep);
    for (std::size_t i = 0; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      if (is_send(in.op)) {
        const std::string name = sym_at(*irep, in.args[1], in.pc);
        static const std::set<std::string> visibility = {"private", "protected", "public", "module_function",
                                                         "private_class_method", "public_class_method"};
        // (a literal send of one is that call: call_shape)
        if (visibility.count(name) != 0 || visibility.count(call_shape(*irep, insns, i).name) != 0) g_visibility_used = true;
        // A plain eval/instance_eval/class_eval/module_eval with no block and the program not defining eval compiles to
        // mrbbc_eval_string, a guaranteed NotImplementedError: it rebinds nothing. Only a block form can.
        const bool blockless_raising_eval = !(in.op == mrb::OP_SENDB || in.op == mrb::OP_SSENDB) &&
            (name == "eval" || name == "instance_eval" || name == "class_eval" || name == "module_eval") &&
            sh.defined.count(name) == 0;
        // alias_method of two literal names on self is an ALIAS, which the facts read from sh.aliases
        std::string fresh, old;
        const bool plain_alias = name == "alias_method" && in.op == mrb::OP_SSEND && sh.defined.count(name) == 0 &&
                                 alias_method_names(*irep, insns, i, fresh, old);
        const bool pure_mixin = sh.direct_pure_mixin_only && (name == "prepend" || name == "extend");
        if (rebinding.count(name) != 0 && !blockless_raising_eval && !plain_alias && !pure_mixin &&
            !static_dyn_computed(*irep, insns, i, name) && !static_literal_send(*irep, insns, i, name, rebinding))
          return;
      }
      // (class << x; self; end): the singleton class as a value, as a singleton_class call (rebinding)
      if (in.op == mrb::OP_RETSELF && sh.sclass_bodies.count(irep) != 0) return;
      if (in.op == mrb::OP_CLASS || in.op == mrb::OP_MODULE) {
        const std::string name = sym_at(*irep, in.args[1], in.pc);
        const std::string full = scope.empty() ? name : scope + "::" + name;
        // `class A::B`: the base is a constant chain loaded into R[a] just before the CLASS (the name is not the one scope)
        bool chain = false;
        for (std::size_t j = i; j-- > 0;) {
          if (insns[j].args.empty() || insns[j].args[0] != in.args[0]) continue;
          chain = insns[j].op == mrb::OP_GETMCNST || insns[j].op == mrb::OP_GETCONST;
          break;
        }
        if (in.op == mrb::OP_CLASS) class_full.insert(full);
        else module_full.insert(full);
        if (!body_seen.insert(full).second) g_reopened.insert(full);
        if (chain || in.op == mrb::OP_MODULE) assigned.insert(name);
        if (chain) g_const_set_names.insert(name);
        if (in.op == mrb::OP_CLASS) {
          SuperDecl sd{full, scope, std::string(), 1};
          // R[a+1] is the superclass; the nearest write of it in straight-line code (no jump between) names it
          const unsigned sup = in.args[0] + 1;
          for (std::size_t j = i; j-- > 0 && i - j <= 6 && !chain;) {
            const mrb::Insn &w = insns[j];
            if (is_jump_op(w.op)) break;
            if (w.args.empty() || w.args[0] != sup) continue;
            if (w.op == mrb::OP_LOADNIL) sd.kind = 0;
            else if (w.op == mrb::OP_GETCONST) {
              sd.kind = 2;
              sd.name = sym_at(*irep, w.args[1], w.pc);
            } else if (w.op == mrb::OP_GETMCNST) {
              std::string path = sym_at(*irep, w.args[1], w.pc);
              bool ok = false;
              for (std::size_t q = j; q-- > 0 && j - q <= 8;) {
                const mrb::Insn &u = insns[q];
                if (is_jump_op(u.op)) break;
                if (u.args.empty() || u.args[0] != sup) continue;
                if (u.op == mrb::OP_GETMCNST) {
                  path = sym_at(*irep, u.args[1], u.pc) + "::" + path;
                  continue;
                }
                if (u.op == mrb::OP_GETCONST) {
                  path = sym_at(*irep, u.args[1], u.pc) + "::" + path;
                  ok = true;
                }
                break;
              }
              if (ok) {
                sd.kind = 2;
                sd.name = path;
              }
            }
            break;
          }
          supers.push_back(sd);
        }
      }
      // (Class.new(Array): a class no CLASS states)
      if ((in.op == mrb::OP_GETCONST || in.op == mrb::OP_GETMCNST) && sym_at(*irep, in.args[1], in.pc) == "Class") reads_class = true;
      if (in.op == mrb::OP_SETCONST || in.op == mrb::OP_SETMCNST) {
        assigned.insert(sym_at(*irep, in.args[1], in.pc));
        setconst_names.insert(sym_at(*irep, in.args[1], in.pc));
        g_const_set_names.insert(sym_at(*irep, in.args[1], in.pc));
      }
    }
    decoded.emplace_back(irep, std::move(insns));
  }
  auto last = [](const std::string &scope) {
    const std::size_t p = scope.rfind(':');
    return p == std::string::npos ? scope : scope.substr(p + 1);
  };
  // A superclass constant, looked up from the scope outward (the nearest program class of that name, else a core one).
  // "?" is refused: a name the program assigns, a module, or one the lookup cannot place.
  auto resolve = [&](const std::string &name, const std::string &scope) -> std::string {
    if (const std::size_t sep = name.find("::"); sep != std::string::npos) {
      const std::string head_name = name.substr(0, sep), tail = name.substr(sep + 2);
      if (g_const_set_names.count(head_name) != 0 || g_const_set_names.count(last(tail)) != 0) return "?";
      // a module at the head: no other class or module of the program has its name, which an ancestor's could be
      if (assigned.count(head_name) != 0) {
        std::set<std::string> heads;
        for (const auto *names : {&class_full, &module_full}) {
          for (const std::string &n : *names) {
            if (last(n) == head_name) heads.insert(n);
          }
        }
        if (heads.size() != 1) return "?";
      }
      std::string prefix = scope;
      for (;;) {
        const std::string head = prefix.empty() ? head_name : prefix + "::" + head_name;
        const std::string cand = head + "::" + tail;
        if (class_full.count(cand) != 0 && module_full.count(cand) == 0) return cand;
        if (prefix.empty()) return "?";
        const std::size_t p = prefix.rfind(':');
        prefix = p == std::string::npos ? std::string() : prefix.substr(0, p);
        while (!prefix.empty() && prefix.back() == ':') prefix.pop_back();
      }
    }
    if (assigned.count(name) != 0) return "?";
    std::string prefix = scope;
    for (;;) {
      const std::string cand = prefix.empty() ? name : prefix + "::" + name;
      if (module_full.count(cand) != 0) return "?";
      if (class_full.count(cand) != 0) return cand;
      if (prefix.empty()) break;
      const std::size_t p = prefix.rfind(':');
      prefix = p == std::string::npos ? std::string() : prefix.substr(0, p);
      while (!prefix.empty() && prefix.back() == ':') prefix.pop_back();
    }
    return kCoreSuper.count(name) != 0 ? name : "?";
  };
  std::map<std::string, std::set<std::string>> sup_of;  // full name -> its superclasses ("" none, "?" refused)
  for (const SuperDecl &d : supers) {
    sup_of[d.full].insert(d.kind == 0 ? std::string() : d.kind == 1 ? std::string("?") : resolve(d.name, d.scope));
  }
  // The chain of a class: exact only when each superclass is a program class with an exact chain, or a core class whose
  // reopenings state its own superclass (or none). Memoized; a cycle or a refused link refuses the class.
  using Chain = std::optional<std::vector<std::string>>;
  std::map<std::string, Chain> chains;
  std::set<std::string> busy;
  std::function<Chain(const std::string &)> chain_of = [&](const std::string &name) -> Chain {
    const auto memo = chains.find(name);
    if (memo != chains.end()) return memo->second;
    if (busy.count(name) != 0) return std::nullopt;
    busy.insert(name);
    Chain out;
    const auto core = kCoreSuper.find(name);
    const auto sd = sup_of.find(name);
    const std::set<std::string> decls = sd == sup_of.end() ? std::set<std::string>() : sd->second;
    if (module_full.count(name) == 0 && name.find(':') == std::string::npos && core != kCoreSuper.end()) {
      bool ok = true;
      for (const std::string &d : decls) ok = ok && (d.empty() || d == core->second);
      std::vector<std::string> ch{name};
      if (ok && !core->second.empty()) {
        const Chain up = chain_of(core->second);
        ok = up.has_value();
        if (ok) ch.insert(ch.end(), up->begin(), up->end());
      }
      if (ok) out = ch;
    } else if (class_full.count(name) != 0 && module_full.count(name) == 0 && !decls.empty()) {
      std::string non_empty;
      bool ok = true;
      for (const std::string &d : decls) {
        if (d == "?") { ok = false; break; }
        if (!d.empty()) {
          if (!non_empty.empty() && non_empty != d) { ok = false; break; }
          non_empty = d;
        }
      }
      if (ok) {
        const std::string up_name = non_empty.empty() ? std::string("Object") : non_empty;
        const Chain up = chain_of(up_name);
        if (up) {
          std::vector<std::string> ch{name};
          ch.insert(ch.end(), up->begin(), up->end());
          out = ch;
        }
      }
    }
    busy.erase(name);
    chains[name] = out;
    return out;
  };
  for (const std::string &c : class_full) {
    if (module_full.count(c) != 0) continue;
    if (const Chain ch = chain_of(c)) g_class_chain[c] = *ch;
    else g_subclass_unknown = true;
  }
  g_ary_sub_unknown = g_subclass_unknown || self_loads || reads_class;
  bool ary_sub = false;
  for (const auto &[body, names] : sh.class_defined) {
    const std::string scope = scope_of(body);
    const auto ch = g_class_chain.find(scope);
    if (sh.module_bodies.count(body) != 0 || (scope != "Array" && ch != g_class_chain.end() &&
                                              std::count(ch->second.begin(), ch->second.end(), "Array") != 0))
      g_ary_sub_names.insert(names.begin(), names.end());
  }
  for (const auto &a : sh.aliases) g_ary_sub_names.insert(a.first);
  for (const auto &[c, ch] : g_class_chain) ary_sub = ary_sub || (c != "Array" && std::count(ch.begin(), ch.end(), "Array") != 0);
  if (!ary_sub) g_ary_sub_names.clear();
  // the self facts: a class body's instance method, of a class (not a module) the program declares once, exact in the gate
  for (const mrb::Irep *body : sh.instance_defs) {
    if (sh.pruned.count(body) != 0) continue;
    const std::string scope = scope_of(body);
    if (scope.empty() || class_full.count(scope) == 0 || module_full.count(scope) != 0) continue;
    // (a module of the same last name in another scope is no other class of this full name)
    if (g_const_set_names.count(last(scope)) != 0 || g_class_chain.count(scope) == 0) continue;
    // (a method of Object or of another core class the program reopens runs with nil, a number, a String... as self,
    // which are no instances in the facts' sense: `nil?` and `is_a?` of such a self are not folded; self_fact_core.rb)
    if (core_root_class(scope) || core_value_class(scope)) continue;
    g_self_fact[body] = ty_inst(fact_class(scope));
  }
  // the constants: a name with exactly one definition in the program (by last segment, over class_full and
  // module_full), read from a scope whose lexical prefixes reach it. Any other definition of the name — a nest in an
  // inner scope, an ancestor's or an included module's member — is a second full name ending in ::name, so with one
  // definition the lexical hit is the only one Ruby can find (a core or gem constant of the name is reached only when
  // no lexical scope defines it).
  std::map<std::string, std::pair<std::string, int>> ending;  // last name -> (the one full name, definitions)
  for (const std::string &full : class_full) {
    const std::size_t p = full.rfind("::");
    auto &e = ending[p == std::string::npos ? full : full.substr(p + 2)];
    e.first = full;
    e.second += 1;
  }
  for (const std::string &full : module_full) {
    const std::size_t p = full.rfind("::");
    auto &e = ending[p == std::string::npos ? full : full.substr(p + 2)];
    e.first = full;
    e.second += 1;
  }
  g_const_member.clear();
  g_const_member_mod.clear();
  for (const auto &d : decoded) {
    const std::string scope = scope_of(d.first);
    for (std::size_t i = 0; i < d.second.size(); ++i) {
      const mrb::Insn &in = d.second[i];
      if (in.op != mrb::OP_GETCONST) continue;
      const std::string name = sym_at(*d.first, in.args[1], in.pc);
      const auto e = ending.find(name);
      if (e == ending.end()) {
        if ((name == "Array" || name == "Hash" || name == "Class") &&
            setconst_names.count(name) == 0 && assigned.count(name) == 0 && g_const_set_names.count(name) == 0) {
          g_core_new_const[{d.first, in.pc}] = name == "Array" ? 3 : (name == "Hash" ? 2 : 1);
        }
        continue;
      }
      std::string full = e->second.first;
      const bool lexical = e->second.second != 1;
      if (lexical) {
        // LEXICAL_CONST: of several definitions, the one of the innermost enclosing scope that has one. The lookup asks the
        // scopes the source nests, inside out, before any ancestor's or the top level's. (Not from a scope a constant path
        // names, `class A::B`, which A does not enclose, nor a `class <<` body.)
        const auto raw = sh.lexical.find(d.first);
        if (raw == sh.lexical.end() || raw->second.find('|') != std::string::npos || raw->second.find("<<") != std::string::npos) continue;
        // (a `class A::Name` somewhere is listed under the scope it stands in, which is not its own)
        if (g_const_set_names.count(name) != 0) continue;
        full.clear();
        for (std::string pre = scope; !pre.empty() && full.empty();) {
          const std::string at = pre + "::" + name;
          if (class_full.count(at) != 0 || module_full.count(at) != 0) full = at;
          const std::size_t q = pre.rfind("::");
          pre = q == std::string::npos ? std::string() : pre.substr(0, q);
        }
        if (full.empty()) continue;
      }
      // the definition must be reachable lexically from this scope: its base ("" for a top-level name) is the scope
      // itself or one of its enclosing scopes
      const std::size_t p = full.rfind("::");
      const std::string base = p == std::string::npos ? std::string() : full.substr(0, p);
      bool reached = base.empty() || base == scope;
      for (std::string pre = scope; !reached && !pre.empty();) {
        const std::size_t q = pre.rfind(':');
        pre = q == std::string::npos ? std::string() : pre.substr(0, q);
        while (!pre.empty() && pre.back() == ':') pre.pop_back();
        reached = pre == base;
      }
      if (!reached) continue;
      // (assigned has the last name of a module too: another definition, which the lexical hit is told from by its full name)
      if (class_full.count(full) != 0 && module_full.count(full) == 0 &&
          (lexical ? setconst_names.count(name) == 0 : assigned.count(name) == 0) && g_class_chain.count(full) != 0)
        g_const_fact[{d.first, in.pc}] = ty_cls(fact_class(full));
      else if (module_full.count(full) != 0 && class_full.count(full) == 0 && setconst_names.count(name) == 0)
        g_const_fact[{d.first, in.pc}] = ty_mod(fact_class(full));
    }
  }
  // the nested classes a GETMCNST proves: A::M a program class with an exact chain and M assigned nowhere. The lookup
  // from A finds A's own M before any ancestor's, so no ancestor condition is needed; A may be a class or a module.
  for (const std::string &full : class_full) {
    const std::size_t p = full.rfind("::");
    if (p == std::string::npos) continue;
    const std::string base = full.substr(0, p), member = full.substr(p + 2);
    if (module_full.count(full) != 0 || assigned.count(member) != 0 || g_class_chain.count(full) == 0) continue;
    (void)fact_class(full);
    g_const_member[{base, member}] = full;
  }
  // and the nested modules: A::M a module of the program (no class of the name, M assigned nowhere)
  for (const std::string &full : module_full) {
    const std::size_t p = full.rfind("::");
    if (p == std::string::npos) continue;
    const std::string base = full.substr(0, p), member = full.substr(p + 2);
    if (class_full.count(full) != 0 || setconst_names.count(member) != 0) continue;  // (a module's own name is in assigned)
    (void)fact_class(full);
    g_const_member_mod[{base, member}] = full;
  }
  // The mixin lists chain_method_on walks: the include/prepend sends of each class body (sh.mixin_bodies), their
  // arguments resolved as constant paths in straight-line code. An include/prepend anywhere else (a method or block
  // body), or one whose receiver or argument does not resolve, makes its target scope (or every scope) unknown.
  {
    auto const_path = [&](const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t idx, std::uint32_t reg) {
      std::string path;
      std::size_t j = idx;
      while (j > 0) {
        const mrb::Insn &w = insns[--j];
        if (is_jump_op(w.op)) return std::string();
        if (ext_prefix(w) || w.args.empty() || w.args[0] != reg) continue;
        if (w.op == mrb::OP_GETCONST) {
          const std::string name = sym_at(irep, w.args[1], w.pc);
          return path.empty() ? name : name + "::" + path;
        }
        if (w.op == mrb::OP_GETMCNST) {
          const std::string name = sym_at(irep, w.args[1], w.pc);
          path = path.empty() ? name : name + "::" + path;
          continue;
        }
        return std::string();
      }
      return path;
    };
    auto is_mixin_send = [&](const mrb::Insn &in, const mrb::Irep &irep, std::string &call) {
      if (in.op != mrb::OP_SSEND && in.op != mrb::OP_SEND && in.op != mrb::OP_SENDB && in.op != mrb::OP_SSENDB) return false;
      if (in.args.size() < 2 || in.args[1] >= irep.syms.size()) return false;
      call = sym_at(irep, in.args[1], in.pc);
      return call == "include" || call == "prepend";
    };
    // Ruby's lexical lookup of the constant name read at a cref (scope: the include site's class, "A::B"): the program's
    // one class or module of that name, which the cref or an enclosing scope defines (A::B, then A, then the top level).
    // "" when the name has more than one definition in the program (a nearer one or an ancestor's could be the one the
    // lookup finds, and which one depends on the order the loads run in), when a SETCONST assigns the name, or when the
    // one definition is not in those scopes (the lookup would go on to the ancestors, which this scan does not follow).
    auto lexical_const = [&](const std::string &name, const std::string &scope) -> std::string {
      if (name.empty() || setconst_names.count(name) != 0) return std::string();
      std::set<std::string> defs;
      for (const std::string &full : class_full) {
        if (last(full) == name) defs.insert(full);
      }
      for (const std::string &full : module_full) {
        if (last(full) == name) defs.insert(full);
      }
      if (defs.size() != 1) return std::string();
      const std::string &def = *defs.begin();
      std::string prefix = scope;
      for (;;) {
        if ((prefix.empty() ? name : prefix + "::" + name) == def) return def;
        if (prefix.empty()) return std::string();
        const std::size_t p = prefix.rfind(':');
        prefix = p == std::string::npos ? std::string() : prefix.substr(0, p);
        while (!prefix.empty() && prefix.back() == ':') prefix.pop_back();
      }
    };
    // a constant path as const_path gives it ("A::B"): its first segment looked up lexically from scope, the rest as
    // members of the program's class or module that gives. "" when that does not resolve in the closed world.
    auto resolve_path = [&](const std::string &path, const std::string &scope) -> std::string {
      if (path.empty()) return std::string();
      const std::size_t p = path.find("::");
      const std::string head = lexical_const(path.substr(0, p), scope);
      if (head.empty()) return std::string();
      if (p == std::string::npos) return head;
      const std::string full = head + path.substr(p);
      return class_full.count(full) != 0 || module_full.count(full) != 0 ? full : std::string();
    };
    for (const auto &d : decoded) {
      std::string call;
      for (std::size_t i = 0; i < d.second.size(); ++i) {
        if (!is_mixin_send(d.second[i], *d.first, call)) continue;
        if (sh.mixin_bodies.count(d.first) == 0) {
          g_chain_unknown_global = true;
          continue;
        }
        const mrb::Insn &in = d.second[i];
        const std::string cref = scope_of(d.first);
        std::string target = cref;
        if (in.op == mrb::OP_SEND || in.op == mrb::OP_SENDB) {
          target = resolve_path(const_path(*d.first, d.second, i, in.args[0]), cref);
          if (target.empty()) {
            g_chain_unknown_global = true;
            continue;
          }
        }
        const bool zero = in.op == mrb::OP_SEND0 || in.op == mrb::OP_SSEND0;
        const unsigned n = zero ? 0 : (in.args.at(2) & 0x0f);
        bool bad = in.op == mrb::OP_SENDB || in.op == mrb::OP_SSENDB || n == 15;
        std::vector<std::string> mods;
        for (unsigned a = 1; a <= n && !bad; ++a) {
          std::string m = resolve_path(const_path(*d.first, d.second, i, in.args[0] + a), cref);
          if (!m.empty())
            mods.push_back(std::move(m));
          else
            bad = true;
        }
        if (bad) {
          g_chain_unknown.insert(target);
          continue;
        }
        // recorded in the runtime's append order (mrbbc_include/mrbbc_prepend append the arguments last-first);
        // chain_method_on walks the list backwards, as the lookup does
        auto &dst = call == "include" ? g_includes[target] : g_prepends[target];
        dst.insert(dst.end(), mods.rbegin(), mods.rend());
      }
    }
  }
  // Object.include(M) exposes M's unique constants to bare GETCONST anywhere (e.g. `class Object; include RGSS; end`
  // makes Input resolve to RGSS::Input).
  if (!g_chain_unknown_global && g_chain_unknown.count("Object") == 0) {
    // Reopened classes whose bodies are separated only by pure declarations (no executable send or backward jump)
    // cannot be observed half-defined by a method call; keep every other reopened class in g_reopened_after_call.
    static const std::set<std::string> decl_sends = {
        "attr_reader", "attr_writer", "attr_accessor", "attr", "private", "protected", "public",
        "module_function", "private_class_method", "public_class_method", "include", "alias_method",
        "require", "require_relative"};
    static const std::set<std::string> mixin_sends = {
        "include", "prepend", "extend", "alias_method", "remove_method", "undef_method"};
    int exec_epoch = 0;
    std::map<std::string, int> first_body_epoch;
    std::set<std::string> visited_bodies;
    std::function<void(const mrb::Irep *, const std::string &, bool, bool, int, bool)> scan_reopen_order =
        [&](const mrb::Irep *irep, const std::string &scope, bool in_loop, bool is_first_body, int body_epoch, bool opening) {
          const std::vector<mrb::Insn> &insns = decode_lowered(*irep);
          bool has_backedge = false;
          for (const mrb::Insn &w : insns) {
            if ((w.op == mrb::OP_JMP || w.op == mrb::OP_JMPUW) && !w.args.empty() && s16(w.args[0]) < 0) {
              has_backedge = true;
              break;
            }
            if (cond_jump(w.op) && w.args.size() >= 2 && s16(w.args[1]) < 0) {
              has_backedge = true;
              break;
            }
          }
          const bool loop = in_loop || has_backedge;
          std::size_t branch_end_pc = 0;
          for (std::size_t i = 0; i < insns.size(); ++i) {
            const mrb::Insn &in = insns[i];
            if (cond_jump(in.op) && in.args.size() >= 2) {
              const int off = s16(in.args[1]);
              if (off > 0) branch_end_pc = std::max(branch_end_pc, in.pc + static_cast<std::size_t>(off));
            } else if ((in.op == mrb::OP_JMP || in.op == mrb::OP_JMPUW) && !in.args.empty()) {
              const int off = s16(in.args[0]);
              if (off > 0 && in.pc <= branch_end_pc)
                branch_end_pc = std::max(branch_end_pc, in.pc + static_cast<std::size_t>(off));
            }
            const bool in_branch = in.pc < branch_end_pc;
            const bool in_first_epoch = is_first_body && !loop && !in_branch && exec_epoch == body_epoch && !scope.empty();
            if (in.op == mrb::OP_TDEF || in.op == mrb::OP_DEF) {
              // (REOPEN_FIRST_BODY: a def anywhere in the body that opens the class, outside a loop and a branch, is as a
              // def of a class with one body: every later body runs after it, whatever the body ran before the def)
              if (in_first_epoch || (opening && !loop && !in_branch && !scope.empty()))
                g_reopen_first_defs.insert({scope, sym_at(*irep, in.args.at(1), in.pc)});
            } else if (is_send(in.op)) {
              const CallShape cs = call_shape(*irep, insns, i);
              const std::string name = cs.name.empty() ? sym_at(*irep, in.args[1], in.pc) : cs.name;
              const bool has_blk = in.op == mrb::OP_SENDB || in.op == mrb::OP_SSENDB;
              if (!scope.empty() && !in_first_epoch && mixin_sends.count(name) != 0)
                g_reopened_mixin_later.insert(scope);
              if (in_first_epoch && cs.self_call && !has_blk && sh.defined.count(name) == 0 &&
                  (name == "attr_reader" || name == "attr_writer" || name == "attr_accessor")) {
                for (const std::string &an : attr_names(*irep, insns, i)) {
                  if (name != "attr_writer") g_reopen_first_defs.insert({scope, an});
                  if (name == "attr_writer" || name == "attr_accessor") g_reopen_first_defs.insert({scope, an + "="});
                }
              }
              if (has_blk || decl_sends.count(name) == 0 || sh.defined.count(name) != 0) ++exec_epoch;
            } else if (in.op == mrb::OP_CLASS || in.op == mrb::OP_MODULE) {
              const std::string name = sym_at(*irep, in.args[1], in.pc);
              std::string full = scope.empty() ? name : scope + "::" + name;
              bool chain = false;
              for (std::size_t j = i; j-- > 0;) {
                if (insns[j].args.empty() || insns[j].args[0] != in.args[0]) continue;
                chain = insns[j].op == mrb::OP_GETMCNST || insns[j].op == mrb::OP_GETCONST;
                break;
              }
              bool child_first = false, child_opening = false;
              int child_epoch = exec_epoch;
              if (chain) {
                ++exec_epoch;
                g_reopened_after_call.insert(full);
                g_reopened_unsafe.insert(full);
              } else {
                visited_bodies.insert(full);
                const auto [it, inserted] = first_body_epoch.emplace(full, exec_epoch);
                child_epoch = it->second;
                const bool same_epoch = !inserted && it->second == exec_epoch;
                child_first = (inserted || same_epoch) && !in_branch;
                child_opening = inserted && !in_branch;
                if (loop || (!inserted && !same_epoch)) g_reopened_after_call.insert(full);
                if (loop || in_branch) g_reopened_unsafe.insert(full);
              }
              if (i + 1 < insns.size() && insns[i + 1].op == mrb::OP_EXEC) {
                const unsigned idx = insns[i + 1].args[1];
                if (idx < irep->reps.size()) scan_reopen_order(&irep->reps[idx], full, loop, child_first, child_epoch, child_opening);
                ++i;
              }
            }
          }
          if (has_backedge) ++exec_epoch;
        };
    scan_reopen_order(&root, "", false, false, -1, false);
    for (const std::string &cls : g_reopened) {
      if (visited_bodies.count(cls) == 0 || kCoreSuper.count(cls) != 0 || cls == "Object" || cls == "BasicObject" ||
          cls == "Kernel") {
        g_reopened_after_call.insert(cls);
        g_reopened_unsafe.insert(cls);
      }
    }
  } else {
    g_reopened_after_call = g_reopened;
    g_reopened_unsafe = g_reopened;
  }
  if (!g_chain_unknown_global && g_chain_unknown.count("Object") == 0) {
    const auto obj_inc = g_includes.find("Object");
    if (obj_inc != g_includes.end() && !obj_inc->second.empty()) {
      for (const auto &d : decoded) {
        for (const mrb::Insn &in : d.second) {
          if (in.op != mrb::OP_GETCONST) continue;
          const auto key = std::make_pair(d.first, in.pc);
          if (g_const_fact.count(key) != 0) continue;
          const std::string name = sym_at(*d.first, in.args[1], in.pc);
          const auto e = ending.find(name);
          if (e == ending.end() || e->second.second != 1) continue;
          const std::string &full = e->second.first;
          const std::size_t p = full.rfind("::");
          if (p == std::string::npos) continue;
          const std::string base = full.substr(0, p);
          if (std::find(obj_inc->second.begin(), obj_inc->second.end(), base) == obj_inc->second.end()) continue;
          if (class_full.count(full) != 0 && module_full.count(full) == 0 && assigned.count(name) == 0 &&
              g_class_chain.count(full) != 0)
            g_const_fact[key] = ty_cls(fact_class(full));
          else if (module_full.count(full) != 0 && class_full.count(full) == 0 && setconst_names.count(name) == 0)
            g_const_fact[key] = ty_mod(fact_class(full));
        }
      }
    }
  }
  // Class#new: the program defines no `new`, aliases none, and leaves Class's dispatch alone
  g_new_safe = sh.defined.count("new") == 0 && sh.native_names.count("new") == 0 && sh.dm_id < 0 && sh.direct_no_bind.count("new") == 0;
  for (const auto &a : sh.aliases) {
    if (a.first == "new") g_new_safe = false;
  }
  g_new_exact = g_new_safe && !sh.direct_pure_mixin_only && sh.defined.count("allocate") == 0 &&
                sh.native_names.count("allocate") == 0 && sh.direct_no_bind.count("allocate") == 0;
  for (const auto &a : sh.aliases) {
    if (a.first == "allocate") g_new_exact = false;
  }
}

// IVAR_LAYOUT (ivar_layout_prepare): the layout of each program class's instances, fixed before the class has any
// (mrbbc_ivl_static at the EXEC of its body): every name a SETIV or an attribute writer of its own, its modules' or its
// ancestors' instance methods sets, in the order a new instance most likely sets them (its initialize first, through its
// self calls and supers), so an instance whose names fit needs no list (mrbrt.c's MObj). A name the layout misses still
// works (the object's list), and so does an order it misses (the object spills), so the scan may be approximate.
std::map<std::string, std::vector<std::string>> g_ivar_layout;  // a class's cref ("A::B") -> its names, in slot order
std::map<const mrb::Irep *, std::string> g_ivar_self;           // a method or block body -> the class its self is an instance of (or of a subclass)
std::map<std::string, std::string> g_ivar_tables;               // a cref -> the data item of its layout (ivar_layout_table)
// IVAR_MODULE: a module's instance method or block body -> the module (a method of a module has no class layout of its own:
// module_slot_hint finds the slot its receivers' layouts share), the program's modules and classes (not a module), and the
// slots module_slot_hint has worked out by (module, name)
std::map<const mrb::Irep *, std::string> g_ivar_mod_self;
std::set<std::string> g_ivar_module_names, g_ivar_program_classes;
std::map<std::pair<std::string, std::string>, long> g_module_slot_memo;

// IVAR_DIRECT: a class with a layout has a family number, its own first in the numbers of the classes below it (id..hi, a
// preorder of the program's class tree), which mrbbc_ivl_family gives the class when it takes the layout. A body of a
// method of class C whose self is in C's family reads self's slots itself (ivar_direct_guard), for the names that every
// layout of the family has in the slot C's has them (ivar_family_slot): a subclass orders its own layout, so not all are.
// Sound whatever the body's self turns out to be: the guard reads the number of the class the object has.
std::map<std::string, IvarFam> g_ivar_fam;
std::vector<std::string> g_ivar_fam_crefs;  // by id - 1
std::map<std::pair<std::string, std::string>, long> g_ivar_fam_slot;
bool ivar_direct_on() {
  return g_ivar_direct && !g_no_ic && !g_module_mode && !g_rc_heap && !g_rc_counts && word_layout() && g_pointer_bytes == 8 &&
         g_value_bytes == 8;
}
// The slot of `name` in every layout of cref's family, or -1.
long ivar_family_slot(const std::string &cref, const std::string &name) {
  const auto key = std::make_pair(cref, name);
  const auto memo = g_ivar_fam_slot.find(key);
  if (memo != g_ivar_fam_slot.end()) return memo->second;
  long slot = -1;
  const auto f = g_ivar_fam.find(cref);
  if (f != g_ivar_fam.end()) {
    const std::vector<std::string> &own = g_ivar_layout.at(cref);
    const auto at = std::find(own.begin(), own.end(), name);
    if (at != own.end()) {
      slot = at - own.begin();
      for (int id = f->second.id; id <= f->second.hi && slot >= 0; ++id) {
        const std::vector<std::string> &lay = g_ivar_layout.at(g_ivar_fam_crefs[static_cast<std::size_t>(id - 1)]);
        if (static_cast<std::size_t>(slot) >= lay.size() || lay[static_cast<std::size_t>(slot)] != name) slot = -1;
      }
    }
  }
  g_ivar_fam_slot[key] = slot;
  return slot;
}

std::string ivar_cref(std::string s) {
  for (std::size_t p = s.find('|'); p != std::string::npos; p = s.find('|', p + 2)) s.replace(p, 1, "::");
  return s;
}

// The slot of an attribute accessor's instance variable (Shared::accessors, m) in its owner class's layout, or -1. With
// --ivar-slot-hints it is passed to mrbbc_getiv_s and mrbbc_setiv_s, which check the name at that slot of the receiver's
// layout, so a subclass's instance (a layout of its own) takes the lookup. The owner is acc_owners (a class body's
// attr_reader or attr_writer; a module's accessor has no layout).
long accessor_slot(const Shared &sh, int m) {
  if (!g_no_ic || !g_sym_ids || !g_ivar_slot_hints || !g_accessor_slot_hints) return -1;
  const auto &acc = sh.accessors.at(m);
  if (g_strip_symtab && sh.keep_names.count(acc.first) != 0) return -1;
  const auto owner = sh.acc_owners.find(m);
  if (owner == sh.acc_owners.end()) return -1;
  const auto lay = g_ivar_layout.find(ivar_cref(owner->second));
  if (lay == g_ivar_layout.end()) return -1;
  const auto at = std::find(lay->second.begin(), lay->second.end(), acc.first);
  return at == lay->second.end() ? -1 : static_cast<long>(at - lay->second.begin());
}

// whether a block runs with the self of the method it is made in (not a rebinding send's block, block_self_prepare)
bool ivar_block_self(const Shared &sh, const mrb::Irep *block) {
  return !sh.block_unsafe_all && sh.block_unsafe.count(block) == 0;
}

void ivar_layout_prepare(Shared &sh, const mrb::Irep &root) {
  g_ivar_layout.clear();
  g_ivar_self.clear();
  g_ivar_fam.clear();
  g_ivar_fam_crefs.clear();
  g_ivar_fam_slot.clear();
  g_ivar_tables.clear();
  g_ivar_mod_self.clear();
  g_ivar_module_names.clear();
  g_ivar_program_classes.clear();
  g_module_slot_memo.clear();
  std::set<std::string> classes, modules;
  std::map<std::string, std::string> super_of;                          // cref -> superclass cref (a program class)
  std::map<std::string, std::vector<std::string>> includes;             // cref -> included modules, the lookup's order
  std::map<std::string, std::map<std::string, const mrb::Irep *>> defs;  // cref -> instance method name -> body
  std::map<std::string, std::map<std::string, std::string>> writers;    // cref -> attribute writer name -> its ivar
  std::map<std::string, std::vector<std::string>> own;                  // cref -> the names its own methods set, in method order
  std::map<const mrb::Irep *, std::vector<const mrb::Irep *>> blocks_of;
  for (const auto &[block, method] : sh.block_method) {
    if (ivar_block_self(sh, block)) blocks_of[method].push_back(block);
  }
  for (auto &[m, bs] : blocks_of) {
    std::sort(bs.begin(), bs.end(), [&](const mrb::Irep *a, const mrb::Irep *b) { return sh.block_ids.at(a) < sh.block_ids.at(b); });
  }
  auto cref_of = [&](const mrb::Irep *body) {
    const auto it = sh.lexical.find(body);
    return it == sh.lexical.end() ? std::string() : ivar_cref(it->second);
  };
  // the class and module bodies (an EXEC of a CLASS's or MODULE's register), each class's stated superclass, and the class
  // body each instance method is defined in
  std::map<const mrb::Irep *, std::string> stated_super;
  std::map<const mrb::Irep *, const mrb::Irep *> method_class;
  std::vector<const mrb::Irep *> scan{&root};
  scan.insert(scan.end(), sh.classes.begin(), sh.classes.end());
  std::set<const mrb::Irep *> module_bodies;
  for (std::size_t q = 0; q < scan.size(); ++q) {
    const mrb::Irep *irep = scan[q];
    const std::vector<mrb::Insn> &insns = decode_lowered(*irep);
    std::map<std::uint32_t, std::pair<int, std::string>> pending;  // a register -> its CLASS/MODULE and stated superclass
    for (std::size_t i = 0; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      if (in.op == mrb::OP_CLASS || in.op == mrb::OP_MODULE) {
        std::string sup;
        for (std::size_t j = i; in.op == mrb::OP_CLASS && (j = before(insns, j)) < insns.size();) {
          const mrb::Insn &w = insns[j];
          if (is_jump_op(w.op)) break;
          if (w.args.empty() || w.args[0] != in.args[0] + 1) continue;
          if (w.op == mrb::OP_GETCONST) sup = sym_at(*irep, w.args[1], w.pc);
          break;
        }
        pending[in.args[0]] = {in.op, sup};
      } else if (in.op == mrb::OP_EXEC && pending.count(in.args[0]) != 0) {
        const mrb::Irep *body = &child_at(*irep, in.args[1], in.pc);
        if (pending[in.args[0]].first == mrb::OP_MODULE) module_bodies.insert(body);
        else stated_super[body] = pending[in.args[0]].second;
        pending.erase(in.args[0]);
      } else if (in.op == mrb::OP_TDEF && sh.sclass_bodies.count(irep) == 0 && irep != &root) {
        method_class[&child_at(*irep, in.args[2], in.pc)] = irep;
      } else if (sh.sclass_bodies.count(irep) == 0 && irep != &root && wide_def(insns, i) != nullptr &&
                 !wide_sdef(insns, i)) {
        // Classes with >= 256 child ireps emit OP_METHOD + OP_DEF instead of OP_TDEF.
        method_class[&child_at(*irep, in.args[1], in.pc)] = irep;
      }
    }
  }
  for (const mrb::Irep *body : sh.classes) {
    if (sh.sclass_bodies.count(body) != 0) continue;
    const std::string cref = cref_of(body);
    if (cref.empty()) continue;
    (module_bodies.count(body) != 0 ? modules : classes).insert(cref);
  }
  // a constant named in scope, looked up from it outward among the program's classes and modules
  auto resolve = [&](const std::string &name, const std::string &scope) {
    std::string prefix = scope;
    for (;;) {
      const std::string cand = prefix.empty() ? name : prefix + "::" + name;
      if (classes.count(cand) != 0 || modules.count(cand) != 0) return cand;
      if (prefix.empty()) return std::string();
      const std::size_t p = prefix.rfind("::");
      prefix = p == std::string::npos ? std::string() : prefix.substr(0, p);
    }
  };
  for (const mrb::Irep *body : sh.classes) {
    if (sh.sclass_bodies.count(body) != 0) continue;
    const std::string cref = cref_of(body);
    if (cref.empty()) continue;
    const auto sup = stated_super.find(body);
    if (sup != stated_super.end() && !sup->second.empty()) {
      const std::size_t p = cref.rfind("::");
      const std::string r = resolve(sup->second, p == std::string::npos ? std::string() : cref.substr(0, p));
      if (!r.empty() && classes.count(r) != 0 && r != cref) super_of[cref] = r;
    }
    if (super_of.count(cref) == 0) {
      // Qualified superclass paths (OP_GETMCNST, e.g. `class Sub < A::B::Base`) are already resolved in g_class_chain.
      if (const auto ch = g_class_chain.find(cref); ch != g_class_chain.end() && ch->second.size() >= 2) {
        const std::string &r = ch->second[1];
        if (classes.count(r) != 0 && r != cref) super_of[cref] = r;
      }
    }
    const std::vector<mrb::Insn> &insns = decode_lowered(*body);
    for (std::size_t i = 0; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      if (in.op != mrb::OP_SSEND || in.args.size() < 3 || sym_at(*body, in.args[1], in.pc) != "include") continue;
      const unsigned n = in.args[2] & 0x0f;
      std::vector<std::string> mods;
      for (unsigned a = 1; a <= n && n != 15; ++a) {
        // the argument's constant, loaded in straight-line code before the call
        for (std::size_t j = i; (j = before(insns, j)) < insns.size();) {
          const mrb::Insn &w = insns[j];
          if (is_jump_op(w.op)) break;
          if (w.args.empty() || w.args[0] != in.args[0] + a) continue;
          if (w.op == mrb::OP_GETCONST) {
            const std::string r = resolve(sym_at(*body, w.args[1], w.pc), cref);
            if (!r.empty()) mods.push_back(r);
          }
          break;
        }
      }
      // the last module an include names is found first (as mrbbc_include appends them)
      auto &dst = includes[cref];
      dst.insert(dst.begin(), mods.begin(), mods.end());
    }
  }
  for (const auto &[site, accs] : sh.attr_sites) {
    const std::string cref = cref_of(site.first);
    for (const auto &[mname, id, writer] : accs) {
      if (!writer || sh.accessors.count(id) == 0) continue;
      writers[cref][mname] = sh.accessors.at(id).first;
      own[cref].push_back(sh.accessors.at(id).first);
    }
  }
  std::vector<const mrb::Irep *> bodies(sh.instance_defs.begin(), sh.instance_defs.end());
  std::sort(bodies.begin(), bodies.end(), [&](const mrb::Irep *a, const mrb::Irep *b) { return sh.method_ids.at(a) < sh.method_ids.at(b); });
  auto setivs = [&](const mrb::Irep *body, std::vector<std::string> &out) {
    for (const mrb::Insn &in : decode_lowered(*body)) {
      if (in.op == mrb::OP_SETIV) out.push_back(sym_at(*body, in.args[1], in.pc));
    }
  };
  for (const mrb::Irep *body : bodies) {
    if (sh.pruned.count(body) != 0 || method_class.count(body) == 0) continue;
    const std::string cref = cref_of(method_class.at(body));
    if (cref.empty() || sh.method_names.count(body) == 0) continue;
    defs[cref][sh.method_names.at(body)] = body;
    setivs(body, own[cref]);
    for (const mrb::Irep *b : blocks_of[body]) setivs(b, own[cref]);
    if (classes.count(cref) != 0 && modules.count(cref) == 0) {
      g_ivar_self[body] = cref;
      for (const mrb::Irep *b : blocks_of[body]) g_ivar_self[b] = cref;
    } else if (modules.count(cref) != 0) {
      g_ivar_mod_self[body] = cref;
      for (const mrb::Irep *b : blocks_of[body]) g_ivar_mod_self[b] = cref;
    }
  }
  g_ivar_module_names = modules;
  g_ivar_program_classes = classes;
  // the scopes a class's instances find methods in: itself, its modules, then its superclass's
  std::function<std::vector<std::string>(const std::string &, int)> chain = [&](const std::string &cref, int depth) {
    std::vector<std::string> out{cref};
    const auto inc = includes.find(cref);
    if (inc != includes.end()) out.insert(out.end(), inc->second.begin(), inc->second.end());
    const auto sup = super_of.find(cref);
    if (sup != super_of.end() && depth < 64) {
      const std::vector<std::string> up = chain(sup->second, depth + 1);
      out.insert(out.end(), up.begin(), up.end());
    }
    return out;
  };
  // Build each class's layout after its superclass so every subclass preserves its superclass's slot indices as a prefix.
  std::set<std::string> layout_done, layout_visiting;
  std::function<void(const std::string &)> build_layout = [&](const std::string &cls) {
    if (modules.count(cls) != 0 || !layout_done.insert(cls).second) return;
    if (!layout_visiting.insert(cls).second) return;
    const auto sup = super_of.find(cls);
    if (sup != super_of.end() && classes.count(sup->second) != 0 && layout_visiting.count(sup->second) == 0) {
      build_layout(sup->second);
    }
    const std::vector<std::string> mro = chain(cls, 0);
    std::vector<std::string> order;
    std::set<std::string> seen;
    auto add = [&](const std::string &name) {
      if (seen.insert(name).second) order.push_back(name);
    };
    if (sup != super_of.end()) {
      const auto sl = g_ivar_layout.find(sup->second);
      if (sl != g_ivar_layout.end()) {
        for (const std::string &n : sl->second) add(n);
      }
    }
    // the method of name found from position `from` of the chain on, and its position
    auto find = [&](const std::string &name, std::size_t from, std::size_t &at) -> const mrb::Irep * {
      for (at = from; at < mro.size(); ++at) {
        const auto d = defs.find(mro[at]);
        if (d == defs.end()) continue;
        const auto m = d->second.find(name);
        if (m != d->second.end()) return m->second;
      }
      return nullptr;
    };
    std::set<const mrb::Irep *> visited;
    std::function<void(const mrb::Irep *, std::size_t)> visit = [&](const mrb::Irep *body, std::size_t at) {
      if (!visited.insert(body).second) return;
      std::vector<const mrb::Irep *> parts{body};
      const auto bs = blocks_of.find(body);
      if (bs != blocks_of.end()) parts.insert(parts.end(), bs->second.begin(), bs->second.end());
      for (const mrb::Irep *part : parts) {
        for (const mrb::Insn &in : decode_lowered(*part)) {
          if (in.op == mrb::OP_SETIV) {
            add(sym_at(*part, in.args[1], in.pc));
          } else if (in.op == mrb::OP_SSEND || in.op == mrb::OP_SSEND0 || in.op == mrb::OP_SSENDB) {
            const std::string name = sym_at(*part, in.args[1], in.pc);
            for (const std::string &s : mro) {
              const auto w = writers.find(s);
              if (w != writers.end() && w->second.count(name) != 0) {
                add(w->second.at(name));
                break;
              }
            }
            std::size_t where = 0;
            if (const mrb::Irep *m = find(name, 0, where)) visit(m, where);
          } else if (in.op == mrb::OP_SUPER && sh.method_names.count(body) != 0) {
            std::size_t where = 0;
            if (const mrb::Irep *m = find(sh.method_names.at(body), at + 1, where)) visit(m, where);
          }
        }
      }
    };
    std::size_t where = 0;
    if (const mrb::Irep *init = find("initialize", 0, where)) visit(init, where);
    // then the names no initialize sets: the superclass's first, as its own instances order them
    for (std::size_t k = mro.size(); k-- > 0;) {
      const auto o = own.find(mro[k]);
      if (o != own.end()) for (const std::string &n : o->second) add(n);
    }
    if (order.size() > 255) order.resize(255);  // (IVL_MAX: the rest go to each object's list)
    if (!order.empty()) g_ivar_layout[cls] = order;
    layout_visiting.erase(cls);
  };
  for (const std::string &cls : classes) build_layout(cls);
  // IVAR_DIRECT: the families, a preorder of the classes with layouts under their nearest such ancestor
  std::map<std::string, std::vector<std::string>> below;
  std::vector<std::string> roots;
  for (const auto &entry : g_ivar_layout) {
    std::string up;
    int depth = 0;
    for (auto s = super_of.find(entry.first); s != super_of.end() && depth < 64; s = super_of.find(s->second), ++depth) {
      if (g_ivar_layout.count(s->second) != 0) {
        up = s->second;
        break;
      }
    }
    // (a cycle of superclass names, which no program that runs has, leaves the class a root)
    if (up.empty() || depth >= 64) roots.push_back(entry.first);
    else below[up].push_back(entry.first);
  }
  std::function<void(const std::string &)> number = [&](const std::string &cls) {
    if (g_ivar_fam.count(cls) != 0) return;
    g_ivar_fam_crefs.push_back(cls);
    const int id = static_cast<int>(g_ivar_fam_crefs.size());
    g_ivar_fam[cls].id = id;
    for (const std::string &d : below[cls]) number(d);
    g_ivar_fam[cls].hi = static_cast<int>(g_ivar_fam_crefs.size());
  };
  for (const std::string &r : roots) number(r);
}

std::string module_of_body(const mrb::Irep *body) {
  const auto it = g_ivar_mod_self.find(body);
  return it == g_ivar_mod_self.end() ? std::string() : it->second;
}

std::string module_of_accessor(const Shared &sh, int m) {
  const auto it = sh.acc_owners.find(m);
  return it == sh.acc_owners.end() ? std::string() : ivar_cref(it->second);
}

// IVAR_MODULE (module_slot_hint): an instance method or accessor of a module has no layout of its own, since any class that
// includes the module (directly, or through another module, or by a superclass) can receive it. Its instance variable `raw`
// gets a slot hint (mrbbc_getiv_s, mrbbc_setiv_s) only when the closed world shows every receiver: the program's classes
// whose ancestors include `mod`, each of them with a layout that holds `raw`, and no mixin of an unknown or core class
// (one with no layout) that could receive it. The hint is the slot most receivers have the name at (the lowest on a tie).
// A receiver whose layout has it elsewhere gets the lookup at run time, as mrbbc_getiv_s checks the slot against the
// receiver's own ROM layout, so a wrong hint costs time, never a value. Otherwise -1: the name lookup stays.
long module_slot_hint(const Shared &sh, const std::string &mod, const std::string &raw) {
  if (mod.empty() || !g_sym_ids || !g_ivar_slot_hints || (g_strip_symtab && sh.keep_names.count(raw) != 0)) return -1;
  if (g_ivar_module_names.count(mod) == 0) return -1;
  const auto memo = g_module_slot_memo.find({mod, raw});
  if (memo != g_module_slot_memo.end()) return memo->second;
  long result = -1;
  // gates: a dynamic definition, an unknown mixin, a method visibility change (module_function copies a method to the module's
  // own singleton), or a prepend, extend or eval anywhere (direct_disabled) leave the receivers unknown
  const bool gated = g_chain_unknown_global || g_subclass_unknown || !g_chain_unknown.empty() || sh.direct_disabled ||
                     sh.dm_id >= 0 || sh.dyn_names || sh.visibility_all || sh.visibility_scopes.count(mod) != 0 ||
                     !sh.visibility_names.empty();
  if (!gated) {
    // the ancestors a name adds: the name, its prepends and includes (last first), recursively
    std::function<void(const std::string &, std::set<std::string> &, int)> expand = [&](const std::string &name,
                                                                                       std::set<std::string> &out, int depth) {
      if (depth > 64 || !out.insert(name).second) return;
      if (const auto p = g_prepends.find(name); p != g_prepends.end())
        for (const std::string &m : p->second) expand(m, out, depth + 1);
      if (const auto inc = g_includes.find(name); inc != g_includes.end())
        for (const std::string &m : inc->second) expand(m, out, depth + 1);
    };
    // a mixin into a class the program does not declare (a core class, say Array) gives it a receiver with no layout
    bool core_receiver = false;
    for (const auto *lists : {&g_includes, &g_prepends}) {
      for (const auto &[target, mods] : *lists) {
        if (g_ivar_module_names.count(target) != 0 || g_ivar_program_classes.count(target) != 0) continue;
        std::set<std::string> anc;
        expand(target, anc, 0);
        core_receiver = core_receiver || anc.count(mod) != 0;
      }
    }
    std::map<long, int> votes;
    bool ok = !core_receiver;
    for (const auto &[cls, chain] : g_class_chain) {
      if (!ok) break;
      if (g_ivar_module_names.count(cls) != 0) continue;
      std::set<std::string> anc;
      for (const std::string &up : chain) expand(up, anc, 0);
      if (anc.count(mod) == 0) continue;
      const auto lay = g_ivar_layout.find(cls);
      if (lay == g_ivar_layout.end()) {
        ok = false;  // a receiver with no layout (no instance variable of its own): the lookup stays
        break;
      }
      const auto at = std::find(lay->second.begin(), lay->second.end(), raw);
      if (at == lay->second.end()) {
        ok = false;  // a receiver whose layout lacks the name: the lookup stays
        break;
      }
      ++votes[at - lay->second.begin()];
    }
    int best = 0;
    for (const auto &[slot, n] : votes) {
      if (n > best) {
        best = n;
        result = slot;
      }
    }
    if (!ok || votes.empty()) result = -1;
  }
  g_module_slot_memo[{mod, raw}] = result;
  return result;
}

// IVAR_FLAT: when a receiver of `cls` (or any subclass in the closed world) is statically guaranteed to be an MObj whose ROM
// layout has `raw` at slot `j`, return `j` so mrbbc_getiv_f/mrbbc_setiv_f can omit `name` and all runtime layout checks.
long ivar_flat_slot_cls(const Shared &sh, const std::string &cls, const std::string &raw) {
  if (!g_no_ic || g_module_mode || !g_sym_ids || !g_ivar_slot_hints) return -1;
  if (g_chain_unknown_global || g_subclass_unknown || sh.direct_disabled || sh.dm_id >= 0) return -1;
  if (sh.defined.count("allocate") != 0 || sh.native_names.count("allocate") != 0) return -1;
  if (g_strip_symtab && sh.keep_names.count(raw) != 0) return -1;
  const auto ch = g_class_chain.find(cls);
  if (ch == g_class_chain.end()) return -1;
  // Every ancestor must be a plain program class (no core C-tag super like Array/String/Exception, no native owner).
  // Reopened classes are safe: mrbbc_ivl_static installs the full merged layout on the first OP_CLASS.
  for (const std::string &anc : ch->second) {
    if (anc == "Object" || anc == "BasicObject") continue;
    if (kCoreSuper.count(anc) != 0 || anc == "Kernel") return -1;
    if (sh.native_owners.count(last_name_segment(anc)) != 0) return -1;
  }
  const long slot = ivar_family_slot(cls, raw);
  if (slot < 0) return -1;
  // Verify every subclass in g_class_chain also has a static layout with `raw` at `slot`.
  for (const auto &[sub, sub_chain] : g_class_chain) {
    if (sub == cls) continue;
    if (std::find(sub_chain.begin(), sub_chain.end(), cls) == sub_chain.end()) continue;
    if (sh.native_owners.count(last_name_segment(sub)) != 0) return -1;
    const auto lay = g_ivar_layout.find(sub);
    if (lay == g_ivar_layout.end() || static_cast<std::size_t>(slot) >= lay->second.size() ||
        lay->second[static_cast<std::size_t>(slot)] != raw)
      return -1;
  }
  return slot;
}

long ivar_flat_slot_body(const Shared &sh, const mrb::Irep &irep, const std::string &raw) {
  const auto self_cls = g_ivar_self.find(&irep);
  if (self_cls == g_ivar_self.end()) return -1;
  return ivar_flat_slot_cls(sh, self_cls->second, raw);
}

long ivar_flat_slot_accessor(const Shared &sh, int m) {
  if (!g_accessor_slot_hints) return -1;
  const auto owner = sh.acc_owners.find(m);
  if (owner == sh.acc_owners.end()) return -1;
  return ivar_flat_slot_cls(sh, ivar_cref(owner->second), sh.accessors.at(m).first);
}

long ivar_flat_slot_classes(const Shared &sh, const std::vector<std::string> &classes, const std::string &raw) {
  if (classes.empty()) return -1;
  long j = -1;
  for (std::size_t i = 0; i < classes.size(); ++i) {
    const long s = ivar_flat_slot_cls(sh, classes[i], raw);
    if (s < 0 || (i > 0 && s != j)) return -1;
    j = s;
  }
  return j;
}

long ivar_flat_slot(const Shared &sh, const Ctx &c, const mrb::Irep &irep, const std::string &raw) {
  if (c.kind == Kind::Method) {
    if (sh.instance_defs.count(&irep) == 0) return -1;
  } else if (c.kind == Kind::Block) {
    if (sh.block_unsafe_all || sh.block_unsafe.count(&irep) != 0) return -1;
    const auto f = sh.frame_owner.find(&irep);
    if (f == sh.frame_owner.end() || sh.instance_defs.count(f->second) == 0) return -1;
  } else {
    return -1;
  }
  return ivar_flat_slot_body(sh, irep, raw);
}

// The data item of a class's layout (IVAR_LAYOUT): written at the end (ivar_layout_tables), once the symbols are numbered
std::string ivar_layout_table(Shared &sh, const std::string &cref) {
  auto it = g_ivar_tables.find(cref);
  if (it != g_ivar_tables.end()) return it->second;
  for (const std::string &n : g_ivar_layout.at(cref)) {
    if (g_strip_symtab) sym_arg(sh, n);
    else symbol_data(sh, n);
  }
  const std::string item = "mrbbc_ivl" + std::to_string(g_ivar_tables.size());
  g_ivar_tables.emplace(cref, item);
  return item;
}

// IVAR_LAYOUT: the layouts' data items (ivar_layout_table). With the ROM symbol table a layout is the two-byte indexes of
// its names there, const data the runtime keeps no copy of (mrbbc_ivl_static_k); otherwise the addresses of their strings.
void ivar_layout_tables(Shared &sh) {
  if (g_ivar_tables.empty()) return;
  bool idx = !g_module_mode && !sh.symtab_at.empty() && sh.symtab_at.size() <= 65535;
  for (const auto &[cref, item] : g_ivar_tables) {
    for (const std::string &n : g_ivar_layout.at(cref)) {
      if (g_strip_symtab) {
        // (a kept name is set by its string, which only --no-sym-names' table lets the runtime find the index of)
        idx = idx && (g_no_sym_names || sh.keep_names.count(n) == 0) && sh.symtab_at.count(n) != 0;
      } else {
        idx = idx && sh.symtab_at.count(sh.symbols.at(n)) != 0;
      }
    }
  }
  const std::size_t pb = static_cast<std::size_t>(g_pointer_bytes);
  for (const auto &[cref, item] : g_ivar_tables) {
    const std::vector<std::string> &names = g_ivar_layout.at(cref);
    if (idx) {
      std::string bytes;
      for (const std::string &n : names) {
        const std::size_t k = g_strip_symtab ? sh.symtab_at.at(n) : sh.symtab_at.at(sh.symbols.at(n));
        bytes += static_cast<char>(k & 0xff);
        bytes += static_cast<char>(k >> 8);
      }
      add_data(sh, item, bytes);
      continue;
    }
    // symbol_data appends its (data ...) line to sh.data: resolve every name before writing the global, or a name
    // not yet seen splices its data line into the initializer (under --strip-symtab, @-names are not pre-created).
    std::vector<std::string> items;
    for (const std::string &n : names) items.push_back(symbol_data(sh, n));
    sh.data << "(global \"" << item << "\" (const (array " << names.size() << " (ptr char))) " << names.size() * pb << " " << pb
            << " (static) (init";
    for (std::size_t i = 0; i < names.size(); ++i) sh.data << " (addr " << i * pb << " (ptr char) @\"" << items[i] << "\" 0)";
    sh.data << "))\n";
  }
  if (!idx) return;
  const std::string op = "&\"mrbbc_ivl_static\"", k = "&\"mrbbc_ivl_static_k\"";
  std::string &t = sh.functions;
  replace_all(t, op, k);
  // IVAR_DIRECT: sites that name a variable by its symbol table index name the layout's key
  if (g_no_sym_names) {
    const std::string f = "&\"mrbbc_ivl_family\"", fk = "&\"mrbbc_ivl_family_k\"";
    replace_all(t, f, fk);
  }
}

bool on_caller_chain(const Shared &sh, const std::string &caller, const std::string &home);

std::string method_home_raw(const Shared &sh, int m) {
  if (m < 0 || static_cast<std::size_t>(m) >= sh.methods.size()) return {};
  if (sh.accessors.count(m) != 0) {
    const auto it = sh.acc_owners.find(m);
    return it != sh.acc_owners.end() ? it->second : std::string();
  }
  const mrb::Irep *body = sh.methods[static_cast<std::size_t>(m)];
  if (body == nullptr || sh.instance_defs.count(body) == 0) return {};
  const auto home = sh.lexical.find(body);
  return home != sh.lexical.end() ? home->second : std::string();
}

bool method_bindable(const Shared &sh, int m, long n) {
  if (m < 0 || static_cast<std::size_t>(m) >= sh.methods.size()) return false;
  if (sh.accessors.count(m) != 0) {
    if (sh.acc_owners.count(m) == 0) return false;
    const long want = sh.accessors.at(m).second ? 1 : 0;
    return n < 0 || n == want;
  }
  const mrb::Irep *body = sh.methods[static_cast<std::size_t>(m)];
  return body != nullptr && sh.pruned.count(body) == 0 && sh.instance_defs.count(body) != 0 &&
         (n < 0 || arity_takes(*body, n));
}

// unique_method_on: the one program method of the name a class's instances (scope, as the facts name it) find with no lookup,
// or -1. The name must be the table's alone (no alias, dynamic definition, or native of it), the method a class
// body's instance method on the scope's chain (the scope itself, or an ancestor: a subclass that overrides the name would add a
// second method, which refuses this).
bool pure_mixin_bind_ok(const Shared &sh, const std::string &name) {
  return sh.direct_pure_mixin_only && sh.module_defined_names.count(name) == 0 &&
         (!mruby_builtin_name(name) || name == "initialize");
}

bool method_takes_kw(const Shared &sh, int m, unsigned n, unsigned k, bool has_blk = false) {
  if (k == 0) return true;
  if (m < 0 || static_cast<std::size_t>(m) >= sh.methods.size() || sh.accessors.count(m) != 0) return false;
  const mrb::Irep *body = sh.methods[static_cast<std::size_t>(m)];
  if (body == nullptr) return false;
  Params bp;
  if (!body_params(*body, bp)) return false;
  if (bp.noblock && has_blk) return false;
  const long pos = (bp.kd != 0 || bp.kdict) ? static_cast<long>(n) : static_cast<long>(n) + 1;
  if (pos < bp.req + bp.post) return false;
  if (bp.rest == 0 && pos > bp.req + bp.opt + bp.post) return false;
  return true;
}

bool arity_takes_call(const mrb::Irep &body, long n, bool has_blk) {
  Params p;
  if (!body_params(body, p)) return false;
  if (p.noblock && has_blk) return false;
  if ((p.kd != 0 || p.kdict) && !required_keywords(body).empty()) return false;
  if (n < p.req + p.post) return false;
  if (p.rest == 0 && n > p.req + p.opt + p.post) return false;
  return true;
}

int unique_method_on(const Shared &sh, const std::string &scope, const std::string &name, long n) {
  // A reopened scope defines its methods over time: a call before the reopening body ran must not bind the later def.
  if (g_reopened.count(scope) != 0) return -1;
  if ((sh.direct_disabled && !pure_mixin_bind_ok(sh, name)) || sh.dm_id >= 0 || sh.dyn_reader >= 0 || sh.dyn_writer >= 0) return -1;
  if (sh.native_names.count(name) != 0 || sh.direct_no_bind.count(name) != 0) return -1;
  for (const auto &al : sh.aliases) {
    if (al.first == name || al.second == name) return -1;
  }
  std::set<int> ids;
  const auto named = sh.methods_named.find(name);
  if (named != sh.methods_named.end()) ids.insert(named->second.begin(), named->second.end());
  if (ids.size() != 1) return -1;
  const int m = *ids.begin();
  if (!method_bindable(sh, m, n)) return -1;
  const std::string home_raw = method_home_raw(sh, m);
  if (home_raw.empty()) return -1;
  std::string where = home_raw;
  for (char &ch : where) {
    if (ch == '|') ch = ':';
  }
  if (where != scope && !on_caller_chain(sh, scope, home_raw)) return -1;
  return m;
}

bool guard_native_free(const Shared &sh, const std::string &cls, const std::string &name, const std::string &home);

// The method an exact receiver's send binds to with no lookup: the first definition of the name walking scope's chain
// (scope, then its superclasses), or -1. Unlike unique_method_on the name may be defined by other classes off the
// chain; an exact instance of scope never reaches them, and a second definition on the winning home (a redefinition,
// including an accessor replaced by an explicit def) refuses. The other gates are unique_method_on's.
// guard: a RECV_GUARD's target, tested by a class word that a reopened class gets only at the end of the program's load (see
// emit_class_word), so no call binds a method of a body that has not run; guard_native_free has checked its natives.
// allow_native_free: when --native-owners is given, allow a name in sh.native_names if guard_native_free proves no native
// owner precedes the winning home on scope's chain.
// Whether `cls` (possibly in g_reopened_after_call) is safe to bind `name` through when allow_reopen is true.
// When `is_home` is true, `name` must be unconditionally defined in `cls`'s first body before any call;
// when `is_home` is false (`cls` inherits `name`), its later bodies must not mix in or alter methods.
bool reopen_blocks_method(const std::string &cls, const std::string &name, bool is_home, bool allow_reopen) {
  if (!allow_reopen) return g_reopened.count(cls) != 0;
  if (g_reopened_after_call.count(cls) == 0) return false;
  if (g_reopened_unsafe.count(cls) != 0 || g_reopened_mixin_later.count(cls) != 0) return true;
  if (is_home) return g_reopen_first_defs.count({cls, name}) == 0;
  return false;
}

int chain_method_on(const Shared &sh, const std::string &scope, const std::string &name, long n, bool guard = false,
                    bool allow_native_free = false, bool allow_reopen = false) {
  if ((sh.direct_disabled && !pure_mixin_bind_ok(sh, name)) || sh.dm_id >= 0 || sh.dyn_reader >= 0 || sh.dyn_writer >= 0) return -1;
  const bool check_native = !guard && sh.native_names.count(name) != 0;
  if ((check_native && (!allow_native_free || sh.native_owners.empty())) || sh.direct_no_bind.count(name) != 0) return -1;
  for (const auto &al : sh.aliases) {
    if (al.first == name || al.second == name) return -1;
  }
  if (g_chain_unknown_global) return -1;
  const auto chain = g_class_chain.find(scope);
  if (chain == g_class_chain.end()) return -1;
  const auto named = sh.methods_named.find(name);
  if (named == sh.methods_named.end()) return -1;
  auto home_of = [&](int m) {
    std::string where = method_home_raw(sh, m);
    for (char &ch : where) {
      if (ch == '|') ch = ':';
    }
    return where;
  };
  // the one definition of the name whose home is `name_home`, or -1 (none, an ambiguous redefinition, or a bad number)
  auto def_at = [&](const std::string &name_home) {
    int found = -2;
    for (const int m : named->second) {
      if (m < 0 || static_cast<std::size_t>(m) >= sh.methods.size()) return -1;
      if (home_of(m) != name_home) continue;
      if (found != -2) return -1;  // a redefinition on the winning home (or an ambiguous mixin order)
      found = m;
    }
    return found;
  };
  auto bindable = [&](int m) { return method_bindable(sh, m, n); };
  // Ruby's ancestor order per class on the chain: its prepends (last first), the class itself, its includes (last
  // first). Two modules of one segment defining the name is order-ambiguous here (reopened bodies merge unordered),
  // so def_at's redefinition refusal covers it.
  for (const std::string &cls : chain->second) {
    if (g_chain_unknown.count(cls) != 0) return -1;
    std::vector<std::string> order;
    if (const auto it = g_prepends.find(cls); it != g_prepends.end())
      order.insert(order.end(), it->second.rbegin(), it->second.rend());
    order.push_back(cls);
    if (const auto it = g_includes.find(cls); it != g_includes.end())
      order.insert(order.end(), it->second.rbegin(), it->second.rend());
    for (const std::string &anc : order) {
      const int m = def_at(anc);
      if (m == -1) return -1;
      if (m == -2) continue;
      if (!guard && reopen_blocks_method(cls, name, anc == cls, allow_reopen)) return -1;
      if (!guard && anc != cls && reopen_blocks_method(anc, name, true, allow_reopen)) return -1;
      if (check_native && !guard_native_free(sh, scope, name, anc)) return -1;
      return bindable(m) ? m : -1;
    }
    if (!guard && reopen_blocks_method(cls, name, false, allow_reopen)) return -1;
  }
  return -1;
}

// The method an explicit receiver's send binds to with no lookup (recv_direct_prepare): unique_method_on, for a name that is
// not one Ruby calls implicitly private, in a program with no visibility keyword (g_visibility_used), so every def is public
// and the explicit call finds it as the lookup would.
bool is_foreign_singleton(const std::string &name);

// When every class in the program is in g_class_chain (!g_subclass_unknown && !g_chain_unknown_global) and scope's
// subclasses are all known, return the method m if scope and every subclass of scope resolve name to the exact same m.
int subclass_uniform_method_on(const Shared &sh, const std::string &scope, const std::string &name, long n,
                               bool allow_reopen = false) {
  if (g_chain_unknown_global || g_subclass_unknown) return -1;
  if (sh.top.count(name) != 0) return -1;
  const auto named = sh.methods_named.find(name);
  if (named == sh.methods_named.end()) return -1;
  for (const int m2 : named->second) {
    if (m2 >= 0 && static_cast<std::size_t>(m2) < sh.methods.size()) {
      const mrb::Irep *body2 = sh.methods[static_cast<std::size_t>(m2)];
      if (body2 != nullptr && sh.singleton_bodies.count(body2) != 0 && !is_foreign_singleton(name))
        continue;
    }
    if (!method_bindable(sh, m2, -1)) return -1;
  }
  const bool allow_native = !sh.native_owners.empty();
  const int m = chain_method_on(sh, scope, name, n, false, allow_native, allow_reopen);
  if (m < 0) return -1;
  for (const auto &entry : g_class_chain) {
    if (entry.first == scope) continue;
    if (std::find(entry.second.begin(), entry.second.end(), scope) != entry.second.end()) {
      if (chain_method_on(sh, entry.first, name, n, false, allow_native, allow_reopen) != m) return -1;
    }
  }
  return m;
}

// MODULE_UNIFORM: when a self-call inside a module `mod` has every class in the closed world that includes `mod`
// resolving `name` to the exact same method `m` (and no core/unknown class includes `mod`), bind it directly.
int module_uniform_method_on(const Shared &sh, const std::string &mod, const std::string &name) {
  if (g_chain_unknown_global || g_subclass_unknown || !g_chain_unknown.empty() || sh.direct_disabled ||
      sh.dm_id >= 0 || sh.dyn_reader >= 0 || sh.dyn_writer >= 0 || sh.top.count(name) != 0)
    return -1;
  if (sh.visibility_all || sh.visibility_scopes.count(mod) != 0 || sh.visibility_names.count(name) != 0) return -1;
  if (sh.native_names.count(name) != 0 && sh.native_owners.empty()) return -1;
  const auto named = sh.methods_named.find(name);
  if (named == sh.methods_named.end()) return -1;
  for (const int m2 : named->second) {
    if (m2 >= 0 && static_cast<std::size_t>(m2) < sh.methods.size()) {
      const mrb::Irep *body2 = sh.methods[static_cast<std::size_t>(m2)];
      if (body2 != nullptr && sh.singleton_bodies.count(body2) != 0 && !is_foreign_singleton(name))
        continue;
    }
    if (!method_bindable(sh, m2, -1)) return -1;
  }
  std::function<void(const std::string &, std::set<std::string> &, int)> expand = [&](const std::string &anc,
                                                                                      std::set<std::string> &out, int depth) {
    if (depth > 64 || !out.insert(anc).second) return;
    if (const auto p = g_prepends.find(anc); p != g_prepends.end())
      for (const std::string &pm : p->second) expand(pm, out, depth + 1);
    if (const auto inc = g_includes.find(anc); inc != g_includes.end())
      for (const std::string &im : inc->second) expand(im, out, depth + 1);
  };
  for (const auto *lists : {&g_includes, &g_prepends}) {
    for (const auto &[target, mods] : *lists) {
      if (g_ivar_module_names.count(target) != 0 || g_ivar_program_classes.count(target) != 0) continue;
      std::set<std::string> anc;
      expand(target, anc, 0);
      if (anc.count(mod) != 0) return -1;
    }
  }
  const bool allow_native = !sh.native_owners.empty();
  int found = -1;
  for (const auto &[cls, chain] : g_class_chain) {
    if (g_ivar_module_names.count(cls) != 0) continue;
    std::set<std::string> anc;
    for (const std::string &up : chain) expand(up, anc, 0);
    if (anc.count(mod) == 0) continue;
    const int m = chain_method_on(sh, cls, name, -1, false, allow_native);
    if (m < 0) return -1;
    if (found < 0) found = m;
    else if (found != m) return -1;
  }
  return found;
}

bool direct_visibility_blocked(const Shared &sh, const std::string &scope, const std::string &name) {
  if (sh.visibility_all || sh.visibility_names.count(name) != 0) return true;
  if (sh.visibility_scopes.empty()) return false;
  if (sh.visibility_scopes.count(scope) != 0) return true;
  if (const auto ch = g_class_chain.find(scope); ch != g_class_chain.end()) {
    for (const std::string &anc : ch->second) {
      if (sh.visibility_scopes.count(anc) != 0) return true;
    }
  }
  return false;
}

int recv_direct_target(const Shared &sh, const std::string &scope, const std::string &name, long n,
                       bool allow_reopen = false) {
  if (direct_visibility_blocked(sh, scope, name)) return -1;
  if (name == "new" || name == "method_missing" || name == "respond_to_missing?" || name.rfind("initialize", 0) == 0) return -1;
  const int u = unique_method_on(sh, scope, name, n);
  if (u >= 0) return u;
  return subclass_uniform_method_on(sh, scope, name, n, allow_reopen);
}

// Whether `scope` is a plain program class (inheriting only from Object/BasicObject and plain program classes) with no
// `initialize` method anywhere on its ancestor chain (so `scope.new` with 0 args only needs mrbbc_alloc).
bool no_init_on(const Shared &sh, const std::string &scope, bool allow_reopen) {
  if ((sh.direct_disabled && !pure_mixin_bind_ok(sh, "initialize")) || sh.dm_id >= 0 || sh.dyn_reader >= 0 ||
      sh.dyn_writer >= 0 || sh.native_names.count("initialize") != 0 || sh.direct_no_bind.count("initialize") != 0 ||
      sh.top.count("initialize") != 0)
    return false;
  for (const auto &al : sh.aliases) {
    if (al.first == "initialize" || al.second == "initialize") return false;
  }
  if (g_chain_unknown_global || kCoreSuper.count(scope) != 0) return false;
  const auto chain = g_class_chain.find(scope);
  if (chain == g_class_chain.end()) return false;
  const auto named = sh.methods_named.find("initialize");
  auto has_def_at = [&](const std::string &home) {
    if (named == sh.methods_named.end()) return false;
    for (const int m : named->second) {
      if (m < 0 || static_cast<std::size_t>(m) >= sh.methods.size()) return true;
      std::string where = method_home_raw(sh, m);
      for (char &ch : where) {
        if (ch == '|') ch = ':';
      }
      if (where == home) return true;
    }
    return false;
  };
  static const std::set<std::string> kSafeCoreMods = {"Comparable", "Enumerable", "Kernel"};
  std::set<std::string> known_mods;
  for (const mrb::Irep *mb : sh.module_bodies) known_mods.insert(body_cref(sh, mb));
  bool ok = true;
  std::function<void(const std::string &, std::set<std::string> &, int)> expand = [&](const std::string &anc,
                                                                                      std::set<std::string> &out, int depth) {
    if (!ok || depth > 64) { ok = false; return; }
    if (!out.insert(anc).second) return;
    if (const auto p = g_prepends.find(anc); p != g_prepends.end())
      for (const std::string &pm : p->second) expand(pm, out, depth + 1);
    if (const auto inc = g_includes.find(anc); inc != g_includes.end())
      for (const std::string &im : inc->second) expand(im, out, depth + 1);
  };
  for (const std::string &cls : chain->second) {
    if (g_chain_unknown.count(cls) != 0) return false;
    if (cls != "Object" && cls != "BasicObject" && kCoreSuper.count(cls) != 0) return false;
    if (reopen_blocks_method(cls, "initialize", false, allow_reopen)) return false;
    if (has_def_at(cls)) return false;
    std::set<std::string> mods;
    if (const auto p = g_prepends.find(cls); p != g_prepends.end())
      for (const std::string &pm : p->second) expand(pm, mods, 0);
    if (const auto inc = g_includes.find(cls); inc != g_includes.end())
      for (const std::string &im : inc->second) expand(im, mods, 0);
    if (!ok) return false;
    for (const std::string &mod : mods) {
      if (known_mods.count(mod) == 0 && kSafeCoreMods.count(mod) == 0) return false;
      if (reopen_blocks_method(mod, "initialize", true, allow_reopen)) return false;
      if (has_def_at(mod)) return false;
    }
  }
  return true;
}

// recv_direct_prepare (--direct-static-sends): the send's binding, for the instruction being lowered (Ctx::recv_pc, new_pc).
// A send whose explicit receiver the type facts prove an instance of a class binds to that class's one method of the name
// (recv_direct_target); a new of a class object the facts prove (no new of the program's own) binds its initialize, the one
// method of initialize on the class's chain (unique_method_on). Only sends with no block and no keyword arguments.
void recv_direct_prepare(Ctx &c, const Shared &sh, const mrb::Insn &in, const RegFacts &facts,
                         const std::vector<mrb::Insn> *insns = nullptr, std::size_t idx = 0) {
  c.recv_pc = SIZE_MAX;
  c.recv_m = -1;
  c.new_pc = SIZE_MAX;
  c.new_m = -1;
  c.new_kind = -1;
  c.new_no_init = false;
  c.send_fact = kTyNone;
  if ((in.op == mrb::OP_SEND || in.op == mrb::OP_SEND0 || in.op == mrb::OP_SENDB) && !in.args.empty()) {
    if (const auto f = facts.find(in.args.at(0)); f != facts.end()) c.send_fact = f->second;
  }
  // A class body (and a block it runs while defining) executes its defs in order: a method defined later in the body
  // does not exist yet at an earlier call there, so no direct bind (rterr/cls_before_def). In the main body the
  // constant load itself fails first when the class is not yet defined; in a method body (and its blocks) the class is complete.
  if (c.kind == Kind::Class) return;
  if (c.kind == Kind::Block) {
    for (const mrb::Irep *p = &c.irep; p != nullptr;) {
      if (sh.class_ids.count(p) != 0) return;
      auto it = sh.creator.find(p);
      p = it == sh.creator.end() ? nullptr : it->second;
    }
  }
  if (!g_direct_static_sends || g_module_mode || (in.op != mrb::OP_SEND && in.op != mrb::OP_SEND0)) return;
  const bool zero = in.op == mrb::OP_SEND0;
  const unsigned n = zero ? 0 : in.args.at(2) & 0x0f, k = zero ? 0 : in.args.at(2) >> 4;
  if (n >= 15 || k >= 15 || in.args.at(1) >= c.irep.syms.size()) return;
  const std::string name = sym_at(c.irep, in.args.at(1), in.pc);
  const auto rf = facts.find(in.args.at(0));
  if (rf == facts.end()) {
    // Builtin Array.new / Hash.new(default) / Class.new when the class constant is un-reopened (g_core_new_const).
    if (name == "new" && g_new_safe && k == 0 && n <= 2 && insns != nullptr && !g_core_new_const.empty()) {
      const unsigned a = in.args.at(0);
      for (std::size_t j = idx; j-- > 0 && idx - j <= 6;) {
        const mrb::Insn &w = (*insns)[j];
        if (is_jump_op(w.op)) break;
        if (w.op == mrb::OP_GETCONST && !w.args.empty() && w.args[0] == a) {
          const auto ck = g_core_new_const.find({&c.irep, w.pc});
          if (ck == g_core_new_const.end()) break;
          const int kind = ck->second;
          if ((kind == 1 && n > 1) || (kind == 2 && n != 1) || (kind == 3 && n > 2)) break;
          bool cfg_ok = true;
          for (const auto &ch : c.irep.catches) {
            if (ch.target > w.pc && ch.target <= in.pc) { cfg_ok = false; break; }
          }
          for (const mrb::Insn &u : *insns) {
            if (!cfg_ok || !is_jump_op(u.op) || u.args.empty()) continue;
            const std::size_t tgt = static_cast<std::size_t>(
                static_cast<std::ptrdiff_t>(u.pc + u.len) + static_cast<std::int16_t>(u.args.back()));
            if (tgt > w.pc && tgt <= in.pc) { cfg_ok = false; break; }
          }
          if (cfg_ok) {
            c.new_pc = in.pc;
            c.new_kind = kind;
          }
          break;
        }
        if (is_send(w.op) && !w.args.empty() && w.args[0] <= a) break;
        if (!w.args.empty() && w.args[0] == a) break;
      }
    }
    return;
  }
  const long arity_n = k == 0 ? static_cast<long>(n) : -1L;
  const bool allow_reopen = c.kind != Kind::Main;
  if (name == "new" && ty_is_cls(rf->second)) {
    if (!g_new_safe) return;
    const std::string &scope = g_fact_classes.at(static_cast<std::size_t>((rf->second - kTyObj - 1) / 2));
    static const std::set<std::string> kSpecialNew = {"Class", "Module", "WeakRef", "Pathname", "Queue", "Hash", "Array"};
    if (kSpecialNew.count(scope) != 0) {
      if (k == 0) {
        if (scope == "Array" && n <= 2) { c.new_pc = in.pc; c.new_kind = 3; }
        else if (scope == "Hash" && n == 1) { c.new_pc = in.pc; c.new_kind = 2; }
        else if (scope == "Class" && n <= 1) { c.new_pc = in.pc; c.new_kind = 1; }
      }
      return;
    }
    int m = unique_method_on(sh, scope, "initialize", arity_n);
    if (m < 0) m = chain_method_on(sh, scope, "initialize", arity_n, false, false, allow_reopen);
    if (m >= 0 && method_takes_kw(sh, m, n, k)) {
      c.new_pc = in.pc;
      c.new_m = m;
      c.new_kind = 0;
      return;
    }
    if (m < 0 && n == 0 && k == 0 && no_init_on(sh, scope, allow_reopen)) {
      c.new_pc = in.pc;
      c.new_kind = 0;
      c.new_no_init = true;
      return;
    }
    return;
  }
  // An exact instance: the one method of the name on its class's chain, even when other classes define the name too
  // (chain_method_on). Visibility still gates explicit calls, as recv_direct_target's does.
  if (ty_is_inst_x(rf->second)) {
      if (name == "new" || name == "method_missing" || name == "respond_to_missing?" || name.rfind("initialize", 0) == 0)
      return;
    const int id = inst_x_id(rf->second);
    if (id < 0 || static_cast<std::size_t>(id) >= g_fact_classes.size()) return;
    const std::string &scope = g_fact_classes[static_cast<std::size_t>(id)];
    if (direct_visibility_blocked(sh, scope, name)) return;
    const int m = chain_method_on(sh, scope, name, arity_n, false, !sh.native_owners.empty(), allow_reopen);
    if (m < 0 || !method_takes_kw(sh, m, n, k)) return;
    c.recv_pc = in.pc;
    c.recv_m = m;
    return;
  }
  if (!ty_is_inst(rf->second)) return;
  const std::string &scope = g_fact_classes.at(static_cast<std::size_t>((rf->second - kTyObj) / 2));
  const int m = recv_direct_target(sh, scope, name, arity_n, allow_reopen);
  if (m < 0 || !method_takes_kw(sh, m, n, k)) return;
  c.recv_pc = in.pc;
  c.recv_m = m;
}

// FREEZE_FOLD (bc2cpp's codegen_freeze_fold.rb has the same rule): the answer of a send the type facts decide, emitted as its
// bool with no dispatch. -1 keeps the send; else 0 (false) or 1 (true). The receiver is R[a] (R[0], self, for an SSEND),
// the argument R[a+1]. Soundness: a fact holds on every path that reaches the send (the join of two kinds gives none), and
// each answer holds for every object of the fact:
//  - nil?: every fact kind is a non-nil value (a number, a Float, a bool, a program class's instance or class object).
//  - frozen?: true for a bool only (true and false are immediates; no other kind is decided).
//  - is_a? / kind_of?(C) of an instance of C1 (a method's self is C1 or a subclass): true when C is in C1's chain, since
//    every such object's chain contains C1's. False when C1 is not in C's chain: an object of C1 or a subclass is then not
//    a C, as C is no descendant of C1 (C's chain is exact), so the only classes that could be C's descendants are C1's
//    subclasses, and g_subclass_unknown forbids any refused class among them.
//  - instance_of?(C): false under the same condition as the false of is_a? (the object's class is C1 or below it).
// The send must be the program's own builtin: no def, alias, native, accessor or dispatch of the name, and no
// rebinding of a class or method at run time (sh.direct_disabled, type_class_prepare's list).
int freeze_fold_answer(const Shared &sh, const mrb::Irep &irep, const mrb::Insn &in, const RegFacts &facts) {
  if (g_module_mode || facts.empty() || sh.direct_disabled) return -1;
  const bool self = in.op == mrb::OP_SSEND || in.op == mrb::OP_SSEND0;
  if (!(self || in.op == mrb::OP_SEND || in.op == mrb::OP_SEND0)) return -1;
  const unsigned n = in.op == mrb::OP_SEND0 || in.op == mrb::OP_SSEND0 ? 0 : in.args.at(2) & 0x0f;
  if (n > 1 || ((in.op == mrb::OP_SEND || in.op == mrb::OP_SSEND) && (in.args.at(2) >> 4) != 0)) return -1;
  if (in.args.at(1) >= irep.syms.size()) return -1;
  const std::string name = sym_at(irep, in.args[1], in.pc);
  const bool class_test = n == 1 && (name == "is_a?" || name == "kind_of?" || name == "instance_of?");
  if (!class_test && !(n == 0 && (name == "nil?" || name == "frozen?"))) return -1;
  if (sh.defined.count(name) != 0 || sh.methods_named.count(name) != 0 || sh.native_names.count(name) != 0 ||
      sh.direct_no_bind.count(name) != 0 || sh.dm_id >= 0 || sh.dyn_reader >= 0 || sh.dyn_writer >= 0)
    return -1;
  for (const auto &al : sh.aliases) {
    if (al.first == name || al.second == name) return -1;
  }
  for (const auto &acc : sh.accessors) {
    if (acc.second.first == name) return -1;
  }
  const auto rf = facts.find(self ? 0u : in.args.at(0));
  if (rf == facts.end()) return -1;
  const int kr = rf->second;
  if (name == "nil?") return kr != kTyNone ? 0 : -1;
  if (name == "frozen?") return kr == kTyBool ? 1 : -1;
  const auto af = facts.find(in.args.at(0) + 1);
  if (af == facts.end() || !ty_is_cls(af->second)) return -1;
  const auto c2 = g_class_chain.find(g_fact_classes.at(static_cast<std::size_t>((af->second - kTyObj - 1) / 2)));
  if (c2 == g_class_chain.end()) return -1;
  if (ty_exact_core(kr)) {
    const std::string &target = c2->first;
    if (kCoreSuper.count(target) == 0 && target != "Kernel" && target != "Comparable" && target != "Enumerable")
      return 0;
    return -1;
  }
  if (!ty_is_inst(kr)) return -1;
  const auto c1 = g_class_chain.find(g_fact_classes.at(static_cast<std::size_t>((kr - kTyObj) / 2)));
  if (c1 == g_class_chain.end()) return -1;
  const auto has = [](const std::vector<std::string> &ch, const std::string &x) { return std::find(ch.begin(), ch.end(), x) != ch.end(); };
  if (name != "instance_of?" && has(c1->second, c2->first)) return 1;
  if (has(c2->second, c1->first)) return -1;  // C is C1 or a descendant of it: the answer depends on the object
  return g_subclass_unknown ? -1 : 0;
}

// The name is the builtin's alone: no def, alias, native, define_method or run-time accessor of it (direct_static_target).
bool name_is_builtin_only(const Shared &sh, const std::string &name) {
  if (sh.defined.count(name) != 0 || sh.methods_named.count(name) != 0 ||
      sh.direct_no_bind.count(name) != 0 || sh.dm_id >= 0 || sh.dyn_reader >= 0 || sh.dyn_writer >= 0 || sh.direct_disabled)
    return false;
  for (const auto &al : sh.aliases) {
    if (al.first == name || al.second == name) return false;
  }
  for (const auto &acc : sh.accessors) {
    if (acc.second.first == name) return false;
  }
  return true;
}

// CASE_LIT: the === and the == of a Symbol, String, Integer, nil, true or false are the core's, so the test of a `when` of
// such a literal needs no lookup. A closed-world rule. Every def of either name must be an instance method of a class body
// (not of a module, a singleton or a block, whose receivers the lowering does not follow) other than a core class's, and
// nothing may give the name another way (an alias, a native, define_method, a name made at run time).
bool case_eq_is_core(Shared &sh) {
  if (sh.case_eq_core >= 0) return sh.case_eq_core != 0;
  static const std::set<std::string> core = {"BasicObject", "Object", "Kernel", "Comparable", "Symbol", "String", "Numeric",
                                             "Integer", "NilClass", "TrueClass", "FalseClass"};
  bool ok = !g_module_mode && !sh.dm_dynamic && !sh.dyn_names && !sh.singleton_alias_dyn;
  for (const char *const name : {"==", "==="}) {
    ok = ok && sh.native_names.count(name) == 0 && sh.top.count(name) == 0;
    for (const auto &al : sh.aliases) ok = ok && al.first != name;
    for (const auto &dm : sh.dm_names) ok = ok && !glob_match(dm.second, name);
    for (const auto &dm : sh.dm_name_candidates) ok = ok && dm.first != name;
    bool found = false;
    for (const auto &[body, mname] : sh.method_names) {
      if (mname != name) continue;
      found = true;
      const auto cls = sh.method_class.find(body);
      const auto lx = sh.lexical.find(body);
      if (cls == sh.method_class.end() || lx == sh.lexical.end() || sh.singleton_bodies.count(body) != 0 ||
          sh.sclass_bodies.count(cls->second) != 0 || sh.module_bodies.count(cls->second) != 0) {
        ok = false;
        continue;
      }
      const std::size_t cut = lx->second.rfind("::");
      ok = ok && !lx->second.empty() && core.count(cut == std::string::npos ? lx->second : lx->second.substr(cut + 2)) == 0;
    }
    if (!found && sh.defined.count(name) != 0) ok = false;  // (a name given some other way)
  }
  sh.case_eq_core = ok ? 1 : 0;
  return ok;
}

// CASE_GUARD: where the program as a whole does not prove case_eq_is_core (a module with an ==, a name made at run time: any
// large program), the runtime does: mrbbc_rt_case_eq is 0 while no method table gives one of those classes an == or an ===, and
// each test in place is made only then; else the call. Not for a program that has such a def in one of the classes themselves,
// whose guard would never pass. In module mode the call stays, as with CASE_LIT.
bool case_eq_guarded(Shared &sh) {
  if (!g_case_guard || g_module_mode || !g_rt_direct || g_no_ic || case_eq_is_core(sh)) return false;
  if (sh.case_eq_guard >= 0) return sh.case_eq_guard != 0;
  static const std::set<std::string> lits = {"Symbol", "String", "Integer", "NilClass", "TrueClass", "FalseClass"};
  bool ok = true;
  for (const auto &[body, mname] : sh.method_names) {
    const auto lx = sh.lexical.find(body);
    if ((mname == "==" || mname == "===") && lx != sh.lexical.end() && lits.count(lx->second) != 0) ok = false;
  }
  sh.case_eq_guard = ok ? 1 : 0;
  return ok;
}

// The bool register of the guard: the core's == and === are in place.
std::string case_guard(Ctx &c) {
  const std::string f = c.fresh(), ok = c.fresh();
  c.line("(let " + f + " int (load int @\"mrbbc_rt_case_eq\"))");
  c.line("(let " + ok + " bool (eq int " + f + " (const int 0)))");
  return ok;
}

// Whether the method `name` of the core classes `core` is the core's own. A closed-world rule, as CASE_LIT's: every def of the
// name must be an instance method of a class body (not of a module, a singleton or a block, whose receivers the lowering does
// not follow) other than those classes', and nothing may give the name another way (an alias, a native, a gem's Ruby,
// define_method, a name made at run time). Module mode turns it off: another module may define the method. A name is always
// asked with the same classes (the answer is kept by name).
bool core_name(Shared &sh, const std::string &name, const std::set<std::string> &core) {
  if (const auto it = sh.core_names.find(name); it != sh.core_names.end()) return it->second;
  bool ok = !g_module_mode && !sh.dm_dynamic && !sh.dyn_names && !sh.singleton_alias_dyn;
  ok = ok && sh.native_names.count(name) == 0 && sh.top.count(name) == 0 && (!sh.gems || sh.gems->tokens(name).empty());
  for (const auto &al : sh.aliases) ok = ok && al.first != name;
  for (const auto &dm : sh.dm_names) ok = ok && !glob_match(dm.second, name);
  for (const auto &dm : sh.dm_name_candidates) ok = ok && dm.first != name;
  bool found = false;
  for (const auto &[body, mname] : sh.method_names) {
    if (mname != name) continue;
    found = true;
    const auto cls = sh.method_class.find(body);
    const auto lx = sh.lexical.find(body);
    if (cls == sh.method_class.end() || lx == sh.lexical.end() || sh.singleton_bodies.count(body) != 0 ||
        sh.sclass_bodies.count(cls->second) != 0 || sh.module_bodies.count(cls->second) != 0) {
      ok = false;
      continue;
    }
    const std::size_t cut = lx->second.rfind("::");
    ok = ok && !lx->second.empty() && core.count(cut == std::string::npos ? lx->second : lx->second.substr(cut + 2)) == 0;
  }
  if (!found && sh.defined.count(name) != 0) ok = false;  // (a name given some other way)
  sh.core_names[name] = ok;
  return ok;
}

// ARY_INCLUDE and ARY_OPERAND: a call of `name` on an Array, a Hash or a Set (and, for == and !=, on a value of the other
// core classes that no Array equals) is the core's, so a literal array it only reads needs not be made.
bool ary_operand_core(Shared &sh, const std::string &name) {
  static const std::set<std::string> core = {"BasicObject", "Object", "Kernel", "Comparable", "Enumerable", "Array", "Hash",
                                             "Set", "String", "Symbol", "Numeric", "Integer", "NilClass", "TrueClass",
                                             "FalseClass"};
  return core_name(sh, name, core);
}

// The literal of a `when` that CASE_LIT tests in place.
enum CaseLit : int { kCaseNone = 0, kCaseSym, kCaseWord, kCaseInt, kCaseStr };
struct CaseLitSite {
  int kind = kCaseNone;
  std::size_t send = SIZE_MAX;  // the index of the ===
  std::size_t skip_end = 0;     // the instructions before this index are left out
  std::string cmp;              // the bool register of the answer
  std::string got;              // a String literal: mrbbc_case_str's answer
  long long value = 0;          // an Integer literal
  std::string done;             // the label past the ===
  bool guard = false;           // CASE_GUARD: the test in place is made only where the guard passes
};

bool loadi_value(const mrb::Insn &in, long long &v);

int case_lit_kind(const mrb::Irep &irep, const mrb::Insn &in) {
  long long v = 0;
  if (in.op == mrb::OP_LOADSYM) return kCaseSym;
  if (in.op == mrb::OP_LOADNIL || in.op == mrb::OP_LOADTRUE || in.op == mrb::OP_LOADFALSE) return kCaseWord;
  if ((in.op == mrb::OP_STRING || in.op == mrb::OP_FSTRING) &&
      pool_at(irep, in.args.at(1), in.pc).kind == mrb::Pool::Kind::Str)
    return kCaseStr;
  return loadi_value(in, v) ? kCaseInt : kCaseNone;
}

// SYM_IC: the word of a Symbol literal, kept in a cell of the name's (a zeroed word: false, so no Symbol) once the runtime has
// given it: a Symbol's word never changes. tmp: the address the runtime writes it to.
// COMPACT: the cells are one array that the program fills at its start (sym_cells_fill), and a literal is a load.
std::string sym_word(Ctx &c, Shared &sh, const std::string &name, const std::string &tmp) {
  if (sym_cells_filled()) {
    const auto at = sh.sym_cell_at.emplace(name, sh.sym_cell_at.size());
    if (at.second) sym_arg(sh, name), sh.sym_cell_names.push_back(name);
    const std::string w = wty(), cp = c.fresh(), v = c.fresh();
    c.line("(let " + cp + " (ptr " + w + ") (offset @\"mrbbc_symcells\" " + std::to_string(at.first->second * static_cast<std::size_t>(g_value_bytes)) + "))");
    c.line("(let " + v + " " + w + " (load " + w + " " + cp + "))");
    return v;
  }
  const auto it = sh.sym_cells.emplace(name, "mrbbc_symic" + std::to_string(sh.sym_cells.size())).first;
  const std::string bytes = std::to_string(g_value_bytes), w = wty(), cell = "@\"" + it->second + "\"";
  if (sh.sym_cells_made.insert(name).second)
    sh.data << "(global \"" << it->second << "\" (array " << bytes << " char) " << bytes << " " << bytes
            << " (static)" << cache_cell_tls() << " (init (zero 0 " << bytes << ")))\n";
  const std::string cp = c.fresh(), v = c.fresh(), z = c.fresh();
  c.line("(let " + cp + " (ptr " + w + ") (offset " + cell + " 0))");
  c.line("(let " + v + " " + w + " (load " + w + " " + cp + "))");
  c.line("(let " + z + " bool (eq " + w + " " + v + " " + wconst(0) + "))");
  c.line("(if " + z + " (then");
  c.line("(eval (call void &\"" + sym_str_fn("mrbbc_sym") + "\" " + tmp + " " + sym_str_arg(sh, name) + "))");
  c.line("(set " + v + " " + load_word(c, tmp) + ")");
  c.line("(store " + w + " " + cp + " " + v + ")))");
  return v;
}

// CASE_LIT: R[a] and cmp get the bool register r.
void case_give(Ctx &c, const std::string &r, const std::string &dst, const std::string &cmp) {
  c.line("(if " + r + " (then");
  store_tag(c, dst, kTagTrue);
  c.line(") (else");
  store_tag(c, dst, kTagFalse);
  c.line("))");
  c.line("(set " + cmp + " " + r + ")");
}

// R[a] = (the Symbol, nil, true or false that `in` loads into R[a]) === the value at `subject`: the same word.
void emit_case_word(Ctx &c, Shared &sh, const mrb::Irep &irep, const mrb::Insn &in, const std::string &subject,
                    const std::string &cmp) {
  const std::string dst = c.reg(in.args.at(0));
  std::string lit;
  if (in.op == mrb::OP_LOADSYM) {
    std::string name = sym_at(irep, in.args.at(1), in.pc);
    for (std::size_t z = name.find('\0'); z != std::string::npos; z = name.find('\0', z + 2)) name.replace(z, 1, "\xC0\x80");
    lit = sym_word(c, sh, name, dst);
  } else {
    lit = wconst(word_of_tag(in.op == mrb::OP_LOADNIL ? kTagNil : in.op == mrb::OP_LOADTRUE ? kTagTrue : kTagFalse));
  }
  const std::string v = load_word(c, subject), r = c.fresh();
  c.line("(let " + r + " bool (eq " + wty() + " " + v + " " + lit + "))");
  case_give(c, r, dst, cmp);
}

// The int register of mrbbc_case_str(subject, the String literal that `in` makes): 1, 0, or -1 for the call.
// chr: the variable of a subject that may be left as its byte (CHR_LOCAL), or empty.
std::string emit_case_str(Ctx &c, Shared &sh, const mrb::Irep &irep, const mrb::Insn &in, const std::string &subject,
                          const std::string &chr) {
  const std::string &bytes = pool_at(irep, in.args.at(1), in.pc).s;
  const std::string got = c.fresh();
  if (!chr.empty()) {
    const std::string lazy = c.fresh(), call = c.fresh();
    c.line("(let " + got + " int (const int 0))");
    c.line("(let " + lazy + " bool (ne int " + chr + " (const int -1)))");
    c.line("(if " + lazy + " (then");
    if (bytes.size() == 1) {
      const std::string b = c.fresh(), hit = c.fresh();
      c.line("(let " + b + " int (and int " + chr + " (const int 255)))");
      c.line("(let " + hit + " bool (eq int " + b + " (const int " + num(static_cast<unsigned char>(bytes[0])) + ")))");
      c.line("(if " + hit + " (then (set " + got + " (const int 1))))");
    }
    c.line(") (else");
    c.line("(let " + call + " int (call int &\"mrbbc_case_str\" " + subject + " @\"" + string_data(sh, bytes) + "\" (const long " +
           num(static_cast<long long>(bytes.size())) + ")))");
    c.line("(set " + got + " " + call + ")))");
    return got;
  }
  c.line("(let " + got + " int (call int &\"mrbbc_case_str\" " + subject + " @\"" + string_data(sh, bytes) + "\" (const long " +
         num(static_cast<long long>(bytes.size())) + ")))");
  return got;
}

// At the === of an Integer or a String literal: the answer when the subject (R[a+1]) decides it, and a jump past the call.
void emit_case_answer(Ctx &c, const CaseLitSite &site, const std::string &dst, const std::string &subject) {
  const std::string known = site.kind == kCaseStr ? c.fresh() : std::string(), r = c.fresh();
  const bool guard = site.guard && site.kind != kCaseStr;  // (a String's is in site.got)
  if (guard) c.line("(if " + case_guard(c) + " (then");
  if (site.kind == kCaseStr) {
    c.line("(let " + known + " bool (le.s int (const int 0) " + site.got + "))");
    c.line("(if " + known + " (then");
    c.line("(let " + r + " bool (ne int " + site.got + " (const int 0)))");
  } else {
    const std::string w = wty(), v = load_word(c, subject);
    c.line("(if " + word_is_int(c, v) + " (then");
    c.line("(let " + r + " bool (eq " + w + " " + v + " " +
           wconst(static_cast<long long>(static_cast<unsigned long long>(site.value) << 1) | 1) + "))");
  }
  case_give(c, r, dst, site.cmp);
  c.line("(goto " + site.done + ")))");
  if (guard) c.line("))");
}

// EXACT_CORE_ARMS (bc2cpp exact_core_arms): push or << on a kTyArr receiver (an ARRAY literal, exactly Array in a closed
// world where no program can subclass it into another class) takes the builtin with no tag test; see name_is_builtin_only.
void exact_core_prepare(Ctx &c, const Shared &sh, const mrb::Insn &in, const RegFacts &facts) {
  c.exact_arr_pc = SIZE_MAX;
  if (in.op != mrb::OP_SEND || in.args.at(1) >= c.irep.syms.size()) return;
  const unsigned n = in.args.at(2) & 0x0f, k = in.args.at(2) >> 4;
  if (k != 0 || n < 1 || n > 14) return;
  const std::string name = sym_at(c.irep, in.args.at(1), in.pc);
  if (!((name == "push" || name == "append") || (name == "<<" && n == 1))) return;
  const auto rf = facts.find(in.args.at(0));
  if (rf == facts.end() || rf->second != kTyArr) return;
  if (sh.native_names.count(name) != 0 || !name_is_builtin_only(sh, name)) return;
  c.exact_arr_pc = in.pc;
}

// The typed native a send calls directly (typed_direct_prepare; emit_typed_direct): a SEND of a name the table gives an
// owner's method, to a receiver the facts prove an instance of that owner, with one argument per parameter, each proved the
// parameter's type (int64_t: a small Integer, double: a Float, bool: true or false). The name must be the table's alone: no
// def, alias, native, define_method or run-time accessor of it anywhere in the program (the rules of direct_static_target).
// Anything else keeps dispatch, so a wrong type raises from the boxed wrapper as the send does.
//
// An unproven receiver (no fact for it) takes the row of the name when the table has one row of that name: the send is then
// guarded by a class test of the row's owner (emitted by lower_send, NATIVE_WRAPPER; c.typed_guard), and a receiver of any
// other class takes the dispatch. An exact instance (the result of a `new` the program's own `new` and `allocate` never
// touch, ty_inst_x) names its class exactly, so the table's owner must be that class.
void untyped_direct_prepare(Ctx &c, const Shared &sh, const mrb::Insn &in, const RegFacts &facts,
                            const std::string &name, unsigned n);

void typed_direct_prepare(Ctx &c, const Shared &sh, const mrb::Insn &in, const RegFacts &facts) {
  c.typed_pc = SIZE_MAX;
  c.typed_guard.clear();
  if (g_typed_natives == nullptr) return;
  if (in.op == mrb::OP_SEND0 && in.args.at(1) < c.irep.syms.size()) {
    // a send with no arguments: only an untyped row takes it (the typed rows are SEND's, as before)
    untyped_direct_prepare(c, sh, in, facts, sym_at(c.irep, in.args.at(1), in.pc), 0);
    return;
  }
  if (in.op != mrb::OP_SEND) return;
  const unsigned n = in.args.at(2) & 0x0f, k = in.args.at(2) >> 4;
  if (n >= 15 || k != 0 || in.args.at(1) >= c.irep.syms.size()) return;
  const auto rf = facts.find(in.args.at(0));
  const bool known = rf != facts.end() && (ty_is_inst(rf->second) || ty_is_inst_x(rf->second));
  if (rf != facts.end() && !known) return;
  std::string owner;
  if (known) {
    const std::size_t id = ty_is_inst_x(rf->second) ? static_cast<std::size_t>(inst_x_id(rf->second))
                                                    : static_cast<std::size_t>((rf->second - kTyObj) / 2);
    if (id >= g_fact_classes.size()) return;
    owner = g_fact_classes[id];
  }
  const std::string name = sym_at(c.irep, in.args.at(1), in.pc);
  const TypedNative *row = nullptr;
  if (known) {
    for (const TypedNative &t : *g_typed_natives) {
      if (t.owner == owner && t.method == name) row = &t;
    }
  } else {
    unsigned rows = 0;
    for (const TypedNative &t : *g_typed_natives) {
      if (t.method == name) {
        row = &t;
        ++rows;
      }
    }
    if (rows != 1) row = nullptr;
  }
  if (row == nullptr) {
    untyped_direct_prepare(c, sh, in, facts, name, n);
    return;
  }
  if (row->params.size() != n) return;
  if (!name_is_builtin_only(sh, name)) return;
  std::vector<std::string> params;
  for (unsigned i = 1; i <= n; ++i) {
    const std::string &t = row->params[i - 1];
    const int want = t == "int64_t" ? kTySmall : t == "double" ? kTyFlt : t == "bool" ? kTyBool : kTyNone;
    const auto f = facts.find(in.args.at(0) + i);
    if (want == kTyNone || f == facts.end() || f->second != want) return;
    params.push_back(t);
  }
  c.typed_pc = in.pc;
  c.typed_sym = row->symbol;
  c.typed_params = params;
  if (rf == facts.end()) c.typed_guard = row->owner;
}

// The untyped native a send calls directly (untyped_direct_prepare; emit_typed_direct): the table's row of the name for the
// receiver's owner (a proven receiver), or the one row of the name when no typed row has it (an unproven receiver, guarded by
// the owner's class word as a typed row is). The row must be public, of a fixed arity the send's argument count matches, and
// its owner a class the program defines. The arguments are the boxed registers (MV). A row with no type information takes no
// Float argument (one may be held unboxed); a derived row (typed: its mrb_get_args format's types) takes each argument whose
// fact is its parameter's type (small Integer, Float or bool), and dispatches otherwise. The name is the table's alone
// (name_is_builtin_only), as for a typed row.
void untyped_direct_prepare(Ctx &c, const Shared &sh, const mrb::Insn &in, const RegFacts &facts,
                            const std::string &name, unsigned n) {
  if (g_untyped_natives == nullptr) return;
  const auto rf = facts.find(in.args.at(0));
  const UntypedNative *row = nullptr;
  if (rf != facts.end() && !ty_is_inst(rf->second) && !ty_is_inst_x(rf->second)) return;  // not an instance: no owner is proven
  if (rf != facts.end()) {
    const int kind = rf->second;
    const std::string owner = g_fact_classes.at(static_cast<std::size_t>(ty_is_inst_x(kind) ? inst_x_id(kind) : (kind - kTyObj) / 2));
    for (const UntypedNative &u : *g_untyped_natives) {
      if (u.owner == owner && u.method == name && u.arity == static_cast<int>(n)) row = &u;
    }
  } else {
    // a typed row of the name is the typed rules' (typed_direct_prepare): the guard takes one owner only
    if (g_typed_natives != nullptr) {
      for (const TypedNative &t : *g_typed_natives) {
        if (t.method == name) return;
      }
    }
    unsigned rows = 0;
    for (const UntypedNative &u : *g_untyped_natives) {
      if (u.method == name && u.arity == static_cast<int>(n)) {
        row = &u;
        ++rows;
      }
    }
    if (rows != 1) row = nullptr;
  }
  if (row == nullptr || row->visibility != "public" || row->arity < 0 || static_cast<unsigned>(row->arity) != n) return;
  const bool owner_ok = !row->owner.empty() && row->owner != "?" && kCoreSuper.count(row->owner) == 0 &&
                        row->owner != "Object" && row->owner != "BasicObject" && row->owner != "Kernel";
  if (row->symbol.empty() || !owner_ok || !name_is_builtin_only(sh, name)) return;
  if (direct_visibility_blocked(sh, row->owner, name)) return;  // the program makes the name private or protected somewhere
  for (unsigned i = 1; i <= n; ++i) {
    const auto f = facts.find(in.args.at(0) + i);
    if (!row->typed) {
      if (f != facts.end() && f->second == kTyFlt) return;  // no type information: a Float is refused, as before
      continue;
    }
    // a derived row: each argument's fact is its parameter's type (typed_direct_prepare's check), else the send dispatches
    const std::string &t = row->params[i - 1];
    const int want = t == "int64_t" ? kTySmall : t == "double" ? kTyFlt : kTyBool;
    if (f == facts.end() || f->second != want) return;
  }
  // at a specialized site with a Float argument, the Float may be held unboxed (the note in lower_send's plain_recv), and no
  // guard boxes it at this call: the send dispatches, for a derived row too, and the lowering says so
  if (c.spec_name == name && std::count(c.spec_tys.begin(), c.spec_tys.end(), kTyFlt) != 0) {
    if (row->typed) std::fprintf(stderr, "mrbbc_lower: note: %s: a derived native's Float argument at a specialized site is dispatched (no guard boxes it)\n", name.c_str());
    return;
  }
  c.typed_pc = in.pc;
  c.typed_sym = row->symbol;
  c.typed_params.assign(n, "MV");
  if (rf == facts.end()) c.typed_guard = row->owner;
}

bool class_chain(const Shared &sh, const std::string &start, std::vector<std::string> &chain);
std::string world_name(const std::string &cref);

// on_caller_chain: whether the class home (a method's lexical scope) is on the instance chain of the class caller: the table's when
// it was given (names as the table spells them), else the program's (class_chain). Unknown chains answer no.
bool on_caller_chain(const Shared &sh, const std::string &caller, const std::string &home) {
  if (sh.has_world) {
    const auto chain = sh.world_chain.find(world_name(caller));
    if (chain == sh.world_chain.end()) return false;
    return std::find(chain->second.begin(), chain->second.end(), world_name(home)) != chain->second.end();
  }
  std::vector<std::string> chain;
  if (!class_chain(sh, caller, chain)) return false;
  return std::find(chain.begin(), chain.end(), home) != chain.end();
}

bool may_inherit(const Shared &sh, const std::string &start, const std::string &owner);
std::string body_cref(const Shared &sh, const mrb::Irep *body);

int self_uniform_method_on(const Shared &sh, const std::string &caller_scope, const std::string &name,
                           bool allow_reopen = false) {
  if (g_chain_unknown_global || g_subclass_unknown) return -1;
  if (kCoreSuper.count(caller_scope) != 0 || caller_scope == "Object" || caller_scope == "BasicObject" || caller_scope == "Kernel") return -1;
  if (sh.direct_disabled || sh.dm_id >= 0 || sh.dyn_reader >= 0 || sh.dyn_writer >= 0) return -1;
  if (sh.top.count(name) != 0 || sh.native_names.count(name) != 0 || sh.direct_no_bind.count(name) != 0) return -1;
  for (const auto &al : sh.aliases) {
    if (al.first == name || al.second == name) return -1;
  }
  std::vector<std::string> chain;
  if (!class_chain(sh, caller_scope, chain)) return -1;
  const auto named = sh.methods_named.find(name);
  if (named == sh.methods_named.end()) return -1;
  auto home_of = [&](int m) {
    std::string where = method_home_raw(sh, m);
    for (char &ch : where) {
      if (ch == '|') ch = ':';
    }
    return where;
  };
  int win_m = -1;
  for (const std::string &cls : chain) {
    int found = -2;
    for (const int m : named->second) {
      if (home_of(m) != cls) continue;
      if (found != -2) return -1;
      found = m;
    }
    if (found == -2) {
      if (reopen_blocks_method(cls, name, false, allow_reopen)) return -1;
      continue;
    }
    if (reopen_blocks_method(cls, name, true, allow_reopen)) return -1;
    if (!method_bindable(sh, found, -1)) return -1;
    win_m = found;
    break;
  }
  if (win_m < 0) return -1;
  for (const int m2 : named->second) {
    if (m2 == win_m) continue;
    if (m2 < 0 || static_cast<std::size_t>(m2) >= sh.methods.size()) return -1;
    if (sh.accessors.count(m2) != 0) {
      if (sh.acc_owners.count(m2) == 0) return -1;
    } else {
      const mrb::Irep *body2 = sh.methods[static_cast<std::size_t>(m2)];
      if (body2 == nullptr) return -1;
      if (sh.singleton_bodies.count(body2) != 0) {
        if (is_foreign_singleton(name)) return -1;
        continue;
      }
      if (sh.instance_defs.count(body2) == 0) return -1;
    }
    const std::string home2 = home_of(m2);
    if (home2.empty() || home2 == "?") return -1;
    if (std::find(chain.begin(), chain.end(), home2) != chain.end()) continue;
    for (const mrb::Irep *mb : sh.module_bodies) {
      if (body_cref(sh, mb) == home2) return -1;
    }
    if (may_inherit(sh, home2, caller_scope)) return -1;
  }
  return win_m;
}

// TOP_DIRECT: the method number of the top-level def a self call of name binds to with no lookup, or -1. A top-level def
// is Object's, so a lookup from any self finds whatever precedes Object on that self's chain first. The call is the
// def's when nothing can:
//  - the name has one definition in the whole program and it is the top-level one (no class, module, singleton or block
//    defines it, no accessor or Struct member has it, no alias, no run-time definition, no native of it);
//  - it is no builtin's name, so no core class's own method answers it for a core value as self;
//  - no class of the program descends from BasicObject alone (every self has Object on its chain), and every class's
//    chain is known;
//  - direct_static_prepare's proof holds (no prepend, extend, refinement, eval or method removal).
// The caller is a method or a method's block, which runs after the program's defs have run: a call the top-level code
// makes while it loads keeps its lookup, since the def may not have run yet.
bool singleton_named(const std::string &name);  // (after g_binding: a def self.name, or another object's singleton def)
int top_direct_target(const Shared &sh, const std::string &name, const std::set<std::string> &no_bind) {
  if (!g_top_direct || sh.basic_object || g_chain_unknown_global || mruby_builtin_name(name)) return -1;
  if (sh.top.count(name) == 0 || sh.in_class.count(name) != 0 || sh.native_names.count(name) != 0 || no_bind.count(name) != 0 ||
      singleton_named(name))
    return -1;
  if (sh.dm_id >= 0 || sh.dyn_reader >= 0 || sh.dyn_writer >= 0) return -1;
  if (name == "new" || name == "call" || name == "method_missing" || name == "respond_to_missing?" ||
      name.rfind("initialize", 0) == 0)
    return -1;
  for (const auto &al : sh.aliases) {
    if (al.first == name || al.second == name) return -1;
  }
  const auto named = sh.methods_named.find(name);
  if (named == sh.methods_named.end() || named->second.size() != 1) return -1;
  const int m = named->second.front();
  if (m < 0 || static_cast<std::size_t>(m) >= sh.methods.size() || sh.accessors.count(m) != 0) return -1;
  const mrb::Irep *body = sh.methods[static_cast<std::size_t>(m)];
  if (body == nullptr || sh.pruned.count(body) != 0 || sh.singleton_bodies.count(body) != 0 || sh.instance_defs.count(body) != 0)
    return -1;
  const auto home = sh.lexical.find(body);
  if (home != sh.lexical.end() && !home->second.empty()) return -1;
  return m;
}

bool is_concrete_core_class(const std::string &name) {
  static const std::set<std::string> kConcreteCore = {
      "String", "NilClass", "TrueClass", "FalseClass", "Array", "Hash", "Symbol", "Integer", "Float", "Range", "Regexp"};
  return kConcreteCore.count(name) != 0;
}

bool core_class_has_subclass(const std::string &core_cls) {
  for (const auto &[cls, chain] : g_class_chain) {
    if (cls != core_cls && std::find(chain.begin(), chain.end(), core_cls) != chain.end()) return true;
  }
  return false;
}

// Forward declaration for singleton_self_target (defined below).
int singleton_self_target_impl(const Shared &sh, const std::string &scope, const std::string &name, bool disabled,
                               const std::set<std::string> &no_bind);

// The method number a self call of name in the caller binds to with no lookup, under the proof given by disabled,
// no_subclass and no_bind (direct_static_prepare's fields), or -1.
int direct_target_under(const Shared &sh, const Ctx &c, const std::string &name, bool disabled,
                        const std::set<std::string> &no_subclass, const std::set<std::string> &no_bind) {
  if (disabled || g_module_mode) return -1;
  if (sh.top.count(name) != 0) {
    // a method, a method's block, or Kind::Main (and its safe blocks) after a guaranteed-executed top-level TDEF
    if (c.kind == Kind::Block) {
      if (sh.block_unsafe.count(&c.irep) != 0 || sh.block_unsafe_all || sh.frame_owner.count(&c.irep) == 0) return -1;
      const mrb::Irep *owner = sh.frame_owner.at(&c.irep);
      if (sh.method_names.count(owner) == 0) {
        if (owner != sh.root_irep) return -1;
        const auto dp = sh.top_def_pc.find(name);
        const auto bp = sh.root_block_pc.find(&c.irep);
        if (dp == sh.top_def_pc.end() || bp == sh.root_block_pc.end() || bp->second <= dp->second) return -1;
      }
    } else if (c.kind == Kind::Main) {
      if (&c.irep != sh.root_irep) return -1;
      const auto dp = sh.top_def_pc.find(name);
      if (dp == sh.top_def_pc.end() || c.pc <= dp->second) return -1;
    } else if (c.kind != Kind::Method) {
      return -1;
    }
    return top_direct_target(sh, name, no_bind);
  }
  // a block that cannot run under another self is a method's block: its self is the self of the method's frame
  const mrb::Irep *owner_irep = nullptr;
  if (c.kind == Kind::Block) {
    if (sh.block_unsafe.count(&c.irep) != 0 || sh.block_unsafe_all) return -1;
    const auto f = sh.frame_owner.find(&c.irep);
    if (f == sh.frame_owner.end()) return -1;
    owner_irep = f->second;
  } else if (c.kind == Kind::Method) {
    owner_irep = &c.irep;
  } else {
    return -1;
  }
  // Singleton self-calls (`def self.a` calling sibling `self.b`): self is the class or module
  if (sh.singleton_bodies.count(owner_irep) != 0) {
    const auto caller = sh.lexical.find(owner_irep);
    if (caller == sh.lexical.end() || caller->second.empty()) return -1;
    std::string caller_norm = caller->second;
    for (char &ch : caller_norm) {
      if (ch == '|') ch = ':';
    }
    if (caller_norm == "?" || kCoreSuper.count(caller_norm) != 0 || caller_norm == "Object" ||
        caller_norm == "BasicObject" || caller_norm == "Kernel")
      return -1;
    return singleton_self_target_impl(sh, caller_norm, name, disabled, no_bind);
  }
  if (sh.instance_defs.count(owner_irep) == 0) return -1;
  const bool is_native_name = sh.native_names.count(name) != 0;
  if ((is_native_name && sh.native_owners.empty()) || no_bind.count(name) != 0) return -1;
  const auto caller = sh.lexical.find(&c.irep);
  if (caller == sh.lexical.end() || caller->second.empty()) return -1;
  std::string caller_norm = caller->second;
  for (char &ch : caller_norm) {
    if (ch == '|') ch = ':';
  }
  if (kCoreSuper.count(caller_norm) != 0 || caller_norm == "Object" || caller_norm == "BasicObject" ||
      caller_norm == "Kernel") {
    // Reopened concrete core class self-calls (e.g., String#present? -> blank?): safe when the core class has no
    // program subclass and defines a unique bindable instance method of `name`.
    if (is_concrete_core_class(caller_norm) && !disabled && !sh.direct_disabled && !g_chain_unknown_global &&
        !g_subclass_unknown && !is_native_name && sh.dm_id < 0 && sh.dyn_reader < 0 && sh.dyn_writer < 0 &&
        sh.direct_no_bind.count(name) == 0 && !is_foreign_singleton(name) && !core_class_has_subclass(caller_norm) &&
        name != "new" && name != "call" && name != "method_missing" && name != "respond_to_missing?" &&
        name.rfind("initialize", 0) != 0) {
      bool aliased = false;
      for (const auto &al : sh.aliases) {
        if (al.first == name || al.second == name) { aliased = true; break; }
      }
      if (!aliased) {
        const auto named = sh.methods_named.find(name);
        if (named != sh.methods_named.end()) {
          int found = -1;
          for (const int m : named->second) {
            std::string home = method_home_raw(sh, m);
            for (char &ch : home) {
              if (ch == '|') ch = ':';
            }
            if (home != caller_norm) continue;
            if (found >= 0 || !method_bindable(sh, m, -1)) { found = -1; break; }
            found = m;
          }
          if (found >= 0) return found;
        }
      }
    }
    return -1;
  }
  for (const mrb::Irep *mb : sh.module_bodies) {
    if (body_cref(sh, mb) == caller_norm) {
      return (disabled || sh.direct_disabled) ? -1 : module_uniform_method_on(sh, caller_norm, name);
    }
  }
  if (is_native_name) {
    return (disabled || sh.direct_disabled) ? -1 : subclass_uniform_method_on(sh, caller_norm, name, -1, true);
  }
  (void)no_subclass;
  // the numbers emit_method_branches tests for the name
  std::set<int> ids;
  const auto named = sh.methods_named.find(name);
  if (named != sh.methods_named.end()) ids.insert(named->second.begin(), named->second.end());
  const bool writer = !name.empty() && name.back() == '=';
  if (attr_ident(writer ? name.substr(0, name.size() - 1) : name)) {
    const int dyn = writer ? sh.dyn_writer : sh.dyn_reader;
    // the run-time accessor (dyn_reader/dyn_writer) can answer an identifier here only when an accessor was defined at run
    // time on this class or one of its ancestors: a body with a run-time accessor site is the only one that defines such a
    // method, and only there can these run with self = this class (the call at hand passes one). Refuse the placeholder
    // when no such body's scope is in this caller's chain, and refuse when the caller's chain has a mixin (a module's
    // accessor may be defined on any class that includes it).
    if (dyn >= 0 && (sh.dyn_scopes.empty() || sh.dyn_any_scope)) {
      ids.insert(dyn);
    } else if (dyn >= 0) {
      std::vector<std::string> chain;
      bool intersects = false;
      if (class_chain(sh, caller->second, chain)) {
        const auto last = [](const std::string &s) {
          const std::size_t p = s.rfind("::");
          return p == std::string::npos ? s : s.substr(p + 2);
        };
        for (const std::string &s : chain)
          for (const std::string &d : sh.dyn_scopes)
            if (last(s) == last(d)) { intersects = true; break; }
      } else {
        intersects = true; // a mixin in the chain: keep the placeholder
      }
      if (intersects) ids.insert(dyn);
    }
  }
  if (sh.dm_id >= 0) ids.insert(sh.dm_id);
  if (ids.size() != 1) {
    if (ids.size() > 1 && !sh.direct_disabled) {
      std::string scope = caller->second;
      for (char &ch : scope) {
        if (ch == '|') ch = ':';
      }
      int m = subclass_uniform_method_on(sh, scope, name, -1, true);
      if (m < 0) m = self_uniform_method_on(sh, scope, name, true);
      if (m >= 0) return m;
    }
    return -1;
  }
  if (no_subclass.count(last_name_segment(caller->second)) != 0) {
    if (disabled || sh.direct_disabled) return -1;
    int m = subclass_uniform_method_on(sh, caller_norm, name, -1, true);
    if (m < 0) m = self_uniform_method_on(sh, caller_norm, name, true);
    return m;
  }
  const int m = *ids.begin();
  if (m == sh.dm_id || !method_bindable(sh, m, -1)) return -1;
  const std::string home_raw = method_home_raw(sh, m);
  if (home_raw.empty()) return -1;
  if (home_raw != caller->second && !on_caller_chain(sh, caller->second, home_raw)) return -1;
  return m;
}

// Multi-arm inline dispatch (owner_call): when a send has no single direct target, but all program definitions of
// `name` are 2..3 non-module instance methods with known class names and no native/dynamic/alias/accessor/method_missing
// ambiguity, return (method_id, class_name) sorted with subclasses before superclasses.
std::vector<std::pair<int, std::string>> owner_call_arms(const Shared &sh, const Ctx &c, SendMode mode,
                                                         const std::string &name, unsigned n, unsigned k, bool has_blk,
                                                         bool native) {
  if (native || g_module_mode || sh.direct_disabled || sh.dm_id >= 0 || sh.dyn_reader >= 0 || sh.dyn_writer >= 0) return {};
  if ((mode != SendMode::kDirect && mode != SendMode::kSelf) || has_blk || k != 0 || n == 15) return {};
  if (mode == SendMode::kDirect && (sh.visibility_all || sh.visibility_names.count(name) != 0)) return {};
  if (c.kind == Kind::Class || c.kind == Kind::Block) return {};
  if (name == "new" || name == "method_missing" || name == "respond_to_missing?" || name.rfind("initialize", 0) == 0) return {};
  // (cause, result, lineno ...: a receiver of no arm's class may be the builtin's)
  if (mruby_builtin_name(name) || core_extra_method(name, n) >= 0) return {};
  if (sh.native_names.count(name) != 0 || sh.direct_no_bind.count(name) != 0 || sh.top.count(name) != 0) return {};
  if (sh.methods_named.count("method_missing") != 0 || sh.native_names.count("method_missing") != 0) return {};
  if (runtime_id(sh, name)) return {};
  for (const auto &al : sh.aliases) {
    if (al.first == name || al.second == name) return {};
  }
  for (const auto &acc : sh.accessors) {
    std::string base = acc.second.first;
    if (!base.empty() && base[0] == '@') base.erase(0, 1);
    if (acc.second.second ? base + "=" == name : base == name) return {};
  }
  const auto named = sh.methods_named.find(name);
  if (named == sh.methods_named.end()) return {};
  std::set<int> uniq(named->second.begin(), named->second.end());
  if (uniq.size() < 2 || uniq.size() > 3) return {};
  std::vector<std::pair<int, std::string>> arms;
  std::set<std::string> seen_homes;
  for (const int m : uniq) {
    if (m < 0 || static_cast<std::size_t>(m) >= sh.methods.size() || sh.accessors.count(m) != 0) return {};
    const mrb::Irep *body = sh.methods[static_cast<std::size_t>(m)];
    if (body == nullptr || sh.pruned.count(body) != 0 || sh.instance_defs.count(body) == 0) return {};
    Params bp;
    if (!body_params(*body, bp) || bp.kd != 0 || bp.kdict) return {};
    if (!arity_takes(*body, n)) return {};
    const auto home_it = sh.lexical.find(body);
    if (home_it == sh.lexical.end() || home_it->second.empty()) return {};
    std::string home = home_it->second;
    for (char &ch : home) {
      if (ch == '|') ch = ':';
    }
    if (home == "?" || kCoreSuper.count(home) != 0 || home == "Object" || home == "BasicObject" || home == "Kernel") return {};
    if (mode == SendMode::kDirect && sh.visibility_scopes.count(home) != 0) return {};
    for (const mrb::Irep *mb : sh.module_bodies) {
      if (body_cref(sh, mb) == home) return {};
    }
    if (!seen_homes.insert(home).second) return {};
    arms.push_back({m, home});
  }
  for (std::size_t i = 0; i < arms.size(); ++i) {
    for (std::size_t j = i + 1; j < arms.size(); ++j) {
      const bool ij = may_inherit(sh, arms[i].second, arms[j].second);
      const bool ji = may_inherit(sh, arms[j].second, arms[i].second);
      if (ij && ji) return {};
    }
  }
  // Subclasses before superclasses, otherwise by method number: each arm (they are in number order) goes before the first
  // arm placed that its class may inherit from, or last. Not a std::sort by "inherits, else the number": that is no
  // ordering (C < A by inheritance, A < B and B < C by number), so what a sort makes of it is the library's choice, and
  // an arm of a superclass before its subclass's would take the subclass's instances.
  std::vector<std::pair<int, std::string>> sorted;
  for (const auto &arm : arms) {
    auto at = sorted.begin();
    while (at != sorted.end() && !may_inherit(sh, arm.second, at->second)) ++at;
    sorted.insert(at, arm);
  }
  return sorted;
}

// MIXIN_ONLY: the target of a self call under a program that prepends, extends or evals a block, or -1. The name has one
// method in the whole program, written as a def in a class or module body, so whatever a mixin or an eval does to the chain,
// no other method of the name is there to be found first: a second def (in a block, a module, a singleton) is a second
// method, a define_method or attr_* outside a class body is dm_id or dyn_reader, and a removal or a computed send keeps
// direct_disabled. Refused too for a name a builtin module or a native may bring.
int sole_self_target(const Shared &sh, const Ctx &c, const std::string &name) {
  if (g_module_mode || sh.dm_id >= 0 || sh.dm_dynamic || sh.dyn_names || sh.dyn_reader >= 0 || sh.dyn_writer >= 0) return -1;
  if (sh.top.count(name) != 0 || sh.native_names.count(name) != 0 || mruby_builtin_name(name) ||
      core_extra_method(name, 0) >= 0 || core_extra_method(name, 1) >= 0 || core_extra_method(name, 2) >= 0 || sh.direct_no_bind.count(name) != 0)
    return -1;
  if (name == "new" || name == "call" || name == "method_missing" || name == "respond_to_missing?" ||
      name.rfind("initialize", 0) == 0)
    return -1;
  for (const auto &al : sh.aliases) {
    if (al.first == name || al.second == name) return -1;
  }
  const mrb::Irep *owner = &c.irep;
  if (c.kind == Kind::Block) {
    const auto f = sh.frame_owner.find(&c.irep);
    if (sh.block_unsafe.count(&c.irep) != 0 || sh.block_unsafe_all || f == sh.frame_owner.end()) return -1;
    owner = f->second;
  } else if (c.kind != Kind::Method) {
    return -1;
  }
  if (sh.instance_defs.count(owner) == 0) return -1;
  const auto caller = sh.lexical.find(owner);
  const auto named = sh.methods_named.find(name);
  if (caller == sh.lexical.end() || caller->second.empty() || named == sh.methods_named.end()) return -1;
  const std::set<int> ids(named->second.begin(), named->second.end());
  if (ids.size() != 1) return -1;
  const int m = *ids.begin();
  if (m < 0 || static_cast<std::size_t>(m) >= sh.methods.size() || sh.accessors.count(m) != 0) return -1;
  const mrb::Irep *body = sh.methods[static_cast<std::size_t>(m)];
  if (body == nullptr || sh.pruned.count(body) != 0 || sh.instance_defs.count(body) == 0 || !method_bindable(sh, m, -1))
    return -1;
  const std::string home = method_home_raw(sh, m);
  if (home.empty() || (home != caller->second && !on_caller_chain(sh, caller->second, home))) return -1;
  return m;
}

// CORE_REDEF_LOWER: a body of Enumerable's, when a collection may run the program's method of it: self is then not one of
// the program's objects, and no self call there binds to a method of theirs
bool redef_core_self(const Shared &sh, const Ctx &c) {
  if (g_redef.enum_names.empty()) return false;
  const mrb::Irep *body = &c.irep;
  if (const auto f = sh.frame_owner.find(body); f != sh.frame_owner.end()) body = f->second;
  const auto lex = sh.lexical.find(body);
  return lex != sh.lexical.end() && lex->second == "Enumerable";
}

int direct_static_target(const Shared &sh, const Ctx &c, const std::string &name) {
  if (!g_direct_static_sends || redef_core_self(sh, c)) return -1;
  if (sh.direct_mixin_only) return sole_self_target(sh, c, name);
  return direct_target_under(sh, c, name, sh.direct_disabled, sh.direct_no_subclass, sh.direct_no_bind);
}

// ARG_SHAPES (bc2cpp's codegen_arg_shapes.rb): a self call with a literal block, or to a target with a `&blk` or rest
// parameter, binds direct under direct_static_prepare's proof with no flag. Soundness: that proof runs on a copy of
// the Shared (g_shape_proof), so the flag's fields and their readers (g_new_safe, typed natives) are unchanged; a
// splat (n = 15) stays on dispatch, its length not being proven.
struct DirectProof {
  bool disabled = true;  // until shape_proof_prepare has run on the module
  std::set<std::string> no_subclass, no_bind;
};
DirectProof g_shape_proof;

void shape_proof_prepare(const mrb::Irep &root) {
  Shared scan;
  direct_static_prepare(scan, root);
  g_shape_proof = DirectProof{scan.direct_disabled, std::move(scan.direct_no_subclass), std::move(scan.direct_no_bind)};
}

// The count is checked here, as mrbbc_find's check_arity does for the lookup this form skips: a count the callee does not
// take (or any keyword) stays on dispatch, which raises the ArgumentError.
int direct_self_target(const Shared &sh, const Ctx &c, const std::string &name, unsigned n, unsigned k, bool has_blk) {
  if (n == 15 || k != 0 || redef_core_self(sh, c)) return -1;
  const DirectProof &p = g_shape_proof;
  const int m = g_direct_static_sends ? direct_static_target(sh, c, name)
                                      : direct_target_under(sh, c, name, p.disabled, p.no_subclass, p.no_bind);
  if (m < 0) return -1;
  if (sh.accessors.count(m) != 0) {
    const unsigned want = sh.accessors.at(m).second ? 1u : 0u;
    if (n != want || has_blk || !g_direct_static_sends) return -1;
    return m;
  }
  Params bp;
  if (!body_params(*sh.methods[m], bp)) return -1;
  if ((bp.kd != 0 || bp.kdict) && !required_keywords(*sh.methods[m]).empty()) return -1;
  if (static_cast<long>(n) < bp.req + bp.post || (bp.rest == 0 && static_cast<long>(n) > bp.len())) return -1;
  if (!g_direct_static_sends && !has_blk && bp.rest == 0 && !bp.blk) return -1;
  return m;
}

// VERIFIED_DIRECT: the method a self call of name is predicted to find, for a site that nothing proves (a removal by name, a
// computed send, define_method and the rest may all rebind it), or -1. A prediction needs no proof: the site asks the
// runtime's lookup at each call and calls the method direct only when the lookup gives this number (lower_send). The one
// def of the name in the program; with more than one, the one in the caller's own class or module.
int predicted_self_target(const Shared &sh, const Ctx &c, const std::string &name, unsigned n) {
  if (!g_direct_static_sends || g_module_mode || g_no_ic || (c.kind != Kind::Method && c.kind != Kind::Block)) return -1;
  if (name == "new" || name == "call" || name == "method_missing" || name == "respond_to_missing?" || name.rfind("initialize", 0) == 0)
    return -1;
  const mrb::Irep *owner = &c.irep;
  if (c.kind == Kind::Block) {
    const auto f = sh.frame_owner.find(&c.irep);
    if (f == sh.frame_owner.end()) return -1;
    owner = f->second;
  }
  const auto caller = sh.lexical.find(owner);
  const auto named = sh.methods_named.find(name);
  if (named == sh.methods_named.end()) return -1;
  std::set<int> all, own;
  for (const int m : named->second) {
    if (m < 0 || static_cast<std::size_t>(m) >= sh.methods.size() || sh.accessors.count(m) != 0) continue;
    const mrb::Irep *body = sh.methods[static_cast<std::size_t>(m)];
    if (body == nullptr || sh.instance_defs.count(body) == 0 || !method_bindable(sh, m, n)) continue;
    all.insert(m);
    if (caller != sh.lexical.end() && !caller->second.empty() && method_home_raw(sh, m) == caller->second) own.insert(m);
  }
  // ATTR_LINK: in a class the link gives the attribute, with no def of the name of its own, the one method of the name that a
  // block defines (a class_eval or module_eval block's def: Rails compiles each attribute method once into a shared module and
  // gives it to every model by define_method of its UnboundMethod, which UM_PLAIN makes an entry of this number)
  std::set<int> linked;
  if (own.empty() && sh.um_plain && caller != sh.lexical.end()) {
    const auto cls = g_attr_link.classes.find(caller->second);
    const bool writer = !name.empty() && name.back() == '=';
    const std::string attr = writer ? name.substr(0, name.size() - 1) : name;
    const std::string &mark = writer ? g_attr_link.writer : g_attr_link.reader;
    if (cls != g_attr_link.classes.end() && cls->second.count(attr) != 0 && n == (writer ? 1u : 0u)) {
      for (const int m : named->second) {
        if (m < 0 || static_cast<std::size_t>(m) >= sh.methods.size() || sh.accessors.count(m) != 0) continue;
        const mrb::Irep *body = sh.methods[static_cast<std::size_t>(m)];
        if (body == nullptr || sh.block_defs.count(body) == 0 || sh.singleton_bodies.count(body) != 0 || sh.pruned.count(body) != 0 ||
            !arity_takes(*body, n))
          continue;
        if (!mark.empty() && std::find(body->syms.begin(), body->syms.end(), mark) == body->syms.end()) continue;
        linked.insert(m);
      }
    }
  }
  const std::set<int> &pick = linked.size() == 1 ? linked : all.size() == 1 ? all : own;
  if (pick.size() != 1) return -1;
  const int m = *pick.begin();
  g_attr_link_pick = &pick == &linked;
  Params bp;
  if (!body_params(*sh.methods[static_cast<std::size_t>(m)], bp) || bp.kd != 0 || bp.kdict) return -1;
  if (static_cast<long>(n) < bp.req + bp.post || (bp.rest == 0 && static_cast<long>(n) > bp.len())) return -1;
  return m;
}

// CALL_INLINE (docs/notes/bc2cpp-unported-rules.md, codegen_call_inline.rb): a direct-bound call of a straight-line callee
// is lowered as its body, in the caller's frame, instead of being called. The callee's registers are mapped into the
// caller's frame (Ctx::regmap): the receiver and the argument registers are the call's own registers (no copies), the
// callee's other registers are appended past the caller's own (one slot of kV() per register, scanned by the collector as
// the frame's other slots are). The callee must be branchy register code only: no calls, no blocks, no rescue, no
// constants, at most kInlineCallMaxInsns instructions past its ENTER, and every jump inside its own body.
constexpr int kInlineCallMaxInsns = 24;
bool esc_blocked(const EscPlan &p, std::size_t pc);  // defined after EscPlan

// Accessors and methods that only run non-unwinding builtins/binary ops or calls to other non-unwinding program methods
// cannot trigger unwind_pending (non-local return/break).
bool method_cannot_unwind_rec(Shared &sh, int m, std::set<int> &visiting);
int inline_binary(const Shared &sh, const mrb::Irep &body, const mrb::Insn &in);

bool send_name_cannot_unwind_rec(Shared &sh, const std::string &name, std::set<int> &visiting) {
  if (g_module_mode) return false;
  if (sh.native_names.count(name) != 0) return false;
  if (runtime_id(sh, name)) return false;
  if (sh.defined.count("method_missing") != 0 || sh.basic_object) return false;
  if (mruby_object_method_name(name)) return false;
  if (const auto it = sh.no_unwind_name_cache.find(name); it != sh.no_unwind_name_cache.end()) return it->second;
  const auto named = sh.methods_named.find(name);
  if (named == sh.methods_named.end() || named->second.empty()) return false;
  for (const int cm : named->second) {
    if (!method_cannot_unwind_rec(sh, cm, visiting)) return false;
  }
  if (visiting.empty()) sh.no_unwind_name_cache[name] = true;
  return true;
}

bool send_name_cannot_unwind(Shared &sh, const std::string &name) {
  std::set<int> visiting;
  return send_name_cannot_unwind_rec(sh, name, visiting);
}

bool method_cannot_unwind_rec(Shared &sh, int m, std::set<int> &visiting) {
  if (m < 0 || static_cast<std::size_t>(m) >= sh.methods.size()) return false;
  if (sh.accessors.count(m) != 0) return true;
  if (const auto it = sh.no_unwind_cache.find(m); it != sh.no_unwind_cache.end()) return it->second;
  if (visiting.count(m) != 0) return false;
  visiting.insert(m);
  auto cache = [&](bool v) {
    visiting.erase(m);
    return sh.no_unwind_cache[m] = v;
  };
  const mrb::Irep *body = method_body(sh, m);
  if (body == nullptr || sh.pruned.count(body) != 0 || !body->reps.empty()) return cache(false);
  std::vector<mrb::Insn> insns;
  try {
    insns = decode_lowered(*body);
  } catch (const std::exception &) {
    return cache(false);
  }
  for (const auto &in : insns) {
    switch (in.op) {
      case mrb::OP_SEND:
      case mrb::OP_SEND0:
      case mrb::OP_SSEND:
      case mrb::OP_SSEND0: {
        if (in.op == mrb::OP_SEND || in.op == mrb::OP_SSEND) {
          const unsigned argc = in.args.at(2);
          if ((argc & 0x0fu) == 15u || (argc >> 4) != 0u) return cache(false);
        }
        const std::string name = sym_at(*body, in.args.at(1), in.pc);
        if (in.op == mrb::OP_SEND && inline_binary(sh, *body, in) >= 0 && sh.defined.count("coerce") == 0 &&
            (name != "!=" || sh.defined.count("==") == 0)) {
          break;
        }
        if (send_name_cannot_unwind_rec(sh, name, visiting)) break;
        return cache(false);
      }
      case mrb::OP_SENDB:
      case mrb::OP_SSENDB:
      case mrb::OP_SUPER:
      case mrb::OP_CALL:
      case mrb::OP_RETURN_BLK:
      case mrb::OP_BREAK:
        return cache(false);
      default:
        break;
    }
  }
  return cache(true);
}

bool method_cannot_unwind(Shared &sh, int m) {
  std::set<int> visiting;
  return method_cannot_unwind_rec(sh, m, visiting);
}

// CALL_INLINE: the operator of a send in an inlined body that is the runtime's own as ADD's is (`&`, `|`, `^`, `>>`, `%`, ...:
// binary_method), one argument, a name neither the program nor a native defines; -1 for any other send.
int inline_binary(const Shared &sh, const mrb::Irep &body, const mrb::Insn &in) {
  int op = 0;
  if (in.op != mrb::OP_SEND || in.args.at(2) != 1) return -1;
  const std::string name = sym_at(body, in.args.at(1), in.pc);
  if (!binary_method(name, op) || sh.defined.count(name) != 0 || sh.native_names.count(name) != 0 || sh.top.count(name) != 0 ||
      g_module_mode)
    return -1;
  return op;
}

// The eligible, decoded body of a method number m, or nullptr. Cached: the decode and the check are done once per method.
const Shared::InlCallee *inline_callee(Shared &sh, int m) {
  if (sh.inl_no.count(m) != 0) return nullptr;
  const auto found = sh.inl_ok.find(m);
  if (found != sh.inl_ok.end()) return &found->second;
  auto refute = [&sh, m]() -> const Shared::InlCallee * { sh.inl_no.insert(m); return nullptr; };
  const mrb::Irep *body = method_body(sh, m);
  if (body == nullptr || !body->catches.empty() || !body->reps.empty()) return refute();
  if (sh.method_ids.count(body) == 0 && sh.dm_bodies.count(body) == 0) return refute();
  std::vector<mrb::Insn> insns;
  try {
    insns = decode_lowered(*body);
  } catch (const std::exception &) {
    return refute();
  }
  if (insns.empty() || insns[0].op != mrb::OP_ENTER) return refute();
  Params lp;
  if (!body_params(*body, lp)) return refute();
  // (an optional parameter's ENTER picks where the body starts by the count of arguments: the body here runs from its top)
  if (lp.opt != 0 || lp.rest != 0 || lp.kd != 0 || lp.kdict || lp.blk || lp.noblock) return refute();
  int count = 0, returns = 0;
  std::set<std::size_t> pcs;
  for (const auto &in : insns) pcs.insert(in.pc);
  const std::set<std::size_t> landing = landing_pcs(*body, insns);
  for (std::size_t i = 0; i < insns.size(); ++i) {
    const auto &in = insns[i];
    if (in.op == mrb::OP_EXT1 || in.op == mrb::OP_EXT2 || in.op == mrb::OP_EXT3 || in.op == mrb::OP_ENTER) continue;
    ++count;
    if (count > kInlineCallMaxInsns) return refute();
    switch (in.op) {
      case mrb::OP_NOP: case mrb::OP_MOVE:
      case mrb::OP_LOADL: case mrb::OP_LOADI8: case mrb::OP_LOADINEG: case mrb::OP_LOADI16: case mrb::OP_LOADI32:
      case mrb::OP_LOADI__1: case mrb::OP_LOADI_0: case mrb::OP_LOADI_1: case mrb::OP_LOADI_2: case mrb::OP_LOADI_3:
      case mrb::OP_LOADI_4: case mrb::OP_LOADI_5: case mrb::OP_LOADI_6: case mrb::OP_LOADI_7:
      case mrb::OP_LOADSYM: case mrb::OP_LOADNIL: case mrb::OP_LOADSELF: case mrb::OP_LOADTRUE: case mrb::OP_LOADFALSE:
      case mrb::OP_GETIV: case mrb::OP_SETIV: case mrb::OP_GETIDX: case mrb::OP_GETIDX0: case mrb::OP_SETIDX:
      case mrb::OP_ADD: case mrb::OP_SUB: case mrb::OP_MUL: case mrb::OP_DIV: case mrb::OP_ADDI: case mrb::OP_SUBI:
      case mrb::OP_EQ: case mrb::OP_LT: case mrb::OP_LE: case mrb::OP_GT: case mrb::OP_GE:
      case mrb::OP_JMP: case mrb::OP_JMPIF: case mrb::OP_JMPNOT: case mrb::OP_JMPNIL:
      case mrb::OP_RETURN: case mrb::OP_RETNIL: case mrb::OP_RETTRUE: case mrb::OP_RETFALSE: case mrb::OP_RETSELF:
        break;
      // ISA_INLINE's pair (class_test): the constant, read only by the is_a? or kind_of? after it. The test is inline for the
      // common receivers and a call of the runtime for the rest, which the site's unwind check follows.
      case mrb::OP_GETCONST: {
        const ClassTest t = i + 1 < insns.size() ? class_test(sh, *body, insns, landing, i + 1) : ClassTest();
        if (t.found() && !t.eqq && t.get == i) break;
        // (a constant the closed world resolves: an immediate, or the slot its definition wrote. No lookup, so no raise.)
        if (closed_const(sh, *body, in.pc, sym_at(*body, in.args.at(1), in.pc)).kind == 0) return refute();
        break;
      }
      case mrb::OP_SEND: {
        if (inline_binary(sh, *body, in) >= 0) break;
        if (const ClassTest t = class_test(sh, *body, insns, landing, i); !t.found() || t.eqq || t.get + 1 != i) return refute();
        break;
      }
      default:
        return refute();
    }
    if (in.op == mrb::OP_RETURN || in.op == mrb::OP_RETNIL || in.op == mrb::OP_RETTRUE || in.op == mrb::OP_RETFALSE ||
        in.op == mrb::OP_RETSELF)
      ++returns;
    if (in.op == mrb::OP_LOADL) {
      const mrb::Pool &k = pool_at(*body, in.args.at(1), in.pc);
      std::int64_t value = 0;
      if (k.kind != mrb::Pool::Kind::Int &&
          !(k.kind == mrb::Pool::Kind::BigInt && bigint_value(k, value)))
        return refute();
    }
    if (in.op == mrb::OP_LOADSYM) {
      const std::string &name = sym_at(*body, in.args.at(1), in.pc);
      if (name.find('\0') != std::string::npos) return refute();
    }
    // a jump forward only: emit_inline_call places a target's label when it comes to it (a loop is a call)
    if (in.op == mrb::OP_JMP || cond_jump(in.op)) {
      const std::size_t to = jump_target(in, s16(in.args.at(in.op == mrb::OP_JMP ? 0 : 1)));
      if (to <= in.pc || pcs.count(to) == 0) return refute();
    }
  }
  if (returns == 0) return refute();
  Shared::InlCallee e;
  e.body = body;
  e.insns = std::move(insns);
  e.len = lp.len();
  auto at = sh.inl_ok.emplace(m, std::move(e)).first;
  return &at->second;
}

// WORD_STORE_CALL: the method m is nothing but a WORD_STORE of its parameters, `def put32(out, at, v) =
// out.bytesplice(at, 4, [v].pack("V"))`: which parameter (1..) is the String, the place and the value, and the word's size in
// bytes (0: m is no such method). A self call bound direct to m asks the runtime for the store before it makes the call
// (lower_insn's SSEND): the method's frame was most of what a put cost a linker's relocation. pack and bytesplice are the core's
// (ary_operand_core, a closed-world rule), as for WORD_STORE.
struct WordStoreCallee {
  int size = 0;
  unsigned params = 0, str = 0, at = 0, value = 0;
};
const WordStoreCallee &word_store_callee(Shared &sh, int m) {
  static std::map<std::pair<const Shared *, int>, WordStoreCallee> known;
  const auto found = known.find({&sh, m});
  if (found != known.end()) return found->second;
  WordStoreCallee &w = known[{&sh, m}];
  const mrb::Irep *body = method_body(sh, m);
  if (g_compact || body == nullptr || !body->catches.empty() || !body->reps.empty()) return w;
  if (sh.method_ids.count(body) == 0 && sh.dm_bodies.count(body) == 0) return w;
  std::vector<mrb::Insn> insns;
  try {
    insns = decode_lowered(*body);
  } catch (const std::exception &) {
    return w;
  }
  Params lp;
  if (insns.size() < 6 || insns[0].op != mrb::OP_ENTER || !body_params(*body, lp)) return w;
  if (lp.opt != 0 || lp.rest != 0 || lp.kd != 0 || lp.kdict || lp.blk || lp.noblock || lp.len() != 3) return w;
  const std::size_t n = insns.size();
  const mrb::Insn &ary = insns[n - 5], &lit = insns[n - 4], &pack = insns[n - 3], &splice = insns[n - 2], &ret = insns[n - 1];
  if (ary.op != mrb::OP_ARRAY || ary.args.at(1) != 1 || ary.args.at(0) < 3) return w;
  const unsigned a = ary.args.at(0);
  if (a - 3 < body->nlocals) return w;
  if ((lit.op != mrb::OP_STRING && lit.op != mrb::OP_FSTRING) || lit.args.at(0) != a + 1 || pack.op != mrb::OP_SEND ||
      pack.args.at(0) != a || pack.args.at(2) != 1 || splice.op != mrb::OP_SEND || splice.args.at(0) != a - 3 ||
      splice.args.at(2) != 3 || ret.op != mrb::OP_RETURN || ret.args.at(0) != a - 3)
    return w;
  if (sym_at(*body, pack.args.at(1), pack.pc) != "pack" || sym_at(*body, splice.args.at(1), splice.pc) != "bytesplice" ||
      !ary_operand_core(sh, "pack") || !ary_operand_core(sh, "bytesplice"))
    return w;
  const std::string format = pool_at(*body, lit.args.at(1), lit.pc).s;
  const int size = format == "V" || format == "L<" || format == "l<" ? 4 : format == "Q<" || format == "q<" ? 8 : 0;
  // what the four temporaries hold at the ARRAY: a parameter each, and the constant length
  unsigned from[4] = {0, 0, 0, 0};
  long long len = -1;
  for (std::size_t i = 1; i + 5 < n; ++i) {
    const mrb::Insn &in = insns[i];
    const unsigned dst = in.args.empty() ? 0 : in.args.at(0);
    long long k = 0;
    if (dst + 3 < a || dst > a) return w;
    if (in.op == mrb::OP_MOVE && in.args.at(1) >= 1 && in.args.at(1) <= 3 && dst != a - 1) {
      from[dst - (a - 3)] = in.args.at(1);
    } else if (loadi_value(in, k) && dst == a - 1) {
      len = k;
    } else {
      return w;
    }
  }
  if (size == 0 || len != size || from[0] == 0 || from[1] == 0 || from[3] == 0) return w;
  w.params = 3;
  w.str = from[0];
  w.at = from[1];
  w.value = from[3];
  w.size = size;
  return w;
}

// CMP_DIRECT: a comparison whose operands were loaded just for it (`c >= 9`: MOVE, LOADI, GE), with the conditional jump
// after it. Two small integers are compared where they are, and jump: no copy of an operand is stored, as nothing reads those
// registers later (liveness), and the boolean only on an edge where something does (the last `b` of `return a && b`). Any
// other operand goes on to the instructions as they are, less the path for two small integers (Ctx::ints_done).
struct CmpDirect {
  std::size_t cmp = 0, jump = 0;  // the comparison's and the jump's indexes (jump 0: none)
  int op = 0;
  unsigned lhs = 0, rhs = 0;      // the registers that hold the operands before the first instruction
  bool imm = false;               // the right operand is the integer k
  long long k = 0;
  unsigned a = 0;                 // the boolean's register, and whether the jump's target and the code past the jump read it
  bool at_taken = false, at_fall = false;
  bool ret = false;               // `jump` is the RETURN of the boolean (cmp_direct's rets)
  std::size_t taken = 0;          // the jump's target (its index)
};

// (mrb_lower_plans.hpp)
void inline_cmp_direct(Ctx &c, const mrb::Irep &body, const std::vector<mrb::Insn> &insns, const std::set<std::size_t> &landing, std::size_t qi,
                       const std::function<std::string(std::size_t)> &label_of, const std::function<void(bool)> &ret, CmpDirect &group,
                       std::string &done);

// The direct-bound call lowered as the callee's body: the value goes to R[a]. Returns false when the callee is not a
// candidate for this call (the call is left to dispatch).
// MRBBC_INLINE_WHY=NAME (stderr): where a call of the name is inlined, and why one bound direct is not
long g_inline_sites = 0;
const char *g_inline_why = std::getenv("MRBBC_INLINE_WHY");
bool emit_inline_call(Ctx &c, Shared &sh, int m, const std::string &name, unsigned a, unsigned recv, unsigned n,
                      const mrb::Insn &in) {
  if (!g_inline_calls || !g_coverage_map.empty() || m < 0) return false;
  if (const char *skip = std::getenv("MRBBC_INLINE_SKIP"); skip != nullptr && (" " + std::string(skip) + " ").find(" " + name + " ") != std::string::npos) return false;
  const Shared::InlCallee *e = inline_callee(sh, m);
  auto why = [&](const char *reason) {
    if (g_inline_why != nullptr && name == g_inline_why) std::fprintf(stderr, "call_inline: %s at pc %zu: %s\n", name.c_str(), in.pc, reason);
    return false;
  };
  if (e == nullptr) return why("the body is no candidate");
  if (e->len != static_cast<long>(n)) return why("not every parameter is given");  // (no rest, no keyword, no optional asked)
  if (c.spec_name == name || c.fret_meth || c.fret_acc) return why("the site asks a Float");  // the site's convention is not the caller's
  if (c.esc != nullptr && esc_blocked(*c.esc, c.pc)) return why("the escape plan has the call");  // leave it to it
  const mrb::Irep &body = *e->body;
  const unsigned params = static_cast<unsigned>(e->len);
  const unsigned extras = body.nregs > params + 1 ? static_cast<unsigned>(body.nregs) - params - 1 : 0;
  std::string slot;
  if (extras != 0) {
    slot = c.uniq();
    c.add_slot(slot, kV() * extras);
  }
  std::vector<unsigned> map(body.nregs);
  map[0] = recv;
  for (unsigned j = 1; j <= params; ++j) map[j] = a + j;
  for (unsigned j = 0; j < extras; ++j) {
    map[params + 1 + j] = static_cast<unsigned>(c.next++ - kFirstReg);
    c.line("(let %" + std::to_string(c.next - 1) + " (ptr unsigned_char) (offset $\"" + slot + "\" " + num(kV() * j) + "))");
  }
  const std::string done = done_label(c);
  std::map<std::size_t, std::string> labels;  // the labels of the inlined body's jumps, by the pc of the target
  auto label_of = [&labels, &c](std::size_t pc) {
    auto at = labels.find(pc);
    if (at != labels.end()) return at->second;
    const std::string l = done_label(c);
    labels.emplace(pc, l);
    return l;
  };
  // (a loop's jump back comes after its target)
  for (const mrb::Insn &q : e->insns) {
    if (q.op == mrb::OP_JMP) label_of(jump_target(q, s16(q.args.at(0))));
    else if (cond_jump(q.op)) label_of(jump_target(q, s16(q.args.at(1))));
  }
  // the callee's own locals start nil at each call, as a frame's do (`y = 1 if c; y`): the slot has what the last call left
  for (unsigned j = params + 1; j < body.nlocals && j < body.nregs; ++j) {
    const std::string local = "%" + std::to_string(map[j] + kFirstReg);
    store_tag(c, local, kTagNil);
  }
  const std::string dst = c.reg(a);
  // a return of true, or of false or nil (INLINE_COND)
  Ctx::InlineCond *const icond = c.icond != nullptr && c.icond->pc == in.pc && c.icond->name == name ? c.icond : nullptr;
  auto ret_tag = [&](int tag) {
    const bool yes = tag == kTagTrue;
    if (icond == nullptr || (yes ? icond->yes_live : icond->no_live)) store_tag(c, dst, tag);
    c.line("(goto " + (icond == nullptr ? done : yes ? icond->yes : icond->no) + ")");
    if (icond != nullptr) icond->used = true;
  };
  ++g_inline_sites;
  if (g_inline_why != nullptr && (name == g_inline_why || std::strcmp(g_inline_why, "*") == 0))
    std::fprintf(stderr, "call_inline: %s inlined at pc %zu\n", name.c_str(), in.pc);
  c.regmap = &map;
  const std::size_t site_pc = c.pc;  // (the site's own again after the body: an arm of a guard goes on lowering the send)
  const std::size_t synth = static_cast<std::size_t>(in.pc) * 131072 + 1;
  std::size_t synth_i = 0;
  const std::set<std::size_t> lands = landing_pcs(body, e->insns);
  CmpDirect cd;  // CMP_DIRECT: the group being lowered, and the label past it
  std::string cd_done;
  for (std::size_t qi = 0; qi < e->insns.size(); ++qi) {
    if (cd.jump != 0 && qi > cd.jump) {
      c.line("(label " + cd_done + ")");
      cd = CmpDirect{};
    }
    c.ints_done = cd.jump != 0 && qi == cd.cmp;
    const long long *rhs = c.ints_done && cd.imm ? &cd.k : nullptr;
    const mrb::Insn &q = e->insns[qi];
    const auto &x = q.args;
    if (q.op == mrb::OP_EXT1 || q.op == mrb::OP_EXT2 || q.op == mrb::OP_EXT3 || q.op == mrb::OP_ENTER) continue;
    c.pc = synth + synth_i++;
    const auto lab = labels.find(q.pc);
    if (lab != labels.end()) c.line("(label " + lab->second + ")");
    if (cd.jump == 0) inline_cmp_direct(c, body, e->insns, lands, qi, label_of, [&](bool v) { ret_tag(v ? kTagTrue : kTagFalse); }, cd, cd_done);
    switch (q.op) {
      case mrb::OP_NOP:
        break;
      case mrb::OP_GETCONST: {
        // (the type test after it reads the constant, a core class's only in its slow path; any other is a closed one)
        const std::set<std::size_t> landing = landing_pcs(body, e->insns);
        const ClassTest t = qi + 1 < e->insns.size() ? class_test(sh, body, e->insns, landing, qi + 1) : ClassTest();
        if (!(t.found() && !t.eqq && t.get == qi)) emit_closed(c, sh, closed_const(sh, body, q.pc, sym_at(body, x[1], q.pc)), x[0]);
        break;
      }
      case mrb::OP_SEND: {
        if (const int op = inline_binary(sh, body, q); op >= 0) {
          sh.shadow.insert(sym_at(body, x[1], q.pc));
          emit_binary(c, op, x[0], x[0] + 1);
          break;
        }
        // is_a? or kind_of? of the class the instruction before names (inline_callee checked the pair)
        const mrb::Insn &g = e->insns[qi - 1];
        const ClassTest t = class_test(sh, body, e->insns, landing_pcs(body, e->insns), qi);
        const std::string ok = done_label(c);
        int which = 0;
        reflection_method(sym_at(body, x[1], q.pc), which);
        const std::string cname = sym_at(body, g.args[1], g.pc);
        const bool ready = t.kind == kClassApart && emit_closed(c, sh, closed_const(sh, body, g.pc, cname), g.args[0]);
        if (ready || t.kind != kClassApart) emit_class_test(c, t, x[0], ok, !sh.basic_object);
        const auto scope = sh.lexical.find(&body);
        if (ready) {
        } else if (scope == sh.lexical.end() || scope->second.empty()) {
          c.line("(eval (call void &\"" + sym_str_fn("mrbbc_getconst") + "\" " + c.reg(g.args[0]) + " " + sym_str_arg(sh, cname) + "))");
        } else {
          const std::string sym = sym_str_arg(sh, cname), lex = sym_str_arg(sh, const_scope(sh, body));  // (in this order: EVAL_ORDER)
          c.line("(eval (call void &\"" + sym_str_fn("mrbbc_getconst_lex") + "\" " + c.reg(g.args[0]) + " " + lex + " " + sym + "))");
        }
        emit_call_checked(c, "mrbbc_reflect", c.reg(x[0]) + " " + c.reg(x[0]) + " " + c.reg(x[0] + 1) + " (const int " + num(which) + ")");
        c.line("(label " + ok + ")");
        break;
      }
      case mrb::OP_MOVE:
        c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(x[1]) + ")");
        break;
      case mrb::OP_LOADNIL:
        store_tag(c, c.reg(x[0]), kTagNil);
        break;
      case mrb::OP_LOADTRUE:
        store_tag(c, c.reg(x[0]), kTagTrue);
        break;
      case mrb::OP_LOADFALSE:
        store_tag(c, c.reg(x[0]), kTagFalse);
        break;
      case mrb::OP_LOADSELF:
        c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
        break;
      case mrb::OP_LOADI8:
        store_int_const(c, c.reg(x[0]), x[1]);
        break;
      case mrb::OP_LOADINEG:
        store_int_const(c, c.reg(x[0]), -static_cast<long long>(x[1]));
        break;
      case mrb::OP_LOADI16:
        store_int_const(c, c.reg(x[0]), s16(x[1]));
        break;
      case mrb::OP_LOADI32: {
        const std::uint32_t v = (x[1] << 16) + x[2];
        store_int_const(c, c.reg(x[0]), static_cast<std::int32_t>(v));
        break;
      }
      case mrb::OP_LOADI__1:
        store_int_const(c, c.reg(x[0]), -1);
        break;
      case mrb::OP_LOADI_0: case mrb::OP_LOADI_1: case mrb::OP_LOADI_2: case mrb::OP_LOADI_3:
      case mrb::OP_LOADI_4: case mrb::OP_LOADI_5: case mrb::OP_LOADI_6: case mrb::OP_LOADI_7:
        store_int_const(c, c.reg(x[0]), static_cast<long long>(q.op) - static_cast<long long>(mrb::OP_LOADI_0));
        break;
      case mrb::OP_LOADL: {
        // Int or 64-bit-fitting BigInt (checked in inline_callee)
        const mrb::Pool &k = pool_at(body, x[1], q.pc);
        std::int64_t value = k.kind == mrb::Pool::Kind::Int ? k.i : 0;
        if (k.kind == mrb::Pool::Kind::BigInt) bigint_value(k, value);
        store_int_const(c, c.reg(x[0]), value);
        break;
      }
      case mrb::OP_LOADSYM:
        c.line("(eval (call void &\"" + sym_str_fn("mrbbc_sym") + "\" " + c.reg(x[0]) + " " +
               sym_str_arg(sh, sym_at(body, x[1], q.pc)) + "))");
        break;
      case mrb::OP_GETIV: {
        if (g_no_ic) {
          const std::string raw = sym_at(body, x[1], q.pc);
          const long fslot = sh.instance_defs.count(&body) != 0 ? ivar_flat_slot_body(sh, body, raw) : -1;
          if (fslot >= 0) {
            c.line("(eval (call void &\"mrbbc_getiv_f\" " + c.reg(x[0]) + " " + c.reg(0) + " (const int " +
                   std::to_string(fslot) + ")))");
            break;
          }
          // IVAR_MODULE: a module's method inlined here reads its slot (mrbbc_getiv_s), as in its own function
          const long slot = module_slot_hint(sh, module_of_body(&body), raw);
          if (slot >= 0)
            c.line("(eval (call void &\"mrbbc_getiv_s\" " + c.reg(x[0]) + " " + c.reg(0) + " " + sym_iv_arg(sh, raw) +
                   " (const int " + std::to_string(slot) + ")))");
          else
            c.line("(eval (call void &\"" + sym_iv_fn(sh, raw, "mrbbc_getiv") + "\" " + c.reg(x[0]) + " " + c.reg(0) + " " +
                   sym_iv_arg(sh, raw) + "))");
        } else {
          const std::string raw = sym_at(body, x[1], q.pc);
          const std::string sym = sym_ns_arg(sh, raw);
          const std::string ic = ivar_ic(sh);
          // IVAR_DIRECT in an inlined body whose self is the caller's: the caller's guard is about that object
          const long dj = map[0] == 0 && !c.ivar_ok.empty() ? ivar_family_slot(c.ivar_cref, raw) : -1;
          const std::string direct = dj >= 0 && dj < c.ivar_need ? getiv_direct_open(c, c.ivar_ok, c.reg(0), dj, c.reg(x[0]), false, nullptr, c.ivar_obj) : "";
          emit_getiv(c, ic, c.reg(x[0]), c.reg(0), sym);
          if (!direct.empty()) c.line("(label " + direct + ")");
        }
        break;
      }
      case mrb::OP_SETIV: {
        if (g_no_ic) {
          const std::string raw = sym_at(body, x[1], q.pc);
          const long fslot = sh.instance_defs.count(&body) != 0 ? ivar_flat_slot_body(sh, body, raw) : -1;
          if (fslot >= 0) {
            c.line("(eval (call void &\"mrbbc_setiv_f\" " + c.reg(0) + " " + c.reg(x[0]) + " (const int " +
                   std::to_string(fslot) + ")))");
            break;
          }
          const long slot = module_slot_hint(sh, module_of_body(&body), raw);
          if (slot >= 0)
            c.line("(eval (call void &\"mrbbc_setiv_s\" " + c.reg(0) + " " + sym_iv_arg(sh, raw) + " " + c.reg(x[0]) +
                   " (const int " + std::to_string(slot) + ")))");
          else
            c.line("(eval (call void &\"" + sym_iv_fn(sh, raw, "mrbbc_setiv") + "\" " + c.reg(0) + " " +
                   sym_iv_arg(sh, raw) + " " + c.reg(x[0]) + "))");
        } else {
          const std::string raw = sym_at(body, x[1], q.pc);
          const std::string sym = sym_ns_arg(sh, raw);
          const long dj = map[0] == 0 && !c.ivar_ok.empty() ? ivar_family_slot(c.ivar_cref, raw) : -1;
          const std::string direct = dj >= 0 && dj < c.ivar_need ? setiv_direct_open(c, c.ivar_ok, c.reg(0), dj, c.reg(x[0]), c.ivar_obj) : "";
          emit_setiv(c, ivar_ic(sh), c.reg(0), sym, c.reg(x[0]));
          if (!direct.empty()) c.line("(label " + direct + ")");
        }
        break;
      }
      case mrb::OP_GETIDX:
      case mrb::OP_GETIDX0: {
        const bool zero_idx = q.op == mrb::OP_GETIDX0;
        std::string done;
        if (ary_index_plain(sh, "[]")) {
          done = done_label(c);
          emit_ary_get(c, sh, c.reg(x[0]), c.reg(zero_idx ? x[1] : x[0]), zero_idx ? std::string() : c.reg(x[0] + 1), 0, done);
        }
        if (zero_idx) c.line("(eval (call void &\"mrbbc_getidx0\" " + c.reg(x[0]) + " " + c.reg(x[1]) + "))");
        else c.line("(eval (call void &\"mrbbc_getidx_at\" " + c.reg(x[0]) + "))");
        if (!done.empty()) c.line("(label " + done + ")");
        break;
      }
      case mrb::OP_SETIDX: {
        std::string done;
        if (ary_index_plain(sh, "[]=")) {
          done = done_label(c);
          emit_ary_set(c, sh, c.reg(x[0]), c.reg(x[0] + 1), c.reg(x[0] + 2), done);
        }
        c.line("(eval (call void &\"mrbbc_setidx\" " + c.reg(x[0]) + " " + c.reg(x[0] + 1) + " " + c.reg(x[0] + 2) +
               "))");
        if (!done.empty()) c.line("(label " + done + ")");
        c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(x[0] + 2) + ")");
        break;
      }
      case mrb::OP_ADD: emit_binary(c, kOpAdd, x[0], x[0] + 1); break;
      case mrb::OP_SUB: emit_binary(c, kOpSub, x[0], x[0] + 1); break;
      case mrb::OP_MUL: emit_binary(c, kOpMul, x[0], x[0] + 1); break;
      case mrb::OP_DIV: emit_binary(c, kOpDiv, x[0], x[0] + 1); break;
      case mrb::OP_ADDI: emit_immediate(c, kOpAdd, x[0], static_cast<long long>(x[1])); break;
      case mrb::OP_SUBI: emit_immediate(c, kOpSub, x[0], static_cast<long long>(x[1])); break;
      case mrb::OP_EQ: emit_binary(c, kOpEq, x[0], x[0] + 1, rhs); break;
      case mrb::OP_LT: emit_binary(c, kOpLt, x[0], x[0] + 1, rhs); break;
      case mrb::OP_LE: emit_binary(c, kOpLe, x[0], x[0] + 1, rhs); break;
      case mrb::OP_GT: emit_binary(c, kOpGt, x[0], x[0] + 1, rhs); break;
      case mrb::OP_GE: emit_binary(c, kOpGe, x[0], x[0] + 1, rhs); break;
      case mrb::OP_JMP:
        c.line("(goto " + label_of(jump_target(q, s16(x[0]))) + ")");
        break;
      case mrb::OP_JMPIF:
      {
        const std::string to = label_of(jump_target(q, s16(x[1])));  // (before the test: EVAL_ORDER)
        c.line("(if " + truthy(c, c.reg(x[0])) + " (then (goto " + to + ")))");
        break;
      }
      case mrb::OP_JMPNOT:
      {
        const std::string to = label_of(jump_target(q, s16(x[1])));  // (before the test: EVAL_ORDER)
        c.line("(if " + falsy(c, c.reg(x[0])) + " (then (goto " + to + ")))");
        break;
      }
      case mrb::OP_JMPNIL:
      {
        const std::string to = label_of(jump_target(q, s16(x[1])));  // (before the test: EVAL_ORDER)
        c.line("(if " + is_nil(c, c.reg(x[0])) + " (then (goto " + to + ")))");
        break;
      }
      case mrb::OP_RETURN:
        c.line("(copy " + vsize() + " " + dst + " " + c.reg(x[0]) + ")");
        c.line("(goto " + done + ")");
        break;
      // the returns of nil, true, false and self (`return nil unless ...`, a predicate's last line)
      case mrb::OP_RETNIL: case mrb::OP_RETTRUE: case mrb::OP_RETFALSE:
        ret_tag(q.op == mrb::OP_RETNIL ? kTagNil : q.op == mrb::OP_RETTRUE ? kTagTrue : kTagFalse);
        break;
      case mrb::OP_RETSELF:
        c.line("(copy " + vsize() + " " + dst + " " + c.reg(0) + ")");
        c.line("(goto " + done + ")");
        break;
      default:
        c.regmap = nullptr;
        c.pc = site_pc;
        return false;
    }
  }
  c.regmap = nullptr;
  c.pc = site_pc;
  c.line("(label " + done + ")");
  return true;
}

// Closed-world sites for MODULE_SINGLETON and RECV_GUARD (singleton_prepare).
struct SendBinding {
  // (module or class, name) -> the `def self.name` bodies of its body
  std::map<std::pair<std::string, std::string>, std::vector<const mrb::Irep *>> singletons;
  std::set<std::string> foreign_singletons;  // names a def of another object's singleton gives
  // a CLASS instruction -> the class it makes (not the `class A::B` form)
  std::map<std::pair<const mrb::Irep *, std::size_t>, std::string> classes;
  std::map<std::string, std::size_t> cells;  // class -> its index in mrbbc_clsw
  std::set<std::string> native_cells;        // C++-defined gem classes (no Ruby OP_CLASS) whose cells mrbbc_cls_word_init fills
  std::set<const mrb::Irep *> guarded;       // with LowerOptions::recv_guards_in, the bodies and blocks that may guard
};
SendBinding g_binding;
bool is_foreign_singleton(const std::string &name) { return g_binding.foreign_singletons.count(name) != 0; }
bool singleton_named(const std::string &name) {
  if (g_binding.foreign_singletons.count(name) != 0) return true;
  for (const auto &entry : g_binding.singletons) {
    if (entry.first.second == name) return true;
  }
  return false;
}
bool g_recv_guards = true;  // LowerOptions::recv_guards
bool g_recv_guards_all = true;  // no LowerOptions::recv_guards_in

// The bodies of the methods named (Owner#name, or Owner.name for a singleton method) and their blocks.
void add_bodies(std::set<const mrb::Irep *> &to, const mrb::Irep &irep) {
  if (!to.insert(&irep).second) return;
  for (const mrb::Irep &rep : irep.reps) add_bodies(to, rep);
}
std::set<const mrb::Irep *> named_bodies(const Shared &sh, const std::set<std::string> &names) {
  std::set<const mrb::Irep *> found;
  if (names.empty()) return found;
  for (const auto &[body, name] : sh.method_names) {
    const auto home = sh.lexical.find(body);
    if (home != sh.lexical.end() && names.count(home->second + "#" + name) != 0) add_bodies(found, *body);
  }
  for (const auto &[key, bodies] : g_binding.singletons) {
    if (names.count(key.first + "." + key.second) == 0) continue;
    for (const mrb::Irep *body : bodies) add_bodies(found, *body);
  }
  return found;
}

void recv_guards_prepare(Shared &sh, const std::set<std::string> &names) {
  g_recv_guards_all = names.empty();
  g_binding.guarded = named_bodies(sh, names);
}

void singleton_walk(const mrb::Irep &irep, const std::string &scope, bool body) {
  const std::vector<mrb::Insn> &insns = decode_lowered(irep);
  std::map<std::uint32_t, std::string> made;
  std::set<std::size_t> walked;
  std::set<std::uint32_t> sclass;  // registers an SCLASS left for the EXEC of its body
  std::set<std::uint32_t> sclass_self;  // those of a `class << self`
  for (std::size_t i = 0; i < insns.size(); ++i) {
    const mrb::Insn &in = insns[i];
    if (in.op == mrb::OP_CLASS || in.op == mrb::OP_MODULE) {
      const std::string name = sym_at(irep, in.args.at(1), in.pc);
      // `class A::B`: R[a] was last loaded by a constant path
      bool path = false;
      for (std::size_t j = i; j-- > 0;) {
        if (!insns[j].args.empty() && insns[j].args[0] == in.args[0]) {
          path = insns[j].op == mrb::OP_GETMCNST || insns[j].op == mrb::OP_GETCONST;
          break;
        }
      }
      const std::string full = path ? std::string("?") : scope.empty() ? name : scope + "::" + name;
      made[in.args[0]] = full;
      if (in.op == mrb::OP_CLASS && !path) g_binding.classes[{&irep, in.pc}] = full;
    } else if (in.op == mrb::OP_EXEC) {
      const std::size_t r = in.args.at(1);
      if (sclass.count(in.args.at(0)) != 0) {
        // a `class << obj` body's defs and accessors are singleton methods this table does not list. `class << self` in a
        // class's or a module's own body: its defs are that class's or module's, as `def self.name` is, when the body
        // changes no visibility (the lookup would refuse a private one)
        const std::vector<mrb::Insn> &defs = decode_lowered(irep.reps.at(r));
        bool own = sclass_self.count(in.args.at(0)) != 0 && body && scope != "?";
        // (a bare `private` or `protected` hides the defs after it, up to a bare `public`; one with arguments, any of them)
        auto bare = [&](const mrb::Insn &d) {
          return d.op == mrb::OP_SSEND0 || (d.op == mrb::OP_SSEND && (d.args.at(2) & 0xff) == 0);
        };
        for (const mrb::Insn &d : defs) {
          if (!is_send(d.op)) continue;
          const std::string name = sym_at(irep.reps[r], d.args.at(1), d.pc);
          if (((name == "private" || name == "protected" || name == "public") && !bare(d)) || name == "private_class_method" ||
              name == "module_function" || name == "undef_method" || name == "remove_method" || name == "alias_method" ||
              name == "define_method")
            own = false;
        }
        for (const mrb::Insn &d : defs) {
          if (d.op == mrb::OP_ALIAS || d.op == mrb::OP_UNDEF) own = false;
        }
        bool hidden = false;
        for (const mrb::Insn &d : defs) {
          if (is_send(d.op) && bare(d)) {
            const std::string vis = sym_at(irep.reps[r], d.args.at(1), d.pc);
            if (vis == "private" || vis == "protected") hidden = true;
            if (vis == "public") hidden = false;
          }
          if (d.op != mrb::OP_TDEF && d.op != mrb::OP_DEF && d.op != mrb::OP_LOADSYM) continue;
          const std::string name = sym_at(irep.reps[r], d.args.at(1), d.pc);
          if (own && !hidden && d.op == mrb::OP_TDEF && d.args.at(2) < irep.reps[r].reps.size()) {
            g_binding.singletons[{scope, name}].push_back(&irep.reps[r].reps[d.args.at(2)]);
            continue;
          }
          g_binding.foreign_singletons.insert(name);
          g_binding.foreign_singletons.insert(name + "=");
        }
        sclass.erase(in.args[0]);
        sclass_self.erase(in.args[0]);
      }
      const auto it = made.find(in.args.at(0));
      walked.insert(r);
      singleton_walk(irep.reps.at(r), it != made.end() ? it->second : std::string("?"), it != made.end());
    } else if (in.op == mrb::OP_SDEF) {
      // `def self.name` in a class body copies self to R[a] just before
      const bool self = body && i > 0 && insns[i - 1].args.size() >= 1 && insns[i - 1].args[0] == in.args.at(0) &&
                        (insns[i - 1].op == mrb::OP_LOADSELF || (insns[i - 1].op == mrb::OP_MOVE && insns[i - 1].args.at(1) == 0));
      const std::string name = sym_at(irep, in.args.at(1), in.pc);
      if (self && scope != "?") g_binding.singletons[{scope, name}].push_back(&irep.reps.at(in.args.at(2)));
      else g_binding.foreign_singletons.insert(name);
    } else if (in.op == mrb::OP_SCLASS) {
      sclass.insert(in.args.at(0));
      // (`class << self`: self was copied to R[a] just before)
      if (i > 0 && insns[i - 1].args.size() >= 1 && insns[i - 1].args[0] == in.args.at(0) &&
          (insns[i - 1].op == mrb::OP_LOADSELF || (insns[i - 1].op == mrb::OP_MOVE && insns[i - 1].args.at(1) == 0)))
        sclass_self.insert(in.args.at(0));
    }
  }
  for (std::size_t r = 0; r < irep.reps.size(); ++r) {
    if (walked.count(r) == 0) singleton_walk(irep.reps[r], "?", false);
  }
}

// The gates both rules share: a name with one meaning at run time.
// (readers_ok: the caller allows for the readers made at run time itself, flow_result's RUNTIME_READERS)
bool bindable_name(const Shared &sh, const std::string &name, bool natives_ok = false, bool readers_ok = false) {
  const bool mixin_ok = sh.direct_pure_mixin_only && sh.module_defined_names.count(name) == 0 && !mruby_builtin_name(name);
  if (!g_direct_static_sends || (sh.direct_disabled && !mixin_ok) || sh.dm_id >= 0 || (sh.dyn_reader >= 0 && !readers_ok) ||
      (sh.dyn_writer >= 0 && !readers_ok) || g_module_mode)
    return false;
  if (sh.direct_no_bind.count(name) != 0 || (!natives_ok && sh.native_names.count(name) != 0) || sh.top.count(name) != 0) return false;
  if (name == "new" || name == "call" || name == "method_missing" || name == "respond_to_missing?" ||
      name.rfind("initialize", 0) == 0)
    return false;
  for (const auto &al : sh.aliases) {
    if (al.first == name || al.second == name) return false;
  }
  return true;
}

int singleton_self_target_impl(const Shared &sh, const std::string &scope, const std::string &name, bool disabled,
                               const std::set<std::string> &no_bind) {
  if (disabled || !bindable_name(sh, name) || no_bind.count(name) != 0 || g_binding.foreign_singletons.count(name) != 0 ||
      g_chain_unknown_global)
    return -1;
  const bool is_class = g_class_chain.count(scope) != 0;
  std::vector<std::string> order;
  if (is_class) {
    if (g_subclass_unknown) return -1;
    // Refuse if any subclass of `scope` defines its own singleton method of `name`
    for (const auto &[cls, chain] : g_class_chain) {
      if (cls == scope || std::find(chain.begin(), chain.end(), scope) == chain.end()) continue;
      if (g_binding.singletons.count({cls, name}) != 0) return -1;
    }
    order = g_class_chain.at(scope);
  } else {
    bool is_mod = false;
    for (const mrb::Irep *mb : sh.module_bodies) {
      if (body_cref(sh, mb) == scope) { is_mod = true; break; }
    }
    if (!is_mod) return -1;
    order.push_back(scope);
  }
  for (const std::string &owner : order) {
    const auto it = g_binding.singletons.find({owner, name});
    if (it == g_binding.singletons.end()) continue;
    if (it->second.size() != 1) return -1;
    const mrb::Irep *body = it->second.front();
    const auto id = sh.method_ids.find(body);
    if (id == sh.method_ids.end() || sh.pruned.count(body) != 0) return -1;
    return id->second;
  }
  return -1;
}

// MODULE_SINGLETON: the method a send to the constant module or class `scope` runs: the one `def self.name` of scope's body
// (for a class, the first of its superclass chain), or -1. In Kind::Main (main_kind), every owner on the chain must be
// opened once (not in g_reopened) so the constant load guarantees the single body already ran.
int singleton_target(const Shared &sh, const std::string &scope, const std::string &name, long n, bool is_class,
                     bool main_kind = false, bool has_blk = false) {
  if (!bindable_name(sh, name) || g_binding.foreign_singletons.count(name) != 0 || g_chain_unknown_global) return -1;
  std::vector<std::string> order{scope};
  if (is_class) {
    const auto chain = g_class_chain.find(scope);
    if (chain == g_class_chain.end()) return -1;
    order = chain->second;
  }
  if (main_kind) {
    for (const std::string &owner : order) {
      if (g_reopened.count(owner) != 0) return -1;
    }
  }
  for (const std::string &owner : order) {
    if (direct_visibility_blocked(sh, owner, name)) return -1;
    const auto it = g_binding.singletons.find({owner, name});
    if (it == g_binding.singletons.end()) continue;
    if (it->second.size() != 1) return -1;
    const mrb::Irep *body = it->second.front();
    const auto id = sh.method_ids.find(body);
    if (id == sh.method_ids.end() || sh.pruned.count(body) != 0 || (n >= 0 && !arity_takes_call(*body, n, has_blk))) return -1;
    return id->second;
  }
  return -1;
}

// Whether a send of name to an instance of cls, an explicit receiver, may bypass the lookup's visibility check.
bool guard_visibility_blocked(const Shared &sh, const std::string &cls, const std::string &name) {
  if (sh.visibility_all || sh.visibility_names.count(name) != 0) return true;
  std::vector<std::string> scopes{cls};
  if (const auto ch = g_class_chain.find(cls); ch != g_class_chain.end()) scopes.insert(scopes.end(), ch->second.begin(), ch->second.end());
  for (const std::string &scope : scopes) {
    if (sh.visibility_complex.count(scope) != 0 || sh.hidden_methods.count({scope, name}) != 0) return true;
  }
  return false;
}

// Whether no native of name can precede the program method home holds on cls's chain: C code only defines on a class its
// sources name (--native-owner).
bool guard_native_free(const Shared &sh, const std::string &cls, const std::string &name, const std::string &home) {
  if (sh.native_names.count(name) == 0) return true;
  if (sh.native_owners.empty()) return false;
  const auto chain = g_class_chain.find(cls);
  if (chain == g_class_chain.end()) return false;
  for (const std::string &scope : chain->second) {
    if (sh.native_owners.count(last_name_segment(scope)) != 0) return false;
    if (scope == home) return true;
  }
  return false;
}

// RECV_GUARD (bc2cpp's MONO_GUARD and POLY_SMALL_N): the program methods of name an unproven receiver can be tested for,
// each with the classes whose exact instances run it. A receiver of no listed class takes the lookup. In Kind::Main
// (main_kind), classes whose chain includes a reopened class are skipped (a later opening could override the method).
constexpr std::size_t kGuardClasses = 4;
std::vector<std::pair<int, std::vector<std::string>>> recv_guard_arms(const Shared &sh, const std::string &name, unsigned n,
                                                                      bool main_kind = false) {
  std::vector<std::pair<int, std::vector<std::string>>> arms;
  // an object's own singleton method leaves its class as it is, so the name must have none
  if (!g_recv_guards || !bindable_name(sh, name, !sh.native_owners.empty()) || g_chain_unknown_global ||
      g_binding.foreign_singletons.count(name) != 0)
    return arms;
  const auto named = sh.methods_named.find(name);
  if (named == sh.methods_named.end()) return arms;
  std::set<std::string> taken;
  std::size_t total = 0;
  for (const int m : std::set<int>(named->second.begin(), named->second.end())) {
    if (!method_bindable(sh, m, n)) continue;
    std::string home = method_home_raw(sh, m);
    for (char &ch : home) {
      if (ch == '|') ch = ':';
    }
    if (home.empty() || g_class_chain.count(home) == 0) continue;
    std::vector<std::string> classes;
    for (const auto &[cls, chain] : g_class_chain) {
      if (std::find(chain.begin(), chain.end(), home) == chain.end() || taken.count(cls) != 0) continue;
      if (main_kind) {
        bool reopened = false;
        for (const std::string &anc : chain) {
          if (g_reopened.count(anc) != 0) { reopened = true; break; }
        }
        if (reopened) continue;
      }
      if (guard_visibility_blocked(sh, cls, name) || !guard_native_free(sh, cls, name, home) ||
          chain_method_on(sh, cls, name, n, true) != m)
        continue;
      classes.push_back(cls);
    }
    if (classes.empty() || total + classes.size() > kGuardClasses) continue;
    total += classes.size();
    taken.insert(classes.begin(), classes.end());
    arms.push_back({m, classes});
  }
  return arms;
}

std::string obj_cls_word(Ctx &c, const std::string &addr);
// PACKED_DIRECT: the accessors of name that the exact instances of a Struct.packed class run, one a site of the program, when no
// other method of the name can be found on one: every program method of the name is a Struct's accessor (no def, attr_* or
// define_method of it, so no singleton method, module or reopened class has one), and RECV_GUARD's gates hold.
std::vector<int> packed_guard_arms(const Shared &sh, const std::string &name, unsigned n) {
  std::vector<int> arms;
  if (sh.packed_acc.empty() || !g_recv_guards || !bindable_name(sh, name) || g_chain_unknown_global ||
      g_binding.foreign_singletons.count(name) != 0 || sh.visibility_all || sh.visibility_names.count(name) != 0 ||
      !sh.visibility_complex.empty())
    return arms;
  for (const auto &h : sh.hidden_methods)
    if (h.second == name) return arms;
  const auto named = sh.methods_named.find(name);
  if (named == sh.methods_named.end()) return arms;
  for (const int m : std::set<int>(named->second.begin(), named->second.end())) {
    if (sh.struct_acc.count(m) == 0) return {};
    if (packed_direct(sh, m) && sh.accessors.at(m).second == (n == 1)) arms.push_back(m);
  }
  if (arms.size() > kGuardClasses) arms.clear();
  return arms;
}

// PACKED_ELEM: the reader that `array[i].name` runs on a packed array's record, or -1: the one accessor packed_guard_arms gives,
// where the array's own [] is the only one it can answer to (each [] of the program is a method of a class of its own that is
// no superclass of the array's: no module's, singleton's or top-level one).
int packed_elem_reader(const Shared &sh, const std::string &name) {
  const std::vector<int> arms = packed_guard_arms(sh, name, 0);
  if (arms.size() != 1 || !g_rt_direct || !bindable_name(sh, "[]") || g_binding.foreign_singletons.count("[]") != 0) return -1;
  if (const auto named = sh.methods_named.find("[]"); named != sh.methods_named.end()) {
    for (const int m : named->second) {
      std::string home = method_home_raw(sh, m);
      for (char &ch : home) {
        if (ch == '|') ch = ':';
      }
      if (home.empty() || home == "Object" || home == "BasicObject" || g_class_chain.count(home) == 0) return -1;
    }
  }
  return arms[0];
}
// The GETIDX of R[a] by R[a+1] before such a read: when R[a] is a packed array of the member's class and the index a small one in
// range, the flag is set, the record's address kept, and the code jumps to done with both registers as they were.
void emit_packed_elem(Ctx &c, const Shared &sh, int m, unsigned a, const std::string &done) {
  const std::size_t site = sh.packed_acc.at(m).site;
  const auto let = [&](const std::string &r, const std::string &ty, const std::string &e) { c.line("(let " + r + " " + ty + " " + e + ")"); };
  const auto field = [&](const std::string &o, const std::string &ty, int off) {
    const std::string p = c.fresh(), v = c.fresh();
    let(p, "(ptr " + ty + ")", "(offset " + o + " " + num(off) + ")");
    let(v, ty, "(load " + ty + " " + p + ")");
    return v;
  };
  const std::string arr = c.fresh(), is = c.fresh(), same = c.fresh(), in = c.fresh(), i = c.fresh(), at = c.fresh(), rec = c.fresh(),
                    cell = c.fresh(), made = c.fresh(), some = c.fresh();
  const std::string word = obj_cls_word(c, c.reg(a));
  let(arr, "long", "(load long " + rt_sym("mrbbc_rt_pkarr") + ")");
  let(is, "bool", "(eq long " + word + " " + arr + ")");
  c.line("(if " + is + " (then");
  const std::string o = field(c.reg(a), "(ptr unsigned_char)", 0), elem = field(o, "long", kPkRefPtr + 8);
  let(cell, "(ptr long)", "(offset @\"mrbbc_pkcls\" " + std::to_string(site * g_pointer_bytes) + ")");
  let(made, "long", "(load long " + cell + ")");
  let(same, "bool", "(eq long " + elem + " " + made + ")");
  let(some, "bool", "(ne long " + made + " (const long 0))");
  c.line("(if " + same + " (then (if " + some + " (then");
  const std::string w = load_word(c, c.reg(a + 1)), small = word_is_int(c, w);
  c.line("(if " + small + " (then");
  const std::string n = field(o, "long", kPkRefPtr + 16);
  let(i, "long", "(cshr long " + w + " (const int 1))");
  let(in, "bool", "(lt.u long " + i + " " + n + ")");
  c.line("(if " + in + " (then");
  const std::string p = field(o, "(ptr unsigned_char)", kPkRefPtr);
  let(at, "long", "(wmul long " + i + " (const long " + std::to_string(sh.packed_size.at(site)) + "))");
  let(rec, "(ptr unsigned_char)", "(offset " + p + " " + at + ")");
  c.line("(set " + c.elem_rec + " " + rec + ") (set " + c.elem_flag + " (const bool 1)) (goto " + done + ")");
  c.line("))))))))))");
}

// CORE_RECV_GUARD: program methods defined on concrete core classes (String, NilClass, TrueClass, FalseClass, Array,
// Hash, Symbol) that have no program subclass, tested by their value tag / GC kind instead of an MRBBC_OBJ class word.
bool core_tag_guardable(const std::string &cls, bool heap_ok) {
  if (cls == "NilClass" || cls == "TrueClass" || cls == "FalseClass" || cls == "Symbol") return true;
  if (cls == "String" || cls == "Array" || cls == "Hash") return heap_ok;
  return false;
}

std::vector<std::pair<int, std::string>> core_guard_arms(const Shared &sh, const std::string &name, unsigned n,
                                                         bool main_kind = false, bool for_guard = true) {
  std::vector<std::pair<int, std::string>> arms;
  if (!g_recv_guards || !bindable_name(sh, name) || g_chain_unknown_global || g_subclass_unknown ||
      g_binding.foreign_singletons.count(name) != 0 || mruby_builtin_name(name) || core_extra_method(name, n) >= 0)
    return arms;
  const bool heap_ok = !for_guard || !word_layout() || g_value_bytes == g_pointer_bytes;
  const auto named = sh.methods_named.find(name);
  if (named == sh.methods_named.end()) return arms;
  std::map<std::string, std::vector<int>> by_core;
  for (const int m : std::set<int>(named->second.begin(), named->second.end())) {
    std::string home = method_home_raw(sh, m);
    for (char &ch : home) {
      if (ch == '|') ch = ':';
    }
    if (!core_tag_guardable(home, heap_ok)) continue;
    by_core[home].push_back(m);
  }
  for (const auto &[cls, ms] : by_core) {
    if (ms.size() != 1) continue;
    const int m = ms.front();
    if (!method_bindable(sh, m, n) || core_class_has_subclass(cls)) continue;
    if (main_kind && g_reopened.count(cls) != 0) continue;
    if (guard_visibility_blocked(sh, cls, name)) continue;
    arms.push_back({m, cls});
    if (arms.size() > kGuardClasses) { arms.clear(); break; }
  }
  return arms;
}

int core_proven_arm(const Shared &sh, int fact, const std::string &name, unsigned n, std::string &cls_out,
                    bool main_kind = false) {
  cls_out.clear();
  std::string cls;
  if (fact == kTyStr) cls = "String";
  else if (fact == kTyNil) cls = "NilClass";
  else if (fact == kTyArr || (arrs_class(fact) >= 0 && arrs_plain(fact) == kTyArr)) cls = "Array";
  else if (fact == kTyHsh || (arrs_class(fact) >= 0 && arrs_plain(fact) == kTyHsh)) cls = "Hash";
  else return -1;
  for (const auto &arm : core_guard_arms(sh, name, n, main_kind, false)) {
    if (arm.second == cls) { cls_out = cls; return arm.first; }
  }
  return -1;
}

// The one program method of name every class a proven instance (kind fact) may be of finds, with those classes, or -1: an arm of
// recv_guard_arms whose test the fact answers. The tests are the arms' own, without their limit.
int proven_arm(const Shared &sh, int fact, const std::string &name, unsigned n, std::vector<std::string> &classes,
               bool main_kind = false) {
  classes.clear();
  const bool exact = ty_is_inst_x(fact);
  if (!exact && !ty_is_inst(fact)) return -1;
  const std::size_t id = static_cast<std::size_t>(exact ? inst_x_id(fact) : (fact - kTyObj) / 2);
  if (id >= g_fact_classes.size() || !g_recv_guards || !bindable_name(sh, name, !sh.native_owners.empty()) || g_chain_unknown_global ||
      g_subclass_unknown || g_binding.foreign_singletons.count(name) != 0)
    return -1;
  const std::string top = g_fact_classes[id];
  if (g_class_chain.count(top) == 0 || kCoreSuper.count(top) != 0) return -1;
  // An instance of a subclass of Array, String, Hash or an exception is a value of its core class's kind, with nothing of a
  // plain object's at its address: its accessor's arm would read a layout that is not there.
  for (const std::string &up : g_class_chain.at(top)) {
    if (up != "Object" && up != "BasicObject" && kCoreSuper.count(up) != 0) return -1;
  }
  int found = -1;
  for (const auto &[cls, chain] : g_class_chain) {
    if (exact ? cls != top : std::find(chain.begin(), chain.end(), top) == chain.end()) continue;
    if (main_kind) {
      for (const std::string &anc : chain) {
        if (g_reopened.count(anc) != 0) return -1;
      }
    }
    const int m = chain_method_on(sh, cls, name, n, true);
    if (m < 0 || (found >= 0 && m != found) || !method_bindable(sh, m, n)) return -1;
    std::string home = method_home_raw(sh, m);
    for (char &ch : home) {
      if (ch == '|') ch = ':';
    }
    if (home.empty() || g_class_chain.count(home) == 0 || guard_visibility_blocked(sh, cls, name) || !guard_native_free(sh, cls, name, home))
      return -1;
    found = m;
    classes.push_back(cls);
  }
  return found;
}

// The address of cls's word in the module's one table of them (class_cells_data), as a let of c
std::string class_cell(Ctx &c, const std::string &cls) {
  const std::size_t i = g_binding.cells.emplace(cls, g_binding.cells.size()).first->second;
  const std::string p = c.fresh();
  c.line("(let " + p + " (ptr long) (offset @\"mrbbc_clsw\" " + std::to_string(i * g_pointer_bytes) + "))");
  return p;
}

void class_cells_data(Shared &sh) {
  if (!sh.packed_index.empty() && ivar_direct_on()) {  // (PACKED_DIRECT: the class each site made last, mrbbc_struct_pack_cell)
    const std::string bytes = std::to_string(sh.packed_index.size() * g_pointer_bytes);
    sh.data << "(global \"mrbbc_pkcls\" (array " << bytes << " char) " << bytes << " " << g_pointer_bytes
            << " (static)" << cache_cell_tls() << " (init (zero 0 " << bytes << ")))\n";
  }
  if (g_binding.cells.empty()) return;
  const std::string bytes = std::to_string(g_binding.cells.size() * g_pointer_bytes);
  sh.data << "(global \"mrbbc_clsw\" (array " << bytes << " char) " << bytes << " " << g_pointer_bytes
          << " (static) (init (zero 0 " << bytes << ")))\n";
}

// RECV_GUARD_TABLE: whether guards are rows of data (guard_call), which tell a class by its name's address, or else tests of
// the class words the CLASS instructions store (emit_class_word)
bool guard_table_mode() {
  return g_shared_dispatch && g_no_ic && g_sym_ids && word_layout();
}

// Whether cls or a class or module on its chain has more than one body
bool reopened_somewhere(const std::string &cls) {
  if (g_reopened.count(cls) != 0) return true;
  const auto chain = g_class_chain.find(cls);
  if (chain == g_class_chain.end()) return false;
  for (const std::string &scope : chain->second) {
    if (g_reopened.count(scope) != 0) return true;
  }
  return false;
}

// The end of the program's load: every body has run, so a reopened class's word goes where the guards read it
void emit_reopened_words(Ctx &c) {
  if (g_module_mode) return;
  if (guard_table_mode()) {
    // the guard rows' arms of a reopened class wait for this
    c.sh.loaded_used = true;
    const std::string p = c.fresh();
    c.line("(let " + p + " (ptr char) (offset @\"mrbbc_loaded\" 0))");
    c.line("(store char " + p + " (const char 1))");
    return;
  }
  std::set<std::string> later;
  for (const auto &[at, name] : g_binding.classes) {
    if (g_class_chain.count(name) != 0 && reopened_somewhere(name)) later.insert(name);
  }
  for (const std::string &cls : later) {
    const std::string from = class_cell(c, "~" + cls), w = c.fresh();
    c.line("(let " + w + " long (load long " + from + "))");
    c.line("(store long " + class_cell(c, cls) + " " + w + ")");
  }
}

// The class a CLASS instruction made, kept for RECV_GUARD's tests (written by the definition itself, never by a lookup)
void emit_class_word(Ctx &c, const mrb::Irep &irep, std::size_t pc, unsigned a) {
  const auto it = g_binding.classes.find({&irep, pc});
  if (it == g_binding.classes.end() || g_class_chain.count(it->second) == 0 || g_module_mode) return;
  // (guard rows read no class word; a typed native's guard does)
  if (guard_table_mode() && (g_typed_natives == nullptr || g_typed_natives->empty())) return;
  // a class some body reopens: kept aside, and published at the end of the load (emit_reopened_words)
  const bool later = reopened_somewhere(it->second);
  const std::string cell = class_cell(c, later ? "~" + it->second : it->second);
  c.line("(eval (call void &\"mrbbc_cls_word_set\" " + cell + " " + c.reg(a) + "))");
}

// The typed native's direct call (typed_direct_prepare): nfcx_shim_<symbol>(ret, self, args...) with each argument unboxed by
// its proof (a small Integer's word, a Float's double, a bool's word), the result written to R[a] and the unwind check a
// dispatched send takes. Receiver and arguments are the registers of the send (R[a] and R[a+1..]).
void emit_typed_direct(Ctx &c, const mrb::Insn &in, unsigned a) {
  (void)in;
  std::string call = "(eval (call void &\"nfcx_shim_" + c.typed_sym + "\" " + c.reg(a) + " " + c.reg(a);
  for (std::size_t i = 0; i < c.typed_params.size(); ++i) {
    const std::string addr = c.reg(a + 1 + static_cast<unsigned>(i));
    const std::string &t = c.typed_params[i];
    if (t == "MV") {  // an untyped native's argument: its boxed register (untyped_direct_prepare)
      call += " " + addr;
      continue;
    }
    std::string v = c.fresh();
    if (t == "double") {
      v = flt_load(c, addr);
    } else if (t == "bool") {
      // true is the word 20 (word_of_tag), the tag byte in the 16-byte layout
      if (word_layout()) {
        const std::string w = load_word(c, addr);
        c.line("(let " + v + " bool (eq " + wty() + " " + w + " " + wconst(word_of_tag(kTagTrue)) + "))");
      } else {
        v = tag_is(c, load_tag(c, addr), kTagTrue);
      }
    } else if (g_value_bytes == 8) {
      // the small Integer's word, shifted down (the tag bit is its low bit)
      const std::string w = load_word(c, addr);
      c.line("(let " + v + " " + wty() + " (cshr " + wty() + " " + w + " " + wconst(1) + "))");
    } else {
      c.line("(let " + v + " long_long (call long_long &\"mrbbc_int_require\" " + addr + "))");
    }
    call += " " + v;
  }
  c.line(call + "))");
  emit_unwind_check(c);
}

// RECV_GUARD_TABLE: the call a guarded site makes in place of the shared find-and-call, with its result (meta as
// mrbbc_find_and_call_nb's). The arms are a row of mrbbc_garms (indexed by mrbbc_goffs, hot rows first, so frequent sites
// take 1-byte indices) -- a 3-byte compact header (meta_idx:5 | (count-1):3, selector u16) when meta_idx < 31 and
// 1 <= count <= 8, or an 8-byte escape header (0xff, meta u32, selector u16, count u8), then per arm the class name's
// index (bit 15: a reopened class's) and a method number, or for an accessor 0x8000 | writer << 14 | slot + 1 and its
// variable's symbol -- which mrbbc_guard_run searches, so a site costs one constant.
std::string guard_call(Ctx &c, Shared &sh, long meta, const std::string &name, const std::string &self, const std::string &dst) {
  auto u16 = [](std::string &out, std::size_t v) {
    out += static_cast<char>(v & 0xff);
    out += static_cast<char>((v >> 8) & 0xff);
  };
  // the miss's selector: an index into mrbbc_symtab when mrbbc_find_and_call_nb takes an int id, else into mrbbc_gnames
  const bool sel_is_id = sym_send_fn("") == "_i";
  const std::string selector = sel_is_id ? sym_send_arg(sh, name) : "";
  std::size_t sel_gname = 0;
  std::size_t sel_sym_id = 0;
  if (sel_is_id) {
    sel_sym_id = std::stoul(selector.substr(selector.find('\001') + 1));
  } else {
    const std::string sel_item = symbol_data(sh, name);
    const auto sel_named = sh.guard_name_ids.emplace(sel_item, sh.guard_names.size());
    if (sel_named.second) sh.guard_names.push_back(sel_item);
    if (sel_named.first->second >= 0x8000) throw std::runtime_error("RECV_GUARD_TABLE: names past 15 bits");
    sel_gname = sel_named.first->second;
  }
  std::string arms;
  std::vector<std::pair<std::size_t, std::size_t>> syms;  // where in arms a symbol's first-use number goes
  unsigned count = 0;
  for (const auto &[m, classes] : c.guard_arms) {
    for (const std::string &cls : classes) {
      const std::string cls_item = symbol_data(sh, cls);
      const auto cls_named = sh.guard_name_ids.emplace(cls_item, sh.guard_names.size());
      if (cls_named.second) sh.guard_names.push_back(cls_item);
      if (cls_named.first->second >= 0x8000) throw std::runtime_error("RECV_GUARD_TABLE: names past 15 bits");
      // a method number past 15 bits has no arm (the field's top bit marks an accessor): the call takes the miss path
      if (sh.accessors.count(m) == 0 && m >= 0x8000) continue;
      u16(arms, cls_named.first->second | (reopened_somewhere(cls) ? 0x8000u : 0u));
      ++count;
      if (sh.accessors.count(m) == 0) {
        u16(arms, static_cast<std::size_t>(m));
        continue;
      }
      const auto &acc = sh.accessors.at(m);
      long slot = accessor_slot(sh, m);
      if (slot < 0 && g_accessor_slot_hints) slot = module_slot_hint(sh, module_of_accessor(sh, m), acc.first);
      if (slot >= 0x3fff) slot = -1;
      u16(arms, 0x8000u | (acc.second ? 0x4000u : 0u) | static_cast<std::size_t>(slot + 1));
      const std::string marker = sym_arg(sh, acc.first);  // "(const int \001N\001)"
      syms.push_back({arms.size(), std::stoul(marker.substr(marker.find('\001') + 1))});
      u16(arms, 0);
    }
  }
  std::string key;
  u16(key, static_cast<std::size_t>(meta) & 0xffff);
  u16(key, static_cast<std::size_t>(meta) >> 16);
  u16(key, sel_is_id ? 0 : sel_gname);
  key += static_cast<char>(count);
  key += arms;
  key += selector;
  for (const auto &[at, id] : syms) key += "," + std::to_string(at) + ":" + std::to_string(id);
  const auto found = sh.guard_row_id.emplace(key, sh.guard_row_list.size());
  if (found.second) {
    Shared::GuardRow row;
    row.meta = static_cast<std::uint32_t>(meta);
    row.sel_gname = sel_gname;
    row.sel_sym_id = sel_sym_id;
    row.sel_is_id = sel_is_id;
    row.count = count;
    row.arms = std::move(arms);
    row.syms = std::move(syms);
    sh.guard_row_list.push_back(std::move(row));
  }
  sh.guard_row_list[found.first->second].uses++;
  sh.find_and_call_nb = true;
  sh.user_call_kw = true;
  sh.find_and_call_guard = true;
  // \004<id>\004 is patched in guard_rows_data once rows are sorted hot-first
  return "(call int &\"mrbbc_find_and_call_guard\" (const long \004" + std::to_string(found.first->second) + "\004) " + self +
         " " + dst + ")";
}

// mrbbc_garms, mrbbc_goffs and mrbbc_gmetas, once number_sym_ids has given each symbol its index
void guard_rows_data(Shared &sh) {
  if (!sh.find_and_call_guard) return;
  auto u16 = [](std::string &out, std::size_t v) {
    out += static_cast<char>(v & 0xff);
    out += static_cast<char>((v >> 8) & 0xff);
  };
  auto u32 = [](std::string &out, std::uint32_t v) {
    out += static_cast<char>(v & 0xff);
    out += static_cast<char>((v >> 8) & 0xff);
    out += static_cast<char>((v >> 16) & 0xff);
    out += static_cast<char>((v >> 24) & 0xff);
  };
  const std::size_t n = sh.guard_row_list.size();
  std::vector<std::size_t> order(n);
  for (std::size_t i = 0; i < n; ++i) order[i] = i;
  std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
    const auto &ra = sh.guard_row_list[a], &rb = sh.guard_row_list[b];
    if (ra.uses != rb.uses) return ra.uses > rb.uses;
    if (ra.arms.size() != rb.arms.size()) return ra.arms.size() < rb.arms.size();
    return a < b;
  });
  std::vector<std::size_t> final_idx(n, 0);
  for (std::size_t i = 0; i < n; ++i) final_idx[order[i]] = i;

  std::map<std::uint32_t, std::size_t> meta_uses;
  for (const auto &row : sh.guard_row_list) meta_uses[row.meta] += row.uses;
  std::vector<std::uint32_t> metas;
  metas.reserve(meta_uses.size());
  for (const auto &[m, u] : meta_uses) {
    (void)u;
    metas.push_back(m);
  }
  std::sort(metas.begin(), metas.end(), [&](std::uint32_t a, std::uint32_t b) {
    if (meta_uses[a] != meta_uses[b]) return meta_uses[a] > meta_uses[b];
    return a < b;
  });
  std::map<std::uint32_t, std::size_t> meta_idx;
  for (std::size_t i = 0; i < metas.size(); ++i) meta_idx[metas[i]] = i;
  std::string gmetas;
  const std::size_t pal_n = std::min<std::size_t>(metas.size(), 31);
  for (std::size_t i = 0; i < pal_n; ++i) u32(gmetas, metas[i]);
  if (gmetas.empty()) u32(gmetas, 0);

  std::string offs;
  offs.reserve(n * 2);
  sh.guard_rows.clear();
  for (const std::size_t orig : order) {
    const auto &row = sh.guard_row_list[orig];
    if (sh.guard_rows.size() > 0xffff) throw std::runtime_error("RECV_GUARD_TABLE: rows past 16 bits");
    u16(offs, sh.guard_rows.size());
    const std::size_t sel = row.sel_is_id ? sh.sym_final.at(row.sel_sym_id) : row.sel_gname;
    if (sel > 0xffff) throw std::runtime_error("RECV_GUARD_TABLE: a symbol index past 16 bits");
    const std::size_t midx = meta_idx.at(row.meta);
    if (midx < 31 && row.count >= 1 && row.count <= 8) {
      sh.guard_rows += static_cast<char>(midx | ((row.count - 1) << 5));
      u16(sh.guard_rows, sel);
    } else {
      sh.guard_rows += static_cast<char>(0xff);
      u32(sh.guard_rows, row.meta);
      u16(sh.guard_rows, sel);
      sh.guard_rows += static_cast<char>(row.count);
    }
    std::string arms = row.arms;
    for (const auto &[at, sym_id] : row.syms) {
      const std::size_t index = sh.sym_final.at(sym_id);
      if (index > 0xffff) throw std::runtime_error("RECV_GUARD_TABLE: a symbol index past 16 bits");
      arms[at] = static_cast<char>(index & 0xff);
      arms[at + 1] = static_cast<char>(index >> 8);
    }
    sh.guard_rows += arms;
  }

  std::string patched;
  patched.reserve(sh.functions.size());
  std::size_t from = 0;
  for (std::size_t at = sh.functions.find('\004'); at != std::string::npos; at = sh.functions.find('\004', from)) {
    const std::size_t end = sh.functions.find('\004', at + 1);
    patched.append(sh.functions, from, at - from);
    patched += std::to_string(final_idx.at(std::stoul(sh.functions.substr(at + 1, end - at - 1))));
    from = end + 1;
  }
  patched.append(sh.functions, from, std::string::npos);
  sh.functions = std::move(patched);

  add_data(sh, "mrbbc_garms", sh.guard_rows);
  add_data(sh, "mrbbc_goffs", offs);
  add_data(sh, "mrbbc_gmetas", gmetas);
}
