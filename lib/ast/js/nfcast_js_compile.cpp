// nfcast-js: the compiler from the syntax tree to bytecode (docs/notes/nfcast-js.md).
//
// Every variable of a function has its own local slot. Whether closures capture a variable is only known once the whole
// function is compiled, so the accesses are emitted as local ones and finish() rewrites those of captured slots to go
// through a cell. `finally` blocks are compiled inline at each exit of their `try`.
#include <unordered_map>
#include <unordered_set>

#include "nfcast_js_ast.hpp"
#include "nfcast_js_impl.hpp"

namespace nfcast {
namespace js {

void (*compile_observer)(StateImpl& I, FuncProto* p) = nullptr;

const char* op_name(int op) {
  static const char* const names[] = {
#define X(n) #n,
      NFCAST_JS_OPS(X)
#undef X
  };
  return op >= 0 && op < OP_COUNT ? names[op] : "?";
}

namespace {

enum VKind : std::uint8_t { V_VAR, V_LET, V_CONST, V_SELF };  // V_SELF: a function expression's own name

struct VarInfo {
  int slot;
  VKind kind;
  bool param = false;  // a parameter, or a catch clause's plain name: `var` in an eval may repeat it
};

struct Scope {
  std::unordered_map<std::u16string, VarInfo> vars;
  Scope* parent = nullptr;
  // The scope of a `with` statement: the hidden variable holding its object. EVAL_VARS: the scope of a sloppy function
  // that calls eval(...): the one holding the object that has the variables such calls declared (undefined until then).
  std::u16string with_var;
};

struct Ctl {
  enum K { LOOP, SWITCH, LABEL, TRY, HOLD } k = LOOP;  // HOLD: only values kept on the stack, never a jump's target
  std::vector<std::u16string> labels;
  std::vector<int> breaks, continues;
  int stack_slots = 0;      // values the construct keeps on the stack while its body runs
  Node* finally = nullptr;  // TRY: the block to run on the way out
  int close_slot = -1;      // a for-of loop: the local holding its iterator, closed when the loop is left early
  bool async_close = false;  // a for-await loop: what return() gives is awaited
};

struct FS {
  FS* parent = nullptr;
  FuncProto* p = nullptr;
  Scope* scope = nullptr;   // innermost
  Scope* fscope = nullptr;  // the function's own
  std::vector<Ctl> ctl;
  std::vector<char> captured, entry;  // per slot: captured by a closure; initialized at entry (not by INIT_SLOT)
  std::vector<std::vector<int>> opt_jumps;
  std::unordered_map<GcObj*, int> str_consts;
  bool is_arrow = false, is_script = false;
  int barrier = -1;        // see emit
  bool is_module = false;  // a module's body: its top-level declarations are the module's cells
  bool in_params = false;  // compiling the parameters' defaults
  bool is_eval = false;  // the code of a direct eval: a name its caller has is the caller's, not a new variable
  bool in_function = false;  // an eval's environment: the calling code was inside a function
  Scope* pscope = nullptr;   // the parameters' scope: fscope, or outside it when a parameter has an expression
  std::unordered_set<std::u16string> own;  // an eval's code: the names that are variables of the calling function itself
  std::u16string evars;      // EVAL_VARS: where a sloppy eval's code puts its variables
  std::vector<std::pair<std::size_t, int>> fin_results;  // per `finally` being compiled: its depth in ctl, the outer result slot
  // MAPPED_ARGS: a sloppy function's plain parameters and arguments[i] are the same variables. Only made so when it can be
  // seen: a parameter is assigned, or `arguments` is used for more than reading it.
  bool simple = false, args_escape = false, param_written = false;
  bool derived = false, super_prop = false, no_arguments = false;  // an eval's environment: what the calling code may use
  std::vector<std::u16string> params;  // the parameters' names: a top-level let / const / class may not repeat one
  int result_slot = -1;
};

struct Ref {
  enum K { LOCAL, UPVAL, GLOBAL } k = GLOBAL;
  int idx = 0;
  VKind kind = V_VAR;
};

struct Compiler {
  StateImpl& I;
  std::shared_ptr<std::string> filename;
  std::shared_ptr<std::string> referrer;  // when not the file itself
  std::shared_ptr<std::string> source;  // kept for Function.prototype.toString; not for the prelude, whose functions read as native
  FS* fs = nullptr;
  std::vector<std::unique_ptr<Scope>> scopes;
  std::vector<std::u16string> pending_labels;
  bool dynamic = false;  // some scope has a with_var
  std::string err;
  int err_line = 0;
  int line = 0;

  explicit Compiler(StateImpl& i) : I(i) {}

  void fail(const std::string& m, int at = -1) {
    if (err.empty()) {
      err = m;
      err_line = at < 0 ? line : at;
    }
  }

  // ---- emission ----

  // PEEPHOLE: an instruction that follows one it can merge with replaces it, unless a jump may land between the two
  // (fs->barrier: the last position taken as a label).
  int emit(Op op, int a = 0, int b = 0) {
    std::vector<Ins>& code = fs->p->code;
    if (!code.empty() && fs->barrier != static_cast<int>(code.size())) {
      Ins& last = code.back();
      if (op == OP_POP && last.op == OP_SET_LOCAL && last.b == 0) {  // store and drop
        last.op = OP_INIT_LOCAL;
        return static_cast<int>(code.size()) - 1;
      }
      if (op == OP_JMP_F && last.op >= OP_LT && last.op <= OP_GE) {  // compare and branch
        last.op = static_cast<std::uint8_t>(OP_JF_LT + (last.op - OP_LT));
        last.a = a;
        return static_cast<int>(code.size()) - 1;
      }
    }
    fs->p->code.push_back(Ins{static_cast<std::uint8_t>(op), a, b});
    fs->p->lines.push_back(line);
    return static_cast<int>(fs->p->code.size()) - 1;
  }
  int here() {
    fs->barrier = static_cast<int>(fs->p->code.size());
    return fs->barrier;
  }
  void patch(int at) { fs->p->code[at].a = here(); }
  void patch_to(const std::vector<int>& js, int target) {
    for (int j : js) fs->p->code[j].a = target;
  }
  int konst(const std::u16string& s) {
    Str* a = I.intern(s);
    auto it = fs->str_consts.find(a);
    if (it != fs->str_consts.end()) return it->second;
    fs->p->consts.push_back(sv(a));
    int k = static_cast<int>(fs->p->consts.size()) - 1;
    fs->str_consts[a] = k;
    return k;
  }
  void push_num(double d) {
    if (d >= -1e9 && d <= 1e9 && std::trunc(d) == d && !(d == 0 && std::signbit(d))) {
      emit(OP_PUSH_INT, static_cast<std::int32_t>(d));
    } else {
      fs->p->consts.push_back(Value::number(d));
      emit(OP_PUSH_CONST, static_cast<int>(fs->p->consts.size()) - 1);
    }
  }
  void push_str(const std::u16string& s) { emit(OP_PUSH_CONST, konst(s)); }

  // ---- scopes and variables ----

  int new_slot(FS* f, bool entry) {
    f->captured.push_back(0);
    f->entry.push_back(entry);
    return f->p->nlocals++;
  }
  void push_scope() {
    scopes.emplace_back(new Scope);
    scopes.back()->parent = fs->scope;
    fs->scope = scopes.back().get();
  }
  void pop_scope() { fs->scope = fs->scope->parent; }
  bool at_script_top() { return fs->is_script && fs->scope == fs->fscope; }
  bool at_lex_top() { return at_script_top() && !fs->is_eval; }  // an eval keeps its let, const and class to itself
  bool at_module_top() { return fs->is_module && fs->scope == fs->fscope; }

  // Declares NAME in the current scope (not at the top of a script, whose declarations are properties of the global object).
  int declare(const std::u16string& name, VKind kind, bool entry) {
    auto it = fs->scope->vars.find(name);
    if (it != fs->scope->vars.end()) {
      it->second.kind = kind;
      return it->second.slot;
    }
    int slot = new_slot(fs, entry);
    fs->scope->vars[name] = VarInfo{slot, kind};
    return slot;
  }

  bool lookup(FS* f, const std::u16string& name, Ref& r) {
    if (!f) return false;  // around an indirect eval
    for (Scope* s = f->scope; s; s = s->parent) {
      auto it = s->vars.find(name);
      if (it != s->vars.end()) {
        r.k = Ref::LOCAL;
        r.idx = it->second.slot;
        r.kind = it->second.kind;
        return true;
      }
    }
    if (!f->is_arrow && !f->is_script && name == u"arguments") {
      int slot = new_slot(f, true);
      (f->pscope ? f->pscope : f->fscope)->vars[name] = VarInfo{slot, V_VAR};
      f->p->args_slot = slot;
      r.k = Ref::LOCAL;
      r.idx = slot;
      r.kind = V_VAR;
      return true;
    }
    if (!f->parent) return false;
    Ref outer;
    if (!lookup(f->parent, name, outer)) return false;
    if (outer.k == Ref::LOCAL) f->parent->captured[outer.idx] = 1;
    bool from_local = outer.k == Ref::LOCAL;
    r.k = Ref::UPVAL;
    r.kind = outer.kind;
    for (std::size_t i = 0; i < f->p->upvals.size(); i++)
      if (f->p->upvals[i].from_local == from_local && f->p->upvals[i].index == outer.idx) {
        r.idx = static_cast<int>(i);
        return true;
      }
    f->p->upvals.push_back(UpvalDesc{from_local, outer.idx});
    r.idx = static_cast<int>(f->p->upvals.size()) - 1;
    return true;
  }

  Ref resolve(const std::u16string& name) {
    Ref r;
    if (!lookup(fs, name, r)) r.k = Ref::GLOBAL;
    return r;
  }

  // The `with` objects between here and NAME's declaration, innermost first: each may hold the name instead.
  std::vector<std::u16string> withs_for(const std::u16string& name) {
    std::vector<std::u16string> out;
    if (!dynamic || name.empty() || name[0] == '%' || name[0] == '#') return out;
    for (FS* f = fs; f; f = f->parent) {
      for (Scope* sc = f->scope; sc; sc = sc->parent) {
        if (sc->vars.count(name)) return out;
        if (!sc->with_var.empty()) out.push_back(sc->with_var);
      }
      if (name == u"arguments" && !f->is_arrow && !f->is_script) return out;
    }
    return out;
  }
  static bool is_evars(const std::u16string& w) { return w.compare(0, 6, u"%evars") == 0; }
  std::u16string hidden_name(const char16_t* prefix) { return prefix + utf8_to_utf16(std::to_string(I.hidden_names++)); }

  // Whether NAME, declared by the eval or module code being compiled, is a variable that was there before it.
  bool outer_var(const std::u16string& name) {
    if (!fs->is_eval) return false;
    if (fs->is_module) {
      Ref r;
      return lookup(fs->parent, name, r);
    }
    return !fs->p->strict && fs->own.count(name);
  }
  // Makes NAME a variable of the calling function: a property of its EVAL_VARS object.
  void declare_evar(const std::u16string& name) {
    load_plain(fs->evars);
    emit(OP_DECL_EVAR, konst(name));
    store_plain(fs->evars);
    emit(OP_POP);
  }

  // DERIVED_THIS: a derived class's constructor keeps `this` in a variable, uninitialized until super() returns, and
  // itself in another, so that the arrow functions and evals inside it share the one and can call the parent of the other.
  bool in_derived() {
    for (FS* f = fs; f; f = f->parent)
      if (!f->is_arrow) return f->p->fkind == F_CLASS_DERIVED;
      else if (!f->parent) return f->derived;
    return false;
  }
  void load_this() {
    if (!in_derived()) {
      emit(OP_PUSH_THIS);
      return;
    }
    Ref r = resolve(u"%this");
    emit(r.k == Ref::LOCAL ? OP_GET_LOCAL : OP_GET_UPVAL, r.idx, konst(u"this") + 1);
  }
  // Before an instruction that takes `this` from the frame.
  void sync_this() {
    if (!in_derived()) return;
    load_this();
    emit(OP_FRAME_THIS);
  }

  // For each `with` object that has NAME (and does not hide it through Symbol.unscopables), FOUND emits what to do with
  // the object's property; when none has it, the code emitted after this call runs. Returns the jumps to patch after it.
  template <class F>
  std::vector<int> with_chain(const std::u16string& name, F found) {
    std::vector<int> ends;
    for (auto& w : withs_for(name)) {
      load_plain(w);
      emit(OP_HAS_WITH, konst(name));
      int next = emit(OP_JMP_F);
      found(w);
      ends.push_back(emit(OP_JMP));
      patch(next);
    }
    return ends;
  }

  // The property is looked for again before it is read or written (a proxy sees that, and a getter may have removed it).
  void still_there(const std::u16string& w, const std::u16string& name) {
    if (!is_evars(w)) emit(OP_HAS_WITH, konst(name), 1);
  }
  void load_ident(const std::u16string& name) {
    std::vector<int> ends = with_chain(name, [&](const std::u16string& w) {
      load_plain(w);
      still_there(w, name);
      emit(OP_GET_PROP, konst(name));
    });
    load_plain(name);
    patch_to(ends, here());
  }
  // Assigns the top of the stack, which stays.
  void store_ident(const std::u16string& name) {
    std::vector<int> ends = with_chain(name, [&](const std::u16string& w) {
      load_plain(w);
      still_there(w, name);
      emit(OP_SWAP);
      emit(OP_SET_PROP, konst(name));
    });
    store_plain(name);
    patch_to(ends, here());
  }

  // An identifier a `with` object may hold, as a reference on the stack (the object that has it, or undefined): an
  // assignment finds the binding once, before its right-hand side runs.
  bool ref_needed(const std::u16string& name) { return !withs_for(name).empty(); }
  void ref_push(const std::u16string& name) {
    std::vector<int> ends = with_chain(name, [&](const std::u16string& w) { load_plain(w); });
    emit(OP_PUSH_UNDEF);
    patch_to(ends, here());
  }
  // [base] -> [base, value]
  void ref_load(const std::u16string& name) {
    emit(OP_DUP);
    emit(OP_PUSH_UNDEF);
    emit(OP_SEQ);
    int plain = emit(OP_JMP_T);
    emit(OP_DUP);
    emit(OP_HAS_WITH, konst(name), 1);
    emit(OP_GET_PROP, konst(name));
    int end = emit(OP_JMP);
    patch(plain);
    load_plain(name);
    patch(end);
  }
  // [base, value] -> [value]
  void ref_store(const std::u16string& name) {
    emit(OP_SWAP);
    emit(OP_DUP);
    emit(OP_PUSH_UNDEF);
    emit(OP_SEQ);
    int plain = emit(OP_JMP_T);
    emit(OP_HAS_WITH, konst(name), 1);
    emit(OP_SWAP);
    emit(OP_SET_PROP, konst(name));
    int end = emit(OP_JMP);
    patch(plain);
    emit(OP_POP);
    store_plain(name);
    patch(end);
  }

  void load_plain(const std::u16string& name) {
    Ref r = resolve(name);
    int tdz = r.k != Ref::GLOBAL && r.kind != V_VAR ? konst(name) + 1 : 0;  // names the binding in a dead-zone error
    if (r.k == Ref::LOCAL) emit(OP_GET_LOCAL, r.idx, tdz);
    else if (r.k == Ref::UPVAL) emit(OP_GET_UPVAL, r.idx, tdz);
    else if (name == u"undefined") emit(OP_PUSH_UNDEF);
    else if (name[0] == '#') fail("Private field '" + utf16_to_utf8(name) + "' must be declared in an enclosing class");
    else emit(OP_GET_GLOBAL, konst(name));
  }
  void store_plain(const std::u16string& name) {
    Ref r = resolve(name);
    if (r.k != Ref::GLOBAL && r.kind == V_CONST) emit(OP_THROW_CONST, konst(name));
    else if (r.k != Ref::GLOBAL && r.kind == V_SELF) {
      if (fs->p->strict) emit(OP_THROW_CONST, konst(name));  // sloppy code assigns to it without effect
    } else if (r.k == Ref::LOCAL) emit(OP_SET_LOCAL, r.idx, r.kind != V_VAR ? konst(name) + 1 : 0);
    else if (r.k == Ref::UPVAL) emit(OP_SET_UPVAL, r.idx, r.kind != V_VAR ? konst(name) + 1 : 0);
    else emit(OP_SET_GLOBAL, konst(name));
  }
  // Initializes a declared binding from the top of the stack, which is popped.
  void init_ident(const std::u16string& name, int kind = 'v') {
    if (!withs_for(name).empty()) {  // `var x = v` inside a with: the object's x when it has one
      store_ident(name);
      emit(OP_POP);
      return;
    }
    Ref r = resolve(name);
    if (r.k == Ref::LOCAL) {
      emit(OP_INIT_LOCAL, r.idx);
    } else if (r.k == Ref::UPVAL) {  // a `var` whose name an enclosing function's binding shadows cannot happen: declared first
      emit(OP_SET_UPVAL, r.idx, -1);
      emit(OP_POP);
    } else if (kind == 'v') {
      emit(OP_SET_GLOBAL, konst(name));
      emit(OP_POP);
    } else {
      emit(OP_INIT_LEX, konst(name));  // SCRIPT_LEX
    }
  }

  static void pattern_names(Node* t, std::vector<std::u16string>& out) {
    if (!t) return;
    switch (t->t) {
      case N_IDENT: out.push_back(t->s); break;
      case N_ASSIGN: pattern_names(t->a, out); break;
      case N_SPREAD: pattern_names(t->a, out); break;
      case N_ARRAY:
        for (Node* e : t->k) pattern_names(e, out);
        break;
      case N_OBJECT:
        for (Node* pr : t->k) pattern_names(pr->b, out);
        break;
      default: break;
    }
  }

  // The names `var` declares in a statement, without entering functions.
  static void collect_vars(Node* n, std::vector<std::u16string>& out) {
    if (!n) return;
    switch (n->t) {
      case N_VAR:
        if (n->op == 'v')
          for (Node* d : n->k) pattern_names(d->a, out);
        break;
      case N_BLOCK:
      case N_CASE:
        for (Node* s : n->k) collect_vars(s, out);
        break;
      case N_SWITCH:
        for (Node* c : n->k) collect_vars(c, out);
        break;
      case N_IF:
        collect_vars(n->b, out);
        collect_vars(n->c, out);
        break;
      case N_FOR:
        collect_vars(n->a, out);
        collect_vars(n->d, out);
        break;
      case N_FORIN:
      case N_FOROF:
        collect_vars(n->a, out);
        collect_vars(n->c, out);
        break;
      case N_WHILE:
      case N_DOWHILE: collect_vars(n->b, out); break;
      case N_TRY:
        collect_vars(n->a, out);
        collect_vars(n->c, out);
        collect_vars(n->d, out);
        break;
      case N_LABELED: collect_vars(n->a, out); break;
      case N_WITH: collect_vars(n->b, out); break;
      default: break;
    }
  }

  // ANNEX_B: in sloppy code a plain function declared in a nested block is also a `var` of the function (or script, or
  // eval) around it, unless a lexical declaration of an enclosing block has the name. Such declarations get op 1; the
  // statement then copies the block's binding to the variable (see N_FUNCDECL in statement).
  static Node* unlabel(Node* s) {
    while (s && s->t == N_LABELED) s = s->a;
    return s;
  }
  static void lexical_set(const std::vector<Node*>& stmts, bool functions, std::vector<std::u16string>& out) {
    for (Node* s : stmts) {
      s = unlabel(s);
      if (s->t == N_VAR && s->op != 'v') {
        for (Node* d : s->k) pattern_names(d->a, out);
      } else if (s->t == N_CLASSDECL || (s->t == N_FUNCDECL && functions)) {
        out.push_back(s->a->s);
      }
    }
  }
  void annex_b_judge(Node* s, std::vector<std::vector<std::u16string>>& outer, std::vector<std::u16string>& out) {
    if (s->a->flags & (FF_GENERATOR | FF_ASYNC)) return;
    bool clash = false;
    for (auto& set : outer)
      for (auto& name : set) clash |= name == s->a->s;
    for (auto& name : fs->params) clash |= name == s->a->s;
    Ref up;
    if (fs->is_eval && lookup(fs->parent, s->a->s, up) && up.kind != V_VAR) clash = true;
    if (clash) return;
    s->op = 1;
    out.push_back(s->a->s);
  }
  // OUTER: the lexical names of the lists around N, outermost first.
  void annex_b(Node* n, std::vector<std::vector<std::u16string>>& outer, std::vector<std::u16string>& out) {
    if (!n) return;
    auto inside = [&](const std::vector<Node*>& stmts) {
      for (Node* s : stmts)
        if (unlabel(s)->t == N_FUNCDECL) annex_b_judge(unlabel(s), outer, out);
      outer.emplace_back();  // the list's own names bar only what is nested deeper
      lexical_set(stmts, true, outer.back());
      for (Node* s : stmts)
        if (s->t != N_FUNCDECL) annex_b(s, outer, out);
      outer.pop_back();
    };
    switch (n->t) {
      case N_BLOCK: inside(n->k); break;
      case N_SWITCH: {
        std::vector<Node*> all;
        for (Node* c : n->k) all.insert(all.end(), c->k.begin(), c->k.end());
        inside(all);
        break;
      }
      case N_IF:
        annex_b(n->b, outer, out);
        annex_b(n->c, outer, out);
        break;
      case N_FOR: {
        outer.emplace_back();
        if (n->a && n->a->t == N_VAR && n->a->op != 'v')
          for (Node* d : n->a->k) pattern_names(d->a, outer.back());
        annex_b(n->d, outer, out);
        outer.pop_back();
        break;
      }
      case N_FORIN:
      case N_FOROF: {
        outer.emplace_back();
        if (n->a && n->a->t == N_VAR && n->a->op != 'v')
          for (Node* d : n->a->k) pattern_names(d->a, outer.back());
        annex_b(n->c, outer, out);
        outer.pop_back();
        break;
      }
      case N_WHILE:
      case N_DOWHILE: annex_b(n->b, outer, out); break;
      case N_TRY: {
        annex_b(n->a, outer, out);
        outer.emplace_back();
        if (n->b && n->b->t != N_IDENT) pattern_names(n->b, outer.back());  // a plain catch parameter may be redeclared
        annex_b(n->c, outer, out);
        outer.pop_back();
        annex_b(n->d, outer, out);
        break;
      }
      case N_LABELED: annex_b(n->a, outer, out); break;
      case N_WITH: annex_b(n->b, outer, out); break;
      default: break;
    }
  }
  void hoist_vars(const std::vector<Node*>& stmts) {
    std::vector<std::u16string> names;
    for (Node* s : stmts) collect_vars(s, names);
    std::size_t plain = names.size();
    if (!fs->p->strict) {
      std::vector<std::vector<std::u16string>> outer(1);
      lexical_set(stmts, false, outer.back());
      for (Node* s : stmts) annex_b(s, outer, names);
    }
    std::vector<std::pair<std::u16string, int>> lex;
    if (fs->is_script) {
      std::vector<int> lines;
      if (!fs->is_eval) lexical_names(stmts, true, lex, lines);
      for (auto& l : lex) emit(OP_GDECL, konst(l.first), GD_CHECK_LEX);
      for (std::size_t k = 0; k < plain; k++)
        if (!outer_var(names[k])) emit(OP_GDECL, konst(names[k]), GD_CHECK_VAR);
      for (Node* s : stmts)
        if ((s = unlabel(s))->t == N_FUNCDECL && !outer_var(s->a->s)) emit(OP_GDECL, konst(s->a->s), GD_CHECK_FUNC);
      for (Node* s : stmts) {
        std::vector<std::u16string> own;
        if (fs->is_eval) break;
        if (s->t == N_VAR && s->op != 'v')
          for (Node* d : s->k) pattern_names(d->a, own);
        else if (s->t == N_CLASSDECL) own.push_back(s->a->s);
        for (auto& name : own) emit(OP_GDECL, konst(name), s->t == N_VAR && s->op == 'c' ? GD_CONST : GD_LET);
      }
    }
    for (std::size_t k = 0; k < names.size(); k++) {
      const std::u16string& name = names[k];
      if (outer_var(name)) continue;
      if (name == u"arguments" && !fs->is_arrow && !fs->is_script && !fs->fscope->vars.count(name)) {  // the same variable
        Ref r;
        lookup(fs, name, r);
        continue;
      }
      if (!fs->evars.empty()) declare_evar(name);
      else if (fs->is_script) emit(OP_GDECL, konst(name), (k < plain ? GD_VAR : GD_ANNEX_B) + (fs->is_eval ? 1 : 0));
      else if (!fs->fscope->vars.count(name)) {
        int slot = new_slot(fs, true);
        fs->fscope->vars[name] = VarInfo{slot, V_VAR};
      } else if (fs->fscope->vars[name].kind == V_SELF) {
        fs->fscope->vars[name] = VarInfo{new_slot(fs, true), V_VAR};  // a variable of its own, undefined at first
      }
    }
  }

  // The lexical declarations of a block whose scope is the current one: `let`, `const` and `class` start uninitialized,
  // function declarations are made before the first statement.
  // The names a statement list declares lexically: let, const and class (kind 0), and functions (kind 1) unless the list
  // is a function's or script's own (FLEVEL), where functions are declared like `var`.
  static void lexical_names(const std::vector<Node*>& stmts, bool flevel, std::vector<std::pair<std::u16string, int>>& out, std::vector<int>& lines) {
    for (Node* s : stmts) {
      s = unlabel(s);
      std::vector<std::u16string> names;
      int kind = 0;
      if (s->t == N_VAR && s->op != 'v') {
        for (Node* d : s->k) pattern_names(d->a, names);
      } else if (s->t == N_CLASSDECL) {
        names.push_back(s->a->s);
      } else if (s->t == N_FUNCDECL && !flevel) {
        names.push_back(s->a->s);
        kind = s->a->flags & (FF_GENERATOR | FF_ASYNC) ? 2 : 1;
      }
      for (auto& n : names) {
        out.push_back({n, kind});
        lines.push_back(s->line);
      }
    }
  }

  // The early errors of a statement list's declarations: a name declared lexically twice, or lexically and by `var` (or
  // as one of EXTRA: the parameters, a catch parameter).
  void check_decls(const std::vector<Node*>& stmts, bool flevel, const std::vector<std::u16string>& extra) {
    std::vector<std::pair<std::u16string, int>> lex;
    std::vector<int> lines;
    lexical_names(stmts, flevel, lex, lines);
    if (lex.empty()) return;
    for (std::size_t i = 0; i < lex.size(); i++)
      for (std::size_t j = 0; j < i; j++)
        if (lex[i].first == lex[j].first && !(lex[i].second == 1 && lex[j].second == 1 && !fs->p->strict))  // Annex B: plain functions may repeat in sloppy blocks
          return fail("Identifier '" + utf16_to_utf8(lex[i].first) + "' has already been declared", lines[i]);
    std::vector<std::u16string> vars = extra;
    for (Node* s : stmts) {
      collect_vars(s, vars);
      if (flevel && unlabel(s)->t == N_FUNCDECL) vars.push_back(unlabel(s)->a->s);
    }
    for (auto& v : vars)
      for (std::size_t i = 0; i < lex.size(); i++)
        if (lex[i].first == v) return fail("Identifier '" + utf16_to_utf8(v) + "' has already been declared", lines[i]);
  }

  void block_decls(const std::vector<Node*>& stmts, const std::vector<std::u16string>* extra = nullptr) {
    bool module_top = at_module_top();
    bool top = at_script_top() || module_top, lex_top = at_lex_top() || module_top;
    bool flevel = fs->scope == fs->fscope;
    check_decls(stmts, flevel, extra ? *extra : flevel ? fs->params : std::vector<std::u16string>());
    std::vector<Node*> funcs;
    for (Node* s : stmts) {
      s = unlabel(s);
      if (s->t == N_VAR && s->op != 'v') {
        if (lex_top) continue;
        std::vector<std::u16string> names;
        for (Node* d : s->k) pattern_names(d->a, names);
        for (auto& name : names) emit(OP_INIT_SLOT, declare(name, s->op == 'c' ? V_CONST : V_LET, false));
      } else if (s->t == N_CLASSDECL) {
        if (!lex_top) emit(OP_INIT_SLOT, declare(s->a->s, V_LET, false));
      } else if (s->t == N_FUNCDECL) {
        if (module_top) continue;  // made by the module's init function
        funcs.push_back(s);
        if (top) continue;
        if (flevel && outer_var(s->a->s)) continue;
        if (flevel && !fs->evars.empty()) {
          declare_evar(s->a->s);
        } else if (flevel) {
          if (!fs->scope->vars.count(s->a->s) || fs->scope->vars[s->a->s].kind == V_SELF) declare(s->a->s, V_VAR, true);
        } else {
          emit(OP_INIT_SLOT, declare(s->a->s, V_LET, false));
        }
      }
    }
    for (Node* s : funcs) {
      line = s->line;
      emit(OP_CLOSURE, function(s->a, nullptr, false));
      if (top && !module_top && resolve(s->a->s).k == Ref::GLOBAL) emit(OP_DEF_GLOBAL, konst(s->a->s), fs->is_eval);
      else init_ident(s->a->s);
    }
  }

  // ---- functions ----

  static bool effect(const Ins& in, int& fall, int& jump, bool& jumps, bool& terminal) {
    jumps = terminal = false;
    jump = 0;
    switch (in.op) {
      case OP_PUSH_CONST: case OP_PUSH_INT: case OP_PUSH_UNDEF: case OP_PUSH_NULL: case OP_PUSH_TRUE: case OP_PUSH_FALSE:
      case OP_PUSH_THIS: case OP_DUP: case OP_PICK: case OP_GET_LOCAL: case OP_GET_CELL: case OP_GET_UPVAL: case OP_GET_GLOBAL: case OP_DELETE_GLOBAL:
      case OP_TYPEOF_GLOBAL: case OP_GET_METHOD: case OP_GET_SUPER: case OP_SUPER_BASE: case OP_NEW_OBJECT: case OP_CLOSURE: case OP_PUSH_NEW_TARGET:
        fall = 1;
        break;
      case OP_DUP2: case OP_GET_SUPER_METHOD: fall = 2; break;
      case OP_NEW_PRIVATE: case OP_IS_THROW: case OP_GET_HELPER: case OP_ITER_STEP: case OP_ITER_REST: case OP_NEW_REGEX: fall = 1; break;
      case OP_ITER_DONE: fall = -1; break;
      case OP_GET_PRIVATE: case OP_HAS_PRIVATE: case OP_SET_FIELDS: case OP_STATIC_BLOCK: case OP_SET_HOME: fall = -1; break;
      case OP_SET_PRIVATE: case OP_STATIC_FIELD: fall = -2; break;
      case OP_DEFINE_PRIVATE: fall = -3; break;
      case OP_YIELD:
        fall = 0;
        if (in.b & 1) jumps = true, jump = -1;
        break;
      case OP_DELEGATE:
        fall = 0;
        jump = -1;
        jumps = true;
        break;
      case OP_ADELEG_END:
        fall = -1;
        jump = -2;
        jumps = true;
        break;
      case OP_POP: case OP_INIT_LOCAL: case OP_INIT_CELL: case OP_DEF_GLOBAL: case OP_INIT_LEX: case OP_SET_PROP: case OP_GET_ELEM:
      case OP_DELETE_ELEM: case OP_GET_SUPER_ELEM: case OP_SET_SUPER: case OP_ARRAY_PUSH: case OP_ARRAY_SPREAD: case OP_INIT_PROP: case OP_OBJ_SPREAD: case OP_SET_PROTO:
      case OP_OBJ_REST:
        fall = -1;
        break;
      case OP_SET_ELEM: case OP_SET_SUPER_ELEM: case OP_INIT_ELEM: case OP_DEFINE_MEMBER: case OP_CALL_SPREAD: case OP_NEW_SPREAD: fall = -2; break;
      case OP_JMP:
        jumps = terminal = true;
        break;
      case OP_JMP_F: case OP_JMP_T:
        fall = jump = -1;
        jumps = true;
        break;
      case OP_JF_LT: case OP_JF_LE: case OP_JF_GT: case OP_JF_GE:
        fall = jump = -2;
        jumps = true;
        break;
      case OP_INC_LOCAL: case OP_INC_CELL: case OP_TO_KEY: fall = 0; break;
      case OP_JMP_F_KEEP: case OP_JMP_T_KEEP: case OP_JMP_NN_KEEP:
        fall = -1;
        jumps = true;
        break;
      case OP_OPT_JMP:
        fall = 0;
        jump = in.b ? -1 : 0;
        jumps = true;
        break;
      case OP_DIRECT_EVAL:
        fall = in.a < 0 ? -2 : -(in.a + 1);  // -1: the arguments are in an array
        break;
      case OP_CALL: case OP_NEW: fall = -(in.a + 1); break;
      case OP_SUPER_PARENT: fall = 1 - in.b; break;
      case OP_SUPER_CALL: fall = -in.a; break;
      case OP_SUPER_CALL_SPREAD: fall = -1; break;
      case OP_INIT_FIELDS: fall = -in.b; break;
      case OP_FRAME_THIS: fall = -1; break;
      case OP_RETURN: case OP_RETURN_UNDEF: case OP_THROW: case OP_THROW_CONST: terminal = true; break;
      case OP_NEW_ARRAY: case OP_CONCAT: fall = 1 - in.a; break;
      case OP_MAKE_CLASS: fall = in.a ? 0 : 1; break;
      case OP_TRY_PUSH:
        fall = 0;
        jump = 1;
        jumps = true;
        break;
      case OP_FOR_IN_NEXT: case OP_FOR_OF_NEXT:
        fall = 1;
        jumps = true;
        break;
      default:
        if (in.op >= OP_ADD && in.op <= OP_INSTANCEOF) fall = -1;
        else fall = 0;
    }
    return true;
  }

  // The deepest the value stack gets, by walking the code; a depth that differs between two ways to an instruction is a
  // compiler bug and reported as such.
  void measure(FuncProto* p) {
    std::vector<int> depth(p->code.size() + 1, -1);
    std::vector<int> work;
    depth[0] = 0;
    work.push_back(0);
    int deepest = 0;
    auto reach = [&](int pc, int d) {
      if (d < 0 || pc < 0 || pc > static_cast<int>(p->code.size())) return fail("internal: bad stack depth in compiled code", p->lines.empty() ? 0 : p->lines[0]);
      if (depth[pc] == -1) {
        depth[pc] = d;
        work.push_back(pc);
      } else if (depth[pc] != d) {
        fail("internal: stack depth mismatch at instruction " + std::to_string(pc) + " (" + op_name(p->code[pc < static_cast<int>(p->code.size()) ? pc : 0].op) + ")",
             pc < static_cast<int>(p->lines.size()) ? p->lines[pc] : 0);
      }
    };
    while (!work.empty() && err.empty()) {
      int pc = work.back();
      work.pop_back();
      if (pc >= static_cast<int>(p->code.size())) continue;
      int d = depth[pc], fall = 0, jump = 0;
      bool jumps, terminal;
      effect(p->code[pc], fall, jump, jumps, terminal);
      if (d > deepest) deepest = d;
      if (d + fall > deepest) deepest = d + fall;
      if (jumps) reach(p->code[pc].a, d + jump);
      if (!terminal) reach(pc + 1, d + fall);
    }
    p->max_stack = deepest + 2;
  }

  static void written(FS* f, int upval) {
    for (; f && f->parent; f = f->parent) {
      UpvalDesc u = f->p->upvals[upval];
      if (u.from_local) {
        f->parent->param_written |= u.index < f->parent->p->nparams;
        return;
      }
      upval = u.index;
    }
  }

  void finish(FS& f) {
    FuncProto* p = f.p;
    for (Ins& in : p->code) {
      if (in.op == OP_SET_UPVAL) written(&f, in.a);
      else if ((in.op == OP_SET_LOCAL || in.op == OP_INC_LOCAL || in.op == OP_INIT_LOCAL) && in.a < p->nparams) f.param_written = true;
    }
    if (p->args_slot >= 0 && f.simple && !p->strict && (f.param_written || f.args_escape)) {
      for (int i = 0; i < p->nparams; i++) {
        auto v = f.fscope->vars.find(f.params[i]);
        if (v == f.fscope->vars.end() || v->second.slot != i) continue;  // a later parameter has the same name
        f.captured[i] = 1;
        p->mapped_params.push_back(i);
      }
    }
    for (Ins& in : p->code) {
      switch (in.op) {
        case OP_GET_LOCAL: if (f.captured[in.a]) in.op = OP_GET_CELL; break;
        case OP_SET_LOCAL: if (f.captured[in.a]) in.op = OP_SET_CELL; break;
        case OP_INIT_LOCAL: if (f.captured[in.a]) in.op = OP_INIT_CELL; break;
        case OP_INC_LOCAL: if (f.captured[in.a]) in.op = OP_INC_CELL; break;
        case OP_INIT_SLOT: if (f.captured[in.a]) in.op = OP_NEW_CELL; break;
        case OP_FRESH_CELL: if (!f.captured[in.a]) in.op = OP_NOP; break;
        default: break;
      }
    }
    for (int s = 0; s < p->nlocals; s++)
      if (f.captured[s] && f.entry[s]) p->cellvars.push_back(s);
    measure(p);
    p->need = p->nlocals + p->max_stack + 12;
    p->plain = !p->is_generator && !p->is_async && p->args_slot < 0 && p->rest_slot < 0 && p->self_slot < 0 && p->cellvars.empty() && I.realms.empty();
    if (!err.empty()) return;
    if (compile_observer) compile_observer(I, p);
    if (!aot_attach(p)) fuse(p);
  }

  // `v++` or `v--` of a local whose value is used, from the instruction I on.
  static bool post_inc(const FuncProto* p, std::size_t i) {
    if (i + 5 >= p->code.size()) return false;
    const Ins* x = &p->code[i];
    return x[0].op == OP_GET_LOCAL && x[1].op == OP_TONUM && x[2].op == OP_DUP && (x[3].op == OP_INC || x[3].op == OP_DEC) &&
           x[4].op == OP_SET_LOCAL && x[4].a == x[0].a && x[5].op == OP_POP;
  }

  // Rewrites the first instruction of the commonest pairs to one that does the work of both (the fused instructions of
  // nfcast_js_impl.hpp). Nothing moves: the second instruction stays, for a jump that lands on it and for the cases the
  // fused one leaves to it, so no offset, line or stack depth changes.
  void fuse(FuncProto* p) {
    for (std::size_t i = 0; i + 1 < p->code.size(); i++) {
      Ins& x = p->code[i];
      const Ins& y = p->code[i + 1];
      int to = -1;
      if (x.op == OP_SET_LOCAL && y.op == OP_POP) {
        to = OP_PUT_LOCAL;
      } else if (x.op == OP_SET_PROP && y.op == OP_POP) {
        to = OP_PUT_PROP;
      } else if (i + 2 < p->code.size() && x.op == OP_ADD && y.op == OP_SET_LOCAL && p->code[i + 2].op == OP_POP) {
        x.op = OP_ADD_PUT;
        p->code[i + 1].op = OP_PUT_LOCAL;
        i += 2;
        continue;
      } else if (i + 2 < p->code.size() && x.op == OP_GET_LOCAL && (y.op == OP_GET_LOCAL || y.op == OP_PUSH_INT) && p->code[i + 2].op == OP_JF_LT) {
        x.op = y.op == OP_GET_LOCAL ? OP_LOCALS_JF_LT : OP_LOCAL_INT_JF_LT;
        i += 2;
        continue;
      } else if (i + 2 < p->code.size() && x.op == OP_GET_LOCAL && y.op == OP_GET_LOCAL && p->code[i + 2].op == OP_GET_ELEM) {
        x.op = OP_LOCALS_ELEM;
        i += 2;
        continue;
      } else if (i + 3 < p->code.size() && x.op == OP_GET_LOCAL && y.op == OP_GET_LOCAL && p->code[i + 2].op == OP_IN && p->code[i + 3].op == OP_JMP_F) {
        x.op = OP_LOCALS_IN_JF;
        i += 3;
        continue;
      } else if (post_inc(p, i)) {
        x.op = OP_POST_INC;
        p->code[i + 4].op = OP_PUT_LOCAL;
        i += 5;
        continue;
      } else if (x.op == OP_INC_LOCAL && y.op == OP_JMP) {
        to = OP_INC_JMP;
      } else if (i + 2 < p->code.size() && x.op == OP_GET_LOCAL && y.op == OP_PUSH_INT && y.a >= 0 && p->code[i + 2].op == OP_GET_ELEM) {
        x.op = OP_LOCAL_INT_ELEM;
        i += 2;
        continue;
      } else if (x.op == OP_PUSH_THIS && y.op == OP_GET_METHOD) {
        to = OP_THIS_METHOD;
      } else if (x.op == OP_GET_LOCAL) {
        if (post_inc(p, i + 1)) continue;
        // a, b.c: the pair to join is the second
        if (i + 2 < p->code.size() && y.op == OP_GET_LOCAL && (p->code[i + 2].op == OP_GET_PROP || p->code[i + 2].op == OP_GET_METHOD)) continue;
        if (y.op == OP_GET_LOCAL && x.a < 0x8000 && y.a < 0x8000) to = OP_GET_LOCAL2, x.a |= y.a << 16;
        else if (y.op == OP_GET_PROP) to = OP_LOCAL_PROP;
        else if (y.op == OP_GET_METHOD) to = OP_LOCAL_METHOD;
      } else if (x.op == OP_PUSH_THIS && y.op == OP_GET_PROP) {
        to = OP_THIS_PROP;
      } else if (x.op == OP_PUSH_INT) {
        switch (y.op) {
          case OP_ADD: to = OP_ADD_INT; break;
          case OP_SUB: to = OP_SUB_INT; break;
          case OP_BAND: to = OP_BAND_INT; break;
          case OP_BOR: to = OP_BOR_INT; break;
          case OP_BXOR: to = OP_BXOR_INT; break;
          case OP_SHL: to = OP_SHL_INT; break;
          case OP_SHR: to = OP_SHR_INT; break;
          case OP_USHR: to = OP_USHR_INT; break;
          case OP_LT: to = OP_LT_INT; break;
          case OP_SEQ: to = OP_SEQ_INT; break;
          case OP_MUL: to = OP_MUL_INT; break;
          case OP_MOD: to = OP_MOD_INT; break;
          default: break;
        }
      }
      if (to < 0) continue;
      x.op = static_cast<std::uint8_t>(to);
      i++;  // the second instruction is part of this pair
    }
  }

  FuncProto* new_proto(const std::u16string& name) {
    FuncProto* p = new FuncProto;
    I.link(p, G_CODE);
    p->filename = filename;
    p->referrer = referrer ? referrer : filename;
    p->name = I.intern(name);
    return p;
  }

  static bool has_expression(Node* t) {
    if (!t) return false;
    if (t->t == N_ASSIGN) return true;
    if (t->t == N_SPREAD) return has_expression(t->a);
    bool any = false;
    for (Node* e : t->k) any |= t->t == N_OBJECT ? (e->flags & PF_COMPUTED) || has_expression(e->b) : has_expression(e);
    return any;
  }

  // Compiles a function; returns its index in the enclosing function's protos.
  int function(Node* fn, const std::u16string* hint, bool is_expr) {
    FS f;
    f.parent = fs;
    f.p = new_proto(fn->s == u"%default" ? std::u16string(u"default") : !fn->s.empty() ? fn->s : hint ? *hint : std::u16string());
    FuncProto* p = f.p;
    if (source && fn->src_pos >= 0 && fn->src_end <= static_cast<int>(source->size())) p->source = source, p->src_pos = fn->src_pos, p->src_end = fn->src_end;
    fs->p->protos.push_back(p);
    int index = static_cast<int>(fs->p->protos.size()) - 1;
    p->fkind = fn->flags & FF_ARROW ? F_ARROW : fn->flags & FF_CLASS_CTOR ? (fn->flags & FF_DERIVED ? F_CLASS_DERIVED : F_CLASS_BASE) : fn->flags & FF_METHOD ? F_METHOD : F_NORMAL;
    p->strict = fs->p->strict || (fn->flags & FF_STRICT);
    f.is_arrow = fn->flags & FF_ARROW;
    p->is_generator = fn->flags & FF_GENERATOR;
    p->is_async = fn->flags & FF_ASYNC;
    int save_line = line;
    std::vector<std::u16string> save_labels;
    save_labels.swap(pending_labels);
    fs = &f;
    line = fn->line;
    push_scope();
    f.fscope = f.pscope = f.scope;
    auto eval_vars = [&](int flag) {
      if (p->strict || !(fn->flags & flag)) return;
      std::u16string var = hidden_name(u"%evars");
      declare(var, V_VAR, true);
      f.scope->with_var = var;
      dynamic = true;
    };

    // Positional parameters take slots 0..nparams-1.
    bool counting = true;
    for (Node* pm : fn->k) {
      if (pm->flags & 1) {
        counting = false;
        continue;
      }
      new_slot(&f, true);
      p->nparams++;
      if (pm->b) counting = false;
      if (counting) p->length++;
    }
    for (Node* pm : fn->k) pattern_names(pm->a, f.params);
    // PARAM_TDZ: from the first parameter with a default on, a plain parameter is uninitialized until its turn, so a
    // default that reads it or a later one throws.
    int first_default = -1;
    {
      int at = 0;
      for (Node* pm : fn->k) {
        if (pm->flags & 1) continue;
        if (pm->b && first_default < 0) first_default = at;
        at++;
      }
    }
    int i = 0;
    for (Node* pm : fn->k) {
      if (pm->flags & 1) {
        if (pm->a->t == N_IDENT) {
          p->rest_slot = declare(pm->a->s, V_VAR, true);
          f.fscope->vars[pm->a->s].param = true;
        } else {
          p->rest_slot = new_slot(&f, true);
        }
      } else if (pm->a->t == N_IDENT) {
        f.fscope->vars[pm->a->s] = VarInfo{i, first_default >= 0 && i >= first_default ? V_LET : V_VAR, true};
      }
      if (!(pm->flags & 1)) i++;
    }
    for (Node* pm : fn->k)
      if (pm->a->t != N_IDENT) {
        std::vector<std::u16string> names;
        pattern_names(pm->a, names);
        for (auto& name : names) declare(name, V_VAR, true);
      }
    if (is_expr && !fn->s.empty() && !(fn->flags & (FF_ARROW | FF_METHOD)) && !f.fscope->vars.count(fn->s)) p->self_slot = declare(fn->s, V_SELF, true);
    if (p->fkind == F_CLASS_DERIVED) {  // DERIVED_THIS
      p->self_slot = declare(u"%ctor", V_VAR, true);
      p->this_slot = declare(u"%this", V_LET, false);
      emit(OP_INIT_SLOT, p->this_slot);
    }
    // PARAM_SCOPE: when a parameter has an expression, the body's variables are in a scope of their own, which closures
    // made by the parameters do not see; a variable named like a parameter starts with its value.
    bool expressions = false;
    for (Node* pm : fn->k) expressions |= pm->b || has_expression(pm->a);
    f.simple = !expressions && p->rest_slot < 0 && p->args_slot < 0;
    for (Node* pm : fn->k) f.simple = f.simple && pm->a->t == N_IDENT;
    p->builtin = I.compiling_prelude;
    p->unmapped = p->rest_slot >= 0 || expressions;
    for (Node* pm : fn->k) p->unmapped = p->unmapped || pm->a->t != N_IDENT;
    f.args_escape = (fn->flags & FF_EVAL_BODY) != 0;
    eval_vars(FF_EVAL_PARAMS);
    if (!expressions) {
      eval_vars(FF_EVAL_BODY);
      if (!(fn->flags & FF_EXPR_BODY)) hoist_vars(fn->a->k);
    }

    if (p->fkind == F_CLASS_BASE) emit(OP_INIT_FIELDS);
    if (first_default >= 0) {
      std::vector<int> held;
      i = 0;
      for (Node* pm : fn->k) {
        if (pm->flags & 1) continue;
        if (pm->a->t == N_IDENT && i >= first_default) held.push_back(i);
        i++;
      }
      for (std::size_t h = held.size(); h-- > 0;) {
        emit(OP_GET_LOCAL, held[h]);
        emit(OP_INIT_SLOT, held[h]);
      }
    }
    i = 0;
    f.in_params = true;
    for (Node* pm : fn->k) {
      int slot = pm->flags & 1 ? p->rest_slot : i++;
      if (first_default >= 0 && !(pm->flags & 1) && pm->a->t == N_IDENT && slot >= first_default) {  // PARAM_TDZ: its argument is on the stack
        if (pm->b) {
          emit(OP_DUP);
          emit(OP_PUSH_UNDEF);
          emit(OP_SEQ);
          int skip = emit(OP_JMP_F);
          emit(OP_POP);
          expr(pm->b, &pm->a->s);
          patch(skip);
        }
        emit(OP_INIT_LOCAL, slot);
        continue;
      }
      if (pm->b) {
        emit(OP_GET_LOCAL, slot);
        emit(OP_PUSH_UNDEF);
        emit(OP_SEQ);
        int skip = emit(OP_JMP_F);
        expr(pm->b, pm->a->t == N_IDENT ? &pm->a->s : nullptr);
        emit(OP_INIT_LOCAL, slot);
        patch(skip);
      }
      if (pm->a->t != N_IDENT) {
        emit(OP_GET_LOCAL, slot);
        destructure(pm->a, 'v');
      }
    }
    f.in_params = false;
    if (expressions) {
      push_scope();
      f.fscope = f.scope;
      eval_vars(FF_EVAL_BODY);
      if (!(fn->flags & FF_EXPR_BODY)) hoist_vars(fn->a->k);
      for (auto& v : f.fscope->vars) {
        auto from = f.pscope->vars.find(v.first);
        if (from == f.pscope->vars.end() || from->second.kind == V_SELF) continue;
        emit(OP_GET_LOCAL, from->second.slot);
        emit(OP_INIT_LOCAL, v.second.slot);
      }
    }
    if (p->is_generator) emit(OP_GEN_START);  // the parameters are bound by the call; the body waits for next()
    if (fn->flags & FF_EXPR_BODY) {
      expr(fn->a);
      emit(OP_RETURN);
    } else {
      block_decls(fn->a->k);
      for (Node* s : fn->a->k) statement(s);
      emit(OP_RETURN_UNDEF);
    }
    finish(f);
    fs = f.parent;
    line = save_line;
    pending_labels.swap(save_labels);
    return index;
  }

  // Records the variables in scope at a call written eval(...): every one becomes a cell the eval's code can reach.
  int eval_site() {
    FuncProto::EvalSite site;
    bool in_function = false;
    Ref r;
    lookup(fs, u"arguments", r);
    std::unordered_set<std::u16string> seen;
    int level = 0;
    for (FS* f = fs; f; f = f->parent) {
      if (!f->is_script && !f->is_arrow) in_function = true;
      for (Scope* sc = f->scope; sc; sc = sc->parent, level++) {
        std::vector<std::pair<std::u16string, VarInfo>> vars(sc->vars.begin(), sc->vars.end());
        for (auto& v : vars) {
          const std::u16string& name = v.first;
          bool hidden = !name.empty() && name[0] == '%' && name != u"%this" && name != u"%ctor" && name.compare(0, 5, u"%with") != 0 && !is_evars(name);
          if (name.empty() || hidden || !seen.insert(name).second || !lookup(fs, name, r)) continue;
          if (r.k == Ref::LOCAL) fs->captured[r.idx] = 1;
          site.names.push_back(konst(name));
          site.where.push_back(UpvalDesc{r.k == Ref::LOCAL, r.idx});
          site.kinds.push_back(r.kind);
          site.levels.push_back(level);
          // 1: a variable of the function the call is in, 2: a lexical one, which a `var` of the eval may not repeat
          int own = 0;
          if (f == fs && v.second.kind != V_SELF) own = v.second.kind == V_VAR || v.second.param ? 1 : 2;
          if (fs->is_eval && !fs->p->strict && f == fs->parent && fs->own.count(name)) own = 1;
          site.own.push_back(static_cast<std::uint8_t>(own));
        }
        if (!sc->with_var.empty()) site.withs.push_back({level, konst(sc->with_var)});
        if (f == fs && site.evars < 0 && is_evars(sc->with_var)) site.evars = konst(sc->with_var);
      }
    }
    if (site.evars < 0 && !fs->evars.empty()) site.evars = konst(fs->evars);
    FS* root = fs;
    while (root->parent) root = root->parent;
    site.global_code = fs->is_script || (fs->is_eval && fs->is_script);
    site.in_function = in_function || root->in_function;
    if (fs->in_params) {
      for (auto& name : fs->params) site.param_names.push_back(konst(name));
      if (!fs->is_arrow) site.param_names.push_back(konst(u"arguments"));
    }
    site.super_call = in_derived();
    for (FS* f = fs; f; f = f->parent) {
      if (f->is_arrow && f->parent) continue;
      site.super_prop = f->is_arrow ? f->super_prop : !f->is_script && f->p->fkind != F_NORMAL;
      site.no_arguments = f->no_arguments;
      break;
    }
    fs->p->eval_sites.push_back(site);
    return static_cast<int>(fs->p->eval_sites.size()) - 1;
  }

  // The code of a direct eval: a function nested in a made-up one whose locals are the caller's variables (NAMES), so
  // each use of one becomes an upvalue whose index into the made-up locals is the variable's place in the site.
  FuncProto* eval_code(Node* root, bool strict, FuncProto* caller, const FuncProto::EvalSite& site) {
    FS env;
    env.p = new_proto(u"");
    env.in_function = site.in_function;
    env.is_arrow = true;  // it has no `arguments` of its own: only the caller's, when the site recorded one
    fs = &env;
    env.derived = site.super_call;
    env.super_prop = site.super_prop;
    env.no_arguments = site.no_arguments;
    int levels = 1;
    for (int l : site.levels) levels = l >= levels ? l + 1 : levels;
    for (auto& w : site.withs) levels = w.first >= levels ? w.first + 1 : levels;
    for (int l = levels; l-- > 0;) {  // the caller's scopes, outermost first
      push_scope();
      if (!env.fscope) env.fscope = env.scope;
      for (auto& w : site.withs)
        if (w.first == l) env.scope->with_var = as_str(caller->consts[w.second])->s, dynamic = true;
      for (std::size_t i = 0; i < site.names.size(); i++)
        if (site.levels[i] == l) env.scope->vars[as_str(caller->consts[site.names[i]])->s.str()] = VarInfo{static_cast<int>(i), static_cast<VKind>(site.kinds[i])};
    }
    for (std::size_t i = 0; i < site.names.size(); i++) new_slot(&env, true);
    FS f;
    f.parent = &env;
    f.p = new_proto(u"");
    f.p->fkind = F_ARROW;  // `this`, new.target and the home object are the caller's
    f.p->strict = strict;
    f.is_arrow = true;
    f.is_eval = true;
    if (!strict)
      for (std::size_t i = 0; i < site.names.size(); i++)
        if (site.own[i] == 1) f.own.insert(as_str(caller->consts[site.names[i]])->s.str());
    if (!strict && !site.global_code && site.evars >= 0) f.evars = as_str(caller->consts[site.evars])->s;
    f.is_script = site.global_code && !strict;  // new var and function names of sloppy eval in global code are globals
    fs = &f;
    push_scope();
    f.fscope = f.scope;
    f.result_slot = new_slot(&f, true);
    if (!strict) {
      // The eval's variables go outside the scope that holds the parameters: one named like a parameter would be hidden.
      std::vector<std::u16string> declared;
      for (Node* s : root->k) {
        collect_vars(s, declared);
        if (unlabel(s)->t == N_FUNCDECL) declared.push_back(unlabel(s)->a->s);
      }
      for (auto& name : declared)
        for (std::size_t i = 0; i < site.names.size(); i++)
          if (site.own[i] == 2 && as_str(caller->consts[site.names[i]])->s == name) fail("Identifier '" + utf16_to_utf8(name) + "' has already been declared", root->line);
      for (auto& name : declared)
        for (int pn : site.param_names)
          if (as_str(caller->consts[pn])->s == name) fail("Identifier '" + utf16_to_utf8(name) + "' has already been declared", root->line);
    }
    hoist_vars(root->k);
    block_decls(root->k);
    for (Node* s : root->k) statement(s);
    emit(OP_GET_LOCAL, f.result_slot);
    emit(OP_RETURN);
    finish(f);
    fs = nullptr;
    return f.p;
  }

  // A module: ENV holds one slot per module-level variable (imports included); the two functions reach them as
  // upvalues, which the linker fills with the module's cells.
  bool module(Node* root, const Ast& ast, ModuleCode& out) {
    std::vector<Node*> top = root->k;
    if (root->flags & 1) {  // { const %u; try { the module's statements } ... }: the names are the module's all the same
      top = root->k[1]->a->k;
      top.insert(top.begin(), root->k[0]);
    }
    FS env;
    env.p = new_proto(u"");
    env.is_arrow = true;
    fs = &env;
    push_scope();
    env.fscope = env.scope;
    auto add = [&](const std::u16string& name, VKind kind, std::uint8_t what) {
      if (env.scope->vars.count(name)) return false;
      int slot = new_slot(&env, true);
      env.scope->vars[name] = VarInfo{slot, kind};
      out.names.push_back(name);
      out.kinds.push_back(what);
      return true;
    };
    std::vector<std::u16string> imported;
    for (auto& m : ast.imports) {
      if (!add(m.local, V_CONST, 2)) fail("Identifier '" + utf16_to_utf8(m.local) + "' has already been declared", m.line);
      imported.push_back(m.local);
    }
    std::vector<std::u16string> vars;
    for (Node* s : top) collect_vars(s, vars);
    for (Node* s : top)  // a function is a lexical declaration at a module's top level
      if (s->t == N_FUNCDECL) {
        for (auto& v : vars)
          if (v == s->a->s) fail("Identifier '" + utf16_to_utf8(v) + "' has already been declared", s->line);
        vars.push_back(s->a->s);
      }
    for (auto& name : vars) {
      for (auto& i : imported)
        if (i == name) fail("Identifier '" + utf16_to_utf8(name) + "' has already been declared", root->line);
      add(name, V_VAR, 0);
    }
    for (Node* s : top) {
      std::vector<std::u16string> names;
      if (s->t == N_VAR && s->op != 'v') {
        for (Node* d : s->k) pattern_names(d->a, names);
      } else if (s->t == N_CLASSDECL) {
        names.push_back(s->a->s);
      }
      for (auto& name : names) add(name, s->t == N_VAR && s->op == 'c' ? V_CONST : V_LET, 1);
    }
    add(u"%meta", V_VAR, 3);
    for (auto& e : ast.exports)
      if (e.request < 0 && !env.scope->vars.count(e.local)) fail("Export '" + utf16_to_utf8(e.local) + "' is not defined in module", e.line);
    if (!err.empty()) return false;

    FS init;
    init.parent = &env;
    init.p = new_proto(u"");
    init.p->strict = true;
    init.is_arrow = true;  // no `arguments` of its own
    fs = &init;
    push_scope();
    init.fscope = init.scope;
    for (Node* s : top)
      if (s->t == N_FUNCDECL) {
        line = s->line;
        emit(OP_CLOSURE, function(s->a, nullptr, false));
        init_ident(s->a->s);
      }
    emit(OP_RETURN_UNDEF);
    finish(init);

    FS f;
    f.parent = &env;
    f.p = new_proto(u"");
    f.p->strict = true;
    f.p->is_async = ast.has_tla;
    f.is_arrow = true;
    f.is_eval = true;  // its declarations are found in ENV, not made anew
    f.is_module = true;
    fs = &f;
    push_scope();
    f.fscope = f.scope;
    hoist_vars(top);
    block_decls(top, &imported);
    for (Node* s : root->k) statement(s);
    emit(OP_RETURN_UNDEF);
    finish(f);
    fs = nullptr;
    out.init = init.p;
    out.body = f.p;
    return err.empty();
  }

  // IS_EVAL: the code of an indirect eval, whose let, const and class (and var, in strict code) are its own.
  FuncProto* script(Node* root, bool strict, bool is_eval) {
    FS f;
    f.p = new_proto(u"");
    f.p->is_script = true;
    f.p->strict = strict;
    f.is_eval = is_eval;
    f.is_arrow = is_eval;  // no `arguments` of its own
    f.is_script = !(is_eval && strict);
    fs = &f;
    push_scope();
    f.fscope = f.scope;
    f.result_slot = new_slot(&f, true);
    hoist_vars(root->k);
    block_decls(root->k);
    for (Node* s : root->k) statement(s);
    emit(OP_GET_LOCAL, f.result_slot);
    emit(OP_RETURN);
    finish(f);
    fs = nullptr;
    return f.p;
  }

  // ---- statements ----

  // A statement that may end without a value (if, a loop, switch, try, with) has the value undefined then, not the value
  // of the statement before it: what eval returns.
  void empty_result() {
    if (fs->result_slot < 0) return;
    emit(OP_PUSH_UNDEF);
    emit(OP_INIT_LOCAL, fs->result_slot);
  }

  void block(Node* b) {
    push_scope();
    block_decls(b->k);
    for (Node* s : b->k) statement(s);
    pop_scope();
  }

  void close_loop(const Ctl& c) {
    if (c.close_slot < 0) return;
    if (c.async_close) async_close(c.close_slot, u"asyncClose");
    else emit(OP_ITER_CLOSE, c.close_slot);
  }
  // Calls HELPER on the iterator in SLOT and awaits what it gives, if anything.
  void async_close(int slot, const char16_t* helper) {
    emit(OP_GET_HELPER, konst(helper));
    emit(OP_PUSH_UNDEF);
    emit(OP_GET_LOCAL, slot);
    emit(OP_CALL, 1);
    emit(OP_DUP);
    emit(OP_PUSH_UNDEF);
    emit(OP_SEQ);
    int none = emit(OP_JMP_T);
    emit(OP_YIELD, 0, 2);
    patch(none);
    emit(OP_POP);
  }

  // A `finally` block whose own completion value does not count.
  void finally_block(Node* b) {
    int saved = fs->result_slot;
    if (saved >= 0) {
      fs->result_slot = new_slot(fs, false);
      empty_result();
      fs->fin_results.push_back({fs->ctl.size(), saved});
    }
    statement(b);
    if (saved >= 0) fs->fin_results.pop_back();
    fs->result_slot = saved;
  }

  // Leaves every construct above the first KEEP: `finally` blocks run, and (POPS) the values loops keep on the stack go.
  // Otherwise the value being returned is above them: a jump out of a `finally` block drops it all.
  void unwind(std::size_t keep, bool pops) {
    int held = pops ? 0 : 1;
    for (std::size_t i = fs->ctl.size(); i-- > keep;) {
      if (fs->ctl[i].k == Ctl::TRY) {
        emit(OP_TRY_POP);
        if (Node* fin = fs->ctl[i].finally) {
          std::vector<Ctl> tail(std::make_move_iterator(fs->ctl.begin() + i), std::make_move_iterator(fs->ctl.end()));
          fs->ctl.resize(i);
          if (held) push_ctl(Ctl::HOLD, held);
          finally_block(fin);
          fs->ctl.resize(i);
          for (Ctl& c : tail) fs->ctl.push_back(std::move(c));
        }
      } else {
        close_loop(fs->ctl[i]);
        if (pops)
          for (int s = 0; s < fs->ctl[i].stack_slots; s++) emit(OP_POP);
        else held += fs->ctl[i].stack_slots;
      }
    }
  }

  void jump_out(Node* n, bool is_continue) {
    int target = -1;
    for (int i = static_cast<int>(fs->ctl.size()) - 1; i >= 0; i--) {
      Ctl& c = fs->ctl[i];
      if (c.k == Ctl::TRY || c.k == Ctl::HOLD) continue;
      if (n->flags) {
        bool has = false;
        for (auto& l : c.labels) has |= l == n->s;
        if (!has) continue;
        if (is_continue && c.k != Ctl::LOOP) return fail("Illegal continue statement: '" + utf16_to_utf8(n->s) + "' does not denote an iteration statement", n->line);
      } else if (c.k == Ctl::LABEL || (is_continue && c.k != Ctl::LOOP)) {
        continue;
      }
      target = i;
      break;
    }
    if (target < 0) return fail(n->flags ? "Undefined label '" + utf16_to_utf8(n->s) + "'" : is_continue ? "Illegal continue statement" : "Illegal break statement", n->line);
    for (std::size_t i = fs->fin_results.size(), from = fs->result_slot; i-- > 0;) {  // a `finally` left by a jump gives its value
      if (static_cast<int>(fs->fin_results[i].first) <= target) break;
      emit(OP_GET_LOCAL, static_cast<int>(from));
      emit(OP_INIT_LOCAL, fs->fin_results[i].second);
      from = fs->fin_results[i].second;
    }
    unwind(target + 1, true);
    if (!is_continue) close_loop(fs->ctl[target]);
    int j = emit(OP_JMP);
    (is_continue ? fs->ctl[target].continues : fs->ctl[target].breaks).push_back(j);
  }

  void push_ctl(Ctl::K k, int stack_slots = 0) {
    Ctl c;
    c.k = k;
    c.stack_slots = stack_slots;
    c.labels.swap(pending_labels);
    fs->ctl.push_back(std::move(c));
  }
  // Ends the innermost construct: its breaks come here, its continues go to CONT.
  void pop_ctl(int cont = -1) {
    Ctl c = std::move(fs->ctl.back());
    fs->ctl.pop_back();
    patch_to(c.breaks, here());
    if (cont >= 0) patch_to(c.continues, cont);
  }

  // An expression whose value is not used. i++ and i-- on a plain local are one instruction.
  void discard(Node* e) {
    if (e->t == N_UPDATE && e->a->t == N_IDENT && !ref_needed(e->a->s)) {
      Ref r = resolve(e->a->s);
      if (r.k == Ref::LOCAL && r.kind == V_VAR) {
        emit(OP_INC_LOCAL, r.idx, e->op == '+' ? 1 : -1);
        return;
      }
    }
    expr(e);
    emit(OP_POP);
  }

  void statement(Node* n) {
    if (!err.empty()) return;
    if (I.c_stack_low()) return fail("Too much nesting", n->line);
    line = n->line;
    if (n->t != N_LABELED && n->t != N_FOR && n->t != N_FORIN && n->t != N_FOROF && n->t != N_WHILE && n->t != N_DOWHILE && n->t != N_SWITCH &&
        !pending_labels.empty()) {
      // A label on a statement that is not a loop: only `break LABEL` can use it.
      push_ctl(Ctl::LABEL);
      statement(n);
      pop_ctl();
      return;
    }
    switch (n->t) {
      case N_EMPTY:
      case N_FUNCDECL:
        if (n->op == 1) {  // ANNEX_B: the block's function becomes the value of the function-level variable
          load_plain(n->a->s);
          if (!fs->evars.empty() && !outer_var(n->a->s)) {
            load_plain(fs->evars);
            emit(OP_SWAP);
            emit(OP_SET_PROP, konst(n->a->s));
            emit(OP_POP);
            break;
          }
          Scope* here_scope = fs->scope;
          fs->scope = fs->fscope;
          store_plain(n->a->s);
          fs->scope = here_scope;
          emit(OP_POP);
        }
        break;
      case N_EXPR:
        if (fs->result_slot < 0) {
          discard(n->a);
          break;
        }
        expr(n->a);
        emit(OP_INIT_LOCAL, fs->result_slot);
        break;
      case N_VAR:
        for (Node* d : n->k) {
          line = d->line;
          if (n->op != 'v' && d->a->t == N_IDENT && d->a->s == u"let") return fail("let is disallowed as a lexically bound name", d->line);
          static const std::u16string kDefault = u"default";  // export default (anonymous): named so
          if (d->b && n->op == 'v' && d->a->t == N_IDENT && ref_needed(d->a->s)) {  // the binding is found before the value is computed
            ref_push(d->a->s);
            expr(d->b, &d->a->s);
            ref_store(d->a->s);
            emit(OP_POP);
            continue;
          }
          if (d->b) expr(d->b, d->a->t != N_IDENT ? nullptr : d->a->s == u"%default" ? &kDefault : &d->a->s);
          else if (n->op == 'v') continue;
          else if (n->op == 'c') return fail("Missing initializer in const declaration", d->line);
          else emit(OP_PUSH_UNDEF);
          destructure(d->a, n->op);
        }
        break;
      case N_CLASSDECL:
        class_(n->a, nullptr);
        init_ident(n->a->s, 'l');
        break;
      case N_BLOCK:
        if (n->flags & 1) {  // a module's top level inside the try its `using` declarations make
          for (Node* s : n->k) statement(s);
          break;
        }
        block(n);
        break;
      case N_IF: {
        expr(n->a);
        empty_result();
        int jf = emit(OP_JMP_F);
        statement(n->b);
        if (n->c) {
          int jend = emit(OP_JMP);
          patch(jf);
          statement(n->c);
          patch(jend);
        } else {
          patch(jf);
        }
        break;
      }
      case N_WHILE: {
        empty_result();
        push_ctl(Ctl::LOOP);
        int top = here();
        expr(n->a);
        int jf = emit(OP_JMP_F);
        statement(n->b);
        emit(OP_JMP, top);
        patch(jf);
        pop_ctl(top);
        break;
      }
      case N_DOWHILE: {
        empty_result();
        push_ctl(Ctl::LOOP);
        int top = here();
        statement(n->b);
        int cont = here();
        line = n->line;
        expr(n->a);
        emit(OP_JMP_T, top);
        pop_ctl(cont);
        break;
      }
      case N_FOR: {
        empty_result();
        std::vector<std::u16string> labels;
        labels.swap(pending_labels);
        push_scope();
        std::vector<int> fresh;
        if (n->a && n->a->t == N_VAR) {
          if (n->a->op != 'v') {
            std::vector<std::u16string> names;
            for (Node* d : n->a->k) pattern_names(d->a, names);
            std::vector<std::u16string> body_vars;
            collect_vars(n->d, body_vars);
            for (std::size_t x = 0; x < names.size(); x++) {
              for (std::size_t y = 0; y < x; y++)
                if (names[x] == names[y]) return fail("Identifier '" + utf16_to_utf8(names[x]) + "' has already been declared", n->line);
              for (auto& v : body_vars)
                if (v == names[x]) return fail("Identifier '" + utf16_to_utf8(v) + "' has already been declared", n->line);
            }
            for (auto& name : names) {
              int slot = declare(name, n->a->op == 'c' ? V_CONST : V_LET, false);
              emit(OP_INIT_SLOT, slot);
              if (n->a->op == 'l') fresh.push_back(slot);
            }
          }
          statement(n->a);
        } else if (n->a) {
          expr(n->a);
          emit(OP_POP);
        }
        for (int slot : fresh) emit(OP_FRESH_CELL, slot);
        pending_labels.swap(labels);
        push_ctl(Ctl::LOOP);
        int top = here();
        int jf = -1;
        if (n->b) {
          expr(n->b);
          jf = emit(OP_JMP_F);
        }
        statement(n->d);
        int cont = here();
        line = n->line;
        for (int slot : fresh) emit(OP_FRESH_CELL, slot);  // closures made in this iteration keep its bindings
        if (n->c) discard(n->c);
        emit(OP_JMP, top);
        if (jf >= 0) patch(jf);
        pop_ctl(cont);
        pop_scope();
        break;
      }
      case N_FORIN:
      case N_FOROF: {
        empty_result();
        std::vector<std::u16string> labels;
        labels.swap(pending_labels);
        bool of = n->t == N_FOROF;
        Node* head = n->a;
        if (n->flags & 1) {
          push_scope();
          std::vector<int> slots;
          if (head->t == N_VAR && head->op != 'v') {
            std::vector<std::u16string> names;
            pattern_names(head->k[0]->a, names);
            if (n->d) names.push_back(n->d->s);
            for (auto& name : names) slots.push_back(declare(name, head->op == 'c' ? V_CONST : V_LET, false));
          }
          for (int slot : slots) emit(OP_INIT_SLOT, slot);  // the iterable's expression sees them uninitialized
          expr(n->b);
          pending_labels.swap(labels);
          for_await([&] {
            for (int slot : slots) emit(OP_INIT_SLOT, slot);
            if (head->t == N_VAR) destructure(head->k[0]->a, head->op);
            else destructure(head, 0);
            statement(n->c);
          });
          pop_scope();
          break;
        }
        // `for (var x = init in obj)` is legacy syntax: the initializer runs first.
        if (head->t == N_VAR && head->k[0]->b) {
          expr(head->k[0]->b, head->k[0]->a->t == N_IDENT ? &head->k[0]->a->s : nullptr);
          destructure(head->k[0]->a, 'v');
        }
        push_scope();
        std::vector<int> slots;
        if (head->t == N_VAR && head->op != 'v') {
          std::vector<std::u16string> names, body_vars;
          pattern_names(head->k[0]->a, names);
          collect_vars(n->c, body_vars);
          for (std::size_t x = 0; x < names.size(); x++) {
            if (names[x] == u"let") return fail("let is disallowed as a lexically bound name", n->line);
            for (std::size_t y = 0; y < x; y++)
              if (names[x] == names[y]) return fail("Identifier '" + utf16_to_utf8(names[x]) + "' has already been declared", n->line);
            for (auto& v : body_vars)
              if (v == names[x]) return fail("Identifier '" + utf16_to_utf8(v) + "' has already been declared", n->line);
          }
          if (n->d) names.push_back(n->d->s);
          for (auto& name : names) slots.push_back(declare(name, head->op == 'c' ? V_CONST : V_LET, false));
        }
        for (int slot : slots) emit(OP_INIT_SLOT, slot);  // the object's expression sees them uninitialized
        expr(n->b);
        emit(of ? OP_FOR_OF_INIT : OP_FOR_IN_INIT, 0, of);
        int close_slot = -1;
        if (of) {
          close_slot = new_slot(fs, true);
          emit(OP_DUP);
          emit(OP_INIT_LOCAL, close_slot);
        }
        pending_labels.swap(labels);
        push_ctl(Ctl::LOOP, 1);
        fs->ctl.back().close_slot = close_slot;
        int top = here();
        line = n->line;
        int nx = emit(of ? OP_FOR_OF_NEXT : OP_FOR_IN_NEXT);
        // While the body runs (not next()), an exception closes the iterator: break, continue and return do it in unwind.
        int h = -1;
        if (of) {
          h = emit(OP_TRY_PUSH, 0, 1);
          Ctl guard;
          guard.k = Ctl::TRY;
          fs->ctl.push_back(guard);
        }
        for (int slot : slots) emit(OP_INIT_SLOT, slot);
        if (head->t == N_VAR) destructure(head->k[0]->a, head->op);
        else destructure(head, 0);
        statement(n->c);
        if (of) {
          fs->ctl.pop_back();
          emit(OP_TRY_POP);
        }
        emit(OP_JMP, top);
        if (of) {
          patch(h);
          emit(OP_ITER_CLOSE, close_slot, 1);
          emit(OP_THROW);
        }
        patch(nx);
        pop_ctl(top);
        emit(OP_POP);
        pop_scope();
        break;
      }
      case N_BREAK: jump_out(n, false); break;
      case N_CONTINUE: jump_out(n, true); break;
      case N_RETURN:
        if (fs->is_script || fs->is_eval) return fail("Illegal return statement", n->line);
        if (n->a) expr(n->a);
        else emit(OP_PUSH_UNDEF);
        if (n->a && fs->p->is_async && fs->p->is_generator) emit(OP_YIELD, 0, 2);  // an async generator awaits what it returns
        unwind(0, false);
        emit(OP_RETURN);
        break;
      case N_THROW:
        expr(n->a);
        emit(OP_THROW);
        break;
      case N_TRY: {
        int fin_h = -1, catch_h = -1;
        if (!(n->flags & 1)) empty_result();  // 1: made for `using` declarations
        if (n->d) {
          fin_h = emit(OP_TRY_PUSH, 0, 1);
          push_ctl(Ctl::TRY);
          fs->ctl.back().finally = n->d;
        }
        if (n->c) {
          catch_h = emit(OP_TRY_PUSH);
          push_ctl(Ctl::TRY);
        }
        statement(n->a);
        if (n->c) {
          fs->ctl.pop_back();
          emit(OP_TRY_POP);
          int jend = emit(OP_JMP);
          patch(catch_h);
          empty_result();
          push_scope();
          if (n->b) {
            std::vector<std::u16string> names;
            pattern_names(n->b, names);
            for (auto& name : names) emit(OP_INIT_SLOT, declare(name, V_LET, false));
            if (n->b->t == N_IDENT) fs->scope->vars[n->b->s].param = true;
            destructure(n->b, 'l');
          } else {
            emit(OP_POP);
          }
          std::vector<std::u16string> bound;
          if (n->b) pattern_names(n->b, bound);
          for (std::size_t x = 0; x < bound.size(); x++)
            for (std::size_t y = 0; y < x; y++)
              if (bound[x] == bound[y]) return fail("Identifier '" + utf16_to_utf8(bound[x]) + "' has already been declared", n->line);
          {
            // A catch parameter may be redeclared by `var` (Annex B, a plain name) but not lexically.
            std::vector<std::pair<std::u16string, int>> lex;
            std::vector<int> lines;
            lexical_names(n->c->k, false, lex, lines);
            for (auto& l : lex)
              for (auto& b : bound)
                if (l.first == b) return fail("Identifier '" + utf16_to_utf8(b) + "' has already been declared", n->line);
          }
          block_decls(n->c->k);
          for (Node* s : n->c->k) statement(s);
          pop_scope();
          patch(jend);
        }
        if (n->d) {
          fs->ctl.pop_back();
          emit(OP_TRY_POP);
          finally_block(n->d);
          int jend = emit(OP_JMP);
          patch(fin_h);
          push_ctl(Ctl::HOLD, 1);  // what was thrown stays below: a break or continue in the block drops it
          statement(n->d);
          fs->ctl.pop_back();
          emit(OP_THROW);
          patch(jend);
        }
        break;
      }
      case N_SWITCH: {
        empty_result();
        std::vector<std::u16string> labels;
        labels.swap(pending_labels);
        expr(n->a);
        pending_labels.swap(labels);
        push_ctl(Ctl::SWITCH, 1);
        push_scope();
        std::vector<Node*> all;
        for (Node* c : n->k)
          for (Node* s : c->k) all.push_back(s);
        block_decls(all);
        std::vector<int> jumps(n->k.size(), -1);
        int dflt = -1;
        for (std::size_t i = 0; i < n->k.size(); i++) {
          Node* c = n->k[i];
          if (!c->a) {
            dflt = static_cast<int>(i);
            continue;
          }
          line = c->line;
          emit(OP_DUP);
          expr(c->a);
          emit(OP_SEQ);
          jumps[i] = emit(OP_JMP_T);
        }
        int jdef = emit(OP_JMP);
        if (dflt < 0) fs->ctl.back().breaks.push_back(jdef);
        for (std::size_t i = 0; i < n->k.size(); i++) {
          if (static_cast<int>(i) == dflt) patch(jdef);
          else patch(jumps[i]);
          for (Node* s : n->k[i]->k) statement(s);
        }
        pop_scope();
        pop_ctl();
        emit(OP_POP);
        break;
      }
      case N_WITH: {
        empty_result();
        expr(n->a);
        emit(OP_TO_OBJECT);
        push_scope();
        std::u16string var = hidden_name(u"%with");
        dynamic = true;
        emit(OP_INIT_SLOT, declare(var, V_LET, false));
        init_ident(var);
        fs->scope->with_var = var;
        statement(n->b);
        pop_scope();
        break;
      }
      case N_LABELED:
        for (auto& l : pending_labels)
          if (l == n->s) return fail("Label '" + utf16_to_utf8(n->s) + "' has already been declared", n->line);
        for (Ctl& c : fs->ctl)
          for (auto& l : c.labels)
            if (l == n->s) return fail("Label '" + utf16_to_utf8(n->s) + "' has already been declared", n->line);
        pending_labels.push_back(n->s);
        statement(n->a);
        pending_labels.clear();
        break;
      default: fail("internal: unexpected statement node", n->line);
    }
  }

  // The loop of `for await`: the iterable is on the stack; BODY runs with each value on top of the stack and must take it.
  template <class F>
  void for_await(F body) {
    int at = line;
    emit(OP_GET_HELPER, konst(u"asyncIter"));
    emit(OP_SWAP);
    emit(OP_PUSH_UNDEF);
    emit(OP_SWAP);
    emit(OP_CALL, 1);
    int slot = new_slot(fs, true);
    emit(OP_DUP);
    emit(OP_INIT_LOCAL, slot);
    push_ctl(Ctl::LOOP, 1);
    fs->ctl.back().close_slot = slot;
    fs->ctl.back().async_close = true;
    int top = here();
    line = at;
    emit(OP_DUP);
    emit(OP_GET_METHOD, konst(u"next"));
    emit(OP_CALL, 0);
    emit(OP_YIELD, 0, 2);
    emit(OP_CHECK_ITER_RESULT);
    emit(OP_DUP);
    emit(OP_GET_PROP, konst(u"done"));
    int done = emit(OP_JMP_T);
    emit(OP_GET_PROP, konst(u"value"));
    int h = emit(OP_TRY_PUSH, 0, 1);  // as in for-of: an exception of the body closes the iterator, one of next() does not
    Ctl guard;
    guard.k = Ctl::TRY;
    fs->ctl.push_back(guard);
    body();
    fs->ctl.pop_back();
    emit(OP_TRY_POP);
    emit(OP_JMP, top);
    patch(h);
    emit(OP_IS_THROW);
    int ret = emit(OP_JMP_F);
    async_close(slot, u"asyncCloseQuiet");
    emit(OP_THROW);
    patch(ret);  // a generator's return() passing by
    async_close(slot, u"asyncClose");
    emit(OP_THROW);
    patch(done);
    emit(OP_POP);
    pop_ctl(top);
    emit(OP_POP);
  }

  // ---- patterns ----

  // Assigns the top of the stack (popped) to TARGET: a declaration's binding (KIND 'v', 'l', 'c') or an assignment's
  // target (0), either of which may be a pattern.
  // Evaluates the base and key of o.p, o[k], super.p or super[k], for a later destructure(READY); gives the values pushed.
  int target_base(Node* t) {
    int depth = 0;
    if (t->a->t == N_SUPER) super_base();
    else expr(t->a);
    depth++;
    if (t->t == N_INDEX) expr(t->b), depth++;
    return depth;
  }
  // READY: an assignment's member target was evaluated before its value was: [base (, key), value].
  void destructure(Node* t, int kind, bool ready = false) {
    if (!err.empty()) return;
    bool super = (t->t == N_MEMBER || t->t == N_INDEX) && t->a->t == N_SUPER;
    if (super && !kind && !ready) {
      super_base();
      if (t->t == N_INDEX) {
        expr(t->b);
        emit(OP_ROT3);  // [value, base, key] -> [base, key, value]
        emit(OP_ROT3);
      } else {
        emit(OP_SWAP);
      }
      ready = true;
    }
    if (ready && t->t != N_ASSIGN) {
      if (super) super_write(t);
      else if (t->t == N_MEMBER) emit(OP_SET_PROP, konst(t->s));
      else emit(set_op(t));
      emit(OP_POP);
      return;
    }
    switch (t->t) {
      case N_IDENT:
        if (kind) {
          init_ident(t->s, kind);
        } else {
          store_ident(t->s);
          emit(OP_POP);
        }
        break;
      case N_MEMBER:
        if (kind) return fail("Invalid destructuring target", t->line);
        expr(t->a);
        emit(OP_SWAP);
        emit(OP_SET_PROP, konst(t->s));
        emit(OP_POP);
        break;
      case N_INDEX:
        if (kind) return fail("Invalid destructuring target", t->line);
        expr(t->a);
        expr(t->b);
        emit(OP_ROT3);
        emit(OP_ROT3);
        emit(set_op(t));
        emit(OP_POP);
        break;
      case N_ASSIGN: {  // target = default
        if (t->op != 0) return fail("Invalid destructuring target", t->line);
        emit(OP_DUP);
        emit(OP_PUSH_UNDEF);
        emit(OP_SEQ);
        int skip = emit(OP_JMP_F);
        emit(OP_POP);
        expr(t->b, t->a->t == N_IDENT ? &t->a->s : nullptr);
        patch(skip);
        destructure(t->a, kind, ready);
        break;
      }
      case N_OBJECT: {
        emit(OP_CHECK_OBJ);
        std::vector<std::pair<Node*, int>> named;  // and the slot that keeps a computed name for the rest property
        bool rest = !t->k.empty() && t->k.back()->op == PK_SPREAD;
        for (Node* pr : t->k) {
          line = pr->line;
          if (pr->op == PK_SPREAD) {
            emit(OP_DUP);
            for (auto& q : named) {
              if (q.second >= 0) emit(OP_GET_LOCAL, q.second);
              else push_str(q.first->a->s);
            }
            emit(OP_NEW_ARRAY, static_cast<int>(named.size()));
            emit(OP_OBJ_REST);
            destructure(pr->b, kind);
            continue;
          }
          if (pr->op != PK_INIT) return fail("Invalid destructuring target", pr->line);
          bool computed = pr->flags & PF_COMPUTED;
          named.push_back({pr, computed && rest ? new_slot(fs, false) : -1});
          Node* target = pr->b->t == N_ASSIGN && pr->b->op == 0 ? pr->b->a : pr->b;
          // o.p and o[k] are evaluated before the property is read
          bool first = !kind && (target->t == N_MEMBER || target->t == N_INDEX);
          if (!first) emit(OP_DUP);
          if (computed) {
            expr(pr->a);
            if (rest || first) emit(OP_TO_PROPKEY);
            if (rest) {
              emit(OP_DUP);
              emit(OP_INIT_LOCAL, named.back().second);
            }
          }
          if (first) {
            int depth = target_base(target);
            emit(OP_PICK, depth + computed);
            if (computed) emit(OP_PICK, depth + 1);
          }
          if (computed) emit(OP_GET_ELEM);
          else emit(OP_GET_PROP, konst(pr->a->s));
          destructure(pr->b, kind, first);
          if (first && computed) emit(OP_POP);
        }
        emit(OP_POP);
        break;
      }
      case N_ARRAY: {
        // The iterator is stepped only as far as the pattern goes, and closed if it did not end (also when a target or a
        // default throws).
        emit(OP_ITER_OPEN);
        int h = emit(OP_TRY_PUSH, 0, 1);
        for (std::size_t at = 0; at < t->k.size(); at++) {
          Node* e = t->k[at];
          if (e && e->t == N_SPREAD && (at + 1 != t->k.size() || (e->flags & 2) || e->a->t == N_ASSIGN)) return fail(e->a->t == N_ASSIGN ? "Rest element may not have an initializer" : "Rest element must be last element", t->line);
          if (!e) {
            emit(OP_ITER_STEP);
            emit(OP_POP);
          } else {
            // o.p and o[k] are evaluated before the iterator is stepped
            Node* target = e->t == N_SPREAD || (e->t == N_ASSIGN && e->op == 0) ? e->a : e;
            bool first = !kind && (target->t == N_MEMBER || target->t == N_INDEX);
            emit(e->t == N_SPREAD ? OP_ITER_REST : OP_ITER_STEP, first ? target_base(target) : 0);
            destructure(e->t == N_SPREAD ? e->a : e, kind, first);
          }
        }
        emit(OP_TRY_POP);
        emit(OP_ITER_DONE);
        int j = emit(OP_JMP);
        patch(h);
        emit(OP_SWAP);
        emit(OP_ITER_DONE, 0, 1);
        emit(OP_THROW);
        patch(j);
        break;
      }
      case N_SEQ:  // Annex B: for (f() of x) calls f, then throws
        if (!(t->flags & 2)) return fail("Invalid destructuring target", t->line);
        expr(t);
        emit(OP_POP);
        emit(OP_POP);
        break;
      default: fail("Invalid destructuring target", t->line);
    }
  }

  // ---- expressions ----

  static Op get_op(Node* index) { return index->flags & 2 ? OP_GET_PRIVATE : OP_GET_ELEM; }
  static Op set_op(Node* index) { return index->flags & 2 ? OP_SET_PRIVATE : OP_SET_ELEM; }

  static Op binary_op(int op) {
    switch (op) {
      case O_ADD: return OP_ADD;
      case O_SUB: return OP_SUB;
      case O_MUL: return OP_MUL;
      case O_DIV: return OP_DIV;
      case O_MOD: return OP_MOD;
      case O_POW: return OP_POW;
      case O_BAND: return OP_BAND;
      case O_BOR: return OP_BOR;
      case O_BXOR: return OP_BXOR;
      case O_SHL: return OP_SHL;
      case O_SHR: return OP_SHR;
      case O_USHR: return OP_USHR;
      case O_EQ: return OP_EQ;
      case O_NE: return OP_NE;
      case O_SEQ: return OP_SEQ;
      case O_SNE: return OP_SNE;
      case O_LT: return OP_LT;
      case O_LE: return OP_LE;
      case O_GT: return OP_GT;
      case O_GE: return OP_GE;
      case O_IN: return OP_IN;
      default: return OP_INSTANCEOF;
    }
  }

  // A function or class without a name: it takes the name of what it is the value of.
  static bool anonymous(const Node* n) { return (n->t == N_FUNC || n->t == N_CLASS) && n->s.empty(); }

  // Pushes the arguments; true when they are one array (a spread among them).
  bool arguments(const std::vector<Node*>& args) {
    bool spread = false;
    for (Node* a : args) spread |= a->t == N_SPREAD;
    if (!spread) {
      for (Node* a : args) expr(a);
      return false;
    }
    emit(OP_NEW_ARRAY, 0);
    for (Node* a : args) {
      if (a->t == N_SPREAD) {
        expr(a->a);
        emit(OP_ARRAY_SPREAD, a->flags & 1);  // 1: a default constructor's own rest array, copied
      } else {
        expr(a);
        emit(OP_ARRAY_PUSH);
      }
    }
    return true;
  }

  void opt_jump(int mode) {
    if (fs->opt_jumps.empty()) return fail("internal: optional link outside a chain");
    fs->opt_jumps.back().push_back(emit(OP_OPT_JMP, 0, mode));
  }

  // What a call's "is not a function" error names.
  int callee_text(Node* c) {
    std::u16string s;
    if (c->t == N_IDENT) s = c->s;
    else if (c->t == N_MEMBER && c->a->t == N_IDENT) s = c->a->s + u"." + c->s;
    else if (c->t == N_MEMBER && c->a->t == N_THIS) s = u"this." + c->s;
    else if (c->t == N_MEMBER) s = u"(intermediate value)." + c->s;
    else return 0;
    return konst(s) + 1;
  }

  // A function the compiler makes up (a class's field initializers, a static block): BODY emits its code.
  template <class F>
  int synth(const std::u16string& name, F body) {
    FS f;
    f.parent = fs;
    f.p = new_proto(name);
    fs->p->protos.push_back(f.p);
    int index = static_cast<int>(fs->p->protos.size()) - 1;
    f.p->fkind = F_METHOD;
    f.p->strict = true;
    int save_line = line;
    std::vector<std::u16string> save_labels;
    save_labels.swap(pending_labels);
    fs = &f;
    f.no_arguments = true;
    push_scope();
    f.fscope = f.scope;
    body();
    finish(f);
    fs = f.parent;
    line = save_line;
    pending_labels.swap(save_labels);
    return index;
  }

  // Leaves the constructor on the stack. The class has a scope of its own: its name, one variable per private name
  // (holding the name's symbol, made anew each time the class is evaluated), and what the field initializers need later
  // (computed keys, the private methods).
  void class_(Node* c, const std::u16string* hint) {
    push_scope();
    std::u16string name = !c->s.empty() ? c->s : hint ? *hint : std::u16string();
    int self = c->s.empty() ? -1 : declare(c->s, V_CONST, false);
    if (self >= 0) emit(OP_INIT_SLOT, self);
    std::vector<std::u16string> privates;
    for (Node* m : c->k)
      if (m->flags & PF_PRIVATE) {
        bool seen = false;
        for (auto& p : privates) seen |= p == m->a->s;
        if (!seen) privates.push_back(m->a->s);
      }
    if (c->a) expr(c->a);  // the heritage does not see the class's private names: compiled before they are declared
    for (auto& p : privates) {
      int slot = declare(p, V_CONST, false);
      emit(OP_INIT_SLOT, slot);
      emit(OP_NEW_PRIVATE, konst(p));
      emit(OP_INIT_LOCAL, slot);
    }
    emit(OP_CLOSURE, function(c->b, &name, false));
    emit(OP_MAKE_CLASS, c->a ? 1 : 0);
    struct Later {
      Node* m;
      std::u16string var;  // the class-scope variable with the computed key or the private method
    };
    std::vector<Later> instance, statics;  // statics run last, in order: every name is computed before any of them
    int hidden = 0;
    auto hide = [&]() {
      std::u16string var = u"%" + utf8_to_utf16(std::to_string(hidden++));
      emit(OP_INIT_SLOT, declare(var, V_LET, false));
      return var;
    };
    for (Node* m : c->k) {
      line = m->line;
      bool computed = m->flags & PF_COMPUTED, priv = m->flags & PF_PRIVATE, is_static = m->flags & PF_STATIC;
      const std::u16string* fname = computed || !m->a ? nullptr : &m->a->s;
      if (m->op == PK_STATIC_BLOCK) {
        statics.push_back({m, u""});
      } else if (m->op == PK_FIELD) {
        Later l{m, u""};
        if (computed) {
          l.var = hide();
          expr(m->a);
          emit(OP_TO_PROPKEY);
          init_ident(l.var);
        }
        (is_static ? statics : instance).push_back(l);
      } else if (priv) {
        int kind = m->op == PK_GET ? 2 : m->op == PK_SET ? 3 : 1;
        if (is_static) {
          emit(OP_DUP2);
          emit(OP_POP);
          load_ident(m->a->s);
          emit(OP_CLOSURE, function(m->b, fname, false));
          emit(OP_DEFINE_PRIVATE, kind, 1);
        } else {
          Later l{m, hide()};
          emit(OP_DUP);
          emit(OP_CLOSURE, function(m->b, fname, false));
          emit(OP_SET_HOME);
          init_ident(l.var);
          instance.push_back(l);
        }
      } else {
        if (computed) expr(m->a);
        else push_str(m->a->s);
        emit(OP_CLOSURE, function(m->b, fname, false));
        emit(OP_DEFINE_MEMBER, m->op == PK_GET ? 1 : m->op == PK_SET ? 2 : 0, 2 | (is_static ? 4 : 0));
      }
    }
    if (!instance.empty()) {
      emit(OP_CLOSURE, synth(u"", [&] {
        for (int pass = 0; pass < 2; pass++)  // the private methods first, then the fields in order
          for (Later& l : instance) {
            Node* m = l.m;
            bool field = m->op == PK_FIELD;
            if (field != (pass == 1)) continue;
            line = m->line;
            emit(OP_PUSH_THIS);
            if (!field) {
              load_ident(m->a->s);
              load_ident(l.var);
              emit(OP_DEFINE_PRIVATE, m->op == PK_GET ? 2 : m->op == PK_SET ? 3 : 1);
              continue;
            }
            if (m->flags & PF_PRIVATE) load_ident(m->a->s);
            else if (m->flags & PF_COMPUTED) load_ident(l.var);
            else push_str(m->a->s);
            if (m->b) expr(m->b, m->flags & PF_COMPUTED ? nullptr : &m->a->s);
            else emit(OP_PUSH_UNDEF);
            if (m->flags & PF_PRIVATE) {
              emit(OP_DEFINE_PRIVATE, 0);
            } else {
              emit(OP_INIT_ELEM, 0, m->b && anonymous(m->b));
              emit(OP_POP);
            }
          }
        emit(OP_RETURN_UNDEF);
      }));
      emit(OP_SET_FIELDS);
    }
    if (self >= 0) {
      emit(OP_SWAP);
      emit(OP_DUP);
      emit(OP_INIT_LOCAL, self);
      emit(OP_SWAP);
    }
    for (Later& l : statics) {
      Node* m = l.m;
      line = m->line;
      if (m->op == PK_STATIC_BLOCK) {
        emit(OP_CLOSURE, synth(u"", [&] {
          hoist_vars(m->b->k);
          block_decls(m->b->k);
          for (Node* st : m->b->k) statement(st);
          emit(OP_RETURN_UNDEF);
        }));
        emit(OP_STATIC_BLOCK);
        continue;
      }
      bool computed = m->flags & PF_COMPUTED, priv = m->flags & PF_PRIVATE;
      if (priv) load_ident(m->a->s);
      else if (computed) load_ident(l.var);
      else push_str(m->a->s);
      emit(OP_CLOSURE, synth(u"", [&] {
        if (m->b) expr(m->b, computed ? nullptr : &m->a->s);
        else emit(OP_PUSH_UNDEF);
        emit(OP_RETURN);
      }));
      emit(OP_STATIC_FIELD, priv ? 1 : 0);
    }
    emit(OP_POP);
    pop_scope();
  }

  const std::u16string* label = nullptr;  // o.LABEL = the expression about to be compiled: what a stack trace calls a function

  // MAPPED_ARGS: marks a use of `arguments` that only reads it.
  enum { ARGS_READ = 64 };
  static void args_read(Node* n) {
    if (n->t == N_IDENT && n->s == u"arguments") n->flags |= ARGS_READ;
  }

  void expr(Node* n, const std::u16string* hint = nullptr) {
    if (!err.empty()) return;
    const std::u16string* called = label;
    label = nullptr;
    if (I.c_stack_low()) return fail("Too much nesting", n->line);
    line = n->line;
    switch (n->t) {
      case N_NUM:
        if (n->flags & 1) {  // a BigInt literal
          Value big;
          if (!I.bigint_from_text(n->s, big)) return fail("Invalid BigInt literal", n->line);
          fs->p->consts.push_back(big);
          emit(OP_PUSH_CONST, static_cast<int>(fs->p->consts.size()) - 1);
          break;
        }
        push_num(n->num);
        break;
      case N_STR: push_str(n->s); break;
      case N_TEMPLATE:
      {
        int parts = 0;  // on the stack: joined in groups, so that a long template does not need a deep one
        auto part = [&] {
          if (++parts == 16) emit(OP_CONCAT, parts), parts = 1;
        };
        if (!n->strs[0].empty() || n->k.empty()) push_str(n->strs[0]), part();
        for (std::size_t i = 0; i < n->k.size(); i++) {
          expr(n->k[i]);
          emit(OP_TOSTR);
          part();
          if (!n->strs[i + 1].empty()) push_str(n->strs[i + 1]), part();
        }
        if (parts > 1) emit(OP_CONCAT, parts);
        break;
      }
      case N_IDENT:
        if (n->s == u"arguments" && !(n->flags & ARGS_READ))
          for (FS* f = fs; f; f = f->parent)
            if (!f->is_arrow) {
              f->args_escape = true;
              break;
            }
        load_ident(n->s);
        break;
      case N_THIS: load_this(); break;
      case N_NULL: emit(OP_PUSH_NULL); break;
      case N_TRUE: emit(OP_PUSH_TRUE); break;
      case N_FALSE: emit(OP_PUSH_FALSE); break;
      case N_REGEX: {
        std::string why;
        RegexProg* probe = regex_compile(n->s, n->strs[0], why);  // an invalid literal is an early error
        if (!probe) return fail(why, n->line);
        regex_free(probe);
        emit(OP_NEW_REGEX, konst(n->s), konst(n->strs[0]));
        break;
      }
      case N_SUPER: fail("'super' keyword unexpected here", n->line); break;
      case N_ARRAY: {
        bool plain = true;
        for (Node* e : n->k) plain &= e && e->t != N_SPREAD;
        if (plain && n->k.size() < 1000) {
          for (Node* e : n->k) expr(e);
          emit(OP_NEW_ARRAY, static_cast<int>(n->k.size()));
          break;
        }
        emit(OP_NEW_ARRAY, 0);
        for (Node* e : n->k) {
          if (!e) {
            emit(OP_ARRAY_HOLE);
          } else if (e->t == N_SPREAD) {
            expr(e->a);
            emit(OP_ARRAY_SPREAD);
          } else {
            expr(e);
            emit(OP_ARRAY_PUSH);
          }
        }
        break;
      }
      case N_OBJECT: {
        int protos = 0;
        emit(OP_NEW_OBJECT, static_cast<int>(n->k.size()));
        for (Node* pr : n->k) {
          line = pr->line;
          bool computed = pr->flags & PF_COMPUTED;
          if (pr->op == PK_SPREAD) {
            expr(pr->b);
            emit(OP_OBJ_SPREAD);
          } else if (pr->op == PK_INIT) {
            if (computed) {
              expr(pr->a);
              if (pr->a->t != N_STR && pr->a->t != N_NUM) emit(OP_TO_PROPKEY);
              expr(pr->b);
              emit(OP_INIT_ELEM, 0, anonymous(pr->b));
            } else if (pr->a->s == u"__proto__" && !(pr->flags & PF_SHORTHAND)) {
              if (protos++) return fail("Duplicate __proto__ fields are not allowed in object literals", pr->line);
              expr(pr->b);
              emit(OP_SET_PROTO);
            } else {
              if (pr->b->t == N_ASSIGN && (pr->flags & PF_SHORTHAND)) return fail("Invalid shorthand property initializer", pr->line);
              expr(pr->b, &pr->a->s);
              emit(OP_INIT_PROP, konst(pr->a->s));
            }
          } else {
            if (computed) expr(pr->a);
            else push_str(pr->a->s);
            emit(OP_CLOSURE, function(pr->b, computed ? nullptr : &pr->a->s, false));
            emit(OP_DEFINE_MEMBER, pr->op == PK_GET ? 1 : pr->op == PK_SET ? 2 : 0, 1 | 2);
          }
        }
        break;
      }
      case N_FUNC: {
        int index = function(n, hint, true);
        if (called && n->s.empty()) fs->p->protos[index]->label = I.intern(*called);
        emit(OP_CLOSURE, index);
        break;
      }
      case N_CLASS: class_(n, hint); break;
      case N_UNARY:
        switch (n->op) {
          case O_TYPEOF:
            if (n->a->t == N_IDENT && resolve(n->a->s).k == Ref::GLOBAL) {
              const std::u16string& name = n->a->s;
              std::vector<int> ends = with_chain(name, [&](const std::u16string& w) {
                load_plain(w);
                still_there(w, name);
                emit(OP_GET_PROP, konst(name));
                emit(OP_TYPEOF);
              });
              emit(OP_TYPEOF_GLOBAL, konst(name));
              patch_to(ends, here());
            } else {
              expr(n->a);
              emit(OP_TYPEOF);
            }
            break;
          case O_VOID:
            expr(n->a);
            emit(OP_POP);
            emit(OP_PUSH_UNDEF);
            break;
          case O_DELETE: {
            Node* t = n->a->t == N_OPTCHAIN ? n->a->a : n->a;
            if (t != n->a && (t->t == N_MEMBER || t->t == N_INDEX) && t->a->t != N_SUPER) {  // delete a?.b: true when a is null
              fs->opt_jumps.emplace_back();
              expr(t->a);
              if (t->flags & 1) opt_jump(0);
              if (t->t == N_INDEX) expr(t->b);
              if (t->t == N_INDEX) emit(OP_DELETE_ELEM);
              else emit(OP_DELETE_PROP, konst(t->s));
              int done = emit(OP_JMP);
              std::vector<int> js = std::move(fs->opt_jumps.back());
              fs->opt_jumps.pop_back();
              patch_to(js, here());
              emit(OP_POP);
              emit(OP_PUSH_TRUE);
              patch(done);
            } else if (t->t == N_MEMBER && t->a->t != N_SUPER) {
              expr(t->a);
              emit(OP_DELETE_PROP, konst(t->s));
            } else if ((t->t == N_MEMBER || t->t == N_INDEX) && t->a->t == N_SUPER) {
              load_this();
              emit(OP_POP);
              if (t->t == N_INDEX) {
                expr(t->b);
                emit(OP_POP);
              }
              emit(OP_THROW_CONST, 0, 2);
              emit(OP_PUSH_TRUE);  // not reached
            } else if (t->t == N_INDEX) {
              expr(t->a);
              expr(t->b);
              emit(OP_DELETE_ELEM);
            } else if (t->t == N_IDENT) {
              const std::u16string& name = t->s;
              std::vector<int> ends = with_chain(name, [&](const std::u16string& w) {
                load_plain(w);
                emit(OP_DELETE_PROP, konst(name));
              });
              if (resolve(name).k == Ref::GLOBAL) emit(OP_DELETE_GLOBAL, konst(name));
              else emit(OP_PUSH_FALSE);
              patch_to(ends, here());
            } else {
              expr(n->a);
              emit(OP_POP);
              emit(OP_PUSH_TRUE);
            }
            break;
          }
          case O_NEG:
            if (n->a->t == N_NUM && !(n->a->flags & 1)) {
              push_num(-n->a->num);
            } else {
              expr(n->a);
              emit(OP_NEG);
            }
            break;
          default:
            expr(n->a);
            emit(n->op == O_NOT ? OP_NOT : n->op == O_PLUS ? OP_PLUS : OP_BNOT);
        }
        break;
      case N_UPDATE: {
        Op step = n->op == '+' ? OP_INC : OP_DEC;
        bool prefix = n->flags & 1;
        Node* t = n->a;
        if (t->t == N_IDENT && ref_needed(t->s)) {
          ref_push(t->s);
          ref_load(t->s);
          if (prefix) {
            emit(step);
            ref_store(t->s);
          } else {
            emit(OP_TONUM);
            emit(OP_DUP2);
            emit(step);
            ref_store(t->s);
            emit(OP_POP);
            emit(OP_SWAP);
            emit(OP_POP);
          }
        } else if (t->t == N_IDENT) {
          load_ident(t->s);
          if (prefix) {
            emit(step);
            store_ident(t->s);
          } else {
            emit(OP_TONUM);
            emit(OP_DUP);
            emit(step);
            store_ident(t->s);
            emit(OP_POP);
          }
        } else if (t->a->t == N_SUPER) {
          super_read(t);
          if (!prefix) {
            emit(OP_TONUM);
            emit(OP_DUP);
            emit(t->t == N_INDEX ? OP_ROT4 : OP_ROT3);
          }
          emit(step);
          super_write(t);
          if (!prefix) emit(OP_POP);
        } else if (t->t == N_MEMBER) {
          expr(t->a);
          emit(OP_DUP);
          emit(OP_GET_PROP, konst(t->s));
          if (prefix) {
            emit(step);
            emit(OP_SET_PROP, konst(t->s));
          } else {
            emit(OP_TONUM);
            emit(OP_DUP);
            emit(OP_ROT3);
            emit(step);
            emit(OP_SET_PROP, konst(t->s));
            emit(OP_POP);
          }
        } else {
          expr(t->a);
          expr(t->b);
          emit(OP_TO_KEY);  // o[k] op= v and o[k]++ convert k to a property key once
          emit(OP_DUP2);
          emit(get_op(t));
          if (prefix) {
            emit(step);
            emit(set_op(t));
          } else {
            emit(OP_TONUM);
            emit(OP_DUP);
            emit(OP_ROT4);
            emit(step);
            emit(set_op(t));
            emit(OP_POP);
          }
        }
        break;
      }
      case N_BINARY:
      case N_LOGICAL: {
        // a + b + c + ... leans to the left as deep as it is long (a concatenation over many lines, a long && of
        // conditions): its operators are compiled from the innermost out in a loop, not by a recursion each.
        std::vector<Node*> chain;
        Node* inner = n;
        for (; inner->a->t == n->t; inner = inner->a) chain.push_back(inner);
        chain.push_back(inner);
        expr(inner->a);
        for (std::size_t i = chain.size(); i-- > 0 && err.empty();) {
          Node* m = chain[i];
          if (m->t == N_LOGICAL) {
            int j = emit(m->op == '&' ? OP_JMP_F_KEEP : m->op == '|' ? OP_JMP_T_KEEP : OP_JMP_NN_KEEP);
            expr(m->b);
            patch(j);
            continue;
          }
          expr(m->b);
          line = m->line;
          if (m->op == O_IN && m->a->t == N_IDENT && m->a->s[0] == '#') emit(OP_HAS_PRIVATE);
          else emit(binary_op(m->op));
        }
        break;
      }
      case N_ASSIGN: assignment(n); break;
      case N_COND: {
        expr(n->a);
        int jf = emit(OP_JMP_F);
        expr(n->b, hint);
        int jend = emit(OP_JMP);
        patch(jf);
        expr(n->c, hint);
        patch(jend);
        break;
      }
      case N_CALL: {
        Node* c = n->a;
        int text = callee_text(c);
        if (c->t == N_MEMBER && c->s == u"apply" && n->k.size() == 2) args_read(n->k[1]);
        if (c->t == N_MEMBER && c->s == u"call" && c->a->t == N_MEMBER && !n->k.empty())
          for (const char16_t* reads : {u"slice", u"map", u"forEach", u"join", u"concat", u"indexOf"})
            if (c->a->s == reads) args_read(n->k[0]);
        if (c->t == N_SUPER) {
          if (!in_derived()) return fail("'super' keyword unexpected here", n->line);
          bool inside = fs->p->fkind != F_CLASS_DERIVED;  // in an arrow function or eval of the constructor
          if (inside) load_plain(u"%ctor");
          emit(OP_SUPER_PARENT, 0, inside);
          bool spread = arguments(n->k);
          line = n->line;
          emit(spread ? OP_SUPER_CALL_SPREAD : OP_SUPER_CALL, static_cast<int>(n->k.size()));
          Ref r = resolve(u"%this");
          emit(OP_INIT_THIS, r.idx, r.k == Ref::UPVAL);
          if (inside) load_plain(u"%ctor");
          emit(OP_INIT_FIELDS, 0, inside);
          break;
        }
        // In the prelude a.push(x) appends to a, an array of the prelude's own, whatever became of Array.prototype.push and
        // of the setters up the prototype chain. Its value is the array.
        if (I.compiling_prelude && c->t == N_MEMBER && c->s == u"push" && n->k.size() == 1 && n->k[0]->t != N_SPREAD) {
          expr(c->a);
          expr(n->k[0]);
          emit(OP_ARRAY_PUSH);
          break;
        }
        // a.initElem(k, x) defines an element of a. Its value is a.
        if (I.compiling_prelude && c->t == N_MEMBER && c->s == u"initElem") {
          expr(c->a);
          expr(n->k[0]);
          expr(n->k[1]);
          emit(OP_INIT_ELEM);
          break;
        }
        // DIRECT_CALL: in the built-ins written in JavaScript, f.call(t, ...) is the call of F itself (no look-up of
        // `call`, which a callback of the user's could shadow, and no second call).
        if (I.compiling_prelude && c->t == N_MEMBER && c->s == u"call" && c->a->t != N_SUPER && !(c->flags & 1) && !(n->flags & 1) && !n->k.empty()) {
          bool plain = true;
          for (Node* a : n->k) plain = plain && a->t != N_SPREAD;
          if (plain) {
            expr(c->a);
            for (Node* a : n->k) expr(a);
            line = n->line;
            emit(OP_CALL, static_cast<int>(n->k.size()) - 1, text);
            break;
          }
        }
        if (c->t == N_MEMBER && c->a->t == N_SUPER) {
          sync_this();
          emit(OP_GET_SUPER_METHOD, konst(c->s));
        } else if (c->t == N_INDEX && c->a->t == N_SUPER) {
          super_base();
          expr(c->b);
          emit(OP_GET_SUPER_ELEM);
          load_this();
        } else if (c->t == N_OPTCHAIN && (c->a->t == N_MEMBER || c->a->t == N_INDEX) && c->a->a->t != N_SUPER) {
          // (a?.b)(): called on a, or undefined called when a is null
          Node* m = c->a;
          fs->opt_jumps.emplace_back();
          expr(m->a);
          if (m->flags & 1) opt_jump(0);
          if (m->t == N_MEMBER) {
            emit(OP_GET_METHOD, konst(m->s));
          } else {
            expr(m->b);
            emit(m->flags & 2 ? OP_GET_PRIVATE_METHOD : OP_GET_METHOD_ELEM);
          }
          int found = emit(OP_JMP);
          std::vector<int> js = std::move(fs->opt_jumps.back());
          fs->opt_jumps.pop_back();
          patch_to(js, here());
          emit(OP_PUSH_UNDEF);
          patch(found);
        } else if (c->t == N_MEMBER) {
          expr(c->a);
          if (c->flags & 1) opt_jump(0);
          line = c->line;
          emit(OP_GET_METHOD, konst(c->s));
        } else if (c->t == N_INDEX && c->a->t != N_SUPER) {
          expr(c->a);
          if (c->flags & 1) opt_jump(0);
          expr(c->b);
          emit(c->flags & 2 ? OP_GET_PRIVATE_METHOD : OP_GET_METHOD_ELEM);
        } else if (c->t == N_IDENT) {
          const std::u16string& name = c->s;  // a function found in a with object is called on that object
          std::vector<int> ends = with_chain(name, [&](const std::u16string& w) {
            load_plain(w);
            if (is_evars(w)) {
              emit(OP_GET_PROP, konst(name));
              emit(OP_PUSH_UNDEF);
            } else {
              still_there(w, name);
              emit(OP_GET_METHOD, konst(name));
            }
          });
          load_plain(name);
          emit(OP_PUSH_UNDEF);
          patch_to(ends, here());
        } else {
          expr(c);
          emit(OP_PUSH_UNDEF);
        }
        if (n->flags & 1) opt_jump(1);
        bool spread = arguments(n->k);
        line = n->line;
        if (c->t == N_IDENT && c->s == u"eval" && !(n->flags & 1)) {
          emit(OP_DIRECT_EVAL, spread ? -1 : static_cast<int>(n->k.size()), eval_site());
          break;
        }
        emit(spread ? OP_CALL_SPREAD : OP_CALL, static_cast<int>(n->k.size()), text);
        break;
      }
      case N_NEW: {
        expr(n->a);
        emit(OP_PUSH_UNDEF);
        bool spread = arguments(n->k);
        line = n->line;
        emit(spread ? OP_NEW_SPREAD : OP_NEW, static_cast<int>(n->k.size()), callee_text(n->a));
        break;
      }
      case N_MEMBER:
        if (n->a->t == N_SUPER) {
          sync_this();
          emit(OP_GET_SUPER, konst(n->s));
          break;
        }
        if (n->s == u"length") args_read(n->a);
        expr(n->a);
        if (n->flags & 1) opt_jump(0);
        line = n->line;
        emit(OP_GET_PROP, konst(n->s));
        break;
      case N_INDEX:
        if (n->a->t == N_SUPER) {
          super_base();
          expr(n->b);
          emit(OP_GET_SUPER_ELEM);
          break;
        }
        args_read(n->a);
        expr(n->a);
        if (n->flags & 1) opt_jump(0);
        expr(n->b);
        line = n->line;
        emit(get_op(n));
        break;
      case N_SEQ:
        for (std::size_t i = 0; i < n->k.size(); i++) {
          expr(n->k[i]);
          if (i + 1 < n->k.size()) emit(OP_POP);
        }
        break;
      case N_OPTCHAIN: {
        fs->opt_jumps.emplace_back();
        expr(n->a);
        std::vector<int> js = std::move(fs->opt_jumps.back());
        fs->opt_jumps.pop_back();
        patch_to(js, here());
        break;
      }
      case N_NEWTARGET: emit(OP_PUSH_NEW_TARGET); break;
      case N_HELPERCALL: {
        if (n->flags & 2) {  // import(specifier): the importing file is the referrer
          emit(OP_GET_HELPER, konst(n->s));
          emit(OP_PUSH_UNDEF);
          expr(n->k[0]);
          push_str(utf8_to_utf16(referrer ? *referrer : filename ? *filename : std::string()));
          if (n->k.size() > 1) expr(n->k[1]);
          emit(OP_CALL, n->k.size() > 1 ? 3 : 2);
          break;
        }
        emit(OP_GET_HELPER, konst(n->s));
        emit(OP_PUSH_UNDEF);
        for (Node* arg : n->k) expr(arg, arg == n->k.back() ? hint : nullptr);
        emit(OP_CALL, static_cast<int>(n->k.size()));
        if (n->flags & 1) {
          emit(OP_DUP);
          int skip = emit(OP_JMP_F);
          emit(OP_YIELD, 0, 2);
          patch(skip);
        }
        break;
      }
      case N_AWAIT:
        expr(n->a);
        emit(OP_YIELD, 0, 2);
        break;
      case N_YIELD:
        if (fs->p->is_async) {
          // In an async generator the operand is awaited, then yielded; yield* walks the delegate as `for await` does.
          if (n->flags & 1) {
            // [delegate, value, mode]: what the consumer sends (next 0, throw 1, return 2) goes to the delegate, whose
            // awaited result is yielded as it is.
            expr(n->a);
            emit(OP_GET_HELPER, konst(u"asyncIter"));
            emit(OP_SWAP);
            emit(OP_PUSH_UNDEF);
            emit(OP_SWAP);
            emit(OP_CALL, 1);
            emit(OP_FOR_OF_INIT, 0, 2);
            emit(OP_PUSH_UNDEF);
            emit(OP_PUSH_INT, 0);
            int top = here();
            emit(OP_ADELEG_CALL);
            emit(OP_YIELD, 0, 2);
            int end = emit(OP_ADELEG_END);
            int h = emit(OP_TRY_PUSH, 0, 1);
            emit(OP_DUP);
            emit(OP_YIELD);
            emit(OP_TRY_POP);
            emit(OP_SWAP);
            emit(OP_POP);
            emit(OP_PUSH_INT, 0);
            emit(OP_JMP, top);
            patch(h);
            emit(OP_ADELEG_CAUGHT);
            emit(OP_JMP, top);
            patch(end);
          } else {
            if (n->a) expr(n->a);
            else emit(OP_PUSH_UNDEF);
            emit(OP_YIELD, 0, 2);
            emit(OP_YIELD, 0, 4);
          }
        } else if (n->flags & 1) {
          // yield*: each value the delegate gives is yielded as it is; what is sent in goes to the delegate's next()
          expr(n->a);
          emit(OP_FOR_OF_INIT, 0, 1);
          emit(OP_PUSH_UNDEF);
          int top = here();
          int next = emit(OP_DELEGATE);
          int y = emit(OP_YIELD, 0, 1);
          emit(OP_JMP, top);
          patch(next);
          patch(y);
        } else {
          if (n->a) expr(n->a);
          else emit(OP_PUSH_UNDEF);
          emit(OP_YIELD);
        }
        break;
      case N_TAGGED: {
        Node* c = n->a;
        if (c->t == N_MEMBER && c->a->t == N_SUPER) {
          sync_this();
          emit(OP_GET_SUPER_METHOD, konst(c->s));
        } else if (c->t == N_MEMBER) {
          expr(c->a);
          emit(OP_GET_METHOD, konst(c->s));
        } else if (c->t == N_INDEX && c->a->t != N_SUPER) {
          expr(c->a);
          expr(c->b);
          emit(c->flags & 2 ? OP_GET_PRIVATE_METHOD : OP_GET_METHOD_ELEM);
        } else {
          expr(c);
          emit(OP_PUSH_UNDEF);
        }
        // The template object is made once per site: the frozen cooked strings, with the raw ones as `raw`.
        std::size_t count = n->b->k.size() + 1;
        Array* cooked = I.new_array();
        Array* raw = I.new_array();
        for (std::size_t i = 0; i < count; i++) {
          bool bad = n->b->strs.size() > 2 * count && !n->b->strs[2 * count + i].empty();
          cooked->elems.push_back(bad ? Value() : sv(I.intern(n->b->strs[i])));
          raw->elems.push_back(sv(I.intern(n->b->strs[count + i])));
        }
        cooked->frozen = raw->frozen = true;
        cooked->extensible = raw->extensible = false;
        I.add_prop(cooked, I.intern_ascii("raw"), ov(raw), 0);
        fs->p->consts.push_back(ov(cooked));
        emit(OP_PUSH_CONST, static_cast<int>(fs->p->consts.size()) - 1);
        for (Node* e : n->b->k) expr(e);
        line = n->line;
        emit(OP_CALL, static_cast<int>(n->b->k.size()) + 1, callee_text(c));
        break;
      }
      case N_SPREAD: fail("Unexpected spread", n->line); break;
      default: fail("internal: unexpected expression node", n->line);
    }
  }

  // What super.x is looked up on: taken before the key and the value of an assignment are evaluated.
  void super_base() {
    sync_this();
    emit(OP_SUPER_BASE);
  }
  // super.x and super[k] read for an update: [] -> [base, value] or [base, key, value].
  void super_read(Node* t) {
    super_base();
    if (t->t == N_MEMBER) {
      emit(OP_GET_SUPER, konst(t->s));
      return;
    }
    expr(t->b);
    emit(OP_TO_KEY);
    emit(OP_DUP2);
    emit(OP_GET_SUPER_ELEM);
  }
  // [base, value] or [base, key, value] -> [value]
  void super_write(Node* t) {
    if (t->t == N_MEMBER) emit(OP_SET_SUPER, konst(t->s));
    else emit(OP_SET_SUPER_ELEM);
  }

  void assignment(Node* n) {
    Node* t = n->a;
    int op = n->op;
    if ((t->t == N_MEMBER || t->t == N_INDEX) && t->a->t == N_SUPER) {
      if (op == 0) {
        super_base();
        if (t->t == N_INDEX) expr(t->b);
        expr(n->b);
        super_write(t);
        return;
      }
      super_read(t);
      if (op < 256) {
        int j = emit(op == '&' ? OP_JMP_F_KEEP : op == '|' ? OP_JMP_T_KEEP : OP_JMP_NN_KEEP);
        expr(n->b);
        super_write(t);
        int jend = emit(OP_JMP);
        patch(j);
        emit(t->t == N_INDEX ? OP_ROT3 : OP_SWAP);
        emit(OP_POP);
        if (t->t == N_INDEX) emit(OP_POP);
        patch(jend);
        return;
      }
      expr(n->b);
      line = n->line;
      emit(binary_op(op));
      super_write(t);
      return;
    }
    if (op == 0) {
      switch (t->t) {
        case N_IDENT:
          if (ref_needed(t->s)) {
            ref_push(t->s);
            expr(n->b, n->flags & 1 ? nullptr : &t->s);
            ref_store(t->s);
            break;
          }
          expr(n->b, n->flags & 1 ? nullptr : &t->s);
          store_ident(t->s);
          break;
        case N_MEMBER:
          expr(t->a);
          label = &t->s;
          expr(n->b);
          label = nullptr;
          line = n->line;
          emit(OP_SET_PROP, konst(t->s));
          break;
        case N_INDEX:
          expr(t->a);
          expr(t->b);
          expr(n->b);
          line = n->line;
          emit(set_op(t));
          break;
        default:
          expr(n->b);
          emit(OP_DUP);
          destructure(t, 0);
      }
      return;
    }
    if (op < 256) {  // &&=, ||=, ??=
      Op jop = op == '&' ? OP_JMP_F_KEEP : op == '|' ? OP_JMP_T_KEEP : OP_JMP_NN_KEEP;
      if (t->t == N_IDENT && ref_needed(t->s)) {
        ref_push(t->s);
        ref_load(t->s);
        int j = emit(jop);
        expr(n->b, n->flags & 1 ? nullptr : &t->s);
        ref_store(t->s);
        int jend = emit(OP_JMP);
        patch(j);
        emit(OP_SWAP);
        emit(OP_POP);
        patch(jend);
      } else if (t->t == N_IDENT) {
        load_ident(t->s);
        int j = emit(jop);
        expr(n->b, n->flags & 1 ? nullptr : &t->s);
        store_ident(t->s);
        patch(j);
      } else if (t->t == N_MEMBER) {
        expr(t->a);
        emit(OP_DUP);
        emit(OP_GET_PROP, konst(t->s));
        int j = emit(jop);
        expr(n->b);
        emit(OP_SET_PROP, konst(t->s));
        int jend = emit(OP_JMP);
        patch(j);
        emit(OP_SWAP);
        emit(OP_POP);
        patch(jend);
      } else {
        expr(t->a);
        expr(t->b);
        emit(OP_TO_KEY);
        emit(OP_DUP2);
        emit(get_op(t));
        int j = emit(jop);
        expr(n->b);
        emit(set_op(t));
        int jend = emit(OP_JMP);
        patch(j);
        emit(OP_ROT3);
        emit(OP_POP);
        emit(OP_POP);
        patch(jend);
      }
      return;
    }
    Op bop = binary_op(op);
    if (t->t == N_IDENT && ref_needed(t->s)) {
      ref_push(t->s);
      ref_load(t->s);
      expr(n->b);
      line = n->line;
      emit(bop);
      ref_store(t->s);
    } else if (t->t == N_IDENT) {
      load_ident(t->s);
      expr(n->b);
      line = n->line;
      emit(bop);
      store_ident(t->s);
    } else if (t->t == N_MEMBER) {
      expr(t->a);
      emit(OP_DUP);
      emit(OP_GET_PROP, konst(t->s));
      expr(n->b);
      line = n->line;
      emit(bop);
      emit(OP_SET_PROP, konst(t->s));
    } else {
      expr(t->a);
      expr(t->b);
      emit(OP_TO_KEY);
      emit(OP_DUP2);
      emit(get_op(t));
      expr(n->b);
      line = n->line;
      emit(bop);
      emit(set_op(t));
    }
  }
};

}  // namespace

void op_effect(const Ins& in, int& fall, int& jump, bool& jumps, bool& terminal) { Compiler::effect(in, fall, jump, jumps, terminal); }

FuncProto* StateImpl::compile_eval(std::string_view src, FuncProto* caller, const FuncProto::EvalSite& site, bool& keep) {
  want_temporal(src);
  Ast ast;
  ParseContext where;
  where.strict = caller->strict;
  where.in_function = site.in_function;
  where.super_prop = site.super_prop;
  where.super_call = site.super_call;
  where.no_arguments = site.no_arguments;
  where.c_stack = c_stack_room();
  parse_program(src, ast, where);
  if (!ast.error.empty()) {
    throw_error("SyntaxError", "%s (<eval>:%d)", ast.error.c_str(), ast.error_line);
    return nullptr;
  }
  Compiler C(*this);
  C.filename = std::make_shared<std::string>("<eval>");
  C.referrer = caller->referrer;
  C.source = std::make_shared<std::string>(src);
  FuncProto* p = C.eval_code(ast.root, ast.strict, caller, site);
  keep = !ast.has_tagged;  // a tagged template's strings array is one per evaluation of the source
  if (!C.err.empty()) {
    throw_error("SyntaxError", "%s (<eval>:%d)", C.err.c_str(), C.err_line);
    return nullptr;
  }
  return p;
}

bool StateImpl::compile_module(std::string_view src, std::string_view filename, Ast& ast, ModuleCode& out) {
  want_temporal(src);
  ParseContext where;
  where.module = true;
  where.c_stack = c_stack_room();
  parse_program(src, ast, where);
  std::string name(filename);
  if (!ast.error.empty()) return throw_error("SyntaxError", "%s (%s:%d)", ast.error.c_str(), name.c_str(), ast.error_line);
  Compiler C(*this);
  C.filename = std::make_shared<std::string>(name);
  C.source = std::make_shared<std::string>(src);
  if (!C.module(ast.root, ast, out)) return throw_error("SyntaxError", "%s (%s:%d)", C.err.c_str(), name.c_str(), C.err_line);
  return true;
}

FuncProto* StateImpl::compile(std::string_view src, std::string_view filename, bool is_eval) {
  std::string key;  // SCRIPT_CACHE; empty: a source that is not kept
  if (src.size() <= 4096 && filename != "<prelude>") {
    key = std::to_string(realm) + (is_eval ? 'e' : 's');
    key.append(filename) += '\0';
    key.append(src);
    auto known = scripts.find(key);
    if (known != scripts.end()) return known->second;
  }
  want_temporal(src);
  Ast ast;
  ParseContext where;
  where.c_stack = c_stack_room();
  parse_program(src, ast, where);
  std::string name(filename);
  if (!ast.error.empty()) {
    throw_error("SyntaxError", "%s (%s:%d)", ast.error.c_str(), name.c_str(), ast.error_line);
    return nullptr;
  }
  Compiler C(*this);
  C.filename = std::make_shared<std::string>(name);
  if (name != "<prelude>") C.source = std::make_shared<std::string>(src);
  FuncProto* p = C.script(ast.root, ast.strict, is_eval);
  if (!C.err.empty()) {
    throw_error("SyntaxError", "%s (%s:%d)", C.err.c_str(), name.c_str(), C.err_line);
    return nullptr;
  }
  if (getenv("NFCAST_JS_DIS")) {
    std::vector<FuncProto*> todo{p};
    while (!todo.empty()) {
      FuncProto* q = todo.back();
      todo.pop_back();
      fprintf(stderr, "== %s (%d locals, stack %d)\n", q->is_script ? "<script>" : utf16_to_utf8(q->name->s).c_str(), q->nlocals, q->max_stack);
      for (std::size_t i = 0; i < q->code.size(); i++)
        fprintf(stderr, "%4d  %-16s %d %d\n", static_cast<int>(i), op_name(q->code[i].op), static_cast<int>(q->code[i].a), static_cast<int>(q->code[i].b));
      for (FuncProto* c : q->protos) todo.push_back(c);
    }
  }
  if (!key.empty() && !ast.has_tagged) {  // a tagged template's strings array is one per evaluation of the source
    if (scripts.size() >= 64) scripts.clear();
    scripts.emplace(std::move(key), p);
  }
  return p;
}

}  // namespace js
}  // namespace nfcast
