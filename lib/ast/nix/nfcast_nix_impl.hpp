// Internals of nfcast-nix, for its own files and for tools that read the tree (tools/nix: the debugger, "nix-instantiate --parse").
#pragma once
#include "nfcast_nix.hpp"

namespace nfcast::nix {

void noteScope(Expr *e, StaticEnv *s);
StaticEnv *scopeOf(Expr *e);

struct ExprWith;
struct StaticEnv : Owned {
  ExprWith *with = nullptr;
  StaticEnv *up = nullptr;
  std::vector<std::pair<Sym, uint32_t>> vars;   // sorted
  const uint32_t *find(Sym s) const;
  void sort();
};
struct Expr : Owned {
  Pos pos = 0;
  virtual void bind(StaticEnv *) {}
  virtual void eval(Env *, Value &) = 0;
  virtual Value *thunk(Env *);   // a value for later: constants and variables need no thunk
};
struct ExprConst : Expr {
  Value v;
  void eval(Env *, Value &o) override { o = v; }
  Value *thunk(Env *) override { return &v; }
};
struct ExprVar : Expr {
  Sym name = 0;
  ExprWith *fromWith = nullptr;
  uint32_t level = 0, displ = 0;
  void bind(StaticEnv *) override;
  void eval(Env *, Value &) override;
  Value *thunk(Env *) override;
};
struct ExprFrom : Expr {   // the shared source of an "inherit (e) ...": a slot in the innermost environment
  uint32_t idx = 0;
  void eval(Env *e, Value &o) override;
};
struct AttrName {
  Sym sym = 0;
  Expr *e = nullptr;
  uint32_t at = 0;   // where the attribute was in the last set
};
struct ExprSelect : Expr {
  Expr *e = nullptr, *def = nullptr;
  std::vector<AttrName> path;
  void bind(StaticEnv *) override;
  void eval(Env *, Value &) override;
};
struct ExprHasAttr : Expr {
  Expr *e = nullptr;
  std::vector<AttrName> path;
  void bind(StaticEnv *) override;
  void eval(Env *, Value &) override;
};
struct ExprAttrs : Expr {
  enum Kind { Plain, Inherited, From };
  struct Def {
    Expr *e;
    Pos pos;
    Kind kind;
    uint32_t displ = 0;
  };
  struct Dyn {
    Expr *name, *value;
    Pos pos;
  };
  bool rec = false;
  std::map<Sym, Def> attrs;
  std::vector<Dyn> dyn;
  std::vector<Expr *> froms;
  std::vector<ExprFrom *> fromVars;
  void bind(StaticEnv *) override;
  void bindDefs(StaticEnv *outer, StaticEnv *inner);
  Env *fromEnv(Env *inner);
  void eval(Env *, Value &) override;
};
struct ExprLet : Expr {
  ExprAttrs *attrs = nullptr;
  Expr *body = nullptr;
  void bind(StaticEnv *) override;
  void eval(Env *, Value &) override;
};
struct ExprList : Expr {
  std::vector<Expr *> e;
  void bind(StaticEnv *s) override { noteScope(this, s); for (auto *x : e) x->bind(s); }
  void eval(Env *, Value &) override;
};
struct Formal {
  Sym name;
  Pos pos;
  Expr *def;
};
struct ExprLambda : Expr {
  Sym arg = 0, name = 0;   // name: the attribute that holds the function, for messages
  bool hasFormals = false, ellipsis = false;
  std::vector<Formal> formals;   // sorted by symbol
  Expr *body = nullptr;
  void bind(StaticEnv *) override;
  void eval(Env *e, Value &o) override { o.set(tLambda, this, e); }
};
struct ExprCall : Expr {
  Expr *f = nullptr;
  std::vector<Expr *> args;
  void bind(StaticEnv *s) override { noteScope(this, s); f->bind(s); for (auto *x : args) x->bind(s); }
  void eval(Env *, Value &) override;
};
struct ExprWith : Expr {
  Expr *attrs = nullptr, *body = nullptr;
  uint32_t prev = 0;
  ExprWith *parent = nullptr;
  void bind(StaticEnv *) override;
  void eval(Env *, Value &) override;
};
struct ExprIf : Expr {
  Expr *c = nullptr, *t = nullptr, *f = nullptr;
  void bind(StaticEnv *s) override { noteScope(this, s); c->bind(s), t->bind(s), f->bind(s); }
  void eval(Env *, Value &) override;
};
struct ExprAssert : Expr {
  Expr *c = nullptr, *body = nullptr;
  Str text;
  void bind(StaticEnv *s) override { noteScope(this, s); c->bind(s), body->bind(s); }
  void eval(Env *, Value &) override;
};
enum Op { oNot, oEq, oNeq, oLt, oLe, oGt, oGe, oAnd, oOr, oImpl, oUpdate, oConcat, oAdd, oSub, oMul, oDiv, oNeg };
struct ExprOp : Expr {
  Op op = oNot;
  Expr *a = nullptr, *b = nullptr;
  void bind(StaticEnv *s) override { noteScope(this, s); a->bind(s); if (b) b->bind(s); }
  void eval(Env *, Value &) override;
};
struct ExprInterp : Expr {   // "..${e}.." (string) or ./a/${e} and a + b (not)
  bool string = false;
  std::vector<Expr *> e;
  void bind(StaticEnv *s) override { noteScope(this, s); for (auto *x : e) x->bind(s); }
  void eval(Env *, Value &) override;
};
struct ExprCurPos : Expr {
  void eval(Env *, Value &) override;
};

// --- for the collector (nfcast_nix_gc.cpp) ---
struct StackPart {   // of a thread that waits: from where it is now to where it began, or null when that is not known
  char *from, *to;
  const StackPart *up;
};
const std::pair<char *, char *> &threadStack();   // of this thread: from, to
void spilled(const std::function<void()> &f);
void withStack(const std::function<void(const StackPart *)> &f);   // F gets the part up to here
void useStack(const StackPart *up, char *from, char *to);          // this thread runs on that one, for the one of UP
void *heapAlloc(Heap &h, size_t n, MemKind k);

Expr *parseNix(const Str &text, const Str &file, const Str &baseDir, StaticEnv *senv);
Expr *parseLine(const Str &text, const Str &dir, StaticEnv *senv, bool &binds);   // for "nix repl"
void evalArith(int op, Value &a, Value &b, Value &o, Pos p);

template <class F> void framed(Expr *e, Env *env, const Str &text, Pos pos, F f) {
  State &s = *interp;
  DebugFrame d{s.debugTop, e, env, text, pos};
  struct Pop {
    DebugFrame *was = interp->debugTop;
    ~Pop() { interp->debugTop = was; }
  } pop;
  s.debugTop = &d;
  if (s.stepping && !text.empty()) s.host.stopped(nullptr, "");
  try {
    f();
  } catch (EvalError &x) {
    if (!x.debugged) x.debugged = true, s.host.stopped(&x, "");
    throw;
  }
}

}  // namespace nfcast::nix
