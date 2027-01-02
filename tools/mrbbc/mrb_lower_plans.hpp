// Part of mrb_lower.cpp (included there, inside its anonymous namespace): the facts and plans of one function (call facts,
// the frame, the versioned loops and regions, live roots, and the escape, stack and argument plans).

// Whether a self call of name with n arguments is lowered as an explicit call on self (a send of the family, an
// instance variable, const_get or tap builtin, the reflection builtins, or a one-argument or index String builtin); the
// caller copies self into the call's receiver register first.
// Whether a method or block body is lexically in the body of a core class the program reopens (`class Integer ... end` at
// the top level, not a `class << obj` body): its self is a value of that class, whose core methods its self calls reach.
bool core_class_scope(const Shared &sh, const mrb::Irep &irep) {
  static const char *const core[] = {"Array", "Exception", "FalseClass", "Float", "Hash", "Integer", "MatchData", "NilClass",
                                     "Numeric", "Proc", "Range", "Regexp", "Set", "String", "Struct", "Symbol", "Time",
                                     "TrueClass"};
  auto it = sh.lexical.find(&irep);
  if (it == sh.lexical.end()) return false;
  for (const char *name : core) {
    if (it->second == name) return true;
  }
  // a program's subclass of Hash (`class Enum < Hash`) or Array: its instances are Hashes (Arrays) of the class
  for (const mrb::Irep *body : sh.hash_subclass_bodies) {
    auto b = sh.lexical.find(body);
    if (b != sh.lexical.end() && !b->second.empty() && b->second == it->second) return true;
  }
  return false;
}

// Whether irep is code of a module in a program with a subclass of Array, String or Hash, which may include it: its self may be
// a core value.
bool core_mixin_scope(const Shared &sh, const mrb::Irep &irep) {
  if (sh.hash_subclass_bodies.empty()) return false;
  const auto it = sh.lexical.find(&irep);
  if (it == sh.lexical.end() || it->second.empty()) return false;
  ClassIndex &index = sh.class_index;
  const std::array<std::size_t, 2> made = {sh.module_bodies.size(), sh.lexical.size()};
  if (index.modules_made != made) {
    index.modules_made = made;
    index.modules.clear();
    for (const mrb::Irep *body : sh.module_bodies) {
      const auto b = sh.lexical.find(body);
      if (b != sh.lexical.end()) index.modules.insert(b->second);
    }
  }
  return index.modules.count(it->second) != 0;
}

// Whether a super in the instance method may reach a builtin of Array or Hash: the method is of a program subclass of one, or
// of a module in a program that has such a subclass.
bool core_super_scope(const Shared &sh, const mrb::Irep &method) {
  if (core_mixin_scope(sh, method)) return true;
  const auto it = sh.lexical.find(&method);
  if (it == sh.lexical.end() || it->second.empty()) return false;
  std::string cref = it->second;
  std::replace(cref.begin(), cref.end(), '|', ':');  // (type_class_prepare's key)
  const auto chain = g_class_chain.find(cref);
  if (chain == g_class_chain.end()) return !sh.hash_subclass_bodies.empty() || core_class_scope(sh, method);  // (not known)
  return std::any_of(chain->second.begin(), chain->second.end(), [](const std::string &c) { return c == "Array" || c == "Hash"; });
}

// The last segment of a cref ("Outer::Inner", "A|B": "Inner", "B"): the name a superclass constant gives.
std::string cref_last(const std::string &cref) {
  const std::size_t at = cref.find_last_of(":|");
  return at == std::string::npos ? cref : cref.substr(at + 1);
}

// The cref of a class body ("?" when the body has none): a class reopened has a body of its own for each opening, and is one
// class by its cref.
std::string body_cref(const Shared &sh, const mrb::Irep *body) {
  const auto lx = sh.lexical.find(body);
  return lx == sh.lexical.end() || lx->second.empty() ? std::string("?") : lx->second;
}

// super_matches: whether the class with cref c is the one a superclass names. A bare name is the last name of c (a lookup
// relative to the class's scope, so an ambiguous name matches each of them); a path ("A::B") is the end of c's names, with a
// "|" (a `class A::B` cref) read as "::".
bool super_matches(const std::string &c, const std::string &super) {
  if (super.find("::") == std::string::npos) return cref_last(c) == super;
  std::string n;
  for (std::size_t i = 0; i < c.size(); ++i) n += c[i] == '|' ? std::string("::") : std::string(1, c[i]);
  if (n == super) return true;
  return n.size() >= super.size() + 2 && n.compare(n.size() - super.size() - 2, super.size() + 2, "::" + super) == 0;
}

// The program's classes by cref (Shared::class_index), made again when a class or a body was recorded since.
const ClassIndex &class_index(const Shared &sh) {
  ClassIndex &index = sh.class_index;
  const std::array<std::size_t, 3> made = {sh.class_super.size(), sh.mixin_bodies.size(), sh.lexical.size()};
  if (index.made == made) return index;
  index.mixins.clear();
  index.supers.clear();
  index.by_last.clear();
  index.made = made;
  for (const mrb::Irep *body : sh.mixin_bodies) index.mixins.insert(body_cref(sh, body));
  for (const auto &entry : sh.class_super) {
    const std::string c = body_cref(sh, entry.first);
    index.supers[c].insert(entry.second);
    if (c != "?") index.by_last[cref_last(c)].insert(c);
  }
  return index;
}

// class_chain: the classes a class's instances look methods up in, by cref, itself first, through the program's classes to
// Object. False when a class on it is not known: a superclass that is no program class (or more than one, or an expression),
// a class with no superclass recorded, a class that includes, prepends or extends a module, or the openings of one class that
// give different superclasses.
bool class_chain(const Shared &sh, const std::string &start, std::vector<std::string> &chain) {
  const ClassIndex &index = class_index(sh);
  std::string cref = start;
  for (;;) {
    if (cref == "?" || std::find(chain.begin(), chain.end(), cref) != chain.end()) return false;
    chain.push_back(cref);
    if (index.mixins.count(cref) != 0) return false;
    const auto own = index.supers.find(cref);
    if (own == index.supers.end() || own->second.size() != 1) return false;
    const std::string &super = *own->second.begin();
    if (super == "?") return false;
    if (super.empty()) return true;  // no superclass: Object
    const auto named = index.by_last.find(cref_last(super));
    if (named == index.by_last.end()) return false;
    const std::string *match = nullptr;
    for (const std::string &c : named->second) {
      if (!super_matches(c, super)) continue;
      if (match != nullptr) return false;
      match = &c;
    }
    if (match == nullptr) return false;
    cref = *match;
  }
}

std::string sclass_base(const std::string &cref);

void ensure_owner_chain_index(const Shared &sh) {
  auto &idx = sh.owner_idx;
  if (idx.built) return;
  idx.built = true;
  for (const mrb::Irep *body : sh.module_bodies) idx.module_crefs.insert(body_cref(sh, body));
  std::unordered_set<std::string> seen_crefs;
  for (const auto &entry : sh.class_super) {
    const std::string c = body_cref(sh, entry.first);
    auto it = idx.cref_super.find(c);
    if (it == idx.cref_super.end()) {
      idx.cref_super.emplace(c, std::make_pair(entry.second, false));
    } else if (it->second.first != entry.second) {
      it->second.second = true;
    }
    if (c != "?" && seen_crefs.insert(c).second) {
      idx.crefs_by_last[cref_last(c)].push_back(c);
    }
  }
  for (const auto &alias : sh.aliases) idx.alias_first.insert(alias.first);
  std::unordered_map<std::string, std::unordered_set<std::string>> seen_method_crefs;
  for (const auto &[body, cls] : sh.method_class) {
    const std::string &mname = sh.method_names.at(body);
    const std::string base = sclass_base(body_cref(sh, cls));
    if (seen_method_crefs[mname].insert(base).second) idx.method_name_crefs[mname].push_back(base);
  }
  for (const auto &site : sh.dm_names) {
    if (site.second.find('*') == std::string::npos && site.second.find('\\') == std::string::npos) {
      idx.dm_exact[site.second].push_back(site.first);
    } else {
      idx.dm_wildcards.push_back(site);
    }
  }
}

std::pair<int, std::string> resolve_super_cref(const Shared &sh, const std::string &super) {
  auto &idx = sh.owner_idx;
  auto cached = idx.super_resolve.find(super);
  if (cached != idx.super_resolve.end()) return cached->second;
  const std::string last = cref_last(super);
  auto bucket = idx.crefs_by_last.find(last);
  int count = 0;
  std::string single;
  if (bucket != idx.crefs_by_last.end()) {
    for (const std::string &c : bucket->second) {
      if (super_matches(c, super)) {
        if (++count == 1) single = c;
        else break;
      }
    }
  }
  const std::pair<int, std::string> res{count, count == 1 ? single : std::string()};
  idx.super_resolve.emplace(super, res);
  return res;
}

// may_inherit: whether a class could have the owner among its superclasses. A walk up the program's classes that ends at Object
// or at a superclass no program class has (an external class: it cannot be a subclass of a program class's chain) does not
// reach the owner. An expression superclass, an ambiguous name or an unknown body could be the owner, so it may.
bool may_inherit(const Shared &sh, const std::string &start, const std::string &owner) {
  ensure_owner_chain_index(sh);
  const auto &idx = sh.owner_idx;
  std::string cref = start;
  std::unordered_set<std::string> seen;
  for (;;) {
    if (cref == owner || cref == "?" || !seen.insert(cref).second) return true;
    if (idx.module_crefs.count(cref) != 0) return false;  // a module is in no superclass chain (its mixins are checked apart)
    const auto sit = idx.cref_super.find(cref);
    if (sit == idx.cref_super.end() || sit->second.second || sit->second.first == "?") return true;
    const std::string &super = sit->second.first;
    if (super.empty()) return false;  // no superclass: Object
    const auto resolved = resolve_super_cref(sh, super);
    if (resolved.first == 0) return false;  // an external superclass
    if (resolved.first != 1) return true;
    cref = resolved.second;
  }
}

// Call facts (CALL_FACTS: bc2cpp's codegen_call_facts.rb, which proves the same and gives the same soundness conditions).
// A name m1 the program defines once, in an instance method of a class K that no class subclasses (direct_static_prepare's
// direct_no_subclass), and that no runtime class answers otherwise (mruby_builtin_name, natives, aliases, accessors, a
// top-level def), is answered only by K's instances: a receiver whose m1 returned normally is one (g_cf_answer). The rule
// is off for the whole program when it can give an instance a singleton method or a module's methods (sclass bodies, SDEF,
// include, prepend, extend, singleton_class sites), when it can rebind a method (direct_disabled), or method_missing.
bool core_method_name(const std::string &name);  // (mrb_lower.cpp)
bool cf_plain_name(const Shared &sh, const Shared &scratch, const std::string &name) {
  // (core_method_name: a name a core class answers proves nothing of the receiver, and the runtime has some that mruby
  // lacks, Array#sum: tests/mrbbc/lower/call_facts_core_name.rb)
  if (sh.native_names.count(name) != 0 || core_method_name(name) || sh.top.count(name) != 0) return false;
  if (scratch.direct_no_bind.count(name) != 0 || sh.dyn_reader >= 0 || sh.dyn_writer >= 0) return false;
  for (const auto &al : sh.aliases) {
    if (al.first == name || al.second == name) return false;
  }
  for (const auto &acc : sh.accessors) {
    if (acc.second.first == name) return false;
  }
  return true;
}

void call_facts_prepare(const Shared &sh, const mrb::Irep &root) {
  g_cf_answer.clear();
  g_cf_chain.clear();
  g_cf_classes.clear();
  g_cf_body_of.clear();
  if (g_module_mode) return;
  Shared scratch;
  scratch.static_mixins = sh.static_mixins;
  direct_static_prepare(scratch, root);
  if (scratch.direct_disabled || !sh.sclass_bodies.empty() || !sh.singleton_calls.empty() ||
      !sh.singleton_class_sites.empty() || !sh.singleton_alias_sites.empty() || sh.singleton_alias_dyn ||
      sh.dm_id >= 0 || sh.dyn_reader >= 0 || sh.dyn_writer >= 0 || sh.defined.count("method_missing") != 0 ||
      sh.native_names.count("method_missing") != 0)
    return;
  for (const mrb::Irep *irep : irep_tree(root)) {
    for (const mrb::Insn &in : decode_lowered(*irep)) {
      if (in.op == mrb::OP_SDEF) return;
      const bool send = is_send(in.op);
      if (send && in.args.at(1) < irep->syms.size()) {
        const std::string name = sym_at(*irep, in.args.at(1), in.pc);
        if (name == "include" || name == "prepend" || name == "extend") return;
      }
    }
  }
  for (const auto &entry : sh.class_super) g_cf_classes.insert(body_cref(sh, entry.first));
  for (const auto &[body, id] : sh.method_ids) g_cf_body_of[id] = body;
  for (const auto &[name, ids] : sh.methods_named) {
    if (ids.size() != 1 || !cf_plain_name(sh, scratch, name)) continue;
    const auto body = g_cf_body_of.find(ids[0]);
    if (body == g_cf_body_of.end() || sh.pruned.count(body->second) != 0 || sh.instance_defs.count(body->second) == 0)
      continue;
    // the self fact is the class's instance proof (type_class_prepare): the class is declared once and not assigned
    const auto self = g_self_fact.find(body->second);
    const auto owner = sh.method_class.find(body->second);
    if (self == g_self_fact.end() || !ty_is_inst(self->second) || owner == sh.method_class.end()) continue;
    const std::string cref = body_cref(sh, owner->second);
    if (cref == "?" || scratch.direct_no_subclass.count(last_name_segment(cref)) != 0) continue;
    std::vector<std::string> chain;
    if (!class_chain(sh, cref, chain)) continue;
    g_cf_answer[name] = self->second;
    g_cf_chain[self->second] = std::set<std::string>(chain.begin(), chain.end());
  }
}

// The receiver-class narrowing of a send (call facts): a receiver the facts prove an instance of K (g_cf_chain) of a
// name, whose method bodies in a program class off K's chain are never the method the lookup finds (K has no subclass),
// keeps only the arms of the bodies on the chain (emit_method_branches' `only`). A module, a top-level def and an owner
// it cannot name keep their arm.
void call_facts_send_prepare(Ctx &c, const Shared &sh, const mrb::Insn &in, const RegFacts &facts) {
  c.cf_insn = nullptr;
  c.cf_keep.clear();
  if (!g_call_facts || (in.op != mrb::OP_SEND && in.op != mrb::OP_SEND0 && in.op != mrb::OP_SENDB)) return;
  const auto rf = facts.find(in.args.at(0));
  if (rf == facts.end() || !ty_is_inst(rf->second)) return;
  const auto chain = g_cf_chain.find(rf->second);
  if (chain == g_cf_chain.end() || in.args.at(1) >= c.irep.syms.size()) return;
  const std::string name = sym_at(c.irep, in.args.at(1), in.pc);
  const auto named = sh.methods_named.find(name);
  if (named == sh.methods_named.end() || sh.top.count(name) != 0) return;
  std::set<int> keep;
  bool dropped = false;
  for (const int m : named->second) {
    const auto body = g_cf_body_of.find(m);
    const auto owner = body == g_cf_body_of.end() ? sh.method_class.end() : sh.method_class.find(body->second);
    if (owner == sh.method_class.end()) {
      keep.insert(m);
      continue;
    }
    const std::string cref = body_cref(sh, owner->second);
    if (cref == "?" || g_cf_classes.count(cref) == 0 || chain->second.count(cref) != 0) keep.insert(m);
    else dropped = true;
  }
  if (!dropped) return;
  c.cf_insn = &in;
  c.cf_keep = keep;
}

// sclass_base: the class a singleton-class body ("X::<<", a `class << self`) belongs to. Its methods are singleton methods of X,
// which a call on X or on one of X's subclasses finds, so a singleton body is taken as X for the chain checks.
std::string sclass_base(const std::string &cref) {
  const std::string suffix = "::<<";
  if (cref.size() > suffix.size() && cref.compare(cref.size() - suffix.size(), suffix.size(), suffix) == 0)
    return cref.substr(0, cref.size() - suffix.size());
  return cref;
}

// object_builtin_lift: the Object builtins (Kernel and BasicObject methods of mruby) a self call of which the lowering may make an
// explicit call on self, when owner_chain_clear allows it. send, respond_to?, method and initialize are left out: they have
// their own reflective or constructor handling.
bool object_builtin_lift(const std::string &name) {
  static const std::set<std::string> names = {"class",        "dup",     "clone",   "freeze", "frozen?",
                                              "is_a?",        "kind_of?", "instance_of?", "nil?", "object_id",
                                              "equal?",       "eql?",    "respond_to?", "to_s", "inspect"};
  return names.count(name) != 0;
}

// world_name: a program class's cref in the table's spelling ("A|B" is "A::B"; a singleton class is its class, see sclass_base)
std::string world_name(const std::string &cref) {
  std::string out = cref;
  for (std::size_t p = out.find('|'); p != std::string::npos; p = out.find('|', p + 2)) out.replace(p, 1, "::");
  return out;
}

// load_world (--world-methods=FILE): the "A owner ancestor" rows of the table, the owner's instance ancestors in order
void load_world(Shared &sh, const LowerOptions &options) {
  if (options.world_methods.empty()) return;
  std::ifstream in(options.world_methods);
  if (!in) throw std::runtime_error("cannot read --world-methods file: " + options.world_methods);
  for (std::string line; std::getline(in, line);) {
    std::vector<std::string> f;
    std::istringstream row(line);
    for (std::string field; std::getline(row, field, '\t');) f.push_back(field);
    if (f.size() == 3 && f[0] == "A") sh.world_chain[f[1]].push_back(f[2]);
  }
  sh.has_world = true;
}

// world_owner_clear: owner_chain_clear with the table (--world-methods). The owner's chain is the one the boot recorded, so the
// program's superclasses need not be known. The name is clear when no class on that chain defines it and no class defining it
// has the owner on its own recorded chain (a subclass's override would be the method self finds). A class the table does not
// record blocks it, as a class that could be anywhere does.
bool world_owner_clear(const Shared &sh, const std::string &owner_cref, const std::string &name) {
  ensure_owner_chain_index(sh);
  const auto &idx = sh.owner_idx;
  const std::string owner = world_name(owner_cref);
  const auto chain = sh.world_chain.find(owner);
  if (chain == sh.world_chain.end()) return false;
  std::unordered_set<std::string> defining;  // the classes that define the name, in the table's spelling
  if (auto dit = idx.dm_exact.find(name); dit != idx.dm_exact.end()) {
    for (const std::string &cref : dit->second) {
      if (cref == "?" || cref.empty()) return false;
      defining.insert(world_name(sclass_base(cref)));
    }
  }
  for (const auto &site : idx.dm_wildcards) {
    if (!glob_match(site.second, name)) continue;
    if (site.first == "?" || site.first.empty()) return false;
    defining.insert(world_name(sclass_base(site.first)));
  }
  if (auto mit = idx.method_name_crefs.find(name); mit != idx.method_name_crefs.end()) {
    for (const std::string &base : mit->second) defining.insert(world_name(base));
  }
  if (defining.empty() && sh.defined.count(name) != 0) return false;
  for (const std::string &c : chain->second) {
    if (defining.count(c) != 0) return false;
  }
  for (const std::string &d : defining) {
    const auto dc = sh.world_chain.find(d);
    if (dc == sh.world_chain.end()) return false;
    for (const std::string &c : dc->second) {
      if (c == owner) return false;  // d is a subclass of the owner, or includes it
    }
  }
  return true;
}

// owner_chain_clear: a self call of a name the program defines is still Object's method, as CRuby's lookup finds it, when the
// class a method (or a block of one) is defined in has a known chain (class_chain) on which no class defines the name, and
// no class defining it has that class on its own chain (a subclass's override would be self's method, which the call must
// find). A name defined by a means other than a def (an alias, a dynamic definition) is not known, so it is not clear.
bool owner_chain_clear(const Shared &sh, const mrb::Irep *method, const std::string &name) {
  if (g_module_mode || method == nullptr || sh.top.count(name) != 0) return false;
  ensure_owner_chain_index(sh);
  auto &idx = sh.owner_idx;
  if (idx.alias_first.count(name) != 0) return false;
  const auto first = sh.method_class.find(method);
  if (first == sh.method_class.end()) return false;
  const std::string owner = body_cref(sh, first->second);
  // new keeps the program's own chain: with the table, its lift also reaches sites the lowering refuses (a Class#new that is not the
  // explicit call's), so only the other builtins take the recorded chain
  if (sh.has_world && name != "new") {
    // the recorded chain is an instance's: a singleton method (def self.name, a def in a class << self body) runs with self = its class
    if (sh.singleton_bodies.count(method) != 0 || (owner.size() >= 4 && owner.compare(owner.size() - 4, 4, "::<<") == 0)) return false;
    const std::string base = sclass_base(owner);
    auto &cmap = idx.clear_cache[base];
    if (auto it = cmap.find(name); it != cmap.end()) return it->second;
    const bool ans = world_owner_clear(sh, base, name);
    cmap.emplace(name, ans);
    return ans;
  }
  auto &cmap = idx.clear_cache[owner];
  if (auto it = cmap.find(name); it != cmap.end()) return it->second;
  auto compute = [&]() -> bool {
    std::vector<std::string> chain;
    if (!class_chain(sh, owner, chain)) return false;
    // a define_method whose name may be this one defines it on the class its call runs in (and that class's subclasses): a call
    // at top level defines it on Object, and a call whose class is unknown could be anywhere
    std::unordered_set<std::string> defining;  // the classes that define the name
    if (auto dit = idx.dm_exact.find(name); dit != idx.dm_exact.end()) {
      for (const std::string &cref : dit->second) {
        if (cref == "?" || cref.empty()) return false;
        defining.insert(sclass_base(cref));
      }
    }
    for (const auto &site : idx.dm_wildcards) {
      if (!glob_match(site.second, name)) continue;
      if (site.first == "?" || site.first.empty()) return false;
      defining.insert(sclass_base(site.first));
    }
    if (auto mit = idx.method_name_crefs.find(name); mit != idx.method_name_crefs.end()) {
      for (const std::string &base : mit->second) defining.insert(base);
    }
    if (defining.empty() && sh.defined.count(name) != 0) return false;
    for (const std::string &cref : chain) {
      if (defining.count(cref) != 0) return false;
    }
    for (const std::string &cref : defining) {
      if (may_inherit(sh, cref, owner)) return false;  // a class defining the name that may be a subclass of the owner
    }
    return true;
  };
  const bool ans = compute();
  cmap.emplace(name, ans);
  return ans;
}

// whether method is an instance method of a core class whose instances are no objects of the program (Array, String, Integer, ...),
// or of a subclass of one: a self call may be the builtin
bool core_self_method(const Shared &sh, const mrb::Irep *method) {
  static const std::set<std::string> kCore = {"Array", "Hash", "String", "Symbol", "Integer", "Float", "Numeric", "Range", "Proc", "Regexp",
                                              "MatchData", "Struct", "Data", "Exception", "Time", "Set", "Enumerator", "NilClass", "TrueClass",
                                              "FalseClass", "Object", "Kernel", "Enumerable", "Comparable", "Method", "Rational", "Complex"};
  if (sh.const_sdefs.count(method) != 0) return true;  // (def CONST.name: the constant may hold an Array, a String, ...)
  const auto cls = sh.method_class.find(method);
  if (cls == sh.method_class.end()) return false;
  if (sh.sclass_bodies.count(cls->second) != 0 && sh.sclass_self.count(cls->second) == 0) return true;  // class << CONST
  const std::string owner = sclass_base(body_cref(sh, cls->second));
  if (kCore.count(owner) != 0) return true;
  std::vector<std::string> chain;
  class_chain(sh, owner, chain);
  return std::any_of(chain.begin(), chain.end(), [&](const std::string &c) { return c != "Object" && c != "Kernel" && kCore.count(c) != 0; });
}

// whether a class body of the program is Enumerable's or Comparable's: the modules whose methods a core value's lookup passes
// over for its class's builtin of the name
bool core_module_body(const Shared &sh, const mrb::Irep *body) {
  const std::string owner = body_cref(sh, body);
  return owner == "Enumerable" || owner == "Comparable";
}
// whether one of them defines a builtin's name (mrbbc_send_core runs it for a form that no builtin call takes)
bool core_module_method(const Shared &sh, const std::string &name) {
  if (sh.defined.count(name) == 0 || !mruby_builtin_name(name)) return false;
  return std::any_of(sh.class_defined.begin(), sh.class_defined.end(),
                     [&](const auto &body) { return body.second.count(name) != 0 && core_module_body(sh, body.first); });
}

bool self_builtin(const std::string &name, unsigned n, bool has_blk = false) {
  SendMode mode = SendMode::kDirect;
  if (send_family(name, mode)) return n >= 1;
  if (name == "instance_variable_get" || name == "instance_variable_defined?" || name == "remove_const") return n == 1;
  if (name == "const_get") return n == 1 || n == 2;
  if (name == "instance_variable_set") return n == 2;
  // Exception#message of self, in a program's exception class (JsonApiKit's Tuple::InvalidResult#convert_names); a self
  // that is not an exception raises the NoMethodError at run time
  if (name == "message") return n == 0;
  // the class variable reflection, const_set, remove_instance_variable and instance_methods of self (mrbbc_core_extra)
  const int extra = core_extra_method(name, n);
  if ((extra >= kCxCvarGet && extra <= kCxPublicInstanceMethods) || extra == kCxPrivateInstanceMethods || extra == kCxProtectedInstanceMethods || extra == kCxInstanceVariables ||
      extra == kCxConstants || extra == kCxSetBacktrace || extra == kCxSingletonMethods || extra == kCxMethods ||
      (extra >= kCxPublicMethods && extra <= kCxProtectedMethods))
    return true;
  int which = 0;
  if (name == "encode" || name == "encode!") return n <= 2;
  if (str1_method(name, which)) return n == 1;
  if (str_chomp_method(name, which)) return n <= 1;
  if (name == "chop" || name == "chop!") return n == 0;
  if (str_mut_method(name, which)) return n == 0;
  if (str_idx_method(name, which)) return n == 1 || n == 2;
  if (str_just_method(name, which)) return n == 1 || n == 2;
  if (name == "setbyte") return n == 2;
  if (name == "bytesplice") return n == 3;
  if (mod_query_method(name, which)) return n == 1 || n == 2;
  if (name == "tap") return n == 0;
  // dup, clone, freeze and frozen? of self: the SEND0 builtins (a program object's copy runs its initialize_copy)
  if (name == "dup" || name == "clone" || name == "freeze" || name == "frozen?") return n == 0;
  // MonitorMixin's methods of self (an object of a class that includes it): mon_initialize, synchronize, mon_enter, ...
  if (name == "mon_initialize" || name == "mon_enter" || name == "mon_exit" || name == "mon_locked?" ||
      name == "mon_owned?" || name == "mon_try_enter")
    return n == 0;
  if (name == "synchronize" || name == "mon_synchronize") return n == 0;
  if (!has_blk && name == "===") return n == 1;
  if (!has_blk && (name == "backtrace" || name == "lazy")) return n == 0;
  // the iterations of a block: mrbbc_iter's names and mrbbc_iter2's (SEND_ROWS), and six more of no argument
  if (has_blk && n <= 1) {
    const SendRow *const row = send_row(name, n, true);
    if (row != nullptr && std::strcmp(row->call.fn, n == 0 ? "mrbbc_iter" : "mrbbc_iter2") == 0) return true;
  }
  if (has_blk && n == 0 && (name == "reverse_each" || name == "sort_by" || name == "each_with_index" || name == "max_by" ||
                            name == "min_by" || name == "partition"))
    return true;
  return (name == "start_with?" || name == "end_with?");
}

// The passes below read a body's IR again, a line at a time. They take the lines as views of the text (no stream, no string
// per line) and write the lines they leave alone a run at a time. The text they return is the one a getline loop that
// writes each line and a newline returns: a last line with no newline gets one.
namespace {
// the end of the line that starts at `at`: its newline, or the text's end
std::size_t line_end(std::string_view text, std::size_t at) {
  const std::size_t e = text.find('\n', at);
  return e == std::string_view::npos ? text.size() : e;
}
// the first line at or after the line start `at` that begins with head, npos when there is none; nl_head is "\n" + head
std::size_t line_starting(std::string_view text, std::size_t at, std::string_view nl_head) {
  if (text.compare(at, nl_head.size() - 1, nl_head.substr(1)) == 0) return at;
  const std::size_t hit = text.find(nl_head, at);
  return hit == std::string_view::npos ? hit : hit + 1;
}
// the rest of the text from `done`, as the lines of a getline loop
void append_rest(std::string &out, std::string_view text, std::size_t done) {
  if (done >= text.size()) return;
  out.append(text.substr(done));
  if (out.back() != '\n') out += '\n';
}
// Lines of a text written as they are: adjacent ones are appended as one run.
struct LineRun {
  std::string_view text;
  std::string &out;
  std::size_t from = 0, to = 0;  // the run not written yet
  void flush() {
    out.append(text.substr(from, to - from));
    from = to;
  }
  // the line [bol, eol), eol its newline or the text's end
  void keep(std::size_t bol, std::size_t eol) {
    if (from == to) {
      from = bol;
    } else if (to != bol) {
      flush();
      from = bol;
    }
    if (eol < text.size()) {
      to = eol + 1;
    } else {
      to = eol;
      flush();
      out += '\n';
    }
  }
};
}  // namespace

// A copy of one value, `(copy N DST SRC)` on a line of its own, becomes loads and stores of its words: the emitter makes a
// memmove call of a copy, and a value is one word (two for the 16-byte layout).
std::string expand_copies(Ctx &c, const std::string &body) {
  const std::string head = "  (copy " + vsize() + " ", nl_head = "\n" + head;
  const int words = word_layout() ? 1 : 2;
  const std::string ty = word_layout() ? wty() : i64ty();
  const std::string_view text(body);
  std::string out;
  out.reserve(body.size() + body.size() / 8);
  std::size_t done = 0;  // the text before it is written
  for (std::size_t at = 0; at < text.size();) {
    const std::size_t bol = line_starting(text, at, nl_head);
    if (bol == std::string_view::npos) break;
    const std::size_t eol = line_end(text, bol);
    const std::string_view line = text.substr(bol, eol - bol);
    at = eol < text.size() ? eol + 1 : eol;
    const std::size_t sp = line.find(' ', head.size());
    if (line.back() != ')' || sp == std::string_view::npos || line.find(' ', sp + 1) != std::string_view::npos) continue;
    out.append(text.substr(done, bol - done));
    done = at;
    const std::string_view dst = line.substr(head.size(), sp - head.size());
    const std::string_view src = line.substr(sp + 1, line.size() - sp - 2);
    std::vector<std::string> vals;
    for (int k = 0; k < words; ++k) {
      std::string p = c.fresh(), v = c.fresh();
      out.append("  (let ").append(p).append(" (ptr ").append(ty).append(") (offset ").append(src).append(" ").append(std::to_string(8 * k)).append("))\n");
      out.append("  (let ").append(v).append(" ").append(ty).append(" (load ").append(ty).append(" ").append(p).append("))\n");
      vals.push_back(v);
    }
    for (int k = 0; k < words; ++k) {
      std::string p = c.fresh();
      const std::string &v = vals[static_cast<std::size_t>(k)];
      if (g_rc_counts && g_value_bytes != 16) out.append("  (eval (call void &\"mrbbc_rc_inc_word\" ").append(v).append("))\n");
      out.append("  (let ").append(p).append(" (ptr ").append(ty).append(") (offset ").append(dst).append(" ").append(std::to_string(8 * k)).append("))\n");
      out.append("  (store ").append(ty).append(" ").append(p).append(" ").append(v).append(")\n");
    }
  }
  append_rest(out, text, done);
  return out;
}

// Register overwrites under --rc-counts: the frame's registers hold counted values (mrbbc_rc_leave releases what they hold
// at the end), so a store into a register releases the value it replaces (mrbbc_rc_store_word), and a call that writes a
// register (its first argument) releases the old value when the word changed (mrbbc_rc_after_call; a callee that left the
// register alone keeps its count; a lowered method writes its result register counted even with the same word, so
// mrbbc_rc_after_ret releases it either way). root_frame marks the body with `(rc_body BASE BYTES)`: the frame's base and
// the bytes of its registers and slots. Only the body is rewritten: the prologue fills registers that held nothing yet,
// and the exit after "gc_leave" releases the frame itself. A store or call nested in a branch of a line is rewritten in
// place.
namespace {
// the end of the balanced form that starts at s[at] == '('
std::size_t form_end(const std::string &s, std::size_t at) {
  int depth = 0;
  for (std::size_t i = at; i < s.size(); ++i) {
    if (s[i] == '(') ++depth;
    else if (s[i] == ')' && --depth == 0) return i + 1;
  }
  return std::string::npos;
}
std::string token_at(const std::string &s, std::size_t at) {
  std::size_t e = at;
  while (e < s.size() && s[e] != ' ' && s[e] != ')' && s[e] != '(') ++e;
  return s.substr(at, e - at);
}
}  // namespace
std::string rc_overwrites(Ctx &c, const std::string &text) {
  if (!g_rc_counts || g_value_bytes == 16) return text;
  std::istringstream in(text);
  IrText out;
  std::string line, base;
  long regbytes = 0;
  bool on = false;
  std::map<std::string, long> off;  // a pointer into the frame: its byte offset from the base
  const std::string w = wty();
  auto reg = [&](const std::string &p) {
    auto it = off.find(p);
    return it != off.end() && it->second >= 0 && it->second < regbytes && it->second % static_cast<long>(kV()) == 0;
  };
  while (std::getline(in, line)) {
    if (line.rfind("  (rc_body ", 0) == 0) {
      std::istringstream f(line.substr(11));
      f >> base >> regbytes;
      on = true;
      off.clear();
      continue;
    }
    if (!on) {
      out << line << "\n";
      continue;
    }
    if (line.find("(label \"gc_leave\")") != std::string::npos) {
      on = false;
      out << line << "\n";
      continue;
    }
    for (std::size_t at = line.find("(let %"); at != std::string::npos; at = line.find("(let %", at + 1)) {
      const std::string x = token_at(line, at + 5);
      std::size_t t = at + 5 + x.size() + 1;
      if (line.compare(t, 5, "(ptr ") != 0) continue;
      const std::size_t te = form_end(line, t);
      if (te == std::string::npos || line.compare(te, 9, " (offset ") != 0) continue;
      const std::string y = token_at(line, te + 9);
      const std::string k = token_at(line, te + 9 + y.size() + 1);
      if (k.empty() || k.find_first_not_of("-0123456789") != std::string::npos) continue;
      if (y == base) off[x] = std::stol(k);
      else if (off.count(y)) off[x] = off[y] + std::stol(k);
    }
    // A call that may write a register: the runtime's (every register argument, unless it releases what it overwrites
    // itself: the literal runs and the iterators' state) and a lowered method's (its result register, the first argument).
    // A call nested in a branch of the line gets the same release inside that branch.
    const std::string ev = "(eval (call void &\"";
    std::vector<std::size_t> calls;
    for (std::size_t at = line.find(ev); at != std::string::npos; at = line.find(ev, at + 1)) calls.push_back(at);
    bool top_done = false;
    for (auto it = calls.rbegin(); it != calls.rend(); ++it) {
      const std::size_t at = *it, fe = form_end(line, at);
      if (fe == std::string::npos) continue;
      const std::size_t name_at = at + ev.size();
      const std::size_t name_end = line.find('"', name_at);
      if (name_end == std::string::npos) continue;
      const std::string name = line.substr(name_at, name_end - name_at);
      const bool runtime = name.rfind("mrbbc_", 0) == 0;
      const bool lowered = name.rfind("mrb_", 0) == 0;
      if (!runtime && !lowered) continue;
      if (name.rfind("mrbbc_rc_", 0) == 0 || name.rfind("mrbbc_gc_", 0) == 0 || name == "mrbbc_lit_run" ||
          name.rfind("mrbbc_it_", 0) == 0)
        continue;
      std::vector<std::string> regs;
      const std::size_t cend = fe - 2;  // the call's ')' (the eval's is last)
      for (std::size_t a = name_end + 1; a < cend;) {
        if (line[a] == ' ') {
          ++a;
          continue;
        }
        if (line[a] == '(') {
          a = form_end(line, a);
          if (a == std::string::npos || lowered) break;
          continue;
        }
        const std::string p = token_at(line, a);
        if (p.empty()) break;
        if (reg(p) && std::find(regs.begin(), regs.end(), p) == regs.end()) regs.push_back(p);
        if (lowered) break;
        a += p.size();
      }
      if (regs.empty()) continue;
      std::vector<std::string> olds;
      for (std::size_t k = 0; k < regs.size(); ++k) olds.push_back(c.fresh());
      // a lowered method writes its result counted, even the word the register held (`self` of a method returning self)
      const std::string release_fn = lowered ? "mrbbc_rc_after_ret" : "mrbbc_rc_after_call";
      if (at == 2 && line.rfind("  (eval", 0) == 0) {
        for (std::size_t k = 0; k < regs.size(); ++k)
          out << "  (let " << olds[k] << " " << w << " (load " << w << " " << regs[k] << "))\n";
        std::string after;
        for (std::size_t k = 0; k < regs.size(); ++k)
          after += "  (eval (call void &\"" + release_fn + "\" " + regs[k] + " " + olds[k] + "))\n";
        out << line << "\n" << after;
        top_done = true;
        break;
      }
      std::string pre, post;
      for (std::size_t k = 0; k < regs.size(); ++k) {
        pre += "(let " + olds[k] + " " + w + " (load " + w + " " + regs[k] + ")) ";
        post += " (eval (call void &\"" + release_fn + "\" " + regs[k] + " " + olds[k] + "))";
      }
      line = line.substr(0, at) + pre + line.substr(at, fe - at) + post + line.substr(fe);
    }
    if (top_done) continue;
    const std::string st = "(store " + w + " ";
    for (std::size_t at = line.find(st); at != std::string::npos; at = line.find(st, at + 1)) {
      const std::string p = token_at(line, at + st.size());
      if (!reg(p)) continue;
      const std::size_t vat = at + st.size() + p.size() + 1;
      const std::size_t ve = line[vat] == '(' ? form_end(line, vat) : vat + token_at(line, vat).size();
      if (ve == std::string::npos || ve >= line.size() || line[ve] != ')') continue;
      const std::string v = line.substr(vat, ve - vat);
      const std::string rep = "(eval (call void &\"mrbbc_rc_store_word\" " + p + " " + v + "))";
      line.replace(at, ve + 1 - at, rep);
    }
    out << line << "\n";
  }
  return out.str();
}

// (a text that is not rewritten is passed on, not copied)
std::string rc_overwrites(Ctx &c, std::string &&text) {
  if (!g_rc_counts || g_value_bytes == 16) return std::move(text);
  return rc_overwrites(c, static_cast<const std::string &>(text));
}

// The values of a function's slots (argument vectors, temporaries; every slot holds values).
std::size_t slot_values(const Ctx &c) {
  std::size_t n = 0;
  for (const auto &s : c.slots) n += s.second / kV();
  return n;
}

// RT_DIRECT: mrbbc_frame_link of the frame's n values in place (ENTER_INLINE). The record (MrbbcGCFrame, whose layout mrbrt.c
// checks) is a pointer-sized word a field: prev (the runtime's gc_top), base, n, pin, alias_owner (the owner a lookup left,
// which it takes), own, clo, error and saved_error; gc_top becomes the record.
// take_alias false is mrbbc_gc_enter's record (a block's frame): no alias owner, and the pending one left as it is.
std::string frame_link_ir(Ctx &c, unsigned long n, bool take_alias = true) {
  IrText o;
  const long P = g_pointer_bytes;
  auto field = [&](int k) {
    const std::string f = c.fresh();
    o << "    (let " << f << " (ptr long) (offset $\"gcf\" " << k * P << "))\n";
    return f;
  };
  const std::string tp = "@\"mrbbc_rt_gc_top\"", ap = "@\"mrbbc_rt_alias_owner\"", top = c.fresh(), ao = c.fresh();
  o << "    (let " << top << " (ptr unsigned_char) (load (ptr unsigned_char) " << tp << "))\n";
  if (take_alias) o << "    (let " << ao << " (ptr unsigned_char) (load (ptr unsigned_char) " << ap << "))\n";

  const std::string f0 = c.fresh(), f1 = c.fresh(), f4 = c.fresh();
  o << "    (let " << f0 << " (ptr (ptr unsigned_char)) (offset $\"gcf\" 0))\n";
  o << "    (store (ptr unsigned_char) " << f0 << " " << top << ")\n";
  o << "    (let " << f1 << " (ptr (ptr unsigned_char)) (offset $\"gcf\" " << P << "))\n";
  o << "    (store (ptr unsigned_char) " << f1 << " $\"frame\")\n";
  const std::string f2 = field(2);
  o << "    (store long " << f2 << " (const long " << n << "))\n";
  const std::string f3 = field(3);
  o << "    (store long " << f3 << " (const long 0))\n";
  if (take_alias) {
    o << "    (let " << f4 << " (ptr (ptr unsigned_char)) (offset $\"gcf\" " << 4 * P << "))\n";
    o << "    (store (ptr unsigned_char) " << f4 << " " << ao << ")\n";
  } else {
    const std::string z = field(4);
    o << "    (store long " << z << " (const long 0))\n";
  }
  // the tail, which mrbbc_gc_tail or mrbbc_error_roots sets with --gc-split; with source positions, pos_file and pos_line too
  for (int k = 5; k < gc_frame_words(false); ++k) {
    const std::string fk = field(k);
    o << "    (store long " << fk << " (const long 0))\n";
  }
  if (take_alias) o << "    (store long " << ap << " (const long 0))\n";
  o << "    (store (ptr unsigned_char) " << tp << " $\"gcf\")\n";
  return o.str();
}

// RT_DIRECT: mrbbc_gc_leave in place, gc_top = the record's prev.
std::string frame_unlink_ir(Ctx &c) {
  const std::string f0 = c.fresh(), prev = c.fresh();
  return "  (let " + f0 + " (ptr (ptr unsigned_char)) (offset $\"gcf\" 0))\n  (let " + prev + " (ptr unsigned_char) (load (ptr unsigned_char) " +
         f0 + "))\n  (store (ptr unsigned_char) @\"mrbbc_rt_gc_top\" " + prev + ")\n";
}

// The collector's roots (mrbrt.h, mrbbc_gc_enter): the slots of the function are placed in its frame after the registers,
// so the frame is every value the function holds, and the function registers it on entry (the runtime sets it to nil) and
// takes it off before it returns. A use of a slot `$"name"` in the body becomes an address in the frame; every `(return)`
// jumps to the one exit, which calls mrbbc_gc_leave. The register record is the slot "gcf" (gc_frame_slot).
// A call that names a Symbol's register right after its load makes the Symbol itself: (sym_i R[a+1]) then (getidx_at R[a]) or
// (binop_at == R[a]) becomes mrbbc_getidx_sym_i or mrbbc_eq_sym_i.
std::string fuse_symbol_operands(const Ctx &c, const std::string &body) {
  const std::string load = "  (eval (call void &\"mrbbc_sym_i\" ", idx = "  (eval (call void &\"mrbbc_getidx_at\" ",
                    eq = "  (eval (call void &\"mrbbc_binop_at\" (const int " + num(kOpEq) + ") ", label = "  (label ", flag = " bool (const bool 0))";
  const std::string_view text(body);
  auto starts = [](std::string_view l, const std::string &what) { return l.compare(0, what.size(), what) == 0; };
  std::string out;
  out.reserve(body.size());
  LineRun run{text, out};
  bool held = false;  // a load not written yet: the line [held_bol, held_eol)
  std::size_t held_bol = 0, held_eol = 0, next = 0;
  for (std::size_t bol = 0; bol < text.size(); bol = next) {
    const std::size_t eol = line_end(text, bol);
    next = eol < text.size() ? eol + 1 : eol;
    const std::string_view line = text.substr(bol, eol - bol);
    std::size_t ink = 0;  // the first character that is no space
    while (ink < line.size() && line[ink] == ' ') ++ink;
    if (ink == line.size()) continue;  // (between two instructions)
    if (!held) {  // (most lines: with no load held, a line is kept unless it is a load)
      if (line.size() > 3 && line[3] == load[3] && starts(line, load)) {
        held = true;
        held_bol = bol;
        held_eol = eol;
      } else {
        run.keep(bol, eol);
      }
      continue;
    }
    // the label of an instruction that no jump lands on is no way past the load
    if (held && starts(line, label) &&
        body.find("(goto " + std::string(line.substr(label.size(), line.size() - label.size() - 1)) + ")") == std::string::npos)
      continue;
    // a comparison's flag (Fused) starts before the load as well as after it
    if (held && line.compare(0, 7, "  (let ") == 0 && line.size() > flag.size() &&
        line.compare(line.size() - flag.size(), flag.size(), flag) == 0) {
      run.keep(bol, eol);
      continue;
    }
    const std::string *call = starts(line, idx) ? &idx : starts(line, eq) ? &eq : nullptr;
    if (held && call != nullptr) {
      const std::string a(line.substr(call->size(), line.size() - call->size() - 2));  // (the line ends "))")
      const std::string held_line(text.substr(held_bol, held_eol - held_bol));
      const std::size_t sp = held_line.find(' ', load.size());
      const int ra = c.reg_index(a);
      if (ra >= 0 && c.reg_index(held_line.substr(load.size(), sp - load.size())) == ra + 1) {
        run.flush();
        out.append("  (eval (call void &\"").append(call == &idx ? "mrbbc_getidx_sym_i" : "mrbbc_eq_sym_i").append("\" ").append(a).append(held_line.substr(sp)).append("\n");
        held = false;
        continue;
      }
    }
    if (held) run.keep(held_bol, held_eol);
    held = false;
    if (starts(line, load)) {
      held = true;
      held_bol = bol;
      held_eol = eol;
    } else {
      run.keep(bol, eol);
    }
  }
  if (held) run.keep(held_bol, held_eol);
  run.flush();
  return out;
}

// LINE_ONCE: a function's body without the stores of its line register (lower_code's store of a call's line) that write the
// word the register already holds on every path. One forward pass over the IR's control flow: if/then/else, goto and label;
// a label with a goto after it (a loop's) and a call that runs a protected region, which writes the register, hold nothing.
std::string drop_same_lines(const std::string &body, const std::string &reg) {
  struct Line {
    bool dead = false;  // (after a goto: the paths that meet decide)
    std::string word;   // empty: not known
  };
  struct Branch {
    Line entry, then_end;
    std::size_t depth;
    bool open_else = false;
  };
  auto meet = [](const Line &a, const Line &b) { return a.dead ? b : b.dead ? a : a.word == b.word ? a : Line(); };
  auto quoted = [&](std::size_t at) { return body.substr(at, body.find(')', at) - at); };
  auto starts = [&](std::size_t at, const char *what) { return body.compare(at, std::strlen(what), what) == 0; };
  std::map<std::string, long> gotos;
  for (std::size_t at = body.find("(goto "); at != std::string::npos; at = body.find("(goto ", at + 1)) ++gotos[quoted(at + 6)];
  std::map<std::string, Line> arrive;
  Line now;
  std::vector<Branch> ifs;
  std::size_t depth = 0, copied = 0;
  std::string out;
  const std::string at_reg = " (ptr " + wty() + ") (offset " + reg + " 0))", store = "  (store " + wty() + " ";
  for (std::size_t i = 0; i < body.size(); ++i) {
    const char ch = body[i];
    if (ch == '"') {
      i = body.find('"', i + 1);  // (names only: the lowering puts no literal text in a function)
      if (i == std::string::npos) return body;
    } else if (ch == '(') {
      ++depth;
      if (starts(i, "(if ")) {
        ifs.push_back({now, Line(), depth});
      } else if (starts(i, "(else") && !ifs.empty()) {
        ifs.back().then_end = now;
        ifs.back().open_else = true;
        now = ifs.back().entry;
      } else if (starts(i, "(goto ")) {
        const std::string l = quoted(i + 6);
        const auto to = arrive.emplace(l, now);
        if (!to.second) to.first->second = meet(to.first->second, now);
        --gotos[l];
        now.dead = true;
      } else if (starts(i, "(return")) {
        now.dead = true;
      } else if (starts(i, "(label ")) {
        const std::string l = quoted(i + 7);
        if (gotos[l] > 0) now = Line();
        else if (const auto from = arrive.find(l); from != arrive.end()) now = meet(now, from->second);
        else if (now.dead) now = Line();
      } else if (starts(i, "(call ")) {
        const std::string line = body.substr(i, body.find('\n', i) - i);
        if (line.find("mrbbc_protect") != std::string::npos) now = Line();
      } else if (starts(i, "(let ")) {
        // `(let P (ptr W) (offset REG 0))` and, on the next line, `(store W P (const W WORD))`
        const std::size_t name = i + 5, sp = body.find(' ', name), eol = body.find('\n', i);
        if (eol != std::string::npos && body.compare(sp, eol - sp, at_reg) == 0) {
          const std::string head = store + body.substr(name, sp - name) + " (const ";
          const std::size_t next = eol + 1, next_end = body.find('\n', next);
          if (body.compare(next, head.size(), head) == 0 && next_end != std::string::npos) {
            const std::string word = body.substr(next, next_end - next).substr(head.size());
            if (!now.dead && now.word == word) {
              const std::size_t bol = body.rfind('\n', i) + 1;  // (npos + 1 is 0)
              if (body.find_first_not_of(' ', bol) == i) {
                out.append(body, copied, bol - copied);
                copied = next_end + 1;
              }
            }
            if (!now.dead) now.word = word;
            --depth;
            i = next_end;
            continue;
          }
          now = Line();
        }
      }
    } else if (ch == ')') {
      if (!ifs.empty() && ifs.back().depth == depth) {
        now = meet(now, ifs.back().open_else ? ifs.back().then_end : ifs.back().entry);
        ifs.pop_back();
      }
      --depth;
    }
  }
  out.append(body, copied, std::string::npos);
  return out;
}

std::string spec_farg_leave(const Ctx &c);
bool spec_bind(const Ctx &c);
std::string fast_entry_ir(Ctx &c, unsigned long req, const std::string &bail, bool counted = false);  // (FAST_ENTRY, below type_facts)
std::string root_frame(Ctx &c, unsigned frame_regs, const std::string &body, const std::string &region_data = "", bool errors = false, const std::string &saved_error = "rerr") {
  std::map<std::string, std::size_t> where;  // a slot's name, as the body names it ($"name"), and its offset in the frame
  std::size_t off = kV() * frame_regs;
  for (const auto &s : c.slots) {
    where["$\"" + s.first + "\""] = off;
    off += s.second;
  }
  IrText out;
  out.reserve(body.size() + body.size() / 8 + 1024);  // (the body with its slots' addresses, and the entry and exit code)
  // a multi_ret method takes the caller's request first, before anything can raise or call (and clears it)
  if (c.kind == Kind::Method && !c.mret.empty() && region_data.empty()) {
    out << "  (let " << c.mret << " long (call long &\"mrbbc_mret_take\"))\n";
  }
  if ((c.kind == Kind::Method || c.kind == Kind::Block) && !c.fret.empty() && region_data.empty()) {
    if (g_rt_direct) {
      const std::string rq = rt_sym("mrbbc_rt_fret_req");
      out << "  (let " << c.fret << " long (load long " << rq << "))\n  (store long " << rq << " (const long 0))\n";
    } else {
      out << "  (let " << c.fret << " long (call long &\"mrbbc_fret_take\"))\n";
    }
  }
  if (c.kind == Kind::Method && !c.sret.empty() && region_data.empty()) {
    out << "  (let " << c.sret << " (ptr unsigned_char) (call (ptr unsigned_char) &\"mrbbc_sret_take\"))\n";
  }
  // so does a method whose array parameters a caller may pass as values (vargs_body); the body copies them (emit_vargs_fill)
  if (c.kind == Kind::Method && !c.vmask.empty() && region_data.empty()) {
    out << "  (let " << c.vmask << " long (call long &\"mrbbc_vargs_take\"))\n";
  }
  // a method's frame that mrbbc_method_enter_bind binds (not ENTER_INLINE's) follows its record in the slot "gcf"
  // (gcf_frame_offset), so mrbbc_method_enter_bind4 finds it there and takes four arguments, none on the stack
  const std::size_t n_values = frame_regs + slot_values(c);
  const bool inline_enter = !c.enter_given.empty() && !errors && n_values < 512 && c.enter_shape < (1UL << 22) &&
                            word_layout() && g_enter_inline && ((c.enter_shape >> 6) & 0x3fffUL) == 0 &&
                            (c.enter_shape & 0x3fUL) < n_values && n_values <= kEnterInlineMax;
  // BLOCK_ENTER: a block's frame is entered and bound by one call too (mrbbc_block_enter_bind4)
  const bool block_bind = c.kind == Kind::Block && region_data.empty() && !c.enter_given.empty();
  c.frame_in_gcf = !c.heap && (c.kind == Kind::Method || block_bind) && region_data.empty() && !c.enter_given.empty() && !errors &&
                   n_values < 512 && c.enter_shape < (1UL << 22) && !inline_enter && !c.open_frame;
  // the frame's base: the stack frame, or a heap frame (c.heap) that the record keeps, which the body then names by base
  const std::string base = c.heap || c.frame_in_gcf ? c.fresh() : "$\"frame\"";
  if (c.frame_in_gcf) out << "  (let " << base << " (ptr unsigned_char) (offset $\"gcf\" " << gcf_frame_offset() << "))\n";
  if (c.heap) {
    out << "  (let " << base << " (ptr unsigned_char) (call (ptr unsigned_char) &\"" << (c.kind == Kind::Block ? "mrbbc_gc_enter_block" : "mrbbc_gc_enter_heap") << "\" $\"gcf\" (const long " << frame_regs + slot_values(c) << ")))\n";
    if (errors) {
      out << "  (eval (call void &\"mrbbc_error_roots\" $\"gcf\" $\"rerr\" $\"" << saved_error << "\"))\n";
    }
    if (c.kind == Kind::Method && region_data.empty()) {
      out << "  (eval (call void &\"mrbbc_method_frame\" $\"gcf\"))\n";
    }
  } else if (c.kind == Kind::Method && region_data.empty()) {
    const std::size_t n = frame_regs + slot_values(c);
    // the frame's size and the bind's shape in one word (mrbbc_method_enter_bind): 22 bits of shape, 9 of size, so the word
    // is a positive 32-bit long
    const unsigned long req = c.enter_shape & 0x3fUL;
    if (inline_enter) {
      // ENTER_INLINE: mrbbc_method_enter_bind's common case in place, the frame's size known here. In a word layout nil
      // is one word (word_of_tag), so after self and the arguments each register is one store; mrbbc_frame_link registers the
      // frame. Any other call (another count, keywords) takes mrbbc_method_enter_bind, which binds it in full.
      const std::string w = wty();
      const std::string ok = c.fresh();
      out << "  (let " << c.enter_given << " long (const long 0))\n";
      if (spec_bind(c)) {
        // FAST_ENTRY in an entry specialized by its arguments' types, when none is a Float (which its callers may pass
        // unboxed: the vector's word is then no value). Its calls give the count: no test of it.
        bool floats = false;
        for (const auto &e : c.sh.spec.seed) floats = floats || e.second == kTyFlt;
        if (!floats && c.mret.empty() && c.sret.empty() && c.vmask.empty() && !c.heap) {
          const std::string bail = "\"fe" + c.fresh().substr(1) + "\"";
          const std::string fast = fast_entry_ir(c, req, bail, true);
          if (!fast.empty()) out << fast << "  (label " << bail << ")\n";
        }
        out << "  (let " << ok << " bool (const bool 1))\n";  // (an entry's calls give the count, no keywords)
      } else {
      // FAST_ENTRY: the body on the argument words, for a method with no request to take but that for an unboxed Float (taken
      // above: the fast code returns words, which is the body's answer for a value that is no Float local)
      if (c.mret.empty() && c.sret.empty() && c.vmask.empty() && !c.heap) {
        const std::string bail = "\"fe" + c.fresh().substr(1) + "\"";
        const std::string fast = fast_entry_ir(c, req, bail);
        if (!fast.empty()) out << fast << "  (label " << bail << ")\n";
      }
      out << "  (let " << ok << " bool (eq long %5 (const long " << (req << 2) << ")))\n";
      }
      out << "  (if " << ok << " (then\n";
      for (unsigned long i = 0; i < n; ++i) {
        const std::string dp = c.fresh();
        out << "    (let " << dp << " (ptr " << w << ") (offset $\"frame\" " << i * g_value_bytes << "))\n";
        if (i <= req) {
          const std::string sp = c.fresh(), v = c.fresh();
          out << "    (let " << sp << " (ptr " << w << ") (offset %1 " << i * g_value_bytes << "))\n";
          out << "    (let " << v << " " << w << " (load " << w << " " << sp << "))\n";
          if (g_rc_counts && g_value_bytes != 16) out << "    (eval (call void &\"mrbbc_rc_inc_word\" " << v << "))\n";
          out << "    (store " << w << " " << dp << " " << v << ")\n";
        } else {
          out << "    (store " << w << " " << dp << " " << wconst(word_of_tag(kTagNil)) << ")\n";
        }
      }
      if (g_rt_direct) {
        out << frame_link_ir(c, n);
      } else {
        out << "    (eval (call void &\"mrbbc_frame_link\" $\"gcf\" $\"frame\" (const long " << n << ")))\n";
      }
      const std::string full = c.fresh();
      out << "  ) (else\n";
      out << "    (let " << full << " long (call long &\"mrbbc_method_enter_bind\" $\"gcf\" $\"frame\" %1 %3 %4 (const long "
          << (c.enter_shape | (static_cast<unsigned long>(n) << 22)) << ")))\n";
      out << "    (set " << c.enter_given << " " << full << ")))\n";
    } else if (c.frame_in_gcf) {
      out << "  (let " << c.enter_given << " long (call long &\"mrbbc_method_enter_bind4\" $\"gcf\" %1 %5 (const long "
          << (c.enter_shape | (static_cast<unsigned long>(n) << 22)) << ")))\n";
    } else {
      out << "  (eval (call void &\"mrbbc_method_enter\" $\"gcf\" $\"frame\" (const long " << n << ") %1))\n";
      if (errors) {
        out << "  (eval (call void &\"mrbbc_error_roots\" $\"gcf\" $\"rerr\" $\"" << saved_error << "\"))\n";
      }
      if (!c.enter_given.empty()) {
        const std::string r1 = c.fresh();
        const std::string w = wty();
        out << "  (let " << r1 << " (ptr unsigned_char) (offset $\"frame\" " << kV() << "))\n";
        if (g_enter_inline && word_layout() && !g_rc_counts && !g_rc_heap && ((c.enter_shape >> 6) & 0x3fffUL) == 0 && req <= 8) {
          // BIND_INLINE: mrbbc_bind's two first cases in place, for a body whose frame mrbbc_method_enter makes (one with
          // a rescue or an ensure): only required parameters and no keywords given. As many arguments are copied; a body
          // of no parameters takes any count. Any other call is the runtime's.
          const std::string ok = c.fresh(), full = c.fresh();
          out << "  (let " << c.enter_given << " long (const long 0))\n";
          if (req != 0) {
            // (one test: the keyword flag and the count's difference are both zero)
            const std::string diff = c.fresh(), any = c.fresh();
            out << "  (let " << diff << " long (wsub long %3 (const long " << req << ")))\n"
                << "  (let " << any << " long (or long %4 " << diff << "))\n"
                << "  (let " << ok << " bool (eq long " << any << " (const long 0)))\n";
          } else {
            out << "  (let " << ok << " bool (eq long %4 (const long 0)))\n";
          }
          out << "  (if " << ok << " (then\n";
          for (unsigned long i = 1; i <= req; ++i) {
            const std::string sp = c.fresh(), v = c.fresh(), dp = c.fresh();
            out << "    (let " << sp << " (ptr " << w << ") (offset %1 " << i * g_value_bytes << "))\n"
                << "    (let " << v << " " << w << " (load " << w << " " << sp << "))\n"
                << "    (let " << dp << " (ptr " << w << ") (offset $\"frame\" " << i * g_value_bytes << "))\n"
                << "    (store " << w << " " << dp << " " << v << ")\n";
          }
          out << "  ) (else\n"
              << "    (let " << full << " long (call long &\"mrbbc_bind\" " << r1 << " %1 %3 %4 (const long " << c.enter_shape
              << ")))\n"
              << "    (set " << c.enter_given << " " << full << ")))\n";
        } else {
          out << "  (let " << c.enter_given << " long (call long &\"mrbbc_bind\" " << r1 << " %1 %3 %4 (const long "
              << c.enter_shape << ")))\n";
        }
      }
    }
  } else if (block_bind && c.frame_in_gcf) {
    out << "  (let " << c.enter_given << " long (call long &\"mrbbc_block_enter_bind4\" $\"gcf\" %1 %2 (const long "
        << (c.enter_shape | (static_cast<unsigned long>(n_values) << 22)) << ")))\n";
  } else if (g_enter_inline && g_rt_direct && word_layout() && region_data.empty() && frame_regs + slot_values(c) <= kEnterInlineMax) {
    // mrbbc_gc_enter in place, as ENTER_INLINE does a method's: a block runs it at every yield. Each register is one store
    // of nil's word, then the record.
    const std::size_t n = frame_regs + slot_values(c);
    for (std::size_t i = 0; i < n; ++i) {
      const std::string dp = c.fresh();
      out << "  (let " << dp << " (ptr " << wty() << ") (offset $\"frame\" " << i * g_value_bytes << "))\n";
      out << "  (store " << wty() << " " << dp << " " << wconst(word_of_tag(kTagNil)) << ")\n";
    }
    out << frame_link_ir(c, n, false);
    if (errors) {
      out << "  (eval (call void &\"mrbbc_error_roots\" $\"gcf\" $\"rerr\" $\"" << saved_error << "\"))\n";
    }
  } else {
    out << "  (eval (call void &\"mrbbc_gc_enter\" $\"gcf\" $\"frame\" (const long " << frame_regs + slot_values(c) << ")))\n";
    if (errors) {
      out << "  (eval (call void &\"mrbbc_error_roots\" $\"gcf\" $\"rerr\" $\"" << saved_error << "\"))\n";
    }
  }
  if (c.open_frame && region_data.empty() && !c.heap) out << "  (eval (call void &\"mrbbc_gc_tail\" $\"gcf\"))\n";
  if (g_source_positions && region_data.empty()) {
    // the module's file names, NUL-separated, and the function's line register (mrbrt.h, MrbbcGCFrame's pos_file and
    // pos_line), for mrbbc_source_positions; a region's record keeps them NULL, as the runtime set them. A call's store
    // says which file (the SEND case).
    const bool files = c.sh.dbg_filenames != nullptr && !c.sh.dbg_filenames->empty();
    if (files && mrb::dbg_line(c.irep, 0, nullptr) >= 0) {
      if (c.sh.position_names.empty()) {  // (one string for every function, long in a large program)
        std::string file;
        for (const std::string &f : *c.sh.dbg_filenames) file += f + std::string(1, '\0');
        // an empty name ends the files; the frame labels follow (Shared::bt_labels)
        file += std::string(1, '\0');
        for (const std::string &l : c.sh.bt_labels) file += l + std::string(1, '\0');
        c.sh.position_names = symbol_data(c.sh, file);
      }
      const std::string pf = c.fresh(), pl = c.fresh(), lr = c.fresh();
      out << "  (let " << pf << " (ptr (ptr unsigned_char)) (offset $\"gcf\" " << gc_pos_word() * g_pointer_bytes << "))\n";
      out << "  (store (ptr unsigned_char) " << pf << " @\"" << c.sh.position_names << "\")\n";
      out << "  (let " << lr << " (ptr unsigned_char) (offset " << base << " " << kV() * (frame_regs - 1) << "))\n";
      out << "  (let " << pl << " (ptr (ptr unsigned_char)) (offset $\"gcf\" " << (gc_pos_word() + 1) * g_pointer_bytes << "))\n";
      out << "  (store (ptr unsigned_char) " << pl << " " << lr << ")\n";
    }
  }
  // (rc_overwrites; the slots after the registers hold counted values too: the argument vectors and temporaries)
  if (g_rc_counts && g_value_bytes != 16) out << "  (rc_body " << base << " " << kV() * (frame_regs + slot_values(c)) << ")\n";
  std::string code = g_sym_ids && !g_rc_counts ? fuse_symbol_operands(c, body) : body;
  if (g_source_positions && word_layout() && !g_rc_counts) code = drop_same_lines(code, c.reg(c.nregs - 1));
  const std::string ret = "(return)", leave = "(goto \"gc_leave\")", bind_mark = std::string("  ") + kBlockBindMark;
  // Only a line that names a slot (or the frame), returns, or is the block's bind mark changes: the text between two of
  // those is written as one piece, and they are found by a search of the text, not line by line.
  const std::string_view text(code);
  constexpr std::size_t none = std::string_view::npos;
  const std::boyer_moore_horspool_searcher<const char *> find_ret(ret.data(), ret.data() + ret.size()),
      find_mark(bind_mark.data(), bind_mark.data() + bind_mark.size());
  auto found = [&](const char *hit) { return hit == text.data() + text.size() ? none : static_cast<std::size_t>(hit - text.data()); };
  // the first of each at or after a place
  auto slot_from = [&](std::size_t from) { return text.find("$\"", from); };
  auto ret_from = [&](std::size_t from) { return found(std::search(text.data() + from, text.data() + text.size(), find_ret)); };
  auto mark_from = [&](std::size_t from) {  // (a whole line)
    if (!block_bind) return none;
    for (std::size_t at = from; (at = found(std::search(text.data() + at, text.data() + text.size(), find_mark))) != none; ++at) {
      const std::size_t end = at + bind_mark.size();
      if ((at == 0 || text[at - 1] == '\n') && (end == text.size() || text[end] == '\n')) return at;
    }
    return none;
  };
  std::size_t next_slot = slot_from(0), next_ret = ret_from(0), next_mark = mark_from(0);
  std::size_t kept = 0;  // the text from there to the line read is not written yet
  for (;;) {
    const std::size_t hit = std::min({next_slot, next_ret, next_mark});
    if (hit == none) break;
    const std::size_t bol = text.rfind('\n', hit) + 1, eol = line_end(text, hit);  // (npos + 1 is 0)
    const std::size_t next = eol < text.size() ? eol + 1 : eol;
    if (next_slot < next) next_slot = slot_from(next);
    if (next_ret < next) next_ret = ret_from(next);
    if (next_mark < next) next_mark = mark_from(next);
    out.write(text.data() + kept, static_cast<std::streamsize>(bol - kept));
    kept = next;
    const std::string_view as_is = text.substr(bol, eol - bol);
    std::string line(as_is);
    if (block_bind && line == bind_mark) {
      if (c.frame_in_gcf) continue;  // (bound at the entry)
      out << "  (copy " << vsize() << " " << c.reg(0) << " %1)\n  (let " << c.enter_given << " long (call long &\"mrbbc_bind\" " << c.reg(1)
          << " %1 %2 (const long 0) (const long " << c.enter_shape << ")))\n";
      continue;
    }
    // a heap frame (or a frame in the slot "gcf") is named by base in every line of the body
    if (c.heap || c.frame_in_gcf) {
      for (std::size_t at = line.find("$\"frame\""); at != std::string::npos; at = line.find("$\"frame\"", at + base.size())) {
        line.replace(at, 8, base);
      }
    }
    // each use of a slot gets its address just before the line (a register per use keeps no pointer live across the body)
    for (std::size_t at = line.find("$\""); at != std::string::npos; at = line.find("$\"", at + 1)) {
      const std::size_t end = line.find('"', at + 2);
      if (end == std::string::npos) break;
      auto it = where.find(line.substr(at, end + 1 - at));
      if (it == where.end()) continue;
      const std::string r = c.fresh();
      out << "  (let " << r << " (ptr unsigned_char) (offset " << base << " " << it->second << "))\n";
      line.replace(at, it->first.size(), r);
    }
    for (std::size_t at = line.find(ret); at != std::string::npos; at = line.find(ret, at + leave.size())) {
      line.replace(at, ret.size(), leave);
    }
    out << line << "\n";
  }
  if (kept < text.size()) {
    out.write(text.data() + kept, static_cast<std::streamsize>(text.size() - kept));
    if (text.back() != '\n') out << "\n";  // (the last line, with no newline)
  }
  out << "  (label \"gc_leave\")\n";
  if (region_data.empty()) {
    std::string leave_fargs = spec_farg_leave(c);  // (Float arguments passed unboxed)
    if (c.frame_in_gcf) {
      for (std::size_t at = leave_fargs.find("$\"frame\""); at != std::string::npos; at = leave_fargs.find("$\"frame\"", at + base.size()))
        leave_fargs.replace(at, 8, base);
    }
    out << leave_fargs;
    // FRAME_REUSE: a heap frame that no closure took (the BLOCKs it ran were records, or it ran none) goes back to the
    // runtime for the next heap frame of its size (mrbbc_frame_done), instead of waiting for a collection
    if (c.heap && g_frame_reuse) out << "  (eval (call void &\"mrbbc_frame_done\" $\"gcf\"))\n";
  }
  if (!region_data.empty()) {
    {
      // Hold pending exits before mrbbc_protect restores its caller's unwind state.
      // Words 72 and 80 point to the rooted value and home slots (see emit_protect).
      const std::string pv = c.fresh(), pval = c.fresh(), ph = c.fresh(), phome = c.fresh();
      out << "  (let " << pv << " (ptr (ptr unsigned_char)) (offset " << region_data << " 72))\n"
          << "  (let " << pval << " (ptr unsigned_char) (load (ptr unsigned_char) " << pv << "))\n"
          << "  (let " << ph << " (ptr (ptr unsigned_char)) (offset " << region_data << " 80))\n"
          << "  (let " << phome << " (ptr unsigned_char) (load (ptr unsigned_char) " << ph << "))\n"
          << "  (eval (call void &\"mrbbc_unwind_hold\" " << region_data << " " << pval << " " << phome << "))\n";
    }
    // A protected region returns to mrbbc_protect with status 1 unless it set another (a jump out sets its exit, the end of
    // the region sets -1, and a return leaves 0): the outer function dispatches on it.
    const std::string sp = c.fresh(), s = c.fresh(), z = c.fresh();
    out << "  (let " << sp << " (ptr unsigned_char) (offset " << region_data << " 0))\n"
        << "  (let " << s << " long (load long " << sp << "))\n  (let " << z << " bool (eq long " << s << " (const long 0)))\n"
        << "  (if " << z << " (then (store long " << sp << " (const long 1))))\n";
  }
  if (g_rc_counts && g_value_bytes != 16) {
    // the frame's counts released (mrbbc_rc_leave): a heap frame keeps its locals, which the closures that keep it read
    const unsigned keep = c.heap ? std::min<unsigned>(c.irep.nlocals, frame_regs) : 0;
    out << "  (eval (call void &\"mrbbc_rc_leave\" $\"gcf\" (const long " << keep << ")))\n";
  }
  const bool flag = c.kind == Kind::Method && region_data.empty();  // (kMethodFlag)
  if (region_data.empty() && leave_takes_unwind(c)) {
    const std::string u = c.fresh();
    out << "  (let " << u << " int (call int &\"mrbbc_gc_leave_take\" $\"gcf\" %0))\n  (return" << (flag ? " " + u : "") << ")\n";
    return out.take();
  }
  if (flag && !g_rt_direct && !c.open_frame) {
    const std::string u = c.fresh();
    out << "  (let " << u << " int (call int &\"mrbbc_gc_leave_u\" $\"gcf\"))\n  (return " << u << ")\n";
    return out.take();
  }
  if (g_rt_direct && !c.open_frame) {
    out << frame_unlink_ir(c);
  } else {
    out << "  (eval (call void &\"" << (c.open_frame ? "mrbbc_gc_leave_open" : "mrbbc_gc_leave") << "\" $\"gcf\"))\n";
  }
  if (flag && g_rt_direct) {
    // (mrbbc_unwinding's flag, read in place, as emit_unwind_check does)
    const std::string u = c.fresh();
    out << "  (let " << u << " int (load int @\"mrbbc_rt_unwind_pending\"))\n  (return " << u << ")\n";
    return out.take();
  }
  if (flag) {
    const std::string u = c.fresh();
    out << "  (let " << u << " int (call int &\"mrbbc_unwinding\"))\n  (return " << u << ")\n";
    return out.take();
  }
  out << "  (return)\n";
  return out.take();
}

// A method, the main program or a block whose catch table is one `rescue` (type 0) or `ensure` (type 1) handler is lowered
// with a protected region (lower_irep); several handlers are nested mode's (nested_regions) or mixed mode's (split_catches).
// A class body takes a rescue (`defined?(Const)` is one: a GETCONST whose NameError gives nil) but not an ensure.
bool rescue_region(const mrb::Irep &irep, Kind kind) {
  if (kind == Kind::Class) return irep.catches.size() == 1 && irep.catches[0].type == 0;
  return (kind == Kind::Method || kind == Kind::Main || kind == Kind::Block) && irep.catches.size() == 1 &&
         (irep.catches[0].type == 0 || irep.catches[0].type == 1);
}
// Several rescue catches (type 0) of a method or the main program, each a protected region (lower_irep). Their ranges are nested
// or disjoint with distinct starts, and each handler is at or after its body's end. A region nested in another is protected by
// the outer region's own function (nested mode).
// Two or more ensures (type 1) of a method, the main program or a block are nested mode's too (several_ensures): each ensure is a
// region whose handler is its clause, [its target, the RAISEIF that ends the clause], in the region's parent.
bool several_ensures(const mrb::Irep &irep, Kind kind) {
  if (!(kind == Kind::Method || kind == Kind::Main || kind == Kind::Block)) return false;
  return std::count_if(irep.catches.begin(), irep.catches.end(), [](const mrb::Catch &h) { return h.type == 1; }) >= 2;
}
bool nested_regions(const mrb::Irep &irep, Kind kind) {
  if (!((kind == Kind::Method || kind == Kind::Main || kind == Kind::Block || kind == Kind::Class) && irep.catches.size() >= 2)) {
    return false;
  }
  const bool ensures = several_ensures(irep, kind);
  for (const mrb::Catch &h : irep.catches) {
    if (h.type == 1 && ensures) {
      if (h.begin >= h.end || h.target != h.end) return false;
      continue;
    }
    if (h.type != 0 || h.begin >= h.end || h.target < h.end) return false;
  }
  for (const mrb::Catch &a : irep.catches) {
    for (const mrb::Catch &b : irep.catches) {
      if (&a == &b) continue;
      const bool disjoint = a.end <= b.begin || b.end <= a.begin;
      const bool nested = (b.begin <= a.begin && a.end <= b.end) || (a.begin <= b.begin && b.end <= a.end);
      if (!disjoint && !nested) return false;
    }
  }
  return true;
}
// The region's handler is an ensure clause (type 1): it runs on every exit of the body and re-raises the body's error.
bool ensure_region(const mrb::Irep &irep, Kind kind) {
  return rescue_region(irep, kind) && irep.catches[0].type == 1;
}
// An ensure with rescues: one ensure catch (type 1) of a method, the main program or a block (base[0]), the rescue that shares
// its first pc if there is one (base[1]: a rescue inside an ensure, `begin body; rescue; h; ensure; e; end`, whose shape
// rescue_ensure_shape checks), and the other rescue catches (extra), which lower_irep lowers as nested mode's regions inside
// the regions of the ensure or in the function's code (mixed mode). False for any other catch table.
bool split_catches(const mrb::Irep &irep, Kind kind, std::vector<mrb::Catch> &base, std::vector<mrb::Catch> &extra) {
  base.clear();
  extra.clear();
  if (!(kind == Kind::Method || kind == Kind::Main || kind == Kind::Block) || irep.catches.size() < 2) return false;
  const mrb::Catch *e = nullptr, *r = nullptr;
  for (const mrb::Catch &h : irep.catches) {
    if (h.type == 1) {
      if (e != nullptr) return false;
      e = &h;
    } else if (h.type != 0) {
      return false;
    }
  }
  if (e == nullptr) return false;
  for (const mrb::Catch &h : irep.catches) {
    if (h.type == 0 && h.begin == e->begin && h.end <= e->end && (r == nullptr || h.end > r->end)) r = &h;
  }
  base.push_back(*e);
  if (r != nullptr) base.push_back(*r);
  for (const mrb::Catch &h : irep.catches) {
    if (&h != e && &h != r) extra.push_back(h);
  }
  return true;
}

// The pcs of a rescue inside an ensure, as lower_irep lowers them.
struct RescueEnsure {
  std::size_t rb = 0, re = 0, rt = 0;  // the body [rb, re) (its normal exit is the jump at re) and the rescue clause at rt
  std::size_t ens = 0;                 // the ensure clause
  std::size_t rb2 = 0, re2 = 0;        // the rescue clause's region [rb2, re2): its class tests and bodies
  std::size_t nomatch = 0;             // the clause's RAISEIF, where an unmatched error goes
  std::size_t els = 0;                 // an else clause [els, ens) after the RAISEIF (0: none), which the body's exit jumps to
};

// Checks that a rescue inside an ensure has the shape lower_irep lowers, and fills in its pcs. The body [rb, re) is followed by
// one JMP to the ensure clause (or to the else clause). The rescue clause at rt starts with EXCEPT; its region [rt + 2, j) holds
// the class tests and the bodies, and j is the JMP to the ensure clause that ends the clause, right before the clause's one
// RAISEIF (nomatch), after which an else clause may come. Any other shape (code between the body and the rescue clause, a
// clause that ends otherwise) returns the reason it is refused, and "" when it is lowered.
// The handlers of further rescues (mixed mode) are not the clause's: `other` says whether a pc is in one of them.
std::string rescue_ensure_shape(const std::vector<mrb::Catch> &base, const std::vector<mrb::Insn> &insns,
                                const std::set<std::size_t> &starts, const std::function<bool(std::size_t)> &other,
                                RescueEnsure &out) {
  const mrb::Catch *rc = nullptr, *ec = nullptr;
  for (const mrb::Catch &h : base) (h.type == 0 ? rc : ec) = &h;
  if (rc == nullptr || ec == nullptr) return "a rescue inside an ensure needs one rescue and one ensure catch";
  out.rb = rc->begin;
  out.re = rc->end;
  out.rt = rc->target;
  out.ens = ec->target;
  if (ec->begin != rc->begin || ec->end != ec->target) {
    return "a rescue inside an ensure whose ensure does not cover the body from its first pc is not lowered yet";
  }
  if (!(out.rb > 0 && out.rb < out.re && out.re < out.rt && out.rt < out.ens) || !starts.count(out.rb) ||
      !starts.count(out.re) || !starts.count(out.rt) || !starts.count(out.ens)) {
    return "a rescue inside an ensure whose clauses are not in order is not lowered yet";
  }
  auto at = [&](std::size_t pc) -> const mrb::Insn * {
    for (const mrb::Insn &in : insns) {
      if (in.pc == pc) return &in;
    }
    return nullptr;
  };
  const mrb::Insn *ex = at(out.rt);
  if (ex == nullptr || ex->op != mrb::OP_EXCEPT) return "a rescue clause that does not start with EXCEPT is not lowered yet";
  out.rb2 = out.rt + ex->len;
  int raises = 0, excepts = 0;
  for (const mrb::Insn &in : insns) {
    if (in.pc < out.rt || in.pc >= out.ens || other(in.pc)) continue;
    if (in.op == mrb::OP_RAISEIF) {
      ++raises;
      out.nomatch = in.pc;
    }
    if (in.op == mrb::OP_EXCEPT) ++excepts;
  }
  if (raises != 1 || excepts != 1) return "a rescue clause with more than one handler is not lowered yet";
  const mrb::Insn *raise_in = at(out.nomatch);
  if (raise_in == nullptr || out.nomatch + raise_in->len > out.ens) {
    return "a rescue clause whose unmatched error is not re-raised right before its ensure clause is not lowered yet";
  }
  // an else clause is the code between the RAISEIF and the ensure clause: the body's exit jumps to it, and it falls into the
  // ensure clause
  if (out.nomatch + raise_in->len != out.ens) out.els = out.nomatch + raise_in->len;
  const mrb::Insn *gap = at(out.re);
  if (gap == nullptr || gap->op != mrb::OP_JMP || jump_target(*gap, s16(gap->args[0])) != (out.els != 0 ? out.els : out.ens) ||
      gap->pc + gap->len != out.rt) {
    return "a rescue inside an ensure whose body does not end in one jump to its ensure clause or its else clause (code between "
           "the body and the rescue clause) is not lowered yet";
  }
  if (out.els != 0) {
    for (const mrb::Insn &in : insns) {
      if (in.pc >= out.els && in.pc < out.ens && !other(in.pc) &&
          (in.op == mrb::OP_EXCEPT || in.op == mrb::OP_RAISEIF || in.op == mrb::OP_RESCUE)) {
        return "an else clause with a handler of its own in a rescue inside an ensure is not lowered yet";
      }
    }
  }
  const mrb::Insn *end_jump = nullptr;
  for (const mrb::Insn &in : insns) {
    if (in.pc + in.len == out.nomatch) end_jump = &in;
  }
  if (end_jump == nullptr || end_jump->op != mrb::OP_JMP || jump_target(*end_jump, s16(end_jump->args[0])) != out.ens ||
      end_jump->pc <= out.rb2) {
    return "a rescue clause that does not end in a jump to its ensure clause is not lowered yet";
  }
  out.re2 = end_jump->pc;
  return "";
}

// A protected region of an irep (lower_irep): its instructions [begin, end) are the function `fn` (the code is ctx), which
// mrbbc_protect runs; a raise in it goes to the pc `fail`. `exits` are the targets outside it that its instructions jump to
// (pcs, or the iseq end), and `dispatch` is the label after the protect call that reads the region's status.
struct Region {
  std::size_t begin = 0, end = 0, fail = 0;
  std::string fn, dispatch;
  std::set<std::size_t> exits;
  std::unique_ptr<Ctx> ctx;
  // nested mode (nested_regions): the record slot of this region's protect call (in its parent's function), the local that
  // holds the shared error record in its own function, its parent region (nullptr: the function), and its depth
  std::string rec, errp;
  Region *parent = nullptr;
  std::size_t depth = 0;
  // an ensure of several_ensures: its clause starts with EXCEPT R(ereg) at fail and ends with the RAISEIF at eraise; esave is the
  // record of its body's error and eexc the root of its exception (both in its parent's function), and the clause's exit check
  // (emit_ensure_resume) is at the labels "eq<tag>" (the check) and "ec<tag>" (the code after the RAISEIF)
  bool ens = false;
  std::size_t eraise = 0, elen = 0;
  unsigned ereg = 0;
  std::string tag;
};

// Whether region `inner` is inside region `outer` (strictly): outer is an ancestor of inner.
bool region_inside(const Region *inner, const Region *outer) {
  for (const Region *p = inner->parent; p != nullptr; p = p->parent) {
    if (p == outer) return true;
  }
  return false;
}

bool lambda_is_strict(const mrb::Irep &body);

// Whether a block is the literal block of Kernel#lambda (`lambda { }` in a program that defines no lambda of its own): a
// lambda, though it is made as a block (its arity: mrbbc_lambda_arity at the call).
bool kernel_lambda_body(const Shared &sh, const mrb::Irep *b) {
  const auto lit = sh.literal_block_of.find(b);
  return lit != sh.literal_block_of.end() && lit->second == "lambda" && sh.defined.count("lambda") == 0;
}

// Whether a body makes a closure that keeps its frame: a block, or a lambda that is not strict (lambda_is_strict).
bool makes_frame_closure(const mrb::Irep &irep) {
  for (const mrb::Insn &in : decode_lowered(irep)) {
    if (in.op == mrb::OP_BLOCK) return true;
    if (in.op == mrb::OP_LAMBDA && !lambda_is_strict(child_at(irep, in.args[1], in.pc))) return true;
  }
  return false;
}

// OWN_MATCH: CRuby's $~ belongs to a method and its blocks; the runtime has one last match for the program. A method that reads
// it ($~, $1, $&, Regexp.last_match, in its body or a block of it) keeps its own over the calls it makes, in a register past
// the others: a call of a name that is not one of the core methods that match takes the last match into the register
// (mrbbc_match_hold), and the next instruction that matches or reads it, or a block's end, puts it back (mrbbc_match_unhold),
// so no callee's match reaches the reader. mrbbc_match_unhold also tells a sub, gsub or scan without a block to set the last
// match, which costs a copy of the subject and is not done where nobody can read it.
constexpr int kMatchReads = 1, kMatchSets = 2;
// a core method that sets its caller's last match (a Regexp argument, or a grep's or a case's ===)
bool match_setter(const std::string &name) {
  static const std::set<std::string> names = {"=~", "!~", "match", "===", "__case_eqq", "sub", "sub!", "gsub", "gsub!", "scan",
      "[]", "[]=", "slice", "slice!", "index", "rindex", "byteindex", "byterindex", "partition", "rpartition", "start_with?",
      "grep", "grep_v", "all?", "any?", "none?", "one?", "slice_before", "slice_after", "slice_when", "chunk_while", "send",
      "__send__", "public_send"};
  return names.count(name) != 0;
}
int match_insn(const mrb::Irep &irep, const mrb::Insn &in) {
  switch (in.op) {
    case mrb::OP_GETSV: case mrb::OP_GETGV: {
      const std::string &name = sym_at(irep, in.args.at(1), in.pc);
      return name == "$~" || name == "$&" || name == "$`" || name == "$'" || name == "$+" || numbered_group(name) != -10 ? kMatchReads : 0;
    }
    case mrb::OP_GETIDX: case mrb::OP_GETIDX0: case mrb::OP_SETIDX:
      return kMatchSets;
    case mrb::OP_SEND: case mrb::OP_SEND0: case mrb::OP_SENDB: case mrb::OP_SSEND: case mrb::OP_SSEND0: case mrb::OP_SSENDB: {
      const std::string &name = sym_at(irep, in.args.at(1), in.pc);
      return name == "last_match" ? kMatchReads : match_setter(name) ? kMatchSets : 0;
    }
    default:
      return 0;
  }
}
int match_uses(Shared &sh, const mrb::Irep &irep) {
  if (const auto it = sh.match_uses.find(&irep); it != sh.match_uses.end()) return it->second;
  int uses = 0;
  for (const mrb::Insn &in : decode_lowered(irep)) {
    uses |= in.op == mrb::OP_BLOCK || in.op == mrb::OP_LAMBDA ? match_uses(sh, child_at(irep, in.args[1], in.pc)) : match_insn(irep, in);
  }
  return sh.match_uses[&irep] = uses;
}
// The instructions of a body before which its last match is taken away (1) or put back (2); empty when its method (the
// body whose block it is, at any depth) and the method's blocks read none.
std::map<std::size_t, int> match_plan(Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, bool block) {
  std::map<std::size_t, int> plan;
  const mrb::Irep *top = &irep;
  while (sh.block_ids.count(top) != 0 && sh.creator.count(top) != 0) top = sh.creator.at(top);
  if ((match_uses(sh, *top) & kMatchReads) == 0) return plan;
  std::vector<int> uses(insns.size(), 0);
  // a body without a loop needs nothing before its first match and after its last read
  std::size_t first = insns.size(), last = 0;
  bool loop = block || !irep.catches.empty();
  for (std::size_t i = 0; i < insns.size(); ++i) {
    const mrb::Insn &in = insns[i];
    uses[i] = match_insn(irep, in);
    // a literal block matches and reads for its method
    if ((in.op == mrb::OP_SENDB || in.op == mrb::OP_SSENDB || in.op == mrb::OP_SUPER) && i > 0 &&
        (insns[i - 1].op == mrb::OP_BLOCK || insns[i - 1].op == mrb::OP_LAMBDA)) {
      uses[i] |= match_uses(sh, child_at(irep, insns[i - 1].args[1], insns[i - 1].pc));
    }
    if ((uses[i] & kMatchSets) != 0 && first == insns.size()) first = i;
    if ((uses[i] & kMatchReads) != 0) last = i;
    if (is_jump_op(in.op) && jump_target(in, s16(in.args.at(cond_jump(in.op) ? 1 : 0))) <= in.pc) loop = true;
  }
  if (loop) first = 0, last = insns.size();
  for (std::size_t i = first; i < insns.size() && i <= last; ++i) {
    const int op = insns[i].op;
    const bool call = op == mrb::OP_SEND || op == mrb::OP_SEND0 || op == mrb::OP_SENDB || op == mrb::OP_SSEND || op == mrb::OP_SSEND0 ||
                      op == mrb::OP_SSENDB || op == mrb::OP_SUPER || op == mrb::OP_CALL || op == mrb::OP_BLKCALL;
    // (a block's reads need the match as its method left it, which the call's hold leaves in place)
    const bool reads = (uses[i] & kMatchReads) != 0 && (!call || match_insn(irep, insns[i]) != 0);
    if (reads || (uses[i] & kMatchSets) != 0) plan[insns[i].pc] = 2;
    else if (call) plan[insns[i].pc] = 1;
    else if (block && ends_op(op)) plan[insns[i].pc] = 2;
  }
  return plan;
}

// Whether a lambda body can be a strict closure (mrbbc_lambda): it reads or writes no local, block or RETURN_BLK of its creator,
// has no catch table, and takes only required and optional parameters.
bool lambda_is_strict(const mrb::Irep &body) {
  if (subtree_has(body, [](const mrb::Insn &i) { return i.op == mrb::OP_GETUPVAR || i.op == mrb::OP_SETUPVAR ||
                                                     i.op == mrb::OP_BLKPUSH; })) {
    return false;
  }
  if (!body.catches.empty()) return false;
  Params lp;
  if (!body_params(body, lp) || lp.kd != 0 || lp.kdict || lp.noblock || lp.blk) return false;
  for (const mrb::Irep &child : body.reps) {
    if (subtree_has(child, [](const mrb::Insn &i) { return i.op == mrb::OP_RETURN_BLK; })) return false;
  }
  return true;
}

// Builtin iterators as loops in the caller (iter_inline). `recv.each { |x| }`, `map`/`collect`, `each_with_index`, `each_index`,
// `select`/`filter`, `reject`, `inject`/`reduce` (with or without an initial value), `sum`, `count`, `any?`, `all?`,
// `each_with_object(obj)`, `each_pair`, `each_key`, `each_value`, `n.times`, `upto(m)`, `downto(m)` and `step(m[, by])` of a
// name the program does not define (the closed world of the builtins lower_send already takes) run the block with no
// closure and no yield: a loop in the caller steps the receiver (mrbbc_it_begin, mrbbc_it_next, in a slot of the frame) and
// calls the block's function mrb_bN directly with the frames a closure would give it. The BLOCK right before the call is
// emitted only on the other path: when the receiver is not the builtin's (a Set, a Lazy, a String, an Array of an
// Enumerator's several values ...; mrbbc_it_begin says so at run time) the closure is made and lower_send's call runs, as
// before. each takes an Array, a Hash (its pairs) and a Range of Integers; the other Array methods take an Array only.
//
// A site: the SENDB's BLOCK is the instruction before it and writes its block register (a temporary), no jump lands on the
// SENDB, and the block is one the direct call runs as mrbbc_yield would (iter_block_ok). The creator is a method, the main
// program or a block (not a lambda's or a define_method's body, nor a block in one): a block made by a block gets the
// creator's frame, its home (%4) and, when it reads it (iter_needs_disp), a disp made in a slot of the creator
// (mrbbc_it_disp), as mrbbc_block_nested would make the closure's.
enum IterKind : int {
  kItEach = 0, kItMap = 1, kItTimes = 2, kItUpto = 3, kItDownto = 4, kItEachWithIndex = 5, kItSelect = 6, kItReject = 7,
  kItInjectInit = 8, kItInject = 9, kItSum = 10, kItCount = 11, kItAny = 12, kItAll = 13, kItEachWithObject = 14,
  kItStep1 = 15, kItStep2 = 16, kItEachPair = 17, kItEachKey = 18, kItEachValue = 19, kItEachIndex = 22,
  kItReverseEach = 23
};
constexpr int kItRangeEach = 21;      // the runtime's MRBBC_IT_RANGE_EACH: the kind a Range's each gives the slot
constexpr int kItPairs2 = 256;        // the runtime's MRBBC_IT_PAIRS2
constexpr int kItArgs = 512, kItDrops = 1024;  // mrbbc_it_run: an argument in R[a+1], and pvf_drops of a pvf_ret block
constexpr int kItGuard = 2048;        // the runtime's MRBBC_IT_GUARD
constexpr std::size_t kItSlots = 10;  // the runtime's MRBBC_IT_SLOTS
struct IterSite {
  std::size_t block_pc = 0;
  int kind = kItEach;
  const mrb::Irep *body = nullptr;
  unsigned nargs = 0;   // the call's arguments (R[a+1] ..)
  bool pairs2 = false;  // the block has exactly two required parameters: Hash#each passes the key and the value as two
  bool disp = false;    // the block reads a disp (iter_needs_disp): the site fills one in a slot of the creator
  // the program may define the name for the receiver's class (iter_core_guarded): mrbbc_it_begin looks first, and answers 0
  bool guard = false;
  // some class of the program defines the name (guard, or a class of its own with an each): the other path's call may keep the
  // block, so a frame on the stack opens the closure (iter_opens)
  bool keeps = false;
  bool open = false;    // the other path's closure is opened (mrbbc_clo_open) on a frame on the stack (iter_open_frame)
  // the receiver is a copy of a rest parameter that is not made (vrest_iter_site): the IR names of its extra registers and
  // of R(rest), and whether the call's value (each's receiver) is read
  std::string vext, vrest;
  bool vval = false;
  // ITER_RANGE_TEMP: the receiver is the Range the instruction before the block made, a temporary nothing else reads: the
  // loop's slots are set from the bounds (mrbbc_it_begin_range, at the RANGE) and the Range is made for the other path only
  bool range_temp = false;
};

bool iter_range_temp();
// The kind of a builtin iterator call of n arguments with a block, -1 for none.
int iter_kind_of(const std::string &name, unsigned n) {
  if (n == 0) {
    if (name == "each") return kItEach;
    if (name == "map" || name == "collect") return kItMap;
    if (name == "times") return kItTimes;
    if (name == "each_with_index") return kItEachWithIndex;
    if (name == "each_index") return kItEachIndex;
    if (name == "reverse_each") return kItReverseEach;
    if (name == "select" || name == "filter") return kItSelect;
    if (name == "reject") return kItReject;
    if (name == "inject" || name == "reduce") return kItInject;
    if (name == "sum") return kItSum;
    if (name == "count") return kItCount;
    if (name == "any?") return kItAny;
    if (name == "all?") return kItAll;
    if (name == "each_pair") return kItEachPair;
    if (name == "each_key") return kItEachKey;
    if (name == "each_value") return kItEachValue;
  } else if (n == 1) {
    if (name == "upto") return kItUpto;
    if (name == "downto") return kItDownto;
    if (name == "inject" || name == "reduce") return kItInjectInit;
    if (name == "each_with_object") return kItEachWithObject;
    if (name == "step") return kItStep1;
  } else if (n == 2 && name == "step") {
    return kItStep2;
  }
  return -1;
}

// Whether a block run directly reads the disp it is given: at depth 3 and more its upvars past level 1 are there
// (mrbbc_upframe), and a block it makes (a closure, or a block it runs directly) takes it on (mrbbc_block_nested,
// mrbbc_it_disp). At depth 1 and 2 the frame and the home are enough.
bool iter_needs_disp(const Shared &sh, const mrb::Irep &body) {
  return sh.depth.at(&body) >= 3 || makes_frame_closure(body);
}

// Whether a block may be the creator of sites: a block that is not a lambda's or a define_method's body and not in one (their
// frames, returns and upvars are their own).
bool iter_block_creator_ok(const Shared &sh, const mrb::Irep &irep) {
  for (const mrb::Irep *b = &irep; b != nullptr && sh.block_ids.count(b) != 0;) {
    if (sh.lambda_bodies.count(b) != 0 || sh.dm_bodies.count(b) != 0) return false;
    const auto it = sh.creator.find(b);
    b = it == sh.creator.end() ? nullptr : it->second;
  }
  return sh.depth.count(&irep) != 0;
}

// Whether any program body could override `name` on Array, Hash, Range or Integer (so iter_inline must not bypass dispatch).
bool iter_core_overridden(const Shared &sh, const std::string &name) {
  if (g_redef.names.count(name) != 0) return true;  // CORE_REDEF_LOWER (a mixin's or a class_eval's too)
  if (sh.native_names.count(name) != 0) {
    if (sh.native_owners.empty()) return true;
    for (const char *core : {"Array", "Hash", "Range", "Integer", "Numeric", "Object", "BasicObject", "Kernel",
                             "Comparable", "Enumerable"}) {
      if (sh.native_owners.count(core) != 0) return true;
    }
  }
  if (sh.defined.count(name) == 0) return false;
  if (sh.direct_disabled || sh.dm_id >= 0 || sh.dyn_names || sh.top.count(name) != 0 ||
      g_binding.foreign_singletons.count(name) != 0 || sh.direct_no_bind.count(name) != 0)
    return true;
  for (const auto &al : sh.aliases) {
    if (al.first == name || al.second == name) return true;
  }
  const auto named = sh.methods_named.find(name);
  if (named == sh.methods_named.end()) return true;
  for (const int m : named->second) {
    if (m < 0 || static_cast<std::size_t>(m) >= sh.methods.size()) return true;
    const mrb::Irep *body = sh.methods[static_cast<std::size_t>(m)];
    if (body == nullptr) return true;
    if (sh.singleton_bodies.count(body) != 0) continue;
    const auto mc = sh.method_class.find(body);
    if (mc == sh.method_class.end() || sh.hash_subclass_bodies.count(mc->second) != 0) return true;
    const auto lx = sh.lexical.find(mc->second);
    if (lx == sh.lexical.end() || lx->second.empty()) return true;
    const std::string &scope = lx->second;
    if (scope == "Array" || scope == "Hash" || scope == "Range" || scope == "Integer" || scope == "Numeric" ||
        scope == "Object" || scope == "BasicObject" || scope == "Kernel" || scope == "Comparable" ||
        scope == "Enumerable")
      return true;
  }
  return false;
}

// Whether a site of a name that iter_core_overridden cannot rule out may still be a loop, with a test of the receiver at run time
// (MRBBC_IT_GUARD: mrbbc_it_begin looks the name up as the send does, and answers 0 when that finds a method: a def, an alias or
// a native one, whatever defined it and when).
// Any Enumerator-like class of the program defines each and map, and any extend or prepend rebinds: the closed world's prelude
// has both. Not for size: the loop is more code than the call. The other path may keep the block (the program's own each), so
// its closure is opened whatever the receiver is (iter_opens, emit_iter_closure).
bool iter_core_guarded() { return g_recv_guards && !g_module_mode && !g_shared_dispatch && !g_compact; }

std::map<std::size_t, IterSite> iter_inline_sites(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns,
                                                  Kind kind);

// Whether every closure a function makes is the block of an iter_inline site whose other path keeps it no longer than the call:
// the builtins of the other path (mrbbc_iter, mrbbc_iter2, mrbbc_each_with_index, mrbbc_blk_misc, mrbbc_int_times,
// mrbbc_int_step and the Hash, Range and Set paths) yield the block during the call and keep no reference to it. map, select
// and reject are not: a Lazy's keeps its block in the Enumerator. Such a frame stays on the stack: no closure outlives the
// call, and the loop's direct calls get the frame as the closure would.
bool iter_stack_frame(const mrb::Irep &irep, const std::map<std::size_t, IterSite> &sites) {
  std::map<std::size_t, int> kind_at;
  for (const auto &e : sites) {
    if (!e.second.keeps) kind_at[e.second.block_pc] = e.second.kind;
  }
  bool any = false;
  for (const mrb::Insn &in : decode_lowered(irep)) {
    if (in.op != mrb::OP_BLOCK && in.op != mrb::OP_LAMBDA) continue;
    if (in.op == mrb::OP_LAMBDA && lambda_is_strict(child_at(irep, in.args[1], in.pc))) continue;
    const auto k = kind_at.find(in.pc);
    if (in.op != mrb::OP_BLOCK || k == kind_at.end() || k->second == kItMap || k->second == kItSelect ||
        k->second == kItReject) {
      return false;
    }
    any = true;
  }
  return any;
}

bool iter_open_whole(const Shared &sh, const mrb::Irep &body);
// mrbbc_yield does no more for the block than the direct call: it has no &b (mrbbc_blk_param reads the yield's handed block)
// and no keyword parameters (mrbbc_dm_kw), and is not a lambda's or a define_method's body. Its frame is on the stack (a heap
// block takes its closure from mrbbc_blk_enter): it makes no closure, or only blocks of its own sites that keep its frame on the
// stack (iter_stack_frame), so the loop of a block that runs another directly is inlined too.
bool iter_block_ok(const Shared &sh, const mrb::Irep &body) {
  if (sh.lambda_bodies.count(&body) != 0 || sh.dm_bodies.count(&body) != 0) return false;
  const auto d = sh.depth.find(&body);
  if (d == sh.depth.end() || d->second < 1 || d->second > g_max_depth) return false;
  if (makes_frame_closure(body) && !iter_stack_frame(body, iter_inline_sites(sh, body, decode_lowered(body), Kind::Block)) &&
      !iter_open_whole(sh, body))
    return false;
  const std::vector<mrb::Insn> &b = decode_lowered(body);
  if (!b.empty() && b[0].op == mrb::OP_ENTER) {
    Params lp;
    if (!body_params(body, lp) || lp.blk || lp.noblock || lp.kd != 0 || lp.kdict) return false;
  }
  return true;
}

// The iter_inline sites of a function, by the pc of their SENDB.
std::map<std::size_t, IterSite> iter_inline_sites(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns,
                                                  Kind kind) {
  std::map<std::size_t, IterSite> out;
  if (kind != Kind::Method && kind != Kind::Main && kind != Kind::Block) return out;
  if (kind == Kind::Block && !iter_block_creator_ok(sh, irep)) return out;
  std::set<std::size_t> landing, enum_sites;
  for (std::size_t i = 0; i < insns.size(); ++i) {
    const mrb::Insn &q = insns[i];
    if (is_jump_op(q.op)) {
      const std::uint32_t off = (q.op == mrb::OP_JMP || q.op == mrb::OP_JMPUW) ? q.args.at(0) : q.args.at(1);
      landing.insert(jump_target(q, s16(off)));
    }
    if (const std::size_t e = enum_each_site(insns, irep, i)) enum_sites.insert(insns[e].pc);
  }
  for (const mrb::Catch &h : irep.catches) {
    landing.insert(h.begin);
    landing.insert(h.end);
    landing.insert(h.target);
  }
  for (std::size_t j = 1; j < insns.size(); ++j) {
    const mrb::Insn &in = insns[j], &prev = insns[j - 1];
    if (in.op != mrb::OP_SENDB || prev.op != mrb::OP_BLOCK || in.ext != 0 || prev.ext != 0) continue;
    const unsigned a = in.args[0], n = in.args[2] & 0x0f, k = in.args[2] >> 4;
    if (k != 0) continue;
    const std::string &name = sym_at(irep, in.args[1], in.pc);
    const int ik = iter_kind_of(name, n);
    if (ik < 0 || prev.args[0] != block_reg(a, n, 0) || prev.args[0] < irep.nlocals) continue;
    const bool guard = iter_core_overridden(sh, name);
    if (guard && !iter_core_guarded()) continue;
    // CORE_REDEF_LOWER: with an each of the program's own on a collection, the builtin loops are not Enumerable's
    if (g_redef.each_mask != 0 && ik != kItTimes && ik != kItUpto) continue;
    if (landing.count(in.pc) != 0 || enum_sites.count(in.pc) != 0) continue;
    // each_with_index of a blockless map, each, select ... is that call's with_index (mrbbc_with_index, lower_irep's fusion)
    if (ik == kItEachWithIndex) {
      bool fused = false;
      for (std::size_t q = j >= 10 ? j - 10 : 0; q + 1 < j; ++q) {
        const mrb::Insn &w = insns[q];
        if ((w.op != mrb::OP_SEND0 && w.op != mrb::OP_SEND) || w.args.size() < 2 || w.args[0] != a) continue;
        if (w.op == mrb::OP_SEND && (w.args.size() < 3 || w.args[2] != 0)) continue;
        const std::string &wn = sym_at(irep, w.args[1], w.pc);
        fused = fused || wn == "map" || wn == "each" || wn == "select" || wn == "filter" || wn == "reject" ||
                wn == "filter_map" || wn == "flat_map";
      }
      if (fused) continue;
    }
    const mrb::Irep &body = child_at(irep, prev.args[1], prev.pc);
    if (!iter_block_ok(sh, body)) continue;
    IterSite s{prev.pc, ik, &body, n, false, false, guard, guard || sh.defined.count(name) != 0 || sh.native_names.count(name) != 0,
               false, {}, {}, false};
    if (kind == Kind::Block && iter_needs_disp(sh, body)) {
      // the disp is a slot of the function's own (not of a protected region's)
      if (!irep.catches.empty()) continue;
      s.disp = true;
    }
    Params lp;
    // (each of a Hash, and its map, select, reject, sum, count, any? and all?: one argument, the pair)
    s.pairs2 = (ik == kItEach || ik == kItEachPair || ik == kItMap || ik == kItSelect || ik == kItReject || ik == kItSum ||
                ik == kItCount || ik == kItAny || ik == kItAll) && body_params(body, lp) && lp.req == 2 && lp.opt == 0 && lp.rest == 0 &&
               lp.post == 0;
    // ITER_RANGE_TEMP: `(a..b).each { }` whose Range is R[a] of the RANGE just before the block, a temporary that is dead
    // after the call (each's value, the Range, is not read). The site runs the builtin with no lookup already (no guard).
    s.range_temp = iter_range_temp() && ik == kItEach && !guard && n == 0 && j >= 2 && landing.count(prev.pc) == 0 &&
                   (insns[j - 2].op == mrb::OP_RANGE_INC || insns[j - 2].op == mrb::OP_RANGE_EXC) && insns[j - 2].ext == 0 &&
                   insns[j - 2].args.at(0) == a && a >= irep.nlocals && def_value_dead(insns, j + 1, a, irep.nlocals);
    out[in.pc] = s;
  }
  return out;
}

// Float block results (docs/notes/mrbbc-pathb.md, "Float block results and Float readers"): a block that an inline loop of
// sum, inject (with or without a value) or map runs (iter_inline_sites of its creator) and whose RETURN may come right after
// a + - * / (or returns a local such a result is moved into) takes the loop's request on entry (root_frame, mrbbc_fret_take)
// and gives its Float unboxed (the method protocol of flt_ret: emit_fret_give at its RETURN). An inject block of exactly two
// required parameters, whose first (R1, the accumulator) no nested block reads or sets, also takes the accumulator the loop
// staged (mrbbc_fret_ask_fpin; bit 2 of the request it takes) as an unboxed local. Blocks with a catch table are left alone.
const FltBlk &flt_blk(Shared &sh, const mrb::Irep &body) {
  const auto found = sh.flt_blk.find(&body);
  if (found != sh.flt_blk.end()) return found->second;
  FltBlk f;
  bool int_start = false;  // (below)
  auto int_load = [](int op) {
    return op == mrb::OP_LOADI__1 || op == mrb::OP_LOADI8 || op == mrb::OP_LOADINEG || op == mrb::OP_LOADI16 ||
           op == mrb::OP_LOADI32 || (op >= mrb::OP_LOADI_0 && op <= mrb::OP_LOADI_7);
  };
  const auto cr = sh.creator.find(&body);
  if (flt_inline() && body.catches.empty() && cr != sh.creator.end() && sh.lambda_bodies.count(&body) == 0 &&
      sh.dm_bodies.count(&body) == 0 && sh.class_blocks.count(&body) == 0 && sh.block_ids.count(&body) != 0) {
    const mrb::Irep &cre = *cr->second;
    const Kind k = sh.block_ids.count(&cre) != 0    ? Kind::Block
                   : sh.method_ids.count(&cre) != 0 ? Kind::Method
                   : sh.class_ids.count(&cre) != 0  ? Kind::Class
                                                    : Kind::Main;
    const std::vector<mrb::Insn> &ci = decode_lowered(cre);
    for (const auto &e : iter_inline_sites(sh, cre, ci, k)) {
      const int ik = e.second.kind;
      if (e.second.body != &body || (ik != kItSum && ik != kItInject && ik != kItInjectInit && ik != kItMap)) continue;
      f.kind = ik;
      // inject(0) { }: an Integer literal starts the accumulator (an Integer loop, unless the block has a Float literal)
      for (std::size_t q = 1; q < ci.size(); ++q) {
        if (ci[q].pc == e.second.block_pc && ik == kItInjectInit && int_load(ci[q - 1].op)) int_start = true;
        // (1..n).map { }: a Range made right before the block gives Integers (a Float Range cannot be walked), so its
        // block's value is a Float only through a Float literal (below)
        if (ci[q].pc == e.second.block_pc && (ci[q - 1].op == mrb::OP_RANGE_INC || ci[q - 1].op == mrb::OP_RANGE_EXC))
          int_start = true;
      }
    }
  }
  if (f.kind >= 0) {
    const std::vector<mrb::Insn> &insns = decode_lowered(body);
    auto arith = [](const mrb::Insn &m) { return arith_op(m.op); };
    std::set<std::uint32_t> locals;  // the locals an operator's result is moved into right after it
    for (std::size_t i = 1; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      if (in.op == mrb::OP_MOVE && arith(insns[i - 1]) && insns[i - 1].args.at(0) == in.args.at(1)) locals.insert(in.args.at(0));
    }
    for (std::size_t i = 1; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      if (in.op != mrb::OP_RETURN) continue;
      const std::uint32_t r = in.args.at(0);
      if (locals.count(r) != 0 || (arith(insns[i - 1]) && insns[i - 1].args.at(0) == r)) f.ret = true;
      // `x * 2`: an operator of an Integer literal is likely Integer arithmetic (below)
      if (i >= 2 && arith(insns[i - 1]) && insns[i - 1].args.at(0) == r && int_load(insns[i - 2].op) &&
          insns[i - 2].args.at(0) == r + 1)
        int_start = true;
    }
    // A block with no Float literal whose value is likely an Integer (see above) is left alone: asking costs an Integer
    // loop a request at each step, and the block a take.
    bool flt_lit = false;
    for (const mrb::Insn &in : insns) {
      if (in.op == mrb::OP_LOADL && pool_at(body, in.args.at(1), in.pc).kind == mrb::Pool::Kind::Float) flt_lit = true;
    }
    if (int_start && !flt_lit) f.ret = false;
    Params lp;
    if (f.ret && (f.kind == kItInject || f.kind == kItInjectInit) && body.nlocals > 2 && body_params(body, lp) && lp.req == 2 &&
        lp.opt == 0 && lp.rest == 0 && lp.post == 0 && lp.kd == 0 && !lp.kdict && !lp.blk && !lp.noblock &&
        !insns.empty() && insns[0].op == mrb::OP_ENTER) {
      bool upvar = false;
      std::function<void(const mrb::Irep &)> scan = [&](const mrb::Irep &ir) {
        for (const mrb::Irep &child : ir.reps) {
          for (const mrb::Insn &in : decode_lowered(child)) {
            if ((in.op == mrb::OP_GETUPVAR || in.op == mrb::OP_SETUPVAR) && in.args.at(1) == 1) upvar = true;
          }
          scan(child);
        }
      };
      scan(body);
      f.fpin = !upvar;
    }
  }
  return sh.flt_blk[&body] = f;
}

// Float upvars of blocks (docs/notes/mrbbc-pathb.md, "Floats across rescues and in blocks' upvars"):
// `s = 0.0; xs.each { |x| s += x * k }`
// boxed a Float at each step, for the SETUPVAR. A local L of a body (not a class body) that a block sets with SETUPVAR right
// after a + - * / of the value is a pvf local of the body when every GETUPVAR and SETUPVAR of it, in every block, is one
// lower_irep's pvf code takes (level 0, the frame %3; or level 1 of a block at depth 2, the home %4), and no block in the
// body reads its registers with ARGARY. Its slot may hold a private box (mrbrt.c's mrbbc_pvf_set): a Float box no other
// value references, which such a SETUPVAR of an operator's unboxed result writes in place. Every read that copies the slot
// out makes the box an ordinary Float first (mrbbc_pvf_expose): the body's own reads of L, and a block's GETUPVAR whose
// reader is not a Float operator; a GETUPVAR that a Float operator reads takes the double (the register keeps an older
// value), so the box goes nowhere. The block's value after `s += x` (RETURN of the SETUPVAR's register) is given as a double
// when its caller asked (pvf_ret: the inline loops of each and the other iterators whose block value is dropped ask), and
// is otherwise the slot's box, exposed: the value is the local's object, as before.
const std::map<const mrb::Irep *, std::set<std::uint32_t>> &pvf_all(Shared &sh) {
  if (sh.pvf_done) return sh.pvf;
  sh.pvf_done = true;
  if (!flt_inline()) return sh.pvf;
  std::set<std::pair<const mrb::Irep *, std::uint32_t>> cand, bad;
  std::set<const mrb::Irep *> bad_owner;
  std::set<std::pair<const mrb::Irep *, std::uint32_t>> floaty;
  for (const auto &e : sh.creator) {
    const mrb::Irep &b = *e.first;
    const auto dt = sh.depth.find(&b);
    const unsigned d = dt != sh.depth.end() && dt->second > 0 ? static_cast<unsigned>(dt->second) : 0;
    const std::vector<mrb::Insn> &insns = decode_lowered(b);
    bool flt_lit = false;
    for (const mrb::Insn &in : insns) {
      flt_lit = flt_lit || (in.op == mrb::OP_LOADL && pool_at(b, in.args.at(1), in.pc).kind == mrb::Pool::Kind::Float);
    }
    for (std::size_t i = 0; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      if (in.op == mrb::OP_ARGARY) {
        for (unsigned lv = 0; lv < d; ++lv) bad_owner.insert(upvar_body(sh, b, lv));
      }
      if ((in.op != mrb::OP_GETUPVAR && in.op != mrb::OP_SETUPVAR) || in.args.at(2) >= d) continue;
      const unsigned lv = in.args.at(2);
      const std::pair<const mrb::Irep *, std::uint32_t> key{upvar_body(sh, b, lv), in.args.at(1)};
      if (!(lv == 0 || (d == 2 && lv == 1))) bad.insert(key);
      const bool arith = i > 0 && (insns[i - 1].op == mrb::OP_ADD || insns[i - 1].op == mrb::OP_SUB ||
                                   insns[i - 1].op == mrb::OP_MUL || insns[i - 1].op == mrb::OP_DIV);
      if (in.op == mrb::OP_SETUPVAR && arith && insns[i - 1].args.at(0) == in.args.at(0)) {
        cand.insert(key);
        if (flt_lit) floaty.insert(key);
      }
    }
  }
  for (const auto &k : cand) {
    if (bad.count(k) != 0 || bad_owner.count(k.first) != 0 || sh.class_ids.count(k.first) != 0 || k.second < 1 ||
        k.second >= k.first->nlocals)
      continue;
    // (a local of Integers is left alone: its block pays the tests for nothing. A Float is likely when the body loads a
    // Float literal into it or a block that sets it has a Float literal.)
    bool lit = floaty.count(k) != 0;
    for (const mrb::Insn &in : decode_lowered(*k.first)) {
      lit = lit || (in.op == mrb::OP_LOADL && in.args.at(0) == k.second &&
                    pool_at(*k.first, in.args.at(1), in.pc).kind == mrb::Pool::Kind::Float);
    }
    if (!lit) continue;
    sh.pvf[k.first].insert(k.second);
  }
  return sh.pvf;
}

// a value word's copy from src to dst, as statements that may be in a branch (where the C emitter takes no copy)
std::string pvf_word_copy(Ctx &c, const std::string &dst, const std::string &src) {
  const std::string wt = wty(), sp = c.fresh(), w = c.fresh(), dp = c.fresh();
  return "(let " + sp + " (ptr " + wt + ") (offset " + src + " 0)) (let " + w + " " + wt + " (load " + wt + " " + sp + ")) (let " +
         dp + " (ptr " + wt + ") (offset " + dst + " 0)) " + rc_count(w) + "(store " + wt + " " + dp + " " + w + ")";
}

// *p = the double d for a pvf local (SETUPVAR of an operator's unboxed result): in place when the slot holds a private box
// (a Float whose header has the bit of mrbrt.c's mrbbc_pvf_set), else mrbbc_pvf_set makes one
void pvf_set(Ctx &c, const std::string &p, const std::string &d) {
  const std::string wt = wty(), w = load_word(c, p);
  const std::string m = c.fresh(), al = c.fresh(), nz = c.fresh(), done = c.fresh();
  c.line("(let " + done + " bool (const bool 0))");
  c.line("(let " + m + " " + wt + " (and " + wt + " " + w + " " + wconst(7) + "))");
  c.line("(let " + al + " bool (eq " + wt + " " + m + " " + wconst(0) + "))");
  c.line("(let " + nz + " bool (ne " + wt + " " + w + " " + wconst(0) + "))");
  const std::string pp = c.fresh(), o = c.fresh(), kp = c.fresh(), k = c.fresh(), is = c.fresh(), fp = c.fresh(), f = c.fresh(),
                    fm = c.fresh(), mine = c.fresh(), dp = c.fresh();
  c.line("(if " + al + " (then (if " + nz + " (then");
  c.line("(let " + pp + " (ptr (ptr unsigned_char)) (offset " + p + " 0))");
  c.line("(let " + o + " (ptr unsigned_char) (load (ptr unsigned_char) " + pp + "))");
  c.line("(let " + kp + " (ptr unsigned_char) (offset " + o + " -" + std::to_string(kKindBeforeObject) + "))");
  c.line("(let " + k + " unsigned_char (load unsigned_char " + kp + "))");
  c.line("(let " + is + " bool (eq unsigned_char " + k + " (const unsigned_char " + num(kGcFlt) + ")))");
  c.line("(if " + is + " (then");
  c.line("(let " + fp + " (ptr unsigned_char) (offset " + o + " -" + std::to_string(kFlagsBeforeObject) + "))");
  c.line("(let " + f + " unsigned_char (load unsigned_char " + fp + "))");
  c.line("(let " + fm + " unsigned_char (and unsigned_char " + f + " (const unsigned_char 16)))");
  c.line("(let " + mine + " bool (ne unsigned_char " + fm + " (const unsigned_char 0)))");
  c.line("(if " + mine + " (then (let " + dp + " (ptr double) (offset " + o + " 0)) (store double " + dp + " " + d + ") (set " +
         done + " (const bool 1))))))))))");
  c.line("(if " + done + " (then) (else (eval (call void &\"mrbbc_pvf_set\" " + p + " " + d + "))))");
}

// The frame (%3 or %4) of the pvf local an upvar instruction of the block `irep` names, or "".
std::string pvf_frame(Shared &sh, const mrb::Irep &irep, const mrb::Insn &in) {
  if (in.op != mrb::OP_GETUPVAR && in.op != mrb::OP_SETUPVAR) return "";
  const auto dt = sh.depth.find(&irep);
  if (dt == sh.depth.end() || dt->second <= 0 || in.args.at(2) >= static_cast<unsigned>(dt->second)) return "";
  const unsigned lv = in.args.at(2);
  if (!(lv == 0 || (dt->second == 2 && lv == 1))) return "";
  const auto &all = pvf_all(sh);
  const auto o = all.find(upvar_body(sh, irep, lv));
  if (o == all.end() || o->second.count(in.args.at(1)) == 0) return "";
  return lv == 0 ? "%3" : "%4";
}

// Whether a block gives the Float of `s += x` as its value when asked: a SETUPVAR of a pvf local right after a + - * / of
// its register, followed by the RETURN of that register (a block with no catch table).
bool pvf_ret(Shared &sh, const mrb::Irep &body) {
  const auto found = sh.pvf_ret.find(&body);
  if (found != sh.pvf_ret.end()) return found->second;
  bool ok = false;
  if (flt_inline() && body.catches.empty() && sh.block_ids.count(&body) != 0) {
    const std::vector<mrb::Insn> &insns = decode_lowered(body);
    for (std::size_t i = 1; i + 1 < insns.size() && !ok; ++i) {
      const mrb::Insn &in = insns[i], &p = insns[i - 1], &r = insns[i + 1];
      ok = arith_op(p.op) && p.args.at(0) == in.args.at(0) && r.op == mrb::OP_RETURN && r.args.at(0) == in.args.at(0) &&
           !pvf_frame(sh, body, in).empty();
    }
  }
  return sh.pvf_ret[&body] = ok;
}

// The loop of a site whose block may give its Float result (flt_blk), run first, before the site's own loop (emit_iter_inline):
// each call of the block asks for the Float (mrbbc_fret_ask; for an inject block that takes the accumulator unboxed,
// flt_blk's fpin, mrbbc_fret_ask_fpin stages it with the request). While the block gives one, sum and inject keep the
// accumulator in acc's double (st[7] then holds an older value, still valid for the collector) and map pushes it as an
// unboxed item of its result (mrbbc_it_push_flt). At the first value the block does not give so (an Integer, a String, nil),
// the accumulator is boxed into st[7], that value takes the site's own step and the site's own loop (l_loop) goes on with
// the next item, so a loop of Integers pays one request. The end and a break box the accumulator and go to l_end.
void emit_flt_iter_loop(Ctx &c, Shared &sh, const IterSite &s, const std::string &st, const std::string &kind,
                        const std::string &argc, const std::string &home, const std::string &disp, const std::string &l_loop,
                        const std::string &l_end) {
  const FltBlk &b = flt_blk(sh, *s.body);
  if (!b.ret || b.kind != s.kind) return;
  // (an inject block that does not take the accumulator unboxed reads it from its argument, which must then be boxed)
  const bool inject = s.kind == kItInject || s.kind == kItInjectInit, map = s.kind == kItMap;
  if (inject && !b.fpin) return;
  const Unboxed acc = map ? Unboxed{} : unboxed_pair(c);
  const std::string comp = map || inject ? std::string() : unboxed_pair(c).d;
  const std::string l_f = done_label(c), l_fend = done_label(c);
  c.line("(label " + l_f + ")");
  const std::string more = c.fresh(), done = c.fresh();
  if (!s.vext.empty()) {
    c.line("(let " + more + " int (call int &\"mrbbc_it_vstep\" " + st + " " + s.vext + "))");  // (vrest_iter_site)
  } else {
    c.line("(let " + more + " int (call int &\"" + (inject ? "mrbbc_it_next" : "mrbbc_it_ary") + "\" " + st + "))");
  }
  c.line("(let " + done + " bool (eq int " + more + " (const int 0)))");
  c.line("(if " + done + " (then (goto " + l_fend + ")))");
  const std::string argv = c.fresh(), ret = c.fresh(), st6 = c.fresh(), st7 = c.fresh();
  c.line("(let " + argv + " (ptr unsigned_char) (offset " + st + " " + num(kV() * 3) + "))");
  c.line("(let " + ret + " (ptr unsigned_char) (offset " + st + " " + num(kV() * 6) + "))");
  c.line("(let " + st6 + " (ptr unsigned_char) (offset " + st + " " + num(kV() * 6) + "))");
  c.line("(let " + st7 + " (ptr unsigned_char) (offset " + st + " " + num(kV() * 7) + "))");
  // the accumulator, boxed for the runtime
  const std::string total = comp.empty() ? "(eval (call void &\"mrbbc_flt_box\" " + st7 + " " + acc.d + "))"
                                         : "(eval (call void &\"mrbbc_it_sum_set\" " + st + " " + acc.d + " " + comp + "))";
  const std::string ask = fret_ask_ir();
  if (b.fpin) {
    c.line("(if " + acc.flag + " (then (eval (call void &\"mrbbc_fret_ask_fpin\" " + acc.d + "))) (else " + ask + "))");
  } else {
    c.line(ask);
  }
  c.line("(eval (call void &\"mrb_b" + num(number_of(sh.block_ids, *s.body, "block")) + "\" " + ret + " " + argv + " " + argc +
         " $\"frame\" " + home + " " + disp + "))");
  const std::string pend = c.fresh(), go = c.fresh();
  c.line("(let " + pend + " int (call int &\"mrbbc_unwinding\"))");
  c.line("(let " + go + " bool (eq int " + pend + " (const int 0)))");
  c.line("(if " + go + " (then) (else (goto " + l_fend + ")))");
  const Unboxed g = emit_fret_got(c);
  if (map) {
    c.line("(if " + g.flag + " (then (eval (call void &\"mrbbc_it_push_flt\" " + st + " " + g.d + ")) (goto " + l_f + ")))");
    c.line("(eval (call void &\"mrbbc_it_push\" " + st + "))");
    c.line("(goto " + l_loop + ")");
  } else if (inject) {
    c.line("(if " + g.flag + " (then (set " + acc.d + " " + g.d + ") (set " + acc.flag + " (const bool 1)) (goto " + l_f + ")))");
    c.line("(let " + c.fresh() + " int (call int &\"mrbbc_it_post\" " + st + "))");  // (st[7] = st[6])
    c.line("(goto " + l_loop + ")");
  } else {
    // sum: acc (at first the Integer or Float total so far, st[7]) + the Float, with comp the error so far (Knuth's two-sum,
    // the runtime's flt_sum_add). A sum that is not finite is the runtime's, as any other value.
    c.line("(if " + g.flag + " (then");
    const std::string x = c.fresh(), ok = c.fresh(), first = c.fresh();
    c.line("(let " + first + " bool (eq bool " + acc.flag + " (const bool 0)))");
    c.line("(if " + first + " (then");
    c.line("(let " + x + " double (i2f double (const " + wty() + " 0)))");
    c.line("(let " + ok + " bool (const bool 0))");
    flt_operand(c, st7, x, ok);
    c.line("(if " + ok + " (then (set " + acc.d + " " + x + ") (set " + acc.flag + " (const bool 1))))))");
    c.line("(if " + acc.flag + " (then");
    auto op = [&](const char *f, const std::string &a, const std::string &b) {
      const std::string v = c.fresh();
      c.line("(let " + v + " double (" + f + " double " + a + " " + b + "))");
      return v;
    };
    const std::string t = op("fadd", acc.d, g.d), bb = op("fsub", t, acc.d);
    const std::string aa = op("fsub", t, bb), ea = op("fsub", acc.d, aa), eb = op("fsub", g.d, bb), err = op("fadd", ea, eb);
    const std::string cc = op("fadd", comp, err), zero = op("fsub", t, t), fin = c.fresh();
    c.line("(let " + fin + " bool (eq double " + zero + " " + zero + "))");
    c.line("(if " + fin + " (then (set " + acc.d + " " + t + ") (set " + comp + " " + cc + ") (goto " + l_f + ")))))");
    c.line("(eval (call void &\"mrbbc_flt_box\" " + st6 + " " + g.d + "))))");
    c.line("(if " + acc.flag + " (then " + total + "))");
    c.line("(let " + c.fresh() + " int (call int &\"mrbbc_it_post\" " + st + "))");
    c.line("(goto " + l_loop + ")");
  }
  c.line("(label " + l_fend + ")");
  if (!map) c.line("(if " + acc.flag + " (then " + total + "))");
  c.line("(goto " + l_end + ")");
  (void)kind;
}

// The iterators whose loop drops the block's value: before it calls a block that may give its Float upvar (pvf_ret), the
// loop puts the word 8 in the block's ret slot (never a value; the collector skips it), which tells the block the value is
// dropped, so it need not give the local's box (which would make it an ordinary Float)
bool pvf_drops(int kind) {
  return kind == kItEach || kind == kItTimes || kind == kItUpto || kind == kItDownto || kind == kItEachWithIndex ||
         kind == kItEachWithObject || kind == kItStep1 || kind == kItStep2 || kind == kItEachPair || kind == kItEachKey ||
         kind == kItEachValue || kind == kItEachIndex || kind == kItReverseEach;
}

// For size, the whole of an iterator site that makes its closure from this frame alone, up to and with its mrbbc_block_site,
// as one call of a function the sites with the same other path share: the call, or "" when `slow` (the text of that path) has
// another shape. The shape is compared as text, so a new form of the closure or the send only stops the sharing. The last
// argument is mrbbc_it_run's desc, 2048 when the frame is on the heap (mrbbc_clo_own_top), and the block's number from bit 12.
std::string iter_site_call(Ctx &c, Shared &sh, const std::string &slow, const std::string &st, unsigned a, int desc, int block) {
  const std::string blk = c.reg(a + 1), dst = c.reg(a), self = c.reg(0), id = "(const long " + num(block) + ")";
  if (c.kind == Kind::Block || desc >= 2048 || block >= 1 << 19) return "";
  std::size_t at = 0;
  auto eat = [&](const std::string &t) {
    if (slow.compare(at, t.size(), t) != 0) return false;
    at += t.size();
    return true;
  };
  auto until = [&](char end) {
    const std::size_t from = at;
    at = std::min(slow.find(end, at), slow.size());
    return slow.substr(from, at - from);
  };
  if (!eat("  (eval (call void &\"mrbbc_block\" " + blk + " ")) return "";
  until(' ');  // (the closure's slot, which mrbbc_block does not use)
  if (!eat(" " + id + " " + self + " $\"frame\" $\"frame\"))\n")) return "";
  const bool own = eat("  (eval (call void &\"mrbbc_clo_own_top\" " + blk + "))\n");
  std::string call, sym, meta, iter;
  if (eat("  (eval (call void &\"mrbbc_int_times\" " + dst + " " + dst + " " + blk + "))\n")) {
    call = "  (eval (call void &\"mrbbc_int_times\" %1 %1 %6))\n";
  } else {
    if (!eat("  (let ")) return "";
    const std::string r = until(' ');
    if (!eat(" int (call int &\"mrbbc_find_and_call_blk\" (const long ")) return "";
    meta = until(')');
    if (!eat(") " + self + " " + dst + " " + dst + " " + blk + " ")) return "";
    sym = until('\n');
    if (sym.size() < 2 || sym.compare(sym.size() - 2, 2, "))") != 0) return "";
    sym.resize(sym.size() - 2);
    if (sym.empty() || (sym[0] == '%') || !eat("\n  (let ")) return "";
    const std::string neg = until(' ');
    if (!eat(" bool (lt.s int " + r + " (const int 0)))\n  (if " + neg + " (then\n  (eval (call void &\"mrbbc_iter\" " + dst + " " + dst +
             " " + blk + " (const int "))
      return "";
    iter = until(')');
    if (!eat(")))\n  ))\n")) return "";
    call = "  (let %10 int (call int &\"mrbbc_find_and_call_blk\" (const long " + meta + ") %2 %1 %1 %6 " + sym +
           "))\n  (let %11 bool (lt.s int %10 (const int 0)))\n  (if %11 (then\n"
           "  (eval (call void &\"mrbbc_iter\" %1 %1 %6 (const int " + iter + ")))\n  ))\n";
  }
  if (at != slow.size()) return "";
  const std::string name = "mrbbc_iter_site" + num(sh.iter_site_fns.size());
  auto [it, fresh] = sh.iter_site_names.emplace(call, name);
  if (fresh) {
    sh.iter_site_fns[name] =
        "(function \"" + name + "\" (ret int) (params (param %0 \"st\" (ptr (struct \"MV\"))) (param %1 \"dst\" (ptr (struct \"MV\")))"
        " (param %2 \"frame\" (ptr (struct \"MV\"))) (param %3 \"fn\" (ptr unsigned_char)) (param %4 \"site\" long))\n"
        "  (let %5 long (and long %4 (const long 2047)))\n"
        "  (let %7 int (call int &\"mrbbc_it_run\" %0 %1 %5 %3 %2 %2 %2))\n"
        "  (let %8 bool (eq int %7 (const int 0)))\n"
        "  (if %8 (then\n"
        "  (let %6 (ptr unsigned_char) (offset %1 " + num(kV()) + "))\n"
        "  (let %12 long (cshr long %4 (const int 12)))\n"
        "  (eval (call void &\"mrbbc_block\" %6 %0 %12 %2 %2 %2))\n"
        "  (let %13 long (and long %4 (const long 2048)))\n"
        "  (let %14 bool (ne long %13 (const long 0)))\n"
        "  (if %14 (then (eval (call void &\"mrbbc_clo_own_top\" %6))))\n" +
        call +
        "  ))\n"
        "  (let %15 int (call int &\"mrbbc_block_site\" %1 %2))\n"
        "  (return %15))\n";
  }
  return "(call int &\"" + it->second + "\" " + st + " " + dst + " $\"frame\" &\"mrb_b" + num(block) + "\" (const long " +
         num(desc | (own ? 2048 : 0) | (block << 12)) + "))";
}

// ITER_RANGE_STEP: whether the loops of a Range's each and of Integer#step (going up) step small Integers in the lowered code. The slots are the runtime's (a
// word a value, no counts: mrbbc_it_next stores them the same way); --no-iter-range-step leaves every step to the runtime.
bool iter_range_step() {
  return g_iter_range_step && word_layout() && g_value_bytes == g_pointer_bytes && !g_rc_counts && !g_rc_heap && !g_compact && !g_shared_dispatch;
}

// ITER_RANGE_TEMP: whether the Range of `(a..b).each { }` that nothing else reads is not made (IterSite::range_temp).
// --no-iter-range-temp makes every Range.
bool iter_range_temp() { return g_iter_range_temp && iter_range_step(); }

// The site's loop, then `slow` (the closure and lower_send's call) for a receiver that is not the builtin's. A break out of
// the block, and any other pending exit, leave the loop for the call's block site (emit_block_site), as they leave the
// runtime's iterator.
// ahead: code for the loop's first iterations (VEC_LOOPS of a block), which leaves the slot where the loop goes on.
void emit_iter_inline(Ctx &c, Shared &sh, const IterSite &s, unsigned a, std::size_t next_pc,
                      const std::function<void()> &slow, const std::function<void(const std::string &)> &ahead = nullptr) {
  const std::string slot = "it" + std::to_string(s.block_pc), st = "$\"" + slot + "\"";
  c.add_slot(slot, kV() * kItSlots);
  const std::string kind = "(const int " + num(s.kind | (s.pairs2 ? kItPairs2 : 0)) + ")";
  const std::string begin_kind = "(const int " + num(s.kind | (s.pairs2 ? kItPairs2 : 0) | (s.guard ? kItGuard : 0)) + ")";
  const std::string args = s.nargs != 0 ? c.reg(a + 1) : c.reg(a);
  // for size, the loop is the runtime's (mrbbc_it_run), which answers 0 for the other path
  if (g_shared_dispatch && !s.guard && word_layout() && s.vext.empty() && !s.disp &&
      (!flt_blk(sh, *s.body).ret || flt_blk(sh, *s.body).kind != s.kind)) {
    const bool drops = pvf_ret(sh, *s.body) && pvf_drops(s.kind);
    const int desc = s.kind | (s.pairs2 ? kItPairs2 : 0) | (s.nargs != 0 ? kItArgs : 0) | (drops ? kItDrops : 0);
    const int block = number_of(sh.block_ids, *s.body, "block");
    IrText outer;
    std::swap(c.body, outer);
    slow();
    std::swap(c.body, outer);
    const std::string other = without_last_site(c, outer.str());
    const std::string shared = s.nargs == 0 ? iter_site_call(c, sh, other, st, a, desc, block) : "";
    if (!shared.empty()) {
      emit_block_site(c, c.reg(a), next_pc, shared);
      return;
    }
    const std::string l_after = done_label(c), r = c.fresh(), ran = c.fresh();
    c.line("(let " + r + " int (call int &\"mrbbc_it_run\" " + st + " " + c.reg(a) + " (const long " + num(desc) + ") &\"mrb_b" +
           num(block) + "\" $\"frame\" " + c.reg(0) + " " + (c.kind == Kind::Block ? "%4" : "$\"frame\"") + "))");
    c.line("(let " + ran + " bool (ne int " + r + " (const int 0)))");
    c.line("(if " + ran + " (then (goto " + l_after + ")))");
    c.body << other;
    c.line("(label " + l_after + ")");
    emit_block_site(c, c.reg(a), next_pc);
    return;
  }
  const std::string l_slow = done_label(c), l_loop = done_label(c), l_end = done_label(c), l_site = done_label(c),
                    l_after = done_label(c);
  std::string argc = c.fresh();
  const std::string no = c.fresh();
  if (const auto rt = c.range_temp_argc.find(next_pc); s.range_temp && rt != c.range_temp_argc.end()) {
    argc = rt->second;  // (ITER_RANGE_TEMP: the RANGE began the loop, or made the Range for the other path)
    c.range_temp_argc.erase(rt);
  } else {
    c.line("(let " + argc + " long (call long &\"" + (s.vext.empty() ? "mrbbc_it_begin" : "mrbbc_it_vbegin") + "\" " + st + " " +
           c.reg(a) + " " + args + " " + c.reg(0) + " " + begin_kind + (s.vext.empty() ? "" : " " + s.vext) + "))");
  }
  c.line("(let " + no + " bool (eq long " + argc + " (const long 0)))");
  c.line("(if " + no + " (then (goto " + l_slow + ")))");
  // the frames the closure would give the block: this frame, and the home (a method's or the main program's frame, or the
  // home of the block that runs this loop); and the disp
  const bool nested = c.kind == Kind::Block;
  const std::string home = nested ? "%4" : "$\"frame\"";
  std::string disp = "$\"frame\"";  // (not read at depth 1 and 2: iter_needs_disp)
  if (s.disp) {
    const std::string d = "itd" + std::to_string(s.block_pc);
    if (std::find_if(c.raw_slots.begin(), c.raw_slots.end(), [&](const auto &r) { return r.first == d; }) == c.raw_slots.end())
      c.raw_slots.emplace_back(d, static_cast<std::size_t>(g_pointer_bytes * g_max_depth));
    disp = "$\"" + d + "\"";
    c.line("(eval (call void &\"mrbbc_it_disp\" " + disp + " %3 %5 (const long " + num(sh.depth.at(&c.irep) - 1) + ")))");
  }
  if (ahead) ahead(st);
  emit_flt_iter_loop(c, sh, s, st, kind, argc, home, disp, l_loop, l_end);  // (Float block results)
  c.line("(label " + l_loop + ")");
  const std::string more = c.fresh(), done = c.fresh();
  std::string l_have;
  // the step: an Array's item for the kinds that take one (mrbbc_it_ary), an Array's item or a Hash's pair or a Range's
  // Integer for each (mrbbc_it_each), the next Integer of times, upto, downto and each_index (mrbbc_it_int), and mrbbc_it_next for the
  // others
  const bool ary1 = s.kind == kItMap || s.kind == kItSelect || s.kind == kItReject || s.kind == kItSum ||
                    s.kind == kItCount || s.kind == kItAny || s.kind == kItAll;
  if (s.kind == kItTimes || s.kind == kItUpto || s.kind == kItDownto || s.kind == kItEachIndex) {
    c.line("(let " + more + " int (call int &\"mrbbc_it_int\" " + st + " " + kind + "))");
  } else if (!s.vext.empty()) {
    c.line("(let " + more + " int (call int &\"mrbbc_it_vstep\" " + st + " " + s.vext + "))");  // (vrest_iter_site)
  } else {
    // each of a Range of small Integers below its last (mrbbc_it_next's first case, here: the value is the argument and the
    // next one is small too); the last value, the end and every other receiver are the runtime's step
    if (s.kind == kItEach && iter_range_step()) {
      l_have = done_label(c);
      const std::string l_call = done_label(c), w = wty(), k9 = c.fresh(), p9 = c.fresh(), p2 = c.fresh(), p1 = c.fresh(), p4 = c.fresh(),
                        s2 = c.fresh(), s1 = c.fresh(), nk = c.fresh(), both = c.fresh(), bit = c.fresh(), odd = c.fresh(), lt = c.fresh(),
                        nx = c.fresh();
      c.line("(let " + p9 + " (ptr " + w + ") (offset " + st + " " + num(kV() * 9) + "))");
      c.line("(let " + k9 + " " + w + " (load " + w + " " + p9 + "))");
      c.line("(let " + nk + " bool (ne " + w + " " + k9 + " " + wconst(small_word(kItRangeEach)) + "))");
      c.line("(if " + nk + " (then (goto " + l_call + ")))");
      c.line("(let " + p2 + " (ptr " + w + ") (offset " + st + " " + num(kV() * 2) + "))");
      c.line("(let " + p1 + " (ptr " + w + ") (offset " + st + " " + num(kV()) + "))");
      c.line("(let " + s2 + " " + w + " (load " + w + " " + p2 + "))");
      c.line("(let " + s1 + " " + w + " (load " + w + " " + p1 + "))");
      c.line("(let " + both + " " + w + " (and " + w + " " + s2 + " " + s1 + "))");
      c.line("(let " + bit + " " + w + " (and " + w + " " + both + " " + wconst(1) + "))");
      c.line("(let " + odd + " bool (eq " + w + " " + bit + " " + wconst(0) + "))");
      c.line("(if " + odd + " (then (goto " + l_call + ")))");
      c.line("(let " + lt + " bool (lt.s " + w + " " + s2 + " " + s1 + "))");
      c.line("(if " + lt + " (then) (else (goto " + l_call + ")))");
      c.line("(let " + p4 + " (ptr " + w + ") (offset " + st + " " + num(kV() * 4) + "))");
      c.line("(store " + w + " " + p4 + " " + s2 + ")");
      c.line("(let " + nx + " " + w + " (wadd " + w + " " + s2 + " " + wconst(2) + "))");
      c.line("(store " + w + " " + p2 + " " + nx + ")");
      c.line("(goto " + l_have + ")");
      c.line("(label " + l_call + ")");
    } else if ((s.kind == kItStep1 || s.kind == kItStep2) && iter_range_step()) {
      // ITER_RANGE_STEP: step's Integers, going up and not past the limit (mrbbc_it_next's case for them, here); a step
      // down, the end, a next that leaves the small range and every other receiver are the runtime's step
      l_have = done_label(c);
      const std::string l_call = done_label(c), w = wty();
      const auto load = [&](int at, std::string &slot_ptr) {
        slot_ptr = c.fresh();
        const std::string v = c.fresh();
        c.line("(let " + slot_ptr + " (ptr " + w + ") (offset " + st + " " + num(kV() * at) + "))");
        c.line("(let " + v + " " + w + " (load " + w + " " + slot_ptr + "))");
        return v;
      };
      // when `test` is false, the runtime's step
      const auto unless = [&](const std::string &test) {
        const std::string t = c.fresh();
        c.line("(let " + t + " bool " + test + ")");
        c.line("(if " + t + " (then) (else (goto " + l_call + ")))");
      };
      std::string p9, p2, p1, p8;
      const std::string k9 = load(9, p9);
      unless("(eq " + w + " " + k9 + " " + wconst(small_word(s.kind)) + ")");
      const std::string s2 = load(2, p2), s1 = load(1, p1), s8 = load(8, p8);
      const std::string two = c.fresh(), all = c.fresh(), bit = c.fresh(), past = c.fresh(), sum = c.fresh(), nx = c.fresh();
      c.line("(let " + two + " " + w + " (and " + w + " " + s2 + " " + s1 + "))");
      c.line("(let " + all + " " + w + " (and " + w + " " + two + " " + s8 + "))");
      c.line("(let " + bit + " " + w + " (and " + w + " " + all + " " + wconst(1) + "))");
      unless("(ne " + w + " " + bit + " " + wconst(0) + ")");
      unless("(lt.s " + w + " " + wconst(1) + " " + s8 + ")");  // (the step is positive)
      c.line("(let " + past + " bool (lt.s " + w + " " + s1 + " " + s2 + "))");
      c.line("(if " + past + " (then (goto " + l_call + ")))");
      c.line("(let " + sum + " " + w + " (wadd " + w + " " + s2 + " " + s8 + "))");
      c.line("(let " + nx + " " + w + " (wsub " + w + " " + sum + " " + wconst(1) + "))");
      unless("(lt.s " + w + " " + s2 + " " + nx + ")");  // (it did not wrap: it is a small Integer)
      const std::string p4 = c.fresh();
      c.line("(let " + p4 + " (ptr " + w + ") (offset " + st + " " + num(kV() * 4) + "))");
      c.line("(store " + w + " " + p4 + " " + s2 + ")");
      c.line("(store " + w + " " + p2 + " " + nx + ")");
      c.line("(goto " + l_have + ")");
      c.line("(label " + l_call + ")");
    }
    const std::string step = ary1 ? "mrbbc_it_ary" : s.kind == kItEach ? "mrbbc_it_each" : s.kind == kItReverseEach ? "mrbbc_it_rev" : "mrbbc_it_next";
    c.line("(let " + more + " int (call int &\"" + step + "\" " + st + "))");
  }
  c.line("(let " + done + " bool (eq int " + more + " (const int 0)))");
  c.line("(if " + done + " (then (goto " + l_end + ")))");
  if (!l_have.empty()) c.line("(label " + l_have + ")");
  const std::string argv = c.fresh(), ret = c.fresh();
  c.line("(let " + argv + " (ptr unsigned_char) (offset " + st + " " + num(kV() * 3) + "))");
  c.line("(let " + ret + " (ptr unsigned_char) (offset " + st + " " + num(kV() * 6) + "))");
  if (pvf_ret(sh, *s.body) && pvf_drops(s.kind)) c.line("(store " + wty() + " " + ret + " " + wconst(8) + ")");  // (Float upvars)
  c.line("(eval (call void &\"mrb_b" + num(number_of(sh.block_ids, *s.body, "block")) + "\" " + ret + " " + argv + " " + argc +
         " $\"frame\" " + home + " " + disp + "))");
  const std::string pend = c.fresh(), go = c.fresh();
  if (g_rt_direct) {
    c.line("(let " + pend + " int (load int @\"mrbbc_rt_unwind_pending\"))");
  } else {
    c.line("(let " + pend + " int (call int &\"mrbbc_unwinding\"))");
  }
  c.line("(let " + go + " bool (eq int " + pend + " (const int 0)))");
  c.line("(if " + go + " (then) (else (goto " + l_end + ")))");
  if (s.kind == kItMap) {
    c.line("(eval (call void &\"mrbbc_it_push\" " + st + "))");
  } else if (s.kind == kItAny || s.kind == kItAll) {
    const std::string stop = c.fresh(), out = c.fresh();
    c.line("(let " + stop + " int (call int &\"mrbbc_it_post\" " + st + "))");
    c.line("(let " + out + " bool (eq int " + stop + " (const int 0)))");
    c.line("(if " + out + " (then) (else (goto " + l_end + ")))");
  } else if (s.kind == kItSelect || s.kind == kItReject || s.kind == kItInjectInit || s.kind == kItInject ||
             s.kind == kItSum || s.kind == kItCount) {
    c.line("(let " + c.fresh() + " int (call int &\"mrbbc_it_post\" " + st + "))");
  }
  c.line("(goto " + l_loop + ")");
  c.line("(label " + l_end + ")");
  c.line("(eval (call void &\"mrbbc_it_end\" " + c.reg(a) + " " + st + "))");
  const std::string vmake = s.vext.empty() ? std::string()
                                           : "(eval (call void &\"mrbbc_vrest_make\" " + c.reg(a) + " " + s.vrest + " " + s.vext + "))";
  if (s.vval) c.line(vmake);  // each's value, the receiver: the Array (vrest_iter_site)
  c.line("(goto " + l_site + ")");
  c.line("(label " + l_slow + ")");
  if (!vmake.empty()) c.line(vmake);
  slow();
  c.line("(goto " + l_after + ")");
  c.line("(label " + l_site + ")");
  emit_block_site(c, c.reg(a), next_pc);
  c.line("(label " + l_after + ")");
}

// The slow path's closure: the BLOCK the site left out (the OP_BLOCK case of lower_irep: mrbbc_block for a block a method or
// the main program makes, mrbbc_block_nested for one a block makes).
void emit_iter_closure(Ctx &c, Shared &sh, const IterSite &s, unsigned dst) {
  const std::string clo = "clo" + std::to_string(s.block_pc);
  c.add_slot(clo, kV());
  const std::string id = num(number_of(sh.block_ids, *s.body, "block"));
  // (the receiver says whether the call may keep the block; where the program defines the name any may, which the block itself in
  // its place says)
  const std::string keeper = c.reg(s.keeps ? dst : dst - s.nargs - 1);
  if (c.kind == Kind::Block) {
    const std::string nd = num(sh.depth.at(&c.irep) - 1);
    c.line("(eval (call void &\"mrbbc_block_nested\" " + c.reg(dst) + " $\"" + clo + "\" (const long " + id + ") " + c.reg(0) +
           " $\"frame\" %4 %3 %5 (const long " + nd + ")))");
    if (c.owns) c.line("(eval (call void &\"mrbbc_clo_own_nested\" " + c.reg(dst) + " (const long " + nd + ")))");
    if (s.open)  // (map frames of blocks: its frame, home and disp, nd + 1 frames)
      c.line("(eval (call void &\"mrbbc_clo_open_nested\" " + c.reg(dst) + " " + keeper + " (const long " +
             num(sh.depth.at(&c.irep)) + ")))");
    return;
  }
  c.line("(eval (call void &\"mrbbc_block\" " + c.reg(dst) + " $\"" + clo + "\" (const long " + id + ") " + c.reg(0) +
         " $\"frame\" $\"frame\"))");
  if (c.owns) c.line("(eval (call void &\"mrbbc_clo_own_top\" " + c.reg(dst) + "))");
  if (s.open) c.line("(eval (call void &\"mrbbc_clo_open\" " + c.reg(dst) + " " + keeper + "))");
}

// Map frames of blocks on the stack (docs/notes/mrbbc-pathb.md, "Rest parameters passed to a method that indexes them,
// map frames of blocks and of protected bodies"): a block's
// frame may be opened as a method's is (iter_open_frame) when the block is made in a method or the main program at any depth
// (not in a class body, whose frame never closes; lambdas and define_method bodies have no sites). A closure the block's
// map, select or reject site opens refers to the block's frame, its home and its disp, the frames of its lexical
// ancestors: mrbbc_clo_open_nested lists it on the record of each of those frames that is on the stack, and takes the
// owner of each that is on the heap. So each ancestor whose frame is on the stack closes it when it goes
// (iter_open_below: mrbbc_gc_leave_open).
// Whether the other path of a site may keep its block, so that a frame on the stack opens the closure.
bool iter_opens(const IterSite &s) {
  return s.keeps || s.kind == kItMap || s.kind == kItSelect || s.kind == kItReject;
}
bool iter_open_chain(const Shared &sh, const mrb::Irep &irep) {
  return sh.block_ids.count(&irep) != 0 && (sh.block_method.count(&irep) != 0 || sh.main_blocks.count(&irep) != 0);
}
// Whether a block may open a closure on its frame (the static half of iter_open_frame): a map, select or reject site of the
// block whose own block makes no closure. Every BLOCK of the block being a site is checked by iter_open_frame.
bool iter_open_block(const Shared &sh, const mrb::Irep &body) {
  if (!iter_open_chain(sh, body)) return false;
  for (const auto &e : iter_inline_sites(sh, body, decode_lowered(body), Kind::Block)) {
    if (iter_opens(e.second) && !makes_frame_closure(*e.second.body)) return true;
  }
  return false;
}
// Whether iter_open_frame keeps a block's frame on the stack: every closure it makes is a site's block, and some are the
// opened blocks of map, select or reject sites, which make no closure. Such a block may be run directly (iter_block_ok).
bool iter_open_whole(const Shared &sh, const mrb::Irep &body) {
  if (!iter_open_block(sh, body)) return false;
  std::map<std::size_t, const IterSite *> at;
  const std::map<std::size_t, IterSite> sites = iter_inline_sites(sh, body, decode_lowered(body), Kind::Block);
  for (const auto &e : sites) at[e.second.block_pc] = &e.second;
  for (const mrb::Insn &in : decode_lowered(body)) {
    if (in.op != mrb::OP_BLOCK && in.op != mrb::OP_LAMBDA) continue;
    if (in.op == mrb::OP_LAMBDA && lambda_is_strict(child_at(body, in.args[1], in.pc))) continue;
    const auto k = at.find(in.pc);
    if (in.op != mrb::OP_BLOCK || k == at.end()) return false;
    if (iter_opens(*k->second) && makes_frame_closure(*k->second->body)) return false;
  }
  return true;
}
// Whether a block below irep (at any depth) may open a closure that refers to irep's frame (iter_open_block): irep's exit
// then closes its frame (mrbbc_gc_leave_open), which costs nothing when nothing was opened.
bool iter_open_below(const Shared &sh, const mrb::Irep &irep) {
  for (const mrb::Irep &child : irep.reps) {
    if (!g_block_ireps.empty() && g_block_ireps.count(&child) == 0) continue;
    if (iter_open_block(sh, child) || iter_open_below(sh, child)) return true;
  }
  return false;
}

// A method's or the main program's frame (or a block's, see iter_open_chain) stays on the stack also when some of its
// closures are the blocks of map, select or reject sites, whose other path may keep the block (a Lazy's map keeps it in the
// Enumerator; an object's Enumerable map gives it to the program's each). Every closure is still an iter_inline site's block,
// and such a block makes no closure of its own (makes_frame_closure). A catch table is not tested: the closure is listed on
// the function's own record of the frame, which outlives its regions' records. The other path opens the closure
// (mrbbc_clo_open) when the
// receiver is not an Array, a Hash, a Range or another value whose builtin keeps no block: the frame's record lists it, and
// when the frame goes (mrbbc_gc_leave_open, or a raise past it) the frame is copied to the heap and the closures it lists
// take the copy, as Lua closes its upvalues. Until then the closure reads and writes the frame itself, as the code does.
bool iter_open_frame(Ctx &c, const mrb::Irep &irep, std::map<std::size_t, IterSite> &sites) {
  if (c.kind != Kind::Method && c.kind != Kind::Main && !(c.kind == Kind::Block && iter_open_chain(c.sh, irep))) return false;
  std::map<std::size_t, IterSite *> at;
  for (auto &e : sites) at[e.second.block_pc] = &e.second;
  std::vector<IterSite *> open;
  for (const mrb::Insn &in : decode_lowered(irep)) {
    if (in.op != mrb::OP_BLOCK && in.op != mrb::OP_LAMBDA) continue;
    if (in.op == mrb::OP_LAMBDA && lambda_is_strict(child_at(irep, in.args[1], in.pc))) continue;
    const auto k = at.find(in.pc);
    if (in.op != mrb::OP_BLOCK || k == at.end()) return false;
    if (!iter_opens(*k->second)) continue;
    if (makes_frame_closure(*k->second->body)) return false;
    open.push_back(k->second);
  }
  if (open.empty()) return false;
  for (IterSite *s : open) s->open = true;
  c.open_frame = true;
  return true;
}

// Lowers one irep to the function `fname` and appends it to sh.functions.
// Register facts, the static counterpart of the register information (reginfo) that miura1729/mruby's JIT keeps while it
// compiles a trace: there each VM register records its type and, for a LOADI, its constant (constp, MRBJIT_REG_IMMIDATE),
// so a later type guard on it is left out (gen_type_guard returns early) and an operator takes the constant as an
// immediate; and a comparison followed by JMPIF or JMPNOT branches on the flags without making a boolean
// (ent_jmpif_inline). Ahead of time there is no interpreter to exit to when a guess fails, so only what holds on every
// path is used:
//
// - KnownInts: the registers that hold a small integer constant before an instruction. A LOADI gives one, a MOVE copies
//   it, any other instruction that writes a register forgets it; an instruction that may run program code (a send, an
//   operator whose operand is an object, a yield) forgets all of them, since a block can set a local of this frame
//   (SETUPVAR). Facts flow only along straight-line code: a pc that something jumps to (Landing) starts with none.
// - Fused: a comparison (EQ, LT, LE, GT, GE) whose result register a JMPIF or JMPNOT right after it tests. The comparison
//   sets a bool register on both of its paths (its integer result, or the truth of the value the runtime stored) and the
//   jump tests that, instead of loading the value back and testing it. The value is still stored, for later reads.
//
// tests/mrbbc/lower/reginfo_*.rb check both against the reference interpreter.

// The pcs control can reach other than from the instruction before: jump targets, the handlers of the catch table, the
// entries ENTER picks for the optional parameters (the JMPs after it, and the instruction past them), and every pc of an
// EXT-widened instruction's prefix.
std::set<std::size_t> landing_pcs(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns) {
  std::set<std::size_t> out;
  for (const mrb::Catch &h : irep.catches) {
    out.insert(h.target);
    out.insert(h.begin);
    out.insert(h.end);
  }
  for (std::size_t i = 0; i < insns.size(); ++i) {
    const mrb::Insn &in = insns[i];
    switch (in.op) {
      case mrb::OP_JMP: case mrb::OP_JMPUW: out.insert(jump_target(in, s16(in.args.at(0)))); break;
      case mrb::OP_JMPIF: case mrb::OP_JMPNOT: case mrb::OP_JMPNIL: out.insert(jump_target(in, s16(in.args.at(1)))); break;
      case mrb::OP_ENTER:
        for (std::size_t j = i + 1; j < insns.size(); ++j) {
          out.insert(insns[j].pc);
          if (insns[j].op != mrb::OP_JMP) break;
        }
        break;
      default: break;
    }
  }
  return out;
}

// The small integer constant a LOADI instruction gives, if it is one the layout holds unboxed.
bool loadi_value(const mrb::Insn &in, long long &v) {
  const auto &x = in.args;
  switch (in.op) {
    case mrb::OP_LOADI__1: v = -1; break;
    case mrb::OP_LOADI_0: case mrb::OP_LOADI_1: case mrb::OP_LOADI_2: case mrb::OP_LOADI_3:
    case mrb::OP_LOADI_4: case mrb::OP_LOADI_5: case mrb::OP_LOADI_6: case mrb::OP_LOADI_7:
      v = in.op - mrb::OP_LOADI_0; break;
    case mrb::OP_LOADI8: v = x.at(1); break;
    case mrb::OP_LOADINEG: v = -static_cast<long long>(x.at(1)); break;
    case mrb::OP_LOADI16: v = s16(x.at(1)); break;
    case mrb::OP_LOADI32: v = static_cast<std::int32_t>((x.at(1) << 16) + x.at(2)); break;
    default: return false;
  }
  return !word_layout() || (small_min() <= v && v <= small_max());
}

// ROM_LIT: the frozen Array and Hash literals const_rom_object_simple does not take, as static objects (const_rom_data). The
// value a SETCONST sets is found back through the straight-line code before it, as that function does, but its items may also
// be nested Arrays and Hashes, constants the program defines once as an immediate (A::B) and the sum, difference, product and quotient
// of such Integers. The runtime compares the object it is given with the static one (const_rom_same), so a wrong guess costs
// only the heap object it was.
struct RomVal {
  enum Kind { Imm, Str, Ary, Hsh } kind = Imm;
  bool is_int = false;
  long long iv = 0;
  Shared::RomItem item;  // Imm, Str
  bool frozen = false;   // frozen by the literal (a Str: an FSTRING) or an explicit freeze
  std::vector<RomVal> items;
};

// Whether no constant changes but by its definition (the checks static_const_prepare makes), so a read of one the program
// defines once is that definition's value (rom_def_at).
bool rom_consts_stable(Shared &sh) {
  if (sh.rom_consts_ok >= 0) return sh.rom_consts_ok != 0;
  bool ok = sh.root != nullptr && !g_module_mode && !sh.private_constants;
  for (const char *hook : {"const_missing", "remove_const", "const_set"})
    if (sh.defined.count(hook) != 0 || sh.in_class.count(hook) != 0 || sh.top.count(hook) != 0) ok = false;
  std::vector<const mrb::Irep *> todo;
  if (sh.root != nullptr) todo.push_back(sh.root);
  while (ok && !todo.empty()) {
    const mrb::Irep *irep = todo.back();
    todo.pop_back();
    const std::vector<mrb::Insn> &insns = decode_lowered(*irep);
    for (std::size_t i = 0; i < insns.size(); ++i) ok = ok && const_rebind(*irep, insns, i).empty();
    for (const mrb::Irep &child : irep->reps) todo.push_back(&child);
  }
  if (ok) {
    for (const auto &[site, full] : sh.def_site)
      if (full != "?" && sh.def_nonclass.count(full) != 0 && sh.def_count[full] == 1 && !const_dynamic(sh, full)) sh.rom_def_at[full] = site;
  }
  sh.rom_consts_ok = ok ? 1 : 0;
  return ok;
}

// The literal register reg holds before insns[at], found back through at most 1024 instructions of straight-line code that
// calls nothing but freeze.
bool rom_eval(Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, const std::set<std::size_t> &landing,
              std::size_t at, std::uint32_t reg, int depth, RomVal &out) {
  if (depth > 12) return false;
  for (std::size_t i = at; i-- > 0 && at - i <= 1024;) {
    const mrb::Insn &w = insns[i];
    if (landing.count(insns[i + 1].pc) != 0) return false;
    const bool freeze = (w.op == mrb::OP_SEND0 || (w.op == mrb::OP_SEND && w.args.size() > 2 && w.args[2] == 0)) &&
                        sym_at(irep, w.args.at(1), w.pc) == "freeze";
    switch (w.op) {
      case mrb::OP_SEND: case mrb::OP_SEND0: case mrb::OP_SENDB: case mrb::OP_SSEND: case mrb::OP_SSEND0: case mrb::OP_SSENDB:
      case mrb::OP_SUPER: case mrb::OP_BLKCALL: case mrb::OP_EXEC: case mrb::OP_JMP: case mrb::OP_JMPIF: case mrb::OP_JMPNOT:
      case mrb::OP_JMPNIL: case mrb::OP_APOST: case mrb::OP_ARGARY: case mrb::OP_ENTER:
        if (!freeze) return false;
        break;
      case mrb::OP_SETCONST: case mrb::OP_SETMCNST: case mrb::OP_SETGV: case mrb::OP_SETIV: case mrb::OP_SETCV: case mrb::OP_SETSV:
      case mrb::OP_SETUPVAR:
        continue;  // (they write no register)
      default:
        break;
    }
    if (w.args.empty() || w.args[0] != reg) continue;
    if (freeze) {
      if (!rom_eval(sh, irep, insns, landing, i, reg, depth + 1, out)) return false;
      out.frozen = true;
      return true;
    }
    RomVal v;
    long long n = 0;
    std::uint64_t word = 0;
    auto imm_int = [&](long long x) {
      if (!const_rom_word(x, true, word)) return false;
      v.is_int = true;
      v.iv = x;
      v.item.word = word;
      out = v;
      return true;
    };
    auto imm_word = [&](long long x) {
      if (!const_rom_word(x, false, word)) return false;
      v.item.word = word;
      out = v;
      return true;
    };
    if (loadi_value(w, n)) return imm_int(n);
    switch (w.op) {
      case mrb::OP_LOADL:
        if (w.args.at(1) >= irep.pool.size() || irep.pool[w.args[1]].kind != mrb::Pool::Kind::Int) return false;
        return imm_int(irep.pool[w.args[1]].i);
      case mrb::OP_LOADNIL: return imm_word(4);
      case mrb::OP_LOADTRUE: return imm_word(20);
      case mrb::OP_LOADFALSE: return imm_word(0);
      case mrb::OP_LOADSYM:
        v.item.sym = sym_at(irep, w.args.at(1), w.pc);
        symbol_data(sh, v.item.sym);
        out = v;
        return true;
      case mrb::OP_MOVE: return rom_eval(sh, irep, insns, landing, i, w.args.at(1), depth + 1, out);
      case mrb::OP_STRING: case mrb::OP_FSTRING:
        if (w.args.at(1) >= irep.pool.size() || irep.pool[w.args[1]].kind != mrb::Pool::Kind::Str) return false;
        v.kind = RomVal::Str;
        v.item.str = true;
        v.item.bytes = irep.pool[w.args[1]].s;
        v.item.str_frozen = v.frozen = w.op == mrb::OP_FSTRING;
        out = v;
        return true;
      case mrb::OP_SYMBOL:  // (the Symbol of a pooled String literal: %i[...], :"...")
        if (w.args.at(1) >= irep.pool.size() || irep.pool[w.args[1]].kind != mrb::Pool::Kind::Str || irep.pool[w.args[1]].s.empty())
          return false;
        v.item.sym = irep.pool[w.args[1]].s;
        symbol_data(sh, v.item.sym);
        out = v;
        return true;
      case mrb::OP_ADD: case mrb::OP_SUB: case mrb::OP_MUL: case mrb::OP_DIV: case mrb::OP_ADDI: case mrb::OP_SUBI: {
        RomVal a, b;
        if (!rom_eval(sh, irep, insns, landing, i, reg, depth + 1, a) || a.kind != RomVal::Imm || !a.is_int) return false;
        if (w.op == mrb::OP_ADDI || w.op == mrb::OP_SUBI) {
          b.is_int = true;
          b.iv = w.args.at(1);
        } else if (!rom_eval(sh, irep, insns, landing, i, reg + 1, depth + 1, b) || b.kind != RomVal::Imm || !b.is_int) {
          return false;
        }
        if (w.op == mrb::OP_DIV) {  // (Integer#/ rounds toward minus infinity)
          if (b.iv == 0) return false;
          long long q = a.iv / b.iv;
          if (a.iv % b.iv != 0 && ((a.iv < 0) != (b.iv < 0))) --q;
          return imm_int(q);
        }
        const bool mul = w.op == mrb::OP_MUL, add = w.op == mrb::OP_ADD || w.op == mrb::OP_ADDI;
        if (mul && (a.iv > 0x7fffffffLL || a.iv < -0x7fffffffLL || b.iv > 0x7fffffffLL || b.iv < -0x7fffffffLL)) return false;
        return imm_int(mul ? a.iv * b.iv : add ? a.iv + b.iv : a.iv - b.iv);
      }
      case mrb::OP_ARRAY: case mrb::OP_ARRAY2: case mrb::OP_HASH: {
        const bool hash = w.op == mrb::OP_HASH;
        const std::uint32_t src = w.op == mrb::OP_ARRAY2 ? w.args.at(1) : w.args.at(0);
        const std::uint32_t cnt = w.op == mrb::OP_ARRAY ? w.args.at(1) : w.op == mrb::OP_ARRAY2 ? w.args.at(2) : 2 * w.args.at(1);
        if (cnt > 255) return false;
        v.kind = hash ? RomVal::Hsh : RomVal::Ary;
        for (std::uint32_t j = 0; j < cnt; ++j) {
          RomVal item;
          if (!rom_eval(sh, irep, insns, landing, i, src + j, depth + 1, item)) return false;
          v.items.push_back(std::move(item));
        }
        out = std::move(v);
        return true;
      }
      case mrb::OP_GETCONST: case mrb::OP_GETMCNST: {
        if (!rom_consts_stable(sh)) return false;
        std::string def;
        if (w.op == mrb::OP_GETMCNST) {
          def = mcnst_static_def(sh, irep, insns, landing, i);
        } else {
          const CRes r = const_resolve(sh, irep, sym_at(irep, w.args.at(1), w.pc));
          if (r.kind == CKind::Lexical || r.kind == CKind::Top) def = r.def;
        }
        const auto site = sh.rom_def_at.find(def);
        if (def.empty() || site == sh.rom_def_at.end()) return false;
        const mrb::Irep &direp = *site->second.first;
        const std::vector<mrb::Insn> &dins = decode_lowered(direp);
        std::size_t k = 0;
        while (k < dins.size() && dins[k].pc != site->second.second) ++k;
        if (k >= dins.size() || dins[k].op != mrb::OP_SETCONST) return false;
        if (!rom_eval(sh, direp, dins, landing_pcs(direp, dins), k, dins[k].args.at(0), depth + 1, v) || v.kind != RomVal::Imm)
          return false;
        out = std::move(v);
        return true;
      }
      default:
        return false;
    }
  }
  return false;
}

// The static object of the Array or Hash c, its items at depth d (0: the constant's own): Integers, nil, true, false and Symbols;
// Strings that are frozen (or, at depth 0, that the program leaves as they are); Arrays and Hashes of those that are frozen.
bool rom_build(Shared &sh, const std::string &cname, const RomVal &c, int d, Shared::RomObj &o) {
  const bool hash = c.kind == RomVal::Hsh;
  if (hash && (c.items.size() >= 32 || c.items.size() % 2 != 0)) return false;  // (16 keys index themselves on a lookup)
  o.kind = hash ? 1 : 0;
  std::set<std::string> keys;
  for (std::size_t j = 0; j < c.items.size(); ++j) {
    const RomVal &x = c.items[j];
    Shared::RomItem it;
    if (x.kind == RomVal::Imm) {
      it = x.item;
    } else if (hash && j % 2 == 0 && x.kind == RomVal::Str) {
      return false;  // (a String key is a frozen copy of the literal)
    } else if (x.kind == RomVal::Str) {
      if (!x.frozen && !(d == 0 && const_rom_strings_kept(sh, cname, hash))) return false;
      it = x.item;
      it.str_frozen = x.frozen;
    } else {
      if (d > 3 || !x.frozen) return false;
      Shared::RomObj sub;
      if (!rom_build(sh, cname, x, d + 1, sub)) return false;
      it.sub = static_cast<long>(o.subs.size());
      o.subs.push_back(std::move(sub));
    }
    // (a duplicate key of an Array or Hash is the runtime's to see: the literal's Hash has fewer keys, so it is not the static one)
    if (hash && j % 2 == 0 && it.sub < 0 && !keys.insert(it.sym.empty() ? "i" + std::to_string(it.word) : "s" + it.sym).second)
      return false;
    o.items.push_back(std::move(it));
  }
  return true;
}

bool rom_lit_object(Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns,
                    const std::set<std::size_t> &landing, std::size_t idx, Shared::RomObj &out) {
  if (!word_layout() || g_value_bytes != g_pointer_bytes || idx < 1 || insns[idx].ext != 0 || landing.count(insns[idx].pc) != 0)
    return false;
  RomVal v;
  if (!rom_eval(sh, irep, insns, landing, idx, insns[idx].args[0], 0, v) || !v.frozen) return false;
  if (v.kind != RomVal::Ary && v.kind != RomVal::Hsh) return false;
  const std::string cname = sym_at(irep, insns[idx].args[1], insns[idx].pc);
  Shared::RomObj o;
  if (!rom_build(sh, cname, v, 0, o)) return false;
  out = std::move(o);
  return true;
}

// KnownInts (above): for each instruction index, the registers with a known small integer before it runs.
using KnownInts = std::vector<std::map<std::uint32_t, long long>>;
KnownInts known_ints(const std::vector<mrb::Insn> &insns, const std::set<std::size_t> &landing) {
  KnownInts out(insns.size());
  std::map<std::uint32_t, long long> cur;
  for (std::size_t i = 0; i < insns.size(); ++i) {
    const mrb::Insn &in = insns[i];
    if (landing.count(in.pc) != 0) cur.clear();
    out[i] = cur;
    if (ext_prefix(in)) continue;  // the widened instruction follows, with its own operands
    long long v = 0;
    if (loadi_value(in, v)) {
      cur[in.args.at(0)] = v;
    } else if (in.op == mrb::OP_MOVE) {
      const auto it = cur.find(in.args.at(1));
      if (it != cur.end()) cur[in.args.at(0)] = it->second;
      else cur.erase(in.args.at(0));
    } else if (in.op == mrb::OP_NOP) {
    } else if (in.op == mrb::OP_LOADNIL || in.op == mrb::OP_LOADTRUE || in.op == mrb::OP_LOADFALSE ||
               in.op == mrb::OP_LOADSELF || in.op == mrb::OP_LOADSYM || in.op == mrb::OP_LOADL ||
               in.op == mrb::OP_STRING || in.op == mrb::OP_FSTRING) {
      cur.erase(in.args.at(0));  // runs no program code: only the written register changes
    } else {
      cur.clear();
    }
  }
  return out;
}

// Type facts: for each instruction index, the registers whose kind of value (TyK: a small integer, an Integer, a Float) is
// proved before it runs, on every path that reaches it. A forward dataflow over the function's bytecode, to a fixpoint:
// facts flow along fallthroughs and jumps, and meet at a join (a small integer and an Integer give an Integer; any other
// two different kinds give nothing). The operators (emit_int_op, emit_flt_op) leave out the tag tests the facts decide.
//
// The sources, each sound on its own:
// - LOADI* (a small integer, or an Integer outside the layout's small range), LOADL of an Integer (small or not) or of a
//   Float, and MOVE, which copies the fact.
// - + - * / of two operands with facts: a Float with a Float or an Integer (either side) gives a Float, an Integer with an
//   Integer an Integer (a boxed one or a Bignum when it overflows, never a Float; / floors). Both are the runtime's own
//   operators (mrbbc_binop, its inline paths), which a top-level def does not shadow and the lowering applies to every
//   such pair. When the build has no Complex (mruby-complex taken out: no_complex), a Float on the left with anything
//   gives a Float too (Float#+ and the others give a Float or raise); with Complex a Complex operand gives a Complex.
// - Not a passed guard: after `x + y` the fast path knows x was an integer, but the runtime's path joins it there, so on
//   that join nothing is known of x. Keeping the fact would need the code after the operator twice.
//
// What forgets them:
// - An instruction writes its destination: a send (SEND, SSEND, their 0 and B forms, GETIDX, SETIDX) every register from
//   its first on; one this does not model every register.
// - Program code may run (a send, an operator whose operands are not proved numbers, a constant or class variable read,
//   STRCAT's to_s): it can call a block of this frame, which sets the frame's registers its SETUPVARs name (captured,
//   from every block nested in this irep, at any level).
// - Something lands where the bytecode shows no edge: a catch handler and the begin and end of its range, an entry ENTER
//   picks, a JMPUW target (the ensure clause runs on the way), and a jump into or out of a protected range (an ensure
//   clause may run on the way, see pend_targets). These start with nothing proved, as does the function's entry.
using TypeFacts = std::vector<RegFacts>;
// Loops versioned on their operands' types (ver_loops, below): what type_facts takes of them. seeds: the first instruction
// of a loop's copy, entered only from the guard before the loop, with the facts the guard tested (and those before the
// loop); exits: the + - * of a copy (ADD, SUB, MUL, ADDI, SUBI, ADDILV, SUBILV) whose slow path leaves the copy for the
// original loop (lower_irep emits the jump when both operands are proved small integers), so that on the path that stays
// their result is a small integer.
struct VerFacts {
  std::map<std::size_t, RegFacts> seeds;
  std::set<std::size_t> exits;
  // VER_KERNEL: an instruction of a loop's unboxed copy (its index) -> the kind its result has where the copy stays (kTyNone:
  // no kind). The copy leaves for the slow copy before the instruction otherwise (ver_kernel, below).
  std::map<std::size_t, int> results;
};
// seed: the facts of the parameters after the ENTER of a body with required parameters only (a specialized entry, spec_call):
// that ENTER's next instruction is then reached from it alone.
int flow_ivar(int id, const std::string &iv);
int flow_result(const Shared &sh, int recv, const std::string &name, long argc = -1);
int flow_core_result(const Shared &sh, int recv, const std::string &name, long argc, int arg);
int flow_compare_result(const Shared &sh, const std::string &name, int a, int b);
bool flow_array_new(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t at);
int flow_unpack1_kind(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t at,
                      const std::set<std::size_t> &landing, int recv);
int flow_unpack_kind(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t at,
                     const std::set<std::size_t> &landing, const std::set<std::uint32_t> &captured, const std::vector<RegFacts> &facts);
bool flow_mm_reach(const Shared &sh, int recv, const std::string &name);
const Shared *g_flow_sh = nullptr;

// ARRAY_ELEMS: whether a send of name to an Array itself (a literal's) runs the builtin and nothing of the program's
bool arrs_core_name(const Shared &sh, const std::string &name, bool hash = false) {
  if (sh.top.count(name) != 0) return false;
  const bool native = sh.native_names.count(name) != 0;
  if (!native && sh.defined.count(name) == 0) return true;
  if (native && (!g_no_core_natives || g_no_sym_names)) return false;
  return core_program_free(sh, name, native, true, hash ? "Hash" : "Array", false, false, true);
}
// (INT_OPS, NIL_ARITH, MAP_SITES, ITER_PARAMS: below, after reg_use)
bool flow_nil_lacks(const Shared &sh, const std::string &name);
int flow_int_op(const Shared &sh, const std::string &name, const std::vector<mrb::Insn> &insns,
                const std::set<std::size_t> &landing, std::size_t i, int recv, int arg);
template <class Arith>
int flow_nil_arith(const Shared &sh, const char *name, int a, int b, const Arith &arith);
bool flow_class_core(const Shared &sh, const std::string &name, const char *cls);
std::size_t flow_made_at(const std::vector<mrb::Insn> &insns, const std::set<std::size_t> &landing, std::size_t j, std::uint32_t r);
bool flow_map_site(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns,
                   const std::set<std::size_t> &landing, std::size_t i);

// What Array's builtin of a name does with its receiver, an Array of a site. n: the count of arguments; index: the first
// one is a number.
//   kArrLose     not known here (or it hands the Array on: an Enumerator, a method of the program): nothing is known of the site
//   kArrPure     reads only; the result is not the receiver
//   kArrSelf     gives the receiver back, with the elements it had (or fewer)
//   kArrSelfNil  gives the receiver back, or nil
//   kArrElem     gives one element back, or nil
//   kArrPush     stores every argument, gives the receiver back; kArrInsert: every argument but the first
//   kArrConcat   stores the elements of its arguments (Arrays), gives the receiver back
//   kHshStore    (a Hash) stores its second argument under its first, and gives that value back
enum ArrUse { kArrLose, kArrPure, kArrSelf, kArrSelfNil, kArrElem, kArrPush, kArrInsert, kArrConcat, kHshStore };
// The same for Hash's builtin on a Hash of a site. kArrConcat: merge!, update and replace take another Hash's values.
ArrUse hsh_use(const Shared &sh, const std::string &name, unsigned n, unsigned k, bool has_blk) {
  static const std::set<std::string> pure = {
      "size", "length", "empty?", "key?", "has_key?", "include?", "member?", "value?", "has_value?", "keys", "values", "key",
      "to_a", "dup", "clone", "merge", "invert", "slice", "except", "compact", "==", "!=", "eql?", "equal?", "hash", "inspect",
      "to_s", "nil?", "is_a?", "kind_of?", "instance_of?", "respond_to?", "frozen?", "class", "object_id", "!", "first",
      "values_at", "fetch_values", "assoc", "rassoc", "shift", "count", "any?", "all?", "none?", "sum", "min_by", "max_by",
      "sort", "sort_by", "inject", "reduce", "to_set"};
  static const std::set<std::string> pure_blk = {"select", "filter", "reject", "map", "collect", "flat_map", "find", "detect",
                                                 "find_all", "group_by", "partition", "transform_values", "transform_keys",
                                                 "filter_map", "each_with_index"};
  static const std::set<std::string> self_blk = {"each", "each_pair", "each_key", "each_value", "delete_if", "keep_if"};
  static const std::set<std::string> self0 = {"clear", "freeze", "itself", "to_h", "to_hash", "rehash", "compare_by_identity"};
  if (k != 0 || n == 15 || !arrs_core_name(sh, name, true)) return kArrLose;
  if (!has_blk) {
    if ((name == "[]" || name == "fetch" || name == "delete" || name == "dig") && n == 1) return kArrElem;
    if ((name == "[]=" || name == "store") && n == 2) return kHshStore;
    if ((name == "merge!" || name == "update" || name == "replace") && n == 1) return kArrConcat;
    if (self0.count(name) != 0 && n == 0) return kArrSelf;
    if (name == "fetch" && n == 2) return kArrPure;
  } else {
    if (self_blk.count(name) != 0 && n == 0) return kArrSelf;
    if ((name == "select!" || name == "filter!" || name == "reject!") && n == 0) return kArrSelfNil;
    if (pure_blk.count(name) != 0 && n == 0) return kArrPure;
    if (name == "each_with_object" && n == 1) return kArrPure;
    if ((name == "fetch" || name == "delete") && n == 1) return kArrPure;  // (the block's value may be the result)
  }
  if (pure.count(name) != 0 && (!has_blk || name == "count" || name == "any?" || name == "all?" || name == "none?" ||
                                name == "sum" || name == "inject" || name == "reduce" || name == "sort"))
    return kArrPure;
  return kArrLose;
}
ArrUse arrs_use(const Shared &sh, const std::string &name, unsigned n, unsigned k, bool has_blk, bool index);
// arrs_use or hsh_use, as the receiver's site is
ArrUse site_use(const Shared &sh, int recv, const std::string &name, unsigned n, unsigned k, bool has_blk, bool index) {
  return arrs_is_hash(recv) ? hsh_use(sh, name, n, k, has_blk) : arrs_use(sh, name, n, k, has_blk, index);
}
ArrUse arrs_use(const Shared &sh, const std::string &name, unsigned n, unsigned k, bool has_blk, bool index) {
  static const std::set<std::string> pure = {
      "size", "length", "empty?", "include?", "member?", "==", "!=", "eql?", "equal?", "hash", "inspect", "to_s", "join", "nil?",
      "is_a?", "kind_of?", "instance_of?", "respond_to?", "frozen?", "class", "object_id", "!", "sort", "reverse", "uniq", "compact",
      "dup", "clone", "+", "-", "&", "|", "*", "<=>", "slice", "take", "drop", "values_at", "zip", "to_h", "rotate", "pack", "assoc",
      "rassoc", "flatten", "shuffle", "minmax", "tally", "count", "any?", "all?", "none?", "one?", "sum", "inject", "reduce", "===",
      "min", "max", "first", "last", "pop", "shift", "[]", "at"};
  // (without a block these give an Enumerator, which holds the Array)
  static const std::set<std::string> pure_blk = {"map", "collect", "select", "filter", "reject", "find", "detect", "find_all",
                                                 "flat_map", "collect_concat", "group_by", "partition", "sort_by", "min_by",
                                                 "max_by", "take_while", "drop_while", "bsearch"};
  static const std::set<std::string> self_blk = {"each", "each_index", "each_with_index", "reverse_each", "keep_if", "delete_if"};
  static const std::set<std::string> self0 = {"freeze", "to_a", "to_ary", "itself", "sort!", "reverse!", "shuffle!", "clear"};
  static const std::set<std::string> self_nil_blk = {"select!", "filter!", "reject!"};
  static const std::set<std::string> push = {"push", "append", "<<", "unshift", "prepend"};
  if (k != 0 || n == 15 || !arrs_core_name(sh, name)) return kArrLose;
  if (!has_blk) {
    if ((name == "[]" || name == "at" || name == "delete_at" || name == "fetch") && n == 1 && index) return kArrElem;
    if ((name == "first" || name == "last" || name == "pop" || name == "shift" || name == "sample" || name == "min" ||
         name == "max") && n == 0)
      return kArrElem;
    if (name == "delete" && n == 1) return kArrElem;
    if (push.count(name) != 0) return kArrPush;
    if (name == "insert" && n >= 1 && index) return kArrInsert;
    if (name == "fill" && n == 1) return kArrPush;
    if ((name == "concat" && n >= 1) || (name == "replace" && n == 1)) return kArrConcat;
    if (self0.count(name) != 0 && n == 0) return kArrSelf;
    if ((name == "uniq!" || name == "compact!") && n == 0) return kArrSelfNil;
    if ((name == "index" || name == "find_index" || name == "rindex") && n == 1) return kArrPure;
  } else {
    if (self_blk.count(name) != 0 && n == 0) return kArrSelf;
    if (self_nil_blk.count(name) != 0 && n == 0) return kArrSelfNil;
    if (pure_blk.count(name) != 0 && n == 0) return kArrPure;
    if ((name == "index" || name == "find_index" || name == "rindex") && n == 0) return kArrPure;
    if (name == "each_with_object" && n == 1) return kArrPure;  // (it gives its argument back)
  }
  if (pure.count(name) != 0 && (!has_blk || name == "count" || name == "any?" || name == "all?" || name == "none?" ||
                                name == "one?" || name == "sum" || name == "inject" || name == "reduce" || name == "sort" ||
                                name == "min" || name == "max" || name == "uniq" || name == "zip"))
    return kArrPure;
  return kArrLose;
}
const std::vector<std::vector<bool>> &arrs_liveness(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns);

// from: the facts of the instructions from that index on alone, for a tail of insns that only ver's seeds enter (a copy
// ver_version appended: no instruction before it jumps or falls into it). The instructions of the tail are taken in the
// order the whole body's pass takes them, so their facts are the same; the others have none. insns may then be that tail
// after one instruction that stands for the others: a jump out of it has no target here, and an edge to none is dropped.
TypeFacts type_facts_raw(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, bool no_complex, const VerFacts *ver,
                         const RegFacts *seed, std::vector<bool> *reached_out, std::size_t from = 0) {
  using Facts = RegFacts;
  const std::size_t n = insns.size();
  if (n == 0) return {};
  const PcIndex index(insns);
  const std::set<std::size_t> landing = landing_pcs(irep, insns);  // (a MOVE before a send reaches it only on a fallthrough)
  // what every entry of the body starts with: self (register 0) when the body is a class's instance method. Self does not
  // change in a frame, so this holds at a pc that starts with nothing else proved too.
  RegFacts entry0;
  int self_kind = kTyNone;
  if (const auto sf = g_self_fact.find(&irep); sf != g_self_fact.end()) self_kind = sf->second;
  else if (const auto bs = g_flow.block_self.find(&irep); g_flow.on && bs != g_flow.block_self.end()) self_kind = bs->second;
  if (self_kind != kTyNone) entry0[0] = self_kind;
  // TYPE_FLOW's parameters: such a body has required ones only, so its ENTER has one successor
  const auto flow_params = g_flow.on ? g_flow.params.find(&irep) : g_flow.params.end();
  const bool one_entry = seed != nullptr || flow_params != g_flow.params.end();
  // the registers a nested block may set (SETUPVAR's register, of any level)
  std::set<std::uint32_t> captured;
  std::function<void(const mrb::Irep &)> scan = [&](const mrb::Irep &ir) {
    for (const mrb::Irep &child : ir.reps) {
      for (const mrb::Insn &in : decode_lowered(child)) {
        if (in.op == mrb::OP_SETUPVAR) captured.insert(in.args.at(1));
      }
      scan(child);
    }
  };
  scan(irep);
  // ARRAY_ELEMS: while the sites' kinds are being found, a kind dropped from a register that is read later loses its site.
  // (MRBBC_FLOW_STATS: which of the rules below lost a site, by its number in this function)
  auto arrs_lose_in = [&](int k, int rule) {
    if (g_arrs.stats) g_arrs.op = "facts, rule " + std::to_string(rule);
    arrs_lose(k);
  };
  bool arrs = g_arrs.on && !g_arrs.frozen && g_report == nullptr;
  if (arrs) {
    bool has_container = false;
    for (const mrb::Insn &in : insns) {
      if (in.op == mrb::OP_ARRAY || in.op == mrb::OP_ARRAY2 || in.op == mrb::OP_HASH) {
        has_container = true;
        break;
      }
    }
    // (STRUCT_FLOW: a struct's class may reach any body)
    if (!has_container && g_sflow.classes.empty()) arrs = false;
  }
  const std::vector<std::vector<bool>> *alive = arrs ? &arrs_liveness(irep, insns) : nullptr;
  auto arrs_live = [&](std::size_t j, std::uint32_t r) {
    return alive == nullptr || r >= (*alive)[j].size() || (*alive)[j][r];
  };
  // A literal of thousands of elements (mrbc_rb's extended registers) has a register with a kind per element, and a table of them
  // per instruction: gigabytes. Of a body that large only the first registers have facts; the others are as any unknown value.
  constexpr std::uint32_t kFactRegs = 256;
  const bool few_regs = irep.nregs > kFactRegs && n * irep.nregs > (std::size_t{1} << 24);
  // the pcs that start with nothing proved
  std::set<std::size_t> top;
  for (const mrb::Catch &h : irep.catches) {
    top.insert(h.target);
    // (a rescue's range is entered and left as any code is; an ensure's clause may run on the way out of its own)
    if (h.type != 0) {
      top.insert(h.begin);
      top.insert(h.end);
    }
  }
  for (std::size_t i = 0; i < n; ++i) {
    const mrb::Insn &in = insns[i];
    // (a JMPUW that leaves a handler's range starts its target with nothing proved, as any edge between ranges does: merge.
    // One that leaves none, a `next` or a `break` of a plain loop, runs no ensure on its way and is a jump)
    if (in.op == mrb::OP_ENTER && !one_entry) {
      for (std::size_t j = i + 1; j < n; ++j) {
        top.insert(insns[j].pc);
        if (insns[j].op != mrb::OP_JMP) break;
      }
    }
  }
  // the ensure ranges a pc is in: an edge between pcs of different ones starts its target with nothing proved (the clause
  // may run on the way). A rescue's range has no such edge: only a raise leaves it otherwise, to its handler.
  auto ranges = [&](std::size_t pc) {
    std::vector<std::size_t> r;
    for (std::size_t k = 0; k < irep.catches.size(); ++k) {
      if (irep.catches[k].type != 0 && irep.catches[k].begin <= pc && pc < irep.catches[k].end) r.push_back(k);
    }
    return r;
  };
  // The meet of two instance facts: an instance of A on one path and of B on another is an instance of their lowest
  // common ancestor (single inheritance; both chains exact in the gate). unique_method_on still refuses a name with
  // more than one definition, so binding through the ancestor never skips an override.
  auto join = [&](int a, int b) { return ty_join(a, b); };
  auto kind_of = [](const Facts &f, std::uint32_t r) {
    const auto it = f.find(r);
    return it == f.end() ? static_cast<int>(kTyNone) : it->second;
  };
  // the kind of A OP B for + - * / (kTyNone: nothing proved)
  auto arith = [&](int A, int B) {
    if (A == kTyBot || B == kTyBot) return static_cast<int>(kTyBot);
    if (A == kTyFlt && (ty_num(B) || no_complex)) return static_cast<int>(kTyFlt);
    if (B == kTyFlt && ty_num(A)) return static_cast<int>(kTyFlt);
    if (ty_num(A) && ty_num(B)) return static_cast<int>(kTyInt);
    return static_cast<int>(kTyNone);
  };
  auto small = [](long long v) { return !word_layout() || (small_min() <= v && v <= small_max()); };
  std::vector<bool> reached(n, false), forced(n, false);
  std::vector<Facts> in_facts(n);
  // the entries: the first instruction and every pc that starts with nothing proved (a handler, an entry ENTER picks),
  // so that what follows them is joined in even where no modeled edge reaches them
  std::vector<std::size_t> work;
  if (from == 0) {
    work.push_back(0);
    reached[0] = true;
    in_facts[0] = entry0;
  }
  for (std::size_t i = 0; i < n; ++i) {
    forced[i] = top.count(insns[i].pc) != 0;
    if (forced[i] && !reached[i] && i >= from) {
      reached[i] = true;
      in_facts[i] = entry0;
      work.push_back(i);
    }
  }
  if (ver != nullptr) {
    for (const auto &e : ver->seeds) {
      if (e.first >= n || e.first < from || reached[e.first]) continue;
      reached[e.first] = true;
      in_facts[e.first] = e.second;
      work.push_back(e.first);
    }
  }
  // a + - * of a versioned loop's copy whose slow path leaves the copy: two small integers give one where it stays
  auto stays_small = [&](std::size_t i, int A, int B) {
    return ver != nullptr && A == kTySmall && B == kTySmall && ver->exits.count(i) != 0;
  };
  // (with no ensure, no pc is in a range: ranges gives nothing for every pc)
  const bool has_ensure = std::any_of(irep.catches.begin(), irep.catches.end(), [](const mrb::Catch &h) { return h.type != 0; });
  auto merge = [&](std::size_t from_pc, std::size_t to_pc, const Facts &f) {
    const std::size_t j = index.find(to_pc);
    if (j == PcIndex::npos || j < from) return;
    const bool force = forced[j] || (has_ensure && ranges(from_pc) != ranges(to_pc));
    if (arrs) {
      // (what the join below does not see: a kind of f the target drops, or never had)
      for (const auto &e : f) {
        if (arrs_class(e.second) >= 0 && arrs_live(j, e.first) && (force || (reached[j] && in_facts[j].count(e.first) == 0)))
          arrs_lose_in(e.second, 1);
      }
      for (const auto &e : in_facts[j]) {
        if (force && reached[j] && arrs_class(e.second) >= 0 && arrs_live(j, e.first)) arrs_lose_in(e.second, 2);
      }
    }
    if (!reached[j]) {
      reached[j] = true;
      in_facts[j] = force ? entry0 : f;
      work.push_back(j);
      return;
    }
    if (force) {
      if (entry0 != in_facts[j]) {
        in_facts[j] = entry0;
        work.push_back(j);
      }
      return;
    }
    // The join with what the target has, register by register in the target's order (the same joins as ever, in the same
    // order: one of two sites' kinds changes the sites). Both are in register order, so f is read along with the target,
    // and nothing is copied while the join leaves the target's facts as they are, as most arrivals after the first do:
    // joined is made from the first register whose fact changes or goes.
    const Facts &cur = in_facts[j];
    Facts joined;
    bool differs = false;
    auto fi = f.begin();
    for (auto ci = cur.begin(); ci != cur.end(); ++ci) {
      const auto &e = *ci;
      while (fi != f.end() && fi->first < e.first) ++fi;
      const int fk = fi != f.end() && fi->first == e.first ? fi->second : static_cast<int>(kTyNone);  // (kind_of(f, e.first))
      bool keep = false;
      int k = kTyNone;
      // (a site's kind in a register nothing reads again is dropped, not joined: the join would lose the site)
      if (!(arrs && !arrs_live(j, e.first) && (arrs_class(e.second) >= 0 || arrs_class(fk) >= 0))) {
        k = join(e.second, fk);
        keep = k != kTyNone;
      }
      if (!differs) {
        if (keep && k == e.second) continue;
        differs = true;
        joined.reserve(cur.size());
        joined.insert(cur.begin(), ci);
      }
      if (keep) joined[e.first] = k;
    }
    if (differs) {
      in_facts[j] = std::move(joined);
      work.push_back(j);
    }
  };
  // (asked at every send: the program's set of names does not change here)
  const bool no_mm = g_flow_sh == nullptr || g_flow_sh->defined.count("method_missing") == 0;
  Facts f;  // (one array for every instruction's facts: the copy below reuses its room)
  while (!work.empty()) {
    const std::size_t i = work.back();
    work.pop_back();
    const mrb::Insn &in = insns[i];
    f = in_facts[i];
    const std::uint32_t a = in.args.empty() ? 0 : in.args[0];
    auto forget_captured = [&] {
      for (std::uint32_t r : captured) f.erase(r);
    };
    auto arrs_lose_all = [&] {
      for (const auto &e : f) arrs_lose_in(e.second, 3);
    };
    auto forget_from = [&](std::uint32_t r0) {
      f.erase(f.lower_bound(r0), f.end());
    };
    long long v = 0;
    bool ends = false;
    bool enters = false;  // (the body's ENTER, with its parameters' kinds)
    if (ext_prefix(in)) {
    } else if (loadi_value(in, v)) {
      f[a] = kTySmall;
    } else if (in.op == mrb::OP_LOADI8 || in.op == mrb::OP_LOADINEG || in.op == mrb::OP_LOADI16 ||
               in.op == mrb::OP_LOADI32) {
      f[a] = kTyInt;  // outside the layout's small range
    } else if (in.op == mrb::OP_LOADTRUE || in.op == mrb::OP_LOADFALSE) {
      f[a] = kTyBool;
    } else if (in.op == mrb::OP_LOADSELF) {
      f.erase(a);
      if (self_kind != kTyNone) f[a] = self_kind;
    } else if (in.op == mrb::OP_LOADL) {
      f.erase(a);
      if (in.args.at(1) < irep.pool.size()) {
        const mrb::Pool &k = irep.pool[in.args.at(1)];
        if (k.kind == mrb::Pool::Kind::Float) f[a] = kTyFlt;
        else if (k.kind == mrb::Pool::Kind::Int) f[a] = small(k.i) ? kTySmall : kTyInt;
        else if (k.kind == mrb::Pool::Kind::BigInt) f[a] = kTyInt;
      }
    } else if (in.op == mrb::OP_MOVE) {
      const int k = kind_of(f, in.args.at(1));
      if (k != kTyNone) f[a] = k;
      else f.erase(a);
    } else if (in.op == mrb::OP_LOADNIL) {
      f[a] = kTyNil;
    } else if (in.op == mrb::OP_LOADSYM || in.op == mrb::OP_GETUPVAR || in.op == mrb::OP_AREF ||
               in.op == mrb::OP_BLOCK || in.op == mrb::OP_LAMBDA) {
      f.erase(a);  // runs no program code: only the written register changes
      if (in.op == mrb::OP_AREF && g_flow.on && g_flow_sh != nullptr) {
        if (const int k = flow_unpack_kind(*g_flow_sh, irep, insns, i, landing, captured, in_facts); k != kTyNone) f[a] = k;
      }
      // BLOCK_UPVARS: a register of the body this block is in, as it is while the builtin the block was given to runs it
      if (in.op == mrb::OP_GETUPVAR && g_arrs.on && in.args.at(2) == 0) {
        const auto up = g_arrs.upval.find({&irep, in.args.at(1)});
        if (up != g_arrs.upval.end() && up->second != kTyNone) f[a] = up->second;
      }
    } else if (in.op == mrb::OP_GETGV) {
      f.erase(a);
      if (in.args.at(1) < irep.syms.size()) {
        const auto gv = g_global_val_pool.find(sym_at(irep, in.args.at(1), in.pc));
        if (gv != g_global_val_pool.end() && gv->second != kTyNone) f[a] = gv->second;
      }
    } else if (in.op == mrb::OP_GETIV) {
      f.erase(a);
      const auto sf = g_self_fact.find(&irep);
      if (sf != g_self_fact.end() && g_init_ireps.count(&irep) == 0 && in.args.at(1) < irep.syms.size()) {
        const int id = (sf->second - kTyObj) / 2;
        const auto iv = g_ivar_pool.find({id, sym_at(irep, in.args.at(1), in.pc)});
        if (iv != g_ivar_pool.end() && iv->second != kTyNone) f[a] = iv->second;
        // (ARRAY_ELEMS: the pool proves an Array there and never nil; the flow has its site)
        // (kTyBot while the flow has seen no store yet: the pool's kTyArr would meet the site later and lose it)
        if (g_arrs.on && g_flow.on && (kind_of(f, a) == kTyArr || kind_of(f, a) == kTyHsh) && ty_is_inst(self_kind)) {
          const int fk = flow_ivar((self_kind - kTyObj) / 2, sym_at(irep, in.args.at(1), in.pc));
          if (const int c = arrs_class(fk); c >= 0 && arrs_plain(fk) == kind_of(f, a)) f[a] = kTyArrS + c;
          else if (ty_strip_nil(fk) == kTyBot) f[a] = kTyBot;
        }
      }
      if (g_flow.on && f.count(a) == 0 && ty_is_inst(self_kind) && in.args.at(1) < irep.syms.size()) {
        const int k = flow_ivar((self_kind - kTyObj) / 2, sym_at(irep, in.args.at(1), in.pc));
        // (initialize reads it before it is set, too)
        // (a body an initialize runs reads nil until the variable is set: INIT_HELPERS knows where it is)
        bool unset = g_flow.init.count(&irep) != 0;
        if (const auto walked = g_flow.init_read.find(&irep); unset && walked != g_flow.init_read.end())
          unset = walked->second.count(in.pc) != 0;
        if (k != kTyNone) f[a] = unset ? ty_maybe(k) : k;
      }
    } else if (in.op == mrb::OP_STRING || in.op == mrb::OP_FSTRING) {
      f[a] = kTyStr;
    } else if (in.op == mrb::OP_ARRAY || in.op == mrb::OP_ARRAY2) {
      f[a] = arrs_site(irep, in.pc);  // a fresh literal: exactly class Array (EXACT_CORE_ARMS; ARRAY_ELEMS: of its site)
    } else if (in.op == mrb::OP_HASH) {
      f[a] = arrs_site(irep, in.pc, true);  // (ARRAY_ELEMS: of its site)
    } else if (in.op == mrb::OP_RANGE_INC || in.op == mrb::OP_RANGE_EXC) {
      if (!ty_num(kind_of(f, a)) || !ty_num(kind_of(f, a + 1))) forget_captured();
      f[a] = kTyRng;
    } else if (in.op == mrb::OP_NOP || is_jump_op(in.op) || in.op == mrb::OP_SETIV || in.op == mrb::OP_SETGV ||
               in.op == mrb::OP_SETUPVAR) {
    } else if (arith_op(in.op) || comparison_op(in.op)) {
      const int A = kind_of(f, a), B = kind_of(f, a + 1);
      if ((!ty_num(A) && A != kTyBot) || (!ty_num(B) && B != kTyBot)) forget_captured();
      const bool math = arith_op(in.op);
      int r = stays_small(i, A, B) ? kTySmall : math ? arith(A, B) : kTyNone;
      if (r == kTyNone && math && g_flow.on && g_flow_sh != nullptr && (ty_has_nil(A) || ty_has_nil(B)))
        r = flow_nil_arith(*g_flow_sh, in.op == mrb::OP_ADD ? "+" : in.op == mrb::OP_SUB ? "-" : in.op == mrb::OP_MUL ? "*" : "/",
                           A, B, arith);
      if (r == kTyNone && !math && g_flow.on && g_flow_sh != nullptr)
        r = flow_compare_result(*g_flow_sh, in.op == mrb::OP_EQ ? "==" : in.op == mrb::OP_LT ? "<" : in.op == mrb::OP_LE ? "<=" : in.op == mrb::OP_GT ? ">" : ">=", A, B);
      // CORE_RESULTS for Array#*: exactly an Array times an Integer is a new Array
      if (r == kTyNone && in.op == mrb::OP_MUL && g_flow.on && g_flow_core_results && g_flow_sh != nullptr &&
          (B == kTyInt || B == kTySmall) && (A == kTyArr || (arrs_class(A) >= 0 && !ty_has_nil(A) && arrs_plain(A) == kTyArr)) &&
          arrs_core_name(*g_flow_sh, "*"))
        r = kTyArr;
      if (r != kTyNone) f[a] = r;
      else f.erase(a);
    } else if (in.op == mrb::OP_ADDI || in.op == mrb::OP_SUBI || in.op == mrb::OP_ADDILV || in.op == mrb::OP_SUBILV) {
      const int A = kind_of(f, a);
      if (!ty_num(A) && A != kTyBot) forget_captured();
      if (in.op == mrb::OP_ADDILV || in.op == mrb::OP_SUBILV) f.erase(in.args.at(1));
      int r = stays_small(i, A, kTySmall) ? kTySmall : arith(A, kTySmall);
      if (r == kTyNone && g_flow.on && g_flow_sh != nullptr && ty_has_nil(A))
        r = flow_nil_arith(*g_flow_sh, in.op == mrb::OP_ADDI || in.op == mrb::OP_ADDILV ? "+" : "-", A, kTySmall, arith);
      if (r != kTyNone) f[a] = r;
      else f.erase(a);
    } else if ((in.op == mrb::OP_SEND || in.op == mrb::OP_SEND0) && g_sflow.new_sites.count({&irep, in.pc}) != 0) {
      // STRUCT_FLOW: a followed Struct class's `new`
      const int k = struct_kind(g_sflow.new_sites.at({&irep, in.pc}));
      forget_captured();
      forget_from(a);
      if (k != kTyNone) f[a] = k;
    } else if ((is_send(in.op) || in.op == mrb::OP_GETIDX || in.op == mrb::OP_GETIDX0 || in.op == mrb::OP_SETIDX) &&
               in.op != mrb::OP_SSEND && in.op != mrb::OP_SSEND0 && in.op != mrb::OP_SSENDB && in.op != mrb::OP_SUPER &&
               g_flow_sh != nullptr &&
               struct_of(kind_of(f, in.op == mrb::OP_GETIDX0 ? in.args.at(1) : a)) >= 0 &&
               struct_send(*g_flow_sh, irep, insns, i, kind_of(f, in.op == mrb::OP_GETIDX0 ? in.args.at(1) : a)).handled) {
      // STRUCT_FLOW: a member read or written, and the builtins that keep the instance in view (struct_send)
      const int recv_k = kind_of(f, in.op == mrb::OP_GETIDX0 ? in.args.at(1) : a);
      const StructSend how = struct_send(*g_flow_sh, irep, insns, i, recv_k);
      int result = kTyNone;
      if (how.use == kStRead && how.member >= 0) result = struct_member_kind(struct_of(recv_k), static_cast<std::size_t>(how.member));
      else if (how.use == kStWrite) result = kind_of(f, how.value);
      else if (how.use == kStSelf) result = ty_strip_nil(recv_k);
      forget_captured();
      if (in.op == mrb::OP_GETIDX0) {
        f.erase(a);
        f.erase(a + 1);
      } else {
        forget_from(a);
      }
      if (result != kTyNone && in.op != mrb::OP_SETIDX) f[a] = result;
    } else if ((in.op == mrb::OP_SEND || in.op == mrb::OP_SEND0 || in.op == mrb::OP_SENDB) && g_new_safe &&
               (ty_is_cls(kind_of(f, a)) || ty_is_cls_sub(kind_of(f, a))) && sym_at(irep, in.args[1], in.pc) == "new") {
      // Class#new of a class object: an instance of that class (see type_class_prepare), of exactly it when neither
      // `new` nor `allocate` is the program's anywhere. (CLASS_JOIN: of the class or one below it.)
      const bool sub = ty_is_cls_sub(kind_of(f, a));
      const int id = sub ? kind_of(f, a) - kTyClsSub : (kind_of(f, a) - kTyObj - 1) / 2;
      forget_captured();
      forget_from(a);
      f[a] = g_new_exact && !sub ? ty_inst_x(id) : ty_inst(id);
    } else if (is_send(in.op) || in.op == mrb::OP_GETIDX || in.op == mrb::OP_SETIDX) {
      const bool has_blk = in.op == mrb::OP_SENDB || in.op == mrb::OP_SSENDB;
      const bool self_send = in.op == mrb::OP_SSEND || in.op == mrb::OP_SSEND0 || in.op == mrb::OP_SSENDB;
      int recv_k = self_send ? self_kind : kind_of(f, a);
      if (struct_of(recv_k) >= 0) recv_k = kTyNone;  // (STRUCT_FLOW: a struct's instance is nothing to the rules below)
      const std::string sname =
          (in.op != mrb::OP_GETIDX && in.op != mrb::OP_SETIDX && in.args.at(1) < irep.syms.size())
              ? sym_at(irep, in.args.at(1), in.pc)
              : std::string();
      const int index_k = kind_of(f, a + 1);
      // (the count of positional arguments, -1 with a splat or keywords: flow_result's RUNTIME_READERS)
      const bool send0 = in.op == mrb::OP_SEND0 || in.op == mrb::OP_SSEND0;
      const long flow_argc = !is_send(in.op) ? -1 : send0 ? 0
                             : (in.args.at(2) >> 4) != 0 || (in.args[2] & 0x0f) == 15 ? -1 : static_cast<long>(in.args[2] & 0x0f);
      forget_captured();
      forget_from(a);
      // x.m1 with x copied from the local L just before (MOVE): when m1 returns, L holds an instance of m1's one class
      // (call_facts_prepare). Only a send with no arguments and no block, so no argument or block runs first.
      if (g_call_facts && (in.op == mrb::OP_SEND || in.op == mrb::OP_SEND0) && i > 0 && insns[i - 1].op == mrb::OP_MOVE &&
          insns[i - 1].args.at(0) == a && insns[i - 1].args.at(1) != a && landing.count(in.pc) == 0 &&
          (in.op == mrb::OP_SEND0 || (in.args.size() > 2 && (in.args.at(2) & 0xff) == 0)) &&
          captured.count(insns[i - 1].args.at(1)) == 0 && g_cf_answer.count(sname) != 0)
        f[insns[i - 1].args.at(1)] = g_cf_answer.at(sname);
      // (METHOD_MISSING: a receiver that answers no method of the name may give anything, whatever the one method of it returns)
      if (!has_blk && !sname.empty() && (no_mm || (g_flow.on && !flow_mm_reach(*g_flow_sh, recv_k, sname)))) {
        const int cid = ty_is_inst(recv_k) ? (recv_k - kTyObj) / 2 : ty_is_inst_x(recv_k) ? inst_x_id(recv_k) : -1;
        if (cid >= 0) {
          const auto cr = g_class_ret_fact.find({cid, sname});
          if (cr != g_class_ret_fact.end() && cr->second != kTyNone) f[a] = cr->second;
        }
        if (f.count(a) == 0) {
          const auto ur = g_unique_ret_fact.find(sname);
          if (ur != g_unique_ret_fact.end() && ur->second != kTyNone) f[a] = ur->second;
        }
        if (g_flow.on && f.count(a) == 0) {
          const int k = flow_result(*g_flow_sh, recv_k, sname, flow_argc);
          if (k != kTyNone) f[a] = k;
          else if (const int c = flow_core_result(*g_flow_sh, recv_k, sname, flow_argc, index_k); c != kTyNone) f[a] = c;
          else if (const int u = flow_unpack1_kind(*g_flow_sh, irep, insns, i, landing, recv_k); u != kTyNone) f[a] = u;
          else if (flow_argc == 1) {
            if (const int b = flow_int_op(*g_flow_sh, sname, insns, landing, i, recv_k, index_k); b != kTyNone) f[a] = b;
          }
        } else if (g_flow.on && g_arrs.on && (kind_of(f, a) == kTyArr || kind_of(f, a) == kTyHsh)) {
          // (ARRAY_ELEMS: a pool proves an Array or a Hash and never nil; the flow has its site)
          const int fk = flow_result(*g_flow_sh, recv_k, sname, flow_argc);
          if (const int c = arrs_class(fk); c >= 0 && arrs_plain(fk) == kind_of(f, a)) f[a] = kTyArrS + c;
          else if (ty_strip_nil(fk) == kTyBot) f[a] = kTyBot;
        }
      }
      // ARRAY_NEW: `Array.new` of the core's Array gives exactly an Array (of the site, which type flow follows)
      if (g_flow.on && flow_array_new(irep, insns, i)) f[a] = arrs_site(irep, in.pc);
      // freeze of an Array, a String or a Hash itself gives it back (`TABLE = [...].freeze` is then an Array to its readers)
      if (in.op == mrb::OP_SEND0 && sname == "freeze" && f.count(a) == 0 && g_flow_sh != nullptr &&
          (recv_k == kTyArr || recv_k == kTyStr || recv_k == kTyHsh) && g_flow_sh->native_names.count("freeze") == 0 &&
          core_freeze_ok(*g_flow_sh))
        f[a] = recv_k;
      // (STRUCT_FLOW: what a push on a receiver not known yet gives is not known yet either: the next push of a chain would
      // otherwise lose a struct it stores, for good)
      if (recv_k == kTyBot && !g_arrs.frozen && !g_sflow.classes.empty() && (sname == "<<" || sname == "push" || sname == "concat" || struct_member_name(sname)))
        f[a] = kTyBot;
      // (and a member of what is nil so far, an element not stored yet: the send raises)
      if (recv_k == kTyNil && !g_arrs.frozen && g_sflow.nil_free.count(sname) != 0) f[a] = kTyBot;
      // ARRAY_ELEMS: the builtin's result on an Array of a site (arrs_use; type_flow_prepare has the stores)
      if (g_arrs.on && !self_send && in.op != mrb::OP_SUPER && arrs_class(recv_k) >= 0 && struct_of(recv_k) < 0 &&
          g_flow_sh != nullptr) {
        const bool zero = in.op == mrb::OP_SEND0;
        const unsigned c = in.op == mrb::OP_GETIDX ? 1 : in.op == mrb::OP_SETIDX ? 2 : zero ? 0 : in.args.at(2);
        const std::string name = in.op == mrb::OP_GETIDX ? "[]" : in.op == mrb::OP_SETIDX ? "[]=" : sname;
        const int plain = ty_strip_nil(recv_k);
        f.erase(a);
        switch (site_use(*g_flow_sh, recv_k, name, c & 0x0f, (c >> 4) & 0x0f, has_blk,
                         ty_num(struct_elems(recv_k) ? ty_strip_nil(index_k) : index_k))) {
          case kArrElem:
            if (const int e = arrs_read(recv_k); e != kTyNone) f[a] = e;
            break;
          case kArrSelf: f[a] = recv_k; break;
          case kArrSelfNil: f[a] = ty_maybe(plain); break;
          // (STRUCT_FLOW: the Array a push gives back is the receiver itself, followed: a chain of pushes stores structs)
          case kArrPush: case kArrInsert: case kArrConcat: f[a] = g_sflow.classes.empty() ? plain : recv_k; break;
          default: break;
        }
        // CORE_RESULTS: a builtin the flow keeps no view of still has its line's kind (size, length of an Array of a site)
        if (f.count(a) == 0 && !has_blk && !sname.empty() && (no_mm || (g_flow.on && !flow_mm_reach(*g_flow_sh, recv_k, sname))))
          if (const int cr = flow_core_result(*g_flow_sh, recv_k, sname, flow_argc, index_k); cr != kTyNone) f[a] = cr;
        if (in.op == mrb::OP_SETIDX) f.erase(a);
      }
      // MAP_SITES: the new Array of a literal's map, of its own site
      if (g_flow.on && g_arrs.on && g_flow_sh != nullptr && flow_map_site(*g_flow_sh, irep, insns, landing, i))
        f[a] = arrs_site(irep, in.pc);
    } else if (in.op == mrb::OP_GETCONST) {
      forget_captured();
      f.erase(a);
      if (const auto cf = g_const_fact.find({&irep, in.pc}); cf != g_const_fact.end()) {
        f[a] = cf->second;
      } else if (in.args.at(1) < irep.syms.size()) {
        const auto cv = g_const_val_pool.find(sym_at(irep, in.args.at(1), in.pc));
        if (cv != g_const_val_pool.end() && cv->second != kTyNone) f[a] = cv->second;
      }
    } else if (in.op == mrb::OP_GETMCNST) {
      // R[a] = R[a]::member: a class or module object of the base threads to the nested class's, when the member
      // table proves it
      forget_captured();
      const int bk = kind_of(f, a);
      f.erase(a);
      if (ty_is_cls(bk) || ty_is_mod(bk)) {
        const int id = ty_is_cls(bk) ? (bk - kTyObj - 1) / 2 : bk - kTyModBase;
        if (id >= 0 && static_cast<std::size_t>(id) < g_fact_classes.size()) {
          const std::string &base = g_fact_classes[static_cast<std::size_t>(id)];
          const std::string member = sym_at(irep, in.args[1], in.pc);
          if (const auto it = g_const_member.find({base, member}); it != g_const_member.end()) {
            f[a] = ty_cls(fact_class(it->second));
          } else if (const auto mt = g_const_member_mod.find({base, member}); mt != g_const_member_mod.end()) {
            f[a] = ty_mod(fact_class(mt->second));
          } else if (kCoreSuper.count(base) == 0) {
            // a value constant of a program's class or module: as a bare read of the name (g_const_val_pool), which the
            // lookup from the base ends at too
            const auto cv = g_const_val_pool.find(member);
            if (cv != g_const_val_pool.end() && cv->second != kTyNone) f[a] = cv->second;
          }
        }
      }
    } else if (in.op == mrb::OP_STRCAT) {
      forget_captured();
      f[a] = kTyStr;
    } else if (in.op == mrb::OP_GETCV || in.op == mrb::OP_GETSV) {
      forget_captured();
      f.erase(a);
    } else if (ends_op(in.op)) {
      ends = true;
    } else if (in.op == mrb::OP_ENTER && seed != nullptr && i == 0) {
      enters = true;
      f = *seed;
      f.insert(entry0.begin(), entry0.end());
      if (flow_params != g_flow.params.end()) {
        for (std::size_t p = 0; p < flow_params->second.size(); ++p) {
          if (flow_params->second[p] != kTyNone) f.emplace(static_cast<std::uint32_t>(p + 1), flow_params->second[p]);
        }
      }
    } else if (in.op == mrb::OP_ENTER) {
      enters = i == 0 && one_entry;
      f = entry0;
      if (flow_params != g_flow.params.end() && i == 0) {
        for (std::size_t p = 0; p < flow_params->second.size(); ++p) {
          if (flow_params->second[p] != kTyNone) f[static_cast<std::uint32_t>(p + 1)] = flow_params->second[p];
        }
      }
    } else if (in.op == mrb::OP_GETIDX0) {
      // R[a] = R[b][0], with R[a+1] as its scratch: a `[]` of the program's may run
      const int recv_k = kind_of(f, in.args.at(1));
      forget_captured();
      f.erase(a);
      f.erase(a + 1);
      if (g_arrs.on && arrs_class(recv_k) >= 0 && g_flow_sh != nullptr &&
          site_use(*g_flow_sh, recv_k, "[]", 1, 0, false, true) == kArrElem) {
        if (const int e = arrs_read(recv_k); e != kTyNone) f[a] = e;
      }
    } else if (in.op == mrb::OP_KARG) {
      f.erase(a);  // (a keyword's value, taken out of the keywords' Hash: of the kind the calls give it, TYPE_FLOW)
      if (g_flow.on) {
        if (const auto kw = g_flow.kw.find(&irep); kw != g_flow.kw.end()) {
          const auto slot = kw->second.find(sym_at(irep, in.args.at(1), in.pc));
          if (slot != kw->second.end() && slot->second != kTyNone) f[a] = slot->second;
        }
      }
    } else if (in.op == mrb::OP_KEY_P) {
      f[a] = kTyBool;
    } else if (in.op == mrb::OP_KEYEND) {
    } else if (in.op == mrb::OP_RAISEIF) {
      f[a] = kTyNil;  // (it goes on only when R[a] holds no exception and no break)
    } else if (in.op == mrb::OP_EXCEPT) {
      f.erase(a);  // (the exception, into R[a])
    } else if (in.op == mrb::OP_RESCUE) {
      f[in.args.at(1)] = kTyBool;  // (R[b] = whether the exception R[a] is one of the class R[b])
    } else if (in.op == mrb::OP_SUPER || in.op == mrb::OP_BLKCALL) {
      // (a call of a method above, or of the frame's block: as a send, with a result of no known kind)
      forget_captured();
      forget_from(a);
    } else if (in.op == mrb::OP_BLKPUSH || in.op == mrb::OP_SYMBOL) {
      f.erase(a);  // (the frame's block, a Symbol: no code runs)
    } else if (in.op == mrb::OP_ARGARY || in.op == mrb::OP_APOST) {
      forget_from(a);  // (the frame's arguments and block, the parts of an Array: registers from R[a] on, and no code runs)
    } else if (in.op == mrb::OP_ARYPUSH) {
      // (values into the Array R[a] the compiler made: no code runs. type_flow_prepare has the stores and the losses of
      // these three, as of any instruction)
    } else if (in.op == mrb::OP_ARYCAT || in.op == mrb::OP_ARYSPLAT) {
      // R[a] becomes an Array: with the elements of R[a+1] added, or of R[a]'s own. What is no Array is asked to_a.
      const int src = ty_strip_nil(kind_of(f, in.op == mrb::OP_ARYCAT ? a + 1 : a));
      if (src != kTyArr && arrs_class(src) < 0) forget_captured();
      const int old = kind_of(f, a);
      if (in.op == mrb::OP_ARYSPLAT || (old != kTyArr && (arrs_class(old) < 0 || ty_has_nil(old)))) f[a] = kTyArr;
    } else {
      if (arrs) arrs_lose_all();
      f.clear();
    }
    if (ver != nullptr && !ver->results.empty()) {
      if (const auto vr = ver->results.find(i); vr != ver->results.end()) {
        if (arrs && arrs_class(kind_of(f, a)) >= 0) arrs_lose_in(kind_of(f, a), 7);
        if (vr->second == kTyNone) f.erase(a);
        else f[a] = vr->second;
      }
    }
    if (few_regs && !f.empty() && f.rbegin()->first >= kFactRegs) {
      const auto from = f.lower_bound(kFactRegs);
      if (arrs) {
        for (auto it = from; it != f.end(); ++it) arrs_lose_in(it->second, 6);
      }
      f.erase(from, f.end());
    }
    if (ends) continue;
    if (in.op == mrb::OP_JMP || in.op == mrb::OP_JMPUW) {
      merge(in.pc, jump_target(in, s16(in.args.at(0))), f);
      continue;
    }
    if (cond_jump(in.op)) {
      // the edge on which the tested value is not nil: it and the local it was copied from just before lose nil
      Facts g = f;
      Facts &some = in.op == mrb::OP_JMPIF ? g : f;
      auto not_nil = [&](std::uint32_t r) {
        const auto it = some.find(r);
        if (it != some.end() && ty_has_nil(it->second)) it->second = ty_strip_nil(it->second);
      };
      not_nil(a);
      if (i > 0 && insns[i - 1].op == mrb::OP_MOVE && insns[i - 1].args.at(0) == a && landing.count(in.pc) == 0 &&
          !forced[i])
        not_nil(insns[i - 1].args.at(1));
      merge(in.pc, jump_target(in, s16(in.args.at(1))), g);
    }
    // (the entries ENTER picks by the count of optional arguments: the jumps after it, and what follows them)
    for (std::size_t j = i + 1; enters && j < n; ++j) {
      merge(in.pc, insns[j].pc, f);
      if (insns[j].op != mrb::OP_JMP) break;
    }
    if (i + 1 < n) merge(in.pc, insns[i + 1].pc, f);
  }
  if (arrs) {
    // a register a block of the body sets, or one a block below its own blocks reads, holds its Array where the facts of that
    // block's body do not have it. (What its own blocks read: BLOCK_UPVARS, type_flow_prepare.)
    std::set<std::uint32_t> shared = captured;
    std::function<void(const mrb::Irep &, std::uint32_t)> reads = [&](const mrb::Irep &ir, std::uint32_t depth) {
      for (const mrb::Irep &child : ir.reps) {
        if (depth >= 1) {
          for (const mrb::Insn &in : decode_lowered(child)) {
            if (in.op == mrb::OP_GETUPVAR && in.args.at(2) == depth) shared.insert(in.args.at(1));
          }
        }
        reads(child, depth + 1);
      }
    };
    if (!irep.reps.empty()) reads(irep, 0);
    for (auto it = g_arrs.unsafe_regs.lower_bound({&irep, 0}); it != g_arrs.unsafe_regs.end() && it->first == &irep; ++it)
      shared.insert(it->second);
    for (std::size_t i = 0; i < n; ++i) {
      for (const auto &e : in_facts[i]) {
        if (arrs_class(e.second) >= 0 && shared.count(e.first) != 0) arrs_lose_in(e.second, 4);
      }
    }
    // a handler starts with nothing proved: what it may read of the registers of its range holds its Array unseen
    for (const mrb::Catch &h : irep.catches) {
      const std::size_t to = index.find(h.target);
      if (to == PcIndex::npos) continue;
      for (std::size_t i = 0; i < n; ++i) {
        if (insns[i].pc < h.begin || insns[i].pc >= h.end) continue;
        for (const auto &e : in_facts[i]) {
          if (arrs_class(e.second) >= 0 && arrs_live(to, e.first)) arrs_lose_in(e.second, 5);
        }
      }
    }
  }
  if (reached_out != nullptr) *reached_out = reached;
  // a forced pc's entry is the body's entry facts (self), the one join it takes: nothing else is proved there. An instruction
  // that is not reached has none.
  return in_facts;
}

// The facts the lowering reads: no register that may hold nil has one
// maybe: the kinds of the registers that hold nil or a value of one kind (NIL_SPLIT reads them)
// sites: the registers that hold (or nil) an Array (1) or a Hash (2) of a site none of whose values left the flow's view
TypeFacts type_facts(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, bool no_complex,
                     const VerFacts *ver = nullptr, const RegFacts *seed = nullptr,
                     TypeFacts *maybe = nullptr, TypeFacts *sites = nullptr, TypeFacts *raw = nullptr, std::size_t from = 0) {
  TypeFacts out = type_facts_raw(irep, insns, no_complex, ver, seed, nullptr, from);
  if (raw != nullptr) *raw = out;  // (as type_facts_raw has them: seed_extras)
  if (maybe != nullptr) maybe->assign(out.size(), {});
  if (sites != nullptr) {
    sites->assign(out.size(), {});
    for (std::size_t i = 0; i < out.size(); ++i) {
      for (const auto &e : out[i]) {
        const int c = arrs_class(e.second);
        if (c >= 0 && !g_arrs.escaped[static_cast<std::size_t>(c)] && struct_of(e.second) < 0)
          (*sites)[i][e.first] = arrs_is_hash(e.second) ? 2 : 1;
      }
    }
  }
  for (std::size_t i = 0; i < out.size(); ++i) {
    RegFacts &f = out[i];
    for (auto it = f.begin(); it != f.end();) {
      // (CLASS_JOIN: the lowering has no use for a class object of one of several classes)
      if (it->second != kTyBot && ty_is_cls_sub(ty_strip_nil(it->second))) {
        it = f.erase(it);
        continue;
      }
      // (ARRAY_ELEMS: a site's Array is an Array to the lowering)
      if (struct_of(it->second) >= 0) {
        it = f.erase(it);  // (STRUCT_FLOW: no struct kind outside the flow)
        continue;
      }
      if (arrs_class(it->second) >= 0) it->second = (ty_has_nil(it->second) ? kTyMaybe : 0) + arrs_plain(it->second);
      if (ty_has_nil(it->second) || it->second == kTyBot) {
        if (maybe != nullptr && it->second != kTyBot && it->second != kTyNil && ty_strip_nil(it->second) != kTyNone)
          (*maybe)[i][it->first] = ty_strip_nil(it->second);
        it = f.erase(it);
      } else {
        ++it;
      }
    }
  }
  return out;
}

int flow_ivar(int id, const std::string &iv);
// A variable that the type flow proves set and no Float in the instances of the class and of its subclasses: an Integer, a
// flag, a String, an Array, an instance. Its slot is read with no test for an unset variable or an unboxed Float.
bool ivar_solid_id(int cid, const std::string &iv) {
  if (!g_flow.on || cid < 0) return false;
  const int k = flow_ivar(cid, iv);
  // (a site's Array or Hash, ARRAY_ELEMS, is an Array or a Hash)
  return k == kTySmall || k == kTyInt || k == kTyBool || k == kTyStr || k == kTyHsh || k == kTyRng || k == kTyArr || ty_is_inst_x(k) ||
         ty_is_inst(k) || (k != kTyBot && !ty_has_nil(k) && arrs_class(k) >= 0);
}
// Whether the body's self is a plain object: an instance of a class the type flow covers (its instances are made by the program
// alone, below Object and through no core class).
bool fe_self_object(const mrb::Irep &irep) {
  const auto sf = g_self_fact.find(&irep);
  return g_flow.on && sf != g_self_fact.end() && ty_is_inst(sf->second) && g_flow.covered.count((sf->second - kTyObj) / 2) != 0;
}

// FAST_ENTRY (not a bc2cpp rule): the start of a method that only reads. Its registers are words in temporaries (no frame, no
// record for the collector), and every test the body's own code makes is made here too: one that fails goes to `bail`, where
// the method starts as if nothing had run. That is sound because nothing has: the fast code writes nothing, calls nothing and
// allocates nothing, so the method's own code sees what a call of it would. No fact of the program is used but the names it
// defines (an operator the program defines is a call) and IVAR_DIRECT's layouts, under the guard the body's own reads have.
// The body: at most kFastEntryMax instructions of register moves, constants (closed ones too), readers of self's variables and of
// other objects', items of Arrays, comparisons, + - * / of small integers, &, |, ^ and >>, jumps, and calls of methods that have
// fast code themselves (fe_function): that code is as free of effects, so a caller that leaves after it has still done nothing.
// A word is made a pointer by `i2p`.
// An empty string: the method has none.
constexpr int kFastEntryMax = 200;
// The fast code of the methods that other fast code calls: a function mrb_mN_fe(self, arguments) of words that returns the
// value, or the word 8 (no value is 8) where the fast code would have left. "" for a method with none.
std::map<int, std::string> g_fe_fns;
std::set<int> g_fe_writes;     // those that write: they take the caller's undo log as a last argument
std::set<int> g_fe_open;       // (being made: a method that calls itself has none)
std::string g_fe_text;         // their definitions (lower_program appends them)
std::string fast_body(Ctx &c, unsigned long req, bool standalone, const std::string &bail, const std::string &logp, bool &writes);
std::map<int, unsigned> g_fe_args;  // (the count of arguments each takes)
bool g_fe_counted = false;  // the entry being made needs no test of the count (a specialized entry: fast_entry_ir)
// FE_INLINE: the fast code being made is a call site's own copy (fe_inline): its registers are the words of the call's vector
// at argv, its value goes to ret and it goes on at the label done
// (ok, self, cref, need: the caller's IVAR_DIRECT guard, the word of its self, its class and the slots the guard counted)
struct FeInline {
  std::string argv, ret, done, ok, self, cref;
  long need = 0;
  bool recv_self = false;  // FE_SELF_SITE: the call's receiver is that self (a call on self of the function's own code)
  std::string gate, gate_ok, gate_cell;  // (FE_GATE: the function's registers and cell, and this site's bit)
  int bit = -1;
};
const FeInline *g_fe_inline = nullptr;
// --world-enter: each method reports its start, so no method's fast code is called but through the method (g_fe_calls false)
std::string fe_function(Shared &sh, int m, unsigned n) {
  if (!g_fe_calls) return {};
  if (const auto it = g_fe_fns.find(m); it != g_fe_fns.end()) return g_fe_args[m] == n ? it->second : std::string();
  if (m < g_method_base || static_cast<std::size_t>(m - g_method_base) >= sh.methods.size() || sh.accessors.count(m) != 0 ||
      !g_fe_open.insert(m).second)
    return {};
  std::string name;
  const mrb::Irep *body = method_body(sh, m);
  if (body != nullptr && sh.pruned.count(body) == 0 && sh.instance_defs.count(body) != 0) {
    // (another count of arguments is the method's own error: not this call's fast code, and no word on the method's)
    std::vector<mrb::Insn> head;
    try {
      head = decode_lowered(*body);
    } catch (const std::exception &) {
    }
    if (head.empty() || head[0].op != mrb::OP_ENTER || head[0].args.at(0) != static_cast<std::uint32_t>(n) << 18) {
      g_fe_open.erase(m);
      return {};
    }
    Ctx fc(sh, *body, Kind::Method, body->nregs);
    fc.next = std::max(fc.next, static_cast<int>(n) + 3);  // (%n+1 is the undo log's)
    bool writes = false;
    const std::string text = fast_body(fc, n, true, "(return (const long 8))", "%" + std::to_string(n + 1), writes);
    if (!text.empty()) {
      name = "mrb_m" + std::to_string(m) + "_fe";
      IrText f;
      f << "(function \"" << name << "\" (ret long) (params";
      for (unsigned i = 0; i <= n; ++i) f << " (param %" << i << " \"a" << i << "\" long)";
      if (writes) {
        f << " (param %" << n + 1 << " \"log\" (ptr unsigned_char))";
        g_fe_writes.insert(m);
      }
      f << ")\n" << text << ")\n";
      g_fe_text += f.str();
    }
  }
  g_fe_open.erase(m);
  g_fe_args[m] = n;
  return g_fe_fns[m] = name;
}

struct RegUse {
  mrb::SmallVec<unsigned, 6> use, def;
  bool all = false, ptr = true;
};

RegUse reg_use(const mrb::Insn &in);  // (below)

// MAP_SITES and ITER_PARAMS (docs/notes/mrbbc-pathb.md, "Type flow"): the instruction that makes register r as instruction j
// reads it, in one straight line (no jump, and no jump's target, between), or npos
std::size_t flow_made_at(const std::vector<mrb::Insn> &insns, const std::set<std::size_t> &landing, std::size_t j, std::uint32_t r) {
  for (std::size_t k = j; k-- > 0;) {
    if (landing.count(insns[k + 1].pc) != 0 || is_jump_op(insns[k].op) || ends_op(insns[k].op)) break;
    const RegUse u = reg_use(insns[k]);
    if (u.all) break;
    if (std::count(u.def.begin(), u.def.end(), r) != 0) return k;
  }
  return static_cast<std::size_t>(-1);
}
// Whether a send of name to a value of the core class cls (one no class of the program's is above) runs the builtin of cls,
// or of a module or class above it, and nothing of the program's
bool flow_class_core(const Shared &sh, const std::string &name, const char *cls) {
  if (sh.top.count(name) != 0) return false;
  const bool native = sh.native_names.count(name) != 0;
  if (!native && sh.defined.count(name) == 0) return true;
  if (native && (!g_no_core_natives || g_no_sym_names)) return false;
  return core_program_free(sh, name, native, true, cls, false, false, true);
}
// NIL_ARITH (docs/notes/mrbbc-pathb.md, "Type flow"): whether a send of name to nil can only raise: nothing of the program's
// or a native's is the name's there, and no method_missing. Then what a maybe:Integer receiver gives is what an Integer gives.
bool flow_nil_lacks(const Shared &sh, const std::string &name) {
  return g_flow_nil_arith && sh.defined.count("method_missing") == 0 && sh.native_names.count("method_missing") == 0 &&
         flow_class_core(sh, name, "NilClass");
}
// NIL_ARITH: the kind of `a + b`, `-`, `*` or `/` where an operand may be nil and the others are numbers. A nil right operand
// of a number's operator raises, and a nil left one does when nil has no method of the name, so the result is that of the
// numbers. With a nil alone (an element not stored yet, in an early round) nothing is given yet. arith: the numbers' rule.
template <class Arith>
int flow_nil_arith(const Shared &sh, const char *name, int a, int b, const Arith &arith) {
  if (!flow_nil_lacks(sh, name)) return kTyNone;
  if (a == kTyNil || b == kTyNil) return g_arrs.frozen ? static_cast<int>(kTyNone) : static_cast<int>(kTyBot);
  const int x = ty_strip_nil(a), y = ty_strip_nil(b);
  return ty_num(x) && ty_num(y) ? arith(x, y) : static_cast<int>(kTyNone);
}
// INT_OPS (docs/notes/mrbbc-pathb.md, "Type flow"): the kind of `x & y`, `|`, `^`, `<<`, `>>` and `%` of an Integer x and an
// Integer y with the builtin: an Integer. Two small integers give a small one by `&`, `|`, `^` and `%`, and a small x by `>>`
// of a literal count of 0 or more. nil has no `<<`, `>>` or `%`, so a maybe:Integer x is an Integer one there (nil & y and
// nil | y are booleans). y may not be nil: `x & nil` is an Integer in mruby, but is not relied on.
int flow_int_op(const Shared &sh, const std::string &name, const std::vector<mrb::Insn> &insns,
                const std::set<std::size_t> &landing, std::size_t i, int recv, int arg) {
  if (!g_flow_int_ops || insns[i].op != mrb::OP_SEND) return kTyNone;
  const bool logic = name == "&" || name == "|" || name == "^";
  if (!logic && name != "<<" && name != ">>" && name != "%") return kTyNone;
  if (recv == kTyBot || arg == kTyBot) return kTyBot;
  const int x = ty_strip_nil(recv);
  // (nil alone, which an element not stored yet reads as in an early round: the send raises, as long as nil lacks the name)
  if (recv == kTyNil && !logic && !g_arrs.frozen && flow_class_core(sh, name, "Integer") && flow_nil_lacks(sh, name)) return kTyBot;
  if ((x != kTyInt && x != kTySmall) || (arg != kTyInt && arg != kTySmall) || !flow_class_core(sh, name, "Integer")) return kTyNone;
  if (ty_has_nil(recv) && (logic || !flow_nil_lacks(sh, name))) return kTyNone;
  const bool small = x == kTySmall && arg == kTySmall;
  if (logic || name == "%") return small ? kTySmall : kTyInt;
  if (name == "<<") return kTyInt;
  long long count = -1;
  const bool literal = i > 0 && landing.count(insns[i].pc) == 0 && loadi_value(insns[i - 1], count) &&
                       insns[i - 1].args.at(0) == insns[i].args.at(0) + 1;
  return x == kTySmall && literal && count >= 0 ? kTySmall : kTyInt;
}

// MAP_SITES: whether the send at i is `map` or `collect`, with no argument and a block written there, of a receiver made
// just before by an Array or a Range literal. The result is then a new Array whose elements are the block's values: a site,
// as a literal's. Not with a `break` in the block, whose value would be the send's. It is decided by the instructions
// alone, so the block's returns know it before the flow knows anything.
bool flow_map_site(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns,
                   const std::set<std::size_t> &landing, std::size_t i) {
  const mrb::Insn &in = insns[i];
  if (!g_flow_map_sites || in.op != mrb::OP_SENDB || in.args.at(2) != 0 || i == 0 || in.args.at(1) >= irep.syms.size())
    return false;
  const std::string name = sym_at(irep, in.args[1], in.pc);
  if (name != "map" && name != "collect") return false;
  const std::uint32_t a = in.args[0];
  const std::size_t b = flow_made_at(insns, landing, i, a + 1);
  if (b == static_cast<std::size_t>(-1) || insns[b].op != mrb::OP_BLOCK || insns[b].args.at(1) >= irep.reps.size()) return false;
  // (an Array's and a Range's map are Enumerable's: a module's method of the name is not below the builtin)
  if (sh.defined.count(name) != 0 || sh.native_names.count(name) != 0) return false;
  const std::size_t r = flow_made_at(insns, landing, i, a);
  if (r == static_cast<std::size_t>(-1)) return false;
  const int op = insns[r].op;
  if (op == mrb::OP_ARRAY || op == mrb::OP_ARRAY2) {
    if (!arrs_core_name(sh, "each")) return false;
  } else if (op == mrb::OP_RANGE_INC || op == mrb::OP_RANGE_EXC) {
    if (!flow_class_core(sh, "each", "Range")) return false;
  } else {
    return false;
  }
  for (const mrb::Insn &x : decode_lowered(irep.reps[insns[b].args[1]])) {
    if (x.op == mrb::OP_BREAK) return false;
  }
  return true;
}
constexpr long long kFeBudget = 256, kFeLeave = 2, kFeRetry = 8192, kFeAgain = 192;  // (fast_body's budget)
constexpr int kFeLog = 16;  // the writes one call of fast code may make (its undo log's entries)
int g_fe_budgets = 0;  // (the fast codes' budget cells, mrbbc_febN)
std::string fast_body(Ctx &c, unsigned long req, bool standalone, const std::string &bail_out, const std::string &logp, bool &writes) {
  const FeInline *const inl = g_fe_inline;  // (this body's alone: the fast code of the methods it calls is their functions')
  g_fe_inline = nullptr;
  // Leaving goes through `bail`, which charges the body's budget cell before it leaves by bail_out (below)
  const std::string bail_tag = c.fresh().substr(1);
  const std::string bail = "(goto \"fe" + bail_tag + "x\")";
    if (!g_fast_entry || !g_rt_direct || !word_layout() || g_value_bytes != 8 || g_pointer_bytes != 8 || g_rc_counts || g_rc_heap) return {};
  const mrb::Irep &irep = c.irep;
  Shared &sh = c.sh;
  if (!irep.catches.empty() || !irep.reps.empty() || req + 1 > irep.nregs) return {};
  std::vector<mrb::Insn> insns;
  try {
    insns = decode_lowered(irep);
  } catch (const std::exception &) {
    return {};
  }
  if (insns.empty() || insns[0].op != mrb::OP_ENTER || static_cast<int>(insns.size()) > kFastEntryMax) return {};
  // (initialize sets variables for the first time, which is the body's own to do: its fast code would always leave)
  if (const auto mn = sh.method_names.find(&irep); mn != sh.method_names.end() && mn->second == "initialize") return {};
  // required parameters only: a block parameter (&b) is a register that ENTER fills
  if (insns[0].args.at(0) != static_cast<std::uint32_t>(req << 18)) return {};
  IrText o;
  auto fresh = [&] { return c.fresh(); };
  std::vector<std::string> names;  // the registers: a temporary each
  for (std::uint32_t r = 0; r < irep.nregs; ++r) names.push_back(fresh());
  auto reg = [&](std::uint32_t r) { return names.at(r); };
  std::vector<char> rawreg(irep.nregs, 0);  // (RAW_SLOT, below)
  auto to_bail = [&](const std::string &ok) { o << "  (if " << ok << " (then) (else " << bail << "))\n"; };
  auto let = [&](const std::string &type, const std::string &expr) {
    const std::string t = fresh();
    o << "  (let " << t << " " << type << " " << expr << ")\n";
    return t;
  };
  const std::string P = "(ptr unsigned_char)";
  // both words are small integers, or bail
  auto ints = [&](const std::string &a, const std::string &b) {
    const std::string t = a == b ? a : let("long", "(and long " + a + " " + b + ")");
    const std::string m = let("long", "(and long " + t + " (const long 1))");
    to_bail(let("bool", "(eq long " + m + " (const long 1))"));
  };
  std::function<bool(std::uint32_t)> small_fact = [](std::uint32_t) { return false; };  // (set per instruction, below)
  auto ints_of = [&](std::uint32_t ra, std::uint32_t rb) {  // the registers are small integers, by a fact or by the test
    const bool ka = small_fact(ra), kb = small_fact(rb);
    if (ka && kb) return;
    if (ka || ra == rb) ints(names.at(rb), names.at(rb));
    else if (kb) ints(names.at(ra), names.at(ra));
    else ints(names.at(ra), names.at(rb));
  };
  // (the truth a comparison just gave its register: the jump right after it branches on the comparison itself)
  std::string bool_cond;
  std::size_t bool_at = SIZE_MAX, step_at = 0;
  std::uint32_t bool_reg = 0;
  auto set_bool = [&](std::uint32_t r, const std::string &cond) {
    o << "  (if " << cond << " (then (set " << reg(r) << " (const long 20))) (else (set " << reg(r) << " (const long 0))))\n";
    bool_cond = cond, bool_at = step_at, bool_reg = r;
  };
  const std::string tag = c.fresh().substr(1);
  auto label = [&](std::size_t pc) { return "\"fe" + tag + "p" + std::to_string(pc) + "\""; };
  auto new_label = [&] { return "\"fe" + tag + "l" + c.fresh().substr(1) + "\""; };
  // the word w as a pointer; obj: of an object of the collector's kind, or bail
  auto deref = [&](const std::string &w) { return let(P, "(i2p " + P + " " + w + ")"); };
  // the index ix of an Array of len items, counted from the end when negative, or bail: an index in 0...len is one test
  auto index_in = [&](const std::string &ix, const std::string &len) {
    const std::string j = fresh(), within = let("bool", "(lt.u long " + ix + " " + len + ")");
    o << "  (let " << j << " long " << ix << ")\n";
    o << "  (if " << within << " (then) (else\n";
    const std::string back = let("long", "(wadd long " + ix + " " + len + ")");
    o << "  (set " << j << " " << back << ")\n";
    to_bail(let("bool", "(lt.u long " + j + " " + len + ")"));
    o << "  ))\n";
    return j;
  };
  auto obj = [&](const std::string &w, int kind) {
    const std::string m = let("long", "(and long " + w + " (const long 7))");
    to_bail(let("bool", "(eq long " + m + " (const long 0))"));
    to_bail(let("bool", "(lt.u long (const long 8) " + w + ")"));  // (not null, nor a slot's word for a Float kept unboxed)
    const std::string p = deref(w), kp = let(P, "(offset " + p + " -" + std::to_string(kKindBeforeObject) + ")");
    const std::string k = let("unsigned_char", "(load unsigned_char " + kp + ")");
    to_bail(let("bool", "(eq unsigned_char " + k + " (const unsigned_char " + num(kind) + "))"));
    return p;
  };
  // slot j of the object at p: nil when unset; an unboxed Float bails
  auto slot = [&](const std::string &p, long j, std::uint32_t dst, bool is_solid = false) {
    const std::string vp = let("(ptr long)", "(offset " + p + " " + num(kObjSlots + kObjSlotBytes * j) + ")");
    const std::string val = let("long", "(load long " + vp + ")");
    if (is_solid) {
      o << "  (set " << names.at(dst) << " " << val << ")\n";
      return;
    }
    // RAW_SLOT: the register takes the slot's word as it is, 8 (a Float kept unboxed) and 12 (unset) too. A use that tests
    // for a small integer or for an object leaves on both, as it would on the Float and on nil; before any other use, a
    // jump or a label, `settle` makes it the value (below).
    o << "  (set " << reg(dst) << " " << val << ")\n";
    rawreg.at(dst) = 1;
  };
  auto settle = [&](std::uint32_t r) {
    if (!rawreg.at(r)) return;
    rawreg[r] = 0;
    to_bail(let("bool", "(ne long " + names.at(r) + " (const long 8))"));
    const std::string un = let("bool", "(eq long " + names.at(r) + " (const long 12))");
    o << "  (if " << un << " (then (set " << names.at(r) << " (const long 4))))\n";
  };
  auto plain_op = [&](const std::string &name) { return sh.defined.count(name) == 0 && sh.native_names.count(name) == 0; };
  // The type facts of the body. They hold here as in the body's own code: the fast code keeps each register as the body would,
  // is entered by the calls the body is, and goes past an instruction only where that instruction went through.
  bool no_complex = false;
  if (sh.gems != nullptr) {
    for (const std::string &h : sh.gems->hidden_classes()) no_complex = no_complex || h == "Complex";
  }
  TypeFacts maybe, raw;  // (a register that holds nil or a value of one kind: NIL_SPLIT's facts; the kinds as the flow has them)
  const TypeFacts tf = type_facts(irep, insns, no_complex, nullptr, nullptr, &maybe, nullptr, &raw);
  // ARRAY_ELEMS: the items of the Array in register r are instances (or nil): none is an unboxed Float
  auto plain_items = [&](std::size_t i, std::uint32_t r) {
    if (i >= raw.size()) return false;
    const auto it = raw[i].find(r);
    if (it == raw[i].end() || it->second == kTyBot || arrs_class(it->second) < 0 || arrs_is_hash(it->second)) return false;
    const int e = arrs_read(it->second);
    if (e == kTyNone || e == kTyBot) return false;
    const int v = ty_strip_nil(e);
    return v == kTyBot || ty_is_inst(v) || ty_is_inst_x(v);
  };
  auto kind = [&](std::size_t i, std::uint32_t r) {
    const auto it = tf[i].find(r);
    return it == tf[i].end() ? static_cast<int>(kTyNone) : it->second;
  };
  auto is_ary = [](int k) { return k == kTyArr; };  // exactly an Array
  // INIT_HELPERS: the flow's "set" is of the variable as others see it. A body an initialize runs may read it before the
  // first store (g_flow.init_read says at which GETIVs), so no read there is solid that may be such a read: the raw word of
  // an unset slot is not a value.
  const bool in_init = g_flow.init.count(&irep) != 0;
  auto solid = [](int cid, const std::string &iv) { return ivar_solid_id(cid, iv); };
  auto set_here = [&](std::size_t pc) {
    if (!in_init) return true;
    const auto walked = g_flow.init_read.find(&irep);
    return walked != g_flow.init_read.end() && walked->second.count(pc) == 0;
  };
  const auto self_fact = g_self_fact.find(&irep);
  const int self_cid = self_fact != g_self_fact.end() && ty_is_inst(self_fact->second) ? (self_fact->second - kTyObj) / 2 : -1;
  // The undo log: its count, then an address and the word it held for each write. A write that would not fit leaves first.
  // Leaving undoes them all, last first (fast_entry_ir), so the body's own code starts from what the call found.
  // FE_LAST_WRITE: a write past which no way through the code leaves needs no entry, since nothing takes the log back. Not in
  // a function of fast code (mrb_mN_fe), whose writes its caller takes back where the caller leaves. Each entry's lines, as
  // offsets of the text, are kept here and cut out below.
  struct Logged {
    std::size_t from, to, insn;
  };
  std::vector<Logged> logged;
  std::size_t at_insn = 0;
  auto put = [&](const std::string &addr, const std::string &word) {
    writes = true;
    const std::size_t from = o.size();
    // (the word it had is read before the log is written: the read is then the one of the test before it)
    const std::string old = let("long", "(load long " + addr + ")");
    const std::string cp = let("(ptr long)", "(offset " + logp + " 0)"), n = let("long", "(load long " + cp + ")");
    to_bail(let("bool", "(lt.u long " + n + " (const long " + num(kFeLog) + "))"));
    const std::string off = let("long", "(wmul long " + n + " (const long 16))"), base = let(P, "(offset " + logp + " 8)");  // (in this order: EVAL_ORDER)
    const std::string e = let(P, "(offset " + base + " " + off + ")");
    const std::string ea = let("(ptr (ptr long))", "(offset " + e + " 0)");
    o << "  (store (ptr long) " << ea << " " << addr << ")\n";
    const std::string eo = let("(ptr long)", "(offset " + e + " 8)");
    o << "  (store long " << eo << " " << old << ")\n";
    const std::string n1 = let("long", "(wadd long " + n + " (const long 1))");
    o << "  (store long " << cp << " " << n1 << ")\n";
    logged.push_back({from, o.size(), at_insn});
    o << "  (store long " << addr << " " << word << ")\n";
  };
  // slot j of the object at p = the word: as emit_setiv_direct, when the object is not frozen and the variable is set already
  auto set_slot = [&](const std::string &p, long j, const std::string &word) {
    const std::string f = let("unsigned_char", "(load unsigned_char " + let(P, "(offset " + p + " -" + std::to_string(kFlagsBeforeObject) + ")") + ")");
    const std::string fm = let("unsigned_char", "(and unsigned_char " + f + " (const unsigned_char 2))");
    to_bail(let("bool", "(eq unsigned_char " + fm + " (const unsigned_char 0))"));
    const std::string vp = let("(ptr long)", "(offset " + p + " " + num(kObjSlots + kObjSlotBytes * j) + ")");
    to_bail(let("bool", "(ne long " + let("long", "(load long " + vp + ")") + " (const long 12))"));
    put(vp, word);
  };
  std::set<std::size_t> pcs, targets;
  for (const mrb::Insn &in : insns) pcs.insert(in.pc);
  // the variables of self that the body reads, by GETIV or by a reader called on self: IVAR_DIRECT's guard, as the body's own
  // (ivar_direct_guard): self is an object of the family with the slots read
  const auto self_cls = g_ivar_self.find(&irep);
  std::map<std::size_t, long> self_slot;  // the instruction's pc -> the slot
  long need = 0;
  for (const mrb::Insn &in : insns) {
    std::string iv;
    if (in.op == mrb::OP_GETIV || in.op == mrb::OP_SETIV) {
      iv = sym_at(irep, in.args.at(1), in.pc);
    } else if (in.op == mrb::OP_SSEND0) {
      const int m = direct_self_target(sh, c, sym_at(irep, in.args.at(1), in.pc), 0, 0, false);
      const auto acc = sh.accessors.find(m);
      if (m < 0 || acc == sh.accessors.end()) continue;
      if (acc->second.second) return {};
      iv = acc->second.first;
    } else {
      continue;
    }
    if (!ivar_direct_on() || self_cls == g_ivar_self.end() || g_ivar_fam.count(self_cls->second) == 0) return {};
    const long j = ivar_family_slot(self_cls->second, iv);
    if (j < 0) return {};
    self_slot[in.pc] = j;
    need = std::max(need, j + 1);
  }
  // The budget: fast code that leaves costs what it ran, and a body may leave every time (a test that its values never pass,
  // an instruction the fast code has not). The body's cell is 0 while it does not leave, which is all a call that returns
  // tests. A leave adds kFeLeave; a call that finds the cell above 0 takes one off first (label "a", rarely run), so a body
  // that leaves no more than every other time comes back to 0. Past kFeBudget the fast code is not tried: the calls count
  // on from there, and after kFeRetry of them the cell is set back below the budget for another kFeBudget - kFeAgain
  // leaves, so a body that left for a while (a mode of the program) gets its fast code back.
  // FE_GATE: a call site's own copy tests its bit of the function's word, which the function read at its entry: no load
  // at the site. The bit is set while the cell is not 0, and every store of the cell (all of them rarely run) keeps the
  // word so; the function's registers are as old as its entry, which only decides how soon a site follows its budget (a
  // body with a loop has no word). Where the receiver's tests are the caller's guard (via_guard, below) the site reads the
  // word that has every bit set when that guard failed, and makes no test of the guard either.
  const std::string budget = "@\"mrbbc_feb" + std::to_string(g_fe_budgets++) + "\"";
  const bool gated = inl != nullptr && inl->bit >= 0;
  // FE_SELF_SITE: the receiver is the caller's self by the call's form (a call on self), so the caller's guard is this
  // code's with no test that the two are one object; a body whose self the type flow knows (fe_self_object) has it too.
  bool via_guard = false, via_self = false;
  if (need > 0 && inl != nullptr && !inl->ok.empty() && g_ivar_fam.count(inl->cref) != 0) {
    const IvarFam &f = g_ivar_fam.at(self_cls->second);
    const bool inside = f.id <= g_ivar_fam.at(inl->cref).id && g_ivar_fam.at(inl->cref).hi <= f.hi;
    via_self = inside && inl->recv_self;
    via_guard = inside && (via_self || !fe_self_object(irep));
  }
  std::string spent;
  if (gated) {
    const std::string mine = let("long", "(and long " + (via_guard ? inl->gate_ok : inl->gate) + " (const long " + num(1LL << inl->bit) + "))");
    const std::string clean = let("bool", "(eq long " + mine + " (const long 0))");
    o << "  (if " << clean << " (then) (else (goto \"fe" << bail_tag << "a\")))\n  (label \"fe" << bail_tag << "g\")\n";
  } else {
    spent = let("long", "(load long " + budget + ")");
    const std::string clean = let("bool", "(eq long " + spent + " (const long 0))");
    o << "  (if " << clean << " (then) (else (goto \"fe" << bail_tag << "a\")))\n  (label \"fe" << bail_tag << "g\")\n";
  }
  // the site's bit set or cleared in the function's cell and registers
  auto gate_sync = [&](bool on) {
    const std::string m = let("long", "(load long " + inl->gate_cell + ")");
    const std::string m2 = let("long", on ? "(or long " + m + " (const long " + num(1LL << inl->bit) + "))"
                                          : "(and long " + m + " (const long " + num(~(1LL << inl->bit)) + "))");
    o << "  (store long " << inl->gate_cell << " " << m2 << ")\n";
  };
  if (!standalone && !g_fe_counted && inl == nullptr) to_bail(let("bool", "(eq long %5 (const long " + num(static_cast<long long>(req << 2)) + "))"));
  for (std::uint32_t r = 0; r < irep.nregs; ++r) {
    if (r > req) {
      o << "  (let " << reg(r) << " long (const long 4))\n";
    } else if (standalone) {
      o << "  (let " << reg(r) << " long (and long %" << r << " %" << r << "))\n";
    } else {
      const std::string p = let("(ptr long)", "(offset " + (inl != nullptr ? inl->argv : std::string("%1")) + " " + num(r * 8) + ")");
      o << "  (let " << reg(r) << " long (load long " << p << "))\n";
    }
  }
  std::string self;
  if (need > 0) {
    const IvarFam &f = g_ivar_fam.at(self_cls->second);
    // (a call site's own copy, FE_INLINE: where the receiver is the caller's self and the caller's guard holds for a family
    // inside this one's and as many slots, the tests below have been made)
    std::string tested;
    const bool no_tests = via_self && gated;  // (FE_SELF_SITE past its bit: the guard held, of this very object)
    if (via_guard && !no_tests) {
      tested = new_label();
      if (via_self) {
        o << "  (if " << inl->ok << " (then (goto " << tested << ")))\n";
      } else {
        const std::string same = let("bool", "(eq long " + reg(0) + " " + inl->self + ")");
        // (FE_GATE: a site that came past its bit has the guard)
        if (gated) o << "  (if " << same << " (then (goto " << tested << ")))\n";
        else o << "  (if " << inl->ok << " (then (if " << same << " (then (goto " << tested << ")))))\n";
      }
    }
    if (no_tests) {
      self = deref(reg(0));
      if (inl->need < need) {  // (more slots than the caller's guard counted)
        const std::string ns2 = let("unsigned_char", "(load unsigned_char " + let(P, "(offset " + self + " " + num(kObjNslot) + ")") + ")");
        to_bail(let("bool", "(le.u unsigned_char (const unsigned_char " + num(need) + ") " + ns2 + ")"));
      }
    } else {
      self = fe_self_object(irep) ? deref(reg(0)) : obj(reg(0), kGcObj);
      const std::string cl = let(P, "(load " + P + " " + let("(ptr " + P + ")", "(offset " + self + " 0)") + ")");
      const std::string fam = let("int", "(load int " + let("(ptr int)", "(offset " + cl + " " + num(kClsFam) + ")") + ")");
      if (f.id == f.hi) {
        to_bail(let("bool", "(eq int " + fam + " (const int " + num(f.id) + "))"));
      } else {  // (one test: the distance from the family's first number)
        const std::string d = let("int", "(wsub int " + fam + " (const int " + num(f.id) + "))");
        to_bail(let("bool", "(le.u int " + d + " (const int " + num(f.hi - f.id) + "))"));
      }
      const std::string ns = let("unsigned_char", "(load unsigned_char " + let(P, "(offset " + self + " " + num(kObjNslot) + ")") + ")");
      to_bail(let("bool", "(le.u unsigned_char (const unsigned_char " + num(need) + ") " + ns + ")"));
      if (!tested.empty()) {
        o << "  (label " << tested << ")\n";
        self = deref(reg(0));
        if (inl->need < need) {  // (more slots than the caller's guard counted)
          const std::string ns2 = let("unsigned_char", "(load unsigned_char " + let(P, "(offset " + self + " " + num(kObjNslot) + ")") + ")");
          to_bail(let("bool", "(le.u unsigned_char (const unsigned_char " + num(need) + ") " + ns2 + ")"));
        }
      }
    }
  }
  auto leave = [&](const std::string &value) {
    if (standalone) {
      o << "  (return " << value << ")\n";
      return;
    }
    if (inl != nullptr) {
      const std::string rp = let("(ptr long)", "(offset " + inl->ret + " 0)");
      o << "  (store long " << rp << " " << value << ")\n  (goto " << inl->done << ")\n";
      return;
    }
    o << "  " << alias_owner_clear_ir() << "\n";  // (as the frame's record takes it: frame_link_ir)
    const std::string rp = let("(ptr long)", "(offset %0 0)");
    o << "  (store long " << rp << " " << value << ")\n";
    const std::string u = let("int", g_rt_direct ? "(load int @\"mrbbc_rt_unwind_pending\")" : "(call int &\"mrbbc_unwinding\")");
    o << "  (return " << u << ")\n";
  };
  // the fast code of method m with the arguments R[a+1..a+n] and the receiver word recv, its value in R[a]; false: m has none
  auto call_fe = [&](int m, const std::string &recv, std::uint32_t a, unsigned n) {
    const std::string fn = fe_function(sh, m, n);
    if (fn.empty()) return false;
    std::string args = recv;
    for (unsigned i = 1; i <= n; ++i) args += " " + reg(a + i);
    if (g_fe_writes.count(m) != 0) {
      writes = true;
      args += " " + logp;
    }
    const std::string r = let("long", "(call long &\"" + fn + "\" " + args + ")");
    to_bail(let("bool", "(ne long " + r + " (const long 8))"));
    o << "  (set " << reg(a) << " " << r << ")\n";
    return true;
  };
  for (const mrb::Insn &in : insns) {
    if (in.op != mrb::OP_JMP && !cond_jump(in.op)) continue;
    const std::size_t t = jump_target(in, s16(in.args.at(in.op == mrb::OP_JMP ? 0 : 1)));
    if (pcs.count(t) == 0) return {};
    targets.insert(t);
  }
  bool returns = false, open = true;  // (open: the instruction is reached by falling in)
  // One instruction's fast code; false: the fast code has none for it. Such an instruction leaves (the body's own code runs it),
  // as a failed test does, so a body keeps its fast code for the ways that do not reach it (`Fiber.yield if @target <= @clock`).
  std::vector<char> left(insns.size(), 0);
  std::vector<std::pair<std::size_t, std::size_t>> span(insns.size(), {0, 0});  // (each instruction's text)
  std::map<std::size_t, std::size_t> path_end;  // (a write whose way ends before its instruction's text does)
  auto step = [&](std::size_t i) -> bool {
    const mrb::Insn &in = insns[i];
    const auto &x = in.args;
    const std::uint32_t a = x.empty() ? 0 : x[0];
    if (!x.empty() && in.op != mrb::OP_JMP && a >= irep.nregs) return false;
    small_fact = [&, i](std::uint32_t r) { return kind(i, r) == kTySmall; };
    long long v = 0;
    if (loadi_value(in, v) || in.op == mrb::OP_LOADI8 || in.op == mrb::OP_LOADINEG || in.op == mrb::OP_LOADI16) {
      if (in.op == mrb::OP_LOADI8) v = x.at(1);
      else if (in.op == mrb::OP_LOADINEG) v = -static_cast<long long>(x.at(1));
      else if (in.op == mrb::OP_LOADI16) v = s16(x.at(1));
      o << "  (set " << reg(a) << " (const long " << small_word(v) << "))\n";
      return true;
    }
    switch (in.op) {
      case mrb::OP_NOP:
        break;
      case mrb::OP_MOVE:
        if (x.at(1) >= irep.nregs) return false;
        o << "  (set " << reg(a) << " " << reg(x[1]) << ")\n";
        break;
      case mrb::OP_LOADL: {
        const mrb::Pool &k = pool_at(irep, x.at(1), in.pc);
        std::int64_t value = k.kind == mrb::Pool::Kind::Int ? k.i : 0;  // (or a BigInt that fits: mrbc's form of 0xffffffff)
        if (k.kind != mrb::Pool::Kind::Int && !(k.kind == mrb::Pool::Kind::BigInt && bigint_value(k, value))) return false;
        if (value < small_min() || value > small_max()) return false;
        o << "  (set " << reg(a) << " (const long " << small_word(value) << "))\n";
        break;
      }
      case mrb::OP_LOADNIL: o << "  (set " << reg(a) << " (const long 4))\n"; break;
      case mrb::OP_LOADTRUE: o << "  (set " << reg(a) << " (const long 20))\n"; break;
      case mrb::OP_LOADFALSE: o << "  (set " << reg(a) << " (const long 0))\n"; break;
      case mrb::OP_LOADSELF: o << "  (set " << reg(a) << " " << reg(0) << ")\n"; break;
      case mrb::OP_GETCONST: {
        // a constant the closed program resolves to an immediate (emit_closed)
        const ClosedRes cr = closed_const(sh, irep, in.pc, sym_at(irep, x.at(1), in.pc));
        if (cr.kind == 2) {  // (the global its definition wrote)
          const std::string v = let("long", "(load long " + let("(ptr long)", "(offset @\"mrbbc_cslots\" " + std::to_string(static_cast<long>(cr.gid) * g_value_bytes) + ")") + ")");
          o << "  (set " << reg(a) << " " << v << ")\n";
          break;
        }
        if (cr.kind != 1 || cr.imm_kind == 4 || (cr.imm_kind == 0 && (cr.word < small_min() || cr.word > small_max()))) return false;
        o << "  (set " << reg(a) << " (const long " << (cr.imm_kind == 0 ? small_word(cr.word) : cr.imm_kind == 1 ? 4 : cr.imm_kind == 2 ? 20 : 0)
          << "))\n";
        break;
      }
      case mrb::OP_GETIV:
        slot(self, self_slot.at(in.pc), a, self_cid >= 0 && set_here(in.pc) && solid(self_cid, sym_at(irep, x.at(1), in.pc)));
        break;
      case mrb::OP_SETIV:
        set_slot(self, self_slot.at(in.pc), reg(a));
        break;
      case mrb::OP_SETIDX: {
        // an item in range of an Array that is not frozen (emit_ary_set); the value is left in R[a]
        if (!ary_index_plain(sh, "[]=") || a + 2 >= irep.nregs) return false;
        const bool exact = is_ary(kind(i, a));
        const std::string p = exact ? deref(reg(a)) : obj(reg(a), kGcAry);
        const std::string f = let("unsigned_char", "(load unsigned_char " + let(P, "(offset " + p + " -" + std::to_string(kFlagsBeforeObject) + ")") + ")");
        if (!exact && !(g_ary_sub_unknown ? sh.defined.count("[]=") == 0 && !sh.dyn_names : g_ary_sub_names.count("[]=") == 0)) {
          const std::string m = let("unsigned_char", "(and unsigned_char " + f + " (const unsigned_char 12))");
          to_bail(let("bool", "(ne unsigned_char " + m + " (const unsigned_char 12))"));
        }
        const std::string fm = let("unsigned_char", "(and unsigned_char " + f + " (const unsigned_char 2))");
        to_bail(let("bool", "(eq unsigned_char " + fm + " (const unsigned_char 0))"));
        ints_of(a + 1, a + 1);
        const std::string len = let("long", "(load long " + let("(ptr long)", "(offset " + p + " 0)") + ")");
        const std::string ix = let("long", "(cshr long " + reg(a + 1) + " (const long 1))");
        const std::string j = index_in(ix, len);
        const std::string items = let(P, "(load " + P + " " + let("(ptr " + P + ")", "(offset " + p + " 16)") + ")");
        put(let("(ptr long)", "(offset " + items + " " + let("long", "(wmul long " + j + " (const long 8))") + ")"), reg(a + 2));
        o << "  (set " << reg(a) << " " << reg(a + 2) << ")\n";
        break;
      }
      case mrb::OP_GETIDX: case mrb::OP_GETIDX0: {
        // an item of an Array in range (emit_ary_get); nil for an index out of it is the body's own
        const bool zero = in.op == mrb::OP_GETIDX0;
        if (!ary_index_plain(sh, "[]") || (zero ? x.at(1) >= irep.nregs : a + 1 >= irep.nregs)) return false;
        const int ak = kind(i, zero ? x[1] : a);
        const std::uint32_t ar = zero ? x[1] : a;
        const bool maybe_nil = ak == kTyNone && i < maybe.size() && maybe[i].count(ar) != 0 && maybe[i].at(ar) == kTyArr;  // (an Array or nil: nil leaves)
        const bool exact = is_ary(ak) || maybe_nil;  // (exactly an Array: no test of its kind or of a subclass's [])
        if (maybe_nil) to_bail(let("bool", "(ne long " + reg(zero ? x[1] : a) + " (const long 4))"));
        const std::string p = exact ? deref(reg(zero ? x[1] : a)) : obj(reg(zero ? x[1] : a), kGcAry);
        if (!exact && !(g_ary_sub_unknown ? sh.defined.count("[]") == 0 && !sh.dyn_names : g_ary_sub_names.count("[]") == 0)) {
          const std::string f = let("unsigned_char", "(load unsigned_char " + let(P, "(offset " + p + " -" + std::to_string(kFlagsBeforeObject) + ")") + ")");
          const std::string m = let("unsigned_char", "(and unsigned_char " + f + " (const unsigned_char 12))");
          to_bail(let("bool", "(ne unsigned_char " + m + " (const unsigned_char 12))"));
        }
        std::string j = "(const long 0)";
        const std::string len = let("long", "(load long " + let("(ptr long)", "(offset " + p + " 0)") + ")");
        if (!zero) {
          ints_of(a + 1, a + 1);
          const std::string ix = let("long", "(cshr long " + reg(a + 1) + " (const long 1))");
          j = index_in(ix, len);
        } else {
          j = let("long", j);
          to_bail(let("bool", "(lt.u long " + j + " " + len + ")"));
        }
        const std::string items = let(P, "(load " + P + " " + let("(ptr " + P + ")", "(offset " + p + " 16)") + ")");
        const std::string e = let("(ptr long)", "(offset " + items + " " + let("long", "(wmul long " + j + " (const long 8))") + ")");
        const std::string val = let("long", "(load long " + e + ")");
        if (!plain_items(i, ar)) to_bail(let("bool", "(ne long " + val + " (const long 8))"));  // (an unboxed Float item)
        o << "  (set " << reg(a) << " " << val << ")\n";
        break;
      }
      case mrb::OP_AREF: {
        // item c of the Array in R[b] (`a, b = ary`), in range: the bytecode's own read, whatever [] the Array's class has
        if (x.at(1) >= irep.nregs) return false;
        const std::string p = obj(reg(x[1]), kGcAry);
        const std::string len = let("long", "(load long " + let("(ptr long)", "(offset " + p + " 0)") + ")");
        to_bail(let("bool", "(lt.s long (const long " + num(static_cast<long long>(x.at(2))) + ") " + len + ")"));
        const std::string items = let(P, "(load " + P + " " + let("(ptr " + P + ")", "(offset " + p + " 16)") + ")");
        const std::string val = let("long", "(load long " + let("(ptr long)", "(offset " + items + " " + num(static_cast<long long>(x.at(2)) * 8) + ")") + ")");
        to_bail(let("bool", "(ne long " + val + " (const long 8))"));  // (an unboxed Float item)
        o << "  (set " << reg(a) << " " << val << ")\n";
        break;
      }
      case mrb::OP_EQ: case mrb::OP_LT: case mrb::OP_LE: case mrb::OP_GT: case mrb::OP_GE: {
        if (a + 1 >= irep.nregs) return false;
        ints_of(a, a + 1);
        const bool swap = in.op == mrb::OP_GT || in.op == mrb::OP_GE;
        const char *cmp = in.op == mrb::OP_EQ ? "eq" : in.op == mrb::OP_LT || in.op == mrb::OP_GT ? "lt.s" : "le.s";
        set_bool(a, let("bool", std::string("(") + cmp + " long " + (swap ? reg(a + 1) + " " + reg(a) : reg(a) + " " + reg(a + 1)) + ")"));
        break;
      }
      case mrb::OP_ADD: case mrb::OP_SUB: case mrb::OP_ADDI: case mrb::OP_SUBI: case mrb::OP_ADDILV: case mrb::OP_SUBILV: {
        // (emit_word_op's: the tagged words are added, and the signs tell an overflow)
        // (ADDILV a b c: the local a, working space b, the immediate c)
        const bool lv = in.op == mrb::OP_ADDILV || in.op == mrb::OP_SUBILV, imm = lv || in.op == mrb::OP_ADDI || in.op == mrb::OP_SUBI;
        const bool add = in.op == mrb::OP_ADD || in.op == mrb::OP_ADDI || in.op == mrb::OP_ADDILV;
        if (!imm && a + 1 >= irep.nregs) return false;
        ints_of(a, imm ? a : a + 1);
        const std::string d = imm ? let("long", "(const long " + num(static_cast<long long>(x.at(lv ? 2 : 1)) << 1) + ")")
                                  : let("long", "(wsub long " + reg(a + 1) + " (const long 1))");
        const std::string r = let("long", std::string("(") + (add ? "wadd" : "wsub") + " long " + reg(a) + " " + d + ")");
        if (imm) {
          // (the immediate is not negative: the sum grew or stayed, the difference shrank or stayed, unless it wrapped)
          to_bail(let("bool", "(le.s long " + (add ? reg(a) + " " + r : r + " " + reg(a)) + ")"));
        } else {
          const std::string t1 = let("long", "(xor long " + reg(a) + " " + r + ")");
          const std::string t2 = let("long", "(xor long " + (add ? d + " " + r : reg(a) + " " + d) + ")");
          const std::string t3 = let("long", "(and long " + t1 + " " + t2 + ")");
          to_bail(let("bool", "(le.s long (const long 0) " + t3 + ")"));
        }
        o << "  (set " << reg(a) << " " << r << ")\n";
        break;
      }
      case mrb::OP_MUL: case mrb::OP_DIV: {
        // factors of at most 31 bits, whose product is a small integer; a quotient of a dividend >= 0 and a divisor > 0
        if (a + 1 >= irep.nregs) return false;
        ints_of(a, a + 1);
        const std::string p = let("long", "(cshr long " + reg(a) + " (const long 1))"), q = let("long", "(cshr long " + reg(a + 1) + " (const long 1))");
        std::string r;
        if (in.op == mrb::OP_MUL) {
          // the factors' bits sum to 60 at most: both of 30, or one of 40 and one of 20
          auto within = [&](const std::string &f, int bits) {
            const std::string up = let("long", "(wadd long " + f + " (const long " + num(1LL << bits) + "))");
            return let("bool", "(lt.u long " + up + " (const long " + num(1LL << (bits + 1)) + "))");
          };
          const std::string ok = fresh();
          o << "  (let " << ok << " bool (const bool 0))\n";
          for (const auto &[bp, bq] : {std::pair<int, int>{30, 30}, {40, 20}, {20, 40}}) {
            const std::string wp = within(p, bp), wq = within(q, bq);
            o << "  (if " << wp << " (then (if " << wq << " (then (set " << ok << " (const bool 1))))))\n";
          }
          to_bail(ok);
          r = let("long", "(wmul long " + p + " " + q + ")");
        } else {
          to_bail(let("bool", "(le.s long (const long 0) " + p + ")"));
          to_bail(let("bool", "(lt.s long (const long 0) " + q + ")"));
          r = let("long", "(cdiv long " + p + " " + q + ")");
        }
        const std::string w = let("long", "(wshl long " + r + " (const long 1))");
        const std::string tagged = let("long", "(or long " + w + " (const long 1))");
        o << "  (set " << reg(a) << " " << tagged << ")\n";
        break;
      }
      case mrb::OP_SSEND: case mrb::OP_SSEND0: {
        // a call of self's method that the program binds (direct_self_target): a reader's slot, or the method's fast code
        const unsigned n = in.op == mrb::OP_SSEND0 ? 0 : x.at(2);
        if (n >= 15 || a + n >= irep.nregs) return false;
        if (const auto sl = self_slot.find(in.pc); sl != self_slot.end()) {
          const auto acc = sh.accessors.find(direct_self_target(sh, c, sym_at(irep, x.at(1), in.pc), 0, 0, false));
          slot(self, sl->second, a, self_cid >= 0 && !in_init && acc != sh.accessors.end() && solid(self_cid, acc->second.first));
          break;
        }
        const int m = direct_self_target(sh, c, sym_at(irep, x.at(1), in.pc), n, 0, false);
        if (m < 0 || !call_fe(m, reg(0), a, n)) return false;
        break;
      }
      case mrb::OP_SEND: case mrb::OP_SEND0: {
        const std::string name = sym_at(irep, x.at(1), in.pc);
        const unsigned n = in.op == mrb::OP_SEND0 ? 0 : x.at(2);
        if (n >= 15 || a + n >= irep.nregs) return false;
        if (n == 0 && name == "-@") {  // (of a small integer but the least: 2 - w)
          if (!plain_op(name)) return false;
          ints_of(a, a);
          to_bail(let("bool", "(ne long " + reg(a) + " (const long " + num(static_cast<long long>((static_cast<unsigned long long>(small_min()) << 1) | 1)) + "))"));
          const std::string neg = let("long", "(wsub long (const long 2) " + reg(a) + ")");
          o << "  (set " << reg(a) << " " << neg << ")\n";
          break;
        }
        if (n == 0 && name == "!") {
          if (!plain_op(name)) return false;
          const std::string t = let("long", "(and long " + reg(a) + " (const long -5))");
          set_bool(a, let("bool", "(eq long " + t + " (const long 0))"));
          break;
        }
        if (n == 1 && (name == "&" || name == "|" || name == "^" || name == "!=" || name == ">>" || name == "<<" || name == "%")) {
          // an operator of two small integers that the program does not define (lower_send's `binary`)
          if (!plain_op(name)) return false;
          // `ary << v`: a push onto an Array with room (mrbbc_ary_push's common case: not frozen, boxed items). The item is
          // written past the length, which the undo log takes back. Told from the shift by the receiver's word.
          std::string push_done;
          if (name == "<<" && a + 1 < irep.nregs && !small_fact(a) && ary_index_plain(sh, "<<")) {
            const bool exact = is_ary(kind(i, a));
            std::string shift;
            if (!exact) {
              shift = new_label();
              push_done = new_label();
              const std::string t = let("long", "(and long " + reg(a) + " (const long 1))");
              const std::string small = let("bool", "(eq long " + t + " (const long 1))");
              o << "  (if " << small << " (then (goto " << shift << ")))\n";
            }
            const std::string p = exact ? deref(reg(a)) : obj(reg(a), kGcAry);
            const std::string f = let("unsigned_char", "(load unsigned_char " + let(P, "(offset " + p + " -" + std::to_string(kFlagsBeforeObject) + ")") + ")");
            // (ary_index_core's: no subclass of Array that has the name)
            if (!exact && !(g_ary_sub_unknown || !sh.sdef_consts.empty() ? !sh.dyn_names : g_ary_sub_names.count("<<") == 0)) {
              const std::string m = let("unsigned_char", "(and unsigned_char " + f + " (const unsigned_char 12))");
              to_bail(let("bool", "(ne unsigned_char " + m + " (const unsigned_char 12))"));
            }
            const std::string fm = let("unsigned_char", "(and unsigned_char " + f + " (const unsigned_char 18))");  // (frozen, fitems)
            to_bail(let("bool", "(eq unsigned_char " + fm + " (const unsigned_char 0))"));
            const std::string lp = let("(ptr long)", "(offset " + p + " 0)"), len = let("long", "(load long " + lp + ")");
            const std::string cap = let("long", "(load long " + let("(ptr long)", "(offset " + p + " 8)") + ")");
            to_bail(let("bool", "(lt.s long " + len + " " + cap + ")"));
            const std::string items = let(P, "(load " + P + " " + let("(ptr " + P + ")", "(offset " + p + " 16)") + ")");
            const std::string e = let("(ptr long)", "(offset " + items + " " + let("long", "(wmul long " + len + " (const long 8))") + ")");
            o << "  (store long " << e << " " << reg(a + 1) << ")\n";
            put(lp, let("long", "(wadd long " + len + " (const long 1))"));
            // (the push's way goes from here to the instruction's end: what follows in the text is the shift's)
            path_end[logged.back().from] = o.size();
            if (exact) return true;
            o << "  (goto " << push_done << ")\n  (label " << shift << ")\n";
          }
          ints_of(a, a + 1);
          if (name == "%") {
            // a divisor that is a power of two: the low bits (2p+1 & 2q-1 is 2(p & q-1)+1, for a negative p too); else the
            // remainder of a dividend >= 0 and a divisor > 0
            const std::string q = let("long", "(cshr long " + reg(a + 1) + " (const long 1))");
            to_bail(let("bool", "(lt.s long (const long 0) " + q + ")"));
            const std::string q1 = let("long", "(wsub long " + q + " (const long 1))");
            const std::string pow2 = let("bool", "(eq long " + let("long", "(and long " + q + " " + q1 + ")") + " (const long 0))");
            const std::string other = new_label(), done = new_label(), r = fresh();
            o << "  (let " << r << " long (const long 1))\n";
            o << "  (if " << pow2 << " (then) (else (goto " << other << ")))\n";
            const std::string mask = let("long", "(wsub long " + reg(a + 1) + " (const long 2))");
            const std::string low = let("long", "(and long " + reg(a) + " " + mask + ")");
            o << "  (set " << r << " " << low << ")\n";
            o << "  (goto " << done << ")\n  (label " << other << ")\n";
            const std::string pv = let("long", "(cshr long " + reg(a) + " (const long 1))");
            to_bail(let("bool", "(le.s long (const long 0) " + pv + ")"));
            const std::string rem = let("long", "(crem long " + pv + " " + q + ")");
            const std::string rem2 = let("long", "(wshl long " + rem + " (const long 1))");
            const std::string remw = let("long", "(or long " + rem2 + " (const long 1))");
            o << "  (set " << r << " " << remw << ")\n";
            o << "  (label " << done << ")\n  (set " << reg(a) << " " << r << ")\n";
            return true;
          }
          if (name == "<<") {  // (a shift that loses no bit and stays a small integer)
            const std::string k = let("long", "(cshr long " + reg(a + 1) + " (const long 1))");
            to_bail(let("bool", "(lt.u long " + k + " (const long 62))"));
            const std::string ia = let("long", "(cshr long " + reg(a) + " (const long 1))");
            const std::string r = let("long", "(wshl long " + ia + " " + k + ")");
            to_bail(let("bool", "(eq long " + let("long", "(cshr long " + r + " " + k + ")") + " " + ia + ")"));
            const std::string w = let("long", "(wshl long " + r + " (const long 1))");
            to_bail(let("bool", "(eq long " + let("long", "(cshr long " + w + " (const long 1))") + " " + r + ")"));
            const std::string tagged = let("long", "(or long " + w + " (const long 1))");
            o << "  (set " << reg(a) << " " << tagged << ")\n";
            if (!push_done.empty()) o << "  (label " << push_done << ")\n";
          } else if (name == "!=") {
            set_bool(a, let("bool", "(ne long " + reg(a) + " " + reg(a + 1) + ")"));
          } else if (name == ">>") {  // (2i+1 >> k is 2(i >> k) or that plus 1)
            const std::string k = let("long", "(cshr long " + reg(a + 1) + " (const long 1))");
            to_bail(let("bool", "(lt.u long " + k + " (const long 63))"));
            const std::string r = let("long", "(cshr long " + reg(a) + " " + k + ")");
            const std::string tagged = let("long", "(or long " + r + " (const long 1))");
            o << "  (set " << reg(a) << " " << tagged << ")\n";
          } else {
            const std::string r = let("long", std::string("(") + (name == "&" ? "and" : name == "|" ? "or" : "xor") + " long " + reg(a) + " " + reg(a + 1) + ")");
            const std::string tagged = name == "^" ? let("long", "(or long " + r + " (const long 1))") : r;
            o << "  (set " << reg(a) << " " << tagged << ")\n";
          }
          break;
        }
        // a method of the receiver's class, told by its class word as RECV_GUARD tells it: a reader's slot or the method's
        // fast code; a receiver of no such class bails
        if (!ivar_direct_on() || g_shared_dispatch) return false;
        // slot j of an accessor of the classes (emit_accessor_guarded's: one slot in each layout), or -1
        auto acc_slot = [&](const std::pair<std::string, bool> &acc, const std::vector<std::string> &classes) {
          long j = 0;
          for (std::size_t k = 0; k < classes.size() && j >= 0; ++k) {
            if (g_ivar_fam.count(classes[k]) == 0) return -1L;
            const std::vector<std::string> &lay = g_ivar_layout.at(classes[k]);
            const auto at = std::find(lay.begin(), lay.end(), acc.first);
            const long s = at == lay.end() ? -1 : static_cast<long>(at - lay.begin());
            j = k == 0 || s == j ? s : -1;
          }
          return j;
        };
        // method m on the object at p (its class's pointer clp): a reader's or a writer's slot, or the method's fast code
        auto run = [&](int m, const std::string &p, const std::string &clp, const std::vector<std::string> &classes, int cid = -1) {
          const auto acc = sh.accessors.find(m);
          if (acc == sh.accessors.end()) return call_fe(m, reg(a), a, n);
          const long j = n != (acc->second.second ? 1u : 0u) ? -1 : acc_slot(acc->second, classes);
          if (j < 0) return false;
          const std::string fam = let("int", "(load int " + let("(ptr int)", "(offset " + clp + " " + num(kClsFam) + ")") + ")");
          to_bail(let("bool", "(ne int " + fam + " (const int 0))"));
          const std::string ns = let("unsigned_char", "(load unsigned_char " + let(P, "(offset " + p + " " + num(kObjNslot) + ")") + ")");
          to_bail(let("bool", "(lt.u unsigned_char (const unsigned_char " + num(j) + ") " + ns + ")"));
          if (acc->second.second) {
            set_slot(p, j, reg(a + 1));
            o << "  (set " << reg(a) << " " << reg(a + 1) << ")\n";
          } else {
            slot(p, j, a, cid >= 0 && !in_init && solid(cid, acc->second.first));
          }
          return true;
        };
        // a receiver whose class the facts prove (an instance, or nil or an instance): the one method its classes find, with no
        // test of the class (proven_arm); nil leaves
        {
          int k = kind(i, a);
          bool or_nil = false;
          if (k == kTyNone && i < maybe.size()) {
            if (const auto mk = maybe[i].find(a); mk != maybe[i].end()) {
              k = mk->second;
              or_nil = true;
            }
          }
          std::vector<std::string> classes;
          const int m = !guard_table_mode() && (ty_is_inst_x(k) || ty_is_inst(k)) ? proven_arm(sh, k, name, n, classes) : -1;
          // (a method with fast code, or an accessor with a slot: tried on a copy of the text, kept only when it is made)
          if (m >= 0) {
            const int cid = ty_is_inst_x(k) ? inst_x_id(k) : (k - kTyObj) / 2;
            const std::string before = o.str();
            const bool was = writes;
            const std::size_t entries = logged.size();
            if (or_nil) to_bail(let("bool", "(ne long " + reg(a) + " (const long 4))"));
            const std::string p = deref(reg(a));
            const std::string clp = let(P, "(load " + P + " " + let("(ptr " + P + ")", "(offset " + p + " 0)") + ")");
            if (run(m, p, clp, classes, cid)) break;
            o.str(before);
            o.seekp(0, std::ios_base::end);
            writes = was;
            logged.resize(entries);
          }
        }
        const auto arms = recv_guard_arms(sh, name, n);
        if (arms.empty() || guard_table_mode()) return false;
        const std::string p = obj(reg(a), kGcObj), done = new_label();
        const std::string clp = let(P, "(load " + P + " " + let("(ptr " + P + ")", "(offset " + p + " 0)") + ")");
        const std::string cl = let("long", "(load long " + let("(ptr long)", "(offset " + p + " 0)") + ")");
        bool any = false;
        for (const auto &arm : arms) {
          const std::string next = new_label(), here = new_label();
          for (const std::string &cls : arm.second) {
            const std::size_t ci = g_binding.cells.emplace(cls, g_binding.cells.size()).first->second;
            const std::string w = let("long", "(load long " + let("(ptr long)", "(offset @\"mrbbc_clsw\" " + std::to_string(ci * g_pointer_bytes) + ")") + ")");
            const std::string is = let("bool", "(eq long " + cl + " " + w + ")");
            o << "  (if " << is << " (then (goto " << here << ")))\n";
          }
          o << "  (goto " << next << ")\n  (label " << here << ")\n";
          const std::string before = o.str();
          const bool was = writes;
          const std::size_t entries = logged.size();
          if (run(arm.first, p, clp, arm.second)) {
            o << "  (goto " << done << ")\n";
            any = true;
          } else {
            o.str(before);
            o.seekp(0, std::ios_base::end);
            writes = was;
            logged.resize(entries);
            o << "  " << bail << "\n";
          }
          o << "  (label " << next << ")\n";
        }
        if (!any) return false;
        o << "  " << bail << "\n  (label " << done << ")\n";
        break;
      }
      case mrb::OP_JMP:
        o << "  (goto " << label(jump_target(in, s16(x.at(0)))) << ")\n";
        open = false;
        break;
      case mrb::OP_JMPIF: case mrb::OP_JMPNOT: case mrb::OP_JMPNIL: {
        const std::string l = label(jump_target(in, s16(x.at(1))));
        std::string cnd;
        if (in.op == mrb::OP_JMPNIL) {
          cnd = let("bool", "(eq long " + reg(a) + " (const long 4))");
        } else if (bool_at + 1 == step_at && bool_reg == a && targets.count(in.pc) == 0) {
          rawreg[a] = 0;
          o << "  (if " << bool_cond << (in.op == mrb::OP_JMPIF ? " (then (goto " + l + ")))\n" : " (then) (else (goto " + l + ")))\n");
          break;
        } else {  // (nil is 4 and false 0; a slot's word that nothing reads again, RAW_SLOT: unset is 12, and a Float leaves)
          const bool rawa = rawreg.at(a) != 0;
          rawreg[a] = 0;
          const std::string t = let("long", "(and long " + reg(a) + " (const long " + (rawa ? "-13" : "-5") + "))");
          if (rawa) {
            // (one test where the word is true: only a word of 0, 4, 8 or 12 is then looked at for the Float's 8)
            const std::string tr = let("bool", "(ne long " + t + " (const long 0))");
            if (in.op == mrb::OP_JMPIF) {
              o << "  (if " << tr << " (then (goto " << l << ")))\n";
              to_bail(let("bool", "(ne long " + reg(a) + " (const long 8))"));
            } else {
              o << "  (if " << tr << " (then) (else\n";
              to_bail(let("bool", "(ne long " + reg(a) + " (const long 8))"));
              o << "  (goto " << l << ")))\n";
            }
            break;
          }
          cnd = let("bool", std::string("(") + (in.op == mrb::OP_JMPIF ? "ne" : "eq") + " long " + t + " (const long 0))");
        }
        o << "  (if " << cnd << " (then (goto " << l << ")))\n";
        break;
      }
      case mrb::OP_RETURN_BLK:  // (a method's: lower_irep's)
      case mrb::OP_RETURN: leave(reg(a)); returns = true; open = false; break;
      case mrb::OP_RETSELF: leave(reg(0)); returns = true; open = false; break;
      case mrb::OP_RETNIL: leave("(const long 4)"); returns = true; open = false; break;
      case mrb::OP_RETTRUE: leave("(const long 20)"); returns = true; open = false; break;
      case mrb::OP_RETFALSE: leave("(const long 0)"); returns = true; open = false; break;
      case mrb::OP_STOP:
        break;
      default:
        return false;
    }
    return true;
  };
  // RAW_SLOT: before instruction i, the registers that hold a slot's word and are read later are settled, but where the
  // instruction's own use is a test that leaves on 8 and 12 (a small integer's, an object's) or, for a jump on a register
  // nothing reads again, the truth of the word. A jump and an instruction with reads not listed here settle them all.
  const std::vector<std::vector<bool>> &raw_live = arrs_liveness(irep, insns);
  std::map<std::size_t, std::size_t> raw_at;
  for (std::size_t i = 0; i < insns.size(); ++i) raw_at[insns[i].pc] = i;
  auto raw_use = [&](const mrb::Insn &in) {
    RegUse u = reg_use(in);
    if (in.op == mrb::OP_SSEND || in.op == mrb::OP_SSEND0) u.use.erase(std::remove(u.use.begin(), u.use.end(), in.args.at(0)), u.use.end());
    return u;
  };
  auto raw_prep = [&](std::size_t i) {
    if (std::find(rawreg.begin(), rawreg.end(), 1) == rawreg.end()) return;
    const mrb::Insn &in = insns[i];
    const auto &x = in.args;
    const std::uint32_t a = x.empty() ? 0 : x[0];
    small_fact = [&, i](std::uint32_t r) { return kind(i, r) == kTySmall; };
    long long lv = 0;
    bool listed = loadi_value(in, lv), jump = false;
    std::set<std::uint32_t> safe;
    auto int_use = [&](std::uint32_t r) {
      if (r < irep.nregs && !small_fact(r)) safe.insert(r);
    };
    switch (in.op) {
      case mrb::OP_NOP: case mrb::OP_LOADI8: case mrb::OP_LOADINEG: case mrb::OP_LOADI16: case mrb::OP_LOADL: case mrb::OP_LOADNIL:
      case mrb::OP_LOADTRUE: case mrb::OP_LOADFALSE: case mrb::OP_LOADSELF: case mrb::OP_GETCONST: case mrb::OP_GETIV:
      case mrb::OP_MOVE: case mrb::OP_SETIV:
        listed = true;
        break;
      case mrb::OP_SSEND0:
        listed = self_slot.count(in.pc) != 0;  // (a reader of self)
        break;
      case mrb::OP_EQ: case mrb::OP_LT: case mrb::OP_LE: case mrb::OP_GT: case mrb::OP_GE: case mrb::OP_ADD: case mrb::OP_SUB:
      case mrb::OP_MUL: case mrb::OP_DIV:
        listed = true;
        int_use(a);
        int_use(a + 1);
        break;
      case mrb::OP_ADDI: case mrb::OP_SUBI:
        listed = true;
        int_use(a);
        break;
      case mrb::OP_GETIDX:
        listed = true;
        if (kind(i, a) == kTyNone && !(i < maybe.size() && maybe[i].count(a) != 0)) safe.insert(a);
        int_use(a + 1);
        break;
      case mrb::OP_AREF:
        listed = true;
        safe.insert(x.at(1));
        break;
      case mrb::OP_SEND: {
        // the operators of two small integers; `ary << v` tells its receiver by the word and tests it as an object
        const std::string name = sym_at(irep, x.at(1), in.pc);
        if (x.at(2) != 1 || !(name == "&" || name == "|" || name == "^" || name == "!=" || name == ">>" || name == "<<" || name == "%")) break;
        listed = true;
        if (name == "<<" && a + 1 < irep.nregs && !small_fact(a) && ary_index_plain(sh, "<<")) {
          if (!is_ary(kind(i, a))) safe.insert(a);
        } else {
          int_use(a);
          int_use(a + 1);
        }
        break;
      }
      case mrb::OP_JMPIF: case mrb::OP_JMPNOT: {
        listed = jump = true;
        const auto to = raw_at.find(jump_target(in, s16(x.at(1))));
        if (to != raw_at.end() && a < irep.nregs && !raw_live[i + 1][a] && !raw_live[to->second][a]) safe.insert(a);
        break;
      }
      default:
        if (!listed) jump = true;  // (a jump, a return, or reads not listed: all are settled)
        break;
    }
    const RegUse u = raw_use(in);
    if (u.all) jump = true;
    for (std::uint32_t r = 0; r < irep.nregs; ++r) {
      if (!rawreg[r]) continue;
      const bool read = std::find(u.use.begin(), u.use.end(), r) != u.use.end();
      if (!raw_live[i][r] && !read) rawreg[r] = 0;  // (nothing reads it again)
      else if (safe.count(r) != 0) continue;
      else if (jump || read) settle(r);
    }
  };
  std::size_t last = 0;
  for (std::size_t i = 1; i < insns.size(); ++i) {
    const mrb::Insn &in = insns[i];
    if (targets.count(in.pc) != 0) {
      // (RAW_SLOT: every way to a label has the values; the one that falls in settles them here)
      for (std::uint32_t r = 0; r < irep.nregs; ++r) {
        if (open && raw_live[i][r]) settle(r);
        rawreg[r] = 0;
      }
      if (last != 0) span[last].second = o.size();  // (the values settled here are the falling way's)
      o << "  (label " << label(in.pc) << ")\n";
      open = true;
    }
    step_at = i;
    if (!open && in.op != mrb::OP_STOP) continue;  // (after a return or a jump, with no label)
    const std::streampos mark = o.tellp();
    const bool was = writes;
    const std::size_t entries = logged.size();
    at_insn = i;
    last = i;
    raw_prep(i);
    // (what the instruction writes is a value, but a slot's word that its own code reads: slot marks it)
    for (const std::uint32_t r : raw_use(in).def) {
      if (r < irep.nregs && !(cond_jump(in.op) && r == (in.args.empty() ? 0 : in.args[0]))) rawreg[r] = 0;
    }
    if (!step(i)) {
      std::string kept = o.str();
      kept.resize(static_cast<std::size_t>(mark));
      o.str(kept);
      o.seekp(0, std::ios_base::end);
      writes = was;
      logged.resize(entries);
      o << "  " << bail << "\n";
      open = false;
      left[i] = 1;
    }
    span[i] = {static_cast<std::size_t>(mark), o.size()};
  }
  if (g_fe_last_write && !standalone && !logged.empty()) {
    // (from the last write to the first: an entry that goes takes its own way out, the log's room, with it)
    const std::string &t = o.text();
    std::map<std::size_t, std::size_t> cut;  // from -> to
    auto leaves = [&](std::size_t from, std::size_t to) {
      for (std::size_t at = t.find(bail, from); at != std::string::npos && at < to; at = t.find(bail, at + 1)) {
        const auto c = cut.upper_bound(at);
        if (c == cut.begin() || std::prev(c)->second <= at) return true;
      }
      return false;
    };
    std::map<std::size_t, std::size_t> at;
    for (std::size_t i = 0; i < insns.size(); ++i) at[insns[i].pc] = i;
    for (auto w = logged.rbegin(); w != logged.rend(); ++w) {
      const auto own = path_end.find(w->from);
      if (leaves(w->to, own != path_end.end() ? own->second : span[w->insn].second)) continue;
      std::vector<char> seen(insns.size(), 0);
      std::vector<std::size_t> work;
      auto follow = [&](std::size_t i) {
        const mrb::Insn &in = insns[i];
        if (in.op == mrb::OP_RETURN || in.op == mrb::OP_RETURN_BLK || in.op == mrb::OP_RETSELF || in.op == mrb::OP_RETNIL ||
            in.op == mrb::OP_RETTRUE || in.op == mrb::OP_RETFALSE || in.op == mrb::OP_STOP)
          return;
        if (in.op == mrb::OP_JMP) {
          work.push_back(at.at(jump_target(in, s16(in.args.at(0)))));
          return;
        }
        if (cond_jump(in.op)) work.push_back(at.at(jump_target(in, s16(in.args.at(1)))));
        work.push_back(i + 1);
      };
      follow(w->insn);
      bool kept = false;
      while (!kept && !work.empty()) {
        const std::size_t i = work.back();
        work.pop_back();
        if (i >= insns.size() || seen[i]) continue;
        seen[i] = 1;
        kept = left[i] != 0 || leaves(span[i].first, span[i].second);
        if (!kept) follow(i);
      }
      if (!kept) cut[w->from] = w->to;
    }
    if (!cut.empty()) {
      std::string text;
      std::size_t done = 0;
      for (const auto &c : cut) {
        text.append(t, done, c.first - done);
        done = c.second;
      }
      text.append(t, done, std::string::npos);
      o.str(std::move(text));
      o.seekp(0, std::ios_base::end);
    }
  }
  // (fast code that leaves on every way to a return would only cost: some return is reached past no such instruction)
  {
    std::map<std::size_t, std::size_t> at;
    for (std::size_t i = 0; i < insns.size(); ++i) at[insns[i].pc] = i;
    std::vector<char> seen(insns.size(), 0);
    std::vector<std::size_t> work{1};
    bool reached = false;
    while (!work.empty()) {
      const std::size_t i = work.back();
      work.pop_back();
      if (i >= insns.size() || seen[i]) continue;
      seen[i] = 1;
      if (left[i]) continue;
      const mrb::Insn &in = insns[i];
      if (in.op == mrb::OP_RETURN || in.op == mrb::OP_RETURN_BLK || in.op == mrb::OP_RETSELF || in.op == mrb::OP_RETNIL ||
          in.op == mrb::OP_RETTRUE || in.op == mrb::OP_RETFALSE) {
        reached = true;
        continue;
      }
      if (in.op == mrb::OP_STOP) continue;
      if (in.op == mrb::OP_JMP) {
        work.push_back(at.at(jump_target(in, s16(in.args.at(0)))));
        continue;
      }
      if (cond_jump(in.op)) work.push_back(at.at(jump_target(in, s16(in.args.at(1)))));
      work.push_back(i + 1);
    }
    if (!reached) return {};
  }
  {
    // (what comes here from above leaves, as before the cell's own code stood here)
    o << "  (goto \"fe" << bail_tag << "x\")\n  (label \"fe" << bail_tag << "a\")\n  (unlikely)\n";
    if (gated) {
      // (the caller's guard failed: the call, and nothing is counted; a bit another activation left set: fast code)
      if (via_guard) o << "  (if " << inl->ok << " (then) (else (goto \"fe" << bail_tag << "o\")))\n";
      spent = let("long", "(load long " + budget + ")");
      const std::string none = let("bool", "(eq long " + spent + " (const long 0))");
      o << "  (if " << none << " (then\n";
      gate_sync(false);
      o << "  (goto \"fe" << bail_tag << "g\")))\n";
    }
    const std::string over = let("bool", "(lt.s long (const long " + num(kFeBudget) + ") " + spent + ")");
    const std::string on = let("long", "(wadd long " + spent + " (const long 1))");
    const std::string again = let("bool", "(lt.s long (const long " + num(kFeBudget + kFeRetry) + ") " + on + ")");
    o << "  (if " << over << " (then (if " << again << " (then (store long " << budget << " (const long " << num(kFeAgain)
      << "))) (else (store long " << budget << " " << on << "))) (goto \"fe" << bail_tag << "o\")))\n";
    const std::string less = let("long", "(wsub long " + spent + " (const long 1))");
    o << "  (store long " << budget << " " << less << ")\n";
    if (gated) {
      const std::string back = let("bool", "(eq long " + less + " (const long 0))");
      o << "  (if " << back << " (then\n";
      gate_sync(false);
      o << "  ))\n";
    }
    o << "  (goto \"fe" << bail_tag << "g\")\n";
    o << "  (label \"fe" << bail_tag << "x\")\n";
    const std::string now = let("long", "(load long " + budget + ")");
    const std::string more = let("long", "(wadd long " + now + " (const long " + num(kFeLeave) + "))");
    o << "  (store long " << budget << " " << more << ")\n";
    if (gated) gate_sync(true);
    o << "  (label \"fe" << bail_tag << "o\")\n  " << bail_out << "\n";
  }
  if (!returns || open) return {};
  sh.data << "(global " << budget.substr(1) << " (array 8 char) 8 8 (static)" << cache_cell_tls() << " (init (zero 0 8)))\n";
  return o.str();
}

std::string fe_inline(Ctx &c, int m, const std::string &ret, const std::string &argv, long n, const std::string &call);
// the function's undo log (a slot outside the frame), made once
void fe_log_slot(Ctx &c) {
  if (std::find_if(c.raw_slots.begin(), c.raw_slots.end(), [](const auto &r) { return r.first == "felog"; }) == c.raw_slots.end())
    c.raw_slots.emplace_back("felog", 8 + 16 * kFeLog);
}

// A call of method m from a body's own code (its vector at argv, the value to ret): the method's fast code first, on the words of
// the vector, and `call` (the call as it was, with what it asks of the callee) where that leaves. Fast code that writes takes
// an undo log of this function. The value is the one the callee's entry would give, since that entry starts with the same code.
std::string fe_wrap(Ctx &c, int m, const std::string &ret, const std::string &argv, const std::string &argc, const std::string &kw,
                    const std::string &call) {
  if (!g_fast_entry || kw != "(const long 0)" || argc.compare(0, 12, "(const long ") != 0 || c.sh.accessors.count(m) != 0) return call;
  const long n = std::atol(argc.c_str() + 12);
  if (n < 0 || n > 8 || argc != "(const long " + num(n) + ")") return call;
  if (const std::string own = fe_inline(c, m, ret, argv, n, call); !own.empty()) return own;
  const std::string fn = fe_function(c.sh, m, static_cast<unsigned>(n));
  if (fn.empty()) return call;
  std::string s, args, undo;
  for (long i = 0; i <= n; ++i) {
    const std::string p = c.fresh(), w = c.fresh();
    s += "(let " + p + " (ptr long) (offset " + argv + " " + num(i * 8) + "))\n  (let " + w + " long (load long " + p + "))\n  ";
    args += " " + w;
  }
  if (g_fe_writes.count(m) != 0) {
    // fast code that writes: an undo log of this function (the one its own fast code has), emptied before the call; where
    // the fast code leaves, mrbbc_fe_undo takes its writes back before the call is made
    fe_log_slot(c);
    const std::string lp = c.fresh(), cp = c.fresh();
    s += "(let " + lp + " (ptr unsigned_char) (offset $\"felog\" 0))\n  (let " + cp + " (ptr long) (offset " + lp + " 0))\n  (store long " + cp +
         " (const long 0))\n  ";
    args += " " + lp;
    undo = "(eval (call void &\"mrbbc_fe_undo\" " + lp + ")) ";
  }
  const std::string r = c.fresh(), ok = c.fresh(), rp = c.fresh();
  s += "(let " + r + " long (call long &\"" + fn + "\"" + args + "))\n  (let " + ok + " bool (ne long " + r + " (const long 8)))\n  ";
  const std::string done = "\"fe" + c.fresh().substr(1) + "d\"";
  c.fe_done.push_back(done);
  s += "(let " + rp + " (ptr long) (offset " + ret + " 0))\n  (if " + ok + " (then (store long " + rp + " " + r + ") (goto " + done + ")))\n  (unlikely)\n  " + undo + call;
  return s;
}

// FE_INLINE: the fast code of method m at a call of it from a body's own code, in place of a call of its function (fe_wrap):
// the same code on the words of the call's vector, with the call as it was where it leaves (after mrbbc_fe_undo, when it
// writes). Small bodies only, and so many a function. "" where the call keeps the function.
constexpr int kFeInlineInsns = 100, kFeInlineSites = 32;
constexpr int kFeGateBits = 31;  // (FE_GATE: a site's bit is a 32-bit immediate of the test)
bool g_fe_gate = true;  // (no switch of its own: --no-fast-entry has no fast code and no word)
int g_fe_gates = 0;     // (the functions' words, mrbbc_fegN)
bool g_fe_inline_on = true;
std::string fe_inline(Ctx &c, int m, const std::string &ret, const std::string &argv, long n, const std::string &call) {
  Shared &sh = c.sh;
  if (!g_fe_inline_on || !g_fe_calls || c.fe_inlines >= kFeInlineSites || m < g_method_base ||
      static_cast<std::size_t>(m - g_method_base) >= sh.methods.size() || g_fe_open.count(m) != 0)
    return {};
  if (const auto it = g_fe_fns.find(m); it != g_fe_fns.end() && it->second.empty()) return {};  // (it has no fast code)
  const mrb::Irep *body = method_body(sh, m);
  if (body == nullptr || sh.pruned.count(body) != 0 || sh.instance_defs.count(body) == 0) return {};
  std::vector<mrb::Insn> head;
  try {
    head = decode_lowered(*body);
  } catch (const std::exception &) {
    return {};
  }
  if (head.empty() || head[0].op != mrb::OP_ENTER || head[0].args.at(0) != static_cast<std::uint32_t>(n) << 18 ||
      static_cast<int>(head.size()) > kFeInlineInsns)
    return {};
  const std::string tag = c.fresh().substr(1), logp = c.fresh();
  FeInline fi;
  fi.argv = argv, fi.ret = ret, fi.done = "\"fe" + tag + "d\"";
  std::string pre;
  if (!c.ivar_ok.empty()) {
    // (the function's own self, R(0): the guard is about it, whatever register an inlined body calls its self)
    const std::string sp = c.fresh(), sw = c.fresh();
    pre = "(let " + sp + " (ptr long) (offset %" + std::to_string(kFirstReg) + " 0))\n  (let " + sw + " long (load long " + sp + "))\n  ";
    fi.ok = c.ivar_ok;
    fi.self = sw;
    fi.cref = c.ivar_cref;
    fi.need = c.ivar_need;
    fi.recv_self = g_fe_self_site && c.fe_recv_self;
    if (!c.fe_gate.empty() && c.fe_inlines < kFeGateBits) {
      fi.gate = c.fe_gate, fi.gate_ok = c.fe_gate_ok, fi.gate_cell = c.fe_gate_cell;
      fi.bit = c.fe_inlines;
    }
  }
  const std::string left = "\"fe" + tag + "b\"";
  Ctx fc(sh, *body, Kind::Method, body->nregs);
  fc.next = c.next;
  bool writes = false;
  g_fe_open.insert(m);
  g_fe_inline = &fi;
  const std::string text = fast_body(fc, static_cast<unsigned long>(n), false, "(goto " + left + ")", logp, writes);
  g_fe_inline = nullptr;
  g_fe_open.erase(m);
  c.next = fc.next;
  if (text.empty()) return {};
  ++c.fe_inlines;
  std::string s = pre, undo;
  if (writes) {
    fe_log_slot(c);
    const std::string cp = c.fresh();
    s += "(let " + logp + " (ptr unsigned_char) (offset $\"felog\" 0))\n  (let " + cp + " (ptr long) (offset " + logp + " 0))\n  (store long " + cp +
         " (const long 0))\n  ";
    undo = "(eval (call void &\"mrbbc_fe_undo\" " + logp + ")) ";
  }
  // (the text's lines are indented but the first, which follows what is here or the caller's own indent)
  // (the fast code's way out is the caller's to place, fe_done: behind its test for an unwinding, which that way needs not)
  c.fe_done.push_back(fi.done);
  return s + text.substr(text.compare(0, 2, "  ") == 0 ? 2 : 0) + "  (label " + left + ")\n  (unlikely)\n  " + undo + call;
}

std::string fast_entry_ir(Ctx &c, unsigned long req, const std::string &bail, bool counted) {
  // the fast code leaves by `undo`, which takes back its writes (the log is a slot of the function, outside the frame) before
  // the body's own code starts at `bail`
  const std::string logp = c.fresh(), undo = "\"fe" + c.fresh().substr(1) + "u\"", P = "(ptr unsigned_char)";
  bool writes = false;
  g_fe_counted = counted;
  const std::string text = fast_body(c, req, false, "(goto " + undo + ")", logp, writes);
  g_fe_counted = false;
  if (text.empty()) return {};
  IrText o;
  if (writes) {
    fe_log_slot(c);
    o << "  (let " << logp << " " << P << " (offset $\"felog\" 0))\n";
    const std::string cp = c.fresh();
    o << "  (let " << cp << " (ptr long) (offset " << logp << " 0))\n  (store long " << cp << " (const long 0))\n";
  }
  o << text << "  (label " << undo << ")\n";
  if (writes) {
    const std::string n = c.fresh(), cp = c.fresh(), base = c.fresh(), again = "\"fe" + c.fresh().substr(1) + "a\"", z = c.fresh(), off = c.fresh(), e = c.fresh(),
                      ap = c.fresh(), addr = c.fresh(), op = c.fresh(), old = c.fresh(), n1 = c.fresh();
    o << "  (let " << cp << " (ptr long) (offset " << logp << " 0))\n  (let " << n << " long (load long " << cp << "))\n";
    o << "  (let " << base << " " << P << " (offset " << logp << " 8))\n  (label " << again << ")\n";
    o << "  (let " << z << " bool (eq long " << n << " (const long 0)))\n  (if " << z << " (then (goto " << bail << ")))\n";
    o << "  (let " << n1 << " long (wsub long " << n << " (const long 1)))\n  (set " << n << " " << n1 << ")\n";
    o << "  (let " << off << " long (wmul long " << n << " (const long 16)))\n  (let " << e << " " << P << " (offset " << base << " " << off << "))\n";
    o << "  (let " << ap << " (ptr (ptr long)) (offset " << e << " 0))\n  (let " << addr << " (ptr long) (load (ptr long) " << ap << "))\n";
    o << "  (let " << op << " (ptr long) (offset " << e << " 8))\n  (let " << old << " long (load long " << op << "))\n";
    o << "  (store long " << addr << " " << old << ")\n  (goto " << again << ")\n";
  }
  return o.str();
}

// What a loop's copy starts with beside the facts the lowering reads (seed): the kinds of raw that type_facts leaves out, a
// value that may be nil and a site's Array or Hash, so that NIL_SPLIT and ARRAY_ELEMS hold in the copy as in the loop
void seed_extras(RegFacts &seed, const RegFacts &raw) {
  for (const auto &e : raw) {
    if (seed.count(e.first) == 0 && e.second != kTyBot && e.second != kTyNone && (ty_has_nil(e.second) || arrs_class(e.second) >= 0))
      seed[e.first] = e.second;
  }
}

// Whether a block of the body returns from it (`xs.each { |x| return x }`): the body's own returns are then not all of them
bool block_returns(const mrb::Irep &body) {
  for (const mrb::Irep &child : body.reps) {
    for (const mrb::Insn &in : decode_lowered(child)) {
      if (in.op == mrb::OP_RETURN_BLK) return true;
    }
    if (block_returns(child)) return true;
  }
  return false;
}

// Cross-method class and value pools (CLASS_POOLS: bc2cpp's codegen_class_pools.rb):
// - g_const_val_pool: bare constants assigned by OP_SETCONST whose sites all agree on a TyK.
// - g_ivar_pool: (class_id, ivar) pairs assured by initialize before self escapes and whose SETIVs all agree on a TyK.
// - g_unique_ret_fact / g_class_ret_fact: return TyK of direct-resolvable program methods.
int flow_owner(const Shared &sh, int m);

void class_pools_prepare(Shared &sh, const mrb::Irep &root) {
  g_flow_sh = &sh;  // (type_facts_raw asks it of freeze)
  g_ivar_pool.clear();
  g_init_ireps.clear();
  g_const_val_pool.clear();
  g_global_val_pool.clear();
  g_unique_ret_fact.clear();
  g_class_ret_fact.clear();
  if (g_module_mode || sh.direct_disabled || g_self_fact.empty()) return;

  // Global variables set unconditionally at top level (root) before any send could read them, with no conflicting SETGV.
  // A global read before its top-level assignment (or after any send in root that could call a reader) is excluded.
  std::set<std::string> root_setgv;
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
    std::set<std::string> read_before;
    std::size_t send_count = 0;
    for (std::size_t i = 0; i < rinsns.size(); ++i) {
      const mrb::Insn &in = rinsns[i];
      if (in.op == mrb::OP_GETGV && in.args.at(1) < root.syms.size()) {
        read_before.insert(sym_at(root, in.args.at(1), in.pc));
      } else if (is_send(in.op)) {
        ++send_count;
      } else if (in.op == mrb::OP_SETGV && in.args.at(1) < root.syms.size()) {
        const bool only_own_new = send_count == 0 ||
            (send_count == 1 && i > 0 && (rinsns[i - 1].op == mrb::OP_SEND0 || rinsns[i - 1].op == mrb::OP_SEND) &&
             rinsns[i - 1].args.at(0) == in.args.at(0) && rinsns[i - 1].args.at(1) < root.syms.size() &&
             sym_at(root, rinsns[i - 1].args.at(1), rinsns[i - 1].pc) == "new");
        if (!only_own_new) continue;
        bool skipped = false;
        for (const auto &s : skips) {
          if (s.first < in.pc && in.pc < s.second) { skipped = true; break; }
        }
        const std::string gname = sym_at(root, in.args.at(1), in.pc);
        if (!skipped && read_before.count(gname) == 0) root_setgv.insert(gname);
      }
    }
  }
  auto special_gvar = [](const std::string &g) {
    if (g.size() < 2 || g[0] != '$') return true;
    const unsigned char ch = static_cast<unsigned char>(g[1]);
    return !((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || ch == '_');
  };

  bool no_complex = false;
  if (sh.gems != nullptr) {
    for (const std::string &h : sh.gems->hidden_classes()) no_complex = no_complex || h == "Complex";
  }

  bool ivar_safe = sh.dyn_writer < 0 && sh.native_names.count("instance_variable_set") == 0 &&
                   sh.native_names.count("remove_instance_variable") == 0;
  std::set<std::string> blacklisted_ivars;
  for (const auto &acc : sh.accessors) {
    if (acc.second.second) blacklisted_ivars.insert(acc.second.first);
  }
  std::set<std::string> non_val_consts = {"Object", "Kernel", "BasicObject", "Numeric", "Comparable", "Enumerable",
                                          "TRUE",   "FALSE",  "NIL",         "ARGV",    "ENV",        "STDIN",
                                          "STDOUT", "STDERR"};
  for (const auto &kv : kCoreSuper) non_val_consts.insert(kv.first);

  const std::vector<const mrb::Irep *> all = irep_tree(root);

  for (const mrb::Irep *irep : all) {
    const auto mn = sh.method_names.find(irep);
    if (mn != sh.method_names.end() && mn->second == "initialize" && g_self_fact.count(irep) != 0) {
      g_init_ireps.insert(irep);
    }
    for (const mrb::Insn &in : decode_lowered(*irep)) {
      if (in.op == mrb::OP_CLASS || in.op == mrb::OP_MODULE || in.op == mrb::OP_SETMCNST) {
        if (in.args.at(1) < irep->syms.size()) non_val_consts.insert(sym_at(*irep, in.args.at(1), in.pc));
      } else if (in.op == mrb::OP_SETIV && in.args.at(1) < irep->syms.size()) {
        if (g_self_fact.count(irep) == 0) blacklisted_ivars.insert(sym_at(*irep, in.args.at(1), in.pc));
      } else if (is_send(in.op) && in.args.at(1) < irep->syms.size()) {
        const std::string sname = sym_at(*irep, in.args.at(1), in.pc);
        if (sname == "instance_variable_set" || sname == "remove_instance_variable")
          ivar_safe = false;
      }
    }
  }

  // Classes with no subclasses in g_class_chain, and ivars assured by their initialize before self escapes.
  std::set<std::string> has_subclass;
  for (const auto &kv : g_class_chain) {
    for (std::size_t j = 1; j < kv.second.size(); ++j) has_subclass.insert(kv.second[j]);
  }
  std::map<std::pair<int, std::string>, bool> assured_ivars;
  if (ivar_safe && !g_subclass_unknown) {
    for (const mrb::Irep *init : g_init_ireps) {
      const int cid = (g_self_fact.at(init) - kTyObj) / 2;
      const std::string &scope = g_fact_classes.at(static_cast<std::size_t>(cid));
      if (has_subclass.count(scope) != 0 || g_class_chain.count(scope) == 0) continue;
      // (a store that a rescue or an ensure of the body may skip is not assured)
      if (!init->catches.empty()) continue;
      std::set<std::string> seen_get;
      for (const mrb::Insn &in : decode_lowered(*init)) {
        if (in.op == mrb::OP_ENTER || in.op == mrb::OP_NOP || in.op == mrb::OP_MOVE || in.op == mrb::OP_LOADNIL ||
            in.op == mrb::OP_LOADTRUE || in.op == mrb::OP_LOADFALSE || in.op == mrb::OP_LOADSYM ||
            in.op == mrb::OP_LOADL || in.op == mrb::OP_STRING || in.op == mrb::OP_FSTRING || in.op == mrb::OP_ARRAY ||
            in.op == mrb::OP_ARRAY2 || in.op == mrb::OP_HASH || in.op == mrb::OP_RANGE_INC ||
            in.op == mrb::OP_RANGE_EXC || in.op == mrb::OP_GETCONST || in.op == mrb::OP_GETMCNST ||
            in.op == mrb::OP_LOADI_0 || in.op == mrb::OP_LOADI_1 || in.op == mrb::OP_LOADI_2 ||
            in.op == mrb::OP_LOADI_3 || in.op == mrb::OP_LOADI_4 || in.op == mrb::OP_LOADI_5 ||
            in.op == mrb::OP_LOADI_6 || in.op == mrb::OP_LOADI_7 || in.op == mrb::OP_LOADI__1 ||
            in.op == mrb::OP_LOADI8 || in.op == mrb::OP_LOADINEG || in.op == mrb::OP_LOADI16 ||
            in.op == mrb::OP_LOADI32 || in.op == mrb::OP_ARGARY || in.op == mrb::OP_GETUPVAR) {
          continue;
        }
        if (in.op == mrb::OP_SEND || in.op == mrb::OP_SEND0 || in.op == mrb::OP_SENDB) {
          // A SEND (e.g. Foo.new) cannot pass self unless LOADSELF ran first.
          continue;
        }
        if (in.op == mrb::OP_GETIV && in.args.at(1) < init->syms.size()) {
          seen_get.insert(sym_at(*init, in.args.at(1), in.pc));
          continue;
        }
        if (in.op == mrb::OP_SETIV && in.args.at(1) < init->syms.size()) {
          const std::string iv = sym_at(*init, in.args.at(1), in.pc);
          if (blacklisted_ivars.count(iv) == 0 && seen_get.count(iv) == 0) assured_ivars[{cid, iv}] = true;
          continue;
        }
        break;
      }
    }
  }

  Shared scratch;
  scratch.static_mixins = sh.static_mixins;
  direct_static_prepare(scratch, root);

  for (int iter = 0; iter < 6; ++iter) {
    // 1. Constant value pools
    std::map<std::string, int> next_consts;
    std::set<std::string> bad_consts;
    std::map<std::string, int> next_globals;
    std::set<std::string> bad_globals;
    for (const mrb::Irep *irep : all) {
      if (sh.pruned.count(irep) != 0) continue;
      if (!body_notes(*irep).has(mrb::OP_SETCONST)) continue;  // (BODY_NOTES: its facts are asked at a SETCONST only)
      const std::vector<mrb::Insn> &insns = decode_lowered(*irep);
      const TypeFacts tf = type_facts(*irep, insns, no_complex, nullptr, nullptr);
      for (std::size_t i = 0; i < insns.size(); ++i) {
        const mrb::Insn &in = insns[i];
        if (in.op == mrb::OP_SETGV && in.args.at(1) < irep->syms.size()) {
          const std::string gname = sym_at(*irep, in.args.at(1), in.pc);
          if (special_gvar(gname) || root_setgv.count(gname) == 0 || bad_globals.count(gname) != 0) continue;
          const auto rf = tf[i].find(in.args.at(0));
          const int vk = rf == tf[i].end() ? static_cast<int>(kTyNone) : rf->second;
          if (vk == kTyNone || vk == kTyNil || ty_has_nil(vk)) {
            bad_globals.insert(gname);
            next_globals.erase(gname);
            continue;
          }
          const auto cur = next_globals.find(gname);
          if (cur == next_globals.end()) {
            next_globals[gname] = vk;
          } else {
            const int j = ty_join(cur->second, vk);
            if (j == kTyNone || ty_has_nil(j)) {
              bad_globals.insert(gname);
              next_globals.erase(gname);
            } else {
              cur->second = j;
            }
          }
          continue;
        }
        if (in.op != mrb::OP_SETCONST || in.args.at(1) >= irep->syms.size()) continue;
        const std::string cname = sym_at(*irep, in.args.at(1), in.pc);
        if (non_val_consts.count(cname) != 0 || mruby_builtin_name(cname) || bad_consts.count(cname) != 0) continue;
        const auto rf = tf[i].find(in.args.at(0));
        const int vk = rf == tf[i].end() ? static_cast<int>(kTyNone) : rf->second;
        if (vk == kTyNone) {
          bad_consts.insert(cname);
          next_consts.erase(cname);
          continue;
        }
        const auto cur = next_consts.find(cname);
        if (cur == next_consts.end()) {
          next_consts[cname] = vk;
        } else {
          const int j = ty_join(cur->second, vk);
          if (j == kTyNone) {
            bad_consts.insert(cname);
            next_consts.erase(cname);
          } else {
            cur->second = j;
          }
        }
      }
    }

    // 2. Ivar pools
    std::map<std::pair<int, std::string>, int> next_ivars;
    std::set<std::pair<int, std::string>> bad_ivars;
    if (ivar_safe && !g_subclass_unknown && !assured_ivars.empty()) {
      // Collect all SETIVs per (class_scope, ivar)
      std::map<std::pair<std::string, std::string>, int> raw_ivars;
      std::set<std::pair<std::string, std::string>> raw_bad;
      for (const mrb::Irep *irep : sh.instance_defs) {
        if (sh.pruned.count(irep) != 0 || g_self_fact.count(irep) == 0) continue;
        const int cid = (g_self_fact.at(irep) - kTyObj) / 2;
        const std::string &scope = g_fact_classes.at(static_cast<std::size_t>(cid));
        if (!body_notes(*irep).has(mrb::OP_SETIV)) continue;  // (BODY_NOTES: its facts are asked at a SETIV only)
        const std::vector<mrb::Insn> &insns = decode_lowered(*irep);
        const TypeFacts tf = type_facts(*irep, insns, no_complex, nullptr, nullptr);
        for (std::size_t i = 0; i < insns.size(); ++i) {
          const mrb::Insn &in = insns[i];
          if (in.op != mrb::OP_SETIV || in.args.at(1) >= irep->syms.size()) continue;
          const std::string iv = sym_at(*irep, in.args.at(1), in.pc);
          if (blacklisted_ivars.count(iv) != 0) continue;
          const auto key = std::make_pair(scope, iv);
          if (raw_bad.count(key) != 0) continue;
          const auto rf = tf[i].find(in.args.at(0));
          const int vk = rf == tf[i].end() ? static_cast<int>(kTyNone) : rf->second;
          if (vk == kTyNone) {
            raw_bad.insert(key);
            raw_ivars.erase(key);
            continue;
          }
          const auto cur = raw_ivars.find(key);
          if (cur == raw_ivars.end()) {
            raw_ivars[key] = vk;
          } else {
            const int j = ty_join(cur->second, vk);
            if (j == kTyNone) {
              raw_bad.insert(key);
              raw_ivars.erase(key);
            } else {
              cur->second = j;
            }
          }
        }
      }
      for (const auto &[key, _] : assured_ivars) {
        const std::string &scope = g_fact_classes.at(static_cast<std::size_t>(key.first));
        const std::string &iv = key.second;
        int joined = kTyNone;
        bool ok = true, any = false;
        for (const std::string &anc : g_class_chain.at(scope)) {
          const auto akey = std::make_pair(anc, iv);
          if (raw_bad.count(akey) != 0) {
            ok = false;
            break;
          }
          const auto it = raw_ivars.find(akey);
          if (it != raw_ivars.end()) {
            joined = any ? ty_join(joined, it->second) : it->second;
            any = true;
            if (joined == kTyNone) {
              ok = false;
              break;
            }
          }
        }
        if (ok && any && joined != kTyNone) next_ivars[key] = joined;
      }
    }

    // 3. Method return facts
    std::map<std::string, int> next_unique_ret;
    std::map<std::pair<int, std::string>, int> next_class_ret;
    std::map<const mrb::Irep *, int> body_ret;
    for (const mrb::Irep *body : sh.methods) {
      if (body == nullptr || sh.pruned.count(body) != 0 || !body->catches.empty() || block_returns(*body)) continue;
      // (BODY_NOTES: a RETNIL leaves the body without a fact whatever its other returns give, and so does no return at all)
      const BodyNotes &notes = body_notes(*body);
      if (notes.has(mrb::OP_RETNIL) || !(notes.has(mrb::OP_RETURN) || notes.has(mrb::OP_RETSELF) || notes.has(mrb::OP_RETTRUE) || notes.has(mrb::OP_RETFALSE)))
        continue;
      const std::vector<mrb::Insn> &insns = decode_lowered(*body);
      const TypeFacts tf = type_facts(*body, insns, no_complex, nullptr, nullptr);
      int rty = kTyNone;
      bool any = false, ok = true;
      for (std::size_t i = 0; i < insns.size() && ok; ++i) {
        const mrb::Insn &in = insns[i];
        int k = kTyNone;
        if (in.op == mrb::OP_RETURN) {
          const auto it = tf[i].find(in.args.at(0));
          k = it == tf[i].end() ? static_cast<int>(kTyNone) : it->second;
        } else if (in.op == mrb::OP_RETSELF) {
          const auto sf = g_self_fact.find(body);
          k = sf == g_self_fact.end() ? static_cast<int>(kTyNone) : sf->second;
        } else if (in.op == mrb::OP_RETTRUE || in.op == mrb::OP_RETFALSE) {
          k = kTyBool;
        } else if (in.op == mrb::OP_RETNIL) {
          k = kTyNone;
        } else {
          continue;
        }
        if (k == kTyNone) {
          ok = false;
          break;
        }
        rty = any ? ty_join(rty, k) : k;
        any = true;
        if (rty == kTyNone) ok = false;
      }
      if (ok && any && rty != kTyNone) body_ret[body] = rty;
    }
    auto plain_ret_name = [&](const std::string &name) {
      // (a name a builtin answers for a receiver that has no method of the program's: mruby's, or a row's of
      // kSendRows, as Struct.packed's from_bytes; ret_fact_builtin.rb)
      if (sh.native_names.count(name) != 0 || mruby_builtin_name(name) || send_row_name(name) ||
          scratch.direct_no_bind.count(name) != 0 || sh.dyn_reader >= 0 || sh.dyn_writer >= 0)
        return false;
      for (const auto &al : sh.aliases) {
        if (al.first == name || al.second == name) return false;
      }
      for (const auto &acc : sh.accessors) {
        if (acc.second.first == name) return false;
      }
      return true;
    };
    auto join_class_ret = [&](std::set<std::pair<int, std::string>> &bad, int cid, const std::string &mname, int ty) {
      const auto key = std::make_pair(cid, mname);
      if (bad.count(key) != 0) return;
      if (ty == kTyNone) {
        bad.insert(key);
        next_class_ret.erase(key);
        return;
      }
      const auto cur = next_class_ret.find(key);
      if (cur == next_class_ret.end()) {
        next_class_ret[key] = ty;
      } else {
        const int j = ty_join(cur->second, ty);
        if (j == kTyNone) {
          bad.insert(key);
          next_class_ret.erase(key);
        } else {
          cur->second = j;
        }
      }
    };
    auto reader_ret_ty = [&](int id, int &out_cid) -> int {
      const auto acc = sh.accessors.find(id);
      if (acc == sh.accessors.end() || acc->second.second) return kTyNone;
      const int cid = flow_owner(sh, id);
      if (cid < 0 || static_cast<std::size_t>(cid) >= g_fact_classes.size()) return kTyNone;
      const std::string &scope = g_fact_classes[static_cast<std::size_t>(cid)];
      if (has_subclass.count(scope) != 0 || g_prepends.count(scope) != 0) return kTyNone;
      const auto iv = next_ivars.find({cid, acc->second.first});
      if (iv == next_ivars.end() || iv->second == kTyNone) return kTyNone;
      out_cid = cid;
      return iv->second;
    };
    std::set<std::pair<int, std::string>> bad_class_ret;
    for (const auto &[name, ids] : sh.methods_named) {
      if (ids.size() == 1 && plain_ret_name(name)) {
        const int id = ids[0];
        if (id >= g_method_base && static_cast<std::size_t>(id - g_method_base) < sh.methods.size()) {
          const mrb::Irep *b = sh.methods[static_cast<std::size_t>(id - g_method_base)];
          const auto it = body_ret.find(b);
          if (it != body_ret.end()) next_unique_ret[name] = it->second;
          else {
            int cid = -1;
            const int rty = reader_ret_ty(id, cid);
            if (rty != kTyNone) next_unique_ret[name] = rty;
          }
        }
      }
      if (!g_subclass_unknown && sh.dm_id < 0 && sh.top.count(name) == 0 && plain_ret_name(name)) {
        for (const int id : ids) {
          int cid = -1;
          const int rty = reader_ret_ty(id, cid);
          if (rty != kTyNone) join_class_ret(bad_class_ret, cid, name, rty);
        }
      }
    }
    if (!g_subclass_unknown) {
      for (const mrb::Irep *body : sh.instance_defs) {
        if (g_self_fact.count(body) == 0 || sh.accessors.count(sh.method_ids.at(body)) != 0) continue;
        const auto mn = sh.method_names.find(body);
        if (mn == sh.method_names.end()) continue;
        const std::string &mname = mn->second;
        if (!plain_ret_name(mname) || sh.dm_id >= 0 || sh.top.count(mname) != 0) continue;
        const int cid = (g_self_fact.at(body) - kTyObj) / 2;
        const std::string &scope = g_fact_classes.at(static_cast<std::size_t>(cid));
        if (has_subclass.count(scope) != 0 || g_prepends.count(scope) != 0) continue;
        const auto it = body_ret.find(body);
        join_class_ret(bad_class_ret, cid, mname, it == body_ret.end() ? static_cast<int>(kTyNone) : it->second);
      }
    }

    if (next_consts == g_const_val_pool && next_globals == g_global_val_pool && next_ivars == g_ivar_pool &&
        next_unique_ret == g_unique_ret_fact && next_class_ret == g_class_ret_fact)
      break;
    g_const_val_pool = std::move(next_consts);
    g_global_val_pool = std::move(next_globals);
    g_ivar_pool = std::move(next_ivars);
    g_unique_ret_fact = std::move(next_unique_ret);
    g_class_ret_fact = std::move(next_class_ret);
  }
}

// Multiple values returned without an array: a method body whose every return gives a new literal array of the same n
// values (n from 2 to 16), `def pair(a, b) = [a + b, a - b]`: each RETURN (or RETURN_BLK) of R[r] comes right after the
// ARRAY or ARRAY2 that writes R[r], and no jump lands on the RETURN; the body has no other return (RETNIL, RETSELF, ...),
// no catch table and no block (no break or return from a block ends it). Returns n, or 0 for any other body.
//
// A self call of the method whose value is only destructured right after (`s, d = pair(i, 3)`: SSEND a, then AREF of R[a]
// for 0 .. n-1, and R[a] .. R[a+n-1] written before they are read) asks for the values in place of the array: the branch
// that calls the body's function (emit_method_branches) asks first (mrbbc_mret_ask), and the function takes the request on entry (mrbbc_mret_take)
// (root_frame). The function's ARRAY before a return then writes items 1 .. n-1 to the caller's registers after ret
// (R[a+1] ...) and leaves item 0 in R[r], which the return gives (R[a]); without the request it makes the array. Any other
// method the call finds (one defined later, a method_missing, a native one) gives a value, which mrbbc_aref_spread
// destructures into R[a] .. R[a+n-1] as the AREFs would; the AREFs copy from there.
unsigned multi_ret(Shared &sh, const mrb::Irep &body) {
  auto it = sh.multi_ret.find(&body);
  if (it != sh.multi_ret.end()) return it->second;
  unsigned n = 0;
  bool ok = body.catches.empty() && body.reps.empty() && sh.pruned.count(&body) == 0;
  if (ok) {
    const std::vector<mrb::Insn> &insns = decode_lowered(body);
    const std::set<std::size_t> landing = landing_pcs(body, insns);
    for (std::size_t i = 0; ok && i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      switch (in.op) {
        case mrb::OP_RETURN: case mrb::OP_RETURN_BLK: {
          const mrb::Insn *a = i > 0 ? &insns[i - 1] : nullptr;
          unsigned m = 0;
          if (a != nullptr && a->op == mrb::OP_ARRAY && a->args.at(0) == in.args.at(0)) m = a->args.at(1);
          if (a != nullptr && a->op == mrb::OP_ARRAY2 && a->args.at(0) == in.args.at(0)) m = a->args.at(2);
          if (m < 2 || m > 16 || landing.count(in.pc) != 0 || (n != 0 && m != n)) ok = false;
          n = m;
          break;
        }
        case mrb::OP_RETSELF: case mrb::OP_RETNIL: case mrb::OP_RETTRUE: case mrb::OP_RETFALSE: case mrb::OP_BREAK:
        case mrb::OP_STOP:
          ok = false;
          break;
        default:
          break;
      }
    }
  }
  if (!ok) n = 0;
  sh.multi_ret[&body] = n;
  return n;
}

// Live roots (docs/notes/mrbbc-pathb.md, "Live roots"; MMC's gctab): the collector marks every register of every frame, so a
// register whose value the function never reads again keeps that value alive until the register is written. The lowering
// stores nil into such dead registers at a few points of the control flow, so a collection after them does not keep their
// objects. A store needs only that the register is dead where it is made: liveness (below) is computed over the bytecode
// CFG with each opcode's reads (RegUse; an opcode it does not model reads every register), so a dead register is never
// read again before it is written, on any path. Where the stores go (LiveClears) is a matter of cost, not of soundness.
bool g_live_roots = true;

// The registers an instruction reads (use) and writes (def; a subset is enough, a missed write only keeps a register live
// longer), and whether it may put an object into def (ptr; the loads of immediates, the comparisons and ADDI/SUBI do not).
// all: it reads every register (an opcode this table does not model).
RegUse reg_use(const mrb::Insn &in) {
  RegUse u;
  const auto &x = in.args;
  auto range = [&](unsigned lo, unsigned hi) {
    for (unsigned r = lo; r <= hi; ++r) u.use.push_back(r);
  };
  // a call: the receiver, the arguments (n = 15: one splat array), the keyword pairs (k = 15: one hash) and the block register
  // (block_reg; a call without a block reads it too, to be safe)
  auto call = [&](unsigned a, unsigned c) {
    const unsigned n = c & 0x0f, k = c >> 4;
    range(a, a + (n == 15 ? 1 : n) + (k == 15 ? 1 : 2 * k) + 1);
    u.def.push_back(a);
  };
  switch (in.op) {
    case mrb::OP_NOP: case mrb::OP_ENTER: case mrb::OP_EXT1: case mrb::OP_EXT2: case mrb::OP_EXT3: case mrb::OP_JMP:
    case mrb::OP_RETNIL: case mrb::OP_RETTRUE: case mrb::OP_RETFALSE:
      break;
    case mrb::OP_MOVE: u.use.push_back(x[1]); u.def.push_back(x[0]); break;
    case mrb::OP_LOADI__1: case mrb::OP_LOADI_0: case mrb::OP_LOADI_1: case mrb::OP_LOADI_2: case mrb::OP_LOADI_3:
    case mrb::OP_LOADI_4: case mrb::OP_LOADI_5: case mrb::OP_LOADI_6: case mrb::OP_LOADI_7: case mrb::OP_LOADI8:
    case mrb::OP_LOADINEG: case mrb::OP_LOADI16: case mrb::OP_LOADI32: case mrb::OP_LOADSYM: case mrb::OP_LOADNIL:
    case mrb::OP_LOADTRUE: case mrb::OP_LOADFALSE:
      u.def.push_back(x[0]);
      u.ptr = false;
      break;
    case mrb::OP_LOADSELF: u.use.push_back(0); u.def.push_back(x[0]); break;
    case mrb::OP_LOADL: case mrb::OP_GETGV: case mrb::OP_GETSV: case mrb::OP_GETIV: case mrb::OP_GETCV: case mrb::OP_GETCONST:
    case mrb::OP_GETUPVAR: case mrb::OP_SYMBOL: case mrb::OP_STRING: case mrb::OP_FSTRING: case mrb::OP_LAMBDA:
    case mrb::OP_BLOCK: case mrb::OP_METHOD: case mrb::OP_OCLASS: case mrb::OP_TCLASS:
      u.use.push_back(0);  // self, the receiver of an ivar or the self of a block
      u.def.push_back(x[0]);
      break;
    case mrb::OP_SETGV: case mrb::OP_SETSV: case mrb::OP_SETIV: case mrb::OP_SETCV: case mrb::OP_SETCONST:
    case mrb::OP_SETUPVAR: case mrb::OP_JMPIF: case mrb::OP_JMPNOT: case mrb::OP_JMPNIL: case mrb::OP_RETURN:
    case mrb::OP_RETURN_BLK: case mrb::OP_BREAK: case mrb::OP_MATCHERR:
      u.use.push_back(0);
      u.use.push_back(x[0]);
      break;
    case mrb::OP_RETSELF: u.use.push_back(0); break;
    case mrb::OP_GETMCNST: case mrb::OP_INTERN: case mrb::OP_ARYSPLAT: case mrb::OP_SCLASS: case mrb::OP_MODULE:
    case mrb::OP_EXEC:
      u.use.push_back(0);
      u.use.push_back(x[0]);
      u.def.push_back(x[0]);
      break;
    case mrb::OP_SETMCNST: range(x[0], x[0] + 1); break;
    case mrb::OP_GETIDX: case mrb::OP_ARYCAT: case mrb::OP_HASHCAT: case mrb::OP_RANGE_INC: case mrb::OP_RANGE_EXC:
    case mrb::OP_CLASS: case mrb::OP_DEF:
      u.use.push_back(0);
      range(x[0], x[0] + 1);
      u.def.push_back(x[0]);
      break;
    case mrb::OP_ADD: case mrb::OP_SUB: case mrb::OP_MUL: case mrb::OP_DIV:
      range(x[0], x[0] + 1);
      u.def.push_back(x[0]);
      break;
    case mrb::OP_EQ: case mrb::OP_LT: case mrb::OP_LE: case mrb::OP_GT: case mrb::OP_GE:
      range(x[0], x[0] + 1);
      u.def.push_back(x[0]);
      u.ptr = false;
      break;
    case mrb::OP_ADDI: case mrb::OP_SUBI:
      u.use.push_back(x[0]);
      u.def.push_back(x[0]);
      u.ptr = false;
      break;
    case mrb::OP_ADDILV: case mrb::OP_SUBILV:  // b and b+1: the working space of the method call
      u.use.push_back(x[0]);
      range(x[1], x[1] + 1);
      u.def.push_back(x[0]);
      break;
    case mrb::OP_GETIDX0: range(x[0], x[0] + 1); u.use.push_back(x[1]); u.def.push_back(x[0]); break;
    case mrb::OP_SETIDX: range(x[0], x[0] + 2); break;
    case mrb::OP_ARRAY: range(x[0], x[0] + x[1]); u.def.push_back(x[0]); break;
    case mrb::OP_ARRAY2: u.use.push_back(x[0]); range(x[1], x[1] + x[2]); u.def.push_back(x[0]); break;
    case mrb::OP_ARYPUSH: range(x[0], x[0] + x[1]); break;
    case mrb::OP_AREF: u.use.push_back(x[1]); u.def.push_back(x[0]); break;
    case mrb::OP_ASET: u.use.push_back(x[0]); u.use.push_back(x[1]); break;
    case mrb::OP_APOST: range(x[0], x[0] + x[2]); break;
    case mrb::OP_STRCAT: range(x[0], x[0] + 1); break;
    case mrb::OP_HASH: range(x[0], x[0] + 2 * x[1]); u.def.push_back(x[0]); break;
    case mrb::OP_HASHADD: range(x[0], x[0] + 2 * x[1] + 1); break;
    case mrb::OP_SEND: case mrb::OP_SENDB: case mrb::OP_SSEND: case mrb::OP_SSENDB:
      u.use.push_back(0);
      call(x[0], x[2]);
      break;
    case mrb::OP_SEND0: case mrb::OP_SSEND0:
      u.use.push_back(0);
      call(x[0], 0);
      break;
    case mrb::OP_SUPER:
      u.use.push_back(0);
      call(x[0], x[1]);
      break;
    case mrb::OP_BLKCALL:
      range(x[0], x[0] + x[1] + 1);
      u.def.push_back(x[0]);
      break;
    default:  // ARGARY, BLKPUSH, KARG, KEY_P, KEYEND, CALL, the catch opcodes, TDEF, SDEF, ALIAS, UNDEF, DEBUG, ERR, STOP, ...
      u.all = true;
      break;
  }
  return u;
}

// ARRAY_ELEMS: the registers read later, before each instruction of a body without handlers (backward over the CFG, with
// each opcode's reads: reg_use). Kept per body: the bytecode does not change.
// (no_blk: a send without a block does not read the register after its arguments, as flt_reg_use has it: VER_KERNEL's)
RegUse flt_reg_use(const mrb::Insn &in);  // (below)
void reg_liveness(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::vector<std::vector<bool>> &live, bool no_blk);
const std::vector<std::vector<bool>> &arrs_liveness(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns) {
  const auto have = g_arrs.live.find(&irep);
  if (have != g_arrs.live.end() && have->second.size() == insns.size() + 1) return have->second;
  std::vector<std::vector<bool>> &live = g_arrs.live[&irep];
  reg_liveness(irep, insns, live, false);
  return live;
}
void reg_liveness(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::vector<std::vector<bool>> &live, bool no_blk) {
  const std::size_t n = insns.size(), N = irep.nregs;
  live.assign(n + 1, std::vector<bool>(N, false));
  std::map<std::size_t, std::size_t> at;
  for (std::size_t i = 0; i < n; ++i) at[insns[i].pc] = i;
  std::vector<std::vector<std::size_t>> succ(n);
  std::vector<RegUse> uses(n);
  for (std::size_t i = 0; i < n; ++i) {
    const mrb::Insn &in = insns[i];
    // (a jump, and the reads of a keyword: reg_use has them with the opcodes it does not model)
    uses[i] = in.op == mrb::OP_JMPUW || in.op == mrb::OP_KARG || in.op == mrb::OP_KEY_P || in.op == mrb::OP_KEYEND ? RegUse{}
              : no_blk && (in.op == mrb::OP_SEND || in.op == mrb::OP_SEND0) ? flt_reg_use(in) : reg_use(in);
    if (in.op == mrb::OP_KARG || in.op == mrb::OP_KEY_P) uses[i].def.push_back(in.args.at(0));
    // (a send to self reads its arguments, not the register its result goes to)
    if (in.op == mrb::OP_SSEND || in.op == mrb::OP_SSEND0 || in.op == mrb::OP_SSENDB)
      uses[i].use.erase(std::remove(uses[i].use.begin(), uses[i].use.end(), in.args.at(0)), uses[i].use.end());
    // (the handler's opcodes, which reg_use does not model)
    if (in.op == mrb::OP_EXCEPT || in.op == mrb::OP_RESCUE || in.op == mrb::OP_RAISEIF) {
      uses[i] = RegUse{};
      if (in.op == mrb::OP_EXCEPT) uses[i].def = {in.args.at(0)};
      if (in.op == mrb::OP_RAISEIF) uses[i].use = {in.args.at(0)};
      if (in.op == mrb::OP_RESCUE) {
        uses[i].use = {in.args.at(0), in.args.at(1)};
        uses[i].def = {in.args.at(1)};
      }
    }
    // (ADDILV's two registers after the local are the working space of the call it stands for: written, not read)
    if (in.op == mrb::OP_ADDILV || in.op == mrb::OP_SUBILV) {
      uses[i].use = {in.args.at(0)};
      uses[i].def = {in.args.at(0), in.args.at(1), in.args.at(1) + 1};
    }
    auto edge = [&](std::size_t pc) {
      const auto it = at.find(pc);
      succ[i].push_back(it == at.end() ? n : it->second);
    };
    if (in.op == mrb::OP_JMP || in.op == mrb::OP_JMPUW) {
      edge(jump_target(in, s16(in.args.at(0))));
    } else if (cond_jump(in.op)) {
      succ[i].push_back(i + 1);
      edge(jump_target(in, s16(in.args.at(1))));
    } else if (in.op == mrb::OP_ENTER) {
      for (std::size_t j = i + 1; j < n; ++j) {
        succ[i].push_back(j);
        if (insns[j].op != mrb::OP_JMP) break;
      }
    } else if (!ends_op(in.op)) {
      succ[i].push_back(i + 1);
    }
  }
  // (an instruction of a handler's range may go on at the handler)
  for (const mrb::Catch &h : irep.catches) {
    const auto to = at.find(h.target);
    if (to == at.end()) continue;
    for (std::size_t i = 0; i < n; ++i) {
      if (insns[i].pc >= h.begin && insns[i].pc < h.end) succ[i].push_back(to->second);
    }
  }
  // (a register a block below reads or sets is read whenever that block runs: live everywhere)
  std::vector<bool> shared(N, false);
  std::function<void(const mrb::Irep &, std::uint32_t)> below = [&](const mrb::Irep &at_body, std::uint32_t depth) {
    for (const mrb::Irep &child : at_body.reps) {
      for (const mrb::Insn &in : decode_lowered(child)) {
        if ((in.op == mrb::OP_GETUPVAR || in.op == mrb::OP_SETUPVAR) && in.args.at(2) == depth && in.args.at(1) < N)
          shared[in.args.at(1)] = true;
      }
      below(child, depth + 1);
    }
  };
  below(irep, 0);
  for (std::size_t i = 0; i <= n; ++i) live[i] = shared;
  for (bool changed = true; changed;) {
    changed = false;
    for (std::size_t i = n; i-- > 0;) {
      std::vector<bool> s = shared;
      for (const std::size_t j : succ[i]) {
        for (std::size_t r = 0; r < N; ++r) s[r] = s[r] || live[j][r];
      }
      if (uses[i].all) {
        s.assign(N, true);
      } else {
        for (const unsigned r : uses[i].def) {
          if (r < N && !shared[r]) s[r] = false;
        }
        for (const unsigned r : uses[i].use) {
          if (r < N) s[r] = true;
        }
      }
      if (s != live[i]) {
        live[i] = std::move(s);
        changed = true;
      }
    }
  }
}

CmpDirect cmp_direct(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, const std::set<std::size_t> &landing, std::size_t i,
                     bool rets = false) {
  CmpDirect d;
  if (!g_cmp_direct || !word_layout() || i + 2 >= insns.size() || insns[i].args.empty()) return d;
  long long v = 0;
  auto load = [&](std::size_t j) { return insns[j].op == mrb::OP_MOVE || loadi_value(insns[j], v); };
  if (!load(i)) return d;
  std::size_t right = i;
  unsigned a = 0;
  if (insns[i].op == mrb::OP_MOVE && i + 3 < insns.size() && load(i + 1) && insns[i + 1].args[0] == insns[i].args[0] + 1) {
    right = i + 1;
    a = insns[i].args[0];
    d.lhs = insns[i].args[1];
  } else if (insns[i].args[0] > 0) {
    a = d.lhs = insns[i].args[0] - 1;
  }
  const mrb::Insn &r = insns[right], &cmp = insns[right + 1], &jump = insns[right + 2];
  if (!comparison_op(cmp.op) || cmp.args.at(0) != a || a < irep.nlocals || d.lhs > a) return d;
  d.ret = rets && jump.op == mrb::OP_RETURN;
  if ((!d.ret && jump.op != mrb::OP_JMPIF && jump.op != mrb::OP_JMPNOT) || jump.args.at(0) != a) return d;
  // (what jumps to the last instruction finds it lowered as it is)
  for (std::size_t j = i + 1; j <= right + 1; ++j) {
    if (landing.count(insns[j].pc) != 0) return d;
  }
  if (r.op == mrb::OP_MOVE) {
    if (r.args[1] >= a) return d;
    d.rhs = r.args[1];
  } else {
    loadi_value(r, d.k);
    d.imm = true;
  }
  d.a = a;
  d.op = cmp.op == mrb::OP_EQ ? kOpEq : cmp.op == mrb::OP_LT ? kOpLt : cmp.op == mrb::OP_LE ? kOpLe : cmp.op == mrb::OP_GT ? kOpGt : kOpGe;
  d.cmp = right + 1;
  if (d.ret) {
    d.jump = right + 2;
    return d;
  }
  const std::vector<std::vector<bool>> &live = arrs_liveness(irep, insns);
  const std::size_t to = jump_target(jump, s16(jump.args.at(1)));
  auto dead = [&](std::size_t j) { return a + 1 >= live[j].size() || !live[j][a + 1]; };
  std::size_t t = 0;
  while (t < insns.size() && insns[t].pc != to) ++t;
  if (t == insns.size() || !dead(t) || !dead(right + 3)) return d;
  d.taken = t;
  d.at_taken = live[t].at(a);
  d.at_fall = live[right + 3].at(a);
  d.jump = right + 2;
  return d;
}

// The comparison of two small integers, then `edge` with its truth: code that ends in a goto. small_a, small_b: proved so.
// With neither to test, nothing falls through.
void emit_cmp_direct(Ctx &c, const CmpDirect &d, const std::function<void(bool)> &edge, bool small_a, bool small_b) {
  const std::string w = wty();
  const std::string x = load_word(c, c.reg(d.lhs));
  const std::string y = d.imm ? wconst(static_cast<long long>(static_cast<unsigned long long>(d.k) << 1) | 1) : load_word(c, c.reg(d.rhs));
  const bool test_a = !small_a, test_b = !d.imm && !small_b;
  std::string both = test_a ? x : y;
  if (test_a && test_b) {
    both = c.fresh();
    c.line("(let " + both + " " + w + " (and " + w + " " + x + " " + y + "))");
  }
  if (test_a || test_b) c.line("(if " + word_is_int(c, both) + " (then");
  const bool swap = d.op == kOpGt || d.op == kOpGe;  // (the words order as the integers do)
  const std::string r = c.fresh();
  c.line("(let " + r + " bool (" + (d.op == kOpEq ? "eq" : d.op == kOpLt || d.op == kOpGt ? "lt.s" : "le.s") + " " + w + " " + (swap ? y : x) +
         " " + (swap ? x : y) + "))");
  c.line("(if " + r + " (then");
  edge(true);
  c.line("))");
  edge(false);
  if (test_a || test_b) c.line("))");
  // SLOW_RARE: what follows is the way of operands that are no small integers (their copies, the runtime's call, the jump)
  if ((test_a || test_b) && d.op != kOpEq && g_slow_rare) c.line("(unlikely)");
}

// CMP_DIRECT in a body CALL_INLINE lowers (emit_inline_call): the group that starts at qi, if one does.
void inline_cmp_direct(Ctx &c, const mrb::Irep &body, const std::vector<mrb::Insn> &insns, const std::set<std::size_t> &landing, std::size_t qi,
                       const std::function<std::string(std::size_t)> &label_of, const std::function<void(bool)> &ret, CmpDirect &group,
                       std::string &done) {
  if (!int_inline_here(c)) return;
  const CmpDirect d = cmp_direct(body, insns, landing, qi, true);
  if (d.jump == 0) return;
  const mrb::Insn &j = insns[d.jump];
  group = d;
  done = done_label(c);
  emit_cmp_direct(c, d, [&](bool truth) {
    if (d.ret) return ret(truth);
    const bool taken = truth == (j.op == mrb::OP_JMPIF);
    const mrb::Insn &next = insns[taken ? d.taken : d.jump + 1];
    if (next.op == mrb::OP_RETURN && next.args.at(0) == d.a) return ret(truth);
    if (taken ? d.at_taken : d.at_fall) store_tag(c, c.reg(d.a), truth ? kTagTrue : kTagFalse);
    c.line("(goto " + (taken ? label_of(next.pc) : done) + ")");
  }, false, false);
}

// INLINE_COND: `if pred?(x)`, a call or an == whose result the conditional jump right after it tests. When CALL_INLINE lowers
// the callee here, a return of true, false or nil goes to the jump's target or past it (Ctx::icond), and so does the answer
// of a character's byte (emit_answer).
struct IcondSite {
  Ctx::InlineCond to;
  std::size_t jump = 0;       // the jump's index (0: none)
  std::string taken, past;    // the labels: before the jump's own code for its target, and past the jump
};

bool icond_site(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t i, bool &taken_live, bool &fall_live) {
  if (!g_cmp_direct || !word_layout() || i + 2 >= insns.size()) return false;
  const mrb::Insn &in = insns[i], &jump = insns[i + 1];
  if (in.op != mrb::OP_EQ && in.op != mrb::OP_SEND && in.op != mrb::OP_SSEND && in.op != mrb::OP_SEND0 && in.op != mrb::OP_SSEND0) return false;
  const unsigned a = in.args.at(0);
  if ((jump.op != mrb::OP_JMPIF && jump.op != mrb::OP_JMPNOT) || jump.args.at(0) != a || a < irep.nlocals) return false;
  const std::vector<std::vector<bool>> &live = arrs_liveness(irep, insns);
  const std::size_t to = jump_target(jump, s16(jump.args.at(1)));
  std::size_t t = 0;
  while (t < insns.size() && insns[t].pc != to) ++t;
  if (t == insns.size()) return false;
  taken_live = live[t].at(a);
  fall_live = live[i + 2].at(a);
  return true;
}

// Whether anything may read R(slot), the register a method's ENTER copies its block to: an instruction of the method (reg_use),
// a super (which passes the block on), a call by name that sees the frame, or a block under the method (GETUPVAR, SETUPVAR, a
// yield, a zsuper).
bool block_slot_read(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, unsigned slot) {
  static const std::set<std::string> sees = {"binding", "block_given?", "iterator?", "local_variables", "local_variable_get",
                                             "local_variable_set", "eval", "instance_eval", "instance_exec", "class_eval",
                                             "class_exec", "module_eval", "module_exec", "__send__", "send", "public_send"};
  auto reads = [&](const mrb::Irep &body, const mrb::Insn &in) {
    switch (in.op) {
      case mrb::OP_SUPER: case mrb::OP_ARGARY: case mrb::OP_BLKPUSH: return true;
      case mrb::OP_SEND: case mrb::OP_SENDB: case mrb::OP_SEND0: case mrb::OP_SSEND: case mrb::OP_SSENDB: case mrb::OP_SSEND0:
        return sees.count(sym_at(body, in.args.at(1), in.pc)) != 0;
      default: return false;
    }
  };
  for (const mrb::Insn &in : insns) {
    const RegUse u = reg_use(in);
    if (u.all || std::find(u.use.begin(), u.use.end(), slot) != u.use.end() || reads(irep, in)) return true;
  }
  std::function<bool(const mrb::Irep &)> below = [&](const mrb::Irep &body) {
    for (const mrb::Irep &child : body.reps) {
      for (const mrb::Insn &in : decode_lowered(child)) {
        if (reads(child, in)) return true;
        if ((in.op == mrb::OP_GETUPVAR || in.op == mrb::OP_SETUPVAR) && in.args.at(1) == slot) return true;
      }
      if (below(child)) return true;
    }
    return false;
  };
  return below(irep);
}

// dst = the symbol of a name
void emit_symbol(Ctx &c, Shared &sh, const std::string &dst, const std::string &name) {
  if (word_layout() && !g_no_ic) {
    const std::string v = sym_word(c, sh, name, dst), p = c.fresh();
    c.line("(let " + p + " (ptr " + wty() + ") (offset " + dst + " 0))");
    c.line("(store " + wty() + " " + p + " " + v + ")");
    return;
  }
  c.line("(eval (call void &\"" + sym_str_fn("mrbbc_sym") + "\" " + dst + " " + sym_str_arg(sh, name) + "))");
}

// Loops versioned on their operands' types (docs/notes/mrbbc-pathb.md, "Loops versioned on their operands' types"; MMC's
// branch refinement, the JIT's guards made once per loop entry). The type facts of a loop whose operands are parameters
// (`while i < n; s += i * step; i += 1; end`) prove nothing of them, and a counter is an Integer, not a small integer,
// since its + may overflow: every operator tests its operands on every iteration. ver_loops gives such a loop two more
// copies, appended to the function's instructions past the end of the iseq (pcs from iseq.size() + 1 on): a fast one and
// a slow one. lower_irep:
// - emits a guard on the fall-through into the loop's header: when the registers of `guard` all hold small integers, it
//   jumps to the fast copy's header (a back edge or another jump to the header takes the original loop);
// - lowers the fast copy with the type facts the guard proved (type_facts' seeds), joined around the copy's back edge as
//   in any loop;
// - in the fast copy, a + - * of two proved small integers (exits) leaves the copy when its result is not one (its slow
//   path, an overflow), for the slow copy's next instruction, after boxing the Floats the fast copy's operators left
//   unboxed. On the path that stays its result is a small integer, so the counters and sums stay proved.
// - the slow copy starts with nothing proved at those entries (landing pcs: no straight-line state of the fast copy is
//   assumed there) and its back edge goes to the original header, so the original code keeps its own straight-line state
//   (its unboxed temporaries, KnownInts, Fused) untouched.
// All copies are the same bytecode: a jump of a copy to a pc outside the loop (its exit, a break) goes to the original
// code, and the facts the original code has at a pc hold of any execution of the bytecode, through a copy or not.
// A copy has the same liveness as the original, pc for pc, so the analyses that do not see the guard's edge or the
// exits' (live_clears, the liveness of the temporaries) stay right.
//
// A loop qualifies when: the layout is a word layout; the function has no catch table and ends in a return; the loop is a
// back JMP to an earlier header H (the shape of `while`; a `next` or `break` is a JMPUW, a plain jump without a catch
// table, and a JMP in the copies), innermost (no jump inside goes backward to a pc after H), of at most 48 instructions,
// all of them loads of constants, MOVE, NOP, the operators + - * / == < <= > >=, their immediate forms and the jumps
// (nothing that runs program code, so no block of the frame runs in it); the instruction before H is not a jump or a
// return. The guard's registers are those read in the loop before they are written (live at H) whose fact at H is not a
// small integer or a Float. Each is asked to be what it is when the loop is entered (the facts after the instruction
// before H: `zr = 0.0; i = 0`), and an unknown one (a parameter, a value computed from one) a small integer, or a Float
// when its value meets a Float in an operator of the body (`t = zr * zr + cr`); Float guards only where flt_inline() holds.
// They must be proved at the copy's header (the facts must survive its back edge), and each must take out a test of an
// operator; there must be two such tests at least. The guesses cost only the guard when they are wrong: the original
// loop runs.
bool g_ver_loops = true;

struct VerLoop {
  std::size_t head = 0;              // the index of the original loop's header
  std::size_t copy = 0;              // the index of the copy's header
  std::vector<std::pair<std::uint32_t, int>> guard;  // the registers tested before the loop, and for what (kTySmall, kTyFlt)
  bool region = false;  // a run of arithmetic, not a loop (ver_regions): its guard is not emitted while a Float is unboxed
  bool kernel = false;  // VER_KERNEL: the copy is an unboxed body (emit_ver_kernel), of len instructions; slow: its slow copy
  std::size_t len = 0, slow = 0;
};
struct VerLoops {
  std::vector<VerLoop> loops;
  VerFacts facts;
  std::map<std::size_t, std::size_t> exit_to;  // a + - * of a copy (its index) -> the pc of the original's next instruction
  std::set<std::size_t> exit_pcs;              // those pcs: landing pcs of the original code
  const VerLoop *at_head(std::size_t idx) const {
    for (const VerLoop &l : loops) {
      if (l.head == idx) return &l;
    }
    return nullptr;
  }
};

struct ClosedRes;
// The opcodes a versioned loop may have (none runs program code).
bool ver_op(int op) {
  switch (op) {
    case mrb::OP_NOP: case mrb::OP_MOVE: case mrb::OP_LOADI__1: case mrb::OP_LOADI_0: case mrb::OP_LOADI_1:
    case mrb::OP_LOADI_2: case mrb::OP_LOADI_3: case mrb::OP_LOADI_4: case mrb::OP_LOADI_5: case mrb::OP_LOADI_6:
    case mrb::OP_LOADI_7: case mrb::OP_LOADI8: case mrb::OP_LOADINEG: case mrb::OP_LOADI16: case mrb::OP_LOADI32:
    case mrb::OP_LOADL: case mrb::OP_LOADNIL: case mrb::OP_LOADTRUE: case mrb::OP_LOADFALSE:
    case mrb::OP_ADD: case mrb::OP_SUB: case mrb::OP_MUL: case mrb::OP_DIV: case mrb::OP_EQ: case mrb::OP_LT:
    case mrb::OP_LE: case mrb::OP_GT: case mrb::OP_GE: case mrb::OP_ADDI: case mrb::OP_SUBI: case mrb::OP_ADDILV:
    case mrb::OP_SUBILV: case mrb::OP_JMP: case mrb::OP_JMPUW: case mrb::OP_JMPIF: case mrb::OP_JMPNOT: case mrb::OP_JMPNIL:
      return true;
    default:
      return false;
  }
}

// The + - * whose fast path in a word layout stores a small integer and jumps past the slow path (emit_word_op).
bool ver_math(int op) {
  return op == mrb::OP_ADD || op == mrb::OP_SUB || (op == mrb::OP_MUL && !g_no_mul_inline) || op == mrb::OP_ADDI ||
         op == mrb::OP_SUBI || op == mrb::OP_ADDILV || op == mrb::OP_SUBILV;
}

// The registers an operator of a versioned loop tests (its operands; an immediate is a constant).
std::vector<std::uint32_t> ver_operands(const mrb::Insn &in) {
  switch (in.op) {
    case mrb::OP_ADD: case mrb::OP_SUB: case mrb::OP_MUL: case mrb::OP_DIV: case mrb::OP_EQ: case mrb::OP_LT:
    case mrb::OP_LE: case mrb::OP_GT: case mrb::OP_GE:
      return {in.args.at(0), in.args.at(0) + 1};
    case mrb::OP_ADDI: case mrb::OP_SUBI: case mrb::OP_ADDILV: case mrb::OP_SUBILV:
      return {in.args.at(0)};
    default:
      return {};
  }
}

// Whether the build has no Complex (mruby-complex taken out), as lower_irep's type facts ask.
bool ver_no_complex(const Shared &sh) {
  bool no_complex = false;
  if (sh.gems != nullptr) {
    for (const std::string &h : sh.gems->hidden_classes()) no_complex = no_complex || h == "Complex";
  }
  return no_complex;
}

// VER_KERNEL (docs/notes/mrbbc-pathb.md, "An unboxed body for a loop with indexing"): a loop of ver_loops' shape that also
// reads or writes Arrays by index (GETIDX, SETIDX), truncates a Float (to_i, truncate: FLT_CONV's sends) or uses the Integer
// operators & | ^ % >> gets, as its fast copy, a body of its own (emit_ver_kernel) in place of the generic lowering: the
// registers the loop names are IR variables for its whole run (a small integer untagged, a Float a double, an Array its
// address, anything else its word), and the frame's slots are not read or written until the body is left. The guard tests,
// once, the kinds the body starts with; an instruction whose operands are not what the body was made for (an index out of
// range, a frozen Array, an item of another kind, an overflow, a Float out of the small range) leaves BEFORE it runs: the
// live registers are written back (a Float boxed, or put in its unboxed local's pair) and the slow copy runs the same
// instruction, generically. Nothing in the body calls the runtime or runs program code, so nothing else reads the frame
// while its slots are stale. --no-ver-kernel turns it off.
bool g_ver_kernel = true;
int fconv_code(const Shared &sh, const mrb::Irep &irep, const mrb::Insn &in);  // (below)
enum { kVkNo = 0, kVkPlain, kVkGet, kVkSet, kVkConv, kVkBin, kVkConst };
enum { kVW = 0, kVS, kVF, kVA };  // a register's form in the body: its word, an untagged integer, a double, an Array
int vk_kind(int fact) { return fact == kTySmall ? kVS : fact == kTyFlt ? kVF : fact == kTyArr ? kVA : kVW; }
bool ver_kernel_layout(const Shared &sh) {
  return g_ver_kernel && g_value_bytes == 8 && g_pointer_bytes == 8 && !g_rc_counts && !g_rc_heap && !g_compact &&
         !g_shared_dispatch && flt_inline() && ary_index_plain(sh, "[]") && ary_index_plain(sh, "[]=");
}
// What an instruction is to the body (kVkNo: the loop gets no body). bin: the operator of a kVkBin. konst: the value of a
// kVkConst, a constant read that --closed-consts makes a small integer's immediate (closed_const; `in` is the original
// loop's instruction: the read is resolved at its pc).
ClosedRes closed_const(Shared &sh, const mrb::Irep &irep, std::size_t pc, const std::string &name);
int ver_kop(const Shared &sh, const mrb::Irep &irep, const mrb::Insn &in, int *bin = nullptr, long long *konst = nullptr) {
  if (in.ext != 0) return kVkNo;
  if (ver_op(in.op)) return kVkPlain;
  if (in.op == mrb::OP_GETIDX) return kVkGet;
  if (in.op == mrb::OP_SETIDX) return kVkSet;
  if (in.op == mrb::OP_GETCONST) {
    if (sh.closed.empty() || in.args.at(1) >= irep.syms.size()) return kVkNo;
    const ClosedRes cr = closed_const(const_cast<Shared &>(sh), irep, in.pc, sym_at(irep, in.args[1], in.pc));
    if (cr.kind != 1 || cr.imm_kind != 0 || cr.word < small_min() || cr.word > small_max()) return kVkNo;
    if (konst != nullptr) *konst = cr.word;
    return kVkConst;
  }
  if (in.op != mrb::OP_SEND && in.op != mrb::OP_SEND0) return kVkNo;
  if (fconv_code(sh, irep, in) >= 0) return kVkConv;
  const int op = inline_binary(sh, irep, in);
  if (op != kOpAnd && op != kOpOr && op != kOpXor && op != kOpMod && op != kOpShr) return kVkNo;
  if (bin != nullptr) *bin = op;
  return kVkBin;
}
// A Float literal as m * 2^e with an integer m the IR's i2f takes exactly (no -0.0, infinity or NaN).
bool vk_float_lit(double f, long long &m, int &e) {
  if (!std::isfinite(f) || (f == 0 && std::signbit(f))) return false;
  int x = 0;
  const double fr = std::frexp(f, &x);
  m = static_cast<long long>(std::ldexp(fr, 53));
  e = x - 53;
  if (m == 0) e = 0;
  return std::ldexp(static_cast<double>(m), e) == f;
}
// Whether the body takes the instruction with the kinds f of its operands, and the kind of its result there (defs: it has
// one that the facts take from here, VerFacts::results). expect: a GETIDX's result as planned (kTyFlt: a Float item).
struct VkRule {
  bool ok = false, defs = false;
  int res = kTyNone;
};
VkRule vk_rule(const Shared &sh, const mrb::Irep &irep, const mrb::Insn &in, const RegFacts &f, int expect) {
  auto K = [&](std::uint32_t r) {
    const auto it = f.find(r);
    return vk_kind(it == f.end() ? static_cast<int>(kTyNone) : it->second);
  };
  auto intish = [&](std::uint32_t r) { return K(r) == kVS || K(r) == kVW; };  // (a word is tested where it is read)
  VkRule o;
  const std::uint32_t a = in.args.empty() ? 0 : in.args[0];
  switch (ver_kop(sh, irep, in)) {
    case kVkNo: return o;
    case kVkGet:
      o.ok = K(a) == kVA && intish(a + 1);
      o.defs = true;
      o.res = expect == kTyFlt ? kTyFlt : kTyNone;
      return o;
    case kVkSet:
      o.ok = K(a) == kVA && intish(a + 1);
      o.defs = true;
      return o;
    case kVkConv:
      o.ok = K(a) == kVF || K(a) == kVS;
      o.defs = true;
      o.res = kTySmall;
      return o;
    case kVkBin:
      o.ok = intish(a) && intish(a + 1);
      o.defs = true;
      o.res = kTySmall;
      return o;
    case kVkConst:
      o.ok = o.defs = true;
      o.res = kTySmall;
      return o;
    default: break;
  }
  switch (in.op) {
    case mrb::OP_ADD: case mrb::OP_SUB: case mrb::OP_MUL: case mrb::OP_DIV:
      o.ok = K(a) != kVA && K(a + 1) != kVA;
      o.defs = true;
      o.res = K(a) == kVF || K(a + 1) == kVF ? kTyFlt : kTySmall;
      return o;
    case mrb::OP_LT: case mrb::OP_LE: case mrb::OP_GT: case mrb::OP_GE:
      o.ok = K(a) != kVA && K(a + 1) != kVA;
      return o;
    case mrb::OP_EQ:
      o.ok = K(a) != kVA && K(a + 1) != kVA && !(K(a) == kVF && K(a + 1) == kVW) && !(K(a) == kVW && K(a + 1) == kVF);
      return o;
    case mrb::OP_ADDI: case mrb::OP_SUBI: case mrb::OP_ADDILV: case mrb::OP_SUBILV:
      o.ok = K(a) != kVA;
      o.defs = true;
      o.res = K(a) == kVF ? kTyFlt : kTySmall;
      return o;
    case mrb::OP_LOADL: {
      if (in.args.at(1) >= irep.pool.size()) return o;
      const mrb::Pool &k = irep.pool[in.args[1]];
      long long m = 0;
      int e = 0;
      o.ok = k.kind == mrb::Pool::Kind::Float ? vk_float_lit(k.f, m, e)
                                              : k.kind == mrb::Pool::Kind::Int && small_min() <= k.i && k.i <= small_max();
      return o;
    }
    case mrb::OP_LOADI8: case mrb::OP_LOADINEG: case mrb::OP_LOADI16: case mrb::OP_LOADI32: {
      long long v = 0;
      o.ok = loadi_value(in, v);
      return o;
    }
    default:
      o.ok = true;
      return o;
  }
}
// Whether the body may leave before the instruction (its slow copy's is then a landing pc).
bool vk_may_exit(const Shared &sh, const mrb::Irep &irep, const mrb::Insn &in) {
  if (ver_kop(sh, irep, in) == kVkConst) return false;
  if (ver_kop(sh, irep, in) != kVkPlain) return true;
  return arith_op(in.op) || comparison_op(in.op) || in.op == mrb::OP_ADDI || in.op == mrb::OP_SUBI || in.op == mrb::OP_ADDILV ||
         in.op == mrb::OP_SUBILV;
}

// Plans the unboxed body of the loop insns[h .. b] (ver_loops found its shape; copy: its instructions at their new pcs) and
// appends the copy and its slow copy to insns. live0: the registers the loop reads before it writes them; entry: the facts
// the loop is entered with.
bool ver_kernel_plan(const Shared &sh, const mrb::Irep &irep, std::vector<mrb::Insn> &insns, VerLoops &out, const TypeFacts &gen,
                     const TypeFacts &gen_raw, std::size_t h, std::size_t b, const std::vector<mrb::Insn> &copy,
                     const std::set<std::uint32_t> &live0, const RegFacts &entry, bool no_complex, const RegFacts *pseed,
                     std::size_t &base) {
  auto fact = [](const RegFacts &f, std::uint32_t r) {
    const auto it = f.find(r);
    return it == f.end() ? static_cast<int>(kTyNone) : it->second;
  };
  auto target_of = [](const mrb::Insn &in) {
    return jump_target(in, s16(in.op == mrb::OP_JMP || in.op == mrb::OP_JMPUW ? in.args.at(0) : in.args.at(1)));
  };
  const std::size_t hpc = insns[h].pc, last_pc = insns[b].pc, c0 = insns.size();
  auto cidx = [&](std::size_t k) { return c0 + (k - h); };
  constexpr std::uint32_t kSite = 1u << 30;  // the origin of a GETIDX's result: kSite + its index
  using Origins = std::map<std::uint32_t, std::set<std::uint32_t>>;
  // One walk of the body in order with, per register, the origins of its value (the registers the loop starts with and the
  // GETIDX results it came from, through MOVEs and the results of + - * /): at(k, in, from) sees each instruction first.
  auto walk = [&](const std::function<void(std::size_t, const mrb::Insn &, Origins &)> &at) {
    Origins from;
    for (std::uint32_t r : live0) from[r].insert(r);
    for (std::size_t k = h; k <= b; ++k) {
      const mrb::Insn &in = insns[k];
      const std::uint32_t a = in.args.empty() ? 0 : in.args[0];
      at(k, in, from);
      const int kop = ver_kop(sh, irep, in);
      if (in.op == mrb::OP_MOVE) {
        const std::set<std::uint32_t> s = from[in.args.at(1)];
        from[a] = s;
      } else if (kop == kVkGet) {
        from[a] = {kSite + static_cast<std::uint32_t>(k)};
      } else if (kop == kVkPlain && (arith_op(in.op) || in.op == mrb::OP_ADDI || in.op == mrb::OP_SUBI)) {
        std::set<std::uint32_t> got;
        for (std::uint32_t r : ver_operands(in)) got.insert(from[r].begin(), from[r].end());
        from[a] = got;
      } else if (in.op == mrb::OP_ADDILV || in.op == mrb::OP_SUBILV) {
        from.erase(in.args.at(1));  // (the local keeps its origins)
      } else {
        const RegUse u = reg_use(in);
        for (unsigned r : u.def) from.erase(r);
      }
    }
  };
  // the roles: an Array (indexed), a number (an operand), and among the numbers those that are Integers by their use (an
  // index, an operand of & | ^ % >>, a counter, or added to or compared with one)
  std::set<std::uint32_t> arr, num, ints;
  for (bool more = true; more;) {
    const std::size_t before = arr.size() + num.size() + ints.size();
    walk([&](std::size_t, const mrb::Insn &in, Origins &from) {
      const std::uint32_t a = in.args.empty() ? 0 : in.args[0];
      auto mark = [&](std::uint32_t r, std::set<std::uint32_t> &into) { into.insert(from[r].begin(), from[r].end()); };
      auto all_ints = [&](std::uint32_t r) {
        if (from[r].empty()) return false;
        for (std::uint32_t o : from[r]) {
          if (ints.count(o) == 0) return false;
        }
        return true;
      };
      switch (ver_kop(sh, irep, in)) {
        case kVkGet: case kVkSet:
          mark(a, arr);
          mark(a + 1, num);
          mark(a + 1, ints);
          break;
        case kVkConv: mark(a, num); break;
        case kVkBin:
          for (std::uint32_t r : {a, a + 1}) mark(r, num), mark(r, ints);
          break;
        default:
          for (std::uint32_t r : ver_operands(in)) mark(r, num);
          if (in.op == mrb::OP_ADDI || in.op == mrb::OP_SUBI || in.op == mrb::OP_ADDILV || in.op == mrb::OP_SUBILV) mark(a, ints);
          if (in.op == mrb::OP_ADD || in.op == mrb::OP_SUB || comparison_op(in.op)) {
            if (all_ints(a)) mark(a + 1, ints);
            if (all_ints(a + 1)) mark(a, ints);
          }
          break;
      }
    });
    more = arr.size() + num.size() + ints.size() != before;
  }
  for (std::uint32_t r : arr) {
    if (num.count(r) != 0 || r == 0 || (r < kSite && r >= irep.nregs)) return false;
  }
  RegFacts cand;
  std::set<std::uint32_t> unknown;  // no kind on entry: a small integer unless it meets Floats
  for (std::uint32_t r : live0) {
    if (r == 0 || r >= irep.nregs) continue;
    const int g = fact(gen[h], r), e = fact(entry, r);
    if (arr.count(r) != 0) {
      cand[r] = kTyArr;
    } else if (num.count(r) != 0 && g != kTySmall && g != kTyFlt) {
      cand[r] = e == kTyFlt ? kTyFlt : kTySmall;
      if (e == kTyNone && ints.count(r) == 0) unknown.insert(r);
    }
  }
  std::vector<mrb::Insn> trial = insns;
  trial.insert(trial.end(), copy.begin(), copy.end());
  VerFacts vf = out.facts;
  TypeFacts tf, tf_raw;
  bool good = false;
  for (int round = 0; round < 16 && !good; ++round) {
    RegFacts seed = gen[h];
    for (const auto &e : cand) seed[e.first] = e.second;
    seed_extras(seed, gen_raw[h]);
    vf.seeds[c0] = seed;
    tf = type_facts(irep, trial, no_complex, &vf, pseed, nullptr, nullptr, &tf_raw);
    bool changed = false, valid = true;
    // the guesses: what meets a Float in an operator, or is truncated, is a Float unless its use says Integer
    auto promote = [&](const std::set<std::uint32_t> &os) {
      for (std::uint32_t o : os) {
        if (ints.count(o) != 0) continue;
        if (o >= kSite) {
          const std::size_t ci = cidx(o - kSite);
          const auto it = vf.results.find(ci);
          if (it == vf.results.end() || it->second != kTyFlt) {
            vf.results[ci] = kTyFlt;
            changed = true;
          }
        } else if (unknown.count(o) != 0 && fact(cand, o) == kTySmall) {
          cand[o] = kTyFlt;
          changed = true;
        }
      }
    };
    walk([&](std::size_t k, const mrb::Insn &in, Origins &from) {
      const RegFacts &f = tf[cidx(k)];
      const std::uint32_t a = in.args.empty() ? 0 : in.args[0];
      const int kop = ver_kop(sh, irep, in);
      const std::vector<std::uint32_t> ops = ver_operands(in);
      if (kop == kVkPlain && ops.size() == 2) {
        for (int s = 0; s < 2; ++s) {
          if (fact(f, ops[s]) == kTyFlt && fact(f, ops[1 - s]) != kTyFlt) promote(from[ops[1 - s]]);
        }
      }
      if (kop == kVkConv && fact(f, a) != kTyFlt) promote(from[a]);
    });
    for (std::size_t k = h; k <= b; ++k) {
      const auto ex = vf.results.find(cidx(k));
      const VkRule r = vk_rule(sh, irep, insns[k], tf[cidx(k)], ex == vf.results.end() ? static_cast<int>(kTyNone) : ex->second);
      if (!r.ok) {
        valid = false;
      } else if (r.defs && (ex == vf.results.end() || ex->second != r.res)) {
        vf.results[cidx(k)] = r.res;
        changed = true;
      }
    }
    if (changed) continue;
    // (once the results and the guesses rest: before that a counter's + gives an Integer, not a small one)
    // a guarded kind must survive the back edge (an Array's always does: a register that is one is not written)
    for (auto it = cand.begin(); it != cand.end();) {
      if (fact(tf[c0], it->first) == it->second) {
        ++it;
        continue;
      }
      if (it->second == kTyArr) return false;
      it = cand.erase(it);
      changed = true;
    }
    if (changed) continue;
    if (!valid) return false;
    good = true;
  }
  if (!good) return false;
  // the slow copy, where the body's exits go: its back edge (or a `next`) goes to the original header
  const std::size_t delta2 = copy.back().pc + copy.back().len + 1 - hpc;
  std::vector<mrb::Insn> slow;
  for (std::size_t k = h; k <= b; ++k) {
    mrb::Insn d = insns[k];
    if (d.op == mrb::OP_JMPUW) d.op = mrb::OP_JMP;
    d.pc += delta2;
    if (is_jump_op(d.op)) {
      const std::size_t t = target_of(insns[k]);
      if (t <= hpc || t > last_pc) {
        const long long off = static_cast<long long>(t) - static_cast<long long>(d.pc + d.len);
        if (off < -32768 || off > 32767) return false;
        d.args.at(d.op == mrb::OP_JMP ? 0 : 1) = static_cast<std::uint16_t>(static_cast<std::int16_t>(off));
      }
    }
    slow.push_back(d);
  }
  const std::size_t s0 = c0 + copy.size();
  // An exit lands before the same instruction of the slow copy with the live registers written back, as an execution of the
  // bytecode has them there: what the original loop's facts say of them holds. (A register that is dead there keeps an older
  // value: nothing is said of it.)
  std::vector<std::vector<bool>> lv;
  reg_liveness(irep, insns, lv, true);
  for (std::size_t k = h; k <= b; ++k) {
    if (!vk_may_exit(sh, irep, insns[k])) continue;
    auto alive = [&](std::uint32_t r) { return k < lv.size() && r < lv[k].size() && lv[k][r]; };
    RegFacts at;
    for (const auto &e : gen[k]) {
      if (alive(e.first)) at[e.first] = e.second;
    }
    for (const auto &e : gen_raw[k]) {
      if (alive(e.first) && at.count(e.first) == 0 && e.second != kTyBot && e.second != kTyNone &&
          (ty_has_nil(e.second) || arrs_class(e.second) >= 0))
        at[e.first] = e.second;
    }
    vf.seeds[s0 + (k - h)] = at;
    out.exit_pcs.insert(slow[k - h].pc);
  }
  // the guard: the planned kinds, and no unboxed Float local among the other registers the body starts with (kTyNone)
  std::vector<std::pair<std::uint32_t, int>> guard(cand.begin(), cand.end());
  for (std::uint32_t r : live0) {
    if (r != 0 && r < irep.nregs && cand.count(r) == 0 && fact(tf[c0], r) != kTyFlt) guard.emplace_back(r, kTyNone);
  }
  out.facts = vf;
  VerLoop l{h, c0, guard};
  l.kernel = true;
  l.len = copy.size();
  l.slow = s0;
  out.loops.push_back(l);
  insns = std::move(trial);
  insns.insert(insns.end(), slow.begin(), slow.end());
  base = slow.back().pc + slow.back().len + 1;
  return true;
}

// Plans the versioned loops of a function and appends their copies to insns (see above).
VerLoops ver_loops(const Shared &sh, const mrb::Irep &irep, std::vector<mrb::Insn> &insns) {
  VerLoops out;
  if (!g_ver_loops || !word_layout() || !irep.catches.empty() || insns.empty()) return out;
  if (!ends_op(insns.back().op)) return out;
  const bool no_complex = ver_no_complex(sh);
  const std::size_t n0 = insns.size();
  const bool kernel_layout = ver_kernel_layout(sh);
  std::map<std::size_t, std::size_t> index;
  for (std::size_t i = 0; i < n0; ++i) index[insns[i].pc] = i;
  // a specialized entry's parameters' facts (spec_call) hold here too
  const RegFacts *pseed = sh.spec.seed_irep == &irep ? &sh.spec.seed : nullptr;
  // (made for the first loop that can be versioned: a table of a map per instruction, gigabytes for the largest top-level
  // bodies of a whole program, most of which have no such loop. insns is the body's own until then)
  TypeFacts gen, gen_raw;
  bool have_gen = false;
  auto fact = [](const RegFacts &f, std::uint32_t r) {
    const auto it = f.find(r);
    return it == f.end() ? static_cast<int>(kTyNone) : it->second;
  };
  auto target_of = [](const mrb::Insn &in) {
    return jump_target(in, s16(in.op == mrb::OP_JMP || in.op == mrb::OP_JMPUW ? in.args.at(0) : in.args.at(1)));
  };
  std::size_t base = irep.iseq.size() + 1;
  for (std::size_t b = 0; b < n0; ++b) {
    const mrb::Insn &bk = insns[b];
    if (bk.op != mrb::OP_JMP) continue;
    const std::size_t hpc = target_of(bk);
    const auto hit = index.find(hpc);
    if (hpc >= bk.pc || hit == index.end()) continue;
    const std::size_t h = hit->second;
    // MRBBC_VER_WHY: on stderr, each loop that gets no copy with the first instruction that rules it out (its opcode's
    // number, and the name of a send)
    static const bool why = std::getenv("MRBBC_VER_WHY") != nullptr;
    if (why && h != 0 && b - h + 1 > 96) std::fprintf(stderr, "ver_why: body of %zu bytes: loop pc %zu..%zu: %zu instructions\n", irep.iseq.size(), hpc, bk.pc, b - h + 1);
    if (h == 0 || b - h + 1 > 96) continue;
    // the loop's last back edge (a `next` jumps to the header too)
    bool last = true;
    for (std::size_t k = b + 1; k < n0; ++k) {
      if ((insns[k].op == mrb::OP_JMP || insns[k].op == mrb::OP_JMPUW) && target_of(insns[k]) == hpc) last = false;
    }
    if (!last) continue;
    const mrb::Insn &prev = insns[h - 1];
    if (is_jump_op(prev.op) || ends_op(prev.op) || prev.op == mrb::OP_ENTER || ext_prefix(prev) || prev.op == mrb::OP_ERR) continue;
    const std::size_t last_pc = bk.pc;
    bool ok = true, kern = false;  // (kern: VER_KERNEL's instructions among them, an unboxed body or nothing)
    for (std::size_t k = h; ok && k <= b; ++k) {
      const mrb::Insn &in = insns[k];
      if (in.ext != 0) ok = false;
      else if (!ver_op(in.op) && kernel_layout && ver_kop(sh, irep, in) != kVkNo) kern = true;
      else if (!ver_op(in.op)) ok = false;
      // innermost: no other loop inside
      if (ok && is_jump_op(in.op) && target_of(in) > hpc && target_of(in) <= in.pc) ok = false;
      if (why && !ok) {
        const bool send = (in.op == mrb::OP_SEND || in.op == mrb::OP_SEND0 || in.op == mrb::OP_SSEND || in.op == mrb::OP_SSEND0 ||
                           in.op == mrb::OP_SENDB) && in.args.size() > 1 && in.args[1] < irep.syms.size();
        std::fprintf(stderr, "ver_why: body of %zu bytes: loop pc %zu..%zu (%zu instructions): pc %zu op %d %s\n", irep.iseq.size(), hpc, bk.pc, b - h + 1, in.pc,
                     static_cast<int>(in.op), send ? irep.syms[in.args[1]].c_str() : is_jump_op(in.op) ? "(an inner loop)" : "");
      }
    }
    if (!ok || (!kern && b - h + 1 > 48)) continue;
    // the copy, its jumps out of the loop retargeted to the original code
    const std::size_t delta = base - hpc;
    std::vector<mrb::Insn> copy;
    for (std::size_t k = h; ok && k <= b; ++k) {
      mrb::Insn d = insns[k];
      if (d.op == mrb::OP_JMPUW) d.op = mrb::OP_JMP;  // (no catch table: the same jump)
      d.pc += delta;
      if (is_jump_op(d.op)) {
        const std::size_t t = target_of(insns[k]);
        if (t < hpc || t > last_pc) {
          const long long off = static_cast<long long>(t) - static_cast<long long>(d.pc + d.len);
          if (off < -32768 || off > 32767) ok = false;
          d.args.at(d.op == mrb::OP_JMP ? 0 : 1) = static_cast<std::uint16_t>(static_cast<std::int16_t>(off));
        }
      }
      copy.push_back(d);
    }
    if (!ok) continue;
    if (!have_gen) {
      gen = type_facts(irep, insns, no_complex, nullptr, pseed, nullptr, nullptr, &gen_raw);
      have_gen = true;
    }
    const std::size_t c0 = insns.size();  // the copy's header, once appended
    auto cidx = [&](std::size_t k) { return c0 + (k - h); };
    // the registers read in the loop before they are written, on some path from the header (paths that leave the loop
    // end there)
    std::vector<std::set<std::uint32_t>> live(b - h + 1);
    for (bool changed = true; changed;) {
      changed = false;
      for (std::size_t k = b + 1; k-- > h;) {
        const mrb::Insn &in = insns[k];
        std::set<std::uint32_t> o;
        auto from = [&](std::size_t pc) {
          if (pc < hpc || pc > last_pc) return;
          const std::set<std::uint32_t> &s = live[index.at(pc) - h];
          o.insert(s.begin(), s.end());
        };
        if (in.op != mrb::OP_JMP && k < b) from(insns[k + 1].pc);
        if (is_jump_op(in.op)) from(target_of(in));
        const RegUse u = reg_use(in);
        for (unsigned r : u.def) o.erase(r);
        o.insert(u.use.begin(), u.use.end());
        if (o != live[k - h]) {
          live[k - h] = std::move(o);
          changed = true;
        }
      }
    }
    std::vector<mrb::Insn> trial = insns;
    trial.insert(trial.end(), copy.begin(), copy.end());
    VerFacts vf = out.facts;
    for (std::size_t k = h; k <= b; ++k) {
      if (ver_math(insns[k].op)) vf.exits.insert(cidx(k));
    }
    // the operator tests the facts at the copy take out (an operand proved a small integer or a Float there, not in the
    // original), with `cand` guarded (register -> kTySmall or kTyFlt)
    TypeFacts tf, tf_raw;
    auto gain_of = [&](const RegFacts &cand) {
      RegFacts seed = gen[h];
      for (const auto &e : cand) seed[e.first] = e.second;
      seed_extras(seed, gen_raw[h]);
      vf.seeds[c0] = seed;
      tf = type_facts(irep, trial, no_complex, &vf, pseed, nullptr, nullptr, &tf_raw);
      int gain = 0;
      for (std::size_t k = h; k <= b; ++k) {
        for (std::uint32_t r : ver_operands(insns[k])) {
          const int g = fact(gen[k], r), v = fact(tf[cidx(k)], r);
          if ((v == kTySmall || v == kTyFlt) && v != g) ++gain;
        }
      }
      return gain;
    };
    // what the loop is entered with, a guess for the guard's kinds (the guard tests them, so a wrong guess costs only the
    // copy): the facts before the instruction ahead of the header, with what it writes
    RegFacts entry = gen[h - 1];
    {
      long long v = 0;
      const std::uint32_t a = prev.args.empty() ? 0 : prev.args[0];
      if (loadi_value(prev, v)) {
        entry[a] = kTySmall;
      } else if (prev.op == mrb::OP_LOADL && prev.args.at(1) < irep.pool.size() &&
                 irep.pool[prev.args.at(1)].kind == mrb::Pool::Kind::Float) {
        entry[a] = kTyFlt;
      } else if (prev.op == mrb::OP_MOVE) {
        const int k = fact(entry, prev.args.at(1));
        if (k != kTyNone) entry[a] = k;
        else entry.erase(a);
      } else if (!prev.args.empty()) {
        entry.erase(a);
      }
    }
    if (kern) {  // (VER_KERNEL: an unboxed body, or the loop as it is)
      ver_kernel_plan(sh, irep, insns, out, gen, gen_raw, h, b, copy, live[0], entry, no_complex, pseed, base);
      continue;
    }
    RegFacts cand;
    std::set<std::uint32_t> unknown;  // no kind on entry: a small integer unless it meets Floats (below)
    for (std::uint32_t r : live[0]) {
      const int g = fact(gen[h], r), e = fact(entry, r);
      if (r == 0 || r >= irep.nregs || g == kTySmall || g == kTyFlt) continue;
      if (e == kTyFlt && !flt_inline()) continue;
      cand[r] = e == kTyFlt ? kTyFlt : kTySmall;
      if (e == kTyNone) unknown.insert(r);
    }
    // an unknown register whose value meets a Float in an operator (through MOVEs and the results of operators, along the
    // body in order) is guessed a Float
    for (bool changed = flt_inline(); changed && !unknown.empty();) {
      changed = false;
      gain_of(cand);
      std::map<std::uint32_t, std::set<std::uint32_t>> from;  // a register -> the unknown registers its value comes from
      for (std::uint32_t r : unknown) from[r].insert(r);
      for (std::size_t k = h; k <= b; ++k) {
        const mrb::Insn &in = insns[k];
        const std::vector<std::uint32_t> ops = ver_operands(in);
        if (ops.size() == 2) {
          for (int s = 0; s < 2; ++s) {
            if (fact(tf[cidx(k)], ops[s]) != kTyFlt) continue;
            for (std::uint32_t r : from[ops[1 - s]]) {
              if (cand[r] != kTyFlt) changed = true;
              cand[r] = kTyFlt;
            }
          }
        }
        std::set<std::uint32_t> got;
        for (std::uint32_t r : ops) got.insert(from[r].begin(), from[r].end());
        if (in.op == mrb::OP_MOVE) got = from[in.args.at(1)];
        const RegUse u = reg_use(in);
        for (unsigned r : u.def) from[r] = (ops.empty() && in.op != mrb::OP_MOVE) ? std::set<std::uint32_t>() : got;
      }
    }
    auto stable = [&](const RegFacts &m) {
      for (const auto &e : m) {
        if (fact(tf[c0], e.first) != e.second) return false;
      }
      return true;
    };
    // the facts at the copy's header must survive its back edge
    for (bool changed = true; changed && !cand.empty();) {
      changed = false;
      gain_of(cand);
      for (auto it = cand.begin(); it != cand.end();) {
        if (fact(tf[c0], it->first) != it->second) {
          it = cand.erase(it);
          changed = true;
        } else {
          ++it;
        }
      }
    }
    if (cand.empty()) continue;
    // each guarded register must take out a test
    int gain = gain_of(cand);
    for (auto it = cand.begin(); it != cand.end();) {
      RegFacts less = cand;
      less.erase(it->first);
      const int g = less.empty() ? 0 : gain_of(less);
      if (!less.empty() && stable(less) && g >= gain) {
        cand = std::move(less);
        it = cand.begin();
        gain = g;
      } else {
        ++it;
      }
    }
    gain = gain_of(cand);
    if (gain < 2) continue;
    // the slow copy, where the fast one's exits go: nothing is proved at its entries, and its back edge (or a `next`)
    // goes to the original header
    const std::size_t delta2 = copy.back().pc + copy.back().len + 1 - hpc;
    std::vector<mrb::Insn> slow;
    for (std::size_t k = h; ok && k <= b; ++k) {
      mrb::Insn d = insns[k];
      if (d.op == mrb::OP_JMPUW) d.op = mrb::OP_JMP;
      d.pc += delta2;
      if (is_jump_op(d.op)) {
        const std::size_t t = target_of(insns[k]);
        if (t <= hpc || t > last_pc) {
          const long long off = static_cast<long long>(t) - static_cast<long long>(d.pc + d.len);
          if (off < -32768 || off > 32767) ok = false;
          d.args.at(d.op == mrb::OP_JMP ? 0 : 1) = static_cast<std::uint16_t>(static_cast<std::int16_t>(off));
        }
      }
      slow.push_back(d);
    }
    if (!ok) continue;
    const std::size_t s0 = c0 + copy.size();  // the slow copy's first instruction
    // the exits that the facts keep: both operands proved small integers
    for (std::size_t k = h; k <= b; ++k) {
      if (!ver_math(insns[k].op)) continue;
      bool both = true;
      for (std::uint32_t r : ver_operands(insns[k])) both = both && fact(tf[cidx(k)], r) == kTySmall;
      if (both) {
        out.exit_to[cidx(k)] = slow[k + 1 - h].pc;
        out.exit_pcs.insert(slow[k + 1 - h].pc);
        // what holds there: the fast copy's facts before the operator, and an Integer in its result (the runtime's
        // result of two Integers)
        RegFacts at = tf[cidx(k)];
        seed_extras(at, tf_raw[cidx(k)]);
        at[insns[k].args.at(0)] = kTyInt;
        if (insns[k].op == mrb::OP_ADDILV || insns[k].op == mrb::OP_SUBILV) at.erase(insns[k].args.at(1));
        vf.seeds[s0 + (k + 1 - h)] = std::move(at);
      } else {
        vf.exits.erase(cidx(k));
      }
    }
    out.facts = vf;
    out.loops.push_back(VerLoop{h, c0, std::vector<std::pair<std::uint32_t, int>>(cand.begin(), cand.end())});
    insns = std::move(trial);
    insns.insert(insns.end(), slow.begin(), slow.end());
    base = slow.back().pc + slow.back().len + 1;
  }
  return out;
}

// The guard before a versioned loop (ver_loops): to the fast copy's header when each register holds what the guard asks
// (a small integer: the low bit of its word; a Float: word_flt's test). flags: the registers that are unboxed Float locals
// (lower_irep's flt_local), whose flag says their Float is in a double, the slot keeping an older value.
void emit_ver_guard(Ctx &c, const VerLoop &l, std::size_t copy_pc, const std::map<std::uint32_t, std::string> &flags) {
  const std::string ok = c.fresh();
  c.line("(let " + ok + " bool (const bool 1))");
  for (const auto &g : l.guard) {
    const auto f = flags.find(g.first);
    const std::string addr = c.reg(g.first);
    if (g.second == kTyNone || g.second == kTyArr) {  // (VER_KERNEL: no unboxed Float; an Array)
      if (f != flags.end()) c.line("(if " + f->second + " (then (set " + ok + " (const bool 0))))");
      if (g.second == kTyNone) continue;
      const std::string is = c.fresh();
      c.line("(let " + is + " bool (const bool 0))");
      int opened = 0;
      open_if_ary(c, addr, opened);
      c.line("(set " + is + " (const bool 1))");
      close_ifs(c, opened);
      c.line("(if " + is + " (then) (else (set " + ok + " (const bool 0))))");
      continue;
    }
    if (g.second == kTySmall) {
      if (f != flags.end()) c.line("(if " + f->second + " (then (set " + ok + " (const bool 0))))");
      c.line("(if " + word_is_int(c, load_word(c, addr)) + " (then) (else (set " + ok + " (const bool 0))))");
      continue;
    }
    if (f != flags.end()) c.line("(if " + f->second + " (then) (else");
    const std::string x = c.fresh();
    c.line("(let " + x + " double (i2f double (const " + wty() + " 0)))");
    const std::string is = word_flt(c, addr, load_word(c, addr), x);
    c.line("(if " + is + " (then) (else (set " + ok + " (const bool 0))))");
    if (f != flags.end()) c.line("))");
  }
  c.line("(if " + ok + " (then (goto " + lbl(copy_pc) + ")))");
}

// VER_KERNEL: whether the facts the lowering has (tyf) still give the body ver_kernel_plan planned: every instruction is
// taken with its operands' kinds, and gives the kind the facts were told (VerFacts::results). Otherwise the guard is not
// emitted and the loop runs as it was.
bool ver_kernel_valid(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, const VerLoop &l,
                      const VerLoops &ver, const TypeFacts &tyf) {
  if (!l.kernel || l.copy + l.len > insns.size() || l.slow + l.len > insns.size() || tyf.size() < insns.size()) return false;
  for (const auto &g : l.guard) {
    const auto it = tyf[l.copy].find(g.first);
    if (g.second != kTyNone && (it == tyf[l.copy].end() || it->second != g.second)) return false;
  }
  for (std::size_t i = l.copy; i < l.copy + l.len; ++i) {
    const auto ex = ver.facts.results.find(i);
    const VkRule r = vk_rule(sh, irep, insns[l.head + (i - l.copy)], tyf[i],
                             ex == ver.facts.results.end() ? static_cast<int>(kTyNone) : ex->second);
    if (!r.ok || (r.defs && (ex == ver.facts.results.end() || ex->second != r.res))) return false;
    if (!r.defs && ex != ver.facts.results.end()) return false;
  }
  return true;
}

// VER_HOIST (docs/notes/mrbbc-pathb.md, "Tests a loop's unboxed body makes once"): what emit_ver_kernel may know of the
// Integers of an unboxed body without testing them at each use. A value is `m * ctr + s * inv + [lo, hi]`: ctr is the loop's
// counter (a loop that starts `ctr <= lim` or `ctr < lim` and ends `ctr += step`, nothing else writing either), inv a
// register the body does not write, and the rest a range of constants (a literal, the result of `& mask`, of `% literal`).
// A value with no counter and no register in it holds wherever the body runs; the others hold in the body's second copy,
// which is entered when the tests of vk_hoist's users pass once, before the loop (emit_ver_kernel). Nothing in a body
// changes an Array's length, its items' address or its frozen bit (it calls nothing but the box of a Float, after which
// the second copy is left), so a test of an index against a length that held at the entry holds for the run.
// --no-ver-hoist turns it off.
bool g_ver_hoist = true;
struct VkSym {
  bool known = false;
  long long m = 0;       // the counter's factor (0 <= m <= kVkMMax)
  int s = 0;             // the invariant register's sign (0: none)
  unsigned inv = 0;
  long long lo = 0, hi = 0;  // (within +-kVkCMax)
  bool pure() const { return known && m == 0 && s == 0; }
};
constexpr long long kVkMMax = 1LL << 20, kVkCMax = 1LL << 40, kVkBase = 1LL << 31;
struct VkAt {
  VkSym a, b, res;       // the operands (registers a and a + 1) before the instruction, and its Integer result
  unsigned arr = ~0u;    // a GETIDX's or a SETIDX's Array: the register the body does not write that it was copied from
};
struct VkHoist {
  bool counter = false;  // the loop has the counter's shape
  bool strict = false;   // `ctr < lim`
  unsigned ctr = 0, lim = 0;
  std::map<std::size_t, VkAt> at;
};
VkSym vk_sym_range(long long lo, long long hi) {
  VkSym o;
  if (lo > hi || lo < -kVkCMax || hi > kVkCMax) return o;
  o.known = true;
  o.lo = lo;
  o.hi = hi;
  return o;
}
// p + sign * q
VkSym vk_sym_add(const VkSym &p, const VkSym &q, int sign) {
  VkSym o;
  if (!p.known || !q.known) return o;
  o.m = p.m + sign * q.m;
  o.lo = p.lo + (sign > 0 ? q.lo : -q.hi);
  o.hi = p.hi + (sign > 0 ? q.hi : -q.lo);
  const int qs = sign * q.s;
  if (p.s != 0 && qs != 0) {
    if (p.inv != q.inv || p.s == qs) return o;  // (two registers, or one twice)
  } else if (p.s != 0) {
    o.s = p.s, o.inv = p.inv;
  } else if (qs != 0) {
    o.s = qs, o.inv = q.inv;
  }
  o.known = o.m >= 0 && o.m <= kVkMMax && o.lo >= -kVkCMax && o.hi <= kVkCMax;
  return o;
}
VkSym vk_sym_mul(const VkSym &p, const VkSym &q) {
  VkSym o;
  if (!p.known || !q.known) return o;
  if (p.pure() && q.pure()) {
    if (p.lo < -kVkMMax || p.hi > kVkMMax || q.lo < -kVkMMax || q.hi > kVkMMax) return o;
    const long long c[4] = {p.lo * q.lo, p.lo * q.hi, p.hi * q.lo, p.hi * q.hi};
    return vk_sym_range(*std::min_element(c, c + 4), *std::max_element(c, c + 4));
  }
  const VkSym &k = p.pure() ? p : q, &x = p.pure() ? q : p;
  if (!k.pure() || k.lo != k.hi || k.lo < 0 || k.lo > kVkMMax || (x.s != 0 && k.lo != 1)) return o;
  o = x;
  o.m = x.m * k.lo;
  o.lo = x.lo * k.lo;
  o.hi = x.hi * k.lo;
  if (k.lo == 0) o.s = 0;
  o.known = o.m <= kVkMMax && o.lo >= -kVkCMax && o.hi <= kVkCMax;
  return o;
}
VkHoist vk_hoist_plan(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, const VerLoop &l,
                      const TypeFacts &tyf, const std::set<std::size_t> &targets) {
  VkHoist h;
  if (!g_ver_hoist) return h;
  const std::size_t c0 = l.copy, n = l.len, last = c0 + n - 1;
  auto K = [&](std::size_t idx, unsigned r) {
    const auto it = tyf[idx].find(r);
    return vk_kind(it == tyf[idx].end() ? static_cast<int>(kTyNone) : it->second);
  };
  auto target_of = [&](const mrb::Insn &in) { return jump_target(in, s16(in.op == mrb::OP_JMP ? in.args.at(0) : in.args.at(1))); };
  std::map<unsigned, int> defs;  // the registers the body writes, and how many instructions do
  for (std::size_t i = c0; i <= last; ++i) {
    for (unsigned r : reg_use(insns[i]).def) ++defs[r];
    if (ver_kop(sh, irep, insns[l.head + (i - c0)]) == kVkSet) ++defs[insns[i].args.at(0)];  // (the assignment's value)
  }
  auto fixed = [&](unsigned r) { return defs.count(r) == 0; };
  // the counter's shape: MOVE t ctr; MOVE t+1 lim; LE|LT t; JMPNOT t (out) ... ADDI|ADDILV ctr step; JMP (the header)
  if (n >= 7) {
    const mrb::Insn &m0 = insns[c0], &m1 = insns[c0 + 1], &cmp = insns[c0 + 2], &br = insns[c0 + 3], &inc = insns[last - 1], &back = insns[last];
    bool ok = m0.op == mrb::OP_MOVE && m1.op == mrb::OP_MOVE && (cmp.op == mrb::OP_LE || cmp.op == mrb::OP_LT) &&
              br.op == mrb::OP_JMPNOT && back.op == mrb::OP_JMP && (inc.op == mrb::OP_ADDI || inc.op == mrb::OP_ADDILV);
    if (ok) {
      const unsigned t = m0.args.at(0), ctr = m0.args.at(1), lim = m1.args.at(1);
      const long long step = inc.op == mrb::OP_ADDI ? inc.args.at(1) : inc.args.at(2);
      ok = m1.args.at(0) == t + 1 && cmp.args.at(0) == t && br.args.at(0) == t && inc.args.at(0) == ctr && ctr != lim && step >= 1 &&
           target_of(back) == insns[c0].pc && fixed(lim) && defs.count(ctr) != 0 && defs[ctr] == 1 && K(c0, ctr) == kVS &&
           K(c0, lim) == kVS && K(c0 + 2, t) == kVS && K(c0 + 2, t + 1) == kVS && K(last - 1, ctr) == kVS;
      const std::size_t out = target_of(br);
      ok = ok && (out < insns[c0].pc || out > insns[last].pc);
      // the header runs once an iteration, first: no jump goes into it, and only the last instruction goes to its start
      for (std::size_t i = c0; ok && i < last; ++i) {
        if (!is_jump_op(insns[i].op)) continue;
        const std::size_t to = target_of(insns[i]);
        if (to >= insns[c0].pc && to <= insns[c0 + 3].pc) ok = false;
      }
      if (ok) h.counter = true, h.ctr = ctr, h.lim = lim, h.strict = cmp.op == mrb::OP_LT;
    }
  }
  std::map<unsigned, VkSym> T;      // the registers the body writes whose value it knows
  std::map<unsigned, unsigned> A;   // those that are a copy of an Array register it does not write
  for (std::size_t idx = c0; idx <= last; ++idx) {
    const mrb::Insn &in = insns[idx];
    const auto &x = in.args;
    const unsigned a = x.empty() ? 0 : x[0];
    if (idx == c0 || targets.count(idx) != 0) T.clear(), A.clear();
    auto sym = [&](unsigned r) {
      VkSym o;
      if (K(idx, r) != kVS) return o;
      if (h.counter && r == h.ctr) {
        // (between the header's test and the step: ctr <= lim there)
        if (idx <= c0 + 3 || idx >= last) return o;
        o.known = true;
        o.m = 1;
        return o;
      }
      if (fixed(r)) {
        o.known = K(c0, r) == kVS;  // (a register's range is tested with the counter's, before the loop)
        o.s = 1;
        o.inv = r;
        return o;
      }
      const auto it = T.find(r);
      return it == T.end() ? o : it->second;
    };
    auto arr = [&](unsigned r) {
      if (K(idx, r) != kVA) return ~0u;
      if (fixed(r)) return K(c0, r) == kVA ? r : ~0u;
      const auto it = A.find(r);
      return it == A.end() ? ~0u : it->second;
    };
    VkAt e;
    int bin = 0;
    long long konst = 0, imm = 0;
    unsigned copy_arr = ~0u;
    const int kop = ver_kop(sh, irep, insns[l.head + (idx - c0)], &bin, &konst);
    if (kop == kVkGet || kop == kVkSet) {
      e.arr = arr(a);
      e.b = sym(a + 1);
    } else if (kop == kVkBin) {
      e.a = sym(a), e.b = sym(a + 1);
      const VkSym &p = e.a, &q = e.b;
      const bool pn = p.pure() && p.lo >= 0, qn = q.pure() && q.lo >= 0;
      if (bin == kOpAnd && (pn || qn)) {
        e.res = vk_sym_range(0, pn && qn ? std::min(p.hi, q.hi) : pn ? p.hi : q.hi);
      } else if ((bin == kOpOr || bin == kOpXor) && pn && qn) {
        long long top = 1;
        while (top <= std::max(p.hi, q.hi)) top <<= 1;
        e.res = vk_sym_range(0, top - 1);
      } else if (bin == kOpShr && pn) {
        e.res = vk_sym_range(0, p.hi);
      } else if (bin == kOpMod && q.pure() && q.lo >= 1) {
        e.res = vk_sym_range(0, q.hi - 1);
      }
    } else if (kop == kVkConst) {
      e.res = vk_sym_range(konst, konst);
    } else if (kop == kVkConv) {
      if (K(idx, a) == kVS) e.res = sym(a);
    } else if (in.op == mrb::OP_MOVE) {
      e.res = sym(x.at(1));
      copy_arr = arr(x[1]);
    } else if (loadi_value(in, imm)) {
      e.res = vk_sym_range(imm, imm);
    } else if (in.op == mrb::OP_LOADL) {
      if (x.at(1) < irep.pool.size() && irep.pool[x[1]].kind == mrb::Pool::Kind::Int) e.res = vk_sym_range(irep.pool[x[1]].i, irep.pool[x[1]].i);
    } else if (in.op == mrb::OP_ADD || in.op == mrb::OP_SUB) {
      e.a = sym(a), e.b = sym(a + 1);
      e.res = vk_sym_add(e.a, e.b, in.op == mrb::OP_ADD ? 1 : -1);
    } else if (in.op == mrb::OP_MUL) {
      e.a = sym(a), e.b = sym(a + 1);
      e.res = vk_sym_mul(e.a, e.b);
    } else if (in.op == mrb::OP_ADDI || in.op == mrb::OP_SUBI || in.op == mrb::OP_ADDILV || in.op == mrb::OP_SUBILV) {
      const long long iv = in.op == mrb::OP_ADDI || in.op == mrb::OP_SUBI ? x.at(1) : x.at(2);
      const bool add = in.op == mrb::OP_ADDI || in.op == mrb::OP_ADDILV;
      e.a = sym(a);
      if (h.counter && a == h.ctr && idx == last - 1) e.a.known = true, e.a.m = 1;  // (the step itself)
      e.res = vk_sym_add(e.a, vk_sym_range(iv, iv), add ? 1 : -1);
    }
    for (unsigned r : reg_use(in).def) T.erase(r), A.erase(r);
    if (kop == kVkSet) T.erase(a), A.erase(a);
    if (e.res.known && !fixed(a) && !(h.counter && a == h.ctr)) T[a] = e.res;
    if (copy_arr != ~0u && !fixed(a)) A[a] = copy_arr;
    h.at[idx] = e;
  }
  return h;
}

// VER_KERNEL: the unboxed body of a loop (see ver_kernel_plan), at the copy's header, which only the guard jumps to.
void emit_ver_kernel(Ctx &c, const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, const VerLoop &l,
                     const VerLoops &ver, const TypeFacts &tyf, const std::map<std::uint32_t, Unboxed> &flt_local) {
  const std::size_t c0 = l.copy, n = l.len;
  std::vector<std::vector<bool>> live;
  reg_liveness(irep, insns, live, true);
  const PcIndex index(insns);
  auto K = [&](std::size_t idx, unsigned r) {
    const auto it = tyf[idx].find(r);
    return vk_kind(it == tyf[idx].end() ? static_cast<int>(kTyNone) : it->second);
  };
  auto alive = [&](std::size_t idx, unsigned r) { return idx < live.size() && r < live[idx].size() && live[idx][r]; };
  int variant = 0;  // VER_HOIST: 1 while the body's second copy is emitted
  auto klblv = [&](std::size_t idx, int var) { return "\"vk" + std::to_string(insns[idx].pc) + (var != 0 ? "h" : "") + "\""; };
  auto klbl = [&](std::size_t idx) { return klblv(idx, variant); };
  auto xlbl = [&](std::size_t idx) { return "\"vx" + std::to_string(insns[idx].pc) + "\""; };
  auto L = [&](long long v) { return "(const long " + num(v) + ")"; };
  auto let = [&](const std::string &ty, const std::string &expr) {
    const std::string t = c.fresh();
    c.line("(let " + t + " " + ty + " " + expr + ")");
    return t;
  };
  // the registers the loop names, each with its variables
  struct V {
    std::string i, d, w, p;
  };
  std::map<unsigned, V> v;
  std::set<std::size_t> targets;  // the instructions of the body a jump goes to
  for (std::size_t i = c0; i < c0 + n; ++i) {
    const mrb::Insn &in = insns[i];
    RegUse u = reg_use(in);
    if (u.all) throw std::runtime_error("internal: an instruction of an unboxed loop body reads the whole frame");
    for (unsigned r : u.use) v[r];
    for (unsigned r : u.def) v[r];
    if (is_jump_op(in.op)) {
      const std::size_t t = index.find(jump_target(in, s16(in.op == mrb::OP_JMP ? in.args.at(0) : in.args.at(1))));
      if (t == PcIndex::npos) throw std::runtime_error("internal: a jump of an unboxed loop body to no instruction");
      targets.insert(t);
    }
  }
  for (auto &e : v) {
    const unsigned r = e.first;
    V &x = e.second;
    const std::string pp = let("(ptr long)", "(offset " + c.reg(r) + " 0)");
    x.w = let("long", "(load long " + pp + ")");
    x.i = let("long", "(cshr long " + x.w + " " + L(1) + ")");
    x.d = let("double", "(i2f double " + L(0) + ")");
    x.p = let("(ptr unsigned_char)", "(i2p (ptr unsigned_char) " + x.w + ")");
    if (K(c0, r) != kVF || !alive(c0, r)) continue;
    // a Float the body starts with: its unboxed local's pair when the flag is set, else the box in the slot
    const auto fl = flt_local.find(r);
    if (fl != flt_local.end()) c.line("(if " + fl->second.flag + " (then (set " + x.d + " " + fl->second.d + ")) (else");
    if (g_flonum) {
      c.line(known_flt_text(c, x.w, x.d));
    } else {
      const std::string q = let("(ptr double)", "(offset " + x.p + " 0)"), dd = let("double", "(load double " + q + ")");
      c.line("(set " + x.d + " " + dd + ")");
    }
    if (fl != flt_local.end()) c.line("))");
  }
  // the Float literals, made once: m * 2^e by exact steps
  std::map<std::uint32_t, std::string> lits;
  for (std::size_t i = c0; i < c0 + n; ++i) {
    const mrb::Insn &in = insns[i];
    if (in.op != mrb::OP_LOADL || in.args.at(1) >= irep.pool.size() || lits.count(in.args[1]) != 0) continue;
    const mrb::Pool &k = irep.pool[in.args[1]];
    long long m = 0;
    int e = 0;
    if (k.kind != mrb::Pool::Kind::Float || !vk_float_lit(k.f, m, e)) continue;
    std::string d = let("double", "(i2f double " + L(m) + ")");
    while (e != 0) {
      const int step = std::min(std::abs(e), 60);
      const std::string s = let("double", "(i2f double " + L(1LL << step) + ")");
      d = let("double", std::string(e > 0 ? "(fmul" : "(fdiv") + " double " + d + " " + s + ")");
      e += e > 0 ? -step : step;
    }
    lits[in.args[1]] = d;
  }
  const auto tagged = [&](const std::string &i) {
    const std::string t = let("long", "(wshl long " + i + " " + L(1) + ")");
    return let("long", "(or long " + t + " " + L(1) + ")");
  };
  auto store_word = [&](unsigned r, const std::string &w) {
    const std::string p = let("(ptr long)", "(offset " + c.reg(r) + " 0)");
    c.line("(store long " + p + " " + w + ")");
  };
  // The registers alive before insns[at] written back, each in the form `kind` gives: the words first, then the Floats
  // (a box is an allocation: every other value is in its slot by then).
  auto write_back = [&](std::size_t at, const std::function<int(unsigned)> &kind, bool floats) {
    for (const auto &e : v) {
      const unsigned r = e.first;
      if (!alive(at, r) || kind(r) == kVF) continue;
      store_word(r, kind(r) == kVS ? tagged(e.second.i) : e.second.w);
      if (const auto fl = flt_local.find(r); fl != flt_local.end()) c.line("(set " + fl->second.flag + " (const bool 0))");
    }
    for (const auto &e : v) {
      const unsigned r = e.first;
      if (!floats || !alive(at, r) || kind(r) != kVF) continue;
      if (const auto fl = flt_local.find(r); fl != flt_local.end()) {
        c.line("(set " + fl->second.d + " " + e.second.d + ") (set " + fl->second.flag + " (const bool 1))");
      } else {
        c.line("(eval (call void &\"mrbbc_flt_box\" " + c.reg(r) + " " + e.second.d + "))");
      }
    }
  };
  std::set<std::size_t> exits;  // the instructions the body leaves before
  // VER_HOIST: what the body knows of its Integers (vk_hoist_plan), and the second copy's tests, made here once: each
  // counter and register a value is made of within +-2^31 (so no value leaves the small range), each index that is such a
  // value inside its Array for the counter's first and last value, an Array that is written not frozen.
  const VkHoist hoist = vk_hoist_plan(sh, irep, insns, l, tyf, targets);
  auto hat = [&](std::size_t idx) -> const VkAt & {
    static const VkAt none;
    const auto it = hoist.at.find(idx);
    return it == hoist.at.end() ? none : it->second;
  };
  // an index: 2 when the second copy needs no test of it, 1 when it is known not to be negative
  auto access = [&](std::size_t idx) {
    const VkAt &e = hat(idx);
    if (!e.b.known) return 0;
    if (e.arr != ~0u && (!e.b.pure() || e.b.lo >= 0)) return 2;
    return e.b.pure() && e.b.lo >= 0 ? 1 : 0;
  };
  auto plain_set = [&](std::size_t idx) { return K(idx, insns[idx].args.at(0) + 2) != kVF; };
  std::map<unsigned, std::pair<std::string, std::string>> harr;  // an Array register -> its length and its items' address
  bool two = false;
  {
    std::set<unsigned> base;
    std::vector<std::size_t> acc;
    auto needs = [&](const VkSym &y) {
      if (!y.known || y.pure()) return;
      two = true;
      if (y.m != 0) base.insert(hoist.ctr), base.insert(hoist.lim);
      if (y.s != 0) base.insert(y.inv);
    };
    for (std::size_t idx = c0; idx < c0 + n; ++idx) {
      const int kop = ver_kop(sh, irep, insns[l.head + (idx - c0)]);
      if (kop == kVkGet || kop == kVkSet) {
        if (access(idx) != 2 || (kop == kVkSet && !plain_set(idx) && !sh.fitems)) continue;
        two = true;
        acc.push_back(idx);
        needs(hat(idx).b);
      } else if (kop == kVkPlain && (arith_op(insns[idx].op) || ver_math(insns[idx].op))) {
        needs(hat(idx).res);  // (a sum or a product whose test the second copy leaves out)
      }
    }
    if (two) {
      const std::string pre = let("bool", "(const bool 1)");
      auto must = [&](const std::string &ok) { c.line("(if " + ok + " (then) (else (set " + pre + " (const bool 0))))"); };
      std::map<unsigned, std::string> bv;  // (the values as the loop is entered with them)
      for (unsigned r : base) {
        bv[r] = let("long", v.at(r).i);
        const std::string t = let("long", "(wadd long " + bv[r] + " " + L(kVkBase) + ")");
        must(let("bool", "(lt.u long " + t + " " + L(2 * kVkBase) + ")"));
      }
      // m * ctr + s * inv + k at the counter's value `at`
      auto lin = [&](const VkSym &y, const std::string &at, long long k) {
        std::string t = L(k);
        if (y.m != 0) t = let("long", "(wadd long " + let("long", "(wmul long " + at + " " + L(y.m) + ")") + " " + t + ")");
        if (y.s != 0) t = let("long", std::string(y.s > 0 ? "(wadd" : "(wsub") + " long " + t + " " + bv.at(y.inv) + ")");
        return t;
      };
      std::string top;  // the counter's last value
      if (base.count(hoist.lim) != 0 && hoist.counter)
        top = hoist.strict ? let("long", "(wsub long " + bv.at(hoist.lim) + " " + L(1) + ")") : bv.at(hoist.lim);
      std::set<std::string> seen;
      for (std::size_t idx : acc) {
        const VkAt &e = hat(idx);
        if (harr.count(e.arr) == 0) {
          const std::string p = v.at(e.arr).p, lp = let("(ptr long)", "(offset " + p + " 0)"), len = let("long", "(load long " + lp + ")"),
                            ip = let("(ptr (ptr unsigned_char))", "(offset " + p + " " + num(2 * g_pointer_bytes) + ")"),
                            items = let("(ptr unsigned_char)", "(load (ptr unsigned_char) " + ip + ")");
          harr[e.arr] = {len, items};
        }
        const bool set = ver_kop(sh, irep, insns[l.head + (idx - c0)]) == kVkSet && plain_set(idx);
        const std::string key = std::to_string(e.arr) + "/" + std::to_string(e.b.m) + "/" + std::to_string(e.b.s * static_cast<int>(e.b.inv + 1)) +
                                "/" + std::to_string(e.b.lo) + "/" + std::to_string(e.b.hi);
        if (set && seen.insert("f" + std::to_string(e.arr)).second) {
          const std::string fp = let("(ptr unsigned_char)", "(offset " + v.at(e.arr).p + " -" + std::to_string(kFlagsBeforeObject) + ")"),
                            f = let("unsigned_char", "(load unsigned_char " + fp + ")"),
                            fm = let("unsigned_char", "(and unsigned_char " + f + " (const unsigned_char 2))");
          must(let("bool", "(eq unsigned_char " + fm + " (const unsigned_char 0))"));
        }
        if (!seen.insert(key).second) continue;
        const std::string &len = harr.at(e.arr).first;
        if (e.b.pure()) {
          must(let("bool", "(lt.s long " + L(e.b.hi) + " " + len + ")"));
        } else {
          const std::string first = e.b.m != 0 ? bv.at(hoist.ctr) : L(0), lastv = e.b.m != 0 ? top : L(0);
          must(let("bool", "(le.s long " + L(0) + " " + lin(e.b, first, e.b.lo) + ")"));
          must(let("bool", "(lt.s long " + lin(e.b, lastv, e.b.hi) + " " + len + ")"));
        }
      }
      c.line("(if " + pre + " (then (goto " + klblv(c0, 1) + ")))");
    }
  }
  // whether the instruction's Integer result is known to be a small one (so its tests are left out)
  auto res_known = [&](std::size_t idx) { return variant == 1 ? hat(idx).res.known : hat(idx).res.pure(); };
  // The address of item i of the Array p (open_if_element), without the tests the plan has made
  auto element = [&](std::size_t idx, const std::string &p, const std::string &i, int &opened, std::string *off) {
    const int a = access(idx);
    if (variant == 1 && a == 2 && harr.count(hat(idx).arr) != 0) {
      const std::string o = let("long", "(wmul long " + i + " " + L(8) + ")"),
                        e = let("(ptr unsigned_char)", "(offset " + harr.at(hat(idx).arr).second + " " + o + ")");
      if (off != nullptr) *off = o;
      return e;
    }
    return open_if_element(c, p, i, a >= 1 && hat(idx).b.pure(), opened, off);
  };
  std::size_t cmp_at = SIZE_MAX;  // a comparison's answer for the jump right after it
  unsigned cmp_reg = 0;
  std::string cmp_bool;
  for (variant = 0; variant < (two ? 2 : 1); ++variant) {
  c.line("(label " + klbl(c0) + ")");
  cmp_at = SIZE_MAX;
  for (std::size_t idx = c0; idx < c0 + n; ++idx) {
    const mrb::Insn &in = insns[idx];
    const auto &x = in.args;
    const unsigned a = x.empty() ? 0 : x[0];
    if (idx != c0) c.line("(label " + klbl(idx) + ")");
    const std::string out = "(goto " + xlbl(idx) + ")";
    auto leave = [&]() {
      exits.insert(idx);
      return out;
    };
    // an operand as an untagged integer: a word is tested, and the body left when it is no small integer
    auto as_int = [&](unsigned r) {
      const int k = K(idx, r);
      if (k == kVS) return v.at(r).i;
      if (k != kVW) throw std::runtime_error("internal: an unboxed loop body reads a number of the wrong kind");
      const std::string m = let("long", "(and long " + v.at(r).w + " " + L(1) + ")"), is = let("bool", "(ne long " + m + " " + L(0) + ")");
      c.line("(if " + is + " (then) (else " + leave() + "))");
      return let("long", "(cshr long " + v.at(r).w + " " + L(1) + ")");
    };
    auto as_dbl = [&](unsigned r) {
      if (K(idx, r) == kVF) return v.at(r).d;
      return let("double", "(i2f double " + as_int(r) + ")");
    };
    // r, an integer result, when it is a small one; else the body is left
    auto small_or_leave = [&](const std::string &r) {
      const std::string s = let("long", "(wshl long " + r + " " + L(1) + ")"), bk = let("long", "(cshr long " + s + " " + L(1) + ")"),
                        ok = let("bool", "(eq long " + bk + " " + r + ")");
      c.line("(if " + ok + " (then) (else " + leave() + "))");
    };
    std::map<unsigned, int> after;  // the forms this instruction leaves its results in
    auto def_int = [&](unsigned r, const std::string &t) {
      c.line("(set " + v.at(r).i + " " + t + ")");
      after[r] = kVS;
    };
    auto def_dbl = [&](unsigned r, const std::string &t) {
      c.line("(set " + v.at(r).d + " " + t + ")");
      after[r] = kVF;
    };
    auto def_word = [&](unsigned r, const std::string &t) {
      c.line("(set " + v.at(r).w + " " + t + ")");
      after[r] = kVW;
    };
    auto copy_reg = [&](unsigned to, unsigned from, int k) {
      if (k == kVS) c.line("(set " + v.at(to).i + " " + v.at(from).i + ")");
      else if (k == kVF) c.line("(set " + v.at(to).d + " " + v.at(from).d + ")");
      else c.line("(set " + v.at(to).w + " " + v.at(from).w + ")");
      if (k == kVA) c.line("(set " + v.at(to).p + " " + v.at(from).p + ")");
      after[to] = k;
    };
    auto after_kind = [&](unsigned r) {
      const auto it = after.find(r);
      return it != after.end() ? it->second : K(idx, r);
    };
    // The forms on the way to insns[to] of the body: a live register whose form the facts lose there (a join, a register
    // the facts forget) is put in its word, and one they refine (a value proved not nil on this edge) is taken out of it.
    auto convert = [&](std::size_t to) {
      bool boxed = false;
      for (const auto &e : v) {
        const unsigned r = e.first;
        const int R = after_kind(r), T = K(to, r);
        if (!alive(to, r) || R == T) continue;
        if (T == kVW && R == kVS) {
          c.line("(set " + e.second.w + " " + tagged(e.second.i) + ")");
        } else if (T == kVW && R == kVF) {
          if (!boxed) write_back(to, after_kind, false);
          boxed = true;
          c.line("(eval (call void &\"mrbbc_flt_box\" " + c.reg(r) + " " + e.second.d + "))");
          const std::string pp = let("(ptr long)", "(offset " + c.reg(r) + " 0)");
          c.line("(set " + e.second.w + " " + let("long", "(load long " + pp + ")") + ")");
        } else if (T == kVW && R == kVA) {
        } else if (R == kVW && T == kVS) {
          c.line("(set " + e.second.i + " " + let("long", "(cshr long " + e.second.w + " " + L(1) + ")") + ")");
        } else if (R == kVW && T == kVA) {
          c.line("(set " + e.second.p + " " + let("(ptr unsigned_char)", "(i2p (ptr unsigned_char) " + e.second.w + ")") + ")");
        } else if (R == kVW && T == kVF) {
          c.line(known_flt_text(c, e.second.w, e.second.d));
        } else {
          throw std::runtime_error("internal: an unboxed loop body's register changes its form on an edge");
        }
      }
      return boxed;  // (a call: the second copy's tests hold no more, VER_HOIST)
    };
    // The code on the edge to insns[to]: inside the body, a live register whose form the facts lose there (a join, a
    // register the facts forget) is put in its word; outside it, the live registers are written back.
    auto edge = [&](std::size_t to) {
      if (to < c0 || to >= c0 + n) {
        write_back(to, after_kind, true);
        c.line("(goto " + lbl(insns[to].pc) + ")");
        return;
      }
      const bool boxed = convert(to);
      c.line("(goto " + klblv(to, boxed ? 0 : variant) + ")");
    };
    auto target = [&]() {
      return index.find(jump_target(in, s16(in.op == mrb::OP_JMP ? in.args.at(0) : in.args.at(1))));
    };
    int bin = 0;
    long long konst = 0;
    const int kop = ver_kop(sh, irep, insns[l.head + (idx - c0)], &bin, &konst);  // (the original's: a constant's pc)
    const auto ex = ver.facts.results.find(idx);
    const int expect = ex == ver.facts.results.end() ? static_cast<int>(kTyNone) : ex->second;
    long long imm = 0;
    bool jumped = false;
    if (kop == kVkGet) {
      const std::string p = v.at(a).p, i = as_int(a + 1), ok = "\"vg" + c.fresh().substr(1) + "\"";
      int opened = 0;
      ary_index_core(c, sh, "[]", p, opened);
      std::string off;
      const std::string e = element(idx, p, i, opened, &off), w = load_word(c, e);
      const std::string isf = let("bool", "(eq long " + w + " " + L(8) + ")");
      if (expect == kTyFlt) {
        // a Float item: unboxed in the Array (the word 8), or a box
        c.line("(if " + isf + " (then");
        if (sh.fitems) {
          const std::string dp = ary_fd_addr(c, p, off);
          c.line("(set " + v.at(a).d + " " + let("double", "(load double " + dp + ")") + ") (goto " + ok + ")");
        }
        c.line(") (else");
        const std::string x0 = let("double", "(i2f double " + L(0) + ")"), is = word_flt(c, e, w, x0);
        c.line("(if " + is + " (then (set " + v.at(a).d + " " + x0 + ") (goto " + ok + ")))");
        c.line("))");
        after[a] = kVF;
      } else {
        c.line("(if " + isf + " (then) (else (set " + v.at(a).w + " " + w + ") (goto " + ok + ")))");
        after[a] = kVW;
      }
      close_ifs(c, opened);
      c.line(leave());
      c.line("(label " + ok + ")");
    } else if (kop == kVkSet) {
      const int kv = K(idx, a + 2);
      const std::string p = v.at(a).p, i = as_int(a + 1), ok = "\"vs" + c.fresh().substr(1) + "\"";
      int opened = 0;
      ary_index_core(c, sh, "[]=", p, opened);
      const std::string fp = let("(ptr unsigned_char)", "(offset " + p + " -" + std::to_string(kFlagsBeforeObject) + ")"),
                        f = let("unsigned_char", "(load unsigned_char " + fp + ")");
      if (kv == kVF && sh.fitems) {
        // (as emit_ary_set_flt: an Array with the fitems bit, not frozen, whose doubles are there already)
        const std::string fm = let("unsigned_char", "(and unsigned_char " + f + " (const unsigned_char 18))"),
                          fok = let("bool", "(eq unsigned_char " + fm + " (const unsigned_char 16))");
        c.line("(if " + fok + " (then");
        ++opened;
        std::string off;
        const std::string e = element(idx, p, i, opened, &off);
        const std::string fwp = let("(ptr long)", "(offset " + p + " " + num(3 * g_pointer_bytes) + ")"),
                          fw = let("long", "(load long " + fwp + ")"), have = let("bool", "(ne long " + fw + " " + L(0) + ")");
        c.line("(if " + have + " (then");
        const std::string dp = ary_fd_addr(c, p, off), ep = let("(ptr long)", "(offset " + e + " 0)");
        c.line("(store double " + dp + " " + v.at(a + 2).d + ")");
        c.line("(store long " + ep + " " + L(8) + ")");
        c.line("(goto " + ok + ")))");
      } else if (kv != kVF) {
        const std::string fm = let("unsigned_char", "(and unsigned_char " + f + " (const unsigned_char 2))"),
                          fok = let("bool", "(eq unsigned_char " + fm + " (const unsigned_char 0))");
        // (VER_HOIST: the second copy tested the frozen bit before the loop)
        if (!(variant == 1 && access(idx) == 2 && harr.count(hat(idx).arr) != 0)) {
          c.line("(if " + fok + " (then");
          ++opened;
        }
        const std::string e = element(idx, p, i, opened, nullptr), ep = let("(ptr long)", "(offset " + e + " 0)");
        const std::string w = kv == kVS ? tagged(v.at(a + 2).i) : v.at(a + 2).w;
        c.line("(store long " + ep + " " + w + ")");
        c.line("(goto " + ok + ")");
      }
      close_ifs(c, opened);
      c.line(leave());
      c.line("(label " + ok + ")");
      copy_reg(a, a + 2, kv);  // (the value of the assignment)
    } else if (kop == kVkConv) {
      if (K(idx, a) == kVF) {
        // (FLT_CONV's range: well inside the small integers; a NaN fails both tests)
        const std::string d = v.at(a).d, lo = let("double", "(i2f double " + L(-4000000000000000000LL) + ")"),
                          hi = let("double", "(i2f double " + L(4000000000000000000LL) + ")"),
                          b1 = let("bool", "(lt.f double " + lo + " " + d + ")"), b2 = let("bool", "(lt.f double " + d + " " + hi + ")");
        c.line("(if " + b1 + " (then) (else " + leave() + "))");
        c.line("(if " + b2 + " (then) (else " + leave() + "))");
        def_int(a, let("long", "(cf2i long " + d + ")"));
      } else {
        def_int(a, as_int(a));
      }
    } else if (kop == kVkBin) {
      const std::string p = as_int(a), q = as_int(a + 1);
      if (bin == kOpAnd || bin == kOpOr || bin == kOpXor) {
        def_int(a, let("long", std::string(bin == kOpAnd ? "(and" : bin == kOpOr ? "(or" : "(xor") + " long " + p + " " + q + ")"));
      } else if (bin == kOpShr) {
        const std::string g1 = let("bool", "(le.s long " + L(0) + " " + q + ")"), g2 = let("bool", "(lt.s long " + q + " " + L(63) + ")");
        c.line("(if " + g1 + " (then) (else " + leave() + "))");
        c.line("(if " + g2 + " (then) (else " + leave() + "))");
        def_int(a, let("long", "(cshr long " + p + " " + q + ")"));
      } else {
        // Integer#% floors: the truncating remainder, moved when its sign is not the divisor's (0 and -1 leave)
        const std::string g0 = let("bool", "(ne long " + q + " " + L(0) + ")"), g1 = let("bool", "(ne long " + q + " " + L(-1) + ")");
        c.line("(if " + g0 + " (then) (else " + leave() + "))");
        c.line("(if " + g1 + " (then) (else " + leave() + "))");
        const std::string r = let("long", "(crem long " + p + " " + q + ")"), nz = let("bool", "(ne long " + r + " " + L(0) + ")"),
                          sx = let("long", "(xor long " + r + " " + q + ")"), neg = let("bool", "(lt.s long " + sx + " " + L(0) + ")"),
                          r1 = let("long", "(wadd long " + r + " " + q + ")");
        c.line("(if " + nz + " (then (if " + neg + " (then (set " + r + " " + r1 + ")))))");
        def_int(a, r);
      }
    } else if (kop == kVkConst) {
      def_int(a, L(konst));
    } else if (in.op == mrb::OP_MOVE) {
      copy_reg(a, x.at(1), K(idx, x[1]));
    } else if (loadi_value(in, imm)) {
      def_int(a, L(imm));
    } else if (in.op == mrb::OP_LOADL) {
      const mrb::Pool &k = irep.pool.at(x.at(1));
      if (k.kind == mrb::Pool::Kind::Float) def_dbl(a, lits.at(x[1]));
      else def_int(a, L(k.i));
    } else if (in.op == mrb::OP_LOADNIL || in.op == mrb::OP_LOADTRUE || in.op == mrb::OP_LOADFALSE) {
      def_word(a, L(word_of_tag(in.op == mrb::OP_LOADNIL ? kTagNil : in.op == mrb::OP_LOADTRUE ? kTagTrue : kTagFalse)));
    } else if (in.op == mrb::OP_ADD || in.op == mrb::OP_SUB || in.op == mrb::OP_MUL || in.op == mrb::OP_DIV ||
               in.op == mrb::OP_ADDI || in.op == mrb::OP_SUBI || in.op == mrb::OP_ADDILV || in.op == mrb::OP_SUBILV) {
      const bool immediate = in.op == mrb::OP_ADDI || in.op == mrb::OP_SUBI || in.op == mrb::OP_ADDILV || in.op == mrb::OP_SUBILV;
      const long long iv = !immediate ? 0 : in.op == mrb::OP_ADDI || in.op == mrb::OP_SUBI ? x.at(1) : x.at(2);
      const int op = in.op == mrb::OP_ADD || in.op == mrb::OP_ADDI || in.op == mrb::OP_ADDILV ? kOpAdd
                     : in.op == mrb::OP_SUB || in.op == mrb::OP_SUBI || in.op == mrb::OP_SUBILV ? kOpSub
                     : in.op == mrb::OP_MUL ? kOpMul : kOpDiv;
      if (K(idx, a) == kVF || (!immediate && K(idx, a + 1) == kVF)) {
        const std::string p = as_dbl(a), q = immediate ? let("double", "(i2f double " + L(iv) + ")") : as_dbl(a + 1);
        const char *fop = op == kOpAdd ? "(fadd" : op == kOpSub ? "(fsub" : op == kOpMul ? "(fmul" : "(fdiv";
        def_dbl(a, let("double", std::string(fop) + " double " + p + " " + q + ")"));
      } else {
        const std::string p = as_int(a), q = immediate ? L(iv) : as_int(a + 1);
        if (op == kOpAdd || op == kOpSub) {
          // (two small integers: the sum is in the word's range)
          const std::string r = let("long", std::string(op == kOpAdd ? "(wadd" : "(wsub") + " long " + p + " " + q + ")");
          if (!res_known(idx)) small_or_leave(r);
          def_int(a, r);
        } else if (op == kOpMul) {
          // (factors within 32 bits: the product is a small integer)
          for (const std::string &t : {p, q}) {
            if (res_known(idx)) break;
            const std::string s = let("long", "(wadd long " + t + " " + L(2147483648LL) + ")"),
                              ok = let("bool", "(lt.u long " + s + " " + L(4294967296LL) + ")");
            c.line("(if " + ok + " (then) (else " + leave() + "))");
          }
          def_int(a, let("long", "(wmul long " + p + " " + q + ")"));
        } else {
          // Integer#/ floors (0 and -1 leave)
          const std::string g0 = let("bool", "(ne long " + q + " " + L(0) + ")"), g1 = let("bool", "(ne long " + q + " " + L(-1) + ")");
          c.line("(if " + g0 + " (then) (else " + leave() + "))");
          c.line("(if " + g1 + " (then) (else " + leave() + "))");
          const std::string qq = let("long", "(cdiv long " + p + " " + q + ")"), r = let("long", "(crem long " + p + " " + q + ")"),
                            nz = let("bool", "(ne long " + r + " " + L(0) + ")"), sx = let("long", "(xor long " + r + " " + q + ")"),
                            neg = let("bool", "(lt.s long " + sx + " " + L(0) + ")"), q1 = let("long", "(wsub long " + qq + " " + L(1) + ")");
          c.line("(if " + nz + " (then (if " + neg + " (then (set " + qq + " " + q1 + ")))))");
          def_int(a, qq);
        }
      }
    } else if (comparison_op(in.op)) {
      std::string t;
      const int ka = K(idx, a), kb = K(idx, a + 1);
      if (in.op == mrb::OP_EQ && ka != kVF && kb != kVF) {
        // (a word that is no small integer may answer == itself: the body is left)
        const std::string p = ka == kVS ? tagged(v.at(a).i) : v.at(a).w, q = kb == kVS ? tagged(v.at(a + 1).i) : v.at(a + 1).w;
        if (ka != kVS || kb != kVS) {
          const std::string both = let("long", "(and long " + p + " " + q + ")"), m = let("long", "(and long " + both + " " + L(1) + ")"),
                            is = let("bool", "(ne long " + m + " " + L(0) + ")");
          c.line("(if " + is + " (then) (else " + leave() + "))");
        }
        t = let("bool", "(eq long " + p + " " + q + ")");
      } else if (ka == kVF || kb == kVF) {
        const std::string p = as_dbl(a), q = as_dbl(a + 1);
        if (in.op == mrb::OP_EQ) {
          const std::string le = let("bool", "(le.f double " + p + " " + q + ")"), ge = let("bool", "(le.f double " + q + " " + p + ")");
          t = let("bool", "(const bool 0)");
          c.line("(if " + le + " (then (if " + ge + " (then (set " + t + " (const bool 1))))))");
        } else {
          const bool swap = in.op == mrb::OP_GT || in.op == mrb::OP_GE, strict = in.op == mrb::OP_LT || in.op == mrb::OP_GT;
          t = let("bool", std::string(strict ? "(lt.f" : "(le.f") + " double " + (swap ? q : p) + " " + (swap ? p : q) + ")");
        }
      } else {
        const std::string p = as_int(a), q = as_int(a + 1);
        const bool swap = in.op == mrb::OP_GT || in.op == mrb::OP_GE, strict = in.op == mrb::OP_LT || in.op == mrb::OP_GT;
        t = let("bool", std::string(strict ? "(lt.s" : "(le.s") + " long " + (swap ? q : p) + " " + (swap ? p : q) + ")");
      }
      c.line("(if " + t + " (then (set " + v.at(a).w + " " + L(word_of_tag(kTagTrue)) + ")) (else (set " + v.at(a).w + " " +
             L(word_of_tag(kTagFalse)) + ")))");
      after[a] = kVW;
      if (idx + 1 < c0 + n && targets.count(idx + 1) == 0) cmp_at = idx + 1, cmp_reg = a, cmp_bool = t;
    } else if (in.op == mrb::OP_JMP) {
      edge(target());
      jumped = true;
    } else if (cond_jump(in.op)) {
      // whether the jump is taken (or, with `neg`, not taken): a number or an Array is neither nil nor false
      std::string take;
      bool neg = false;
      const int k = K(idx, a);
      if (cmp_at == idx && cmp_reg == a && in.op != mrb::OP_JMPNIL) {
        take = cmp_bool;
        neg = in.op == mrb::OP_JMPNOT;
      } else if (k != kVW) {
        take = let("bool", in.op == mrb::OP_JMPIF ? "(const bool 1)" : "(const bool 0)");
      } else if (in.op == mrb::OP_JMPNIL) {
        take = let("bool", "(eq long " + v.at(a).w + " " + L(word_of_tag(kTagNil)) + ")");
      } else {
        const std::string m = let("long", "(and long " + v.at(a).w + " " + L(-5) + ")");
        take = let("bool", std::string(in.op == mrb::OP_JMPIF ? "(ne" : "(eq") + " long " + m + " " + L(0) + ")");
      }
      c.line("(if " + take + (neg ? " (then) (else" : " (then"));
      edge(target());
      c.line("))");
    } else if (in.op != mrb::OP_NOP) {
      throw std::runtime_error("internal: an unboxed loop body has an instruction it does not lower");
    }
    if (!jumped) {
      if (idx + 1 >= c0 + n) throw std::runtime_error("internal: an unboxed loop body does not end in its back edge");
      // (the fall-through: the next instruction's label follows)
      if (convert(idx + 1) && variant == 1) c.line("(goto " + klblv(idx + 1, 0) + ")");
    }
  }
  }
  // the exits: the live registers as the instruction's facts have them, then the slow copy's same instruction
  for (std::size_t idx : exits) {
    c.line("(label " + xlbl(idx) + ")");
    const std::size_t to = l.slow + (idx - c0);
    write_back(to, [&](unsigned r) { return K(idx, r); }, true);
    c.line("(goto " + lbl(insns[to].pc) + ")");
  }
}

// The landing pcs of a function with versioned loops: the instructions of the slow copies the exits go to.
std::set<std::size_t> ver_landing(std::set<std::size_t> landing, const VerLoops &ver) {
  landing.insert(ver.exit_pcs.begin(), ver.exit_pcs.end());
  return landing;
}

// The code a + - * of a versioned loop's fast copy runs after its slow path, when its result is not a small integer
// (empty: none): the Floats that operators of the copy left unboxed for a later reader (unboxed, but the operands
// a .. last, which this operator reads) are boxed into their registers, since the slow copy reads the registers, and the
// code jumps to the slow copy's next instruction.
std::string ver_exit(Ctx &c, const VerLoops &ver, std::size_t idx, int ty_a, int ty_b,
                     const std::map<unsigned, Unboxed> &unboxed, unsigned a, unsigned last) {
  const auto it = ver.exit_to.find(idx);
  if (it == ver.exit_to.end() || ty_a != kTySmall || ty_b != kTySmall) return std::string();
  std::string code;
  for (const auto &u : unboxed) {
    if (u.first >= a && u.first <= last) continue;
    code += "(if " + u.second.flag + " (then (eval (call void &\"mrbbc_flt_box\" " + c.reg(u.first) + " " + u.second.d + "))))\n  ";
  }
  return code + "(goto " + lbl(it->second) + ")";
}

// Floats kept in doubles across calls (docs/notes/mrbbc-pathb.md, "Floats across calls"): the instructions whose reads and
// writes of the frame are all in reg_use, with no block of the frame run in them and no jump. An unboxed temporary may sit
// across one that neither reads nor writes it (lower_irep's unboxed_reader), and one boxes only the unboxed locals it reads
// (flt_local): a callee never sees this frame's registers, a nested block reads none of these locals (unbox_local), and the
// slot of an unboxed value keeps a valid older value for the collector. A call with a block, ENTER, the rest (reg_use's all,
// APOST's writes) and the catch opcodes are not among them.
bool flt_window_op(const mrb::Insn &in) {
  switch (in.op) {
    case mrb::OP_GETIDX: case mrb::OP_GETIDX0: case mrb::OP_SETIDX: case mrb::OP_GETIV: case mrb::OP_SETIV:
    case mrb::OP_GETGV: case mrb::OP_SETGV: case mrb::OP_GETCONST: case mrb::OP_GETUPVAR: case mrb::OP_SETUPVAR:
    case mrb::OP_SEND: case mrb::OP_SEND0: case mrb::OP_SSEND: case mrb::OP_SSEND0: case mrb::OP_ARRAY: case mrb::OP_ARRAY2:
    case mrb::OP_STRING: case mrb::OP_FSTRING: case mrb::OP_SYMBOL: case mrb::OP_STRCAT: case mrb::OP_HASH: case mrb::OP_RANGE_INC:
    case mrb::OP_RANGE_EXC: case mrb::OP_AREF: case mrb::OP_EQ:
      return !reg_use(in).all;
    default:
      return false;
  }
}

// reg_use for the Floats kept in doubles: a call without a block (SEND, SEND0, SSEND, SSEND0) passes nil as its block
// (emit_send's nil_block), so it does not read the register after its arguments, which reg_use counts to be safe
RegUse flt_reg_use(const mrb::Insn &in) {
  RegUse u = reg_use(in);
  if (in.op == mrb::OP_SEND || in.op == mrb::OP_SEND0 || in.op == mrb::OP_SSEND || in.op == mrb::OP_SSEND0) {
    const unsigned c = in.op == mrb::OP_SEND || in.op == mrb::OP_SSEND ? in.args.at(2) : 0;
    const unsigned n = c & 0x0f, k = c >> 4;
    const unsigned blk = in.args.at(0) + (n == 15 ? 1 : n) + (k == 15 ? 1 : 2 * k) + 1;
    u.use.erase(std::remove(u.use.begin(), u.use.end(), blk), u.use.end());
    // (a self call's receiver is self: R[a] only takes it, as vm.c's OP_SSEND writes it, and the value; flt_ret_wide)
    if (in.op == mrb::OP_SSEND || in.op == mrb::OP_SSEND0)
      u.use.erase(std::remove(u.use.begin(), u.use.end(), in.args.at(0)), u.use.end());
  }
  return u;
}

// whether r is among the registers of list
template <class List>
bool reg_in(const List &list, unsigned r) { return std::find(list.begin(), list.end(), r) != list.end(); }

// Puts `text` before everything the body holds so far: the function-wide variables of values kept out of their registers
void prepend_body(Ctx &c, const std::string &text) {
  if (text.empty()) return;
  const std::string rest = c.body.str();
  c.body.str(std::string());
  c.body << text << rest;
}

// Regions versioned on their operands' types (docs/notes/mrbbc-pathb.md, "Runs of arithmetic versioned on their operands'
// types"). The type facts take nothing from an operator's own test, since its runtime path joins its fast path right after
// it: `x * x + x` tests x three times, and a `case x when Float then x * y - x` tests x again after the type test. A run
// of arithmetic outside a versioned loop (a region: loads, MOVE, the operators and forward jumps, as ver_op has them) gets
// two more copies, as a versioned loop does: a guard on the fall-through into the run tests, once, the registers the run
// reads before it writes them, and jumps to the fast copy when each holds what the guard asks (a small integer or a
// Float). The fast copy is lowered with those facts, its + - * of two proved small integers leave it for the slow copy
// when they overflow (ver_exit, as in a versioned loop), and both copies jump back to the original code at the run's end
// (an appended JMP, unless the run ends in one) and wherever the run jumps out. The original run is untouched.
//
// A region starts at an instruction of ver_op that follows one that is not (a send, an index, ...) or that follows a
// conditional jump (the true branch of a test), and is not a loop's header; it runs while the instructions are ver_op's,
// up to 48 of them, and stops before a loop's header (a region has no loop of its own). Every register an instruction of
// the fast copy reads (an operand, a MOVE's source, a conditional jump's register unless the comparison right before wrote
// it) must be proved a number there: the copies then read only numbers and the booleans of their comparisons, so no plan
// of the lowering about an object (an Array kept in registers, an object on the stack) meets them; a run that reads
// anything else is cut before it. The guard's registers are those the run reads before it writes them whose fact is not a
// small integer or a Float. What each is asked to be is a guess: the test before the region when it is a type test
// (ver_type_test: `x.is_a?(Float)`, `Integer === x`, the `when` of a case), else an Integer's fact on entry (a small
// integer), else a Float when its value meets a Float in an operator of the run, else a small integer. A wrong guess costs
// the guard's tests each time the region is entered, so the guard must take out more tests than it makes, each guarded
// register at least one (two for a register guessed with no evidence).
bool g_ver_regions = true;

// The registers an instruction of a region reads as values: an operator's operands, a MOVE's source and a conditional
// jump's register.
std::vector<std::uint32_t> ver_reads(const mrb::Insn &in) {
  if (in.op == mrb::OP_MOVE) return {in.args.at(1)};
  if (cond_jump(in.op)) return {in.args.at(0)};
  return ver_operands(in);
}

// STR_ROOM: the bytes to make room for in the String of the STRING at idx, when it is the base of an interpolation or of a sum:
// its literals' and a guess for each other piece. 0: it is not such a base. This is a guess about size only (a String that needs more
// grows), so it needs no closed world and looks past jumps.
std::size_t str_room(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t idx) {
  const std::size_t piece = g_pointer_bytes == 4 ? 8 : 24, most = g_pointer_bytes == 4 ? 47 : 127;  // (less where memory is scarce)
  const unsigned r = insns[idx].args.at(0);
  if (r < irep.nlocals) return 0;
  std::size_t room = pool_at(irep, insns[idx].args.at(1), insns[idx].pc).s.size(), pieces = 0;
  for (std::size_t j = idx + 1; j < insns.size(); ++j) {
    const mrb::Insn &m = insns[j];
    if ((m.op == mrb::OP_STRCAT || m.op == mrb::OP_ADD) && m.args[0] == r) {
      const mrb::Insn &p = insns[j - 1];
      const bool lit = (p.op == mrb::OP_STRING || p.op == mrb::OP_FSTRING) && p.args[0] == r + 1;
      room += lit ? pool_at(irep, p.args[1], p.pc).s.size() : piece;
      ++pieces;
      continue;
    }
    const RegUse u = reg_use(m);
    if (u.all || reg_in(u.def, r) || reg_in(u.use, r)) break;
  }
  return pieces == 0 ? 0 : std::min(room, most);
}

// The guesses a type test right before insns[p] gives (a register -> kTySmall or kTyFlt): insns[p - 1] is the JMPNOT of
// R[a] that a SEND of R[a] sets, so that insns[p] starts the test's true branch, and the SEND is `x.is_a?(C)`,
// `x.kind_of?(C)`, `x.instance_of?(C)` or `C === x` (a case's `when C`) with C the constant Integer or Float. x is the
// register a MOVE copies into the call's register, and the registers that MOVEs before copied it from (a case's
// temporary). Only a guess: whatever the program's is_a? or === do, the guard tests the value's own tag.
RegFacts ver_type_test(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t p) {
  RegFacts out;
  if (p < 2 || insns[p - 1].op != mrb::OP_JMPNOT || insns[p - 2].op != mrb::OP_SEND) return out;
  const mrb::Insn &snd = insns[p - 2];
  const std::uint32_t a = snd.args.at(0);
  if (insns[p - 1].args.at(0) != a || snd.args.at(2) != 1) return out;
  const std::string &name = sym_at(irep, snd.args.at(1), snd.pc);
  const bool eqq = name == "===" || name == "__case_eqq";
  if (!eqq && name != "is_a?" && name != "kind_of?" && name != "instance_of?") return out;
  // the last write of r before insns[i], in the straight-line code before it
  auto writer = [&](std::size_t i, std::uint32_t r) -> const mrb::Insn * {
    for (std::size_t k = i; k-- > 0 && i - k <= 8;) {
      const mrb::Insn &w = insns[k];
      if (is_jump_op(w.op) || ext_prefix(w)) return nullptr;
      if (reg_in(reg_use(w).def, r)) return &w;
    }
    return nullptr;
  };
  const mrb::Insn *cls = writer(p - 2, eqq ? a : a + 1), *val = writer(p - 2, eqq ? a + 1 : a);
  if (cls == nullptr || val == nullptr || cls->op != mrb::OP_GETCONST || val->op != mrb::OP_MOVE) return out;
  const std::string &cname = sym_at(irep, cls->args.at(1), cls->pc);
  int kind = kTyNone;
  if (cname == "Integer") kind = kTySmall;
  else if (cname == "Float" && flt_inline()) kind = kTyFlt;
  if (kind == kTyNone) return out;
  // x, and the registers it was copied from (MOVEs back from the call, at most a few, across any jump: only a guess)
  std::uint32_t r = val->args.at(1);
  std::size_t at = static_cast<std::size_t>(val - insns.data());
  for (int depth = 0; depth < 4; ++depth) {
    out[r] = kind;
    const mrb::Insn *w = nullptr;
    for (std::size_t k = at; k-- > 0 && at - k <= 16;) {
      if (!ext_prefix(insns[k]) && reg_in(reg_use(insns[k]).def, r)) {
        w = &insns[k];
        break;
      }
    }
    if (w == nullptr || w->op != mrb::OP_MOVE) break;
    r = w->args.at(1);
    at = static_cast<std::size_t>(w - insns.data());
  }
  out.erase(0);
  return out;
}

// What ver_version plans with (ver_regions): the facts of the original code (the copies do not change them) and the
// bookkeeping of the function's copies.
struct VerPlan {
  const mrb::Irep &irep;
  bool no_complex = false;
  const RegFacts *pseed = nullptr;
  TypeFacts gen, gen_raw;  // (gen_raw: as type_facts_raw has them, for seed_extras)
  std::size_t n0 = 0;      // the original instructions
  std::size_t copied = 0;  // the instructions the regions copied, at most 2 * n0 + 64
  std::size_t tried = 0;   // the plans whose facts were computed, at most 64
  explicit VerPlan(const mrb::Irep &i) : irep(i) {}
};

// Plans a fast and a slow copy of the instructions [p, e] (ver_regions): a run of arithmetic (loop false), or a loop whose
// header is p and whose back JMP is e (loop true), with the guard at p. second: the second guess of a loop, which asks
// for a Float where the first guessed a small integer with no evidence (no Float met, and no Integer met in an addition,
// a subtraction or a comparison). hint: ver_type_test's guesses. Returns 1 when it appended the copies, 0 when
// it did not, and -1 when the region must be cut before an instruction that reads a register not proved a number (e is
// then the last instruction to keep).
int ver_version(VerPlan &vp, std::vector<mrb::Insn> &insns, VerLoops &out, std::size_t p, std::size_t &e, bool loop,
                bool second, const RegFacts &hint) {
  const mrb::Irep &irep = vp.irep;
  const TypeFacts &gen = vp.gen;
  auto fact = [](const RegFacts &f, std::uint32_t r) {
    const auto it = f.find(r);
    return it == f.end() ? static_cast<int>(kTyNone) : it->second;
  };
  auto target_of = [](const mrb::Insn &in) {
    return jump_target(in, s16(in.op == mrb::OP_JMP || in.op == mrb::OP_JMPUW ? in.args.at(0) : in.args.at(1)));
  };
  ++vp.tried;
  const std::size_t hpc = insns[p].pc, last_pc = insns[e].pc;
  const bool tail = insns[e].op != mrb::OP_JMP && insns[e].op != mrb::OP_JMPUW;
  if ((loop && tail) || e + 1 >= vp.n0) return 0;
  const std::size_t after = insns[e + 1].pc;
  // a copy of [p, e] at `at`: its jumps out of the region, a slow copy's back edge and its end go to the original code
  bool ok = true;
  auto make_copy = [&](std::size_t at, bool slow) {
    std::vector<mrb::Insn> cp;
    const std::size_t delta = at - hpc;
    for (std::size_t k = p; k <= e; ++k) {
      mrb::Insn d = insns[k];
      if (d.op == mrb::OP_JMPUW) d.op = mrb::OP_JMP;  // (no catch table: the same jump)
      d.pc += delta;
      if (is_jump_op(d.op)) {
        const std::size_t t = target_of(insns[k]);
        if (t < hpc || t > last_pc || (slow && t == hpc)) {
          const long long off = static_cast<long long>(t) - static_cast<long long>(d.pc + d.len);
          if (off < -32768 || off > 32767) ok = false;
          d.args.at(d.op == mrb::OP_JMP ? 0 : 1) = static_cast<std::uint16_t>(static_cast<std::int16_t>(off));
        }
      }
      cp.push_back(d);
    }
    if (tail) {
      mrb::Insn j;
      j.op = mrb::OP_JMP;
      j.name = "JMP";
      j.len = 3;
      j.pc = cp.back().pc + cp.back().len;
      const long long off = static_cast<long long>(after) - static_cast<long long>(j.pc + j.len);
      if (off < -32768 || off > 32767) ok = false;
      j.args = {static_cast<std::uint16_t>(static_cast<std::int16_t>(off))};
      cp.push_back(j);
    }
    return cp;
  };
  const std::vector<mrb::Insn> copy = make_copy(insns.back().pc + insns.back().len + 1, false);
  if (!ok) return 0;
  const std::size_t c0 = insns.size();
  auto cidx = [&](std::size_t k) { return c0 + (k - p); };
  // the registers [p, e] reads before it writes them, on some path from p (paths that leave it end there)
  std::map<std::size_t, std::size_t> at;
  for (std::size_t k = p; k <= e; ++k) at[insns[k].pc] = k;
  std::vector<std::set<std::uint32_t>> live(e - p + 1);
  for (bool changed = true; changed;) {
    changed = false;
    for (std::size_t k = e + 1; k-- > p;) {
      const mrb::Insn &in = insns[k];
      std::set<std::uint32_t> o;
      auto from = [&](std::size_t pc) {
        const auto it = at.find(pc);
        if (it != at.end()) o.insert(live[it->second - p].begin(), live[it->second - p].end());
      };
      if (in.op != mrb::OP_JMP && in.op != mrb::OP_JMPUW && k < e) from(insns[k + 1].pc);
      if (is_jump_op(in.op)) from(target_of(in));
      const RegUse u = reg_use(in);
      for (unsigned r : u.def) o.erase(r);
      for (std::uint32_t r : ver_reads(in)) o.insert(r);
      if (o != live[k - p]) {
        live[k - p] = std::move(o);
        changed = true;
      }
    }
  }
  VerFacts vf = out.facts;
  for (std::size_t k = p; k <= e; ++k) {
    if (ver_math(insns[k].op)) vf.exits.insert(cidx(k));
  }
  // The trials read the facts of the copy alone, and only its seed enters it: nothing before it jumps there, and the
  // instruction before it is a jump or an end. So each trial computes the copy's facts and no others (type_facts_raw's
  // from), unless the facts' pass still changes what it reads (ARRAY_ELEMS before its sites are final): then, and in a
  // body of so many registers that the pass's rules depend on its length, the trial is the whole body with the copy.
  // Otherwise it is `part`: the copy after a NOP in the gap before it (which stands for the instruction before the copy:
  // a first instruction would be an entry of the pass), with the copy's exits and seed at its indices (part_vf).
  const mrb::Insn &before_copy = insns.back();
  const bool copy_alone = !(g_arrs.on && !g_arrs.frozen) && irep.nregs <= 256 &&
                          (before_copy.op == mrb::OP_JMP || before_copy.op == mrb::OP_JMPUW || ends_op(before_copy.op));
  std::vector<mrb::Insn> trial, part;
  VerFacts part_vf;
  if (copy_alone) {
    part.reserve(copy.size() + 1);
    mrb::Insn gap;
    gap.op = mrb::OP_NOP;
    gap.name = "NOP";
    gap.len = 1;
    gap.pc = copy.front().pc - 1;
    part.push_back(gap);
    part.insert(part.end(), copy.begin(), copy.end());
    for (std::size_t k = p; k <= e; ++k) {
      if (ver_math(insns[k].op)) part_vf.exits.insert(1 + (k - p));
    }
  } else {
    trial = insns;
    trial.insert(trial.end(), copy.begin(), copy.end());
  }
  // the index of the copy of insns[k] in a trial's facts
  auto fidx = [&](std::size_t k) { return copy_alone ? 1 + (k - p) : cidx(k); };
  TypeFacts tf, tf_raw;
  auto gain_of = [&](const RegFacts &cand) {
    RegFacts seed = gen[p];
    for (const auto &g : cand) seed[g.first] = g.second;
    if (p < vp.gen_raw.size()) seed_extras(seed, vp.gen_raw[p]);
    vf.seeds[c0] = seed;
    if (copy_alone) {
      part_vf.seeds[1] = seed;
      tf = type_facts(irep, part, vp.no_complex, &part_vf, vp.pseed, nullptr, nullptr, &tf_raw, 1);
    } else {
      tf = type_facts(irep, trial, vp.no_complex, &vf, vp.pseed, nullptr, nullptr, &tf_raw);
    }
    int gain = 0;
    for (std::size_t k = p; k <= e; ++k) {
      for (std::uint32_t r : ver_operands(insns[k])) {
        const int g = fact(gen[k], r), v = fact(tf[fidx(k)], r);
        if ((v == kTySmall || v == kTyFlt) && v != g) ++gain;
      }
    }
    return gain;
  };
  // what each register is when [p, e] is entered: a loop's, the facts after the instruction before its header
  RegFacts entry = gen[p];
  if (loop) {
    const mrb::Insn &prev = insns[p - 1];
    entry = gen[p - 1];
    long long v = 0;
    const std::uint32_t a = prev.args.empty() ? 0 : prev.args[0];
    if (loadi_value(prev, v)) {
      entry[a] = kTySmall;
    } else if (prev.op == mrb::OP_LOADL && prev.args.at(1) < irep.pool.size() &&
               irep.pool[prev.args.at(1)].kind == mrb::Pool::Kind::Float) {
      entry[a] = kTyFlt;
    } else if (prev.op == mrb::OP_MOVE) {
      const int k = fact(entry, prev.args.at(1));
      if (k != kTyNone) entry[a] = k;
      else entry.erase(a);
    } else if (!prev.args.empty()) {
      entry.erase(a);
    }
  }
  // the guesses: the type test before a region, what a register is on entry, a Float met in an operator, else a small
  // integer (no evidence: `bare`)
  RegFacts cand;
  std::set<std::uint32_t> unknown, bare, met_int;
  for (std::uint32_t r : live[0]) {
    const int g = fact(gen[p], r), en = fact(entry, r);
    if (r == 0 || r >= irep.nregs || g == kTySmall || g == kTyFlt) continue;
    if (const auto h = hint.find(r); h != hint.end()) {
      cand[r] = h->second;
    } else if (en == kTyFlt) {
      if (!flt_inline()) continue;
      cand[r] = kTyFlt;
    } else {
      cand[r] = kTySmall;
      if (en == kTyNone) unknown.insert(r);
    }
  }
  bare = unknown;
  // an unknown register whose value meets a Float in + - or a comparison (through MOVEs and the results of operators, along
  // [p, e] in order) is guessed a Float; one that meets an Integer there is not bare (a factor or a divisor of a Float is
  // as often an Integer, and a product with a Float is a Float whatever the other factor is)
  for (bool changed = true; changed && !unknown.empty();) {
    changed = false;
    gain_of(cand);
    std::map<std::uint32_t, std::set<std::uint32_t>> from, copy_of;  // (copy_of: through MOVEs only)
    for (std::uint32_t r : unknown) from[r].insert(r);
    copy_of = from;
    for (std::size_t k = p; k <= e; ++k) {
      const mrb::Insn &in = insns[k];
      const std::vector<std::uint32_t> ops = ver_operands(in);
      const bool mul = in.op == mrb::OP_MUL || in.op == mrb::OP_DIV;
      if (ops.size() == 2 && !mul) {
        for (int s = 0; s < 2; ++s) {
          const int other = fact(tf[fidx(k)], ops[s]);
          for (std::uint32_t r : from[ops[1 - s]]) {
            if (other == kTyFlt && flt_inline()) {
              if (cand[r] != kTyFlt) changed = true;
              cand[r] = kTyFlt;
              bare.erase(r);
            }
          }
          if ((other == kTySmall || other == kTyInt) && from[ops[s]].empty()) {
            met_int.insert(copy_of[ops[1 - s]].begin(), copy_of[ops[1 - s]].end());
          }
        }
      }
      std::set<std::uint32_t> got;
      for (std::uint32_t r : ops) got.insert(from[r].begin(), from[r].end());
      if (in.op == mrb::OP_MOVE) got = from[in.args.at(1)];
      if (ops.size() == 2 && mul && (fact(tf[fidx(k)], ops[0]) == kTyFlt || fact(tf[fidx(k)], ops[1]) == kTyFlt)) got.clear();
      const RegUse u = reg_use(in);
      for (unsigned r : u.def) {
        from[r] = (ops.empty() && in.op != mrb::OP_MOVE) ? std::set<std::uint32_t>() : got;
        copy_of[r] = in.op == mrb::OP_MOVE ? copy_of[in.args.at(1)] : std::set<std::uint32_t>();
      }
    }
  }
  if (second) {
    // the other guess: a Float for each bare register that met no Integer
    bool any = false;
    for (std::uint32_t r : bare) {
      if (met_int.count(r) != 0 || !flt_inline()) continue;
      cand[r] = kTyFlt;
      any = true;
    }
    if (!any) return 0;
    for (auto it = bare.begin(); it != bare.end();) it = cand[*it] == kTyFlt ? bare.erase(it) : std::next(it);
  }
  // a loop's guarded kinds must survive its back edge in the fast copy
  for (bool changed = loop; changed && !cand.empty();) {
    changed = false;
    gain_of(cand);
    for (auto it = cand.begin(); it != cand.end();) {
      if (fact(tf[fidx(p)], it->first) != it->second) {
        it = cand.erase(it);
        changed = true;
      } else {
        ++it;
      }
    }
  }
  if (cand.empty()) return 0;
  auto stable = [&](const RegFacts &m) {
    for (const auto &g : m) {
      if (fact(tf[fidx(p)], g.first) != g.second) return false;
    }
    return true;
  };
  // each guarded register takes out a test (in a region two for a bare guess, which a wrong guess pays for each time)
  int gain = gain_of(cand);
  for (auto it = cand.begin(); it != cand.end();) {
    RegFacts less = cand;
    less.erase(it->first);
    const int g = less.empty() ? 0 : gain_of(less);
    const int need = !loop && bare.count(it->first) != 0 ? 2 : 1;
    if (gain - g < need && (!loop || less.empty() || stable(less))) {
      cand = std::move(less);
      it = cand.begin();
      gain = g;
    } else {
      ++it;
    }
  }
  if (cand.empty()) return 0;
  gain = gain_of(cand);
  if (loop && !stable(cand)) return 0;
  // every register a region's fast copy reads is proved a number there (a conditional jump may read the comparison's result
  // right before it; a loop's copies read what ver_loops' do)
  for (std::size_t k = p; !loop && k <= e; ++k) {
    const mrb::Insn &in = insns[k];
    for (std::uint32_t r : ver_reads(in)) {
      if (cond_jump(in.op) && k > p && comparison_op(insns[k - 1].op) && insns[k - 1].args.at(0) == r) continue;
      if (ty_num(fact(tf[fidx(k)], r))) continue;
      if (loop || k <= p + 1) return 0;
      e = k - 1;
      return -1;
    }
  }
  if (gain < (loop ? 2 : static_cast<int>(cand.size()) + 1)) return 0;
  if (vp.copied + 2 * copy.size() > 2 * vp.n0 + 64) return 0;
  // the slow copy, where the fast one's exits go, with the facts that hold there
  const std::vector<mrb::Insn> slow = make_copy(copy.back().pc + copy.back().len + 1, true);
  if (!ok) return 0;
  const std::size_t s0 = c0 + copy.size();
  for (std::size_t k = p; k <= e; ++k) {
    if (!ver_math(insns[k].op)) continue;
    bool both = true;
    for (std::uint32_t r : ver_operands(insns[k])) both = both && fact(tf[fidx(k)], r) == kTySmall;
    if (both) {
      out.exit_to[cidx(k)] = slow[k + 1 - p].pc;
      out.exit_pcs.insert(slow[k + 1 - p].pc);
      RegFacts fs = tf[fidx(k)];
      seed_extras(fs, tf_raw[fidx(k)]);
      fs[insns[k].args.at(0)] = kTyInt;
      if (insns[k].op == mrb::OP_ADDILV || insns[k].op == mrb::OP_SUBILV) fs.erase(insns[k].args.at(1));
      vf.seeds[s0 + (k + 1 - p)] = std::move(fs);
    } else {
      vf.exits.erase(cidx(k));
    }
  }
  out.exit_pcs.insert(copy.front().pc);  // the guard's jump lands there: no straight-line state is assumed
  out.facts = vf;
  VerLoop l{p, c0, std::vector<std::pair<std::uint32_t, int>>(cand.begin(), cand.end())};
  l.region = !loop;
  out.loops.push_back(l);
  if (copy_alone) insns.insert(insns.end(), copy.begin(), copy.end());
  else insns = std::move(trial);
  insns.insert(insns.end(), slow.begin(), slow.end());
  vp.copied += copy.size() + slow.size();
  return 1;
}

// Plans the versioned regions of a function, and the second guesses of its loops, and appends their copies to insns, after
// the versioned loops' (see above).
VerLoops ver_regions(const Shared &sh, const mrb::Irep &irep, std::vector<mrb::Insn> &insns, VerLoops out) {
  if (!g_ver_regions || !word_layout() || !irep.catches.empty() || insns.empty()) return out;
  auto target_of = [](const mrb::Insn &in) {
    return jump_target(in, s16(in.op == mrb::OP_JMP || in.op == mrb::OP_JMPUW ? in.args.at(0) : in.args.at(1)));
  };
  VerPlan vp(irep);
  while (vp.n0 < insns.size() && insns[vp.n0].pc < irep.iseq.size()) ++vp.n0;
  const std::size_t n0 = vp.n0;
  if (n0 < 3 || n0 > 4000 || !ends_op(insns[n0 - 1].op)) return out;
  vp.no_complex = ver_no_complex(sh);
  vp.pseed = sh.spec.seed_irep == &irep ? &sh.spec.seed : nullptr;
  auto fact = [](const RegFacts &f, std::uint32_t r) {
    const auto it = f.find(r);
    return it == f.end() ? static_cast<int>(kTyNone) : it->second;
  };
  // the loops' headers: the targets of backward jumps, and the versioned loops'
  std::set<std::size_t> heads;
  for (std::size_t i = 0; i < n0; ++i) {
    if (is_jump_op(insns[i].op) && target_of(insns[i]) <= insns[i].pc) heads.insert(target_of(insns[i]));
  }
  bool have_gen = false;
  auto need_gen = [&] {
    if (!have_gen) vp.gen = type_facts(irep, insns, vp.no_complex, &out.facts, vp.pseed, nullptr, nullptr, &vp.gen_raw);
    have_gen = true;
  };
  // the second guess of the loops of ver_loops' shape (its first guess is ver_loops')
  for (std::size_t b = 0; b < n0 && vp.tried < 64; ++b) {
    const mrb::Insn &bk = insns[b];
    if (bk.op != mrb::OP_JMP) continue;
    const std::size_t hpc = target_of(bk);
    std::size_t h = b;
    while (h > 0 && insns[h].pc > hpc) --h;
    if (insns[h].pc != hpc || h == 0 || hpc >= bk.pc || b - h + 1 > 48) continue;
    bool last = true;
    for (std::size_t k = b + 1; k < n0; ++k) {
      if ((insns[k].op == mrb::OP_JMP || insns[k].op == mrb::OP_JMPUW) && target_of(insns[k]) == hpc) last = false;
    }
    const mrb::Insn &prev = insns[h - 1];
    if (!last || is_jump_op(prev.op) || ends_op(prev.op) || prev.op == mrb::OP_ENTER || ext_prefix(prev) ||
        prev.op == mrb::OP_ERR)
      continue;
    bool ok = true;
    for (std::size_t k = h; ok && k <= b; ++k) {
      const mrb::Insn &in = insns[k];
      if (!ver_op(in.op) || in.ext != 0) ok = false;
      if (ok && is_jump_op(in.op) && target_of(in) > hpc && target_of(in) <= in.pc) ok = false;
    }
    if (!ok) continue;
    need_gen();
    std::size_t e = b;
    ver_version(vp, insns, out, h, e, true, true, {});
  }
  // the instructions of the versioned loops (a region there would run when the loop's guard failed)
  std::vector<bool> in_loop(n0, false);
  for (const VerLoop &l : out.loops) {
    heads.insert(insns[l.head].pc);
    for (std::size_t k = l.head; k < n0 && (k == l.head || heads.count(insns[k].pc) == 0); ++k) {
      in_loop[k] = true;
      if (insns[k].op == mrb::OP_JMP && target_of(insns[k]) == insns[l.head].pc) break;
    }
  }
  // the regions
  std::size_t taken_end = 0;
  for (std::size_t p = 1; p < n0 && vp.tried < 64; ++p) {
    const mrb::Insn &prev = insns[p - 1];
    const mrb::Insn &first = insns[p];
    if (p <= taken_end || in_loop[p] || !ver_op(first.op) || first.ext != 0 || is_jump_op(first.op) ||
        heads.count(first.pc) != 0)
      continue;
    if ((ver_op(prev.op) && !cond_jump(prev.op)) || prev.op == mrb::OP_JMP || prev.op == mrb::OP_JMPUW ||
        ends_op(prev.op) || ext_prefix(prev) || prev.op == mrb::OP_ERR)
      continue;
    std::size_t e = p;
    while (e + 1 < n0 && e + 1 - p < 48 && ver_op(insns[e + 1].op) && insns[e + 1].ext == 0 &&
           heads.count(insns[e + 1].pc) == 0 && !in_loop[e + 1])
      ++e;
    // (a run whose last result the next instruction takes unboxed, a SETUPVAR of a Float upvar, a SETIV, a SETIDX or a
    // RETURN, ends before it: the copy's exit would box what those store as a double)
    auto takes_unboxed = [](int op) {
      return op == mrb::OP_SETUPVAR || op == mrb::OP_SETIV || op == mrb::OP_SETIDX || op == mrb::OP_RETURN ||
             op == mrb::OP_RETURN_BLK;
    };
    auto stored = [](const mrb::Insn &in) { return in.args.at(0) + (in.op == mrb::OP_SETIDX ? 2u : 0u); };
    while (e > p && e + 1 < n0 && takes_unboxed(insns[e + 1].op) && ver_math(insns[e].op) &&
           stored(insns[e + 1]) == insns[e].args.at(0))
      --e;
    need_gen();
    // a cheap bound first: two operand tests at least that a fact does not take out already
    auto open_tests = [&](std::size_t to) {
      int n = 0;
      for (std::size_t k = p; k <= to; ++k) {
        for (std::uint32_t r : ver_operands(insns[k])) {
          const int g = fact(vp.gen[k], r);
          if (g != kTySmall && g != kTyFlt) ++n;
        }
      }
      return n;
    };
    const RegFacts hint = ver_type_test(irep, insns, p);
    // (a test the facts decide already: the branch is not taken, or there is nothing to guard)
    bool decided = false;
    for (const auto &h : hint) {
      const int g = fact(vp.gen[p], h.first);
      decided = decided || (g != kTyNone && (g == kTyFlt) != (h.second == kTyFlt));
    }
    if (decided) continue;
    int got = -1;
    while (got == -1 && e > p && open_tests(e) >= 2 && vp.tried < 64) got = ver_version(vp, insns, out, p, e, false, false, hint);
    if (got == 1) taken_end = e;
  }
  return out;
}

// Floats returned unboxed (docs/notes/mrbbc-pathb.md, "Floats across calls"): a method body that may return a Float an
// operator left in a double. Its RETURN of R[r] comes right after the + - * or / that writes R[r] (a temporary), or returns
// a local that such an operator's result is moved into, with no jump landing on the RETURN; the body has no catch table,
// gives no instance it owns (esc's producer) and no values (multi_ret). The function takes the caller's request on entry
// (mrbbc_fret_take, in root_frame). Asked, such a RETURN whose operand is unboxed gives the double to the runtime
// (mrbbc_fret_give) and not a box; else it boxes as before. A call whose value a Float operator reads (lower_irep's
// fret_site) asks in the branch that calls the body's function (emit_method_branches, mrbbc_fret_ask), and after the call
// takes the double when one was given (mrbbc_fret_got, mrbbc_fret_val), so its reader works on it. Any other path of the
// call (a method defined later, method_missing, send, a native method) asks nothing and gives a value as before.
bool flt_ret_wide(Shared &sh, const mrb::Irep &body, const std::vector<mrb::Insn> &insns, const std::set<std::size_t> &landing);
bool flt_ret_catches_ok(const mrb::Irep &body);
std::size_t flt_ret_region(const mrb::Irep &body, const std::vector<mrb::Insn> &insns);
bool flt_ret(Shared &sh, const mrb::Irep &body) {
  auto it = sh.flt_ret.find(&body);
  if (it != sh.flt_ret.end()) return it->second;
  sh.flt_ret[&body] = false;  // (while it is decided: a body that returns its own call's value, flt_ret_wide)
  bool ok = flt_inline() && flt_ret_catches_ok(body) && sh.pruned.count(&body) == 0 && multi_ret(sh, body) == 0;
  const auto e = sh.esc.find(&body);
  if (e != sh.esc.end() && e->second.producer) ok = false;
  bool any = false;
  if (ok) {
    const std::vector<mrb::Insn> &insns = decode_lowered(body);
    const std::set<std::size_t> landing = landing_pcs(body, insns);
    auto arith = [](const mrb::Insn &m) { return arith_op(m.op); };
    std::set<std::uint32_t> locals;  // the locals an operator's result is moved into right after it
    for (std::size_t i = 1; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      if (in.op == mrb::OP_MOVE && arith(insns[i - 1]) && insns[i - 1].args.at(0) == in.args.at(1) &&
          in.args.at(0) >= 1 && in.args.at(0) < body.nlocals)
        locals.insert(in.args.at(0));
    }
    for (std::size_t i = 1; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      if (in.op != mrb::OP_RETURN || landing.count(in.pc) != 0) continue;
      const std::uint32_t r = in.args.at(0);
      if (locals.count(r) != 0) any = true;
      if (!arith(insns[i - 1]) || insns[i - 1].args.at(0) != r || r < body.nlocals) continue;
      // (not a sum of Strings or Arrays: the last write of its left operand before it makes no such value)
      bool other = false;
      for (std::size_t k = i - 1; k-- > 0;) {
        const mrb::Insn &w = insns[k];
        if (ext_prefix(w) || !reg_in(reg_use(w).def, r)) continue;
        other = w.op == mrb::OP_STRING || w.op == mrb::OP_STRCAT || w.op == mrb::OP_ARRAY || w.op == mrb::OP_ARRAY2 ||
                w.op == mrb::OP_HASH || w.op == mrb::OP_LOADSYM;
        break;
      }
      if (!other) any = true;
    }
    if (!body.catches.empty()) any = false;  // (only flt_ret_wide's returns, outside the protected regions)
    if (!any) any = flt_ret_wide(sh, body, insns, landing);
    if (!any) any = flt_ret_region(body, insns) != SIZE_MAX;  // (a Float returned from a protected region)
  }
  sh.flt_ret[&body] = ok && any;
  return ok && any;
}

// Wider Float returns (docs/notes/mrbbc-pathb.md, "Wider Float returns"): a body with a catch table may give a Float from a
// RETURN outside every protected region (such a RETURN is in the method's own function, which took the request; a region's
// function has none), when every handler is a rescue (an ensure clause's returns are held through retpend).
bool flt_ret_catches_ok(const mrb::Irep &body) {
  for (const mrb::Catch &h : body.catches) {
    if (h.type != 0) return false;  // (MRB_CATCH_RESCUE)
  }
  return true;
}

// Float locals of a function with a rescue (docs/notes/mrbbc-pathb.md, "Floats across rescues and in blocks' upvars"): a
// function whose
// catch table is one rescue (no ensure), lowered as one protected region (shape: lower_irep's single rescue, whose handler
// is in the function's own code). The region is a function of its own, which mrbbc_protect runs and a raise leaves by a
// long jump, so each function keeps its own pair of each local (lower_irep's flt_ctx_pairs): the code around the protect
// call boxes its locals before it, the region boxes its own at each of its exits (finish_region), and a local is taken only
// when it is dead where the handler starts (unbox_local), so the double a raise loses is never read.
std::map<const Ctx *, std::map<std::uint32_t, Unboxed>> flt_catch_pairs(Ctx &oc, const std::vector<Region *> &regions,
                                                                         const std::map<std::uint32_t, Unboxed> &own) {
  std::map<const Ctx *, std::map<std::uint32_t, Unboxed>> out;
  out[&oc] = own;
  for (Region *r : regions) {
    Ctx &rc = *r->ctx;
    std::string pairs;
    for (const auto &e : own) {
      const Unboxed u{rc.fresh(), rc.fresh()};
      pairs += "  (let " + u.d + " double (i2f double (const " + wty() + " 0)))\n";
      pairs += "  (let " + u.flag + " bool (const bool 0))\n";
      out[&rc][e.first] = u;
    }
    const std::string prologue = rc.body.str();
    rc.body.str(std::string());
    rc.body << pairs << prologue;
  }
  return out;
}

// A Float returned from a protected region (`def f(a, b) = a / b rescue 0.0`): the body's one rescue covers code whose last
// instruction is a + - * / of a temporary R (or a MOVE of a local into it, which gives the local's double), and the code right after the region is RETURN R or a JMP to one. The index of
// that operator, or SIZE_MAX. lower_irep (in flt_catch_mode) has the region take the request again (the function took it
// on entry and posts it again right before the protect call), and the region's end gives the operator's unboxed result.
std::size_t flt_ret_region(const mrb::Irep &body, const std::vector<mrb::Insn> &insns) {
  if (body.catches.size() != 1 || body.catches[0].type != 0) return SIZE_MAX;
  const mrb::Catch &h = body.catches[0];
  for (std::size_t i = 0; i + 1 < insns.size(); ++i) {
    const mrb::Insn &in = insns[i];
    if (in.pc + in.len != h.end || in.pc < h.begin) continue;
    const bool local = in.op == mrb::OP_MOVE && in.args.at(1) >= 1 && in.args.at(1) < body.nlocals;  // (an unboxed local's)
    if (in.op != mrb::OP_ADD && in.op != mrb::OP_SUB && in.op != mrb::OP_MUL && in.op != mrb::OP_DIV && !local) return SIZE_MAX;
    const std::uint32_t r = in.args.at(0);
    if (r < body.nlocals) return SIZE_MAX;
    const mrb::Insn *nx = &insns[i + 1];
    if (nx->op == mrb::OP_JMP) {
      const std::size_t t = jump_target(*nx, s16(nx->args.at(0)));
      nx = nullptr;
      for (const mrb::Insn &m : insns) {
        if (m.pc == t) nx = &m;
      }
    }
    return nx != nullptr && nx->op == mrb::OP_RETURN && nx->args.at(0) == r ? i : SIZE_MAX;
  }
  return SIZE_MAX;
}

// The region's own request (flt_ret_region): taken first thing in the region's function
std::string flt_region_take(Ctx &rc) {
  const std::string f = rc.fresh();
  const std::string prologue = rc.body.str();
  rc.body.str(std::string());
  rc.body << "  (let " << f << " long (call long &\"mrbbc_fret_take\"))\n" << prologue;
  return f;
}

// and posted again right before the protect call when the function was asked
void flt_region_ask(Ctx &c, const std::string &fret) {
  const std::string asked = c.fresh();
  c.line("(let " + asked + " bool (ne long " + fret + " (const long 0)))");
  c.line("(if " + asked + " (then (eval (call void &\"mrbbc_fret_ask\"))))");
}

bool flt_catch_mode(const mrb::Irep &irep, Kind kind, bool shape) {
  return flt_inline() && !irep.catches.empty() && kind != Kind::Class && shape && flt_ret_catches_ok(irep);
}

// The reads and writes of the rescue opcodes, for the liveness of flt_catch_mode: EXCEPT writes R[a], RESCUE reads R[a] and
// R[b] and writes R[b], RAISEIF reads R[a] (a raise leaves the function's code).
template <class D, class U>
bool flt_catch_use(const mrb::Insn &in, D def, U use) {
  if (in.op == mrb::OP_EXCEPT) {
    def(in.args.at(0));
  } else if (in.op == mrb::OP_RESCUE) {
    def(in.args.at(1));
    use(in.args.at(0));
    use(in.args.at(1));
  } else if (in.op == mrb::OP_RAISEIF) {
    use(in.args.at(0));
  } else {
    return false;
  }
  return true;
}

// The returns flt_ret's first pass does not take: a RETURN of R (a temporary) that a jump lands on, whose fallthrough or a
// JMP to it comes right after a + - * / of R (lower_irep folds such a jump into the return, fret_jump); a RETURN right
// after a blockless call of R to a name some body of which may give its Float (a body that returns another's value: the
// call asks, and the return gives what it got); a RETURN of a local that such a call's value is moved into; and, in a body
// with a catch table (flt_ret_catches_ok), those and flt_ret's own outside every protected region.
bool flt_ret_wide(Shared &sh, const mrb::Irep &body, const std::vector<mrb::Insn> &insns, const std::set<std::size_t> &landing) {
  auto arith = [](const mrb::Insn &m) { return arith_op(m.op); };
  auto fcall = [&](const mrb::Insn &m) {
    if (m.op != mrb::OP_SEND && m.op != mrb::OP_SSEND && m.op != mrb::OP_SEND0 && m.op != mrb::OP_SSEND0) return false;
    if (m.args.at(1) >= body.syms.size()) return false;
    const auto named = sh.methods_named.find(sym_at(body, m.args.at(1), m.pc));
    if (named == sh.methods_named.end() || named->first == "initialize") return false;
    for (int k : named->second) {
      if (fret_target(sh, k)) return true;
    }
    return false;
  };
  auto protected_pc = [&](std::size_t pc) {
    for (const mrb::Catch &h : body.catches) {
      if (pc >= h.begin && pc < h.end) return true;
    }
    return false;
  };
  // R's value at insns[q] is an operator's or such a call's (q is the instruction before the return or the jump)
  auto gives = [&](std::size_t q, std::uint32_t R) {
    const mrb::Insn &m = insns[q];
    if (ext_prefix(m) || m.args.empty() || m.args.at(0) != R || protected_pc(m.pc)) return false;
    if (fcall(m)) return true;
    if (!arith(m)) return false;
    // (not a sum of Strings or Arrays, as flt_ret's: the last write of its left operand before it makes no such value)
    for (std::size_t k = q; k-- > 0;) {
      const mrb::Insn &w = insns[k];
      if (ext_prefix(w) || !reg_in(reg_use(w).def, R)) continue;
      return !(w.op == mrb::OP_STRING || w.op == mrb::OP_STRCAT || w.op == mrb::OP_ARRAY || w.op == mrb::OP_ARRAY2 ||
               w.op == mrb::OP_HASH || w.op == mrb::OP_LOADSYM);
    }
    return true;
  };
  std::map<std::size_t, std::size_t> at;
  for (std::size_t i = 0; i < insns.size(); ++i) at[insns[i].pc] = i;
  std::set<std::uint32_t> locals;  // the locals an operator's result or such a call's is moved into right after it
  for (std::size_t i = 1; i < insns.size(); ++i) {
    const mrb::Insn &in = insns[i];
    if (in.op == mrb::OP_MOVE && in.args.at(0) >= 1 && in.args.at(0) < body.nlocals && landing.count(in.pc) == 0 &&
        gives(i - 1, in.args.at(1)))
      locals.insert(in.args.at(0));
  }
  for (std::size_t i = 1; i < insns.size(); ++i) {
    const mrb::Insn &in = insns[i];
    if (in.op != mrb::OP_RETURN || protected_pc(in.pc)) continue;
    const std::uint32_t r = in.args.at(0);
    if (r < body.nlocals) {
      if (body.catches.empty() && locals.count(r) != 0) return true;
      continue;
    }
    if (gives(i - 1, r) && (landing.count(in.pc) == 0 || body.catches.empty())) return true;
    if (!body.catches.empty() || landing.count(in.pc) == 0) continue;
    for (std::size_t j = 1; j < insns.size(); ++j) {
      const mrb::Insn &m = insns[j];
      if (m.op == mrb::OP_JMP && jump_target(m, s16(m.args.at(0))) == in.pc && gives(j - 1, r)) return true;
    }
  }
  return false;
}

// Rest parameters that do not escape (docs/notes/mrbbc-pathb.md, "Rest parameters that do not escape"; the JIT's varargs
// in miura1729's survey). A method's `*a` is an Array made at every call (mrbbc_bind). When the body only indexes it, asks
// its size, or passes it on in a splat call, the Array is not needed: the bind leaves R(rest) as the Integer count, and the
// elements (up to kVrestMax) are copied into extra registers of the frame (ext + 1 ..; ext and the register after the
// elements are the scratch of a forwarding call's vector). Any other read of R(rest) makes the Array first
// (mrbbc_vrest_force), which then stays in R(rest): from the bind on, R(rest) holds the count or the Array, and the uses
// below read either. The plan is all or nothing per method; nothing about the callers changes, so a redefined method, send,
// method_missing and define_method see the same calls as before.
constexpr unsigned kVrestMax = 8;  // the runtime's MRBBC_VREST_MAX

struct VrestPlan {
  bool on = false;
  unsigned reg = 0;    // R(rest)
  unsigned ext = 0;    // the first extra register (set by lower_irep)
  std::set<std::size_t> force;                   // pcs whose instruction reads R(rest) as an Array: made before it
  std::set<std::size_t> getidx;                  // GETIDX of a copy of R(rest), or GETIDX0 of R(rest)
  std::map<std::size_t, long> send0;             // SEND0 of a copy of R(rest): size/length 0, empty? 1, first 2, last 3
  std::set<std::size_t> arycat;                  // `LOADNIL x; MOVE x+1 R(rest); ARYCAT x` of a forwarding splat
  std::map<std::size_t, unsigned> splat_send;    // the call of that splat (pc -> x)
  std::map<std::size_t, bool> iter;              // the SENDB of an iter_inline loop over a copy (vrest_iter_site) -> value read
  std::map<std::size_t, std::map<unsigned, unsigned>> pass;  // a call passing a copy whole (vrest_pass_site): pc -> pos -> reg
};

// The calls that may see a method's locals by name: such a method keeps its Array.
bool vrest_reflective(const std::string &name) {
  static const std::set<std::string> names = {"binding", "eval", "local_variables", "local_variable_get",
                                              "local_variable_set", "local_variable_defined?", "instance_eval",
                                              "instance_exec", "class_eval", "module_eval"};
  return names.count(name) != 0;
}

// Whether irep, or a block below it (nested), may read or write register r of the method, or names a reflective call.
bool vrest_tree_clean(const mrb::Irep &irep, unsigned r, bool nested) {
  for (const mrb::Insn &in : decode_lowered(irep)) {
    // a block's upvar of the register (at any level, to be safe), or a zsuper in a block (ARGARY reads the parameters)
    if (nested && (in.op == mrb::OP_GETUPVAR || in.op == mrb::OP_SETUPVAR) && in.args.at(1) == r) return false;
    if (nested && in.op == mrb::OP_ARGARY) return false;
    if (is_send(in.op) && vrest_reflective(sym_at(irep, in.args.at(1), in.pc))) return false;
  }
  for (const mrb::Irep &child : irep.reps) {
    if (!vrest_tree_clean(child, r, true)) return false;
  }
  return true;
}

// Whether the instruction may write register r (more than reg_use's subset: every opcode with a destination writes its first
// operand).
bool vrest_writes(const mrb::Insn &in, unsigned r) {
  if (in.args.empty() || ext_prefix(in)) return false;
  const auto &x = in.args;
  switch (in.op) {
    case mrb::OP_ENTER: case mrb::OP_JMP: case mrb::OP_JMPUW: case mrb::OP_JMPIF: case mrb::OP_JMPNOT: case mrb::OP_JMPNIL:
    case mrb::OP_SETGV: case mrb::OP_SETSV: case mrb::OP_SETIV: case mrb::OP_SETCV: case mrb::OP_SETCONST:
    case mrb::OP_SETMCNST: case mrb::OP_SETUPVAR: case mrb::OP_RETURN: case mrb::OP_RETURN_BLK: case mrb::OP_BREAK:
    case mrb::OP_ARYPUSH: case mrb::OP_SETIDX: case mrb::OP_ASET:
      return false;
    case mrb::OP_APOST: return r >= x[0] && r <= x[0] + x[2];
    case mrb::OP_ARGARY: return r == x[0] || r == x[0] + 1;
    default: return x[0] == r;
  }
}

// Whether the instruction reads register r (reg_use, with the keyword and block opcodes of a method, which read only the
// keyword hash and the block).
bool vrest_reads(const mrb::Insn &in, unsigned r) {
  if (ext_prefix(in)) return false;
  switch (in.op) {
    case mrb::OP_ENTER: case mrb::OP_KEY_P: case mrb::OP_KARG: case mrb::OP_KEYEND: case mrb::OP_BLKPUSH: case mrb::OP_NOP:
      return false;
    default: break;
  }
  const RegUse u = reg_use(in);
  return u.all || std::find(u.use.begin(), u.use.end(), r) != u.use.end();
}

// Rest parameters walked by a block builtin (docs/notes/mrbbc-pathb.md, "Rest parameters walked by a block builtin"):
// insns[idx] is a MOVE d R(rest) of a temporary d, and d is the receiver of an iter_inline site of an Array's builtin (each,
// map, select, reject, inject, sum, count, any?, all?, each_with_index, each_with_object) a few quiet instructions later (its
// arguments and its BLOCK). The loop walks the extra registers (mrbbc_it_vbegin, mrbbc_it_vstep): the block cannot reach
// R(rest) (vrest_tree_clean), so nothing changes them under it. The value of each and each_with_index is the receiver: when
// a later instruction may read it, the Array is made there (mrbbc_vrest_make, which R(rest) keeps from then on).
bool vrest_iter_site(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t idx, Kind kind,
                     const std::set<std::size_t> &targets, const std::function<bool(const mrb::Insn &, unsigned)> &quiet,
                     VrestPlan &v, std::set<std::size_t> &claimed) {
  const unsigned d = insns[idx].args.at(0);
  const std::map<std::size_t, IterSite> sites = iter_inline_sites(sh, irep, insns, kind);
  for (std::size_t j = idx + 1; j < insns.size() && j <= idx + 6; ++j) {
    const mrb::Insn &m = insns[j];
    if (m.op == mrb::OP_SENDB && m.args.at(0) == d && targets.count(m.pc) == 0) {
      const auto s = sites.find(m.pc);
      if (s == sites.end()) return false;
      const int k = s->second.kind;
      if (k != kItEach && k != kItMap && k != kItSelect && k != kItReject && k != kItInject && k != kItInjectInit &&
          k != kItSum && k != kItCount && k != kItAny && k != kItAll && k != kItEachWithIndex && k != kItEachWithObject)
        return false;
      // whether the call's value may be read: a straight path from it reads d before it writes it, or leaves through a jump
      bool read = false;
      if (k == kItEach || k == kItEachWithIndex) {
        read = true;
        for (std::size_t q = j + 1; q < insns.size(); ++q) {
          const mrb::Insn &w = insns[q];
          if (ext_prefix(w)) continue;
          const RegUse u = reg_use(w);
          if (u.all || std::find(u.use.begin(), u.use.end(), d) != u.use.end() || is_jump_op(w.op)) break;
          if (w.op == mrb::OP_RETNIL || w.op == mrb::OP_RETSELF || w.op == mrb::OP_RETTRUE || w.op == mrb::OP_RETFALSE ||
              w.op == mrb::OP_RETURN || vrest_writes(w, d) || std::find(u.def.begin(), u.def.end(), d) != u.def.end()) {
            read = false;
            break;
          }
        }
      }
      v.iter[m.pc] = read;
      claimed.insert(j);
      return true;
    }
    if (m.op != mrb::OP_BLOCK && !quiet(m, d)) return false;
    if (m.op == mrb::OP_BLOCK && (targets.count(m.pc) != 0 || m.args.at(0) == d)) return false;
  }
  return false;
}

// the site s at pc, with the extra registers of the rest parameter it walks (vrest_iter_site)
IterSite vrest_iter(const Ctx &c, const VrestPlan &v, const IterSite &s, std::size_t pc) {
  IterSite out = s;
  const auto it = v.iter.find(pc);
  if (!v.on || it == v.iter.end()) return out;
  out.vext = c.reg(v.ext);
  out.vrest = c.reg(v.reg);
  out.vval = it->second;
  return out;
}

// The sites as iter_stack_frame sees them: a map, select or reject of a rest parameter's copy (vrest_iter_site) keeps its block
// no longer than the call, as each does. Its receiver is the count or the rest's Array, never a Lazy, so the other path is
// Array#map, which yields during the call.
std::map<std::size_t, IterSite> vrest_stack_sites(const std::map<std::size_t, IterSite> &sites, const VrestPlan &v) {
  std::map<std::size_t, IterSite> out = sites;
  for (auto &e : out) {
    if (v.on && v.iter.count(e.first) != 0) e.second.kind = kItEach;
  }
  return out;
}

const VargsBody *vargs_method(Shared &sh, int m);

// Rest parameters passed whole to a method that only indexes them (docs/notes/mrbbc-pathb.md, "Rest parameters passed to
// a method that indexes them"): insns[idx] is a MOVE d R(rest) of a temporary d, and d is argument pos of a blockless
// SEND or SSEND of 1 to 14 positional arguments and no keywords, a few quiet instructions later (no jump lands on them,
// they leave d alone and do not read R(rest)), where some method of the call's name takes pos as values (vargs_method).
// The call is then a site of vargs_sites's kind (vrest_pass_sites): its asked branches hand the callee the extra
// registers (mrbbc_vrest_ask), and every other path makes the Array (mrbbc_vrest_make).
bool vrest_pass_site(Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t idx,
                     const std::set<std::size_t> &targets, const std::function<bool(const mrb::Insn &, unsigned)> &quiet,
                     VrestPlan &v) {
  const unsigned d = insns[idx].args.at(0);
  for (std::size_t j = idx + 1; j < insns.size() && j <= idx + 17; ++j) {
    const mrb::Insn &m = insns[j];
    if (targets.count(m.pc) != 0) return false;
    if ((m.op == mrb::OP_SEND || m.op == mrb::OP_SSEND) && m.args.size() >= 3 && !ext_prefix(m)) {
      const unsigned a = m.args[0], n = m.args[2] & 0x0f, k = m.args[2] >> 4;
      if (k != 0 || n == 0 || n > 14 || d <= a || d > a + n) return false;
      const auto named = sh.methods_named.find(sym_at(irep, m.args[1], m.pc));
      if (named == sh.methods_named.end()) return false;
      bool takes = false;
      for (int id : named->second) {
        const VargsBody *vb = vargs_method(sh, id);
        takes = takes || (vb != nullptr && vb->caps.count(d - a) != 0);
      }
      if (!takes) return false;
      v.pass[m.pc][d - a] = d;
      return true;
    }
    if (!quiet(m, d)) return false;
  }
  return false;
}

// The calls of a method whose rest parameter is passed on whole (vrest_pass_site), added to vsites: each passed copy is an
// argument the call's asked branches take as values; the methods asked are those that take every argument of the site.
void vrest_pass_sites(Shared &sh, const VrestPlan &v, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns,
                      VargsSites &vs) {
  if (!v.on || v.pass.empty()) return;
  for (std::size_t idx = 0; idx < insns.size(); ++idx) {
    const auto it = v.pass.find(insns[idx].pc);
    if (it == v.pass.end()) continue;
    const mrb::Insn &in = insns[idx];
    auto named = sh.methods_named.find(sym_at(irep, in.args.at(1), in.pc));
    if (named == sh.methods_named.end()) continue;
    auto at = vs.calls.find(idx);
    if (at == vs.calls.end()) {
      VargsCall call;
      call.recv = in.op == mrb::OP_SEND;
      for (int m : named->second) {
        if (vargs_method(sh, m) != nullptr) call.ids.insert(m);
      }
      at = vs.calls.emplace(idx, call).first;
    }
    for (const auto &pp : it->second) {
      VargsArg arg;
      arg.pos = pp.first;
      arg.reg = pp.second;
      arg.array_idx = SIZE_MAX;
      arg.vrest = static_cast<int>(v.reg);
      arg.vext = v.ext;
      at->second.args.push_back(arg);
      for (auto id = at->second.ids.begin(); id != at->second.ids.end();) {
        const VargsBody *vb = vargs_method(sh, *id);
        if (vb == nullptr || vb->caps.count(pp.first) == 0) id = at->second.ids.erase(id); else ++id;
      }
    }
  }
}

VrestPlan vrest_plan(Shared &sh, const mrb::Irep &irep, Kind kind, const Params &p) {
  VrestPlan v;
  if (kind != Kind::Method || p.rest == 0 || p.noblock || !irep.catches.empty()) return v;
  const unsigned R = static_cast<unsigned>(1 + p.req + p.opt);
  if (!vrest_tree_clean(irep, R, false)) return v;
  const std::vector<mrb::Insn> &insns = decode_lowered(irep);
  // the pcs a jump lands on (and the entries ENTER picks for the optional parameters): a pattern does not span one
  std::set<std::size_t> targets;
  for (std::size_t i = 0; i < insns.size(); ++i) {
    const mrb::Insn &in = insns[i];
    if (in.op == mrb::OP_JMP || in.op == mrb::OP_JMPUW) targets.insert(jump_target(in, s16(in.args.at(0))));
    if (cond_jump(in.op)) targets.insert(jump_target(in, s16(in.args.at(1))));
    if (i >= 1 && static_cast<long>(i) <= p.opt + 1) targets.insert(in.pc);
  }
  auto builtin = [&](const std::string &name) {
    return sh.defined.count(name) == 0 && sh.native_names.count(name) == 0 && (!sh.gems || sh.gems->tokens(name).empty());
  };
  auto has = [](const auto &regs, unsigned r) { return std::find(regs.begin(), regs.end(), r) != regs.end(); };
  // the instructions between a copy of R(rest) into d and its use: no jump lands on them, and they neither touch d nor read
  // R(rest)
  auto quiet = [&](const mrb::Insn &m, unsigned d) {
    if (targets.count(m.pc) != 0 || ext_prefix(m)) return false;
    const RegUse u = reg_use(m);
    return !u.all && !has(u.use, d) && !has(u.def, d) && !has(u.use, R) && !vrest_writes(m, d);
  };
  std::set<std::size_t> claimed;  // instruction indices a pattern lowers
  for (std::size_t idx = 0; idx < insns.size(); ++idx) {
    const mrb::Insn &in = insns[idx];
    if (in.op == mrb::OP_ENTER && in.pc == 0) continue;
    if (vrest_writes(in, R)) return VrestPlan();
    if (claimed.count(idx) != 0 || !vrest_reads(in, R)) continue;
    // `a[0]`: GETIDX0 of R(rest) into a temporary
    if (in.op == mrb::OP_GETIDX0 && in.args.at(1) == R && in.args.at(0) >= irep.nlocals) {
      v.getidx.insert(in.pc);
      continue;
    }
    if (in.op == mrb::OP_MOVE && in.args.at(1) == R && in.args.at(0) >= irep.nlocals) {
      const unsigned d = in.args.at(0);
      bool done = false;
      // `a.size`, `a.length`, `a.empty?`, `a.first`, `a.last` of the builtin
      if (idx + 1 < insns.size() && insns[idx + 1].op == mrb::OP_SEND0 && insns[idx + 1].args.at(0) == d &&
          targets.count(insns[idx + 1].pc) == 0) {
        static const std::map<std::string, long> codes = {{"size", 0}, {"length", 0}, {"empty?", 1}, {"first", 2}, {"last", 3},
                                                          {"sum", 4}};
        const std::string name = sym_at(irep, insns[idx + 1].args.at(1), insns[idx + 1].pc);
        const auto it = codes.find(name);
        if (it != codes.end() && builtin(name)) {
          v.send0[insns[idx + 1].pc] = it->second;
          claimed.insert(idx + 1);
          done = true;
        }
      }
      // `a[i]`: the index is set after the copy, then GETIDX of the copy
      for (std::size_t j = idx + 1; !done && j < insns.size() && j <= idx + 9; ++j) {
        const mrb::Insn &m = insns[j];
        if (m.op == mrb::OP_GETIDX && m.args.at(0) == d && j > idx + 1 && targets.count(m.pc) == 0) {
          v.getidx.insert(m.pc);
          claimed.insert(j);
          done = true;
        }
        if (done || !quiet(m, d)) break;
      }
      // `f(*a)`: LOADNIL x; MOVE x+1 R(rest); ARYCAT x; ...; a call of R[x-1] with the splat R[x]
      if (!done && d >= 2 && idx >= 1 && idx + 1 < insns.size() && insns[idx - 1].op == mrb::OP_LOADNIL &&
          insns[idx - 1].args.at(0) == d - 1 && insns[idx + 1].op == mrb::OP_ARYCAT && insns[idx + 1].args.at(0) == d - 1 &&
          targets.count(in.pc) == 0 && targets.count(insns[idx + 1].pc) == 0) {
        const unsigned x = d - 1;
        for (std::size_t j = idx + 2; j < insns.size() && j <= idx + 18; ++j) {
          const mrb::Insn &m = insns[j];
          if ((m.op == mrb::OP_SEND || m.op == mrb::OP_SENDB || m.op == mrb::OP_SSEND || m.op == mrb::OP_SSENDB) &&
              m.args.at(0) + 1 == x && (m.args.at(2) & 0x0fu) == 15 && targets.count(m.pc) == 0) {
            v.arycat.insert(insns[idx + 1].pc);
            v.splat_send[m.pc] = x;
            claimed.insert(idx + 1);
            claimed.insert(j);
            done = true;
            break;
          }
          if (!quiet(m, x)) break;
        }
      }
      if (!done) done = vrest_iter_site(sh, irep, insns, idx, kind, targets, quiet, v, claimed);
      if (!done) done = vrest_pass_site(sh, irep, insns, idx, targets, quiet, v);
      if (done) continue;
    }
    v.force.insert(in.pc);
  }
  // worth it only when some use keeps the count
  v.on = !v.getidx.empty() || !v.send0.empty() || !v.splat_send.empty() || !v.iter.empty() || !v.pass.empty();
  v.reg = R;
  return v;
}

// The lowering of a planned instruction (vrest_plan), before its own: true when this is all of it. A use that reads R(rest)
// as an Array makes it first; a forwarding call whose lowering read the splat register another way (failed) makes the
// splat's Array instead.
bool emit_vrest(Ctx &c, const VrestPlan &v, const mrb::Insn &in, bool failed) {
  const auto &x = in.args;
  const std::string ext = c.reg(v.ext);
  if (v.force.count(in.pc) != 0) {
    c.line("(eval (call void &\"mrbbc_vrest_force\" " + c.reg(v.reg) + " " + ext + "))");
    return false;
  }
  if (v.getidx.count(in.pc) != 0) {
    if (in.op == mrb::OP_GETIDX0) {
      c.line("(eval (call void &\"mrbbc_vrest_getidx0\" " + c.reg(x[0]) + " " + c.reg(v.reg) + " " + ext + "))");
    } else {
      c.line("(eval (call void &\"mrbbc_vrest_getidx\" " + c.reg(x[0]) + " " + c.reg(x[0]) + " " + c.reg(x[0] + 1) + " " +
             c.reg(v.reg) + " " + ext + "))");
    }
    return true;
  }
  if (const auto it = v.send0.find(in.pc); it != v.send0.end()) {
    c.line("(eval (call void &\"mrbbc_vrest_send0\" " + c.reg(x[0]) + " " + c.reg(x[0]) + " " + ext + " (const long " +
           num(it->second) + ")))");
    return true;
  }
  if (v.arycat.count(in.pc) != 0) {
    c.line("(eval (call void &\"mrbbc_vrest_arycat\" " + c.reg(x[0]) + " " + c.reg(x[0] + 1) + "))");
    return true;
  }
  if (const auto it = v.splat_send.find(in.pc); it != v.splat_send.end() && failed) {
    c.line("(eval (call void &\"mrbbc_vrest_force\" " + c.reg(it->second) + " " + ext + "))");
  }
  return false;
}

// Whether the lowering of a forwarding call (body text from its start) took the splat only through vrest_call_args: no other
// mention of R[x]'s IR name.
bool vrest_send_ok(const Ctx &c, const std::string &text, unsigned x) {
  if (!c.vrest_used) return false;
  const std::string name = c.reg(x);
  for (std::size_t at = text.find(name); at != std::string::npos; at = text.find(name, at + 1)) {
    const std::size_t end = at + name.size();
    if (end >= text.size() || text[end] < '0' || text[end] > '9') return false;
  }
  return true;
}

const VargsBody *vargs_method(Shared &sh, int m);

// Array arguments that do not escape, passed on (docs/notes/mrbbc-pathb.md, "Array arguments passed on and calls with a
// receiver"). insns[i] is a MOVE t j of a parameter j to a temporary t. It is a pass when, in straight-line code that no
// jump lands in, a SEND or SSEND of 1 to 14 positional arguments (no keywords) takes t as its argument at position pos,
// the instructions in between leave t alone (keep), and some method of the name takes pos as values (vargs_method).
// The pass is recorded in passes (the call's pc, pos -> j).
bool vargs_pass(Shared &sh, const mrb::Irep &body, const std::vector<mrb::Insn> &insns, std::size_t i, unsigned j,
                const std::set<std::size_t> &landing, const std::function<bool(const mrb::Insn &, unsigned)> &keep,
                std::map<std::size_t, std::map<unsigned, unsigned>> &passes) {
  const unsigned t = insns[i].args.at(0);
  for (std::size_t q = i + 1; q < insns.size() && q <= i + 17; ++q) {
    const mrb::Insn &m = insns[q];
    if (landing.count(m.pc) != 0) return false;
    if (ext_prefix(m)) continue;
    if ((m.op == mrb::OP_SEND || m.op == mrb::OP_SSEND) && m.args.size() >= 3) {
      const unsigned a = m.args[0], n = m.args[2] & 0x0f, k = m.args[2] >> 4;
      if (k == 0 && n >= 1 && n <= 14 && t > a && t <= a + n) {
        auto named = sh.methods_named.find(sym_at(body, m.args[1], m.pc));
        if (named == sh.methods_named.end()) return false;
        bool takes = false;
        for (int id : named->second) {
          const VargsBody *vb = vargs_method(sh, id);
          takes = takes || (vb != nullptr && vb->caps.count(t - a) != 0);
        }
        if (!takes) return false;
        passes[m.pc][t - a] = j;
        return true;
      }
    }
    if (!keep(m, t)) return false;
  }
  return false;
}

// The passes of vargs_body kept: a parameter passed on once, by a body that jumps only forward (the pass runs at most
// once, so the array a method that keeps it gets is made once), with no index of it after the pass (a method that is
// passed the array may change it). A parameter that fails is not fused at all.
void vargs_pass_check(const std::vector<mrb::Insn> &insns,
                      const std::map<std::size_t, VargsBody::Use> &uses, std::set<unsigned> &ok,
                      std::map<std::size_t, std::map<unsigned, unsigned>> &passes) {
  if (passes.empty()) return;
  bool back = false;
  for (const mrb::Insn &in : insns) {
    if (in.op == mrb::OP_JMP || in.op == mrb::OP_JMPUW) back = back || jump_target(in, s16(in.args.at(0))) <= in.pc;
    if (cond_jump(in.op)) back = back || jump_target(in, s16(in.args.at(1))) <= in.pc;
  }
  std::map<unsigned, std::size_t> site, count;
  for (const auto &e : passes) {
    for (const auto &pp : e.second) {
      site[pp.second] = e.first;
      ++count[pp.second];
    }
  }
  std::set<unsigned> bad;
  for (const auto &e : count) {
    if (back || e.second != 1 || ok.count(e.first) == 0) bad.insert(e.first);
  }
  for (const auto &u : uses) {
    auto at = site.find(u.second.param);
    if (at != site.end() && u.first > at->second) bad.insert(u.second.param);
  }
  for (unsigned j : bad) ok.erase(j);
  for (auto it = passes.begin(); it != passes.end();) {
    for (auto pp = it->second.begin(); pp != it->second.end();) {
      if (ok.count(pp->second) == 0) pp = it->second.erase(pp); else ++pp;
    }
    if (it->second.empty()) it = passes.erase(it); else ++it;
  }
}

// Array arguments that do not escape (docs/notes/mrbbc-pathb.md, "Array arguments read by index"). A required parameter
// j (at most the 14th) of a method body qualifies when the body reads it only as the receiver of an index:
//   - GETIDX0 d j, with d and d+1 not j;
//   - MOVE t j for a temporary t, then, in straight-line code that no jump lands in, GETIDX t (or GETIDX0 t t). The
//     instructions in between are loads, moves, operators and sends that neither read nor write t;
// and no instruction writes j (a reassignment), reads it otherwise (a store, a send, a return, zsuper's ARGARY, an opcode
// reg_use does not model) or a block sees it. The body has no catch table, no block, no keyword or post parameters, and
// no call of a name that reads locals (binding, eval, ...). A GETIDX's index is a constant when the instruction before it
// is a LOADI of t+1. The caps: a parameter's slot keeps max(k) + 1 items when every index is a constant k >= 0, else
// kVargsCap (mrbbc_vargs_aref reads them with the length).
const VargsBody &vargs_body(Shared &sh, const mrb::Irep &body) {
  VargsBody &vb = sh.vargs[&body];
  if (vb.done) return vb;
  vb.done = true;
  if (!body.catches.empty() || !body.reps.empty() || sh.pruned.count(&body) != 0) return vb;
  const std::vector<mrb::Insn> &insns = decode_lowered(body);
  if (insns.empty() || insns[0].op != mrb::OP_ENTER) return vb;
  const std::uint32_t aspec = insns[0].args.at(0);
  const unsigned req = (aspec >> 18) & 0x1f, post = (aspec >> 7) & 0x1f, key = (aspec >> 2) & 0x1f, kd = (aspec >> 1) & 1;
  if (post != 0 || key != 0 || kd != 0) return vb;
  static const std::set<std::string> reads_locals = {"binding", "local_variables", "eval", "instance_eval", "instance_exec",
                                                     "class_eval", "class_exec", "module_eval", "module_exec"};
  const std::set<std::size_t> landing = landing_pcs(body, insns);
  std::set<unsigned> ok;
  for (unsigned j = 1; j <= req && j <= 14 && j < body.nlocals; ++j) ok.insert(j);
  std::map<std::size_t, VargsBody::Use> uses;
  // a body the scan gives up on fuses nothing: the passes found so far go, as no slot is declared for them
  auto none = [&]() -> const VargsBody & {
    vb.passes.clear();
    return vb;
  };
  // between a MOVE t j and its GETIDX: an instruction that leaves t alone and does not jump
  auto passes = [&](const mrb::Insn &m, unsigned t) {
    switch (m.op) {
      case mrb::OP_MOVE: case mrb::OP_LOADI__1: case mrb::OP_LOADI_0: case mrb::OP_LOADI_1: case mrb::OP_LOADI_2:
      case mrb::OP_LOADI_3: case mrb::OP_LOADI_4: case mrb::OP_LOADI_5: case mrb::OP_LOADI_6: case mrb::OP_LOADI_7:
      case mrb::OP_LOADI8: case mrb::OP_LOADINEG: case mrb::OP_LOADI16: case mrb::OP_LOADI32: case mrb::OP_LOADSYM:
      case mrb::OP_LOADNIL: case mrb::OP_LOADTRUE: case mrb::OP_LOADFALSE: case mrb::OP_LOADSELF: case mrb::OP_LOADL:
      case mrb::OP_ADD: case mrb::OP_SUB: case mrb::OP_MUL: case mrb::OP_DIV: case mrb::OP_EQ: case mrb::OP_LT:
      case mrb::OP_LE: case mrb::OP_GT: case mrb::OP_GE: case mrb::OP_ADDI: case mrb::OP_SUBI: case mrb::OP_GETIDX:
      case mrb::OP_GETIDX0: case mrb::OP_SEND: case mrb::OP_SEND0: case mrb::OP_SSEND: case mrb::OP_SSEND0:
      case mrb::OP_ARRAY: case mrb::OP_ARRAY2:
        break;
      default:
        return false;
    }
    const RegUse u = reg_use(m);
    if (u.all || m.args.empty() || m.args[0] == t) return false;
    return std::find(u.use.begin(), u.use.end(), t) == u.use.end() && std::find(u.def.begin(), u.def.end(), t) == u.def.end();
  };
  for (std::size_t i = 1; i < insns.size() && !ok.empty(); ++i) {
    const mrb::Insn &in = insns[i];
    if (ext_prefix(in)) continue;
    if (is_send(in.op) && reads_locals.count(sym_at(body, in.args.at(1), in.pc)) != 0)
      return none();
    const RegUse u = reg_use(in);
    if (u.all) return none();
    // a write of j (the operand A of any instruction but a jump's offset)
    if (!in.args.empty() && in.op != mrb::OP_JMP && in.op != mrb::OP_JMPUW) ok.erase(in.args[0]);
    for (unsigned r : u.def) ok.erase(r);
    for (unsigned r : u.use) {
      if (ok.count(r) == 0) continue;
      if (in.op == mrb::OP_GETIDX0 && in.args.at(1) == r && in.args[0] != r && in.args[0] + 1 != r) {
        uses[in.pc] = {r, true, 0};
        continue;
      }
      bool found = false;
      const unsigned t = in.args[0];
      if (in.op == mrb::OP_MOVE && in.args.at(1) == r && t >= body.nlocals) {
        for (std::size_t k = i + 1; k < insns.size() && k <= i + 17; ++k) {
          const mrb::Insn &m = insns[k];
          if (landing.count(m.pc) != 0) break;
          if (ext_prefix(m)) continue;
          if ((m.op == mrb::OP_GETIDX && m.args[0] == t) ||
              (m.op == mrb::OP_GETIDX0 && m.args[0] == t && m.args.at(1) == t)) {
            VargsBody::Use use{r, m.op == mrb::OP_GETIDX0, 0};
            const mrb::Insn *ld = k > i + 1 ? &insns[k - 1] : nullptr;
            long long kv = 0;
            if (!use.konst && ld != nullptr && ld->args.size() >= 1 && ld->args[0] == t + 1 && loadi_value(*ld, kv)) {
              use.konst = true;
              use.k = kv;
            }
            uses[m.pc] = use;
            found = true;
            break;
          }
          if (!passes(m, t)) break;
        }
        // or passed on whole to a call whose methods take it as values (vargs_pass)
        if (!found) found = vargs_pass(sh, body, insns, i, r, landing, passes, vb.passes);
      }
      if (!found) ok.erase(r);
    }
  }
  vargs_pass_check(insns, uses, ok, vb.passes);
  for (unsigned j : ok) vb.caps[j] = 0;
  for (const auto &e : vb.passes) {
    for (const auto &pp : e.second) vb.caps[pp.second] = kVargsCap;
  }
  for (const auto &e : uses) {
    auto cap = vb.caps.find(e.second.param);
    if (cap == vb.caps.end()) continue;
    vb.uses[e.first] = e.second;
    const long long want = e.second.konst && e.second.k >= 0 ? e.second.k + 1 : static_cast<long long>(kVargsCap);
    cap->second = static_cast<unsigned>(std::min<long long>(std::max<long long>(cap->second, want), kVargsCap));
  }
  return vb;
}

// Lambdas reused in a loop (docs/notes/mrbbc-pathb.md, "Lambdas reused in a loop"). The LAMBDA sites of irep whose Proc
// a later run of the same site may take over: the site writes a local L, and every read of L is a MOVE t L to a temporary
// t that, in straight-line code no jump lands in, is the receiver of a blockless SEND of call, lambda?, arity or
// parameters (names the program does not define) with no keywords; the instructions in between leave t alone. The call
// writes t, so after it only L holds the Proc. No nested irep reads or sets L (an upvar), and irep calls no method that
// reads locals (binding, eval, ...). So when the site runs again, the Proc that its last run made is unreachable unless
// L still holds it, and L is the register the site overwrites: the site remakes that Proc in place (mrbbc_clo_recycle)
// instead of allocating one. A Proc stored, passed, compared, returned or asked for its object_id is read some other
// way, and its site allocates as before.
std::set<std::size_t> clo_reuse_sites(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns) {
  std::set<std::size_t> out;
  std::map<unsigned, std::vector<std::size_t>> sites;  // a local -> the LAMBDA sites that write it
  for (const mrb::Insn &in : insns) {
    if (in.op == mrb::OP_LAMBDA && in.args.at(0) >= 1 && in.args[0] < irep.nlocals) sites[in.args[0]].push_back(in.pc);
  }
  if (sites.empty()) return out;
  static const std::set<std::string> reads_locals = {"binding", "local_variables", "eval", "instance_eval", "instance_exec",
                                                     "class_eval", "class_exec", "module_eval", "module_exec"};
  static const std::set<std::string> queries = {"call", "lambda?", "arity", "parameters"};
  std::set<unsigned> bad;
  std::function<void(const mrb::Irep &)> upvars = [&](const mrb::Irep &ir) {
    for (const mrb::Irep &child : ir.reps) {
      for (const mrb::Insn &in : decode_lowered(child)) {
        if (in.op == mrb::OP_GETUPVAR || in.op == mrb::OP_SETUPVAR) bad.insert(in.args.at(1));
        if (in.op == mrb::OP_ARGARY)  // (a zsuper reads every parameter)
          for (unsigned r = 1; r < irep.nlocals; ++r) bad.insert(r);
      }
      upvars(child);
    }
  };
  upvars(irep);
  const std::set<std::size_t> landing = landing_pcs(irep, insns);
  // the receiver use of a MOVE t L at insns[i]
  auto query_at = [&](std::size_t i, unsigned t) {
    for (std::size_t k = i + 1; k < insns.size() && k <= i + 17; ++k) {
      const mrb::Insn &m = insns[k];
      if (landing.count(m.pc) != 0) return false;
      if (ext_prefix(m)) continue;
      if ((m.op == mrb::OP_SEND || m.op == mrb::OP_SEND0) && m.args.at(0) == t) {
        const std::string name = sym_at(irep, m.args.at(1), m.pc);
        const unsigned n = m.op == mrb::OP_SEND ? (m.args.at(2) & 0x0f) : 0, kw = m.op == mrb::OP_SEND ? (m.args.at(2) >> 4) : 0;
        return kw == 0 && n != 15 && queries.count(name) != 0 && sh.defined.count(name) == 0;
      }
      if (is_jump_op(m.op) || m.args.empty() || m.args[0] == t) return false;
      const RegUse u = reg_use(m);
      if (u.all || std::find(u.use.begin(), u.use.end(), t) != u.use.end() ||
          std::find(u.def.begin(), u.def.end(), t) != u.def.end())
        return false;
    }
    return false;
  };
  for (std::size_t i = 0; i < insns.size(); ++i) {
    const mrb::Insn &in = insns[i];
    if (ext_prefix(in)) continue;
    if (is_send(in.op) && in.args.size() >= 2 && reads_locals.count(sym_at(irep, in.args[1], in.pc)) != 0) return out;
    const RegUse u = reg_use(in);
    if (u.all) return out;
    for (unsigned r : u.use) {
      if (sites.count(r) == 0) continue;
      const bool query = in.op == mrb::OP_MOVE && in.args.at(1) == r && in.args[0] >= irep.nlocals && query_at(i, in.args[0]);
      if (!query) bad.insert(r);
    }
  }
  for (const auto &e : sites) {
    if (bad.count(e.first) == 0) out.insert(e.second.begin(), e.second.end());
  }
  return out;
}

// A method number whose function honors a request for array arguments as values: a body lowered as a method (not an
// accessor, a define_method or a run-time accessor body, or a pruned one) with qualifying parameters.
const VargsBody *vargs_method(Shared &sh, int m) {
  if (m < 0 || static_cast<std::size_t>(m) >= sh.methods.size() || sh.methods[m] == nullptr) return nullptr;
  if (m == sh.dm_id || m == sh.dyn_reader || m == sh.dyn_writer || sh.accessors.count(m) != 0) return nullptr;
  if (sh.pruned.count(sh.methods[m]) != 0) return nullptr;
  const VargsBody &vb = vargs_body(sh, *sh.methods[m]);
  return vb.caps.empty() ? nullptr : &vb;
}

// The arguments of a call in a method body that are the body's parameters passed on whole (vargs_body's passes): the
// parameter's slot holds the items when the caller fused it.
std::vector<VargsArg> vargs_passed_args(Shared &sh, const mrb::Irep &irep, const mrb::Insn &in, bool method) {
  std::vector<VargsArg> out;
  if (!method) return out;
  const VargsBody &vb = vargs_body(sh, irep);
  const auto it = vb.passes.find(in.pc);
  if (it == vb.passes.end()) return out;
  for (const auto &pp : it->second) {
    VargsArg arg;
    arg.pos = pp.first;
    arg.reg = in.args.at(0) + pp.first;
    arg.slot = "vargs" + std::to_string(pp.second);
    arg.param = static_cast<int>(pp.second);
    out.push_back(arg);
  }
  return out;
}

// The self calls of irep that pass literal arrays as runs of values. A blockless SSEND of n positional arguments (1 to 14,
// no keywords) whose argument R[a+pos] is a temporary that an ARRAY or ARRAY2 of 1 to kVargsCap items wrote, in
// straight-line code before it (plain: no jump lands after the ARRAY, no protected region starts there) whose
// instructions neither read nor write R[a+pos] and do not jump. The positions fused are the largest set some method of
// the name takes (vargs_body); the site asks the methods that take all of them. The ARRAY copies its items to a slot of
// the caller ("vitems" and its pc) instead of making the array; R[a+pos] is nil. A callee's registers start at R[a] (the
// VM's frame of the call overlaps the caller's), so mrbc never reads an argument register after the call.
VargsSites vargs_sites(Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns,
                       const std::function<bool(std::size_t, std::size_t)> &plain, bool method) {
  VargsSites out;
  for (std::size_t idx = 0; idx < insns.size(); ++idx) {
    const mrb::Insn &in = insns[idx];
    if (in.op != mrb::OP_SSEND && in.op != mrb::OP_SEND) continue;
    // a parameter of this method passed on whole (vargs_pass): always handled, whatever the site's other arguments
    const std::vector<VargsArg> passed = vargs_passed_args(sh, irep, in, method);
    const unsigned a = in.args.at(0), n = in.args.at(2) & 0x0f, k = in.args.at(2) >> 4;
    if (k != 0 || n == 0 || n == 15) continue;
    auto named = sh.methods_named.find(sym_at(irep, in.args.at(1), in.pc));
    if (named == sh.methods_named.end()) continue;
    std::vector<std::pair<int, const VargsBody *>> cands;
    for (int m : named->second) {
      if (const VargsBody *vb = vargs_method(sh, m)) cands.emplace_back(m, vb);
    }
    if (cands.empty()) continue;
    std::vector<VargsArg> found;
    for (unsigned pos = 1; pos <= n; ++pos) {
      const unsigned r = a + pos;
      if (r < irep.nlocals) continue;
      for (std::size_t j = idx; j-- > 0 && j + 24 >= idx;) {
        const mrb::Insn &m = insns[j];
        if (ext_prefix(m)) continue;
        const unsigned items = m.op == mrb::OP_ARRAY ? m.args.at(1) : m.op == mrb::OP_ARRAY2 ? m.args.at(2) : 0;
        if ((m.op == mrb::OP_ARRAY || m.op == mrb::OP_ARRAY2) && m.args[0] == r) {
          bool straight = items >= 1 && items <= kVargsCap;
          for (std::size_t q = j + 1; straight && q <= idx; ++q) straight = plain(m.pc, insns[q].pc);
          if (straight) found.push_back({pos, r, items, j, "vitems" + std::to_string(m.pc)});
          break;
        }
        const RegUse u = reg_use(m);
        const bool jumps = is_jump_op(m.op);
        if (u.all || jumps || m.args.empty() || m.args[0] == r ||
            std::find(u.use.begin(), u.use.end(), r) != u.use.end() ||
            std::find(u.def.begin(), u.def.end(), r) != u.def.end())
          break;
      }
    }
    if (found.empty() && passed.empty()) continue;
    std::vector<VargsArg> best;
    for (const auto &cand : cands) {
      std::vector<VargsArg> take;
      bool all = true;
      for (const VargsArg &f : passed) all = all && cand.second->caps.count(f.pos) != 0;
      for (const VargsArg &f : found) {
        if (all && cand.second->caps.count(f.pos) != 0) take.push_back(f);
      }
      if (take.size() > best.size()) best = take;
    }
    if (best.empty() && passed.empty()) continue;
    VargsCall call;
    call.recv = in.op == mrb::OP_SEND;
    call.args = best;
    call.args.insert(call.args.end(), passed.begin(), passed.end());
    for (const auto &cand : cands) {
      bool all = true;
      for (const VargsArg &f : call.args) all = all && cand.second->caps.count(f.pos) != 0;
      if (all) call.ids.insert(cand.first);
    }
    for (const VargsArg &f : best) out.arrays[f.array_idx] = idx;
    out.calls[idx] = call;
  }
  return out;
}

// A fused ARRAY (vargs_sites) of R[src] .. R[src+n-1] into R[dst]: the items to the caller's slot, nil in R[dst].
bool emit_vargs_array(Ctx &c, const VargsSites &vs, std::size_t idx, unsigned dst, unsigned src) {
  const auto at = vs.arrays.find(idx);
  if (at == vs.arrays.end()) return false;
  for (const VargsArg &a : vs.calls.at(at->second).args) {
    if (a.array_idx != idx) continue;
    c.add_slot(a.slot, kV() * a.n);
    for (unsigned i = 0; i < a.n; ++i) {
      const std::string p = c.fresh();
      c.line("(let " + p + " (ptr unsigned_char) (offset $\"" + a.slot + "\" " + num(static_cast<long long>(kV() * i)) + "))");
      c.line("(copy " + vsize() + " " + p + " " + c.reg(src + i) + ")");
    }
    store_tag(c, c.reg(dst), kTagNil);
    return true;
  }
  return false;
}

// A fused call that the lowering did not pass to emit_method_branches (another path of SSEND: a builtin, the shared
// dispatcher's find_and_call, ...): the arrays are made in their registers at mark, the start of the call's code.
void emit_vargs_fallback(Ctx &c, const VargsSites &vs, std::size_t idx, std::streamoff mark, bool taken) {
  const auto it = vs.calls.find(idx);
  if (it == vs.calls.end() || taken) return;
  std::string add;
  for (const VargsArg &a : it->second.args) {
    if (a.vrest >= 0) {
      add += "  " + vrest_pass_make(a, c.reg(a.reg)) + "\n";
      continue;
    }
    if (a.param >= 0) {
      add += "  (eval (call void &\"mrbbc_vargs_make\" " + c.reg(a.reg) + " $\"" + a.slot + "\" " + c.vmask +
             " (const long " + num(1LL << a.param) + ")))\n";
      continue;
    }
    add += "  (eval (call void &\"mrbbc_ary_lit\" " + c.reg(a.reg) + " $\"" + a.slot + "\" (const long " + num(a.n) + ")))\n";
  }
  std::string s = c.body.str();
  s.insert(static_cast<std::size_t>(mark), add);
  c.body.str("");
  c.body << s;
}

// A SEND that vargs_sites fused, lowered by lower_send: its dispatch passes the site to emit_method_branches (begin), and
// end says whether it did; when it did not, emit_vargs_fallback makes the arrays.
void vargs_send_begin(Ctx &c, const VargsSites &vs, std::size_t idx) {
  const auto it = vs.calls.find(idx);
  c.vcall = it == vs.calls.end() ? nullptr : &it->second;
  c.vcall_taken = false;
}
bool vargs_send_end(Ctx &c) {
  c.vcall = nullptr;
  return std::exchange(c.vcall_taken, false);
}

// The callee's side (vargs_body): the mask of the positions its caller fused (root_frame's mrbbc_vargs_take), and for each
// qualifying parameter j a slot "vargs" j of its length (an Integer) and its first caps[j] items, nil past the length,
// which mrbbc_vargs_fill copies from the caller's slot when j was fused.
void emit_vargs_fill(Ctx &c, Shared &sh, const mrb::Irep &irep) {
  // (any body lowered as a method honors a request; vargs_method says which ones a call asks)
  if (c.kind != Kind::Method) return;
  const VargsBody &vb = vargs_body(sh, irep);
  if (vb.caps.empty()) return;
  c.vmask = c.fresh();
  for (const auto &e : vb.caps) {
    const std::string slot = "vargs" + std::to_string(e.first);
    c.add_slot(slot, kV() * (1 + e.second));
    const std::string t = c.fresh(), h = c.fresh();
    c.line("(let " + t + " long (and long " + c.vmask + " (const long " + num(1LL << e.first) + ")))");
    c.line("(let " + h + " bool (ne long " + t + " (const long 0)))");
    c.line("(if " + h + " (then (eval (call void &\"mrbbc_vargs_fill\" $\"" + slot + "\" (const long " + num(e.first) +
           ") (const long " + num(e.second) + ")))))");
  }
}

// A GETIDX or GETIDX0 of a qualifying parameter's item (vargs_body's uses): when the caller fused the parameter, its
// slot's item (a constant index in the slot) or mrbbc_vargs_aref, then a jump past the GETIDX's own code. Returns the
// label the GETIDX's code ends with ("" for any other GETIDX).
std::string emit_vargs_getidx(Ctx &c, Shared &sh, const mrb::Irep &irep, const mrb::Insn &in) {
  if (c.vmask.empty()) return "";
  const VargsBody &vb = vargs_body(sh, irep);
  const auto it = vb.uses.find(in.pc);
  if (it == vb.uses.end()) return "";
  const VargsBody::Use &use = it->second;
  const unsigned cap = vb.caps.at(use.param);
  const std::string slot = "$\"vargs" + std::to_string(use.param) + "\"";
  const std::string own = "\"vn" + c.fresh().substr(1) + "\"", done = "\"vd" + c.fresh().substr(1) + "\"";
  const std::string t = c.fresh(), z = c.fresh();
  c.line("(let " + t + " long (and long " + c.vmask + " (const long " + num(1LL << use.param) + ")))");
  c.line("(let " + z + " bool (eq long " + t + " (const long 0)))");
  c.line("(if " + z + " (then (goto " + own + ")))");
  const std::string dst = c.reg(in.args.at(0));
  if (use.konst && use.k >= 0) {
    if (use.k < static_cast<long long>(cap)) {
      const std::string p = c.fresh();
      c.line("(let " + p + " (ptr unsigned_char) (offset " + slot + " " + num(static_cast<long long>(kV()) * (1 + use.k)) + "))");
      c.line("(copy " + vsize() + " " + dst + " " + p + ")");
    } else {
      store_tag(c, dst, kTagNil);
    }
  } else {
    c.line("(eval (call void &\"mrbbc_vargs_aref\" " + dst + " " + slot + " " + c.reg(in.args.at(0) + 1) + "))");
  }
  c.line("(goto " + done + ")");
  c.line("(label " + own + ")");
  return done;
}

// The nil stores of an irep (live_clears), by pc: `fall` before the instruction at pc, on the fall-through from the one
// before it; `taken` on the jump edge of the JMP, JMPIF, JMPNOT or JMPNIL at pc. Empty when the irep is not handled.
struct LiveClears {
  std::map<std::size_t, std::vector<unsigned>> fall, taken;
  // FRAME_DEAD: by pc, the registers that are dead before the instruction and that an instruction right before it (on any
  // way to it) read or wrote: what nothing reads until it is written again, so the code generator need not store it
  std::map<std::size_t, std::vector<unsigned>> dead;
};
// --no-frame-dead: no (own "frame") and no (dead ...) statements (FRAME_DEAD)
bool g_frame_dead = true;

// Where the nil stores go. Liveness (backward) gives the dead registers at each pc; a forward pass tracks the registers that
// may hold an object (held: written by an instruction whose ptr is set, or a MOVE of such a register, and not cleared
// since). An edge of the CFG into pc clears the held registers that are dead at pc and that a call after pc would still find
// there (exposed, below), where a store is cheap and useful:
//   - edges into a pc that a jump lands on (the start of a loop or of the code after it, an arm of an if), and fall-throughs
//     in straight-line code where a local variable (a register below nlocals) dies: a temporary dies at nearly every
//     instruction and is written again soon, a local can keep a large object for the rest of the function;
//   - not an edge inside the innermost loop that holds both ends (a store there runs on every iteration): the stores of a
//     loop are made once, on the edges that enter it and leave it.
// A register is never cleared when something else may read it: register 0 (self), the registers past the irep's nregs (the
// lowering's working space), and, in a frame that its closures keep (heap), the registers that a block in the irep's
// subtree reads or writes (GETUPVAR, SETUPVAR) and the parameters and the block (a block's yield, zsuper's ARGARY and
// BLKPUSH read those of their method's frame). An irep with a catch table is left alone (its handlers read registers after
// a raise from any pc of a protected region, and its regions run in functions of their own).
struct RegSet {  // a set of registers, united a word at a time (the top level of a large program has 10^5 instructions)
  std::vector<std::uint64_t> words;
  struct Bit {
    std::uint64_t &word;
    std::uint64_t mask;
    Bit &operator=(bool on) {
      word = on ? word | mask : word & ~mask;
      return *this;
    }
    operator bool() const { return (word & mask) != 0; }
  };
  RegSet() = default;
  RegSet(std::size_t n, bool on) { assign(n, on); }
  void assign(std::size_t n, bool on) {
    words.assign((n + 63) / 64, on ? ~std::uint64_t{0} : 0);
    if (on && n % 64 != 0) words.back() = (std::uint64_t{1} << (n % 64)) - 1;
  }
  Bit operator[](std::size_t i) { return Bit{words[i / 64], std::uint64_t{1} << (i % 64)}; }
  bool operator[](std::size_t i) const { return (words[i / 64] >> (i % 64) & 1) != 0; }
  bool operator!=(const RegSet &other) const { return words != other.words; }
  bool unite(const RegSet &other) {
    std::uint64_t added = 0;
    for (std::size_t i = 0; i < words.size(); ++i) {
      added |= other.words[i] & ~words[i];
      words[i] |= other.words[i];
    }
    return added != 0;
  }
};
LiveClears live_clears(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, bool heap) {
  LiveClears out;
  if (!g_live_roots || !irep.catches.empty() || insns.empty()) return out;
  const unsigned N = irep.nregs;
  const std::size_t n = insns.size();
  if (N < 2) return out;
  using Set = RegSet;
  auto unite = [](Set &a, const Set &b) { return a.unite(b); };
  std::map<std::size_t, std::size_t> at;  // pc -> index; the iseq end is n
  for (std::size_t i = 0; i < n; ++i) at[insns[i].pc] = i;
  at[irep.iseq.size()] = n;
  const std::set<std::size_t> landing = landing_pcs(irep, insns);
  // the CFG: each instruction's successors; kind 0 is the fall-through, 1 the jump of a JMP or a conditional jump, 2 any other
  struct Edge { std::size_t to; int kind; };
  std::vector<std::vector<Edge>> succ(n);
  std::vector<RegUse> uses(n);
  for (std::size_t i = 0; i < n; ++i) {
    const mrb::Insn &in = insns[i];
    uses[i] = reg_use(in);
    // the registers past nregs are never cleared, so their liveness is not needed
    auto inside = [N](auto &v) { v.erase(std::remove_if(v.begin(), v.end(), [N](unsigned r) { return r >= N; }), v.end()); };
    inside(uses[i].use);
    inside(uses[i].def);
    auto edge = [&](std::size_t pc, int kind) {
      const auto it = at.find(pc);
      if (it == at.end()) throw std::runtime_error("malformed: an edge to pc " + std::to_string(pc) + ", not an instruction");
      succ[i].push_back({it->second, kind});
    };
    const std::size_t next = i + 1 < n ? insns[i + 1].pc : irep.iseq.size();
    switch (in.op) {
      case mrb::OP_JMP: edge(jump_target(in, s16(in.args.at(0))), 1); break;
      case mrb::OP_JMPIF: case mrb::OP_JMPNOT: case mrb::OP_JMPNIL:
        edge(next, 0);
        edge(jump_target(in, s16(in.args.at(1))), 1);
        break;
      case mrb::OP_RETURN: case mrb::OP_RETURN_BLK: case mrb::OP_RETSELF: case mrb::OP_RETNIL: case mrb::OP_RETTRUE:
      case mrb::OP_RETFALSE: case mrb::OP_BREAK: case mrb::OP_ERR: case mrb::OP_STOP:
        break;
      case mrb::OP_ENTER:
        // the entries of the optional parameters: the JMPs after it and the instruction past them (landing_pcs)
        for (std::size_t j = i + 1; j < n; ++j) {
          edge(insns[j].pc, 2);
          if (insns[j].op != mrb::OP_JMP) break;
        }
        break;
      case mrb::OP_JMPUW:  // only with a catch table
        return out;
      default: edge(next, 0); break;
    }
  }
  // liveness: live[i] is the registers live before instruction i (live[n], the end, is empty)
  std::vector<Set> live(n + 1, Set(N, false));
  for (bool changed = true; changed;) {
    changed = false;
    for (std::size_t i = n; i-- > 0;) {
      Set s(N, false);
      for (const Edge &e : succ[i]) unite(s, live[e.to]);
      for (unsigned r : uses[i].def) {
        if (r < N) s[r] = false;
      }
      if (uses[i].all) s.assign(N, true);
      for (unsigned r : uses[i].use) s[r] = true;
      if (unite(live[i], s)) changed = true;
    }
  }
  // exposed[i]: the registers whose value before instruction i a call (a send, super, a block call, an opcode reg_use does not
  // model) reaches before anything writes them: a collection inside that call would mark them. Clearing any other register
  // frees nothing that the next write would not (an operator's slow path may allocate too, but runs no program code).
  auto heavy = [&](std::size_t i) {
    switch (insns[i].op) {
      case mrb::OP_SEND: case mrb::OP_SENDB: case mrb::OP_SSEND: case mrb::OP_SSENDB: case mrb::OP_SEND0: case mrb::OP_SSEND0:
      case mrb::OP_SUPER: case mrb::OP_BLKCALL:
        return true;
      default:
        return uses[i].all;
    }
  };
  std::vector<Set> exposed(n + 1, Set(N, false));
  for (bool changed = true; changed;) {
    changed = false;
    for (std::size_t i = n; i-- > 0;) {
      Set s(N, false);
      if (heavy(i)) {
        s.assign(N, true);
      } else {
        for (const Edge &e : succ[i]) unite(s, exposed[e.to]);
        for (unsigned r : uses[i].def) s[r] = false;
      }
      if (unite(exposed[i], s)) changed = true;
    }
  }
  // the registers a store may clear
  Set clearable(N, true);
  clearable[0] = false;
  if (heap) {
    Params p;
    const long last = body_params(irep, p) ? p.block_slot() : 1;
    for (long r = 1; r <= last && r < static_cast<long>(N); ++r) clearable[r] = false;
    std::function<void(const mrb::Irep &)> scan = [&](const mrb::Irep &body) {
      for (const mrb::Irep &child : body.reps) {
        if (!g_block_ireps.empty() && g_block_ireps.count(&child) == 0) continue;
        for (const mrb::Insn &in : decode_lowered(child)) {
          if ((in.op == mrb::OP_GETUPVAR || in.op == mrb::OP_SETUPVAR) && in.args.at(1) < N) clearable[in.args[1]] = false;
          if (in.op == mrb::OP_ARGARY)  // (a zsuper reads every parameter)
            for (unsigned r = 1; r < irep.nlocals && r < N; ++r) clearable[r] = false;
        }
        scan(child);
      }
    };
    scan(irep);
  }
  // loops: the natural loop of each back edge (a jump to the same or an earlier pc), and the innermost one of each instruction
  std::vector<std::set<std::size_t>> loops;
  std::vector<std::vector<std::size_t>> pred(n);
  for (std::size_t j = 0; j < n; ++j) {
    for (const Edge &f : succ[j]) {
      if (f.to < n) pred[f.to].push_back(j);
    }
  }
  for (std::size_t i = 0; i < n; ++i) {
    for (const Edge &e : succ[i]) {
      if (e.to == n || e.to > i) continue;
      std::set<std::size_t> body = {e.to, i};
      std::vector<std::size_t> work = {i};
      while (!work.empty()) {
        const std::size_t b = work.back();
        work.pop_back();
        if (b == e.to) continue;
        for (std::size_t p : pred[b]) {
          if (body.insert(p).second) work.push_back(p);
        }
      }
      loops.push_back(std::move(body));
    }
  }
  if (g_frame_dead) {
    for (std::size_t i = 0; i < n; ++i) {
      std::vector<unsigned> regs;
      for (std::size_t p : pred[i]) {
        for (const auto *v : {&uses[p].use, &uses[p].def}) {
          for (unsigned r : *v) {
            if (r < N && clearable[r] && !live[i][r] && std::find(regs.begin(), regs.end(), r) == regs.end()) regs.push_back(r);
          }
        }
      }
      if (!regs.empty()) out.dead[insns[i].pc] = std::move(regs);
    }
  }
  std::vector<long> inner(n + 1, -1);
  for (std::size_t i = 0; i < n; ++i) {
    for (std::size_t l = 0; l < loops.size(); ++l) {
      if (loops[l].count(i) != 0 && (inner[i] < 0 || loops[l].size() < loops[inner[i]].size())) inner[i] = static_cast<long>(l);
    }
  }
  // which edges clear, and the registers each clears from held (forward to a fixed point)
  auto clears = [&](std::size_t i, const Edge &e) {
    if (e.to == n || e.kind == 2 || (inner[i] >= 0 && inner[i] == inner[e.to])) return false;
    return true;
  };
  auto edge_regs = [&](std::size_t i, const Edge &e, const Set &held) {
    std::vector<unsigned> regs;
    if (!clears(i, e)) return regs;
    const bool locals_only = e.kind == 0 && landing.count(insns[e.to].pc) == 0;
    for (unsigned r = 0; r < N; ++r) {
      if (held[r] && clearable[r] && !live[e.to][r] && exposed[e.to][r] && (!locals_only || r < irep.nlocals)) regs.push_back(r);
    }
    return regs;
  };
  std::vector<Set> held_in(n + 1, Set(N, false)), held_out(n, Set(N, false));
  for (unsigned r = 0; r < irep.nlocals && r < N; ++r) held_in[0][r] = true;  // the parameters the prologue bound
  for (bool changed = true; changed;) {
    changed = false;
    for (std::size_t i = 0; i < n; ++i) {
      Set h = held_in[i];
      const RegUse &u = uses[i];
      if (u.all) {
        h.assign(N, true);
      } else if (insns[i].op == mrb::OP_MOVE) {
        if (insns[i].args[0] < N) h[insns[i].args[0]] = insns[i].args[1] < N && h[insns[i].args[1]];
      } else {
        for (unsigned r : u.def) {
          if (r < N) h[r] = u.ptr;
        }
        // a call's arguments, a multiple assignment's targets: written by the runtime too (working space)
        if (u.ptr) {
          for (unsigned r : u.use) h[r] = h[r] || r != 0;
        }
      }
      if (h != held_out[i]) {
        held_out[i] = h;
        changed = true;
      }
      for (const Edge &e : succ[i]) {
        if (e.to == n) continue;
        Set t = held_out[i];
        for (unsigned r : edge_regs(i, e, held_out[i])) t[r] = false;
        if (unite(held_in[e.to], t)) changed = true;
      }
    }
  }
  for (std::size_t i = 0; i < n; ++i) {
    for (const Edge &e : succ[i]) {
      std::vector<unsigned> regs = edge_regs(i, e, held_out[i]);
      if (regs.empty()) continue;
      if (e.kind == 0) out.fall[insns[e.to].pc] = regs;
      else out.taken[insns[i].pc] = regs;
    }
  }
  return out;
}

// --trace-reflection: the reflective call sites (kTracedReflection) of each method body, its blocks and their blocks, by their
// irep and pc (Shared::reflect_sites). A child irep that is a method body of its own (a def in the body) has its own sites.
void trace_reflection_sites(Shared &sh) {
  std::function<void(const mrb::Irep &, int, const std::string &)> walk = [&](const mrb::Irep &irep, int id,
                                                                            const std::string &path) {
    for (const mrb::Insn &in : decode_lowered(irep)) {
      if (in.op != mrb::OP_SEND && in.op != mrb::OP_SENDB && in.op != mrb::OP_SSEND && in.op != mrb::OP_SSENDB) continue;
      if ((in.args.at(2) & 0x0fu) == 0) continue;  // no name argument (n = 0; keywords only)
      if (kTracedReflection.count(sym_at(irep, in.args.at(1), in.pc)) != 0) sh.reflect_sites[{&irep, in.pc}] = {id, path};
    }
    for (std::size_t i = 0; i < irep.reps.size(); ++i) {
      if (sh.method_ids.count(&irep.reps[i]) != 0) continue;
      walk(irep.reps[i], id, path.empty() ? std::to_string(i) : path + "." + std::to_string(i));
    }
  };
  for (const auto &body : sh.method_ids) walk(*body.first, body.second, "");
}

// The report of a reflective site (Shared::reflect_sites) before its call: the name argument R[a+1] (n = 15: the Array of the
// splatted arguments, whose first element is the name) goes to mrbbc_world_site with the site.
void emit_reflect_site(Ctx &c, Shared &sh, const mrb::Irep &irep, const mrb::Insn &in) {
  auto it = sh.reflect_sites.find({&irep, in.pc});
  if (it == sh.reflect_sites.end()) return;
  const unsigned a = in.args.at(0), n = in.args.at(2) & 0x0fu;
  const std::string sym = symbol_data(sh, sym_at(irep, in.args.at(1), in.pc)), site = symbol_data(sh, it->second.second);  // (in this order: EVAL_ORDER)
  c.line("(eval (call void &\"mrbbc_world_site\" (const int " + num(it->second.first) + ") @\"" + site + "\" (const long " +
         num(static_cast<long long>(in.pc)) + ") @\"" + sym + "\" " + c.reg(a + 1) + " (const int " + num(n == 15 ? 1 : 0) + ")))");
}

// Objects that do not escape (docs/notes/mrbbc-pathb.md, "Objects that do not escape"; MMC's escape analysis, plan item 3 of
// mrbbc-miura-survey.md). A method body keeps, per register, a flag that says the register holds an instance the body owns:
// one a new site made (esc_new_fast) or one a method it called made and handed back (mrbbc_esc_ret, mrbbc_esc_take), that
// no other code has seen. Where such an instance dies after a call (its register is written by the call or dead after it,
// and no live register may hold it), mrbbc_obj_dead puts it in its class's pool, and the next simple new of the class takes
// it back (mrbbc_new_simple). The world stays open:
//   - a call that is passed an owned instance (or a parameter the body was passed) knows the method only at run time: the
//     site's hook (esc_send_hook) tests the number the lookup found against the methods whose bodies keep nothing of what
//     they are passed (EscSummary::keeps) and the accessors; any other method (a redefinition, a method_missing, a builtin,
//     a native one) clears the flags of what it was given, and bumps the escape epoch for a parameter (the body's caller
//     owns it);
//   - every other use that may let a value out (a store, a return of a parameter, an operator, a block call, ...) clears
//     the flags before it runs, and makes a parameter one the body may keep;
//   - an owner reads the epoch when it starts (e0) and reuses nothing once it moved (mrbbc_obj_dead compares).
// Only method bodies with no block, no catch table, no heap frame and no opcode outside esc_flow's list are analyzed.

constexpr std::uint64_t kEscBorrowed = 0xFFFFu;  // bits 0..15: the parameters a body was passed (0 is self)
constexpr unsigned kEscFirstOwned = 16;          // bits 16..63: the instances a body made or was handed, by site

// An initialize that only sets instance variables from its required parameters: ENTER, then MOVEs and SETIVs of parameters
// (each name once, at most 8), and a RETURN at the end. The fast new (mrbbc_new_simple) sets them itself.
bool simple_init(const mrb::Irep &body, SimpleInit &si) {
  Params p;
  if (!body.catches.empty() || !body.reps.empty() || !body_params(body, p)) return false;
  if (p.opt != 0 || p.rest != 0 || p.post != 0 || p.kd != 0 || p.blk || p.noblock || p.req > 15) return false;
  const std::vector<mrb::Insn> &insns = decode_lowered(body);
  std::map<std::uint32_t, unsigned> holds;  // a register -> the parameter it holds (0-based)
  for (long r = 1; r <= p.req; ++r) holds[static_cast<std::uint32_t>(r)] = static_cast<unsigned>(r - 1);
  si = SimpleInit{};
  si.nparams = static_cast<unsigned>(p.req);
  std::set<std::string> seen;
  for (std::size_t i = 1; i < insns.size(); ++i) {
    const mrb::Insn &in = insns[i];
    if (ext_prefix(in) || in.op == mrb::OP_NOP) continue;
    if (in.op == mrb::OP_MOVE) {
      const auto it = holds.find(in.args.at(1));
      if (it == holds.end()) holds.erase(in.args.at(0));
      else holds[in.args.at(0)] = it->second;
    } else if (in.op == mrb::OP_SETIV) {
      const auto it = holds.find(in.args.at(0));
      const std::string &name = sym_at(body, in.args.at(1), in.pc);
      if (it == holds.end() || !seen.insert(name).second) return false;
      si.names.push_back(name);
      si.idx.push_back(it->second);
    } else if (in.op == mrb::OP_RETURN) {
      return i + 1 == insns.size() && si.names.size() <= 8;
    } else {
      return false;
    }
  }
  return false;
}

bool esc_has_sinit(const Shared &sh, unsigned n) {
  for (const auto &e : sh.sinits) {
    if (e.second.nparams == n) return true;
  }
  return false;
}

// A call site's shape: a send of R[a] (R0 for a self send) with n positional arguments, no keywords, no splat and no block,
// that the lowering dispatches by the lookup's method number (guarded), or a new of a class (fresh).
struct EscCall {
  bool guarded = false, fresh = false, self = false;
  unsigned a = 0, n = 0;
  std::string name;
};

EscCall esc_call(const mrb::Irep &irep, const mrb::Insn &in) {
  EscCall e;
  const bool self = in.op == mrb::OP_SSEND || in.op == mrb::OP_SSEND0;
  if (!self && in.op != mrb::OP_SEND && in.op != mrb::OP_SEND0) return e;
  const bool has_c = in.op == mrb::OP_SEND || in.op == mrb::OP_SSEND;
  const unsigned n = has_c ? (in.args.at(2) & 0x0f) : 0, k = has_c ? (in.args.at(2) >> 4) : 0;
  if (k != 0 || n == 15) return e;
  e.self = self;
  e.a = in.args.at(0);
  e.n = n;
  e.name = sym_at(irep, in.args.at(1), in.pc);
  if (e.name == "new") e.fresh = true;
  else e.guarded = true;
  return e;
}

// Operator methods (docs/notes/mrbbc-pathb.md, "Operator methods called through the guarded branches"). `def +(o) =
// V.new(...)` called as `a + b` is ADD, whose slow path was the runtime's (mrbbc_binop finds the method and calls it), so
// the analyses counted it as a use that lets both operands out. In a program that defines the operator as a method body of
// one parameter, ADD .. DIV are guarded calls of the name with one argument (opsend_esc_call), and the lowered operator's
// slow path, where its integer and Float paths do not apply, asks the runtime for the program method an object operand's
// class answers (mrbbc_find_op) and dispatches by its number through the call's branches (opsend_call), with the hooks of
// a named send: the pools, the stack objects and the caller's slot apply. Any other operand (a String, an Array, a Float
// the inline path did not take, an object without the method) gives -1, and mrbbc_binop runs as before.
const char *opsend_name(int op) {
  return op == mrb::OP_ADD ? "+" : op == mrb::OP_SUB ? "-" : op == mrb::OP_MUL ? "*" : op == mrb::OP_DIV ? "/" : nullptr;
}

// The operators the program defines as method bodies of one required parameter (before the summaries).
void opsend_prepare(Shared &sh) {
  for (const char *op : {"+", "-", "*", "/"}) {
    const auto named = sh.methods_named.find(op);
    if (named == sh.methods_named.end()) continue;
    for (int m : named->second) {
      if (m < 0 || static_cast<std::size_t>(m) >= sh.methods.size() || sh.methods[m] == nullptr || sh.pruned.count(sh.methods[m]) != 0)
        continue;
      Params p;
      if (body_params(*sh.methods[m], p) && p.req == 1 && p.opt == 0 && p.rest == 0 && p.post == 0 && p.kd == 0) sh.op_sends.insert(op);
    }
  }
}

// ADD .. DIV of such an operator: a guarded call of R[a] with the argument R[a+1].
void opsend_esc_call(const Shared &sh, const mrb::Irep &irep, const mrb::Insn &in, EscCall &e) {
  (void)irep;
  const char *name = opsend_name(in.op);
  if (name == nullptr || sh.op_sends.count(name) == 0) return;
  e = EscCall{};
  e.guarded = true;
  e.a = in.args.at(0);
  e.n = 1;
  e.name = name;
}

// The dataflow of a body (esc_flow): before each instruction, the sources each register may hold (the parameters it was
// passed, kEscBorrowed, and the instances of the sites that make or hand back one, bit[i]), and the registers live there.
struct EscFlow {
  bool ok = false;
  unsigned N = 0;
  std::vector<mrb::Insn> insns;
  std::vector<std::vector<std::uint64_t>> in;
  std::vector<std::vector<bool>> live;  // live before instruction i; index n (the end) is empty
  std::vector<std::vector<std::size_t>> succ;
  std::vector<int> bit;                 // the source bit of instruction i (its R[a]), or -1
  std::vector<EscCall> call;
  std::uint64_t leaked = 0;             // the parameters some use lets out
  bool producer = false;
  std::vector<bool> live_out(std::size_t i) const {
    std::vector<bool> s(N, false);
    for (std::size_t j : succ[i]) {
      for (unsigned r = 0; r < N; ++r) s[r] = s[r] || live[j][r];
    }
    return s;
  }
};

// The registers whose value a use may let out (a store, an operator that may call the program, a call that is not a
// guarded one): every register it reads for the opcodes esc_flow models, R0 only where it is passed (SSEND*, SUPER). The
// guarded calls, the moves and the reads of self's ivars or of a truth value let nothing out.
std::vector<unsigned> esc_leaks(const mrb::Insn &in, const EscCall &call) {
  std::vector<unsigned> out;
  const auto &x = in.args;
  switch (in.op) {
    case mrb::OP_MOVE: case mrb::OP_LOADSELF: case mrb::OP_JMPIF: case mrb::OP_JMPNOT: case mrb::OP_JMPNIL:
    case mrb::OP_RETURN: case mrb::OP_RETSELF:
      return out;
    case mrb::OP_SETGV: case mrb::OP_SETSV: case mrb::OP_SETIV: case mrb::OP_SETCV: case mrb::OP_SETCONST:
      out.push_back(x[0]);
      return out;
    case mrb::OP_SEND: case mrb::OP_SEND0: case mrb::OP_SENDB: {
      if (call.guarded) return out;
      const RegUse u = reg_use(in);
      for (unsigned r : u.use) {
        if (r != 0 || x[0] == 0) out.push_back(r);
      }
      return out;
    }
    default: {
      if (call.guarded) return out;
      const RegUse u = reg_use(in);
      const bool self_passed = in.op == mrb::OP_SSEND || in.op == mrb::OP_SSEND0 || in.op == mrb::OP_SSENDB ||
                               in.op == mrb::OP_SUPER;
      for (unsigned r : u.use) {
        if (r != 0 || self_passed) out.push_back(r);
      }
      return out;
    }
  }
}

// Whether esc_flow models the opcode (its reads and writes, esc_leaks's uses); a body with any other is not analyzed.
bool esc_modeled(int op) {
  switch (op) {
    case mrb::OP_NOP: case mrb::OP_ENTER: case mrb::OP_EXT1: case mrb::OP_EXT2: case mrb::OP_EXT3: case mrb::OP_MOVE:
    case mrb::OP_LOADL: case mrb::OP_LOADI8: case mrb::OP_LOADINEG: case mrb::OP_LOADI__1: case mrb::OP_LOADI_0:
    case mrb::OP_LOADI_1: case mrb::OP_LOADI_2: case mrb::OP_LOADI_3: case mrb::OP_LOADI_4: case mrb::OP_LOADI_5:
    case mrb::OP_LOADI_6: case mrb::OP_LOADI_7: case mrb::OP_LOADI16: case mrb::OP_LOADI32: case mrb::OP_LOADSYM:
    case mrb::OP_LOADNIL: case mrb::OP_LOADSELF: case mrb::OP_LOADTRUE: case mrb::OP_LOADFALSE: case mrb::OP_GETGV:
    case mrb::OP_SETGV: case mrb::OP_GETSV: case mrb::OP_SETSV: case mrb::OP_GETIV: case mrb::OP_SETIV: case mrb::OP_GETCV:
    case mrb::OP_SETCV: case mrb::OP_GETCONST: case mrb::OP_SETCONST: case mrb::OP_GETIDX: case mrb::OP_GETIDX0:
    case mrb::OP_SETIDX: case mrb::OP_JMP: case mrb::OP_JMPIF: case mrb::OP_JMPNOT: case mrb::OP_JMPNIL: case mrb::OP_SSEND:
    case mrb::OP_SSEND0: case mrb::OP_SSENDB: case mrb::OP_SEND: case mrb::OP_SEND0: case mrb::OP_SENDB: case mrb::OP_SUPER:
    case mrb::OP_RETURN: case mrb::OP_RETSELF: case mrb::OP_RETNIL: case mrb::OP_RETTRUE: case mrb::OP_RETFALSE:
    case mrb::OP_ADD: case mrb::OP_ADDI: case mrb::OP_SUB: case mrb::OP_SUBI: case mrb::OP_ADDILV: case mrb::OP_SUBILV:
    case mrb::OP_MUL: case mrb::OP_DIV: case mrb::OP_EQ: case mrb::OP_LT: case mrb::OP_LE: case mrb::OP_GT: case mrb::OP_GE:
    case mrb::OP_ARRAY: case mrb::OP_ARRAY2: case mrb::OP_AREF: case mrb::OP_SYMBOL: case mrb::OP_STRING: case mrb::OP_STRCAT:
    case mrb::OP_HASH: case mrb::OP_RANGE_INC: case mrb::OP_RANGE_EXC: case mrb::OP_FSTRING:
    case mrb::OP_GETUPVAR: case mrb::OP_SETUPVAR:  // (a block's: stk_blocks)
    case mrb::OP_TCLASS: case mrb::OP_OCLASS: case mrb::OP_CLASS: case mrb::OP_MODULE: case mrb::OP_EXEC:  // (the main
    case mrb::OP_SCLASS: case mrb::OP_TDEF: case mrb::OP_ALIAS: case mrb::OP_UNDEF: case mrb::OP_STOP:     // program's)
      return true;
    default:
      return false;
  }
}

// The registers an instruction may write, for the flags (a register a flag is kept for must be cleared by any write): a
// call writes R[a] and may write any register after it (a multi_ret spread, the working space), ADDILV and SUBILV their
// working space too; the others their one destination (reg_use's).
std::vector<unsigned> esc_writes(const mrb::Insn &in, unsigned N) {
  std::vector<unsigned> out;
  const auto &x = in.args;
  switch (in.op) {
    case mrb::OP_SSEND: case mrb::OP_SSEND0: case mrb::OP_SSENDB: case mrb::OP_SEND: case mrb::OP_SEND0: case mrb::OP_SENDB:
    case mrb::OP_SUPER:
      for (unsigned r = x[0]; r < N; ++r) out.push_back(r);
      return out;
    case mrb::OP_ADDILV: case mrb::OP_SUBILV:
      out.push_back(x[0]);
      out.push_back(x[1]);
      out.push_back(x[1] + 1);
      return out;
    default: {
      const RegUse u = reg_use(in);
      out.assign(u.def.begin(), u.def.end());
      return out;
    }
  }
}

// Whether a guarded call of name may give an instance its method owns (a producer body among the methods of the name).
std::vector<int> esc_producers(const Shared &sh, const std::string &name) {
  std::vector<int> out;
  auto named = sh.methods_named.find(name);
  if (named == sh.methods_named.end()) return out;
  for (int m : named->second) {
    if (m < 0 || static_cast<std::size_t>(m) >= sh.methods.size() || sh.methods[m] == nullptr || sh.accessors.count(m) != 0 ||
        sh.pruned.count(sh.methods[m]) != 0)
      continue;
    auto e = sh.esc.find(sh.methods[m]);
    if (e != sh.esc.end() && e->second.ok && e->second.producer) out.push_back(m);
  }
  return out;
}

// The parameter positions a body may be given without letting them out: self, and its positional parameters when it has
// only required and optional ones.
std::uint64_t esc_param_bits(const mrb::Irep &irep) {
  Params p;
  std::uint64_t bits = 1;
  if (!body_params(irep, p) || p.rest != 0 || p.post != 0 || p.kd != 0) return bits;
  for (long r = 1; r <= p.req + p.opt && r < 16; ++r) bits |= std::uint64_t{1} << r;
  return bits;
}

EscFlow esc_flow(const Shared &sh, const mrb::Irep &irep, std::uint64_t params) {
  EscFlow f;
  if (!irep.catches.empty() || (!irep.reps.empty() && &irep != sh.stk_main) || sh.pruned.count(&irep) != 0) return f;
  f.insns = decode_lowered(irep);
  const std::vector<mrb::Insn> &insns = f.insns;
  const std::size_t n = insns.size();
  const unsigned N = irep.nregs;
  f.N = N;
  if (n == 0 || N == 0) return f;
  const PcIndex index(insns);  // (the end of the code, irep.iseq.size(), is index n: edge)
  std::vector<RegUse> uses(n);  // reg_use of each instruction, made once (the loops below ask it on every round)
  f.succ.assign(n, {});
  f.bit.assign(n, -1);
  f.call.assign(n, EscCall{});
  unsigned next_bit = kEscFirstOwned;
  std::uint64_t opbits = 0;  // the sources of operators: a body that returns one is no producer (flt_ret's bodies stay)
  for (std::size_t i = 0; i < n; ++i) {
    const mrb::Insn &in = insns[i];
    if (!esc_modeled(in.op) || (in.op == mrb::OP_ENTER && in.pc != 0)) return f;
    f.call[i] = esc_call(irep, in);
    opsend_esc_call(sh, irep, in, f.call[i]);  // (ADD .. DIV of an operator the program defines)
    const EscCall &cl = f.call[i];
    // the sources: a new of a simple initializer's arity, a guarded call of a name with a producer
    const bool source = (cl.fresh && esc_has_sinit(sh, cl.n)) || (cl.guarded && (sh.esc_named != nullptr ? sh.esc_named->count(cl.name) != 0 : !esc_producers(sh, cl.name).empty()));
    if (source && next_bit < 64 && cl.a < N) f.bit[i] = static_cast<int>(next_bit++);
    if (f.bit[i] >= 0 && opsend_name(in.op) != nullptr) opbits |= std::uint64_t{1} << f.bit[i];  // (an operator's: opsend_*)
    auto edge = [&](std::size_t pc) {
      const std::size_t to = pc == irep.iseq.size() ? n : index.find(pc);
      if (to == PcIndex::npos) throw std::runtime_error("malformed: an edge to pc " + std::to_string(pc) + ", not an instruction");
      f.succ[i].push_back(to);
    };
    const std::size_t next = i + 1 < n ? insns[i + 1].pc : irep.iseq.size();
    switch (in.op) {
      case mrb::OP_JMP: edge(jump_target(in, s16(in.args.at(0)))); break;
      case mrb::OP_JMPIF: case mrb::OP_JMPNOT: case mrb::OP_JMPNIL:
        edge(next);
        edge(jump_target(in, s16(in.args.at(1))));
        break;
      case mrb::OP_RETURN: case mrb::OP_RETSELF: case mrb::OP_RETNIL: case mrb::OP_RETTRUE: case mrb::OP_RETFALSE:
        break;
      case mrb::OP_ENTER:
        for (std::size_t j = i + 1; j < n; ++j) {
          edge(insns[j].pc);
          if (insns[j].op != mrb::OP_JMP) break;
        }
        break;
      default: edge(next); break;
    }
    uses[i] = reg_use(in);
    for (std::uint32_t r : uses[i].use) {
      if (r >= N) return f;
    }
  }
  // the sources, forward to a fixpoint (a join is the union)
  f.in.assign(n + 1, std::vector<std::uint64_t>(N, 0));
  for (unsigned r = 0; r < N && r < 16; ++r) {
    if ((params >> r) & 1) f.in[0][r] = std::uint64_t{1} << r;
  }
  std::vector<std::uint64_t> s(N);  // (one array for every instruction: the copy reuses its room)
  for (bool changed = true; changed;) {
    changed = false;
    for (std::size_t i = 0; i < n; ++i) {
      const mrb::Insn &in = insns[i];
      s.assign(f.in[i].begin(), f.in[i].end());
      const auto &x = in.args;
      if (in.op == mrb::OP_MOVE) {
        if (x[0] < N && x[1] < N) s[x[0]] = f.in[i][x[1]];
      } else if (in.op == mrb::OP_LOADSELF) {
        s[x[0]] = f.in[i][0];
      } else if (f.call[i].guarded || f.call[i].fresh) {
        s[x[0]] = f.bit[i] >= 0 ? std::uint64_t{1} << f.bit[i] : 0;  // the registers after it keep what they may hold
      } else if (is_send(in.op) || in.op == mrb::OP_SUPER) {
        s[x[0]] = 0;
      } else if (in.op == mrb::OP_ADDILV || in.op == mrb::OP_SUBILV) {
        s[x[0]] = 0;
      } else {
        for (unsigned r : uses[i].def) {
          if (r < N) s[r] = 0;
        }
      }
      for (std::size_t j : f.succ[i]) {
        for (unsigned r = 0; r < N; ++r) {
          const std::uint64_t u = f.in[j][r] | s[r];
          if (u != f.in[j][r]) {
            f.in[j][r] = u;
            changed = true;
          }
        }
      }
    }
  }
  // liveness, backward (reg_use's reads; a call reads its block register too, to be safe)
  // (computed in one array of bytes, a row an instruction, and stored as f.live afterwards)
  std::vector<unsigned char> live((n + 1) * N, 0), ls(N);
  for (bool changed = true; changed;) {
    changed = false;
    for (std::size_t i = n; i-- > 0;) {
      std::fill(ls.begin(), ls.end(), 0);  // (live_out(i))
      for (std::size_t j : f.succ[i]) {
        const unsigned char *const row = &live[j * N];
        for (unsigned r = 0; r < N; ++r) ls[r] |= row[r];
      }
      const RegUse &u = uses[i];
      for (unsigned r : u.def) {
        if (r < N) ls[r] = 0;
      }
      for (unsigned r : u.use) ls[r] = 1;
      unsigned char *const mine = &live[i * N];
      for (unsigned r = 0; r < N; ++r) {
        if (ls[r] != 0 && mine[r] == 0) {
          mine[r] = 1;
          changed = true;
        }
      }
    }
  }
  f.live.assign(n + 1, std::vector<bool>(N, false));
  for (std::size_t i = 0; i < n; ++i) {
    const unsigned char *const row = &live[i * N];
    for (unsigned r = 0; r < N; ++r) {
      if (row[r] != 0) f.live[i][r] = true;
    }
  }
  // what the uses let out, and what the returns give
  for (std::size_t i = 0; i < n; ++i) {
    const mrb::Insn &in = insns[i];
    for (unsigned r : esc_leaks(in, f.call[i])) {
      if (r < N) f.leaked |= f.in[i][r] & kEscBorrowed;
    }
    if (in.op == mrb::OP_RETURN) {
      f.leaked |= f.in[i][in.args[0]] & kEscBorrowed;
      if ((f.in[i][in.args[0]] & ~kEscBorrowed & ~opbits) != 0) f.producer = true;
    }
    if (in.op == mrb::OP_RETSELF) f.leaked |= f.in[i][0] & kEscBorrowed;
    // a call's operands at the positions a guarded call passes (self, then the arguments) are handled at run time; a
    // guarded call's R0 is not passed unless it is a self send
    (void)in;
  }
  f.ok = true;
  return f;
}

// The summaries of the program's method bodies (before any is lowered): the parameters each keeps, and the producers (a
// least fixpoint: a body is one when a return may give an instance it made or a producer it called handed it).
void esc_prepare(Shared &sh) {
  // a module (g_module_mode) sees neither the other modules' methods nor the overrides defined after it, and its method
  // numbers start at g_method_base: no summaries, so every object escapes
  if (g_module_mode) return;
  opsend_prepare(sh);  // (the operators a method body defines: opsend_esc_call)
  // (the flags and the calls after each send cost a compact program more than the instances it would reuse)
  if (g_compact) return;
  // --no-ic has no summaries either: what they pay for is the simple new's reuse, and its per-site cells (128 bytes of
  // static data each) are what --no-ic keeps out of RAM
  if (g_no_ic) return;
  auto named = sh.methods_named.find("initialize");
  if (named != sh.methods_named.end()) {
    for (int m : named->second) {
      if (m < 0 || static_cast<std::size_t>(m) >= sh.methods.size() || sh.methods[m] == nullptr || sh.accessors.count(m) != 0 ||
          sh.pruned.count(sh.methods[m]) != 0)
        continue;
      SimpleInit si;
      if (simple_init(*sh.methods[m], si)) sh.sinits[m] = si;
    }
  }
  // A body's summary depends on the others only by which of the names it calls have a producer (esc_producers): it is made again when
  // one of them got its first or lost its last since. producers: the names' producers; flips: when a name last changed so.
  std::map<std::string, std::size_t> producers;
  std::map<std::string, std::size_t> flips;
  std::map<const mrb::Irep *, std::vector<const std::string *>> names;  // the names that the body answers, as esc_producers has them
  for (const auto &named_as : sh.methods_named) {
    for (int m : named_as.second) {
      if (m < 0 || static_cast<std::size_t>(m) >= sh.methods.size() || sh.methods[m] == nullptr || sh.accessors.count(m) != 0 ||
          sh.pruned.count(sh.methods[m]) != 0)
        continue;
      names[sh.methods[m]].push_back(&named_as.first);
    }
  }
  struct Seen {
    std::size_t at = 0;
    std::vector<std::string> calls;
  };
  std::map<const mrb::Irep *, Seen> seen;
  std::size_t now = 0;
  sh.esc_named = &producers;
  for (bool changed = true; changed;) {
    changed = false;
    for (const mrb::Irep *body : sh.methods) {
      if (body == nullptr) continue;
      Seen &last = seen[body];
      if (last.at != 0 && std::none_of(last.calls.begin(), last.calls.end(), [&](const std::string &name) {
            const auto flip = flips.find(name);
            return flip != flips.end() && flip->second > last.at;
          }))
        continue;
      const std::uint64_t params = esc_param_bits(*body);
      const EscFlow f = esc_flow(sh, *body, params);
      if (last.at == 0) {
        std::set<std::string> calls;
        for (const EscCall &call : f.call) {
          if (call.guarded) calls.insert(call.name);
        }
        last.calls.assign(calls.begin(), calls.end());
      }
      last.at = ++now;
      EscSummary s;
      s.ok = f.ok;
      if (f.ok) {
        for (unsigned p = 0; p < 16; ++p) {
          if (((params & ~f.leaked) >> p) & 1) s.keeps.insert(p);
        }
        s.producer = f.producer;
      }
      EscSummary &old = sh.esc[body];
      if (old.ok != s.ok || old.producer != s.producer || old.keeps != s.keeps) changed = true;
      if ((old.ok && old.producer) != (s.ok && s.producer)) {
        ++now;
        const auto of = names.find(body);
        for (std::size_t i = 0; of != names.end() && i < of->second.size(); ++i) {
          const std::string &name = *of->second[i];
          const std::size_t count = s.ok && s.producer ? ++producers[name] : --producers[name];
          if (count == 0) producers.erase(name);
          if (count <= 1) flips[name] = now;
        }
      }
      old = s;
    }
  }
  sh.esc_named = nullptr;
}

// The table of the simple initializers (mrbbc_sinits) that new sites read: per initialize a descriptor "id count i0 i1 ..."
// and its count names (the SETIVs' symbols), then an empty descriptor.
void esc_sinit_data(Shared &sh) {
  std::vector<std::string> items;
  for (const auto &e : sh.sinits) {
    const std::size_t n = e.second.names.size();
    std::string d = std::to_string(e.first) + " " + std::to_string(g_no_sym_names ? -static_cast<long>(n) : static_cast<long>(n));
    for (std::size_t i = 0; i < n; ++i) {
      d += " " + std::to_string(e.second.idx[i]);
      if (g_no_sym_names) d += " " + std::to_string(sh.symtab_at.at(e.second.names[i]));
    }
    const std::string item = "mrbbc_sinitd" + std::to_string(e.first);
    add_data(sh, item, d);
    items.push_back(item);
    if (!g_no_sym_names) {
      for (const std::string &name : e.second.names) items.push_back(symbol_data(sh, name));
    }
  }
  add_data(sh, "mrbbc_sinitend", "");
  items.push_back("mrbbc_sinitend");
  const std::size_t pb = static_cast<std::size_t>(g_pointer_bytes);
  sh.data << "(global \"mrbbc_sinits\" (const (array " << items.size() << " (ptr char))) " << items.size() * pb << " " << pb
          << " (static) (init";
  for (std::size_t i = 0; i < items.size(); ++i) sh.data << " (addr " << i * pb << " (ptr char) @\"" << items[i] << "\" 0)";
  sh.data << "))\n";
}

// A call site of the plan (esc_plan): its shape, the methods that keep what it passes (safe) and those that hand back an
// instance they own (prod), the code that runs when the lookup found another (unsafe), and the IR bools the hooks set.
struct EscSite {
  EscCall call;
  std::vector<int> safe, prod;
  bool tracked = false;     // an operand may hold a tracked value: the hook tests safe
  std::string unsafe;       // flags cleared and the epoch bumped (IR lines)
  std::string safe_var, prod_var, new_var;
};

// A body's plan: the flags (own, by register), the epoch at its start (e0), and the code before and after each instruction.
struct EscPlan {
  std::map<unsigned, std::string> own;
  std::string e0, prologue;
  std::map<std::size_t, std::string> pre, post;  // by instruction index
  std::map<std::size_t, EscSite> sites;           // by pc
};
bool esc_blocked(const EscPlan &p, std::size_t pc) { return p.sites.count(pc) != 0; }

// Wider Float returns (docs/notes/mrbbc-pathb.md, "Wider Float returns"; flt_ret_wide): in a method that may give its Float
// (flt_ret) and has no catch table, a RETURN of a temporary that a jump lands on is lowered in place at the JMPs to it and at
// the end of the instruction that falls into it, when an unboxed value reaches them, so each path gives its own double. A
// RETURN with code of esc_plan's around it is not folded.
struct FretFold {
  const std::vector<mrb::Insn> &insns;
  const mrb::Irep &irep;
  const std::set<std::size_t> &landing;
  bool on;
  std::map<std::size_t, std::size_t> at;  // the index of a pc
  FretFold(const std::vector<mrb::Insn> &i, const mrb::Irep &ir, const std::set<std::size_t> &l, bool o)
      : insns(i), irep(ir), landing(l), on(o && ir.catches.empty()) {
    for (std::size_t k = 0; on && k < insns.size(); ++k) at[insns[k].pc] = k;
  }
  // the RETURN's register + 1 when insns[k] is a RETURN of a temporary that may be folded, else 0
  unsigned ret(std::size_t k, const EscPlan *esc) const {
    if (!on || k >= insns.size() || insns[k].op != mrb::OP_RETURN || insns[k].args.at(0) < irep.nlocals) return 0;
    if (esc != nullptr && (esc->pre.count(k) != 0 || esc->post.count(k) != 0)) return 0;
    return insns[k].args.at(0) + 1;
  }
  // insns[j] is a JMP to such a RETURN
  unsigned jump(std::size_t j, const EscPlan *esc) const {
    if (!on || j >= insns.size() || insns[j].op != mrb::OP_JMP || insns[j].ext != 0) return 0;
    const auto t = at.find(jump_target(insns[j], s16(insns[j].args.at(0))));
    return t == at.end() ? 0 : ret(t->second, esc);
  }
  // insns[j] is such a RETURN that a jump lands on, and insns[j - 1] falls into it
  unsigned fall(std::size_t j, const EscPlan *esc) const {
    if (!on || j == 0 || j >= insns.size() || landing.count(insns[j].pc) == 0) return 0;
    const int op = insns[j - 1].op;
    if (is_jump_op(op) || ends_op(op) || ext_prefix(insns[j - 1]))
      return 0;
    return ret(j, esc);
  }
};

std::string esc_set(const std::string &var, bool v) { return "(set " + var + " (const bool " + (v ? "1" : "0") + "))"; }

// The plan of a method body (empty when it is not analyzed or there is nothing to do). Slots and IR names come from oc.
// ESC_INLINE: the escape epoch read at a frame's start and bumped after an unsafe call in place, where the runtime's
// variables are the code's to name (RT_DIRECT, a 64-bit long), not a call each. A bump that would wrap is the runtime's
// (it ends all reuse).
bool esc_inline() { return g_rt_direct && g_pointer_bytes == 8 && !g_compact; }
std::string esc_epoch_ir() {
  return esc_inline() ? "(load long @\"mrbbc_rt_esc_epoch\")" : "(call long &\"mrbbc_esc_epoch\")";
}
std::string esc_bump_ir(Ctx &c) {
  if (!esc_inline()) return "  (eval (call void &\"mrbbc_esc_bump\"))\n";
  const std::string e = c.fresh(), n = c.fresh(), ok = c.fresh();
  return "  (let " + e + " long (load long @\"mrbbc_rt_esc_epoch\"))\n  (let " + n + " long (wadd long " + e + " (const long 1)))\n" +
         "  (let " + ok + " bool (lt.s long (const long 0) " + n + "))\n  (if " + ok + " (then (store long @\"mrbbc_rt_esc_epoch\" " + n +
         ")) (else (unlikely) (eval (call void &\"mrbbc_esc_bump\"))))\n";
}
EscPlan esc_plan(Shared &sh, const mrb::Irep &irep, Ctx &oc) {
  EscPlan plan;
  auto sum = sh.esc.find(&irep);
  if (sum == sh.esc.end() || !sum->second.ok || oc.heap || oc.kind != Kind::Method) return plan;
  std::uint64_t params = 0;
  for (unsigned p : sum->second.keeps) params |= std::uint64_t{1} << p;
  const EscFlow f = esc_flow(sh, irep, params);
  if (!f.ok) return plan;
  const unsigned N = f.N;
  const std::size_t n = f.insns.size();
  const bool producer = sum->second.producer;
  // the registers that may hold an owned instance get a flag
  for (std::size_t i = 0; i <= n; ++i) {
    for (unsigned r = 0; r < N; ++r) {
      if ((f.in[i][r] & ~kEscBorrowed) != 0 && plan.own.count(r) == 0) plan.own[r] = oc.fresh();
    }
  }
  for (std::size_t i = 0; i < n; ++i) {
    if (f.bit[i] >= 0 && plan.own.count(f.call[i].a) == 0) plan.own[f.call[i].a] = oc.fresh();
  }
  std::string decl;
  auto declare = [&](const std::string &v) { decl += "  (let " + v + " bool (const bool 0))\n"; };
  for (const auto &o : plan.own) declare(o.second);
  const bool owns = !plan.own.empty();
  if (owns || producer) {
    plan.e0 = oc.fresh();
    decl += "  (let " + plan.e0 + " long " + esc_epoch_ir() + ")\n";
  }
  // clears the flags of every register that may hold one of the owned sources in bits (before instruction i)
  auto clear_aliases = [&](std::size_t i, std::uint64_t bits, std::string &out) {
    bits &= ~kEscBorrowed;
    if (bits == 0) return;
    for (const auto &o : plan.own) {
      if ((f.in[i][o.first] & bits) != 0) out += "  " + esc_set(o.second, false) + "\n";
    }
  };
  bool any = false;
  for (std::size_t i = 0; i < n; ++i) {
    const mrb::Insn &in = f.insns[i];
    const auto &x = in.args;
    const EscCall &cl = f.call[i];
    std::string pre, post;
    // a use that may let a value out: its flags go first
    for (unsigned r : esc_leaks(in, cl)) {
      if (r < N) clear_aliases(i, f.in[i][r], pre);
    }
    // a literal array may do a later SEND or GETIDX's work here (the lowering's elided_pc): no flag survives it
    if (in.op == mrb::OP_ARRAY || in.op == mrb::OP_ARRAY2) {
      for (const auto &o : plan.own) pre += "  " + esc_set(o.second, false) + "\n";
    }
    const std::vector<bool> out = f.live_out(i);
    std::vector<std::pair<std::string, std::string>> deaths;  // (the saved flag, the slot of the value)
    if (cl.guarded || cl.fresh) {
      EscSite site;
      site.call = cl;
      // the operands by position: self (R0 for a self send), then the arguments
      std::vector<unsigned> ops;
      ops.push_back(cl.self ? 0u : cl.a);
      for (unsigned k = 1; k <= cl.n; ++k) ops.push_back(cl.a + k);
      std::set<unsigned> positions;
      std::uint64_t borrowed = 0, owned = 0;
      for (unsigned p = 0; p < ops.size(); ++p) {
        const std::uint64_t b = ops[p] < N ? f.in[i][ops[p]] : 0;
        if (b != 0) positions.insert(p);
        borrowed |= b & kEscBorrowed;
        owned |= b & ~kEscBorrowed;
      }
      site.tracked = cl.guarded && !positions.empty();
      if (cl.guarded) {
        auto named = sh.methods_named.find(cl.name);
        if (named != sh.methods_named.end()) {
          for (int m : named->second) {
            if (m < 0 || static_cast<std::size_t>(m) >= sh.methods.size() || sh.pruned.count(sh.methods[m]) != 0) continue;
            if (sh.methods[m] == nullptr) {
              // an accessor reads or writes an instance variable of its receiver; a writer's argument is stored
              auto acc = sh.accessors.find(m);
              if (acc != sh.accessors.end() && positions.size() <= 1 && (positions.empty() || *positions.begin() == 0))
                site.safe.push_back(m);
              continue;
            }
            auto e = sh.esc.find(sh.methods[m]);
            if (e == sh.esc.end() || !e->second.ok) continue;
            bool keeps = true;
            for (unsigned p : positions) keeps = keeps && e->second.keeps.count(p) != 0;
            if (keeps) site.safe.push_back(m);
          }
        }
        if (f.bit[i] >= 0) site.prod = esc_producers(sh, cl.name);
        // the values that die at the call: an owned operand that the call writes (R[a]) or that is dead after it, when no
        // register live after it may hold the same instance
        for (unsigned p = 0; p < ops.size(); ++p) {
          const unsigned r = ops[p];
          if (r >= N || plan.own.count(r) == 0) continue;
          const std::uint64_t mine = f.in[i][r] & ~kEscBorrowed;
          if (mine == 0 || (r != cl.a && out[r])) continue;
          bool alone = true;
          for (unsigned q = 0; q < N && alone; ++q) {
            if (q == r || !out[q]) continue;
            const std::uint64_t held = q == cl.a ? (f.bit[i] >= 0 ? std::uint64_t{1} << f.bit[i] : 0) : f.in[i][q];
            if ((held & mine) != 0) alone = false;
          }
          bool twice = false;
          for (unsigned pq = 0; pq < p; ++pq) twice = twice || ops[pq] == r;
          if (!alone || twice) continue;
          const std::string flag = oc.fresh(), slot = "escv" + std::to_string(in.pc) + "_" + std::to_string(r);
          declare(flag);
          oc.add_slot(slot, kV());
          pre += "  (copy " + vsize() + " $\"" + slot + "\" " + oc.reg(r) + ")\n";
          pre += "  (set " + flag + " " + plan.own.at(r) + ")\n";
          deaths.emplace_back(flag, slot);
        }
        // what a call of another method does: the owned operands' flags (and the saved ones) cleared, the epoch bumped for
        // a parameter
        if (site.tracked) {
          std::string u;
          for (unsigned r : ops) {
            if (r < N) clear_aliases(i, f.in[i][r], u);
          }
          for (const auto &d : deaths) u += "  " + esc_set(d.first, false) + "\n";
          if (borrowed != 0) u += esc_bump_ir(oc);
          site.unsafe = u;
          site.safe_var = oc.fresh();
          declare(site.safe_var);
          pre += "  " + esc_set(site.safe_var, false) + "\n";
        }
        if (!site.prod.empty()) {
          site.prod_var = oc.fresh();
          declare(site.prod_var);
          pre += "  " + esc_set(site.prod_var, false) + "\n";
        }
        (void)owned;
      } else if (f.bit[i] >= 0) {
        site.new_var = oc.fresh();
        declare(site.new_var);
        pre += "  " + esc_set(site.new_var, false) + "\n";
      }
      if (site.tracked || !site.prod.empty() || !site.new_var.empty()) plan.sites[in.pc] = site;
      const EscSite *s = plan.sites.count(in.pc) != 0 ? &plan.sites.at(in.pc) : nullptr;
      if (s != nullptr && s->tracked) {
        post += "  (if " + s->safe_var + " (then) (else\n" + s->unsafe + "  ))\n";
      }
      for (const auto &d : deaths) {
        post += "  (if " + d.first + " (then (eval (call void &\"mrbbc_obj_dead\" $\"" + d.second + "\" " + plan.e0 + "))))\n";
      }
      if (s != nullptr && !s->new_var.empty()) post += "  (set " + plan.own.at(cl.a) + " " + s->new_var + ")\n";
      if (s != nullptr && !s->prod_var.empty()) {
        const std::string t = oc.fresh(), tb = oc.fresh();
        post += "  (if " + s->prod_var + " (then (let " + t + " int (call int &\"mrbbc_esc_take\" " + oc.reg(cl.a) + "))\n";
        post += "    (let " + tb + " bool (ne int " + t + " (const int 0))) (set " + plan.own.at(cl.a) + " " + tb + ")))\n";
      }
    }
    // the writes: the flags of what an instruction may write are cleared before it (after the deaths saved theirs)
    for (unsigned r : esc_writes(in, N)) {
      const auto o = plan.own.find(r);
      if (o != plan.own.end() && !(in.op == mrb::OP_MOVE && x[0] == x[1])) pre += "  " + esc_set(o->second, false) + "\n";
    }
    // a MOVE of an owned value: the flag moves with it when the source is dead after it
    if (in.op == mrb::OP_MOVE && x[0] != x[1] && x[1] < N && plan.own.count(x[1]) != 0 &&
        (f.in[i][x[1]] & ~kEscBorrowed) != 0 && !out[x[1]] && plan.own.count(x[0]) != 0) {
      post += "  (set " + plan.own.at(x[0]) + " " + plan.own.at(x[1]) + ") " + esc_set(plan.own.at(x[1]), false) + "\n";
    }
    // a return: the owned values not returned die, and a producer reports whether it owns the one it returns
    const bool ret = in.op == mrb::OP_RETURN || in.op == mrb::OP_RETSELF || in.op == mrb::OP_RETNIL ||
                     in.op == mrb::OP_RETTRUE || in.op == mrb::OP_RETFALSE;
    if (ret) {
      const unsigned rr = in.op == mrb::OP_RETURN ? x[0] : 0;
      const std::uint64_t given = in.op == mrb::OP_RETURN ? f.in[i][rr] & ~kEscBorrowed : 0;
      for (const auto &o : plan.own) {
        if (in.op == mrb::OP_RETURN && (o.first == rr || (f.in[i][o.first] & given) != 0)) continue;
        if ((f.in[i][o.first] & ~kEscBorrowed) == 0) continue;
        pre += "  (if " + o.second + " (then (eval (call void &\"mrbbc_obj_dead\" " + oc.reg(o.first) + " " + plan.e0 + "))))\n";
      }
      if (producer) {
        const std::string call = "(eval (call void &\"mrbbc_esc_ret\" " + oc.reg(rr) + " (const long ";
        if (given != 0 && plan.own.count(rr) != 0) {
          pre += "  (if " + plan.own.at(rr) + " (then " + call + "1) " + plan.e0 + "))) (else " + call + "0) " + plan.e0 + "))))\n";
        } else {
          pre += "  " + call + "0) " + plan.e0 + "))\n";
        }
      }
    }
    if (!pre.empty()) plan.pre[i] = pre;
    if (!post.empty()) plan.post[i] = post;
    any = any || !pre.empty() || !post.empty();
  }
  if (!any) return EscPlan{};
  plan.prologue = decl;
  return plan;
}

// The hook of a guarded call site (lower_send's dispatch, a self send's), after the lookup gave the method number id: the
// site's safe bool says whether it is a method that keeps nothing it is passed, prod whether it hands back what it owns.
bool esc_has_site(const Ctx &c) { return c.esc != nullptr && c.esc->sites.count(c.pc) != 0; }

// (known: the method's number when the site has proved it, and id is not read)
void esc_send_hook(Ctx &c, const std::string &id, const std::string &name, unsigned a, unsigned n, int known) {
  if (c.esc == nullptr) return;
  const auto it = c.esc->sites.find(c.pc);
  if (it == c.esc->sites.end() || !it->second.call.guarded || it->second.call.name != name || it->second.call.a != a ||
      it->second.call.n != n)
    return;
  const EscSite &s = it->second;
  auto test = [&](const std::vector<int> &ids, const std::string &var) {
    if (known < 0) emit_id_in(c, id, ids, esc_set(var, true));
    else if (std::find(ids.begin(), ids.end(), known) != ids.end()) c.line(esc_set(var, true));
  };
  if (s.tracked) test(s.safe, s.safe_var);
  if (!s.prod_var.empty()) test(s.prod, s.prod_var);
}

// The hook of a builtin that CORE_FIRST runs on a core value: with small Integers for arguments the site passes no instance,
// so none is kept. (A closure's call runs code of the program.)
void esc_core_hook(Ctx &c, const std::string &name, unsigned a, unsigned n) {
  if (c.esc == nullptr || name == "call") return;
  const auto it = c.esc->sites.find(c.pc);
  if (it == c.esc->sites.end() || !it->second.call.guarded || !it->second.tracked || it->second.call.name != name ||
      it->second.call.a != a || it->second.call.n != n)
    return;
  std::string close;
  for (unsigned i = 1; i <= n; ++i) {
    const std::string w = load_word(c, c.reg(a + i)), is = c.fresh();
    c.line("(let " + is + " bool " + word_is_int(c, w) + ")");
    c.line("(if " + is + " (then");
    close += "))";
  }
  c.line(esc_set(it->second.safe_var, true) + close);
}

// The new of R[a] with n arguments (no keywords, no splat) when the program has a simple initializer of that arity: the
// runtime makes (or reuses) the instance and sets its instance variables when the class's initialize is one of them, and
// the code goes on in an else branch that the caller closes otherwise. A site of the body's plan records that the instance
// is the body's.
bool esc_new_fast(Ctx &c, unsigned a, unsigned n, unsigned k) {
  Shared &sh = c.sh;
  if (k != 0 || n >= 15 || !esc_has_sinit(sh, n)) return false;
  sh.sinit_used = true;
  const std::string cell = "mrbbc_sinitc" + std::to_string(sh.ivar_ics++);
  sh.data << "(global \"" << cell << "\" (array 128 char) 128 8 (static)" << cache_cell_tls() << " (init (zero 0 128)))\n";
  const std::string ok = c.fresh(), okb = c.fresh();
  const std::string rec = stk_new_rec(c, a, n);  // (objects kept on the stack)
  c.line("(let " + ok + " int (call int &\"" + (rec.empty() ? "mrbbc_new_simple" : "mrbbc_new_stack") + "\" " + c.reg(a) + " " +
         c.reg(a) + " " + c.reg(n != 0 ? a + 1 : a) + " (const long " + num(n) + ") @\"" + cell + "\" @\"mrbbc_sinits\"" +
         (rec.empty() ? "" : " " + rec) + "))");
  c.line("(let " + okb + " bool (ne int " + ok + " (const int 0)))");
  if (c.esc != nullptr) {
    const auto it = c.esc->sites.find(c.pc);
    if (it != c.esc->sites.end() && it->second.call.fresh && it->second.call.a == a && it->second.call.n == n &&
        !it->second.new_var.empty())
      c.line("(set " + it->second.new_var + " " + okb + ")");
  }
  c.line("(if " + okb + " (then) (else");
  return true;
}

// Objects kept on the stack (docs/notes/mrbbc-pathb.md, "Objects kept on the stack"; MMC's stack allocation, plan item 3 of
// mrbbc-miura-survey.md). A new site of a simple initializer (esc_new_fast) whose instance the body passes to calls that
// the lookup decides at run time makes the instance in a slot of its C frame (mrbbc_new_stack), not on the heap: a
// collector header that no sweep sees (it is on no list), the object and its inline ivar slots. Two kinds of methods may
// be given it:
//   - an accessor of the program (attr_reader, attr_writer, attr_accessor) whose receiver it is;
//   - a body of the program that lets the parameter at that position out nowhere (stk_sealed_of): the body only moves it,
//     tests it, reads and writes its own instance variables when it is self, and calls methods of names some accessor has
//     with it as the receiver. At those calls the body checks the number the lookup found itself: any other method gets
//     the object escaped (mrbbc_stk_escape) first.
// The site's owner checks the number the lookup found at every call it passes the object to (stk_send_hook): any other
// method (a redefinition, method_missing, send, a builtin, a native method) gets the object escaped first. Every other use
// that may keep it (a store, a return, an operator, an index, an array literal, the arguments of a new, a call the lowering
// takes another path for) escapes it first too. Escaping copies the object to the heap once, records the copy in the slot
// (its forward), replaces every register of the frame that may hold it, and counts a move; an owner that called a body
// compares the count after the call and replaces its registers that may hold a moved object (mrbbc_stk_fix). A site is one
// only when no register live after it may hold the instance it made the time before (the slot is made again), and the
// program names nothing that can see a frame's registers or every object (eval, binding, ObjectSpace).

constexpr std::size_t kObjRecBytes = 512;  // a stack object's slot (the runtime's MRBBC_OBJ_REC_BYTES)

// The operands of a guarded call by position: self (R0 for a self send), then the arguments.
std::vector<unsigned> stk_operands(const EscCall &cl) {
  std::vector<unsigned> ops;
  ops.push_back(cl.self ? 0u : cl.a);
  for (unsigned k = 1; k <= cl.n; ++k) ops.push_back(cl.a + k);
  return ops;
}

// The registers a use may let a stack object out of (esc_leaks's), but for ADDILV and SUBILV only the operand: the working
// space after it is written before the runtime's path reads it.
std::vector<unsigned> stk_leaks(const mrb::Insn &in, const EscCall &cl) {
  if (in.op == mrb::OP_ADDILV || in.op == mrb::OP_SUBILV) return {in.args.at(0)};
  return esc_leaks(in, cl);
}

std::uint64_t stk_deep_bad(const Shared &sh, const EscFlow &f, std::size_t i, std::uint64_t params);

// The flows of the bodies while stk_prepare runs: esc_flow(sh, body, esc_param_bits(body)), made once a body. stk_prepare's
// steps each asked esc_flow for it again (stk_deep_sealed on every round of its fixpoint). What esc_flow reads of the
// program is settled before stk_prepare starts and is not written by it: the pruned bodies, the methods and their names,
// the accessors, the operators (op_sends), the simple initializers (sinits) and the summaries (esc; esc_named is null
// again), all of esc_prepare or before it. stk_main is the exception: stk_blocks sets it, and it matters to the flow of the
// main program only, which is therefore never kept here.
struct StkFlows {
  const Shared &sh;
  const mrb::Irep &root;
  std::unordered_map<const mrb::Irep *, EscFlow> made;
  EscFlow main;  // the main program's, made at every call
  const EscFlow &of(const mrb::Irep &body) {
    if (&body == &root) {
      main = esc_flow(sh, body, esc_param_bits(body));
      return main;
    }
    auto it = made.find(&body);
    if (it == made.end()) it = made.emplace(&body, esc_flow(sh, body, esc_param_bits(body))).first;
    return it->second;
  }
};

// The parameter positions of a body (0 is self) that a stack object may be passed at: no use lets the value out (a store,
// an operator, an index, a return, an argument of any call), and every call it is passed to has it as the receiver and a
// name some accessor of the program has (the body escapes it there for any other method).
std::set<unsigned> stk_sealed_of(const Shared &sh, const mrb::Irep &body, StkFlows &flows) {
  std::set<unsigned> out;
  const auto e = sh.esc.find(&body);
  if (e == sh.esc.end() || !e->second.ok || sh.pruned.count(&body) != 0) return out;
  const std::uint64_t params = esc_param_bits(body);
  const EscFlow &f = flows.of(body);
  if (!f.ok) return out;
  std::uint64_t bad = 0;
  for (std::size_t i = 0; i < f.insns.size(); ++i) {
    const mrb::Insn &in = f.insns[i];
    const EscCall &cl = f.call[i];
    for (unsigned r : stk_leaks(in, cl)) {
      if (r < f.N) bad |= f.in[i][r];
    }
    if (in.op == mrb::OP_RETURN) bad |= f.in[i][in.args[0]];
    if (in.op == mrb::OP_RETSELF) bad |= f.in[i][0];
    if (in.op == mrb::OP_ARRAY || in.op == mrb::OP_ARRAY2) {
      for (unsigned r = 0; r < f.N; ++r) bad |= f.in[i][r];  // (it may do a later call's work: ary_fuse)
    }
    if (cl.guarded) bad |= stk_deep_bad(sh, f, i, params);  // (calls that pass them on: stk_deep_bad)
  }
  for (unsigned p = 0; p < 16; ++p) {
    if (((params & ~bad) >> p) & 1) out.insert(p);
  }
  return out;
}

// The methods of a guarded call of name that keep a stack object passed at the positions P, by number: the accessors when
// P is the receiver alone, and (with bodies) the bodies whose sealed positions hold P, which callees collects.
void stk_safe(const Shared &sh, const std::string &name, const std::set<unsigned> &P, bool bodies, std::vector<int> &out,
              std::set<const mrb::Irep *> *callees) {
  const auto named = sh.methods_named.find(name);
  if (named == sh.methods_named.end()) return;
  for (int m : named->second) {
    if (m < 0 || static_cast<std::size_t>(m) >= sh.methods.size() || m == sh.dm_id || m == sh.dyn_reader ||
        m == sh.dyn_writer || std::find(out.begin(), out.end(), m) != out.end())
      continue;
    if (sh.methods[m] == nullptr) {
      if (sh.accessors.count(m) != 0 && P.size() == 1 && *P.begin() == 0) out.push_back(m);
      continue;
    }
    if (!bodies || sh.pruned.count(sh.methods[m]) != 0) continue;
    const auto s = sh.stk_sealed.find(sh.methods[m]);
    if (s == sh.stk_sealed.end()) continue;
    bool all = true;
    for (unsigned p : P) all = all && s->second.count(p) != 0;
    if (!all) continue;
    out.push_back(m);
    if (callees != nullptr) callees->insert(sh.methods[m]);
  }
}

// Objects a callee makes in its caller's slot (docs/notes/mrbbc-pathb.md, "Objects a callee makes in its caller's slot";
// MMC's objects bump-allocated in the frame of the caller one level up). `def add(o) = Vec.new(@x + o.x, @y + o.y)`
// returns an instance it made; its caller's site (a guarded call whose method is a producer) is one of the stack sites
// when the caller passes the result only to methods that keep nothing of it (stk_prepare's tests, as for a new). The
// branch that calls such a method then asks for its slot (mrbbc_sret_ask, sret_ask), the method's function takes the
// request on entry (mrbbc_sret_take, root_frame), and its last new fills the slot (mrbbc_new_stack, stk_new_rec) instead of
// a heap object; any other method, or a body the caller did not ask, makes a heap object as before. The new must be the
// body's last act (only MOVEs of its value and the RETURN follow it), so nothing of the callee reads its parameters after
// the slot was filled again, even when the receiver was the slot's previous object (`acc = acc.add(d)`).

// The news of a body that are its last act: a new of a simple initializer's arity (esc_flow's source) followed only by
// MOVEs of its value and the RETURN of it.
std::set<std::size_t> sret_body_news(Shared &sh, const mrb::Irep &body, StkFlows &flows) {
  std::set<std::size_t> out;
  const auto e = sh.esc.find(&body);
  if (e == sh.esc.end() || !e->second.ok || sh.pruned.count(&body) != 0 || sh.dm_bodies.count(&body) != 0 ||
      !body.reps.empty())
    return out;
  const EscFlow &f = flows.of(body);
  if (!f.ok) return out;
  for (std::size_t i = 0; i < f.insns.size(); ++i) {
    const EscCall &cl = f.call[i];
    if (!cl.fresh || cl.self || f.bit[i] < 0) continue;
    unsigned r = cl.a;
    std::size_t j = i + 1;
    for (; j < f.insns.size() && f.insns[j].op == mrb::OP_MOVE && f.insns[j].args.at(1) == r; ++j) r = f.insns[j].args.at(0);
    if (j < f.insns.size() && f.insns[j].op == mrb::OP_RETURN && f.insns[j].args.at(0) == r) out.insert(f.insns[i].pc);
  }
  return out;
}

void sret_prepare(Shared &sh, const std::set<const mrb::Irep *> &bodies, StkFlows &flows) {
  for (const mrb::Irep *b : bodies) {
    std::set<std::size_t> n = sret_body_news(sh, *b, flows);
    if (!n.empty()) sh.sret_news[b] = std::move(n);
  }
}

// Whether the method numbered m is a body whose last new may fill its caller's slot.
bool sret_target(const Shared &sh, int m) {
  return m >= 0 && static_cast<std::size_t>(m) < sh.methods.size() && sh.methods[m] != nullptr && m != sh.dm_id &&
         sh.accessors.count(m) == 0 && sh.pruned.count(sh.methods[m]) == 0 && sh.sret_news.count(sh.methods[m]) != 0;
}

// Whether a guarded call may be given an instance made in its slot: some method of its name is such a body.
bool sret_site(const Shared &sh, const EscCall &cl) {
  if (!cl.guarded) return false;
  const auto named = sh.methods_named.find(cl.name);
  if (named == sh.methods_named.end()) return false;
  for (int m : named->second) {
    if (sret_target(sh, m)) return true;
  }
  return false;
}

// Sealed callees more than one level deep (docs/notes/mrbbc-pathb.md, "Sealed bodies that pass their parameters on"). A
// sealed body may pass a parameter on to a guarded call, at any position, when some method of the call's name keeps it:
// an accessor when it is only the receiver, or a body sealed at every position the call passes one at (the greatest
// fixpoint: every body starts sealed at all its parameters). As at a site, the call checks the number the lookup found
// (stk_send_hook) and escapes the parameters for any other method, and after a call of a body it compares the count of
// moves and replaces its registers that may hold one that moved (mrbbc_stk_fix); its own caller then does the same, so
// each level fixes its own registers.

// The parameters (bits of params) that the guarded call at i may let out: those it passes when no method of its name keeps
// them all.
std::uint64_t stk_deep_bad(const Shared &sh, const EscFlow &f, std::size_t i, std::uint64_t params) {
  const std::vector<unsigned> ops = stk_operands(f.call[i]);
  std::set<unsigned> P;
  std::uint64_t bits = 0;
  for (unsigned p = 0; p < ops.size(); ++p) {
    if (ops[p] < f.N && (f.in[i][ops[p]] & params) != 0) {
      P.insert(p);
      bits |= f.in[i][ops[p]];
    }
  }
  if (P.empty()) return 0;
  std::vector<int> safe;
  stk_safe(sh, f.call[i].name, P, true, safe, nullptr);
  return safe.empty() ? bits : 0;
}

void stk_deep_sealed(Shared &sh, const std::set<const mrb::Irep *> &bodies, StkFlows &flows) {
  for (const mrb::Irep *b : bodies) {
    const auto e = sh.esc.find(b);
    if (e == sh.esc.end() || !e->second.ok) continue;
    const std::uint64_t params = esc_param_bits(*b);
    for (unsigned p = 0; p < 16; ++p) {
      if ((params >> p) & 1) sh.stk_sealed[b].insert(p);
    }
  }
  for (bool changed = true; changed;) {
    changed = false;
    for (const mrb::Irep *b : bodies) {
      const auto it = sh.stk_sealed.find(b);
      if (it == sh.stk_sealed.end()) continue;
      std::set<unsigned> s = stk_sealed_of(sh, *b, flows);
      if (s != it->second) {
        it->second = std::move(s);
        changed = true;
      }
    }
  }
  for (auto it = sh.stk_sealed.begin(); it != sh.stk_sealed.end();) {
    if (it->second.empty()) it = sh.stk_sealed.erase(it);
    else ++it;
  }
}

// The callees' own callees: the bodies a callee may pass its sealed parameters to, to a fixpoint.
void stk_deep_callees(Shared &sh, StkFlows &flows) {
  std::vector<const mrb::Irep *> work(sh.stk_callees.begin(), sh.stk_callees.end());
  while (!work.empty()) {
    const mrb::Irep *b = work.back();
    work.pop_back();
    const auto sl = sh.stk_sealed.find(b);
    if (sl == sh.stk_sealed.end()) continue;
    std::uint64_t cb = 0;
    for (unsigned p : sl->second) cb |= std::uint64_t{1} << p;
    const EscFlow &f = flows.of(*b);
    if (!f.ok) continue;
    for (std::size_t i = 0; i < f.insns.size(); ++i) {
      if (!f.call[i].guarded) continue;
      const std::vector<unsigned> ops = stk_operands(f.call[i]);
      std::set<unsigned> P;
      for (unsigned p = 0; p < ops.size(); ++p) {
        if (ops[p] < f.N && (f.in[i][ops[p]] & cb) != 0) P.insert(p);
      }
      if (P.empty()) continue;
      std::vector<int> safe;
      std::set<const mrb::Irep *> callees;
      stk_safe(sh, f.call[i].name, P, true, safe, &callees);
      for (const mrb::Irep *k : callees) {
        if (sh.stk_callees.insert(k).second) work.push_back(k);
      }
    }
  }
}

// Before the lowering: the sealed positions of every body, then the new sites of each body that keep their instance on the
// stack (some call it is passed to has a method that keeps it, and no register live after the site may hold the instance
// made before), and the bodies those calls may pass it to.
void sret_more(Shared &sh, const std::set<const mrb::Irep *> &bodies, const mrb::Irep &root, StkFlows &made);
std::set<const mrb::Irep *> stk_blocks(Shared &sh, const std::set<const mrb::Irep *> &bodies, const mrb::Irep &root, StkFlows &flows);

void stk_prepare(Shared &sh, const mrb::Irep &root) {
  if (g_module_mode || (g_value_bytes == 4 && g_pointer_bytes == 8)) return;  // (a 4-byte value holds no stack address)
  static const std::set<std::string> sees = {"binding", "local_variables", "local_variable_get", "local_variable_set", "eval",
                                             "instance_eval", "instance_exec", "class_eval", "class_exec", "module_eval",
                                             "module_exec", "ObjectSpace", "each_object", "count_objects", "_id2ref"};
  bool blind = false;
  for (const mrb::Irep *r : irep_tree(root))
    for (const std::string &s : r->syms) blind = blind || sees.count(s) != 0;
  if (blind) return;
  std::set<const mrb::Irep *> bodies;
  for (const mrb::Irep *b : sh.methods) {
    if (b != nullptr && sh.pruned.count(b) == 0) bodies.insert(b);
  }
  StkFlows flows{sh, root, {}, {}};
  sret_prepare(sh, bodies, flows);
  stk_deep_sealed(sh, bodies, flows);  // (the sealed positions, to a fixpoint over the calls that pass parameters on)
  sret_more(sh, bodies, root, flows);  // (news used before their return, and calls that pass the slot on)
  const std::set<const mrb::Irep *> all = stk_blocks(sh, bodies, root, flows);  // (and the blocks' news: stk_blocks)
  // BODY_NOTES: a site below is a `new` or a call of a name that sret_site takes, so a body whose sends name neither has
  // none and its flow is not made
  std::uint64_t site_names = name_note("new");
  for (const auto &named : sh.methods_named) {
    if (std::any_of(named.second.begin(), named.second.end(), [&](int m) { return sret_target(sh, m); })) site_names |= name_note(named.first);
  }
  for (const mrb::Irep *b : all) {
    const auto e = sh.esc.find(b);
    if ((e == sh.esc.end() || !e->second.ok) && sh.stk_blocks.count(b) == 0) continue;
    if ((body_notes(*b).sends & site_names) == 0) continue;
    const EscFlow &f = flows.of(*b);
    if (!f.ok) continue;
    std::vector<std::pair<std::size_t, std::size_t>> loops;  // the instructions from a back edge's target to its source
    for (std::size_t i = 0; i < f.insns.size(); ++i) {
      for (std::size_t k : f.succ[i]) {
        if (k <= i) loops.emplace_back(k, i);
      }
    }
    for (std::size_t i = 0; i < f.insns.size(); ++i) {
      const bool sret = sret_site(sh, f.call[i]);  // (a call whose method may make its instance in the slot)
      if ((!f.call[i].fresh && !sret) || f.bit[i] < 0) continue;
      const std::uint64_t bit = std::uint64_t{1} << f.bit[i];
      const std::vector<bool> out = f.live_out(i);
      bool again = false;
      for (unsigned q = 0; q < f.N; ++q) again = again || (q != f.call[i].a && out[q] && (f.in[i][q] & bit) != 0);
      if (again) continue;
      bool kept = false, colder = false;
      std::set<const mrb::Irep *> callees;
      for (std::size_t j = 0; j < f.insns.size(); ++j) {
        if (!f.call[j].guarded) continue;
        const std::vector<unsigned> ops = stk_operands(f.call[j]);
        std::set<unsigned> P;
        for (unsigned p = 0; p < ops.size(); ++p) {
          if (ops[p] < f.N && (f.in[j][ops[p]] & bit) != 0) P.insert(p);
        }
        if (P.empty()) continue;
        // (a call in a loop the site is not in runs the checks more often than the site saves an allocation)
        for (const auto &l : loops) colder = colder || (l.first <= j && j <= l.second && (i < l.first || i > l.second));
        std::vector<int> safe;
        stk_safe(sh, f.call[j].name, P, true, safe, &callees);
        kept = kept || !safe.empty();
      }
      if (!kept || colder) continue;
      (sret ? sh.stk_srets : sh.stk_news)[b].insert(f.insns[i].pc);
      sh.stk_callees.insert(callees.begin(), callees.end());
    }
  }
  stk_deep_callees(sh, flows);  // (the bodies the callees pass them on to)
}

// A call site of a body's plan: the methods that keep what it passes, the registers escaped for any other method and the
// positions of the argument vector copied again then, and the registers fixed after it when a body may have moved an object.
struct StkSite {
  std::string name;
  unsigned a = 0, n = 0;
  bool self = false, taken = false;
  std::vector<int> safe;
  std::vector<unsigned> escape, pos, fix;
  std::string before;  // the count of moves before the call
};

// A body's plan: the registers escaped before each instruction that may keep them, the call sites, and the new sites.
struct StkPlan {
  std::string prologue, ctr;
  std::map<std::size_t, std::vector<unsigned>> pre;  // by instruction index
  std::map<std::size_t, StkSite> sites;              // by pc
  std::set<std::size_t> news;                         // by pc
  std::map<std::size_t, std::string> srets;           // the calls whose method may make its instance in the slot, by pc
};

// The plan of a method body (empty when it has no new site and is no callee). The stack objects are the instances of its
// new sites (sb) and, in a callee, its sealed parameters (cb: any of them may be one, and they may be the same object).
StkPlan stk_plan(Shared &sh, const mrb::Irep &irep, Ctx &oc) {
  StkPlan plan;
  const auto nw = sh.stk_news.find(&irep);
  const bool callee = sh.stk_callees.count(&irep) != 0;
  const auto sr = sh.stk_srets.find(&irep);
  const auto lt = sh.sret_late.find(&irep);  // (news in the caller's slot used before their return: sret_more)
  if (nw == sh.stk_news.end() && !callee && sr == sh.stk_srets.end() && lt == sh.sret_late.end()) return plan;
  if ((oc.kind == Kind::Block || oc.kind == Kind::Main) && (oc.heap || sh.stk_blocks.count(&irep) == 0)) return plan;
  if (oc.heap || (oc.kind != Kind::Method && oc.kind != Kind::Block && oc.kind != Kind::Main)) throw std::runtime_error("internal: a body of objects kept on the stack has no plan");
  const EscFlow f = esc_flow(sh, irep, esc_param_bits(irep));
  if (!f.ok) throw std::runtime_error("internal: a body of objects kept on the stack is not analyzed");
  std::uint64_t sb = 0, cb = 0, late = 0;
  for (std::size_t i = 0; i < f.insns.size(); ++i) {
    if (lt != sh.sret_late.end() && f.call[i].fresh && f.bit[i] >= 0 && lt->second.count(f.insns[i].pc) != 0)
      late |= std::uint64_t{1} << f.bit[i];
    if (nw != sh.stk_news.end() && f.call[i].fresh && f.bit[i] >= 0 && nw->second.count(f.insns[i].pc) != 0) {
      sb |= std::uint64_t{1} << f.bit[i];
      plan.news.insert(f.insns[i].pc);
    }
    if (sr != sh.stk_srets.end() && f.call[i].guarded && f.bit[i] >= 0 && sr->second.count(f.insns[i].pc) != 0) {
      sb |= std::uint64_t{1} << f.bit[i];
      plan.srets[f.insns[i].pc] = f.call[i].name;
    }
  }
  if (callee) {
    for (unsigned p : sh.stk_sealed[&irep]) cb |= std::uint64_t{1} << p;
  }
  sb |= late;
  const std::uint64_t t = sb | cb;
  auto holding = [&](std::size_t i, std::uint64_t bits) {
    std::vector<unsigned> v;
    for (unsigned r = 0; r < f.N; ++r) {
      if ((f.in[i][r] & bits) != 0) v.push_back(r);
    }
    return v;
  };
  std::string decl;
  for (std::size_t i = 0; i < f.insns.size(); ++i) {
    const mrb::Insn &in = f.insns[i];
    const EscCall &cl = f.call[i];
    std::uint64_t kept = 0;
    for (unsigned r : stk_leaks(in, cl)) {
      if (r < f.N) kept |= f.in[i][r] & t;
    }
    if (in.op == mrb::OP_RETURN) kept |= f.in[i][in.args[0]] & t & ~late;  // (the caller's own: sret_more)
    if (in.op == mrb::OP_RETSELF) kept |= f.in[i][0] & t;
    if (in.op == mrb::OP_ARRAY || in.op == mrb::OP_ARRAY2) kept |= t;  // (it may do a later call's work: ary_fuse)
    if ((kept & cb) != 0) kept |= cb;
    if (kept != 0) {
      std::vector<unsigned> v = holding(i, kept);
      if (!v.empty()) plan.pre[i] = std::move(v);
    }
    if (!cl.guarded) continue;
    const std::vector<unsigned> ops = stk_operands(cl);
    std::set<unsigned> P;
    std::uint64_t bits = 0;
    for (unsigned p = 0; p < ops.size(); ++p) {
      if (ops[p] < f.N && (f.in[i][ops[p]] & t) != 0) {
        P.insert(p);
        bits |= f.in[i][ops[p]] & t;
      }
    }
    if (P.empty()) continue;
    if ((bits & cb) != 0) bits |= cb;
    StkSite s;
    s.name = cl.name;
    s.a = cl.a;
    s.n = cl.n;
    s.self = cl.self;
    stk_safe(sh, cl.name, P, true, s.safe, nullptr);  // (a callee passes its parameters on to sealed bodies: stk_deep_bad)
    s.escape = holding(i, bits);
    s.pos.assign(P.begin(), P.end());
    for (int m : s.safe) {
      if (sh.methods[m] != nullptr && s.before.empty()) {
        s.fix = holding(i, sb | cb);  // (a callee's own callee may move its parameters too)
        s.before = oc.fresh();
        decl += "  (let " + s.before + " long (const long 0))\n";
      }
    }
    plan.sites[in.pc] = std::move(s);
  }
  if (!decl.empty()) {
    plan.ctr = oc.fresh();
    decl = "  (let " + plan.ctr + " (ptr long) (call (ptr long) &\"mrbbc_stk_counter\"))\n" + decl;
  }
  plan.prologue = decl;
  return plan;
}

std::string stk_escapes(Ctx &c, const std::vector<unsigned> &regs) {
  std::string out;
  for (unsigned r : regs) out += "  (eval (call void &\"mrbbc_stk_escape\" " + c.reg(r) + "))\n";
  return out;
}

// Before instruction idx: the registers it may let a stack object out of are escaped.
void stk_pre(Ctx &c, std::size_t idx) {
  if (c.stk == nullptr) return;
  const auto it = c.stk->pre.find(idx);
  if (it != c.stk->pre.end()) c.body << stk_escapes(c, it->second);
}

// The hook of a guarded call site (lower_send's dispatch, a self send's), after the lookup gave the method number id: a
// method of the site's safe ones keeps the stack objects it is passed, any other gets them escaped (and the argument vector
// argv the copies).
bool stk_has_site(const Ctx &c) { return c.stk != nullptr && c.stk->sites.count(c.pc) != 0; }

void stk_send_hook(Ctx &c, const std::string &id, const std::string &name, unsigned a, unsigned n, const std::string &argv) {
  if (c.stk == nullptr) return;
  const auto it = c.stk->sites.find(c.pc);
  if (it == c.stk->sites.end() || it->second.name != name || it->second.a != a || it->second.n != n) return;
  StkSite &s = it->second;
  s.taken = true;
  if (!s.before.empty()) {
    const std::string t = c.fresh();
    c.line("(let " + t + " long (load long " + c.stk->ctr + "))");
    c.line("(set " + s.before + " " + t + ")");
  }
  const std::string skip = "\"stks" + c.fresh().substr(1) + "\"";
  emit_id_in(c, id, std::vector<int>(s.safe.begin(), s.safe.end()), "(goto " + skip + ")");
  c.body << stk_escapes(c, s.escape);
  for (unsigned p : s.pos) {
    const unsigned r = p == 0 ? (s.self ? 0u : s.a) : s.a + p;
    const std::string q = c.fresh();
    c.line("(let " + q + " (ptr unsigned_char) (offset " + argv + " " + num(kV() * p) + "))");
    c.line("(copy " + vsize() + " " + q + " " + c.reg(r) + ")");
  }
  c.line("(label " + skip + ")");
}

// After the instruction at pc: a site whose call another path lowered (a builtin of the name, send, the shared
// dispatcher's find_and_call, ...) escapes its objects at the start of the instruction's code (mark); a site that called a
// body replaces the registers that may hold an object the body moved.
void stk_post(Ctx &c, std::size_t pc, std::streamoff mark) {
  if (c.stk == nullptr) return;
  const auto it = c.stk->sites.find(pc);
  if (it == c.stk->sites.end()) return;
  const StkSite &s = it->second;
  if (!s.taken) {
    std::string b = c.body.str();
    b.insert(static_cast<std::size_t>(mark), stk_escapes(c, s.escape));
    c.body.str("");
    c.body << b;
    return;
  }
  if (s.before.empty() || s.fix.empty()) return;
  const std::string t = c.fresh(), ch = c.fresh();
  c.line("(let " + t + " long (load long " + c.stk->ctr + "))");
  c.line("(let " + ch + " bool (ne long " + t + " " + s.before + "))");
  c.line("(if " + ch + " (then");
  for (unsigned r : s.fix) c.line("  (eval (call void &\"mrbbc_stk_fix\" " + c.reg(r) + "))");
  c.line("))");
}

// The new at the instruction being lowered: the slot its instance is made in when it is a site of the plan, else "".
std::string stk_new_rec(Ctx &c, unsigned a, unsigned n) {
  (void)a;
  (void)n;
  if (!c.sret.empty() && c.sret_pcs.count(c.pc) != 0) return c.sret;  // (the caller's slot, or NULL: sret_news)
  if (c.stk == nullptr || c.stk->news.count(c.pc) == 0) return "";
  const std::string rec = "stkobj" + std::to_string(c.pc);
  if (std::find_if(c.raw_slots.begin(), c.raw_slots.end(), [&](const auto &r) { return r.first == rec; }) == c.raw_slots.end())
    c.raw_slots.emplace_back(rec, kObjRecBytes);
  return "$\"" + rec + "\"";
}

// A method whose last news may fill its caller's slot (sret_news), when some caller asks: the pointer its function takes the
// request in (root_frame), and the pcs of those news (stk_new_rec).
void sret_setup(Ctx &c, const mrb::Irep &irep) {
  const auto it = c.sh.sret_news.find(&irep);
  if (it == c.sh.sret_news.end() || c.sh.stk_srets.empty()) return;
  c.sret = c.fresh();
  c.sret_pcs = it->second;
}

// The request of a branch that calls method m at the call being lowered, when it is a site of the body's plan whose
// instance is made in its slot and m a body that may make it there: the slot, asked right before the call.
std::string sret_ask(Ctx &c, int m, const std::string &name) {
  if (!c.sret.empty() && c.sret_pcs.count(c.pc) != 0 && sret_target(c.sh, m))  // (the slot passed on: sret_more)
    return "(eval (call void &\"mrbbc_sret_ask\" " + c.sret + ")) ";
  if (c.stk == nullptr || !sret_target(c.sh, m) || c.sh.stk_srets.empty()) return "";
  const auto it = c.stk->srets.find(c.pc);
  if (it == c.stk->srets.end() || it->second != name) return "";
  const std::string rec = "stkobj" + std::to_string(c.pc);
  if (std::find_if(c.raw_slots.begin(), c.raw_slots.end(), [&](const auto &r) { return r.first == rec; }) == c.raw_slots.end())
    c.raw_slots.emplace_back(rec, kObjRecBytes);
  return "(eval (call void &\"mrbbc_sret_ask\" $\"" + rec + "\")) ";
}

// Return slots past the last act (docs/notes/mrbbc-pathb.md, "Return slots past the last act"). A new whose value the body
// uses before it returns it (`r = V.new(...); r.normalize!; r`), and a call whose method may make its instance in the slot
// and whose value the body returns (`def add(o) = sum(o)`), fill the caller's slot too:
//   - after such a new, up to the RETURN of its value, the code is straight (no jump lands in it), and no instruction reads
//     self or a register that may hold a parameter: the slot's previous object may be one of them. Calls, operators, moves
//     and loads may use the instance; the body's plan (stk_plan) keeps it on the stack as a site's, moves it to the heap at
//     any use that might keep it, and leaves it alone at that RETURN, which gives it to the caller (sret_late);
//   - such a call is followed only by MOVEs of its value and the RETURN of it, and the body asks its callee with the slot its
//     own caller gave it (sret_ask), NULL when it was not asked.
bool sret_late_ok(const EscFlow &f, std::size_t i, const std::vector<unsigned> &preds, bool prot) {
  const std::uint64_t bit = std::uint64_t{1} << f.bit[i];
  bool acts = false;
  for (std::size_t j = i + 1; j < f.insns.size() && j < i + 64; ++j) {
    const mrb::Insn &in = f.insns[j];
    if (preds[j] != 1) return false;
    // (RETURN and LOADL name R0 without reading self's object, and a send with a receiver reads only its class, for a
    // protected method, when the program has one)
    const bool r0 = in.op != mrb::OP_RETURN && in.op != mrb::OP_LOADL &&
                    (prot || (in.op != mrb::OP_SEND && in.op != mrb::OP_SEND0));
    for (unsigned r : reg_use(in).use) {
      if (r >= f.N || ((r != 0 || r0) && (f.in[j][r] & kEscBorrowed) != 0)) return false;
    }
    switch (in.op) {
      case mrb::OP_RETURN: return acts && f.in[j][in.args.at(0)] == bit;
      case mrb::OP_MOVE: case mrb::OP_LOADL: case mrb::OP_LOADI8: case mrb::OP_LOADINEG: case mrb::OP_LOADI__1:
      case mrb::OP_LOADI_0: case mrb::OP_LOADI_1: case mrb::OP_LOADI_2: case mrb::OP_LOADI_3: case mrb::OP_LOADI_4:
      case mrb::OP_LOADI_5: case mrb::OP_LOADI_6: case mrb::OP_LOADI_7: case mrb::OP_LOADI16: case mrb::OP_LOADI32:
      case mrb::OP_LOADSYM: case mrb::OP_LOADNIL: case mrb::OP_LOADTRUE: case mrb::OP_LOADFALSE:
        break;
      case mrb::OP_SEND: case mrb::OP_SEND0: case mrb::OP_ADD: case mrb::OP_SUB: case mrb::OP_MUL: case mrb::OP_DIV:
      case mrb::OP_ADDI: case mrb::OP_SUBI:
        if ((in.op == mrb::OP_SEND || in.op == mrb::OP_SEND0) && !f.call[j].guarded) return false;
        acts = true;
        break;
      default:
        return false;
    }
    if (f.succ[j].size() != 1 || f.succ[j][0] != j + 1) return false;
  }
  return false;
}

void sret_more(Shared &sh, const std::set<const mrb::Irep *> &bodies, const mrb::Irep &root, StkFlows &made) {
  bool prot = false;
  for (const mrb::Irep *r : irep_tree(root))
    for (const std::string &sym : r->syms) prot = prot || sym == "protected";
  std::vector<std::pair<const mrb::Irep *, const EscFlow *>> flows;  // (in the order of bodies, a map's by body)
  for (const mrb::Irep *b : bodies) {
    const auto e = sh.esc.find(b);
    if (e == sh.esc.end() || !e->second.ok || sh.dm_bodies.count(b) != 0 || !b->reps.empty()) continue;
    const EscFlow &f = made.of(*b);
    if (f.ok) flows.emplace_back(b, &f);
  }
  for (const auto &bf : flows) {
    const mrb::Irep *b = bf.first;
    const EscFlow &f = *bf.second;
    std::vector<unsigned> preds(f.insns.size() + 1, 0);
    for (std::size_t i = 0; i < f.insns.size(); ++i) {
      for (std::size_t k : f.succ[i]) ++preds[k];
    }
    for (std::size_t i = 0; i < f.insns.size(); ++i) {
      const EscCall &cl = f.call[i];
      if (!cl.fresh || cl.self || f.bit[i] < 0 || !sret_late_ok(f, i, preds, prot)) continue;
      sh.sret_news[b].insert(f.insns[i].pc);
      sh.sret_late[b].insert(f.insns[i].pc);
      // the bodies the instance is passed to before the return keep their plans (stk_deep_callees)
      const std::uint64_t bit = std::uint64_t{1} << f.bit[i];
      for (std::size_t j = i + 1; j < f.insns.size() && f.insns[j].op != mrb::OP_RETURN; ++j) {
        if (!f.call[j].guarded) continue;
        const std::vector<unsigned> ops = stk_operands(f.call[j]);
        std::set<unsigned> P;
        for (unsigned p = 0; p < ops.size(); ++p) {
          if (ops[p] < f.N && (f.in[j][ops[p]] & bit) != 0) P.insert(p);
        }
        if (P.empty()) continue;
        std::vector<int> safe;
        std::set<const mrb::Irep *> callees;
        stk_safe(sh, f.call[j].name, P, true, safe, &callees);
        sh.stk_callees.insert(callees.begin(), callees.end());
      }
    }
  }
  for (bool changed = true; changed;) {
    changed = false;
    for (const auto &bf : flows) {
      const mrb::Irep *b = bf.first;
      const EscFlow &f = *bf.second;
      for (std::size_t i = 0; i < f.insns.size(); ++i) {
        if (!sret_site(sh, f.call[i]) || f.bit[i] < 0) continue;
        if (sh.sret_news.count(b) != 0 && sh.sret_news.at(b).count(f.insns[i].pc) != 0) continue;
        unsigned r = f.call[i].a;
        std::size_t j = i + 1;
        for (; j < f.insns.size() && f.insns[j].op == mrb::OP_MOVE && f.insns[j].args.at(1) == r; ++j) r = f.insns[j].args.at(0);
        if (j < f.insns.size() && f.insns[j].op == mrb::OP_RETURN && f.insns[j].args.at(0) == r) {
          sh.sret_news[b].insert(f.insns[i].pc);
          changed = true;
        }
      }
    }
  }
}

// Stack objects in blocks (docs/notes/mrbbc-pathb.md, "Stack objects in blocks"). A block body's news are stack sites
// under the tests of a method's (stk_prepare): the block's function has a frame of its own on the C stack (it makes no
// closure), and its plan escapes the objects before any use that might keep them, a store into an upvar (SETUPVAR), a
// return to its yielder (`next`) and a call that does not keep them included. A block is analyzed when it has no nested
// block and no catch table (esc_flow), and is not a class body's, a define_method's body or a Class.new block.
std::set<const mrb::Irep *> stk_blocks(Shared &sh, const std::set<const mrb::Irep *> &bodies, const mrb::Irep &root, StkFlows &flows) {
  std::set<const mrb::Irep *> all = bodies;
  // the main program: its reps are the methods and classes it defines, which do not see its registers; it makes no closure
  // (BLOCK, LAMBDA and METHOD are not modeled), and its class bodies (EXEC) are passed only the class
  sh.stk_main = &root;
  if (root.catches.empty() && esc_flow(sh, root, 1).ok) {
    sh.stk_blocks.insert(&root);
    all.insert(&root);
  } else {
    sh.stk_main = nullptr;
  }
  for (const auto &bl : sh.block_ids) {
    const mrb::Irep *b = bl.first;
    if (b == nullptr || !b->reps.empty() || !b->catches.empty() || sh.class_blocks.count(b) != 0 ||
        sh.dm_bodies.count(b) != 0 || sh.pruned.count(b) != 0 || all.count(b) != 0)
      continue;
    if (!flows.of(*b).ok) continue;
    sh.stk_blocks.insert(b);
    all.insert(b);
  }
  return all;
}

// Before the operator at the instruction being lowered (opsend_esc_call's): when the plans have a site there, its slow path
// becomes the call (opsend_call); its other paths pass nothing, so the pools' site is safe and the count of moves is read.
void opsend_begin(Ctx &c, const mrb::Insn &in) {
  c.op_send = 0;
  const char *name = opsend_name(in.op);
  if (name == nullptr || c.sh.op_sends.count(name) == 0 || (c.kind != Kind::Method && c.kind != Kind::Block && c.kind != Kind::Main)) return;
  bool site = false;
  if (c.esc != nullptr) {
    const auto it = c.esc->sites.find(c.pc);
    if (it != c.esc->sites.end() && it->second.call.guarded && it->second.call.name == name) {
      site = true;
      if (it->second.tracked) c.line(esc_set(it->second.safe_var, true));
    }
  }
  if (c.stk != nullptr) {
    const auto it = c.stk->sites.find(c.pc);
    if (it != c.stk->sites.end() && it->second.name == name) {
      site = true;
      if (!it->second.before.empty()) {
        const std::string t = c.fresh();
        c.line("(let " + t + " long (load long " + c.stk->ctr + "))");
        c.line("(set " + it->second.before + " " + t + ")");
      }
    }
  }
  if (c.stk != nullptr && c.stk->srets.count(c.pc) != 0) site = true;
  if (!c.sret.empty() && c.sret_pcs.count(c.pc) != 0) site = true;  // (the slot passed on: sret_more)
  if (!site) return;
  c.op_send = in.args.at(0) + 1;
  c.op_name = name;
}

// The number of the program method an operator of recv calls (mrbbc_find_op), its cell's hit taken in place in a word
// layout with 8-byte pointers: the flag, the method epoch unchanged and the same receiver word (the cell's OpIC offsets).
void opsend_find(Ctx &c, const std::string &id, const std::string &recv, const std::string &sym, const std::string &cell) {
  const std::string call = "(call int &\"mrbbc_find_op\" " + recv + " " + sym + " " + cell + ")";
  if (!word_layout() || g_pointer_bytes != 8) {
    c.line("(let " + id + " int " + call + ")");
    return;
  }
  const std::string w = wty();
  const std::string hit = c.fresh(), okp = c.fresh(), ok = c.fresh(), nz = c.fresh();
  c.line("(let " + id + " int (const int -1))");
  c.line("(let " + hit + " bool (const bool 0))");
  c.line("(let " + okp + " (ptr int) (offset " + cell + " 36))");
  c.line("(let " + ok + " int (load int " + okp + "))");
  c.line("(let " + nz + " bool (ne int " + ok + " (const int 0)))");
  c.line("(if " + nz + " (then");
  const std::string epp = c.fresh(), ep = c.fresh(), cur = c.fresh(), sp = c.fresh(), snap = c.fresh(), now = c.fresh();
  c.line("  (let " + epp + " (ptr (ptr long)) (offset " + cell + " 0))");
  c.line("  (let " + ep + " (ptr long) (load (ptr long) " + epp + "))");
  c.line("  (let " + cur + " long (load long " + ep + "))");
  c.line("  (let " + sp + " (ptr long) (offset " + cell + " 8))");
  c.line("  (let " + snap + " long (load long " + sp + "))");
  c.line("  (let " + now + " bool (eq long " + cur + " " + snap + "))");
  c.line("  (if " + now + " (then");
  const std::string rp = c.fresh(), rw = c.fresh(), same = c.fresh();
  c.line("    (let " + rp + " (ptr " + w + ") (offset " + cell + " 16))");
  c.line("    (let " + rw + " " + w + " (load " + w + " " + rp + "))");
  const std::string vw = load_word(c, recv);
  c.line("    (let " + same + " bool (eq " + w + " " + rw + " " + vw + "))");
  c.line("    (if " + same + " (then");
  const std::string ip = c.fresh(), iv = c.fresh();
  c.line("      (let " + ip + " (ptr int) (offset " + cell + " 32))");
  c.line("      (let " + iv + " int (load int " + ip + "))");
  c.line("      (set " + id + " " + iv + ")");
  c.line("      (set " + hit + " (const bool 1))))))))");
  const std::string r = c.fresh();
  c.line("(if " + hit + " (then) (else (let " + r + " int " + call + ") (set " + id + " " + r + ")))");
}

// The slow path of that operator (call_binop's): the program method an object operand's class answers, by number, through
// the branches of a send of the name with the hooks of the plans; mrbbc_binop for -1.
bool opsend_call(Ctx &c, int op, const std::string &dst, const std::string &lhs, const std::string &rhs) {
  const unsigned a = c.op_send - 1;
  if (dst != c.reg(a) || lhs != c.reg(a) || rhs != c.reg(a + 1)) return false;
  Shared &sh = c.sh;
  const std::string name = c.op_name;
  c.op_send = 0;
  if (c.esc != nullptr) {
    const auto it = c.esc->sites.find(c.pc);
    if (it != c.esc->sites.end() && it->second.tracked) c.line(esc_set(it->second.safe_var, false));
  }
  const std::string key = "oargv" + std::to_string(c.pc) + "_" + c.fresh().substr(1);
  const CallArgs ca = emit_call_args(c, key, c.reg(a), a, 1, 0);
  const std::string blk = nil_block(c, "onil" + std::to_string(c.pc) + "_" + c.fresh().substr(1));
  const std::string cell = "mrbbc_opic" + std::to_string(sh.ivar_ics++);
  sh.data << "(global \"" << cell << "\" (array 48 char) 48 8 (static)" << cache_cell_tls() << " (init (zero 0 48)))\n";
  const std::string id = c.fresh(), neg = c.fresh();
  opsend_find(c, id, c.reg(a), "@\"" + symbol_data(sh, name) + "\"", "@\"" + cell + "\"");
  esc_send_hook(c, id, name, a, 1);
  stk_send_hook(c, id, name, a, 1, ca.argv);
  c.fe_defer = true;
  emit_method_branches(c, sh, name, id, c.reg(a), ca.argv, blk, ca.argc, ca.kw);
  c.fe_defer = false;
  emit_unwind_check(c);
  fe_place_done(c);
  c.line("(let " + neg + " bool (lt.s int " + id + " (const int 0)))");
  c.line("(if " + neg + " (then");
  call_binop(c, op, dst, lhs, rhs);
  c.line("))");
  c.op_send = a + 1;
  return true;
}

// Blocks given to program methods that do not let them escape (docs/notes/mrbbc-pathb.md, "Blocks given to program
// methods"). `obj.each { |x| }` of a program's `def each; ...; yield x; ...; end` made a closure on the heap at each BLOCK,
// and each yield went through mrbbc_yield and the mrbbc_user_yield dispatcher. When the lookup finds a method whose body
// keeps no reference to its block (pblk_body), the closure is a record in the caller's C frame instead (mrbbc_block_rec),
// and the method runs as its second entry mrb_m<n>_y, which reads the record's frame and block number once and calls the
// block's function at each yield. Any other callee (a method defined later, another method of the name, method_missing, a
// builtin, a native method) gets the closure on the heap (mrbbc_blk_promote, before the branches or at the start of a call
// another path lowers), as before.
//
// The body: a method with no blocks of its own, no super or zsuper, and no name that can take or see its block another way
// (proc, lambda, binding, send, ...). Its block is read only by a BLKPUSH right before a BLKCALL of the same register (a
// yield), and, with &b, the registers that may hold the parameter (block_flow) are read only by a MOVE, a conditional jump
// or `b.call(args)` (a SEND of call on a register that must hold it, no splat or keywords, not passed as an argument).
const PblkBody &pblk_body(Shared &sh, const mrb::Irep &body) {
  PblkBody &pb = sh.pb.bodies[&body];
  if (pb.done) return pb;
  pb.done = true;
  if (!body.reps.empty() || sh.pruned.count(&body) != 0 || sh.dm_bodies.count(&body) != 0) return pb;
  Params pr;
  if (!body_params(body, pr)) return pb;
  static const std::set<std::string> sees_block = {
      "proc", "lambda", "Proc", "binding", "local_variables", "eval", "instance_eval", "instance_exec", "class_eval",
      "class_exec", "module_eval", "module_exec", "send", "__send__", "public_send", "method", "define_method",
      "define_singleton_method", "to_proc"};
  for (const std::string &s : body.syms) {
    if (sees_block.count(s) != 0) return pb;
  }
  if (pr.blk && sh.defined.count("call") != 0) return pb;
  const std::vector<mrb::Insn> &insns = decode_lowered(body);
  const BlockFlow flow = block_flow(body, pr);
  std::set<std::size_t> yields, calls;
  for (std::size_t i = 1; i < insns.size(); ++i) {
    const mrb::Insn &in = insns[i];
    const auto &x = in.args;
    if (in.op == mrb::OP_SUPER || in.op == mrb::OP_ARGARY) return pb;
    if (in.op == mrb::OP_BLKPUSH) {
      if (in.ext != 0 || (x[1] & 0xf) != 0 || i + 1 >= insns.size() || insns[i + 1].op != mrb::OP_BLKCALL ||
          insns[i + 1].ext != 0 || insns[i + 1].args[0] != x[0])
        return pb;
      continue;
    }
    const BlockRegisters &st = block_registers(flow, in.pc);
    auto holder = [&](unsigned r) { return st.may.count(r) != 0; };
    if (in.op == mrb::OP_BLKCALL) {
      if (insns[i - 1].op != mrb::OP_BLKPUSH || insns[i - 1].args[0] != x[0]) return pb;
      for (unsigned r = x[0] + 1; r <= x[0] + x[1]; ++r) {
        if (holder(r)) return pb;
      }
      yields.insert(in.pc);
      continue;
    }
    if (st.may.empty()) continue;
    if (in.op == mrb::OP_MOVE || cond_jump(in.op)) continue;
    if ((in.op == mrb::OP_SEND || in.op == mrb::OP_SEND0) && in.ext == 0 && sym_at(body, x[1], in.pc) == "call" &&
        st.must.count(x[0]) != 0) {
      const unsigned n = in.op == mrb::OP_SEND ? (x[2] & 0x0f) : 0, k = in.op == mrb::OP_SEND ? (x[2] >> 4) : 0;
      if (k != 0 || n == 15) return pb;
      for (unsigned r = x[0] + 1; r <= x[0] + n + 1; ++r) {
        if (holder(r)) return pb;
      }
      calls.insert(in.pc);
      continue;
    }
    if (in.op == mrb::OP_SENDB && in.ext == 0) {
      // h.each(&b): the block register must hold the parameter, and nothing else of the call may
      const unsigned n = x[2] & 0x0f, k = x[2] >> 4;
      const std::string &name = sym_at(body, x[1], in.pc);
      int kind = -1;
      if (n == 0 && name == "each") kind = kItEach;
      else if (n == 0 && (name == "map" || name == "collect")) kind = kItMap;
      else if (n == 0 && name == "times") kind = kItTimes;
      else if (n == 1 && name == "upto") kind = kItUpto;
      else if (n == 1 && name == "downto") kind = kItDownto;
      if (kind >= 0 && k == 0 && st.must.count(block_reg(x[0], n, k)) != 0) {
        for (unsigned r = x[0]; r <= x[0] + n; ++r) {
          if (holder(r)) return pb;
        }
        pb.fwds[in.pc] = kind;
        continue;
      }
    }
    const RegUse u = reg_use(in);
    if (u.all) return pb;
    for (unsigned r : u.use) {
      if (holder(r)) return pb;
    }
  }
  pb.ok = true;
  pb.yields = std::move(yields);
  pb.calls = std::move(calls);
  return pb;
}

// The sites of a caller (a method or the main program, with no catch table): a SENDB or SSENDB of n < 15 positional
// arguments and no keywords, right after the BLOCK that writes its block register (a temporary), that no jump lands on,
// whose block the second entry can call as mrbbc_yield would (iter_block_ok: depth 1, no closure of its own, no &b), and
// whose name has a method that pblk_body accepts. Each such method's second entry calls the site's block directly.
// BLK_REC_WIDE adds two kinds of site. In a body with a catch table the record is a slot of the function the site's code is
// in, which may be a region's: the block register is made nil after every protect call of the body (pblk_region_drop), since
// the region's C frame is gone then and the register is still a root. In a block body (nested) the record is filled as
// mrbbc_block_nested fills a closure (mrbbc_block_rec_nested); a second entry calls a block as a method's own (pblk_direct),
// so such a site has no methods of its own and is a compact send's (BLK_REC_DYN) or none.
void pblk_sites(Shared &sh, const mrb::Irep &irep, bool nested = false) {
  const bool wide = g_blk_rec_wide && !g_module_mode;
  if (!irep.catches.empty() && !wide) return;
  if (nested && !(wide && g_blk_rec_dyn && compact_sends())) return;
  const std::vector<mrb::Insn> &insns = decode_lowered(irep);
  const std::set<std::size_t> landing = landing_pcs(irep, insns);
  std::map<std::size_t, PblkSite> out;
  for (std::size_t j = 1; j < insns.size(); ++j) {
    const mrb::Insn &in = insns[j], &prev = insns[j - 1];
    if ((in.op != mrb::OP_SENDB && in.op != mrb::OP_SSENDB) || prev.op != mrb::OP_BLOCK || in.ext != 0 || prev.ext != 0)
      continue;
    const unsigned a = in.args[0], n = in.args[2] & 0x0f, k = in.args[2] >> 4;
    if (k != 0 || n == 15 || prev.args[0] != block_reg(a, n, 0) || prev.args[0] < irep.nlocals) continue;
    if (landing.count(in.pc) != 0) continue;
    const std::string &name = sym_at(irep, in.args[1], in.pc);
    const auto named = sh.methods_named.find(name);
    if (named == sh.methods_named.end()) continue;
    const mrb::Irep &body = child_at(irep, prev.args[1], prev.pc);
    if (!iter_block_ok(sh, body)) continue;
    PblkSite s;
    for (int m : named->second) {
      if (m < 0 || static_cast<std::size_t>(m) >= sh.methods.size() || sh.methods[m] == nullptr || m == sh.dm_id ||
          m == sh.dyn_reader || m == sh.dyn_writer)
        continue;
      if (pblk_body(sh, *sh.methods[m]).ok) s.ids.insert(m);
    }
    // BLK_REC_DYN: with none, the site still makes a record when its call may be a compact send, whose runtime call keeps
    // the record for a callee of mrbbc_yield_only and moves it to the heap for any other (pblk_fallback, yield_only_data)
    if (nested) s.ids.clear();
    if (s.ids.empty() && !(g_blk_rec_dyn && compact_sends())) continue;
    s.block_pc = prev.pc;
    s.call_pc = in.pc;
    s.reg = prev.args[0];
    s.bid = number_of(sh.block_ids, body, "block");
    s.name = name;
    for (int m : s.ids) sh.pb.blocks[m].insert(s.bid);
    out[in.pc] = std::move(s);
  }
  if (!out.empty()) sh.pb.sites[&irep] = std::move(out);
}

// Before the lowering: the sites of the main program and of every method body. A record's address must be a value, which a
// 4-byte value of a 64-bit target cannot hold (its objects are in an arena below 2 GB), so that layout has none.
void pblk_prepare(Shared &sh, const mrb::Irep &root) {
  if (g_value_bytes == 4 && g_pointer_bytes == 8) return;
  pblk_sites(sh, root);
  for (std::size_t m = 0; m < sh.methods.size(); ++m) {
    if (sh.methods[m] != nullptr && sh.pruned.count(sh.methods[m]) == 0 && static_cast<int>(m) != sh.dm_id)
      pblk_sites(sh, *sh.methods[m]);
  }
  for (const mrb::Irep *b : sh.blocks) {
    if (b != nullptr && sh.pruned.count(b) == 0 && sh.dm_bodies.count(b) == 0) pblk_sites(sh, *b, true);
  }
}

// After a protect call of the function being lowered (BLK_REC_WIDE): the block registers of the body's sites are made nil
// when they hold a record, which may be a slot of the region function that has just returned or was left by a raise. No
// record of the body is live here: a site's BLOCK is the instruction before its call, and neither is a region's edge.
void pblk_region_drop(Ctx &c) {
  const auto it = c.sh.pb.sites.find(&c.irep);
  if (it == c.sh.pb.sites.end()) return;
  std::set<unsigned> regs;
  for (const auto &e : it->second) regs.insert(e.second.reg);
  for (unsigned r : regs) c.line("(eval (call void &\"mrbbc_blk_rec_drop\" " + c.reg(r) + "))");
}

// The instruction at pc of the function being lowered: its site, which the call's emit_method_branches takes.
void pblk_enter(Ctx &c, std::size_t pc) {
  c.pb_site = nullptr;
  c.pb_taken = false;
  if (c.sh.pb.entry >= 0 && c.sh.methods[c.sh.pb.entry] == &c.irep) {
    const auto f = c.sh.pb.fwd_sites.find(&c.irep);
    if (f == c.sh.pb.fwd_sites.end()) return;
    const auto s = f->second.find(pc);
    if (s != f->second.end()) c.pb_site = &s->second;
    return;
  }
  const auto it = c.sh.pb.sites.find(&c.irep);
  if (it == c.sh.pb.sites.end()) return;
  const auto s = it->second.find(pc);
  if (s != it->second.end()) c.pb_site = &s->second;
}

// The BLOCK of a site: the closure is a record of this frame (a slot that is no root), in the block register.
bool pblk_block(Ctx &c, std::size_t pc, unsigned dst) {
  const auto it = c.sh.pb.sites.find(&c.irep);
  if (it == c.sh.pb.sites.end()) return false;
  for (const auto &e : it->second) {
    const PblkSite &s = e.second;
    if (s.block_pc != pc || s.reg != dst) continue;
    // One record per function: a site's BLOCK is the instruction before its call, so no two of them are live at once.
    const std::string rec = "pbrec";
    if (std::find_if(c.raw_slots.begin(), c.raw_slots.end(), [&](const auto &r) { return r.first == rec; }) == c.raw_slots.end())
      c.raw_slots.emplace_back(rec, blk_rec_bytes());
    if (c.kind == Kind::Block) {
      // a block's site: the record's level 1 is this block's creator (%3) and its disp that and this block's (%5), as
      // mrbbc_block_nested's closure; its owners are the running closure's when this frame is on the heap
      c.line("(eval (call void &\"mrbbc_block_rec_nested\" " + c.reg(dst) + " $\"" + rec + "\" (const long " + num(s.bid) + ") " +
             c.reg(0) + " $\"frame\" %4 %3 %5 (const long " + num(c.sh.depth.at(&c.irep) - 1) + ") (const int " +
             (c.owns ? "1" : "0") + ")))");
      return true;
    }
    c.line("(eval (call void &\"mrbbc_block_rec\" " + c.reg(dst) + " $\"" + rec + "\" (const long " + num(s.bid) + ") " +
           c.reg(0) + " $\"frame\" $\"frame\"))");
    return true;
  }
  return false;
}

const PblkSite *pblk_take(Ctx &c, const std::string &name) {
  if (c.pb_site == nullptr || c.pb_taken || c.pb_site->name != name) return nullptr;
  c.pb_taken = true;
  return c.pb_site;
}

// Before the branches of a site's call: the record stays for the methods of s.ids (asked: their branches call the second
// entry), and moves to the heap for any other id (none is asked when the shared dispatcher runs the call).
void pblk_prelude(Ctx &c, const PblkSite &s, const std::string &id, std::vector<int> ids, bool asked) {
  std::sort(ids.begin(), ids.end());
  ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
  asked = asked || !(g_shared_dispatch && ids.size() > 1);  // (the count emit_method_branches tests, without duplicates)
  const std::string skip = "\"pbs" + c.fresh().substr(1) + "\"";
  if (asked) {
    std::vector<int> kept;
    for (int m : ids)
      if (s.ids.count(m) != 0) kept.push_back(m);
    emit_id_in(c, id, kept, "(goto " + skip + ")");
  }
  if (s.fwd) {
    const std::string ok = c.fresh(), h = c.fresh();
    c.line("(let " + ok + " int (call int &\"mrbbc_blk_fwd_safe\" " + id + " " + c.reg(s.recv) + " (const int " + num(s.kind) +
           ")))");
    c.line("(let " + h + " bool (ne int " + ok + " (const int 0)))");
    c.line("(if " + h + " (then (goto " + skip + ")))");
  }
  c.line("(eval (call void &\"mrbbc_blk_promote\" " + c.reg(s.reg) + "))");
  c.line("(label " + skip + ")");
}

// The branch of method m at a site: its second entry when m is one of the site's methods.
std::string pblk_call(const PblkSite *s, int m, const std::string &args, std::string call) {
  if (s == nullptr || s->fwd || s->ids.count(m) == 0) return call;
  return "(eval (call void &\"mrb_m" + std::to_string(m) + "_y\" " + args + "))";
}

// BLK_REC_DYN: whether the code of a site's call, from mark on, may be handed the record. Its first use of the block
// register reg is a compact send with a block (mrbbc_send_ic_blk), a statement of the call's own level (in no branch) that
// no jump before it passes over; that send leaves a record only after a method that only yields ran or when no method
// answered and the site runs the name's builtins itself, and has moved it to the heap otherwise. Every later statement that
// names the register or calls anything (the builtins of the name) gets a promotion before it, which does nothing to a
// closure of the heap, and must be a plain statement (eval or let) for that.
// The code with those promotions is put in out.
bool blk_rec_dyn_code(const std::string &s, std::size_t mark, const std::string &reg, std::string &out) {
  auto names = [&](const std::string &line) {
    for (std::size_t at = line.find(reg); at != std::string::npos; at = line.find(reg, at + reg.size())) {
      const std::size_t end = at + reg.size();
      if (end >= line.size() || std::isdigit(static_cast<unsigned char>(line[end])) == 0) return true;  // (not %12 in %123)
    }
    return false;
  };
  std::vector<std::string> lines;
  for (std::size_t at = mark; at < s.size();) {
    const std::size_t nl = s.find('\n', at);
    lines.push_back(s.substr(at, (nl == std::string::npos ? s.size() : nl) - at));
    at = nl == std::string::npos ? s.size() : nl + 1;
  }
  const std::string send = "&\"mrbbc_send_ic_blk\"";
  std::size_t first = lines.size();
  long depth = 0;
  for (std::size_t k = 0; k < lines.size(); ++k) {
    if (names(lines[k])) {
      if (lines[k].find(send) == std::string::npos || depth != 0) return false;
      first = k;
      break;
    }
    bool quoted = false;
    for (char ch : lines[k]) {
      if (ch == '"') quoted = !quoted;
      else if (!quoted && ch == '(') ++depth;
      else if (!quoted && ch == ')') --depth;
    }
  }
  if (first == lines.size()) return false;
  // a jump before the send to a label after it would reach the later uses with the record
  for (std::size_t k = first + 1; k < lines.size(); ++k) {
    const std::size_t lab = lines[k].find("(label ");
    if (lab == std::string::npos) continue;
    const std::size_t q = lines[k].find(')', lab);
    const std::string target = "(goto " + lines[k].substr(lab + 7, q - lab - 7) + ")";
    for (std::size_t b = 0; b < first; ++b)
      if (lines[b].find(target) != std::string::npos) return false;
  }
  out = s.substr(0, mark);
  for (std::size_t k = 0; k < lines.size(); ++k) {
    // (a call that does not name the register may still read it through the argument registers before it; the landing of
    // a pending exit, mrbbc_block_site, reads no block)
    const bool reads = names(lines[k]) || (lines[k].find("(call ") != std::string::npos &&
                                           lines[k].find("&\"mrbbc_block_site\"") == std::string::npos);
    if (k > first && reads && lines[k].find(send) == std::string::npos) {
      const std::size_t text = lines[k].find_first_not_of(' ');
      if (text == std::string::npos || (lines[k].compare(text, 6, "(eval ") != 0 && lines[k].compare(text, 5, "(let ") != 0))
        return false;
      // the runtime's iterators that only yield take the record: Integer#times and fetch's block as they are, the iter
      // family (mrbbc_iter) for a plain Array or a Hash, which the runtime tests (mrbbc_blk_promote_iter)
      const std::string iter = "(eval (call void &\"mrbbc_iter\" ";
      const std::string times = "(eval (call void &\"mrbbc_int_times\" ", fetch = "(eval (call void &\"mrbbc_hash_fetch_blk\" ";
      const bool pure = lines[k].compare(text, times.size(), times) == 0 || lines[k].compare(text, fetch.size(), fetch) == 0;
      std::string recv, code;
      if (lines[k].compare(text, iter.size(), iter) == 0) {
        std::istringstream words(lines[k].substr(text + iter.size()));
        std::string dst, blk, rest;
        words >> dst >> recv >> blk;
        std::getline(words, rest);
        const std::size_t close = rest.find("))");
        if (blk == reg && recv != reg && dst != reg && close != std::string::npos && rest.compare(0, 12, " (const int ") == 0)
          code = rest.substr(1, close);
      }
      if (!code.empty()) out += "  (eval (call void &\"mrbbc_blk_promote_iter\" " + reg + " " + recv + " " + code + "))\n";
      else if (!pure) out += "  (eval (call void &\"mrbbc_blk_promote\" " + reg + "))\n";
    }
    out += lines[k];
    if (k + 1 < lines.size() || (!s.empty() && s.back() == '\n')) out += "\n";
  }
  return true;
}

// The data item mrbbc_yield_only (BLK_REC_DYN): a character per method number, '1' for a body that only yields its block
// (pblk_body, and no &b parameter: the method's first entry runs with the record as its block), '0' for any other. The
// runtime's compact send reads it for a record it is handed.
void yield_only_data(Shared &sh) {
  if (!(g_blk_rec_dyn && compact_sends()) || (g_value_bytes == 4 && g_pointer_bytes == 8)) return;
  std::string bits(static_cast<std::size_t>(g_method_base) + sh.methods.size(), '0');
  for (std::size_t m = 0; m < sh.methods.size(); ++m) {
    const int id = g_method_base + static_cast<int>(m);
    if (sh.methods[m] == nullptr || id == sh.dm_id || id == sh.dyn_reader || id == sh.dyn_writer) continue;
    Params pr;
    if (!body_params(*sh.methods[m], pr) || pr.blk) continue;
    if (pblk_body(sh, *sh.methods[m]).ok) bits[static_cast<std::size_t>(id)] = '1';
  }
  add_data(sh, "mrbbc_yield_only", bits);
}

// The data item mrbbc_kw_direct_names (KW_REC): "ID:R:a,b,c;" for each method whose body takes its keywords from a record
// (kw_direct_body): its number, the count of its required keywords, and its keywords' names with the required ones first.
// The main program hands it to the runtime (mrbbc_kw_direct, as mrbbc_reqkw its table), whose compact send of literal
// keywords (mrbbc_send_ic_kw) gives such a method the record when the call's keys are names of that list, and the Hash to
// any other callee.
std::string kw_direct_table(const Shared &sh) {
  std::string t;
  if (!kw_rec_on()) return t;
  for (std::size_t m = 0; m < sh.methods.size(); ++m) {
    const int id = g_method_base + static_cast<int>(m);
    if (sh.methods[m] == nullptr || id == sh.dm_id || id == sh.dyn_reader || id == sh.dyn_writer) continue;
    if (sh.pruned.count(sh.methods[m]) != 0 || sh.dm_bodies.count(sh.methods[m]) != 0) continue;
    std::vector<std::string> names;
    std::size_t nreq = 0;
    if (!kw_direct_body(*sh.methods[m], &names, &nreq)) continue;
    t += std::to_string(id) + ":" + std::to_string(nreq) + ":";
    for (std::size_t i = 0; i < names.size(); ++i) t += (i != 0 ? "," : "") + names[i];
    t += ";";
  }
  return t;
}

// After the instruction at mark: a site whose call another path lowered (a builtin of the name, send, the shared dispatcher's
// find_and_call, ...) moves its record to the heap at the start of the call's code.
void pblk_fallback(Ctx &c, std::streamoff mark) {
  if (c.pb_site != nullptr && !c.pb_taken) {
    const PblkSite &site = *c.pb_site;
    std::string s = c.body.str();
    const std::string blk = site.fwd ? std::string("%2") : c.reg(site.reg);
    std::string add = "  (eval (call void &\"mrbbc_blk_promote\" " + blk + "))\n";
    // BLK_REC_DYN: the call is compact sends and nothing else reads the block register: mrbbc_send_ic_blk moves the record
    // to the heap unless the method it finds only yields its block (mrbbc_yield_only), so no promotion here
    std::string kept;
    if (!site.fwd && g_blk_rec_dyn && compact_sends() && blk_rec_dyn_code(s, static_cast<std::size_t>(mark), blk, kept)) {
      c.body.str("");
      c.body << kept;
      c.pb_site = nullptr;
      return;
    }
    if (site.fwd && c.sh.defined.count(site.name) == 0 && c.sh.native_names.count(site.name) == 0) {
      // a name only the runtime defines (the closed world of lower_send's builtins): its iterator, which on a plain
      // receiver keeps no reference to the block
      const std::string ok = c.fresh(), h = c.fresh();
      add = "  (let " + ok + " int (call int &\"mrbbc_blk_fwd_safe\" (const int -1) " + c.reg(site.recv) + " (const int " +
            num(site.kind) + ")))\n  (let " + h + " bool (ne int " + ok + " (const int 0)))\n  (if " + h + " (then) (else" +
            add.substr(1, add.size() - 2) + "))\n";
    }
    s.insert(static_cast<std::size_t>(mark), add);
    c.body.str("");
    c.body << s;
  }
  c.pb_site = nullptr;
}

// The prologue of a second entry (mrb_m<n>_y): the record's frame (the caller's) and block number, read once.
void pblk_entry_prologue(Ctx &c, const mrb::Irep &irep, Kind kind) {
  Shared &sh = c.sh;
  if (kind != Kind::Method || sh.pb.entry < 0 || sh.methods[sh.pb.entry] != &irep) return;
  c.pb_frame = c.fresh();
  c.pb_id = c.fresh();
  c.line("(let " + c.pb_frame + " (ptr unsigned_char) (call (ptr unsigned_char) &\"mrbbc_blk_frame\" %2))");
  c.line("(let " + c.pb_id + " long (call long &\"mrbbc_blk_id\" %2))");
}

// A BLKPUSH of a second entry's block: the record its site passed, which is not nil.
bool pblk_push(Ctx &c, unsigned dst) {
  if (c.pb_frame.empty()) return false;
  c.line("(copy " + vsize() + " " + c.reg(dst) + " %2)");
  return true;
}

// A yield (BLKCALL) or `b.call(args)` of a second entry's block, R[a] = the block's value of R[a+1] .. R[a+n]: argv[0] is
// the block's self (the caller's R(0)), and the site's block function is called with the caller's frame as its frame and
// home, as mrbbc_yield calls it for such a block. A block number no site passes (none, unless the record was not one)
// takes the yield's usual path. Not in a protected region (its function has no record).
bool pblk_direct(Ctx &c, std::size_t pc, unsigned a, unsigned n, bool call) {
  Shared &sh = c.sh;
  if (c.pb_frame.empty() || sh.pb.entry < 0) return false;
  const PblkBody &pb = pblk_body(sh, c.irep);
  if ((call ? pb.calls : pb.yields).count(pc) == 0) return false;
  const std::string argv = "argv" + std::to_string(pc);
  c.add_slot(argv, kV() * (static_cast<std::size_t>(n) + 1));
  for (unsigned i = 1; i <= n; ++i) {
    const std::string p = c.fresh();
    c.line("(let " + p + " (ptr unsigned_char) (offset $\"" + argv + "\" " + num(kV() * i) + "))");
    c.line("(copy " + vsize() + " " + p + " " + c.reg(a + i) + ")");
  }
  c.line("(copy " + vsize() + " $\"" + argv + "\" " + c.pb_frame + ")");
  const std::string done = done_label(c);
  for (int b : sh.pb.blocks[sh.pb.entry]) {
    const std::string h = c.fresh();
    c.line("(let " + h + " bool (eq long " + c.pb_id + " (const long " + num(b) + ")))");
    c.line("(if " + h + " (then (eval (call void &\"mrb_b" + num(b) + "\" " + c.reg(a) + " $\"" + argv + "\" (const long " +
           num(n) + ") " + c.pb_frame + " " + c.pb_frame + " " + c.pb_frame + ")) (goto " + done + ")))");
  }
  c.line("(eval (call void &\"" + std::string(call ? "mrbbc_call_block" : "mrbbc_yield") + "\" " + c.reg(a) + " " + c.reg(a) +
         " $\"" + argv + "\" (const long " + num(n) + ")))");
  c.line("(label " + done + ")");
  emit_unwind_check(c);
  return true;
}

// Floats across calls (lower_irep's fnew_site): R[a] = R[a].new(R[a+1] .. R[a+n]) tried as the simple new first, with the
// arguments in args that an operator left unboxed staged as doubles (mrbbc_flt_stage) for their instance variables to keep
// (mrbbc_new_simple_flt). When it applies, the code jumps to the returned label, past the call's lowering; otherwise those
// arguments are boxed into their registers and the call's own lowering follows.
// FLT_CONV: the code (zero_arg_method's) of a send of no argument that takes its receiver, an operator's result, as an
// unboxed Float (mrbbc_flt_send0), or -1: to_i or truncate, in a program that defines no method of the name (a `def to_i`
// anywhere, Float's included, makes the send a lookup of the boxed value, as before). The send is then the builtin's for
// every receiver (lower_send's `zero`), and a register whose flag is set holds a Float. --no-flt-inline turns it off.
int fconv_code(const Shared &sh, const mrb::Irep &irep, const mrb::Insn &in) {
  if (!flt_inline() || g_module_mode || (in.op != mrb::OP_SEND && in.op != mrb::OP_SEND0)) return -1;
  if (in.op == mrb::OP_SEND && in.args.at(2) != 0) return -1;
  if (in.args.at(1) >= irep.syms.size()) return -1;
  const std::string name = sym_at(irep, in.args.at(1), in.pc);
  if ((name != "to_i" && name != "truncate") || sh.defined.count(name) != 0 || sh.native_names.count(name) != 0 ||
      sh.methods_named.count(name) != 0)
    return -1;
  return name == "to_i" ? kMToI : kMTruncate;
}

// FLT_ROUND: abs (1), ceil (2) or floor (3) with no argument, a send that takes its receiver, an operator's result, as an
// unboxed Float, or 0; under FLT_CONV's conditions (no method of the name anywhere in the program, not module mode), in the
// 8-byte word layout without counts. abs is the double's (its result stays unboxed for a reader that takes it so, else it
// is boxed once); ceil and floor of a value well inside the small Integers are the Integer. A register whose flag is not
// set, and a value out of that range (boxed first), take the send as before. --no-flt-round turns it off.
int fround_kind(const Shared &sh, const mrb::Irep &irep, const mrb::Insn &in) {
  if (!g_flt_round || !flt_inline() || !num_short() || g_module_mode || (in.op != mrb::OP_SEND && in.op != mrb::OP_SEND0)) return 0;
  if (in.ext != 0 || (in.op == mrb::OP_SEND && in.args.at(2) != 0)) return 0;
  if (in.args.at(1) >= irep.syms.size()) return 0;
  const std::string name = sym_at(irep, in.args.at(1), in.pc);
  const int kind = name == "abs" ? 1 : name == "ceil" ? 2 : name == "floor" ? 3 : 0;
  if (kind == 0 || sh.defined.count(name) != 0 || sh.native_names.count(name) != 0 || sh.methods_named.count(name) != 0) return 0;
  return kind;
}

// FLT_ROUND's code for the unboxed receiver u of R[a] (inside the test of its flag): abs into `keep` (the result stays
// unboxed) or a box in R[a]; ceil and floor in range as the Integer in R[a]. Each of these ends at `done`; a ceil or floor
// out of range (or of a NaN) leaves the box in R[a] for the send's code, which follows.
void emit_fround(Ctx &c, int kind, unsigned a, const Unboxed &u, const Unboxed *keep, const std::string &done) {
  c.line("(if " + u.flag + " (then");
  if (kind == 1) {
    // |d|: 0.0 - d below zero, else d + 0.0 (which makes -0.0 the 0.0 that fabs gives, and leaves a NaN one)
    const std::string z = c.fresh(), neg = c.fresh(), r = c.fresh(), n = c.fresh();
    c.line("(let " + z + " double (i2f double (const long 0)))");
    c.line("(let " + neg + " bool (lt.f double " + u.d + " " + z + "))");
    c.line("(let " + r + " double (fadd double " + u.d + " " + z + "))");
    c.line("(if " + neg + " (then (let " + n + " double (fsub double " + z + " " + u.d + ")) (set " + r + " " + n + ")))");
    if (keep != nullptr) {
      c.line("(set " + keep->d + " " + r + ")");
      c.line("(set " + keep->flag + " (const bool 1))");
    } else {
      c.line("(eval (call void &\"mrbbc_flt_box\" " + c.reg(a) + " " + r + "))");
    }
    c.line("(goto " + done + ")))");
    return;
  }
  const std::string lo = c.fresh(), hi = c.fresh(), x = c.fresh(), y = c.fresh(), t = c.fresh(), f = c.fresh(), off = c.fresh(),
                    v = c.fresh(), w = c.fresh(), tg = c.fresh(), q = c.fresh(), adj = c.fresh();
  c.line("(let " + lo + " double (i2f double (const long -4000000000000000000)))");
  c.line("(let " + hi + " double (i2f double (const long 4000000000000000000)))");
  c.line("(let " + x + " bool (lt.f double " + lo + " " + u.d + "))");
  c.line("(let " + y + " bool (lt.f double " + u.d + " " + hi + "))");
  c.line("(if " + x + " (then (if " + y + " (then");
  // the truncation, then one more away from it when it is on the wrong side of the value
  c.line("(let " + t + " long (cf2i long " + u.d + "))");
  c.line("(let " + f + " double (i2f double " + t + "))");
  c.line("(let " + off + " bool (lt.f double " + (kind == 2 ? f + " " + u.d : u.d + " " + f) + "))");
  c.line("(let " + v + " long (wadd long " + t + " (const long 0)))");
  c.line("(if " + off + " (then (let " + adj + " long (" + (kind == 2 ? "wadd" : "wsub") + " long " + t + " (const long 1))) (set " + v +
         " " + adj + ")))");
  c.line("(let " + w + " long (wshl long " + v + " (const long 1)))");
  c.line("(let " + tg + " long (or long " + w + " (const long 1)))");
  c.line("(let " + q + " (ptr long) (offset " + c.reg(a) + " 0))");
  c.line("(store long " + q + " " + tg + ")");
  c.line("(goto " + done + ")))))");
  c.line("(eval (call void &\"mrbbc_flt_box\" " + c.reg(a) + " " + u.d + "))))");
}

std::string emit_fnew_fast(Ctx &c, unsigned a, unsigned n, const std::vector<std::pair<unsigned, Unboxed>> &args) {
  Shared &sh = c.sh;
  sh.sinit_used = true;
  const std::string cell = "mrbbc_sinitc" + std::to_string(sh.ivar_ics++);
  sh.data << "(global \"" << cell << "\" (array 128 char) 128 8 (static)" << cache_cell_tls() << " (init (zero 0 128)))\n";
  const std::string mask = c.fresh(), ok = c.fresh(), okb = c.fresh(), done = "\"fnew" + c.fresh().substr(1) + "\"";
  c.line("(let " + mask + " long (const long 0))");
  for (const auto &f : args) {
    const unsigned i = f.first - a - 1;
    const std::string m2 = c.fresh();
    c.line("(if " + f.second.flag + " (then (eval (call void &\"mrbbc_flt_stage\" (const long " + num(i) + ") " + f.second.d +
           ")) (let " + m2 + " long (or long " + mask + " (const long " + num(1LL << i) + "))) (set " + mask + " " + m2 + ")))");
  }
  const std::string rec = stk_new_rec(c, a, n);  // (objects kept on the stack)
  c.line("(let " + ok + " int (call int &\"" + (rec.empty() ? "mrbbc_new_simple_flt" : "mrbbc_new_stack_flt") + "\" " +
         c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " (const long " + num(n) + ") @\"" + cell +
         "\" @\"mrbbc_sinits\" " + mask + (rec.empty() ? "" : " " + rec) + "))");
  c.line("(let " + okb + " bool (ne int " + ok + " (const int 0)))");
  if (c.esc != nullptr) {
    const auto it = c.esc->sites.find(c.pc);
    if (it != c.esc->sites.end() && it->second.call.fresh && it->second.call.a == a && it->second.call.n == n &&
        !it->second.new_var.empty())
      c.line("(set " + it->second.new_var + " " + okb + ")");
  }
  c.line("(if " + okb + " (then (goto " + done + ")))");
  for (const auto &f : args) {
    c.line("(if " + f.second.flag + " (then (eval (call void &\"mrbbc_flt_box\" " + c.reg(f.first) + " " + f.second.d + "))))");
  }
  return done;
}

// Methods specialized by argument types (docs/notes/mrbbc-pathb.md, "Methods specialized by argument types"). A call site
// whose arguments' kinds (TyK) the type facts prove calls, in the branch of a method the lookup found, an entry of that method
// lowered with those facts seeded for its parameters (mrb_m<n>_t<k>), so that its operators on them need no tag tests. The
// argument vector and every other part of the call are as for mrb_m<n>; only the facts differ, so the entry is right for any
// caller whose arguments have them, and the open world is the lookup's: any other id, send, the shared dispatcher, super and
// method_missing call mrb_m<n>.
constexpr std::size_t kSpecMaxInsns = 200;  // the largest body specialized (instructions), when it has a loop
constexpr std::size_t kSpecMaxFlat = 60;    // and when it has none
constexpr std::size_t kSpecMaxVariants = 4;  // the most entries of one method
constexpr std::size_t kSpecBudget = 4000;   // the most instructions of all the entries of a module

// Whether a build without mruby-complex (no Complex value; type_facts' no_complex).
bool spec_no_complex(const Shared &sh) {
  bool no_complex = false;
  if (sh.gems != nullptr) {
    for (const std::string &h : sh.gems->hidden_classes()) no_complex = no_complex || h == "Complex";
  }
  return no_complex;
}

// The loops of irep: the [target, jump] pc ranges of its backward jumps.
const std::vector<std::pair<std::size_t, std::size_t>> &spec_loops(Shared &sh, const mrb::Irep &irep) {
  const auto it = sh.spec.loops.find(&irep);
  if (it != sh.spec.loops.end()) return it->second;
  std::vector<std::pair<std::size_t, std::size_t>> out;
  for (const mrb::Insn &in : decode_lowered(irep)) {
    std::size_t t = SIZE_MAX;
    if (in.op == mrb::OP_JMP) t = jump_target(in, s16(in.args.at(0)));
    if (cond_jump(in.op)) t = jump_target(in, s16(in.args.at(1)));
    if (t <= in.pc) out.emplace_back(t, in.pc);
  }
  return sh.spec.loops[&irep] = std::move(out);
}

// Whether a call of body at pc of the function being lowered is worth an entry: the call is in a loop of its function or
// in a block (which an iterator may call many times), or body has a loop or calls its own name (recursion).
bool spec_hot(Ctx &c, const mrb::Irep &body, std::size_t pc) {
  if (c.kind == Kind::Block || &c.irep == &body || !spec_loops(c.sh, body).empty()) return true;
  const auto name = c.sh.method_names.find(&body);
  for (const mrb::Insn &in : decode_lowered(body)) {
    if ((in.op == mrb::OP_SEND || in.op == mrb::OP_SSEND) && name != c.sh.method_names.end() &&
        in.args.at(1) < body.syms.size() && sym_at(body, in.args.at(1), in.pc) == name->second)
      return true;
  }
  for (const auto &l : spec_loops(c.sh, c.irep)) {
    if (l.first <= pc && pc <= l.second) return true;
  }
  return false;
}

// The number of required parameters of method m when it may have specialized entries, else -1: a program body (not an
// accessor, a define_method or run-time accessor body, a pruned one) of required parameters only (and maybe &b), with no
// catch table, of at most kSpecMaxInsns instructions with a loop or kSpecMaxFlat without.
long spec_body(Shared &sh, int m) {
  if (m < g_method_base || m >= method_end(sh) || m == sh.dm_id || m == sh.dyn_reader || m == sh.dyn_writer ||
      sh.accessors.count(m) != 0)
    return -1;
  const mrb::Irep *body = method_body(sh, m);
  if (body == nullptr || sh.pruned.count(body) != 0) return -1;
  const auto it = sh.spec.bodies.find(body);
  if (it != sh.spec.bodies.end()) return it->second;
  long r = -1;
  Params pr;
  const std::size_t size = decode_lowered(*body).size();
  if (body->catches.empty() && body_params(*body, pr) && pr.opt == 0 && pr.rest == 0 && pr.post == 0 && pr.kd == 0 &&
      !pr.kdict && !pr.noblock && pr.req > 0 && pr.req < 15 &&
      size <= (spec_loops(sh, *body).empty() ? kSpecMaxFlat : kSpecMaxInsns))
    r = pr.req;
  sh.spec.bodies[body] = r;
  return r;
}

// Whether the facts tys of the parameters prove something more at one of body's operators (an operand) or calls (an
// argument, for the entries of the methods it calls) than the body's own facts.
bool spec_useful(Shared &sh, const mrb::Irep &body, const std::vector<int> &tys) {
  RegFacts seed;
  for (std::size_t i = 0; i < tys.size(); ++i) {
    if (tys[i] != kTyNone) seed[static_cast<std::uint32_t>(i + 1)] = tys[i];
  }
  if (seed.empty()) return false;
  const std::vector<mrb::Insn> &insns = decode_lowered(body);
  const bool nc = spec_no_complex(sh);
  const TypeFacts plain = type_facts(body, insns, nc), with = type_facts(body, insns, nc, nullptr, &seed);
  auto kind = [](const RegFacts &f, std::uint32_t r) {
    const auto it = f.find(r);
    return it == f.end() ? static_cast<int>(kTyNone) : it->second;
  };
  for (std::size_t i = 0; i < insns.size(); ++i) {
    const mrb::Insn &in = insns[i];
    std::vector<std::uint32_t> regs;
    if (arith_op(in.op) || comparison_op(in.op)) {
      regs = {in.args.at(0), in.args.at(0) + 1};
    } else if (in.op == mrb::OP_ADDI || in.op == mrb::OP_SUBI) {
      regs = {in.args.at(0)};
    } else if ((in.op == mrb::OP_SEND || in.op == mrb::OP_SENDB || in.op == mrb::OP_SSEND) &&
               in.args.size() >= 3 && (in.args.at(2) & 0x0f) < 15) {
      regs.push_back(in.args.at(0));
      for (std::uint32_t r = 1; r <= (in.args.at(2) & 0x0f); ++r) regs.push_back(in.args.at(0) + r);
    } else if (in.op == mrb::OP_SSEND && (in.args.at(2) & 0x0f) < 15) {
      for (std::uint32_t r = 1; r <= (in.args.at(2) & 0x0f); ++r) regs.push_back(in.args.at(0) + r);
    }
    for (std::uint32_t r : regs) {
      if (kind(plain[i], r) != kind(with[i], r)) return true;
    }
  }
  return false;
}

// The call site being lowered (each instruction): a SEND or SSEND of 1 to 14 positional arguments and no keywords, some of
// whose arguments have facts, gives emit_method_branches its name and those facts (spec_call).
void spec_site(Ctx &c, const mrb::Insn &in, const RegFacts &facts) {
  c.spec_name.clear();
  c.spec_tys.clear();
  if (g_compact) return;  // (entries of their own, and a call through them at each site, are what COMPACT saves)
  if (in.op != mrb::OP_SEND && in.op != mrb::OP_SSEND) return;
  const unsigned n = in.args.at(2) & 0x0f, k = in.args.at(2) >> 4;
  if (n == 0 || n >= 15 || k != 0 || in.args.at(1) >= c.irep.syms.size()) return;
  bool any = false;
  for (unsigned i = 1; i <= n; ++i) {
    const auto it = facts.find(in.args.at(0) + i);
    c.spec_tys.push_back(it == facts.end() ? static_cast<int>(kTyNone) : it->second);
    any = any || c.spec_tys.back() != kTyNone;
  }
  if (any) c.spec_name = sym_at(c.irep, in.args.at(1), in.pc);
  else c.spec_tys.clear();
}

int spec_pick(Ctx &c, int m, const std::vector<int> &t, std::size_t pc);
std::string row_entry_call(Ctx &c, int m, const std::string &argc, const std::string &args);
std::string spec_farg_call(Ctx &c, int m, int k, const std::string &args, std::string call);
// The call of method m in its branch of the site being lowered (spec_site): an entry of m whose facts the arguments have
// (one of the same facts, made on first use while m has fewer than kSpecMaxVariants and the facts prove more in its body,
// else one whose facts are weaker: none, or an Integer for a small integer), or call. args are the call's IR arguments.
std::string spec_call(Ctx &c, int m, const std::string &name, const std::string &argc, const std::string &args,
                      std::string call) {
  if (c.row_name == name) {
    const std::string entry = row_entry_call(c, m, argc, args);
    if (!entry.empty()) return entry;
  }
  if (c.spec_name != name || c.spec_tys.empty()) return call;
  const long req = spec_body(c.sh, m);
  if (req != static_cast<long>(c.spec_tys.size()) || argc != "(const long " + num(req) + ")") return call;
  if (args.size() < 15 || args.compare(args.size() - 15, 15, " (const long 0)") != 0) return call;  // (no keywords: spec_bind)
  const int pick = spec_pick(c, m, c.spec_tys, c.pc);
  if (pick < 0) return call;
  call = "(eval (call void &\"mrb_m" + std::to_string(m) + "_t" + std::to_string(pick) + "\" " + args + "))";
  return spec_farg_call(c, m, pick, args, call);  // (Float arguments passed unboxed)
}

// The call of m's entry for the predicted Symbol arguments of the row's arm (c.row_syms), made on first use; "" for none.
std::string row_entry_call(Ctx &c, int m, const std::string &argc, const std::string &args) {
  Shared &sh = c.sh;
  const long req = spec_body(sh, m);
  if (req != static_cast<long>(c.row_syms.size()) || argc != "(const long " + num(req) + ")") return "";
  if (args.size() < 15 || args.compare(args.size() - 15, 15, " (const long 0)") != 0) return "";
  std::size_t e = 0;
  while (e < sh.rows.entries.size() && (sh.rows.entries[e].m != m || sh.rows.entries[e].syms != c.row_syms)) ++e;
  if (e == sh.rows.entries.size()) {
    const mrb::Irep &body = *method_body(sh, m);
    const std::vector<mrb::Insn> &insns = decode_lowered(body);
    bool useful = false;
    for (std::size_t i = 0; !useful && i < insns.size(); ++i) {
      const int p = row_param_send(insns, body, i);
      useful = p >= 0 && static_cast<std::size_t>(p) < c.row_syms.size() && sh.defined.count(c.row_syms[p]) != 0;
    }
    if (!useful || sh.rows.insns + insns.size() > kRowBudget) return "";
    sh.rows.insns += insns.size();
    sh.rows.entries.push_back(RowEntry{m, c.row_syms});
  }
  return "(eval (call void &\"mrb_m" + std::to_string(m) + "_t" + std::to_string(kRowEntryBase + e) + "\" " + args + "))";
}

// The entry of method m (spec_body's count of parameters, that of tys) for the facts t of a call at pc of the function being
// lowered: one of the same facts, made on first use (spec_call's conditions), else one whose facts are weaker; -1 for none.
int spec_pick(Ctx &c, int m, const std::vector<int> &t, std::size_t pc) {
  Shared &sh = c.sh;
  std::vector<std::vector<int>> &vs = sh.spec.variants[m];
  int pick = -1;
  for (std::size_t k = 0; k < vs.size() && pick < 0; ++k) {
    if (vs[k] == t) pick = static_cast<int>(k);
  }
  const mrb::Irep &body = *method_body(sh, m);
  const std::size_t size = decode_lowered(body).size();
  if (pick < 0 && vs.size() < kSpecMaxVariants && sh.spec.insns + size <= kSpecBudget && spec_hot(c, body, pc) &&
      spec_useful(sh, body, t)) {
    sh.spec.insns += size;
    vs.push_back(t);
    pick = static_cast<int>(vs.size() - 1);
    sh.spec.pending.emplace_back(m, pick);
  }
  std::size_t best = 0;
  int alt = -1;
  for (std::size_t k = 0; pick < 0 && k < vs.size(); ++k) {
    std::size_t facts = 0;
    bool covers = true;
    for (std::size_t i = 0; i < t.size(); ++i) {
      const int v = vs[k][i];
      covers = covers && (v == kTyNone || v == t[i] || (v == kTyInt && t[i] == kTySmall));
      facts += v != kTyNone ? 1 : 0;
    }
    if (covers && facts > best) {
      best = facts;
      alt = static_cast<int>(k);
    }
  }
  return pick < 0 ? alt : pick;
}

// Float arguments passed unboxed (docs/notes/mrbbc-pathb.md, "Float arguments passed unboxed"). An entry whose fact for a
// parameter is a Float, and that may take it so (spec_farg_param), takes the double from its caller: only spec_call calls an
// entry, so every call passes it, in a slot of the caller's frame given as the block (spec_farg_call), and the entry loads
// it on entry into the parameter's unboxed local (flt_local in lower_irep; spec_farg_take). No state is shared through the
// IR's globals or the runtime, so both tiers of nfcast-rb see the same thing.
//
// Whether parameter i (1 ..) of body may be taken so: a register that no nested irep reads or sets (unbox_local) and that no
// instruction of the body writes. Its slot then holds, at the entry's leave, the parameter's own box if a read boxed it,
// which the leave hands back to the caller's argument vector (spec_farg_take) so that the caller's local, if the argument
// was one, gets the same box (one Float, one object, as when the caller boxed it).
bool spec_farg_param(const mrb::Irep &body, unsigned i) {
  if (!flt_inline() || i == 0 || i >= body.nlocals || !body.catches.empty()) return false;
  bool ok = true;
  std::function<void(const mrb::Irep &)> scan = [&](const mrb::Irep &ir) {
    for (const mrb::Irep &child : ir.reps) {
      for (const mrb::Insn &in : decode_lowered(child)) {
        if ((in.op == mrb::OP_GETUPVAR || in.op == mrb::OP_SETUPVAR) && in.args.at(1) == i) ok = false;
        if (in.op == mrb::OP_ARGARY) ok = false;  // (a zsuper reads every parameter)
      }
      scan(child);
    }
  };
  scan(body);
  for (const mrb::Insn &in : decode_lowered(body)) {
    if (in.op == mrb::OP_ENTER || ext_prefix(in)) continue;
    const RegUse u = reg_use(in);
    if (u.all || reg_in(u.def, i)) ok = false;
  }
  return ok;
}

// Whether parameter i of body is only read by Float operators: each read is a MOVE into a temporary whose next reader, in the
// straight-line code after it, is a + - * / or an ordering (which consume it). A box such a parameter gets in the entry
// (spec_farg_materialize) then reaches nothing else, so the caller needs none of it back (spec_farg_call).
bool spec_farg_pure(const mrb::Irep &body, unsigned i) {
  const std::vector<mrb::Insn> &insns = decode_lowered(body);
  auto opr = [](int op) {
    return arith_op(op) || op == mrb::OP_LT || op == mrb::OP_LE || op == mrb::OP_GT || op == mrb::OP_GE;
  };
  for (std::size_t j = 0; j < insns.size(); ++j) {
    const mrb::Insn &in = insns[j];
    if (in.op == mrb::OP_ENTER || ext_prefix(in)) continue;
    const RegUse u = reg_use(in);
    if (u.all) return false;
    if (!reg_in(u.use, i)) continue;
    if (in.op != mrb::OP_MOVE || in.args.at(0) < body.nlocals) return false;
    const unsigned t = in.args.at(0);
    bool ok = false;
    for (std::size_t k = j + 1; k < insns.size(); ++k) {
      const mrb::Insn &nx = insns[k];
      if (ext_prefix(nx)) return false;
      const RegUse v = reg_use(nx);
      if (opr(nx.op) && (nx.args.at(0) == t || nx.args.at(0) + 1 == t)) {
        ok = true;
        break;
      }
      if (v.all || reg_in(v.use, t) || reg_in(v.def, t) || nx.op == mrb::OP_JMP || cond_jump(nx.op) ||
          nx.op == mrb::OP_RETURN)
        return false;
    }
    if (!ok) return false;
  }
  return true;
}

// Whether entry k of method m takes its parameter pos (1 ..) unboxed
bool spec_farg_takes(Shared &sh, int m, int k, unsigned pos) {
  const auto it = sh.spec.variants.find(m);
  if (k < 0 || it == sh.spec.variants.end() || static_cast<std::size_t>(k) >= it->second.size()) return false;
  const std::vector<int> &t = it->second[static_cast<std::size_t>(k)];
  return pos >= 1 && pos <= t.size() && t[pos - 1] == kTyFlt && spec_farg_param(*method_body(sh, m), pos);
}

// The parameters the entry being lowered takes unboxed (lower_irep: the body of sh.spec.seed_irep, its facts seeded)
std::vector<unsigned> spec_farg_params(Shared &sh, const mrb::Irep &irep, Kind kind) {
  std::vector<unsigned> out;
  if (kind != Kind::Method || sh.spec.seed_irep != &irep) return out;
  for (const auto &f : sh.spec.seed) {
    if (f.second == kTyFlt && spec_farg_param(irep, f.first)) out.push_back(f.first);
  }
  return out;
}

// The facts of the arguments of a call (spec_site's), or none
std::vector<int> spec_arg_tys(const mrb::Irep &irep, const mrb::Insn &in, const RegFacts &facts) {
  std::vector<int> t;
  if (in.op != mrb::OP_SEND && in.op != mrb::OP_SSEND) return t;
  const unsigned n = in.args.at(2) & 0x0f, k = in.args.at(2) >> 4;
  if (n == 0 || n >= 15 || k != 0 || in.args.at(1) >= irep.syms.size()) return t;
  bool any = false;
  for (unsigned i = 1; i <= n; ++i) {
    const auto it = facts.find(in.args.at(0) + i);
    t.push_back(it == facts.end() ? static_cast<int>(kTyNone) : it->second);
    any = any || t.back() != kTyNone;
  }
  if (!any) t.clear();
  return t;
}

// Whether the call in (a blockless SEND or SSEND; facts are its facts) may pass R unboxed: R is one of its arguments, a
// Float, and some method of the name has an entry for the call's facts that takes that parameter unboxed (spec_pick, which
// makes the entry as the call's branch would)
bool spec_farg_site(Ctx &c, const mrb::Insn &in, const RegFacts &facts, unsigned R) {
  if (!flt_inline() || g_shared_dispatch) return false;
  const std::vector<int> t = spec_arg_tys(c.irep, in, facts);
  const unsigned a = in.args.empty() ? 0 : in.args[0];
  if (t.empty() || R <= a || R > a + t.size() || t[R - a - 1] != kTyFlt) return false;
  const auto named = c.sh.methods_named.find(sym_at(c.irep, in.args.at(1), in.pc));
  if (named == c.sh.methods_named.end()) return false;
  for (int m : named->second) {
    if (spec_body(c.sh, m) != static_cast<long>(t.size())) continue;
    if (spec_farg_takes(c.sh, m, spec_pick(c, m, t, in.pc), R - a)) return true;
  }
  return false;
}

// The value word of src copied to dst, as one statement (spec_farg_*: a word layout; a copy inside a line would be a memmove)
std::string spec_word_copy(Ctx &c, const std::string &dst, const std::string &src) {
  const std::string w = wty(), p = c.fresh(), v = c.fresh(), q = c.fresh();
  return "(let " + p + " (ptr " + w + ") (offset " + src + " 0)) (let " + v + " " + w + " (load " + w + " " + p + ")) (let " +
         q + " (ptr " + w + ") (offset " + dst + " 0)) " + rc_count(v) + "(store " + w + " " + q + " " + v + ")";
}

// The double of f boxed into its register (a frame slot, a root); the local it came from, when it still holds the same bits
// unboxed, takes that box too (as when the MOVE of that local boxed it)
std::string spec_farg_box(Ctx &c, const SpecFarg &f) {
  std::string out = "(eval (call void &\"mrbbc_flt_box\" " + c.reg(f.reg) + " " + f.d + "))";
  if (f.src < 0) return out;
  const std::string same = c.fresh(), yes = c.fresh();
  return out + " (if " + f.src_flag + " (then (let " + same + " long (call long &\"mrbbc_flt_same\" " + f.d + " " +
         f.src_d + ")) (let " + yes + " bool (ne long " + same + " (const long 0))) (if " + yes + " (then " +
         spec_word_copy(c, c.reg(static_cast<unsigned>(f.src)), c.reg(f.reg)) + " (set " + f.src_flag +
         " (const bool 0))))))";
}

// Before the branches of the call (emit_method_branches): each unboxed argument is boxed into its register and its place in
// the vector argv unless the id is a method whose entry for the call takes it unboxed (spec_farg_call)
void spec_farg_prelude(Ctx &c, const std::string &name, const std::string &id, const std::string &argv,
                       const std::vector<int> &ids) {
  if (c.spec_fargs.empty() || c.spec_fargs_taken || c.spec_name != name) return;
  c.spec_fargs_taken = true;
  for (const SpecFarg &f : c.spec_fargs) {
    const std::string hit = c.fresh(), p = c.fresh();
    c.line("(let " + hit + " bool (const bool 0))");
    std::vector<int> takes;
    for (int m : ids) {
      if (spec_body(c.sh, m) != static_cast<long>(c.spec_tys.size())) continue;
      if (spec_farg_takes(c.sh, m, spec_pick(c, m, c.spec_tys, c.pc), f.pos)) takes.push_back(m);
    }
    emit_id_in(c, id, takes, "(set " + hit + " (const bool 1))");
    const std::string copy = spec_word_copy(c, p, c.reg(f.reg)), box = spec_farg_box(c, f);  // (in this order: EVAL_ORDER)
    c.line("(if " + f.flag + " (then (if " + hit + " (then) (else " + box + " (let " + p +
           " (ptr unsigned_char) (offset " + argv + " " + num(static_cast<long long>(kV() * f.pos)) + ")) " +
           copy + " (set " + f.flag + " (const bool 0))))))");
  }
}

// The branch's call of entry k of method m (spec_call; args its IR arguments: ret, argv, blk, argc, kw). An entry that takes
// parameters unboxed (spec_farg_params) is passed, as its block, a slot of the caller's that the collector does not read:
// nil's word (the block of a blockless call), then the double of each such position p at 8 p. An argument the caller holds
// unboxed (c.spec_fargs, its flag set) gives its double and its place in the vector is zeroed; any other gives the double
// of the Float its place holds (the facts prove it one), and the place keeps that box. After the call, a place the entry's
// leave filled with the parameter's box (spec_farg_take) gives that box to the local the argument came from, when it still
// holds the same bits unboxed.
std::string spec_farg_call(Ctx &c, int m, int k, const std::string &args, std::string call) {
  const std::vector<int> &t = c.sh.spec.variants.at(m).at(static_cast<std::size_t>(k));
  std::string ret, argv, blk;
  std::istringstream is(args);
  is >> ret >> argv >> blk;
  std::string pre, post;
  const std::string slot = "farg" + std::to_string(c.pc) + "_" + std::to_string(m);
  const std::string fs = "$\"" + slot + "\"";
  for (unsigned pos = 1; pos <= t.size(); ++pos) {
    if (!spec_farg_takes(c.sh, m, k, pos)) continue;
    const SpecFarg *f = nullptr;
    for (const SpecFarg &g : c.spec_fargs) {
      if (g.pos == pos && c.spec_fargs_taken) f = &g;
    }
    const std::string p = c.fresh(), dp = c.fresh(), bp = c.fresh(), b = c.fresh(), bdp = c.fresh(), d = c.fresh();
    pre += "(let " + p + " (ptr " + wty() + ") (offset " + argv + " " + num(static_cast<long long>(kV() * pos)) + ")) (let " +
           dp + " (ptr double) (offset " + fs + " " + num(8LL * pos) + ")) ";
    std::string boxed = "(let " + bp + " (ptr (ptr unsigned_char)) (offset " + p + " 0)) (let " + b +
                        " (ptr unsigned_char) (load (ptr unsigned_char) " + bp + ")) (let " + bdp + " (ptr double) (offset " + b +
                        " 0)) (let " + d + " double (load double " + bdp + ")) (store double " + dp + " " + d + ")";
    if (g_flonum) {
      const std::string bw = c.fresh();
      boxed = "(let " + bw + " " + wty() + " (load " + wty() + " " + p + ")) (let " + d + " double (i2f double (const long 0))) " +
              known_flt_text(c, bw, d) + " (store double " + dp + " " + d + ")";
    }
    if (f == nullptr) {
      pre += boxed + " ";
      continue;
    }
    pre += "(if " + f->flag + " (then (store double " + dp + " " + f->d + ") (store " + wty() + " " + p + " " + wconst(0) +
           ")) (else " + boxed + ")) ";
    if (f->src < 0 || spec_farg_pure(*method_body(c.sh, m), pos)) continue;
    const std::string w = c.fresh(), nz = c.fresh(), bp2 = c.fresh(), b2 = c.fresh(), bdp2 = c.fresh(), d2 = c.fresh(),
                      same = c.fresh(), yes = c.fresh(), q = c.fresh();
    post += " (if " + f->src_flag + " (then (let " + w + " " + wty() + " (load " + wty() + " " + p + ")) (let " + nz +
            " bool (ne " + wty() + " " + w + " " + wconst(0) + ")) (if " + nz + " (then " +
            (g_flonum ? "(let " + d2 + " double (i2f double (const long 0))) " + known_flt_text(c, w, d2)
                      : "(let " + bp2 + " (ptr (ptr unsigned_char)) (offset " + p + " 0)) (let " + b2 +
                            " (ptr unsigned_char) (load (ptr unsigned_char) " + bp2 + ")) (let " + bdp2 + " (ptr double) (offset " +
                            b2 + " 0)) (let " + d2 + " double (load double " + bdp2 + "))") +
            " (let " + same + " long (call long &\"mrbbc_flt_same\" " + d2 + " " + f->src_d + ")) (let " + yes +
            " bool (ne long " + same + " (const long 0))) (if " + yes + " (then (let " + q + " (ptr " + wty() + ") (offset " +
            c.reg(static_cast<unsigned>(f->src)) + " 0)) " + rc_count(w) + "(store " + wty() + " " + q + " " + w + ") (set " + f->src_flag +
            " (const bool 0))))))))";
  }
  if (pre.empty()) return call;
  if (std::find_if(c.raw_slots.begin(), c.raw_slots.end(), [&](const auto &r) { return r.first == slot; }) == c.raw_slots.end())
    c.raw_slots.emplace_back(slot, 8 * (t.size() + 1));
  const std::string np = c.fresh();
  const std::size_t at = call.find(" " + blk + " ");
  if (at == std::string::npos) throw std::runtime_error("internal: the block operand of a specialized call");
  call.replace(at + 1, blk.size(), fs);
  return pre + "(let " + np + " (ptr " + wty() + ") (offset " + fs + " 0)) (store " + wty() + " " + np + " " +
         wconst(word_of_tag(kTagNil)) + ") " + call + post;
}

// After the lowering of a call that held unboxed arguments (lower_irep): when no emit_method_branches took them (another
// path lowered the call), they are boxed into their registers before the call's code, as the reads of any call box them
void spec_farg_fallback(Ctx &c, std::streamoff mark) {
  if (!c.spec_fargs.empty() && !c.spec_fargs_taken) {
    std::string add;
    for (const SpecFarg &f : c.spec_fargs) add += "  (if " + f.flag + " (then " + spec_farg_box(c, f) + "))\n";
    std::string s = c.body.str();
    s.insert(static_cast<std::size_t>(mark), add);
    c.body.str("");
    c.body << s;
  }
  c.spec_fargs.clear();
  c.spec_fargs_taken = false;
}

// The start of an entry that takes the parameters params unboxed (spec_farg_params; flt_local their unboxed locals): each
// one's double, from the slot its caller passed as the block (spec_farg_call), always there, so its flag is the constant
// true (nothing sets it: the parameter is not written, it has no partners, and its reads that need a value use
// spec_farg_materialize). Its slot holds the argument's box, or 0 when the caller had none, until such a read boxes the
// double there. The entry's leave (root_frame, c.spec_leave) puts the slot in the caller's vector.
std::string spec_farg_take(Ctx &c, std::map<std::uint32_t, Unboxed> &flt_local, const std::vector<unsigned> &params) {
  std::string out;
  for (unsigned i : params) {
    Unboxed &u = flt_local.at(i);
    const std::string dp = c.fresh(), d = c.fresh(), p = c.fresh();
    u.flag = c.fresh();
    out += "  (let " + u.flag + " bool (const bool 1))\n";
    out += "  (let " + dp + " (ptr double) (offset %2 " + num(8 * static_cast<long long>(i)) + "))\n";
    out += "  (let " + d + " double (load double " + dp + "))\n";
    out += "  (set " + u.d + " " + d + ")\n";
    // (a slot that was moved out of at its last read holds nil: the caller is given 0, as when it had no box)
    const std::string w = wty(), lp = c.fresh(), lv = c.fresh(), gone = c.fresh(), zp = c.fresh();
    c.spec_leave[i] = "  (let " + p + " (ptr unsigned_char) (offset %1 " + num(static_cast<long long>(kV() * i)) + ")) (let " +
                      lp + " (ptr " + w + ") (offset " + c.reg(i) + " 0)) (let " + lv + " " + w + " (load " + w + " " + lp +
                      ")) (let " + gone + " bool (eq " + w + " " + lv + " " + wconst(word_of_tag(kTagNil)) + ")) (if " + gone +
                      " (then (let " + zp + " (ptr " + w + ") (offset " + p + " 0)) (store " + w + " " + zp + " " + wconst(0) +
                      ")) (else " + spec_word_copy(c, p, c.reg(i)) + "))\n";
  }
  return out;
}

// A read of such a parameter that needs a value (lower_irep's materialize): its box is the argument's, or one made now
std::string spec_farg_materialize(Ctx &c, unsigned i, const Unboxed &u) {
  c.spec_boxed.insert(i);
  const std::string wp = c.fresh(), w = c.fresh(), z = c.fresh();
  return "(let " + wp + " (ptr " + wty() + ") (offset " + c.reg(i) + " 0)) (let " + w + " " + wty() + " (load " + wty() + " " +
         wp + ")) (let " + z + " bool (eq " + wty() + " " + w + " " + wconst(0) + ")) (if " + z +
         " (then (eval (call void &\"mrbbc_flt_box\" " + c.reg(i) + " " + u.d + "))))";
}

// Whether the function being lowered is an entry of a method specialized by argument types (spec_lower_entries): only
// spec_call calls one, in the branch of a send whose argument count is the method's (spec_body: required parameters only)
// and that gives no keywords, so its ENTER binds without checking them (root_frame).
bool spec_bind(const Ctx &c) {
  return c.kind == Kind::Method && c.sh.spec.seed_irep == &c.irep;
}

// The leave of such an entry: the slot of each parameter a read may have boxed (spec_farg_materialize), in the caller's vector
std::string spec_farg_leave(const Ctx &c) {
  std::string out;
  for (const auto &e : c.spec_leave) {
    if (c.spec_boxed.count(e.first) != 0 && !spec_farg_pure(c.irep, e.first)) out += e.second;
  }
  return out;
}

// Whether an instruction that boxes the unboxed locals it may read (lower_irep) leaves such a parameter L alone: one that
// reg_use says it does not read
bool spec_farg_unread(const std::vector<unsigned> &params, const mrb::Insn &in, unsigned L) {
  if (!reg_in(params, L)) return false;
  const RegUse u = reg_use(in);
  return !u.all && !reg_in(u.use, L);
}

// The partners of the unboxed locals (flt_local_partners) without such parameters
std::map<std::uint32_t, std::vector<std::uint32_t>> spec_farg_partners(std::map<std::uint32_t, std::vector<std::uint32_t>> p,
                                                                       const std::vector<unsigned> &params) {
  for (unsigned i : params) p.erase(i);
  for (auto &e : p) {
    e.second.erase(std::remove_if(e.second.begin(), e.second.end(), [&](std::uint32_t r) { return reg_in(params, r); }),
                   e.second.end());
  }
  return p;
}

// The identity of unboxed Float locals (flt_local in lower_irep): a MOVE from one such local to another copies the double, and
// each would make its own box when a read needs a value, so `d = c; c.equal?(d)` was false. The partners of a local are the
// (up to two) locals a MOVE copies it from or to; its box is a partner's when that holds a Float of the same bits
// (mrbbc_flt_box_share), which mruby's identity of a Float, its bits, allows.
std::map<std::uint32_t, std::vector<std::uint32_t>> flt_local_partners(const std::vector<mrb::Insn> &insns,
                                                                       const std::map<std::uint32_t, Unboxed> &flt_local) {
  std::map<std::uint32_t, std::vector<std::uint32_t>> out;
  auto add = [&](std::uint32_t a, std::uint32_t b) {
    std::vector<std::uint32_t> &v = out[a];
    if (a != b && v.size() < 2 && std::find(v.begin(), v.end(), b) == v.end()) v.push_back(b);
  };
  for (const mrb::Insn &in : insns) {
    if (in.op != mrb::OP_MOVE || flt_local.count(in.args.at(0)) == 0 || flt_local.count(in.args.at(1)) == 0) continue;
    add(in.args.at(0), in.args.at(1));
    add(in.args.at(1), in.args.at(0));
  }
  return out;
}
// After L's box is made: a partner whose flag is set and whose double has the same bits takes it as its value too
void flt_local_share(Ctx &c, std::uint32_t L, const std::string &d,
                     const std::map<std::uint32_t, std::vector<std::uint32_t>> &partners,
                     const std::map<std::uint32_t, Unboxed> &flt_local) {
  const auto it = partners.find(L);
  if (it == partners.end()) return;
  for (std::uint32_t P : it->second) {
    const Unboxed &u = flt_local.at(P);
    const std::string same = c.fresh(), yes = c.fresh(), wp = c.fresh(), w = c.fresh(), dp = c.fresh();
    c.line("(if " + u.flag + " (then (let " + same + " long (call long &\"mrbbc_flt_same\" " + d + " " + u.d + "))");
    c.line("(let " + yes + " bool (ne long " + same + " (const long 0)))");
    c.line("(if " + yes + " (then (let " + wp + " (ptr " + wty() + ") (offset " + c.reg(L) + " 0)) (let " + w + " " + wty() +
           " (load " + wty() + " " + wp + ")) (let " + dp + " (ptr " + wty() + ") (offset " + c.reg(P) + " 0)) " + rc_count(w) + "(store " + wty() +
           " " + dp + " " + w + ") (set " + u.flag + " (const bool 0))))))");
  }
}
std::string flt_local_box(Ctx &c, std::uint32_t L, const std::string &d,
                          const std::map<std::uint32_t, std::vector<std::uint32_t>> &partners) {
  const auto it = partners.find(L);
  if (it == partners.end() || it->second.empty()) return "(eval (call void &\"mrbbc_flt_box\" " + c.reg(L) + " " + d + "))";
  const std::string p = c.reg(it->second[0]), q = c.reg(it->second.size() > 1 ? it->second[1] : it->second[0]);
  return "(eval (call void &\"mrbbc_flt_box_share\" " + c.reg(L) + " " + d + " " + p + " " + q + "))";
}

// The start of an inject block that takes the accumulator unboxed (flt_blk's fpin): the staged double, when the loop staged
// one, becomes R1's unboxed Float (u, made just before), so R1's slot, which the bind fills with an older value, is not read.
std::string flt_fpin_take(Ctx &c, const Unboxed &u) {
  const std::string t = c.fresh(), f = c.fresh(), sp = c.fresh(), dp = c.fresh(), d = c.fresh();
  std::string out;
  out += "  (let " + t + " long (and long " + c.fret + " (const long 2)))\n";
  out += "  (let " + f + " bool (ne long " + t + " (const long 0)))\n";
  out += "  (set " + u.flag + " " + f + ")\n";
  out += "  (if " + f + " (then (let " + sp + " (ptr unsigned_char) (call (ptr unsigned_char) &\"mrbbc_fpin_slot\"))\n";
  out += "  (let " + dp + " (ptr double) (offset " + sp + " 0))\n";
  out += "  (let " + d + " double (load double " + dp + "))\n";
  out += "  (set " + u.d + " " + d + ")))\n";
  return out;
}

constexpr int kFretMeth = 1, kFretAcc = 2;
struct AryFuse {
  enum Kind { kNone, kSend, kNear, kFar, kInc } kind = kNone;
  std::string name;     // send: the method
  std::size_t at = 0;   // the index of the SEND or GETIDX
  bool konst = false;   // near: a constant index k
  long long k = 0;
};
// ARY_INCLUDE: the state of lower_irep's loop. An include?'s SEND (by pc) reads its items (in its register, or in a slot),
// or the packed table of its String literals; a literal array of String literals whose STRINGs are not lowered (strs_arr:
// the ARRAY's index, the STRINGs before skip_until are its items) is that table.
struct AryIncFar {
  std::string item;  // the slot's name (empty: the one item is in R[a]), or the table's data item
  unsigned n = 0;
  bool strs = false;
};
struct AryIncState {
  std::map<std::size_t, AryIncFar> far;
  std::size_t skip_until = 0;
  std::size_t strs_arr = SIZE_MAX;
  std::string strs_item;
  bool strs_frozen = false;
};
// PIECE: a String that is made only to be appended or added by the next instruction (piece_next in lower_irep). `at` is that
// instruction; `done` the label past it, where the runtime's in-place form goes when it answered; item and len the literal of
// a STRCAT, which has no other form.
struct Piece {
  enum Op { kNone, kStrcat, kAppend, kChr, kAdd };
  std::size_t at = SIZE_MAX;
  bool join = false;  // JOIN_OWN: the value of a join, which the operator reads when its pieces were not appended
  std::string done, item;
  std::size_t len = 0;
  std::map<std::size_t, std::string> far;  // the operators that a value past a jump may answer (far_append) -> the label past each
  void reset() {
    at = SIZE_MAX;
    join = false;
    done.clear();
    item.clear();
  }
};

// Where the values of one register go in a function: the reads a definition reaches, and the definitions that reach a read.
// It follows the falls, the jumps, ENTER's entries and, for each instruction a catch entry protects, the raise to its handler
// (which leaves the instruction's own register as it was). Only for registers that no block sees (the temporaries, and the
// locals no nested irep names). An instruction whose registers are not known (RegUse::all) ends an answer: it is none.
class RegFlow {
 public:
  RegFlow(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns) : irep_(irep), insns_(insns) {}
  // The instructions that read the value the one at `from` leaves in R[t], in `out`; false when that is not known, or when
  // `takes` says no to one of them.
  bool reads(std::size_t from, unsigned t, std::vector<std::size_t> &out, const std::function<bool(std::size_t)> &takes) {
    build();
    out.clear();
    std::set<std::size_t> seen;
    std::vector<std::size_t> todo(next_[from].begin(), next_[from].end());
    while (!todo.empty()) {
      const std::size_t i = todo.back();
      todo.pop_back();
      if (!seen.insert(i).second) continue;
      if (use_[i].all || seen.size() > kWalk) return false;
      if (reg_in(use_[i].use, t)) {
        if (!takes(i)) return false;
        out.push_back(i);
      }
      if (!reg_in(use_[i].def, t)) todo.insert(todo.end(), next_[i].begin(), next_[i].end());
      todo.insert(todo.end(), raise_[i].begin(), raise_[i].end());
    }
    std::sort(out.begin(), out.end());
    return true;
  }
  // Whether every value of R[t] that the instruction at `at` may read is one that an instruction in `from` left there.
  bool only_from(std::size_t at, unsigned t, const std::set<std::size_t> &from) {
    build();
    if (at == 0) return false;
    std::set<std::size_t> seen;  // (instructions whose R[t], as it was before them, is asked)
    std::vector<std::size_t> todo{at};
    while (!todo.empty()) {
      const std::size_t i = todo.back();
      todo.pop_back();
      if (!seen.insert(i).second) continue;
      if (i == 0 || seen.size() > kWalk) return false;  // (the function's entry)
      for (std::size_t p : prev_[i]) {
        if (use_[p].all) return false;
        if (!reg_in(use_[p].def, t)) todo.push_back(p);
        else if (from.count(p) == 0) return false;
      }
      for (std::size_t p : raised_[i]) {
        if (use_[p].all) return false;
        todo.push_back(p);
      }
    }
    return true;
  }

 private:
  static constexpr std::size_t kWalk = 4000;  // (a longer walk is given up)
  void build() {
    if (!use_.empty() || insns_.empty()) return;
    const std::size_t n = insns_.size();
    std::map<std::size_t, std::size_t> at;
    for (std::size_t i = 0; i < n; ++i) at[insns_[i].pc] = i;
    next_.resize(n), prev_.resize(n), raise_.resize(n), raised_.resize(n);
    use_.reserve(n);
    for (const mrb::Insn &in : insns_) {
      RegUse k;  // (the rescue opcodes, which reg_use leaves unknown)
      const bool known = flt_catch_use(in, [&](unsigned r) { k.def.push_back(r); }, [&](unsigned r) { k.use.push_back(r); });
      use_.push_back(known ? k : flt_reg_use(in));
    }
    for (std::size_t i = 0; i < n; ++i) {
      const mrb::Insn &in = insns_[i];
      auto edge = [&](std::size_t pc) {
        const auto it = at.find(pc);
        if (it == at.end()) return;
        next_[i].push_back(it->second);
        prev_[it->second].push_back(i);
      };
      for (const mrb::Catch &h : irep_.catches) {
        const auto it = at.find(h.target);
        if (in.pc < h.begin || in.pc >= h.end || it == at.end()) continue;
        raise_[i].push_back(it->second);
        raised_[it->second].push_back(i);
      }
      switch (in.op) {
        case mrb::OP_RETURN: case mrb::OP_RETURN_BLK: case mrb::OP_RETSELF: case mrb::OP_RETNIL: case mrb::OP_RETTRUE:
        case mrb::OP_RETFALSE: case mrb::OP_BREAK: case mrb::OP_STOP: continue;
        case mrb::OP_JMP: case mrb::OP_JMPUW: edge(jump_target(in, s16(in.args.at(0)))); continue;
        case mrb::OP_JMPIF: case mrb::OP_JMPNOT: case mrb::OP_JMPNIL: edge(jump_target(in, s16(in.args.at(1)))); break;
        case mrb::OP_ENTER:
          for (std::size_t j = i + 2; j <= n && insns_[j - 1].op == mrb::OP_JMP; ++j) {
            if (j < n) edge(insns_[j].pc);
          }
          break;
        default: break;
      }
      if (i + 1 < n) edge(insns_[i + 1].pc);
    }
  }
  const mrb::Irep &irep_;
  const std::vector<mrb::Insn> &insns_;
  std::vector<RegUse> use_;
  std::vector<std::vector<std::size_t>> next_, prev_, raise_, raised_;
};

// CHR_EQ: a GETIDX or GETIDX0 whose value is only compared with a String literal (== or !=) or asked for by include? right
// after. For a String and an Integer in range no String of one character is made: `var` holds the byte (0 to 255), and the
// operator at `at` compares it. It is negative when the GETIDX gave its value as usual (another receiver or index, nil).
struct ChrSite {
  enum Op { kNone, kEq, kNe, kInclude } op = kNone;
  std::size_t at = SIZE_MAX;  // the operator's index
  std::string lit;            // the literal's bytes (== and !=)
  std::string var;
  bool zero = false;          // a GETIDX0, of R[src]
  unsigned reg = 0, src = 0;  // the GETIDX's register
  unsigned local = 0;         // CHR_LOCAL: the value is a MOVE of this local, not a GETIDX's (var has its encoding too)
};
// CHR_LOCAL: `c = s[i]` of a local c that no block sees, in a function with no catch table. For a String and an Integer in
// range no String is made: var[c] holds its byte and encoding (mrbbc_chr_enc_at) and the register true, which is what a jump on
// it asks. An instruction in `group` is answered by the byte (CHR_EQ, a `when` of a literal, a jump). Any other that may read
// the local makes the String first, once, and var[c] is then -1, as it is when the register holds the local's value.
struct ChrLocals {
  std::map<unsigned, std::string> var;
  std::map<std::size_t, unsigned> take;  // the index of the GETIDX -> the local the MOVE right after it sets
  std::set<std::size_t> group;           // the MOVEs of a local that the byte answers
  // `case c`: the copy of the local that only `when`s of literals read, or the GETIDX of `case s[i]` -> the copy's own variable,
  // and those `when`s' String literals -> the same one
  std::map<std::size_t, std::string> subject, when;
};
// The answer t (a bool) of the operator whose result is R[r]: to where the jump after it goes (INLINE_COND), or R[r] (and cmp,
// unless it is empty) = t and to `done`.
void emit_answer(Ctx &c, const std::string &t, unsigned r, const std::string &cmp, const std::string &done) {
  auto side = [&](bool yes) {
    if (c.icond == nullptr || (yes ? c.icond->yes_live : c.icond->no_live)) store_tag(c, c.reg(r), yes ? kTagTrue : kTagFalse);
    if (c.icond != nullptr) c.line("(goto " + (yes ? c.icond->yes : c.icond->no) + ")");
  };
  c.line("(if " + t + " (then");
  side(true);
  c.line(") (else");
  side(false);
  c.line("))");
  if (c.icond != nullptr) {
    c.icond->used = true;
    return;
  }
  if (!cmp.empty()) c.line("(set " + cmp + " " + t + ")");
  c.line("(goto " + done + ")");
}
// Whether the byte of the site is its literal, or is not (neg), as R[r]'s answer
void emit_chr_eq(Ctx &c, const ChrSite &s, unsigned r, bool neg, const std::string &cmp, const std::string &done) {
  const std::string t = c.fresh();
  if (s.lit.size() == 1) {
    c.line("(let " + t + " bool (" + (neg ? "ne" : "eq") + " int " + s.var + " (const int " +
           num(static_cast<unsigned char>(s.lit[0])) + ")))");
  } else {
    c.line("(let " + t + " bool (const bool " + (neg ? "1" : "0") + "))");
  }
  emit_answer(c, t, r, cmp, done);
}
// ARY_OPERAND: a literal array that is only the right operand of the ==, !=, +, [], key?, include? or concat right after its ARRAY. The
// ARRAY emits nothing: its n items stay in their registers R[at's a + 1] .. (or are String literals in the packed table
// `strs`), and the operator tries them there first, making the array only when that does not answer.
struct AryOperand {
  enum Op { kNone, kEq, kNe, kAref, kKeyP, kInclude, kAdd, kConcat } op = kNone;
  unsigned n = 0;
  std::string strs;     // the table's data item, or empty
  bool frozen = false;  // its literals are FSTRINGs
};
