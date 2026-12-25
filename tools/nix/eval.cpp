#include "eval.hpp"

#include <sys/mman.h>
#include <sys/stat.h>

#include <algorithm>
#include <cmath>
#include <chrono>
#include <unordered_map>

// --- memory ---
void *allocBytes(size_t n) {
  static char *cur = nullptr, *end = nullptr;
  n = (n + 15) & ~(size_t)15;
  if ((size_t)(end - cur) < n) {
    size_t chunk = std::max<size_t>(n, (size_t)32 << 20);
    void *m = mmap(nullptr, chunk, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (m == MAP_FAILED) throw Error("out of memory");
    if (n > ((size_t)8 << 20)) return m;   // a large object leaves the current chunk in use
    cur = (char *)m, end = cur + chunk;
  }
  void *r = cur;
  cur += n;
  return r;
}
Attrs *allocAttrs(size_t n) { return (Attrs *)allocBytes(sizeof(Attrs) + n * sizeof(Attr)); }
Env *allocEnv(size_t n) { return (Env *)allocBytes(sizeof(Env) + n * sizeof(Value *)); }
Value **allocList(size_t n) { return n ? (Value **)allocBytes(n * sizeof(Value *)) : nullptr; }

// --- symbols ---
static std::vector<const Str *> symNames{new Str()};
Sym intern(std::string_view s) {
  static std::unordered_map<std::string_view, Sym> m;
  auto it = m.find(s);
  if (it != m.end()) return it->second;
  auto *p = new Str(s);
  symNames.push_back(p);
  return m.emplace(*p, (Sym)symNames.size() - 1).first->second;
}
const Str &symName(Sym s) { return *symNames[s]; }
#define SYM(var, text) static const Sym var = intern(text)

std::vector<const Attr *> Attrs::sorted() const {
  std::vector<const Attr *> r;
  r.reserve(n);
  for (uint32_t i = 0; i < n; i++) r.push_back(&a[i]);
  std::sort(r.begin(), r.end(), [](auto *x, auto *y) { return symName(x->name) < symName(y->name); });
  return r;
}
Attrs *AttrsBuilder::build() {
  std::stable_sort(a.begin(), a.end(), [](auto &x, auto &y) { return x.name < y.name; });
  a.erase(std::unique(a.begin(), a.end(), [](auto &x, auto &y) { return x.name == y.name; }), a.end());
  Attrs *r = allocAttrs(a.size());
  r->n = (uint32_t)a.size();
  std::copy(a.begin(), a.end(), r->a);
  return r;
}

// --- strings and contexts ---
StrData *makeStr(std::string_view s, const Ctx *c) {
  auto *d = (StrData *)allocBytes(sizeof(StrData) + s.size() + 1);
  d->len = s.size(), d->ctx = c;
  if (!s.empty()) memcpy(d->c, s.data(), s.size());
  return d;
}
const Ctx *makeCtx(const CtxSet &s) {
  if (s.empty()) return nullptr;
  auto *c = (Ctx *)allocBytes(sizeof(Ctx) + s.size() * sizeof(Sym));
  for (auto &e : s) c->e[c->n++] = intern(e);
  return c;
}
void addCtx(CtxSet &to, const StrData *s) {
  if (s->ctx)
    for (uint32_t i = 0; i < s->ctx->n; i++) to.insert(symName(s->ctx->e[i]));
}
void parseDrvCtx(const Str &e, Str &drv, Str &out, char &kind) {
  if (e[0] == '=') kind = 'd', drv = e.substr(1);
  else if (e[0] == '!') {
    size_t p = e.find('!', 1);
    kind = 'b', out = e.substr(1, p - 1), drv = e.substr(p + 1);
    if (drv[0] == '!') {   // an output of a derivation that is an output: "!B!!A!DRV" is DRV!A and B
      Str a;
      char k;
      parseDrvCtx(Str(drv), drv, a, k);
      drv += "!" + a;
    }
  } else kind = 'p', drv = e;
}

Str EvalError::full() const {
  Str r = what();
  Str p = posStr(pos);
  if (!p.empty()) r += "\n       at " + p;
  if (conf.showTrace)
    for (auto &t : trace) r += "\n       … " + t;
  else {
    // the innermost contexts written with addErrorContext and the derivations are what locates a mistake in a package set
    size_t n = 0;
    for (auto &t : trace)
      if (!startsWith(t, "while calling") && !startsWith(t, "while evaluating the attribute") && n++ < 4) r += "\n       … " + t;
    if (trace.size() > n) r += "\n       (use '--show-trace' to show the full trace)";
  }
  return r;
}

Str typeName(Value &v, bool art) {
  switch (v.tag()) {
    case tInt: return art ? "an integer" : "int";
    case tFloat: return art ? "a float" : "float";
    case tBool: return art ? "a Boolean" : "bool";
    case tNull: return "null";
    case tString: return art ? (v.s->ctx ? "a string with context" : "a string") : "string";
    case tPath: return art ? "a path" : "path";
    case tAttrs: return art ? "a set" : "set";
    case tList: return art ? "a list" : "list";
    case tLambda: return art ? "a function" : "lambda";
    case tPrimOp: return art ? "a built-in function" : "lambda";
    case tPrimOpApp: return art ? "a partially applied built-in function" : "lambda";
    default: return "a thunk";
  }
}
[[noreturn]] static void typeErr(Value &v, const char *want, Pos p) {
  throw EvalError("expected " + Str(want) + " but found " + typeName(v) + (v.isFn() || v.tag() == tNull ? "" : ": " + printValue(v, 2).substr(0, 300)), p);
}

// --- binding ---
bool debugging = false, stepping = false;
DebugFrame *debugTop = nullptr;
int tryDepth = 0;
static std::unordered_map<Expr *, StaticEnv *> scopes;   // for the debugger only
void noteScope(Expr *e, StaticEnv *s) {
  if (debugging) scopes[e] = s;
}
StaticEnv *scopeOf(Expr *e) {
  auto i = scopes.find(e);
  return i == scopes.end() ? nullptr : i->second;
}
const uint32_t *StaticEnv::find(Sym s) const {
  auto it = std::lower_bound(vars.begin(), vars.end(), s, [](auto &x, Sym y) { return x.first < y; });
  return it != vars.end() && it->first == s ? &it->second : nullptr;
}
void StaticEnv::sort() { std::sort(vars.begin(), vars.end()); }

void ExprVar::bind(StaticEnv *s) {
  uint32_t lv = 0, withLv = 0;
  ExprWith *w = nullptr;
  bool haveWith = false;
  for (StaticEnv *e = s; e; e = e->up, lv++) {
    if (e->with) {
      if (!haveWith) haveWith = true, withLv = lv, w = e->with;
    } else if (auto *d = e->find(name)) {
      level = lv, displ = *d;
      return;
    }
  }
  if (!haveWith) throw EvalError("undefined variable '" + symName(name) + "'", pos);
  fromWith = w, level = withLv;
}
static Value *lookup(const ExprVar *v, Env *e, bool noEval) {
  for (uint32_t l = v->level; l; l--) e = e->up;
  if (!v->fromWith) return e->v[v->displ];
  for (ExprWith *w = v->fromWith;;) {
    if (noEval && e->v[0]->tag() <= tBlackhole) return nullptr;
    if (auto *a = forceAttrs(*e->v[0], w->pos, "the first subexpression of a 'with' expression")->find(v->name)) return a->v;
    if (!w->parent) {
      if (noEval) return nullptr;
      throw EvalError("undefined variable '" + symName(v->name) + "'", v->pos);
    }
    for (uint32_t l = w->prev; l; l--) e = e->up;
    w = w->parent;
  }
}
Value *Expr::thunk(Env *e) {
  Value *v = newValue();
  v->set(tThunk, this, e);
  return v;
}
void ExprVar::eval(Env *e, Value &o) {
  Value *v = lookup(this, e, false);
  force(*v, pos);
  o = *v;
}
Value *ExprVar::thunk(Env *e) {
  Value *v = lookup(this, e, true);   // null: a "rec" or "let" slot that is not filled yet, or an unevaluated "with"
  return v ? v : Expr::thunk(e);
}
void ExprFrom::eval(Env *e, Value &o) {
  force(*e->v[idx], pos);
  o = *e->v[idx];
}
static void bindPath(std::vector<AttrName> &p, StaticEnv *s) {
  for (auto &n : p)
    if (n.e) n.e->bind(s);
}
static Sym nameOf(const AttrName &n, Env *e, Pos p) {
  if (!n.e) return n.sym;
  Value v;
  n.e->eval(e, v);
  return intern(forceStr(v, p));
}
void ExprSelect::bind(StaticEnv *s) {
  noteScope(this, s);
  e->bind(s);
  if (def) def->bind(s);
  bindPath(path, s);
}
void ExprSelect::eval(Env *env, Value &o) {
  Value tmp, *v = &tmp;
  e->eval(env, tmp);
  Pos last = 0;
  Sym n = 0;
  try {
    for (auto &x : path) {
      n = nameOf(x, env, pos);
      force(*v, pos);
      const Attr *a = v->tag() == tAttrs ? v->at->find(n) : nullptr;
      if (!a) {
        if (def) return def->eval(env, o);
        if (v->tag() != tAttrs) typeErr(*v, "a set", pos);
        throw EvalError("attribute '" + symName(n) + "' missing", pos);
      }
      v = a->v;
      last = a->pos;
    }
    force(*v, last);
  } catch (EvalError &x) {
    if (last) x.trace.push_back("while evaluating the attribute '" + symName(n) + "' at " + posStr(last));
    throw;
  }
  o = *v;
}
void ExprHasAttr::bind(StaticEnv *s) {
  noteScope(this, s);
  e->bind(s);
  bindPath(path, s);
}
void ExprHasAttr::eval(Env *env, Value &o) {
  Value tmp, *v = &tmp;
  e->eval(env, tmp);
  for (auto &x : path) {
    force(*v, pos);
    const Attr *a = v->tag() == tAttrs ? v->at->find(nameOf(x, env, pos)) : nullptr;
    if (!a) return o.mkBool(false);
    v = a->v;
  }
  o.mkBool(true);
}

void ExprAttrs::bindDefs(StaticEnv *outer, StaticEnv *inner) {
  for (auto *f : froms) f->bind(inner);
  for (auto &[k, d] : attrs)
    if (d.kind != From) d.e->bind(d.kind == Inherited ? outer : inner);
  for (auto &d : dyn) d.name->bind(inner), d.value->bind(inner);
}
void ExprAttrs::bind(StaticEnv *s) {
  noteScope(this, s);
  if (!rec) return bindDefs(s, s);
  auto *n = new StaticEnv;
  n->up = s;
  uint32_t i = 0;
  for (auto &[k, d] : attrs) n->vars.push_back({k, d.displ = i++});
  bindDefs(s, n);
}
Env *ExprAttrs::fromEnv(Env *inner) {
  if (froms.empty()) return nullptr;
  Env *f = allocEnv(froms.size());
  f->up = inner;
  for (size_t i = 0; i < froms.size(); i++) f->v[i] = froms[i]->thunk(inner);
  return f;
}
static Env *recEnv(ExprAttrs *x, Env *env) {
  Env *n = allocEnv(x->attrs.size());
  n->up = env;
  Env *f = x->fromEnv(n);
  // __overrides replaces slots after this: "y = x" may not take the value of x's slot now
  static const Sym sOverrides = intern("__overrides");
  bool late = x->rec && x->attrs.count(sOverrides);
  for (auto &[k, d] : x->attrs) {
    Env *in = d.kind == ExprAttrs::Inherited ? env : d.kind == ExprAttrs::From ? f : n;
    n->v[d.displ] = late ? d.e->Expr::thunk(in) : d.e->thunk(in);
  }
  return n;
}
void ExprAttrs::eval(Env *env, Value &o) {
  Attrs *r = allocAttrs(attrs.size() + dyn.size());
  r->pos = pos;
  Env *in = env;
  if (rec) {
    in = recEnv(this, env);
    for (auto &[k, d] : attrs) r->a[r->n++] = {k, d.pos, in->v[d.displ]};
  } else {
    Env *f = fromEnv(env);
    for (auto &[k, d] : attrs) r->a[r->n++] = {k, d.pos, d.e->thunk(d.kind == From ? f : env)};
  }
  static const Sym sOverrides = intern("__overrides");
  if (const Attr *ov = rec ? r->find(sOverrides) : nullptr) {   // the old way to change a recursive set from inside
    Attrs *x = forceAttrs(*ov->v, ov->pos);
    std::map<Sym, Attr> m;
    for (uint32_t i = 0; i < r->n; i++) m[r->a[i].name] = r->a[i];
    for (uint32_t i = 0; i < x->n; i++) {
      m[x->a[i].name] = x->a[i];
      auto it = attrs.find(x->a[i].name);
      if (it != attrs.end()) in->v[it->second.displ] = x->a[i].v;
    }
    Attrs *q = allocAttrs(m.size() + dyn.size());
    q->pos = pos;
    for (auto &[k, a] : m) q->a[q->n++] = a;
    r = q;
  }
  if (!dyn.empty()) {
    for (auto &d : dyn) {
      Value n;
      d.name->eval(in, n);
      force(n, d.pos);
      if (n.tag() == tNull) continue;
      Sym s = intern(forceStr(n, d.pos));
      if (auto *a = r->find(s)) throw EvalError("dynamic attribute '" + symName(s) + "' already defined at " + posStr(a->pos), d.pos);
      uint32_t i = r->n++;
      for (; i && r->a[i - 1].name > s; i--) r->a[i] = r->a[i - 1];
      r->a[i] = {s, d.pos, d.value->thunk(in)};
    }
  }
  o.mkAttrs(r);
}
void ExprLet::bind(StaticEnv *s) {
  noteScope(this, s);
  auto *n = new StaticEnv;
  n->up = s;
  uint32_t i = 0;
  for (auto &[k, d] : attrs->attrs) n->vars.push_back({k, d.displ = i++});
  attrs->bindDefs(s, n);
  body->bind(n);
}
void ExprLet::eval(Env *env, Value &o) {
  Env *in = recEnv(attrs, env);
  if (debugging) [[unlikely]] return framed(body, in, "while evaluating a 'let' expression", pos, [&] { body->eval(in, o); });
  body->eval(in, o);
}
void ExprList::eval(Env *env, Value &o) {
  Value **l = allocList(e.size());
  for (size_t i = 0; i < e.size(); i++) l[i] = e[i]->thunk(env);
  o.mkList(l, e.size());
}
void ExprLambda::bind(StaticEnv *s) {
  noteScope(this, s);
  auto *n = new StaticEnv;
  n->up = s;
  uint32_t d = 0;
  if (arg) n->vars.push_back({arg, d++});
  for (auto &f : formals) n->vars.push_back({f.name, d++});
  n->sort();
  for (auto &f : formals)
    if (f.def) f.def->bind(n);
  body->bind(n);
}
void ExprWith::bind(StaticEnv *s) {
  noteScope(this, s);
  parent = nullptr;
  uint32_t l = 1;
  for (StaticEnv *e = s; e; e = e->up, l++)
    if (e->with) {
      parent = e->with, prev = l;
      break;
    }
  attrs->bind(s);
  auto *n = new StaticEnv;
  n->up = s, n->with = this;
  body->bind(n);
}
void ExprWith::eval(Env *env, Value &o) {
  Env *n = allocEnv(1);
  n->up = env;
  n->v[0] = attrs->thunk(env);
  if (debugging) [[unlikely]] return framed(body, n, "while evaluating a 'with' expression", pos, [&] { body->eval(n, o); });
  body->eval(n, o);
}
static bool evalBool(Expr *e, Env *env, Pos p) {
  Value v;
  e->eval(env, v);
  if (v.tag() != tBool) typeErr(v, "a Boolean", p);
  return v.i;
}
void ExprIf::eval(Env *env, Value &o) { (evalBool(c, env, pos) ? t : f)->eval(env, o); }
void ExprAssert::eval(Env *env, Value &o) {
  if (!evalBool(c, env, pos)) throw CatchableError("assertion '" + text + "' failed", pos);
  body->eval(env, o);
}
void ExprCurPos::eval(Env *, Value &o) {
  auto i = posInfo(pos);
  if (i.file.empty()) return o.mkNull();
  AttrsBuilder b;
  b.add("file").mkStr(i.file);
  b.add("line").mkInt(i.line);
  b.add("column").mkInt(i.col);
  b.into(o);
}
static void update(Value &a, Value &b, Value &o) {
  if (!a.at->n) return void(o = b);
  if (!b.at->n) return void(o = a);
  Attrs *x = a.at, *y = b.at, *r = allocAttrs(x->n + y->n);
  uint32_t i = 0, j = 0, n = 0;
  while (i < x->n && j < y->n) {
    if (x->a[i].name < y->a[j].name) r->a[n++] = x->a[i++];
    else {
      if (x->a[i].name == y->a[j].name) i++;
      r->a[n++] = y->a[j++];
    }
  }
  while (i < x->n) r->a[n++] = x->a[i++];
  while (j < y->n) r->a[n++] = y->a[j++];
  r->n = n;
  o.mkAttrs(r);
}
static void arith(Op op, Value &a, Value &b, Value &o, Pos p) {
  auto num = [&](Value &v) {
    force(v, p);
    if (v.tag() != tInt && v.tag() != tFloat) typeErr(v, "an integer", p);
  };
  num(a), num(b);
  if (a.tag() == tFloat || b.tag() == tFloat) {
    double x = a.tag() == tFloat ? a.d : (double)a.i, y = b.tag() == tFloat ? b.d : (double)b.i;
    if (op == oDiv && y == 0) throw EvalError("division by zero", p);
    return o.mkFloat(op == oAdd ? x + y : op == oSub ? x - y : op == oMul ? x * y : x / y);
  }
  int64_t r = 0;
  bool over = false;
  switch (op) {
    case oAdd: over = __builtin_add_overflow(a.i, b.i, &r); break;
    case oSub: over = __builtin_sub_overflow(a.i, b.i, &r); break;
    case oMul: over = __builtin_mul_overflow(a.i, b.i, &r); break;
    default:
      if (!b.i) throw EvalError("division by zero", p);
      if (a.i == INT64_MIN && b.i == -1) over = true;
      else r = a.i / b.i;
  }
  if (over) throw EvalError(Str("integer overflow in ") + (op == oAdd ? "adding " : op == oSub ? "subtracting " : op == oMul ? "multiplying " : "dividing ") +
                                std::to_string(a.i) + (op == oAdd ? " + " : op == oSub ? " - " : op == oMul ? " * " : " / ") + std::to_string(b.i), p);
  o.mkInt(r);
}
void evalArith(int op, Value &a, Value &b, Value &o, Pos p) { arith((Op)op, a, b, o, p); }
void ExprOp::eval(Env *env, Value &o) {
  switch (op) {
    case oNot: return o.mkBool(!evalBool(a, env, pos));
    case oAnd: return o.mkBool(evalBool(a, env, pos) && evalBool(b, env, pos));
    case oOr: return o.mkBool(evalBool(a, env, pos) || evalBool(b, env, pos));
    case oImpl: return o.mkBool(!evalBool(a, env, pos) || evalBool(b, env, pos));
    default: break;
  }
  Value x, y;
  if (op == oNeg) {
    a->eval(env, y);
    x.mkInt(0);
    return arith(oSub, x, y, o, pos);
  }
  a->eval(env, x);
  if (op == oUpdate) {
    forceAttrs(x, pos);
    b->eval(env, y);
    forceAttrs(y, pos);
    return update(x, y, o);
  }
  if (op == oConcat) {
    forceList(x, pos);
    b->eval(env, y);
    forceList(y, pos);
    if (!x.size()) return void(o = y);
    if (!y.size()) return void(o = x);
    Value **l = allocList(x.size() + y.size());
    std::copy(x.l, x.l + x.size(), l);
    std::copy(y.l, y.l + y.size(), l + x.size());
    return o.mkList(l, x.size() + y.size());
  }
  b->eval(env, y);
  switch (op) {
    case oEq: return o.mkBool(eqValues(x, y, pos));
    case oNeq: return o.mkBool(!eqValues(x, y, pos));
    case oLt: return o.mkBool(lessValues(x, y, pos));
    case oLe: return o.mkBool(!lessValues(y, x, pos));
    case oGt: return o.mkBool(lessValues(y, x, pos));
    case oGe: return o.mkBool(!lessValues(x, y, pos));
    default: return arith(op, x, y, o, pos);
  }
}
void ExprInterp::eval(Env *env, Value &o) {
  Tag first = string ? tString : tNull;
  Value acc;   // numbers
  Str r;
  CtxSet ctx;
  bool start = true;
  for (auto *x : e) {
    Value v;
    x->eval(env, v);
    if (start && !string) {
      first = v.tag();
      if (first == tInt || first == tFloat) {
        acc = v, start = false;
        continue;
      }
    }
    if (first == tInt || first == tFloat) {
      if (v.tag() != tInt && v.tag() != tFloat) throw EvalError("cannot add " + typeName(v) + " to " + typeName(acc), x->pos);
      arith(oAdd, acc, v, acc, pos);
      first = acc.tag();
    } else if (v.tag() == tString && (first == tString || first == tPath)) {
      r += v.sv();
      addCtx(ctx, v.s);
    } else {
      if (start) first = first == tPath ? tPath : tString;
      r += coerceStr(v, ctx, x->pos ? x->pos : pos, false, first == tString, true);
    }
    start = false;
  }
  if (first == tInt || first == tFloat) o = acc;
  else if (first == tPath) {
    if (!ctx.empty()) throw EvalError("a string that refers to a store path cannot be appended to a path", pos);
    o.mkPath(canonPath(r));
  } else o.mkStr(r, ctx);
}
void ExprCall::eval(Env *env, Value &o) {
  Value fv;
  f->eval(env, fv);
  Value *small[8], **a = args.size() <= 8 ? small : allocList(args.size());
  for (size_t i = 0; i < args.size(); i++) a[i] = args[i]->thunk(env);
  if (debugging) [[unlikely]] return framed(this, env, "while calling a function", pos, [&] { callFn(fv, args.size(), a, o, pos); });
  callFn(fv, args.size(), a, o, pos);
}

// --- calls ---
static int callDepth = 0, maxDepth = 10000;
volatile sig_atomic_t interrupted = 0;
struct DepthGuard {
  explicit DepthGuard(Pos p) {
    if (interrupted) [[unlikely]] throw EvalError("interrupted by the user");
    if (++callDepth > maxDepth) {
      callDepth--;
      throw EvalError("stack overflow; max-call-depth exceeded", p);
    }
  }
  ~DepthGuard() { callDepth--; }
};
static Str lambdaName(ExprLambda *l) { return l->name ? "'" + symName(l->name) + "'" : "'anonymous lambda'"; }
static void callLambda(ExprLambda *l, Env *up, Value *arg, Value &o, Pos p) {
  Env *n = allocEnv((l->arg ? 1 : 0) + l->formals.size());
  n->up = up;
  uint32_t d = 0;
  if (l->arg) n->v[d++] = arg;
  if (l->hasFormals) {
    Attrs *at;
    try {
      at = forceAttrs(*arg, p);
    } catch (EvalError &x) {
      x.trace.push_back("while evaluating the argument of the function " + lambdaName(l) + " at " + posStr(l->pos));
      throw;
    }
    uint32_t used = 0, j = 0;
    for (auto &f : l->formals) {
      while (j < at->n && at->a[j].name < f.name) j++;
      if (j < at->n && at->a[j].name == f.name) n->v[d++] = at->a[j].v, used++;
      else if (f.def) n->v[d++] = f.def->thunk(n);
      else throw EvalError("function " + lambdaName(l) + " called without required argument '" + symName(f.name) + "'\n       at " + posStr(l->pos), p);
    }
    if (!l->ellipsis && used != at->n)
      for (uint32_t i = 0; i < at->n; i++) {
        bool known = false;
        for (auto &f : l->formals) known |= f.name == at->a[i].name;
        if (!known) throw EvalError("function " + lambdaName(l) + " called with unexpected argument '" + symName(at->a[i].name) + "'\n       at " + posStr(l->pos), p);
      }
  }
  try {
    if (debugging) [[unlikely]] framed(l->body, n, "while calling " + lambdaName(l), l->pos, [&] { l->body->eval(n, o); });
    else l->body->eval(n, o);
  } catch (EvalError &x) {
    if (x.trace.size() < 200) x.trace.push_back("while calling " + lambdaName(l) + " at " + posStr(l->pos));
    throw;
  }
}
static bool watching = false, tracing = false, profiling = false;
static std::vector<Str> profileStack;
static std::map<Str, uint64_t> samples;
static std::chrono::nanoseconds sampleEvery;
static std::chrono::steady_clock::time_point nextSample;
void watchCalls() {
  maxDepth = (int)std::min<uint64_t>(conf.num("max-call-depth"), INT32_MAX);
  tracing = conf.on("trace-function-calls");
  const Str p = conf.text("eval-profiler");
  if (p != "disabled" && p != "flamegraph") throw Error("setting 'eval-profiler' has invalid value '" + p + "'");
  if ((profiling = p == "flamegraph")) {
    sampleEvery = std::chrono::nanoseconds(1000000000 / std::max<uint64_t>(1, conf.num("eval-profiler-frequency")));
    nextSample = std::chrono::steady_clock::now() + sampleEvery;
  }
  watching = tracing || profiling;
}
void profileDone() {
  if (!profiling) return;
  Str r;
  for (auto &[s, n] : samples) r += s + " " + std::to_string(n) + "\n";
  writeFile(absPath(conf.text("eval-profile-file")), r);
}
struct CallWatch {   // the call of F at P
  Str at;
  CallWatch(Value &f, Pos p) : at(posStr(p)) {
    if (tracing) say("entered");
    if (!profiling) return;
    Value *q = &f;
    while (q->tag() == tPrimOpApp) q = q->left();
    if (q->tag() == tPrimOp) at += ":primop " + q->prim()->name;
    else if (q->tag() == tLambda && q->lambda()->name) at += ":" + symName(q->lambda()->name);
    profileStack.push_back(at);
    if (const auto now = std::chrono::steady_clock::now(); now >= nextSample) samples[joinStr(";", profileStack)]++, nextSample = now + sampleEvery;
  }
  ~CallWatch() {
    if (tracing) say("exited");
    if (profiling) profileStack.pop_back();
  }
  void say(const char *what) {
    logMsg(Str("function-trace ") + what + " " + at + " at " + std::to_string(std::chrono::system_clock::now().time_since_epoch() / std::chrono::nanoseconds(1)));
  }
};
void callFn(Value &f, size_t n, Value **args, Value &out, Pos p) {
  DepthGuard g(p);
  std::optional<CallWatch> w;
  if (watching) [[unlikely]] force(f, p), w.emplace(f, p);
  Value cur = f;
  force(cur, p);
  while (n) {
    Value r;
    switch (cur.tag()) {
      case tLambda:
        callLambda(cur.lambda(), cur.env, args[0], r, p);
        args++, n--;
        break;
      case tPrimOp:
      case tPrimOpApp: {
        Value *all[8];
        size_t have = 0;
        Value *q = &cur;
        while (q->tag() == tPrimOpApp) have++, q = q->left();
        size_t ar = (size_t)q->prim()->arity;
        if (have + n < ar) {
          for (; n; n--, args++) {
            Value *l = newValue();
            *l = cur;
            cur.set(tPrimOpApp, l, args[0]);
          }
          out = cur;
          return;
        }
        size_t k = have;
        for (Value *a = &cur; a->tag() == tPrimOpApp; a = a->left()) all[--k] = a->right();
        for (size_t i = have; i < ar; i++) all[i] = args[i - have];
        q->prim()->fn(all, p, r);
        args += ar - have, n -= ar - have;
        break;
      }
      case tAttrs: {
        SYM(sF, "__functor");
        if (auto *a = cur.at->find(sF)) {
          Value *self = newValue();
          *self = cur;
          Value *two[2] = {self, args[0]};
          callFn(*a->v, 2, two, r, p);
          args++, n--;
          break;
        }
        [[fallthrough]];
      }
      default: throw EvalError("attempt to call something which is not a function but " + typeName(cur) + ": " + printValue(cur, 2).substr(0, 300), p);
    }
    force(r, p);
    cur = r;
  }
  out = cur;
}

// --- forcing ---
void forceSlow(Value &v, Pos p) {
  switch (v.tag()) {
    case tThunk: {
      Expr *e = v.expr();
      Env *env = v.env;
      Value save = v;
      v.w = tBlackhole;
      try {
        if (debugging) [[unlikely]] framed(e, env, "", 0, [&] { e->eval(env, v); });
        else e->eval(env, v);
      } catch (...) {
        v = save;
        throw;
      }
      if (v.tag() <= tBlackhole) forceSlow(v, p);
      break;
    }
    case tApp: {
      Value save = v;
      Value *f = v.left(), *a = v.right();
      v.w = tBlackhole;
      try {
        Value r;
        callFn(*f, *a, r, p);
        v = r;
      } catch (...) {
        v = save;
        throw;
      }
      break;
    }
    case tBlackhole: throw EvalError("infinite recursion encountered", p);
    default: break;
  }
}
Attrs *forceAttrs(Value &v, Pos p, const char *) {
  force(v, p);
  if (v.tag() != tAttrs) typeErr(v, "a set", p);
  return v.at;
}
int64_t forceInt(Value &v, Pos p) {
  force(v, p);
  if (v.tag() != tInt) typeErr(v, "an integer", p);
  return v.i;
}
bool forceBool(Value &v, Pos p) {
  force(v, p);
  if (v.tag() != tBool) typeErr(v, "a Boolean", p);
  return v.i;
}
void forceList(Value &v, Pos p) {
  force(v, p);
  if (v.tag() != tList) typeErr(v, "a list", p);
}
void forceFn(Value &v, Pos p) {
  force(v, p);
  SYM(sF, "__functor");
  if (!v.isFn() && !(v.tag() == tAttrs && v.at->find(sF))) typeErr(v, "a function", p);
}
std::string_view forceStr(Value &v, Pos p) {
  force(v, p);
  if (v.tag() != tString) typeErr(v, "a string", p);
  return v.sv();
}
std::string_view forceStr(Value &v, CtxSet &c, Pos p) {
  auto r = forceStr(v, p);
  addCtx(c, v.s);
  return r;
}
Str forceStrNoCtx(Value &v, Pos p) {
  auto r = forceStr(v, p);
  if (v.s->ctx) throw EvalError("the string '" + Str(r) + "' is not allowed to refer to a store path (such as '" + symName(v.s->ctx->e[0]) + "')", p);
  return Str(r);
}
void forceDeep(Value &v0) {
  std::set<const void *> seen;
  std::function<void(Value &)> go = [&](Value &v) {
    DepthGuard g(0);
    force(v);
    if (v.tag() == tAttrs && seen.insert(v.at).second) {
      for (uint32_t i = 0; i < v.at->n; i++) try {
          go(*v.at->a[i].v);
        } catch (EvalError &x) {
          x.trace.push_back("while evaluating the attribute '" + symName(v.at->a[i].name) + "' at " + posStr(v.at->a[i].pos));
          throw;
        }
    } else if (v.tag() == tList && v.size() && seen.insert(v.l).second)
      for (size_t i = 0; i < v.size(); i++) go(*v.l[i]);
  };
  go(v0);
}

// --- coercion ---
bool isDerivation(Value &v) {
  SYM(sType, "type");
  if (v.tag() != tAttrs) return false;
  auto *a = v.at->find(sType);
  if (!a) return false;
  force(*a->v, a->pos);
  return a->v->tag() == tString && a->v->sv() == "derivation";
}
Str coerceStr(Value &v, CtxSet &ctx, Pos p, bool more, bool copy, bool canon) {
  SYM(sTS, "__toString");
  SYM(sOut, "outPath");
  force(v, p);
  switch (v.tag()) {
    case tString: addCtx(ctx, v.s); return Str(v.sv());
    case tPath: {
      if (!copy) return Str(v.sv());
      Str s = copyToStore(Str(v.sv()));
      ctx.insert(s);
      return s;
    }
    case tAttrs: {
      if (auto *a = v.at->find(sTS)) {
        Value r;
        callFn(*a->v, v, r, p);
        return coerceStr(r, ctx, p, more, copy, canon);
      }
      if (auto *a = v.at->find(sOut)) return coerceStr(*a->v, ctx, p, more, copy, canon);
      break;
    }
    case tInt: if (more) return std::to_string(v.i); break;
    case tFloat: if (more) return std::to_string(v.d); break;
    case tBool: if (more) return v.i ? "1" : ""; break;
    case tNull: if (more) return ""; break;
    case tList:
      if (more) {
        Str r;
        for (size_t i = 0; i < v.size(); i++) {
          r += coerceStr(*v.l[i], ctx, p, more, copy, canon);
          if (i + 1 < v.size() && (v.l[i]->tag() != tList || v.l[i]->size())) r += ' ';
        }
        return r;
      }
      break;
    default: break;
  }
  throw EvalError("cannot coerce " + typeName(v) + " to a string" + (v.isFn() || v.tag() == tNull ? "" : ": " + printValue(v, 2).substr(0, 300)), p);
}
Str coercePath(Value &v, CtxSet &ctx, Pos p) {
  force(v, p);
  if (v.tag() == tPath) return Str(v.sv());
  CtxSet c;
  Str s = coerceStr(v, c, p, false, false, true);
  if (s.empty() || s[0] != '/') throw EvalError("string '" + s + "' doesn't represent an absolute path", p);
  s = realiseCtx(c, s);
  ctx.insert(c.begin(), c.end());
  return s;
}
// restrict-eval: only what the search path and allowed-uris name can be read, and the store
static Strs allowedPaths;
void allowPath(const Str &p) {
  for (char *real = realpath(p.c_str(), nullptr); real; free(real), real = nullptr) allowedPaths.push_back(real);
  allowedPaths.push_back(p);
}
static bool allowed(const Str &p) {
  if (inStore(p) || p == storeDir) return true;
  return std::any_of(allowedPaths.begin(), allowedPaths.end(), [&](auto &a) { return p == a || startsWith(p, a == "/" ? a : a + "/"); });
}
bool mayRead(const Str &p) {
  if (virtualFile(p)) return true;
  if (conf.pure) return inStore(p) || p == storeDir;
  if (!conf.on("restrict-eval")) return true;
  if (!allowed(p)) return false;
  char *real = realpath(p.c_str(), nullptr);   // a link may not lead out
  const bool r = !real || allowed(real);
  free(real);
  return r;
}
void checkUri(const Str &uri) {
  if (conf.pure || !conf.on("restrict-eval")) return;
  for (auto &a : conf.items("allowed-uris"))
    if (uri == a || (!a.empty() && startsWith(uri, a) && (a.back() == '/' || a.find(':') == a.size() - 1 || uri[a.size()] == '/'))) return;
  if (startsWith(uri, "/")) return checkAccess(canonPath(uri));
  if (startsWith(uri, "file://")) return checkAccess(canonPath(percentDecode(uri.substr(7, uri.find_first_of("?#") - 7))));
  throw EvalError("access to URI '" + uri + "' is forbidden in restricted mode");
}
void checkAccess(const Str &p) {
  if (mayRead(p)) return;
  if (!conf.pure) throw EvalError("access to absolute path '" + p + "' is forbidden in restricted mode");
  throw EvalError("access to absolute path '" + p + "' is forbidden in pure evaluation mode (use '--impure' to override)");
}
Str copyToStore(const Str &p) {
  static std::unordered_map<Str, Str> cache;
  auto it = cache.find(p);
  if (it != cache.end()) return it->second;
  if (endsWith(p, ".drv")) throw EvalError("file names are not allowed to end in '.drv'");
  Str r;
  if (auto *f = virtualFile(p)) {
    TmpDir t;
    writeFile(t.path + "/x", *f);
    r = store.addPath(baseName(p), t.path + "/x");
  } else {
    checkAccess(p);
    if (!exists(p)) throw EvalError("path '" + p + "' does not exist");
    r = store.addPath(baseName(p), p);
  }
  return cache[p] = r;
}
bool eqValues(Value &a, Value &b, Pos p) {
  SYM(sOut, "outPath");
  force(a, p), force(b, p);
  if (&a == &b) return true;
  if (a.tag() == tInt && b.tag() == tFloat) return (double)a.i == b.d;
  if (a.tag() == tFloat && b.tag() == tInt) return a.d == (double)b.i;
  if (a.tag() != b.tag()) return false;
  switch (a.tag()) {
    case tInt:
    case tBool: return a.i == b.i;
    case tFloat: return a.d == b.d;
    case tNull: return true;
    case tString:
    case tPath: return a.sv() == b.sv();
    case tList:
      if (a.size() != b.size()) return false;
      for (size_t i = 0; i < a.size(); i++)
        if (!eqValues(*a.l[i], *b.l[i], p)) return false;
      return true;
    case tAttrs: {
      if (isDerivation(a) && isDerivation(b)) {
        auto *x = a.at->find(sOut), *y = b.at->find(sOut);
        if (x && y) return eqValues(*x->v, *y->v, p);
      }
      if (a.at->n != b.at->n) return false;
      for (uint32_t i = 0; i < a.at->n; i++)
        if (a.at->a[i].name != b.at->a[i].name || !eqValues(*a.at->a[i].v, *b.at->a[i].v, p)) return false;
      return true;
    }
    default: return false;   // functions are never equal
  }
}
bool lessValues(Value &a, Value &b, Pos p) {
  force(a, p), force(b, p);
  if (a.tag() == tInt && b.tag() == tFloat) return (double)a.i < b.d;
  if (a.tag() == tFloat && b.tag() == tInt) return a.d < (double)b.i;
  if (a.tag() == b.tag()) switch (a.tag()) {
      case tInt: return a.i < b.i;
      case tFloat: return a.d < b.d;
      case tString:
      case tPath: return a.sv() < b.sv();
      case tList:
        for (size_t i = 0;; i++) {
          if (i == b.size()) return false;
          if (i == a.size()) return true;
          if (!eqValues(*a.l[i], *b.l[i], p)) return lessValues(*a.l[i], *b.l[i], p);
        }
      default: break;
    }
  throw EvalError("cannot compare " + typeName(a) + " with " + typeName(b), p);
}

// --- files ---
Str locateFile(const Str &path) {
  Str p = path;
  for (int i = 0; !virtualFile(p); i++) {
    struct stat st;
    if (lstat(p.c_str(), &st) < 0) break;
    if (S_ISLNK(st.st_mode)) {
      if (i > 1000) throw EvalError("too many symbolic links in '" + path + "'");
      Str t = readLink(p);
      p = canonPath(t[0] == '/' ? t : dirName(p) + "/" + t);
      checkAccess(p);
      continue;
    }
    if (S_ISDIR(st.st_mode)) p = canonPath(p + "/default.nix");
    else break;
  }
  return p;
}
static std::unordered_map<Str, Value *> fileCache;
void forgetFiles() { fileCache.clear(); }
void evalFile(const Str &path, Value &out) {
  auto &cache = fileCache;
  checkAccess(path);
  Str p = locateFile(path);
  auto it = cache.find(p);
  if (it == cache.end()) {
    auto *v = virtualFile(p);
    if (!v && !exists(p)) throw EvalError("path '" + p + "' does not exist");
    Expr *e = parseNix(v ? *v : readFile(p), p, dirName(p), baseStatic());
    Value *t = newValue();
    t->set(tThunk, e, baseEnv());
    it = cache.emplace(p, t).first;
  }
  Value *t = it->second;
  if (debugging) [[unlikely]] framed(t->tag() == tThunk ? t->expr() : nullptr, baseEnv(), "while evaluating the file '" + p + "'", 0, [&] { force(*t); });
  else force(*t);
  out = *t;
}
void evalText(const Str &text, const Str &dir, Value &out) { parseNix(text, "", dir, baseStatic())->eval(baseEnv(), out); }

// --- printing ---
static bool plainName(const Str &s) {
  static const StrSet kw{"if", "then", "else", "assert", "with", "let", "in", "rec", "inherit"};
  if (s.empty() || kw.count(s) || !(isalpha((unsigned char)s[0]) || s[0] == '_')) return false;
  for (char c : s)
    if (!isalnum((unsigned char)c) && c != '_' && c != '\'' && c != '-') return false;
  return true;
}
static Str quotedText(std::string_view s) {
  Str r = "\"";
  for (size_t i = 0; i < s.size(); i++) {
    char c = s[i];
    if (c == '"' || c == '\\') (r += '\\') += c;
    else if (c == '\n') r += "\\n";
    else if (c == '\r') r += "\\r";
    else if (c == '\t') r += "\\t";
    else if (c == '$' && i + 1 < s.size() && s[i + 1] == '{') r += "\\$";
    else r += c;
  }
  return r + "\"";
}
Str printName(const Str &s) { return plainName(s) ? s : quotedText(s); }
static Str printRec(Value &v, int depth, bool drv, std::set<const void *> &seen) {
  switch (v.tag()) {
    case tInt: return std::to_string(v.i);
    case tFloat: {
      char b[64];
      snprintf(b, sizeof b, "%g", v.d);
      return b;
    }
    case tBool: return v.i ? "true" : "false";
    case tNull: return "null";
    case tString: return quotedText(v.sv());
    case tPath: return Str(v.sv());
    case tAttrs: {
      if (drv && isDerivation(v)) {
        if (auto *a = v.at->find(intern("drvPath"))) {
          CtxSet c;
          return "«derivation " + coerceStr(*a->v, c, a->pos) + "»";
        }
        return "«derivation»";
      }
      if (!v.at->n) return "{ }";
      if (!seen.insert(v.at).second) return "«repeated»";
      if (depth <= 0) return "{ ... }";
      Str r = "{ ";
      for (auto *a : v.at->sorted()) r += printName(symName(a->name)) + " = " + printRec(*a->v, depth - 1, drv, seen) + "; ";
      return r + "}";
    }
    case tList: {
      if (!v.size()) return "[ ]";
      if (!seen.insert(v.l).second) return "«repeated»";
      if (depth <= 0) return "[ ... ]";
      Str r = "[ ";
      for (size_t i = 0; i < v.size(); i++) r += printRec(*v.l[i], depth - 1, drv, seen) + " ";
      return r + "]";
    }
    case tLambda: return "«lambda " + (v.lambda()->name ? symName(v.lambda()->name) + " " : Str()) + "@ " + posStr(v.lambda()->pos) + "»";
    case tPrimOp: return "«primop " + v.prim()->name + "»";
    case tPrimOpApp: {
      Value *q = &v;
      while (q->tag() == tPrimOpApp) q = q->left();
      return "«partially applied primop " + q->prim()->name + "»";
    }
    default: return "«thunk»";
  }
}
Str printValue(Value &v, int depth, bool drv) {
  std::set<const void *> seen;
  return printRec(v, depth, drv, seen);
}
Json toJson(Value &v, CtxSet &ctx, Pos p, bool copy) {
  DepthGuard g(p);
  force(v, p);
  switch (v.tag()) {
    case tInt: return Json(v.i);
    case tFloat: return Json(v.d);
    case tBool: return Json(v.i != 0);
    case tNull: return Json();
    case tString:
    case tPath: return Json(coerceStr(v, ctx, p, false, copy));
    case tList: {
      Json j = Json::array();
      for (size_t i = 0; i < v.size(); i++) j.push(toJson(*v.l[i], ctx, p, copy));
      return j;
    }
    case tAttrs: {
      if (v.at->find(intern("__toString"))) return Json(coerceStr(v, ctx, p, false, copy));
      if (auto *a = v.at->find(intern("outPath"))) return toJson(*a->v, ctx, a->pos, copy);
      Json j = Json::object();
      for (auto *a : v.at->sorted()) try {
          j.o.emplace(symName(a->name), toJson(*a->v, ctx, a->pos, copy));
        } catch (EvalError &x) {
          x.trace.push_back("while evaluating the attribute '" + symName(a->name) + "' at " + posStr(a->pos));
          throw;
        }
      return j;
    }
    default: throw EvalError("cannot convert " + typeName(v) + " to JSON", p);
  }
}
void jsonToValue(const Json &j, Value &v) {
  auto ok = [](const Str &x) -> const Str & {
    if (x.find('\0') != Str::npos) throw EvalError("input string '" + replaceAll(x, Str(1, '\0'), "␀") + "' cannot be represented as Nix string because it contains null bytes");
    return x;
  };
  switch (j.kind) {
    case Json::Null: return v.mkNull();
    case Json::Bool: return v.mkBool(j.b);
    case Json::Int: return v.mkInt(j.i);
    case Json::Float: return v.mkFloat(j.d);
    case Json::String: return v.mkStr(ok(j.s));
    case Json::Array: {
      Value **l = allocList(j.a.size());
      for (size_t i = 0; i < j.a.size(); i++) jsonToValue(j.a[i], *(l[i] = newValue()));
      return v.mkList(l, j.a.size());
    }
    case Json::Object: {
      AttrsBuilder b;
      for (auto &[k, x] : j.o) jsonToValue(x, b.add(ok(k)));
      return b.into(v);
    }
  }
}
