// CORE_REDEF_LOWER: what a program redefines of the core, found before anything is lowered, so that the paths that take a
// core method for granted give way. Part of mrb_lower.cpp (one translation unit). A program that redefines nothing of the
// core is lowered exactly as before.
//
// The names that reach a core class: a def, alias, alias_method, define_method of a literal name or attr_* in the body of a
// core class or module; a method of a module that the program mixes into one (include or prepend, transitively); and a
// definition in a class_eval or module_eval block whose receiver is not a constant of another name. A computed
// define_method on a core class, or a mixin whose argument is no constant, makes every name the program defines one.
// What follows from them:
//  - an operator (+ - * / == < <= > >= [] []=) among them: mrbc's operator instructions become sends (redef_expand), so the
//    program's method runs where CRuby runs it, and no type fact reads the operator as the core's;
//  - the names: no iteration is inlined for one of them unless the site looks the method up at run time (iter_core_overridden);
//  - an each of Array, Hash or Range: Enumerable's names are the program's too (they run on that each: mrbbc_each_wrap),
//    and no iteration over a collection is inlined;
//  - a method of Enumerable: the runtime is told (mrbbc_redef_enum), so a Hash or a Range runs it instead of its builtin.

struct CoreRedef {
  std::set<std::string> names;      // the names that reach a core class
  std::set<std::string> ops;        // those of them that mrbc compiles as an instruction
  unsigned each_mask = 0;           // 1 Array, 2 Hash, 4 Range: whose each the program may redefine
  std::set<std::string> enum_names; // Enumerable's names that the program defines in Enumerable
  std::string unsupported;          // a redefinition the runtime would not honor (refused): why
};
CoreRedef g_redef;
std::set<const mrb::Irep *> g_redef_runtime;  // the runtime's own Ruby: the core written in Ruby, left as it is

const std::set<std::string> &redef_enumerable_names() {
  static const std::set<std::string> names = {
      "all?", "any?", "chain", "chunk", "chunk_while", "collect", "collect_concat", "compact", "count", "cycle",
      "detect", "drop", "drop_while", "each_cons", "each_entry", "each_slice", "each_with_index", "each_with_object", "entries",
      "filter", "filter_map", "find", "find_all", "find_index", "first", "flat_map", "grep", "grep_v", "group_by", "include?",
      "inject", "lazy", "map", "max", "max_by", "member?", "min", "min_by", "minmax", "minmax_by",
      "none?", "one?", "partition", "reduce", "reject", "reverse_each", "select", "slice_after", "slice_before", "slice_when",
      "sort", "sort_by", "sum", "take", "take_while", "tally", "to_a", "to_h", "to_set", "uniq", "zip"};
  return names;
}

// Whether a send of the name may reach an Enumerable method of a collection whose each is the program's: the receiver then
// goes through mrbbc_each_wrap, as one of a program class with Enumerable goes through mrbbc_enum_wrap.
bool redef_each_call(const mrb::Irep &irep, const std::string &name) {
  return g_redef.each_mask != 0 && g_redef_runtime.count(&irep) == 0 && redef_enumerable_names().count(name) != 0;
}
const char *enum_wrap_name(const mrb::Irep &irep, const std::string &name) {
  return redef_each_call(irep, name) ? "mrbbc_each_wrap" : "mrbbc_enum_wrap";
}

// The operator instructions as sends, for the names in g_redef.ops. The synthetic instructions share the bytes of the one
// they replace (distinct pcs, the lengths adding up to its length), so jumps and catch regions read as before. Each
// expansion uses the registers the VM's own method-call fallback of the instruction uses.
void redef_expand(const mrb::Irep &irep, std::vector<mrb::Insn> &insns) {
  if (g_redef.ops.empty() || g_redef_runtime.count(&irep) != 0) return;
  // `a != b` calls ==, which the runtime's builtin != does not for a core value: == and then !
  const bool ne = g_redef.ops.count("==") != 0 && g_redef.names.count("!=") == 0;
  std::vector<mrb::Insn> out;
  out.reserve(insns.size());
  auto sym = [&](const char *name) {
    mrb::Irep &m = const_cast<mrb::Irep &>(irep);  // (appended only: every index there is keeps its name)
    for (std::size_t i = 0; i < m.syms.size(); ++i)
      if (m.syms[i] == name) return static_cast<std::uint32_t>(i);
    m.syms.push_back(name);
    if (!m.sym_null.empty()) m.sym_null.push_back(false);
    return static_cast<std::uint32_t>(m.syms.size() - 1);
  };
  for (const mrb::Insn &in : insns) {
    const char *op = nullptr;
    switch (in.op) {
      case mrb::OP_ADD: case mrb::OP_ADDI: case mrb::OP_ADDILV: op = "+"; break;
      case mrb::OP_SUB: case mrb::OP_SUBI: case mrb::OP_SUBILV: op = "-"; break;
      case mrb::OP_MUL: op = "*"; break;
      case mrb::OP_DIV: op = "/"; break;
      case mrb::OP_EQ: op = "=="; break;
      case mrb::OP_LT: op = "<"; break;
      case mrb::OP_LE: op = "<="; break;
      case mrb::OP_GT: op = ">"; break;
      case mrb::OP_GE: op = ">="; break;
      case mrb::OP_GETIDX: case mrb::OP_GETIDX0: op = "[]"; break;
      case mrb::OP_SETIDX: op = "[]="; break;
      default: break;
    }
    if (ne && in.op == mrb::OP_SEND && in.args.size() >= 3 && in.args[2] == 1 && in.args[1] < irep.syms.size() &&
        irep.syms[in.args[1]] == "!=" && in.len >= 2) {
      mrb::Insn eq = in, no = in;
      eq.len = 1;
      eq.args = {};
      for (const std::uint32_t v : {in.args[0], sym("=="), 1u}) eq.args.push_back(v);
      no.pc = in.pc + 1;
      no.len = in.len - 1;
      no.op = mrb::OP_SEND0;
      no.name = mrb::op_name(mrb::OP_SEND0);
      no.args = {};
      for (const std::uint32_t v : {in.args[0], sym("!")}) no.args.push_back(v);
      out.push_back(eq);
      out.push_back(no);
      continue;
    }
    if (op == nullptr || g_redef.ops.count(op) == 0) {
      out.push_back(in);
      continue;
    }
    std::size_t at = in.pc;
    std::size_t left = in.len;
    std::size_t parts = in.op == mrb::OP_ADDI || in.op == mrb::OP_SUBI ? 2
                        : in.op == mrb::OP_GETIDX0 ? 3
                        : in.op == mrb::OP_ADDILV || in.op == mrb::OP_SUBILV ? 4 : 1;
    auto add = [&](int code, std::initializer_list<std::uint32_t> args) {
      mrb::Insn n;
      n.pc = at;
      n.len = parts == 1 ? left : 1;
      n.op = code;
      n.name = mrb::op_name(code);
      for (const std::uint32_t a : args) n.args.push_back(a);
      at += n.len;
      left -= n.len;
      --parts;
      out.push_back(n);
    };
    const std::uint32_t a = in.args.at(0);
    switch (in.op) {
      case mrb::OP_ADDI: case mrb::OP_SUBI:
        add(mrb::OP_LOADI8, {a + 1, in.args.at(1)});
        add(mrb::OP_SEND, {a, sym(op), 1});
        break;
      case mrb::OP_ADDILV: case mrb::OP_SUBILV: {
        const std::uint32_t b = in.args.at(1);
        add(mrb::OP_MOVE, {b, a});
        add(mrb::OP_LOADI8, {b + 1, in.args.at(2)});
        add(mrb::OP_SEND, {b, sym(op), 1});
        add(mrb::OP_MOVE, {a, b});
        break;
      }
      case mrb::OP_GETIDX0:
        add(mrb::OP_MOVE, {a, in.args.at(1)});
        add(mrb::OP_LOADI_0, {a + 1});
        add(mrb::OP_SEND, {a, sym(op), 1});
        break;
      case mrb::OP_SETIDX: add(mrb::OP_SEND, {a, sym(op), 2}); break;
      default: add(mrb::OP_SEND, {a, sym(op), 1}); break;
    }
  }
  insns.swap(out);
}

// The scan (before any body is decoded for lowering: it reads the file's own instructions).
struct RedefScan {
  std::map<std::string, std::set<std::string>> defs;    // by the lexical scope of the class or module body
  std::map<std::string, std::set<std::string>> mixins;  // scope -> the last names of the modules mixed into it
  std::set<std::string> eval_defs;                      // definitions in a class_eval block of a receiver not ruled out
  std::set<std::string> all_defs;
  std::string unsupported;
  std::set<std::string> open;                           // scopes with a definition or a mixin that is not named

  static bool is_send_op(int op) {
    return op == mrb::OP_SEND || op == mrb::OP_SEND0 || op == mrb::OP_SENDB || op == mrb::OP_SSEND ||
           op == mrb::OP_SSEND0 || op == mrb::OP_SSENDB;
  }
  static std::string last_name(const std::string &scope) {
    const std::size_t at = scope.rfind("::");
    return at == std::string::npos ? scope : scope.substr(at + 2);
  }
  static const mrb::Insn *setter(const std::vector<mrb::Insn> &insns, std::size_t i, std::uint32_t reg) {
    for (std::size_t j = i; j-- > 0;)
      if (!insns[j].args.empty() && insns[j].args[0] == reg && !is_jump_op(insns[j].op)) return &insns[j];
    return nullptr;
  }
  static std::string sym(const mrb::Irep &irep, std::uint32_t i) { return i < irep.syms.size() ? irep.syms[i] : std::string(); }

  void define(const std::string &scope, const std::string &name, bool in_eval) {
    defs[scope].insert(name);
    all_defs.insert(name);
    if (in_eval) eval_defs.insert(name);
  }
  // scope: the class or module the body's definitions go to ("" the main program); in_eval: a class_eval block's
  void walk(const mrb::Irep &irep, const std::string &scope, bool in_eval, bool singleton) {
    if (g_redef_runtime.count(&irep) != 0) return;
    const std::vector<mrb::Insn> insns = mrb::decode_iseq(irep);
    std::map<std::uint32_t, std::string> child_scope;  // child index -> scope (class and module bodies)
    std::set<std::uint32_t> child_eval, child_single;
    std::map<std::uint32_t, std::string> made;  // register -> the scope of the CLASS or MODULE it holds
    std::set<std::uint32_t> sclass_regs;
    for (std::size_t i = 0; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      if ((in.op == mrb::OP_CLASS || in.op == mrb::OP_MODULE) && in.args.size() >= 2) {
        const std::string name = sym(irep, in.args[1]);
        const mrb::Insn *outer = setter(insns, i, in.args[0]);
        std::string full = scope.empty() ? name : scope + "::" + name;
        if (outer != nullptr && outer->op == mrb::OP_OCLASS) full = name;
        else if (outer != nullptr && (outer->op == mrb::OP_GETCONST || outer->op == mrb::OP_GETMCNST) && outer->args.size() >= 2)
          full = sym(irep, outer->args[1]) + "::" + name;
        made[in.args[0]] = full;
        sclass_regs.erase(in.args[0]);
      } else if (in.op == mrb::OP_SCLASS) {
        sclass_regs.insert(in.args.at(0));
        made.erase(in.args.at(0));
      } else if (in.op == mrb::OP_EXEC && in.args.size() >= 2) {
        if (sclass_regs.count(in.args[0]) != 0) child_single.insert(in.args[1]);
        const auto m = made.find(in.args[0]);
        if (m != made.end()) child_scope[in.args[1]] = m->second;
      } else if (in.op == mrb::OP_TDEF && in.args.size() >= 2) {
        if (!singleton) define(scope, sym(irep, in.args[1]), in_eval);
      } else if (in.op == mrb::OP_DEF && in.args.size() >= 2) {
        if (!singleton) define(scope, sym(irep, in.args[1]), in_eval);
      } else if (in.op == mrb::OP_ALIAS && !in.args.empty()) {
        if (!singleton) define(scope, sym(irep, in.args[0]), in_eval);
      } else if (is_send_op(in.op) && in.args.size() >= 2) {
        call(irep, insns, i, scope, in_eval, singleton, child_eval);
      }
    }
    const std::map<std::uint32_t, std::string> blocks = std::move(eval_scope);
    eval_scope.clear();
    for (const auto &b : blocks) child_scope[b.first] = b.second;
    for (std::size_t c = 0; c < irep.reps.size(); ++c) {
      const std::uint32_t at = static_cast<std::uint32_t>(c);
      const auto cs = child_scope.find(at);
      if (cs != child_scope.end()) walk(irep.reps[c], cs->second, false, false);
      else walk(irep.reps[c], scope, in_eval || child_eval.count(at) != 0, singleton || child_single.count(at) != 0);
    }
  }
  void call(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t i, const std::string &scope, bool in_eval,
            bool singleton, std::set<std::uint32_t> &child_eval) {
    const mrb::Insn &in = insns[i];
    const std::string name = sym(irep, in.args[1]);
    const bool self_call = in.op == mrb::OP_SSEND || in.op == mrb::OP_SSEND0 || in.op == mrb::OP_SSENDB;
    const bool evals = name == "class_eval" || name == "module_eval" || name == "class_exec" || name == "module_exec";
    const bool mixes = name == "include" || name == "prepend";
    const bool defines = name == "define_method" || name == "alias_method" || name == "attr" || name == "attr_reader" ||
                         name == "attr_writer" || name == "attr_accessor";
    const bool sends = name == "send" || name == "__send__" || name == "public_send";
    if (!evals && !mixes && !defines && !sends) return;
    const std::uint32_t reg = in.args[0];
    const unsigned n = in.args.size() >= 3 ? in.args[2] & 0x0f : 0;
    // the receiver: the scope it defines in; unknown when it is no constant
    std::string target = scope;
    bool unknown = false;
    if (!self_call) {
      const mrb::Insn *r = setter(insns, i, reg);
      if (r != nullptr && (r->op == mrb::OP_GETCONST || r->op == mrb::OP_GETMCNST) && r->args.size() >= 2) target = sym(irep, r->args[1]);
      else unknown = true;
    }
    // the literal Symbols and constants among the arguments
    std::vector<std::string> symbols, consts;
    bool other = n == 15;
    for (unsigned k = 1; n != 15 && k <= n; ++k) {
      const mrb::Insn *a = setter(insns, i, reg + k);
      if (a != nullptr && a->op == mrb::OP_LOADSYM && a->args.size() >= 2) symbols.push_back(sym(irep, a->args[1]));
      else if (a != nullptr && (a->op == mrb::OP_GETCONST || a->op == mrb::OP_GETMCNST) && a->args.size() >= 2)
        consts.push_back(sym(irep, a->args[1]));
      else other = true;
    }
    if (sends) {  // Array.send(:include, M), String.send(:define_method, :x)
      if (symbols.empty() || unknown) return;
      const std::string what = symbols.front();
      symbols.erase(symbols.begin());
      if (what == "include" || what == "prepend") {
        for (const std::string &m : consts) mixins[target].insert(m);
        if (other && consts.empty()) open.insert(target);
      } else if (what == "define_method" || what == "alias_method") {
        if (symbols.empty()) open.insert(target);
        else define(target, symbols.front(), in_eval);
      }
      return;
    }
    if (evals) {
      if (in.op == mrb::OP_SENDB || in.op == mrb::OP_SSENDB) {
        const mrb::Insn *b = setter(insns, i, reg + (n == 15 ? 2 : n + 1));
        if (b != nullptr && b->op == mrb::OP_BLOCK && b->args.size() >= 2) {
          // a constant receiver: its definitions are the constant's
          if (!unknown && !self_call) eval_scope[b->args[1]] = target;
          else child_eval.insert(b->args[1]);
        }
      }
      return;
    }
    if (singleton) return;
    if (mixes) {
      if (unknown) return;  // (x.extend or a computed class: its methods are looked up when it runs)
      for (const std::string &m : consts) mixins[target].insert(m);
      if (other) open.insert(target);
      return;
    }
    // define_method, alias_method, attr_*
    if (unknown) {
      for (const std::string &s : symbols) eval_defs.insert(s);
      return;
    }
    if (name == "define_method" || name == "alias_method") {
      if (symbols.empty()) open.insert(target);
      else define(target, symbols.front(), in_eval);
    } else {
      if (other) open.insert(target);
      for (const char *v : {"Array", "Hash", "String", "Integer", "Float", "Symbol", "Range", "NilClass", "TrueClass", "FalseClass"})
        if (target == v && unsupported.empty())
          unsupported = "an attr_reader, attr_writer or attr_accessor of a core value class is not lowered yet (" + target + "#" +
                        (symbols.empty() ? name : symbols.front()) + ")";
      for (const std::string &s : symbols) {
        if (name != "attr_writer") define(target, s, in_eval);
        if (name == "attr_writer" || name == "attr_accessor") define(target, s + "=", in_eval);
      }
    }
  }
  std::map<std::uint32_t, std::string> eval_scope;  // (of the irep being walked: a class_eval block of a constant)
};

bool redef_core_scope(const std::string &scope);  // (with core_redef_names, below)

void redef_mark_runtime(const mrb::Irep &irep, const std::vector<std::string> &files) {
  if (irep.has_dbg && !irep.dbg_files.empty()) {
    const std::uint16_t idx = irep.dbg_files.front().name_idx;
    if (idx < files.size() && files[idx].find("tests/mrbbc/runtime/") != std::string::npos) g_redef_runtime.insert(&irep);
  }
  for (const mrb::Irep &child : irep.reps) redef_mark_runtime(child, files);
}

// Sets g_redef for the program (module mode: nothing, as before: a module is not the whole program).
void redef_scan(const mrb::Module &module, bool module_mode) {
  g_redef = CoreRedef();
  g_redef_runtime.clear();
  if (module_mode) return;
  redef_mark_runtime(module.root(), module.dbg_filenames);
  RedefScan scan;
  scan.walk(module.root(), "", false, false);
  std::set<std::string> names = scan.eval_defs;
  std::set<std::string> enum_defs;
  bool open = false;
  unsigned each_mask = 0;
  std::set<std::string> scopes;
  for (const auto &d : scan.defs) scopes.insert(d.first);
  for (const auto &m : scan.mixins) scopes.insert(m.first);
  scopes.insert(scan.open.begin(), scan.open.end());
  for (const std::string &scope : scopes) {
    if (!redef_core_scope(scope)) continue;
    std::set<std::string> here;
    if (const auto d = scan.defs.find(scope); d != scan.defs.end()) here = d->second;
    // the modules mixed into it, and theirs
    std::set<std::string> seen;
    std::vector<std::string> work;
    if (const auto m = scan.mixins.find(scope); m != scan.mixins.end()) work.assign(m->second.begin(), m->second.end());
    if (scan.open.count(scope) != 0) open = true;
    while (!work.empty()) {
      const std::string mod = work.back();
      work.pop_back();
      if (!seen.insert(mod).second) continue;
      for (const auto &d : scan.defs)
        if (!d.first.empty() && RedefScan::last_name(d.first) == mod) here.insert(d.second.begin(), d.second.end());
      for (const auto &m : scan.mixins)
        if (!m.first.empty() && RedefScan::last_name(m.first) == mod) work.insert(work.end(), m.second.begin(), m.second.end());
    }
    names.insert(here.begin(), here.end());
    if (here.count("each") != 0 || scan.open.count(scope) != 0) {
      if (scope == "Array") each_mask |= 1;
      if (scope == "Hash") each_mask |= 2;
      if (scope == "Range") each_mask |= 4;
    }
    if (scope == "Enumerable")
      for (const std::string &n : here)
        if (redef_enumerable_names().count(n) != 0) enum_defs.insert(n);
  }
  if (scan.eval_defs.count("each") != 0) each_mask |= 7;
  static const char *const ops[] = {"+", "-", "*", "/", "==", "<", "<=", ">", ">=", "[]", "[]="};
  if (open) {  // a name the build does not know: every name the program defines, and every operator
    names.insert(scan.all_defs.begin(), scan.all_defs.end());
    names.insert(std::begin(ops), std::end(ops));
    if (scan.all_defs.count("each") != 0) each_mask |= 7;
  }
  g_redef.unsupported = scan.unsupported;
  for (const char *cls : {"Array", "Hash", "String"}) {  // (the runtime's .new and literals run no method of the program's)
    const auto d = scan.defs.find(cls);
    if (g_redef.unsupported.empty() && d != scan.defs.end() && d->second.count("initialize") != 0)
      g_redef.unsupported = "a redefinition of initialize of a core value class is not lowered yet (" + std::string(cls) + "#initialize)";
  }
  // (the runtime runs a collection's each of the program's for an Array, a Hash, a Range and a Struct only)
  for (const char *cls : {"Set", "Enumerator", "Enumerator::Lazy", "IO", "File", "Dir"}) {
    const auto d = scan.defs.find(cls);
    if (g_redef.unsupported.empty() && d != scan.defs.end() && d->second.count("each") != 0)
      g_redef.unsupported = "a redefinition of each of this core class is not lowered yet (" + std::string(cls) + "#each)";
  }
  g_redef.names = std::move(names);
  g_redef.each_mask = each_mask;
  g_redef.enum_names = std::move(enum_defs);
  for (const char *op : ops)
    if (g_redef.names.count(op) != 0) g_redef.ops.insert(op);
}
