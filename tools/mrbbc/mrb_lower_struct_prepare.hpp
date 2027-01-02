// STRUCT_FLOW: which Struct classes type flow follows (mrb_lower_struct_flow.hpp). Included by mrb_lower.cpp.

// The names a followed class's members and methods may not have: Ruby or a builtin calls them by itself, or they are the
// Struct's own ways to its members
const std::set<std::string> kStructSpecial = {
    "initialize", "initialize_copy", "new", "allocate", "[]", "[]=", "==", "!=", "!", "===", "<=>", "eql?", "equal?", "hash",
    "each", "each_pair", "to_a", "values", "to_h", "values_at", "select", "deconstruct", "deconstruct_keys", "method_missing",
    "respond_to?", "respond_to_missing?", "dup", "clone", "freeze", "frozen?", "itself", "coerce", "to_ary", "to_hash", "to_str",
    "to_proc", "to_s", "inspect", "send", "__send__", "public_send", "class", "is_a?", "kind_of?", "instance_of?", "nil?", "size",
    "length", "members", "object_id"};

// Whether a method body of a followed class only reads: self is never a value (no self, no block, no super), and a call on
// self is a member's reader or another such method
bool struct_body_safe(const mrb::Irep &body, const StructClass &sc) {
  for (const mrb::Insn &in : decode_lowered(body)) {
    switch (in.op) {
      case mrb::OP_LOADSELF: case mrb::OP_RETSELF: case mrb::OP_SUPER: case mrb::OP_ARGARY: case mrb::OP_BLOCK:
      case mrb::OP_LAMBDA: case mrb::OP_SSENDB: case mrb::OP_TDEF: case mrb::OP_SDEF: case mrb::OP_DEF: case mrb::OP_CLASS:
      case mrb::OP_MODULE: case mrb::OP_SCLASS: case mrb::OP_EXEC: case mrb::OP_ALIAS: case mrb::OP_UNDEF:
        return false;
      case mrb::OP_SSEND: case mrb::OP_SSEND0: {
        const std::string name = sym_at(body, in.args.at(1), in.pc);
        const bool member = std::find(sc.members.begin(), sc.members.end(), name) != sc.members.end();
        if (!member && sc.methods.count(name) == 0 && name != "raise") return false;
        break;
      }
      // (their registers start at the receiver's, above self's)
      case mrb::OP_ENTER: case mrb::OP_SEND: case mrb::OP_SEND0: case mrb::OP_SENDB:
        break;
      case mrb::OP_RETURN: case mrb::OP_RETURN_BLK:  // (reg_use counts self for them)
        if (in.args.at(0) == 0) return false;
        break;
      // (reg_use counts self for these too, as the scope a constant or a literal is made in: none of them hands self on)
      case mrb::OP_GETCONST: case mrb::OP_GETMCNST: case mrb::OP_STRING: case mrb::OP_GETIDX:
        if (in.args.at(0) == 0) return false;
        break;
      default: {
        const RegUse u = reg_use(in);
        if (u.all || std::count(u.use.begin(), u.use.end(), 0u) != 0) return false;
      }
    }
  }
  return true;
}

// Whether the body of a followed class (a Struct.new block or `class X < Struct.new` body) only defines such methods
bool struct_class_body_safe(const mrb::Irep &body, StructClass &sc) {
  std::vector<const mrb::Irep *> defs;
  for (const mrb::Insn &in : decode_lowered(body)) {
    switch (in.op) {
      case mrb::OP_TDEF: case mrb::OP_DEF: {
        const std::string name = sym_at(body, in.args.at(1), in.pc);
        const std::string member = !name.empty() && name.back() == '=' ? name.substr(0, name.size() - 1) : name;
        if (kStructSpecial.count(name) != 0 || std::find(sc.members.begin(), sc.members.end(), member) != sc.members.end() ||
            in.op != mrb::OP_TDEF || in.args.size() < 3 || in.args[2] >= body.reps.size())
          return false;
        sc.methods.insert(name);
        defs.push_back(&body.reps[in.args[2]]);
        break;
      }
      case mrb::OP_SSEND: case mrb::OP_SSEND0: case mrb::OP_SSENDB: case mrb::OP_SENDB: case mrb::OP_BLOCK: case mrb::OP_LAMBDA:
      case mrb::OP_LOADSELF: case mrb::OP_SUPER: case mrb::OP_SDEF: case mrb::OP_CLASS: case mrb::OP_MODULE: case mrb::OP_SCLASS:
      case mrb::OP_EXEC: case mrb::OP_ALIAS: case mrb::OP_UNDEF:
        return false;
      default:
        break;
    }
  }
  return std::all_of(defs.begin(), defs.end(), [&](const mrb::Irep *d) { return struct_body_safe(*d, sc); });
}

// The Struct classes followed (g_sflow): `Name = Struct.new(:a, ...)` with a block or not (`class Name < Struct.new(...)` has
// no flow at all: a superclass that is an expression turns the static sends off), where Name is the program's one constant of that name and is only asked for an instance (new), a `===` or an is_a?
void struct_flow_prepare(const Shared &sh, const std::vector<const mrb::Irep *> &all) {
  g_sflow = StructFlow{};
  if (!g_struct_flow || !g_arrs.on || !g_new_exact || sh.struct_sites.empty() || sh.defined.count("method_missing") != 0 ||
      sh.defined.count("const_missing") != 0)
    return;
  // a method of the program that every object may run, and that the Struct's builtins or a comparison call
  // (the block of a Struct.new reads as Object's, and its methods are the Struct's: struct_class_body_safe sees them)
  std::set<const mrb::Irep *> blocks;
  for (const mrb::Irep *irep : all) {
    const std::vector<mrb::Insn> &insns = decode_lowered(*irep);
    for (std::size_t i = 1; i < insns.size(); ++i) {
      if (insns[i].op == mrb::OP_SENDB && insns[i - 1].op == mrb::OP_BLOCK && sh.struct_sites.count({irep, insns[i].pc}) != 0 &&
          insns[i - 1].args.at(1) < irep->reps.size())
        blocks.insert(&irep->reps[insns[i - 1].args[1]]);
    }
  }
  for (const auto &[body, names] : sh.class_defined) {
    if (blocks.count(body) != 0) continue;
    const std::string scope = body_cref(sh, body);
    if (scope != "Object" && scope != "Kernel" && scope != "BasicObject" && scope != "Struct") continue;
    for (const std::string &n : names) {
      if (kStructSpecial.count(n) != 0) return;
    }
  }
  auto scope_of = [&](const mrb::Irep *irep) {
    const auto it = sh.lexical.find(irep);
    std::string scope = it == sh.lexical.end() ? std::string() : it->second, out;
    for (const char ch : scope) out += ch == '|' ? std::string("::") : std::string(1, ch);
    return out;
  };
  // every definition of a constant by its last name, and the uses that give the whole program up
  std::map<std::string, int> defined_as;
  static const std::set<std::string> finders = {"const_get", "const_set", "remove_const", "const_source_location", "constants",
                                                "each_object"};
  for (const mrb::Irep *irep : all) {
    for (const mrb::Insn &in : decode_lowered(*irep)) {
      if (in.op == mrb::OP_SETCONST || in.op == mrb::OP_SETMCNST || in.op == mrb::OP_CLASS || in.op == mrb::OP_MODULE)
        ++defined_as[last_name_segment(sym_at(*irep, in.args.at(1), in.pc))];
      else if (in.op == mrb::OP_GETCONST || in.op == mrb::OP_GETMCNST) {
        const std::string name = sym_at(*irep, in.args.at(1), in.pc);
        if (name == "ObjectSpace" || name == "Marshal") return;
      } else if (is_send(in.op) && finders.count(sym_at(*irep, in.args.at(1), in.pc)) != 0) {
        return;
      }
    }
  }
  std::map<std::string, int> by_name;  // a class's last name -> its index
  for (const mrb::Irep *irep : all) {
    const std::vector<mrb::Insn> &insns = decode_lowered(*irep);
    for (std::size_t i = 0; i + 1 < insns.size(); ++i) {
      const auto site = sh.struct_sites.find({irep, insns[i].pc});
      if (site == sh.struct_sites.end() || sh.struct_packed.count(site->first) != 0 || sh.struct_kwinit.count(site->first) != 0)
        continue;
      const std::uint32_t r = insns[i].args.at(0);
      StructClass sc;
      for (const auto &m : site->second) sc.members.push_back(std::get<0>(m));
      for (const std::string &m : sc.members) {
        if (kStructSpecial.count(m) != 0) sc.off = "a member of a builtin's name";
      }
      std::string name;
      std::vector<const mrb::Irep *> bodies;
      if (insns[i].op == mrb::OP_SENDB && i > 0 && insns[i - 1].op == mrb::OP_BLOCK && insns[i - 1].args.at(1) < irep->reps.size())
        bodies.push_back(&irep->reps[insns[i - 1].args[1]]);
      const mrb::Insn &next = insns[i + 1];
      if (next.op == mrb::OP_SETCONST && next.args.at(0) == r) {
        name = sym_at(*irep, next.args.at(1), next.pc);
      }
      if (name.empty()) continue;
      sc.full = scope_of(irep).empty() ? name : scope_of(irep) + "::" + name;
      if (defined_as[name] != 1) sc.off = "the name is defined more than once";
      if (kCoreSuper.count(name) != 0) sc.off = "a core class's name";
      for (const mrb::Irep *body : bodies) {
        if (sc.off == nullptr && !struct_class_body_safe(*body, sc)) sc.off = "a method or a statement of the class that may write";
      }
      sc.kinds.assign(sc.members.size(), static_cast<int>(kTyBot));
      by_name[name] = static_cast<int>(g_sflow.classes.size());
      g_sflow.classes.push_back(std::move(sc));
    }
  }
  if (g_sflow.classes.empty()) return;
  // what each read of a followed name is for: anything but an instance, a test or a nested constant leaves the class out
  std::map<std::pair<const mrb::Irep *, std::size_t>, int> news;
  for (const mrb::Irep *irep : all) {
    const std::vector<mrb::Insn> &insns = decode_lowered(*irep);
    const std::set<std::size_t> landing = landing_pcs(*irep, insns);
    const std::string scope = scope_of(irep);
    for (std::size_t i = 0; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      if (in.op != mrb::OP_GETCONST && in.op != mrb::OP_GETMCNST) continue;
      const auto at = by_name.find(sym_at(*irep, in.args.at(1), in.pc));
      if (at == by_name.end()) continue;
      StructClass &sc = g_sflow.classes[static_cast<std::size_t>(at->second)];
      const std::uint32_t r = in.args.at(0);
      bool ok = false;
      for (std::size_t j = i + 1; j < insns.size(); ++j) {
        const mrb::Insn &use = insns[j];
        if (landing.count(use.pc) != 0 || is_jump_op(use.op) || ends_op(use.op)) break;
        const RegUse u = reg_use(use);
        if (!u.all && std::count(u.use.begin(), u.use.end(), r) == 0 && std::count(u.def.begin(), u.def.end(), r) == 0) continue;
        if (use.op == mrb::OP_GETMCNST && use.args.at(0) == r) ok = true;
        if (use.op == mrb::OP_SEND || use.op == mrb::OP_SEND0 || use.op == mrb::OP_SENDB) {
          const std::string name = sym_at(*irep, use.args.at(1), use.pc);
          if (use.args.at(0) == r && (name == "new" || name == "===" || name == "members")) {
            ok = true;
            // (a `new` read by a scope that sees the constant: this class's)
            const std::size_t cut = sc.full.rfind("::");
            const std::string base = cut == std::string::npos ? std::string() : sc.full.substr(0, cut);
            if (name == "new" && use.op != mrb::OP_SENDB && in.op == mrb::OP_GETCONST &&
                (base.empty() || scope == base || scope.compare(0, base.size() + 2, base + "::") == 0))
              news[{irep, use.pc}] = at->second;
          } else if (use.args.at(0) + 1 == r && (name == "is_a?" || name == "kind_of?" || name == "instance_of?")) {
            ok = true;
          }
        }
        break;
      }
      if (!ok && sc.off == nullptr) sc.off = "the class itself is used as a value";
    }
  }
  for (const StructClass &sc : g_sflow.classes) {
    for (const std::string &m : sc.members) {
      bool answers = sh.top.count(m) != 0 || mruby_builtin_name(m) || sh.native_names.count(m) != 0;
      for (const auto &[body, names] : sh.class_defined) {
        const std::string scope = body_cref(sh, body);
        answers = answers || ((scope == "Object" || scope == "Kernel" || scope == "BasicObject" || scope == "NilClass") &&
                              std::find(names.begin(), names.end(), m) != names.end());
      }
      if (!answers) g_sflow.nil_free.insert(m);
    }
  }
  for (const auto &n : news) {
    if (g_sflow.classes[static_cast<std::size_t>(n.second)].off == nullptr) g_sflow.new_sites.insert(n);
  }
}
