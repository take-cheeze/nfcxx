// The evaluator of the Nix language (docs/notes/nix.md, "Evaluator"): a lazy tree walker over resolved variables.
// Values are 16 bytes and never freed: an evaluation is one short process.
#pragma once
#include <csignal>
#include <cstring>

#include "store.hpp"

using Sym = uint32_t;
Sym intern(std::string_view s);
const Str &symName(Sym s);

using Pos = uint32_t;   // 0: none; otherwise an offset in the text of all files read so far
struct PosInfo {
  Str file;   // empty for text that is not a file
  int line = 0, col = 0;
};
PosInfo posInfo(Pos p);
Str posStr(Pos p);

void *allocBytes(size_t n);   // zeroed

struct Expr;
struct ExprLambda;
struct Env;
struct Value;
struct Attrs;
struct PrimOp;

enum Tag : uint8_t { tThunk, tApp, tBlackhole, tInt, tFloat, tBool, tNull, tString, tPath, tAttrs, tList, tLambda, tPrimOp, tPrimOpApp };

struct Ctx {   // the store paths a string depends on, as sorted interned "path", "=drv" or "!out!drv"
  uint32_t n;
  Sym e[];
};
using CtxSet = std::set<Str>;
struct StrData {
  size_t len;
  const Ctx *ctx;
  char c[];
  std::string_view sv() const { return {c, len}; }
};
StrData *makeStr(std::string_view s, const Ctx *ctx = nullptr);
const Ctx *makeCtx(const CtxSet &s);

struct Value {
  uint64_t w = tNull;   // the tag, and 56 bits of a pointer or a size
  union {
    int64_t i;
    double d;
    void *p;
    StrData *s;
    Attrs *at;
    Value **l;
    Env *env;
  };
  Tag tag() const { return (Tag)(w & 0xff); }
  uint64_t aux() const { return w >> 8; }
  void set(Tag t, const void *aux, const void *ptr) { w = (uint64_t)(uintptr_t)aux << 8 | t, p = const_cast<void *>(ptr); }
  void mkInt(int64_t v) { w = tInt, i = v; }
  void mkFloat(double v) { w = tFloat, d = v; }
  void mkBool(bool v) { w = tBool, i = v; }
  void mkNull() { w = tNull, i = 0; }
  void mkStr(std::string_view v, const Ctx *c = nullptr) { w = tString, s = makeStr(v, c); }
  void mkStr(std::string_view v, const CtxSet &c) { w = tString, s = makeStr(v, c.empty() ? nullptr : makeCtx(c)); }
  void mkPath(std::string_view v) { w = tPath, s = makeStr(v); }
  void mkAttrs(Attrs *a) { w = tAttrs, at = a; }
  void mkList(Value **v, size_t n) { w = (uint64_t)n << 8 | tList, l = v; }
  void mkApp(Value *f, Value *a) { set(tApp, f, a); }
  size_t size() const { return aux(); }
  std::string_view sv() const { return s->sv(); }
  Expr *expr() const { return (Expr *)(uintptr_t)aux(); }
  ExprLambda *lambda() const { return (ExprLambda *)(uintptr_t)aux(); }
  Value *left() const { return (Value *)(uintptr_t)aux(); }
  Value *right() const { return (Value *)p; }
  PrimOp *prim() const { return (PrimOp *)p; }
  bool isFn() const { return tag() == tLambda || tag() == tPrimOp || tag() == tPrimOpApp; }
};
static_assert(sizeof(Value) == 16);

struct Attr {
  Sym name;
  Pos pos;
  Value *v;
};
struct Attrs {   // sorted by symbol
  uint32_t n;
  Pos pos;
  Attr a[];
  const Attr *find(Sym s) const {
    uint32_t lo = 0, hi = n;
    while (lo < hi) {
      uint32_t m = (lo + hi) / 2;
      if (a[m].name < s) lo = m + 1;
      else hi = m;
    }
    return lo < n && a[lo].name == s ? &a[lo] : nullptr;
  }
  std::vector<const Attr *> sorted() const;   // by name
};
Attrs *allocAttrs(size_t n);
struct Env {
  Env *up;
  Value *v[];
};
Env *allocEnv(size_t n);
inline Value *newValue() { return (Value *)allocBytes(sizeof(Value)); }
Value **allocList(size_t n);

struct AttrsBuilder {
  std::vector<Attr> a;
  Value &add(const Str &name) { Value *v = newValue(); v->mkNull(); a.push_back({intern(name), 0, v}); return *v; }
  void add(const Str &name, Value *v, Pos p = 0) { a.push_back({intern(name), p, v}); }
  void add(Sym name, Value *v, Pos p = 0) { a.push_back({name, p, v}); }
  Attrs *build();   // sorts; of equal names the first stays
  void into(Value &v) { v.mkAttrs(build()); }
};

struct EvalError : Error {
  Pos pos;
  Strs trace;
  bool debugged = false;   // the debugger has shown it
  EvalError(const Str &m, Pos p = 0) : Error(m), pos(p) {}
  Str full() const;
};
struct CatchableError : EvalError {   // throw and assert: what tryEval catches
  using EvalError::EvalError;
};

struct PrimOp {
  Str name;
  int arity;
  std::function<void(Value **args, Pos pos, Value &out)> fn;
};

// --- watching the evaluation: the debugger (repl.cpp), trace-function-calls and eval-profiler ---
struct Expr;
struct StaticEnv;
struct DebugFrame {
  DebugFrame *up;
  Expr *e;      // its names are those of scopeOf(e), in ENV
  Env *env;
  Str text;     // empty: not shown
  Pos pos;
};
extern bool debugging;                          // --debugger
extern DebugFrame *debugTop;
extern int tryDepth;                            // the calls of tryEval that are running
extern bool stepping;                           // the next frame that is shown stops the evaluation
void noteScope(Expr *e, StaticEnv *s);
StaticEnv *scopeOf(Expr *e);
void debugStop(EvalError *e, const Str &why);   // repl.cpp: for an error, or anywhere
void watchCalls();                              // as the settings say
void profileDone();
template <class F> void framed(Expr *e, Env *env, const Str &text, Pos pos, F f) {
  DebugFrame d{debugTop, e, env, text, pos};
  struct Pop {
    DebugFrame *was = debugTop;
    ~Pop() { debugTop = was; }
  } pop;
  debugTop = &d;
  if (stepping && !text.empty()) debugStop(nullptr, "");
  try {
    f();
  } catch (EvalError &x) {
    if (!x.debugged) x.debugged = true, debugStop(&x, "");
    throw;
  }
}
void checkUri(const Str &uri);                  // restrict-eval
void allowPath(const Str &p);

// --- expressions ---
struct ExprWith;
struct StaticEnv {
  ExprWith *with = nullptr;
  StaticEnv *up = nullptr;
  std::vector<std::pair<Sym, uint32_t>> vars;   // sorted
  const uint32_t *find(Sym s) const;
  void sort();
};
struct Expr {
  Pos pos = 0;
  virtual ~Expr() = default;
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

Expr *parseNix(const Str &text, const Str &file, const Str &baseDir, StaticEnv *senv);
StaticEnv *baseStatic();
Env *baseEnv();

// --- evaluation ---
void forceSlow(Value &v, Pos p);
inline void force(Value &v, Pos p = 0) { if (v.tag() <= tBlackhole) forceSlow(v, p); }
void forceDeep(Value &v);
void callFn(Value &f, size_t n, Value **args, Value &out, Pos p);
inline void callFn(Value &f, Value &a, Value &out, Pos p = 0) { Value *x = &a; callFn(f, 1, &x, out, p); }
Attrs *forceAttrs(Value &v, Pos p, const char *what = nullptr);
int64_t forceInt(Value &v, Pos p);
bool forceBool(Value &v, Pos p);
void forceList(Value &v, Pos p);
void forceFn(Value &v, Pos p);
std::string_view forceStr(Value &v, Pos p);
std::string_view forceStr(Value &v, CtxSet &ctx, Pos p);
Str forceStrNoCtx(Value &v, Pos p);
void addCtx(CtxSet &to, const StrData *s);
Str coerceStr(Value &v, CtxSet &ctx, Pos p, bool more = false, bool copy = true, bool canonPaths = true);
Str coercePath(Value &v, CtxSet &ctx, Pos p);   // an absolute path; paths in the context are built when needed
Str copyToStore(const Str &path);
bool eqValues(Value &a, Value &b, Pos p);
bool lessValues(Value &a, Value &b, Pos p);
bool isDerivation(Value &v);
Str typeName(Value &v, bool article = true);
void evalFile(const Str &path, Value &out);
void evalText(const Str &text, const Str &baseDir, Value &out);
Expr *parseLine(const Str &text, const Str &dir, StaticEnv *senv, bool &binds);   // for "nix repl"
void forgetFiles();   // evalFile() reads them again
extern volatile sig_atomic_t interrupted;   // set by "nix repl" when the user presses Control-C
// kind: 'p' path, 'd' deep, 'b' built output, of DRV or, when that is an output of a derivation itself, of "DRV!OUTPUT"
void parseDrvCtx(const Str &e, Str &drv, Str &output, char &kind);
inline Str outputCtx(const Str &ref, const Str &out) {   // the element for it
  size_t e = ref.rfind('!');
  return "!" + out + "!" + (e == Str::npos ? ref : outputCtx(ref.substr(0, e), ref.substr(e + 1)));
}
// builds what a string refers to (import from derivation), and gives it with the paths in place of their placeholders
Str realiseCtx(const CtxSet &ctx, Str s = "");
void checkAccess(const Str &path);    // pure evaluation reads the store only
bool mayRead(const Str &p);
Str printName(const Str &s);   // of an attribute, quoted where it must be
Str printValue(Value &v, int depth = 1000, bool drvAsPath = true);
Str printName(const Str &s);   // an attribute name, quoted if it has to be
Json toJson(Value &v, CtxSet &ctx, Pos p, bool copy = true);
// as builtins.toXML gives it. Without DEEP, what is not evaluated is shown so; PLACES: with the places in the source
Str toXmlText(Value &v, CtxSet &ctx, Pos p, bool deep, bool places);
void jsonToValue(const Json &j, Value &v);
void tomlToValue(const Str &text, Value &v);
void addPrimOp(AttrsBuilder &b, const Str &name, int arity, std::function<void(Value **, Pos, Value &)> fn);
void makeBuiltins();
Value &builtinsValue();
extern std::function<void(const StrSet &wanted)> buildPaths;   // "drv!out" or paths; set by build.cpp
int compareVersions(std::string_view a, std::string_view b);   // of packages: -1, 0 or 1
std::pair<Str, Str> splitName(const Str &s);                    // "NAME-1.2" into its name and version
Str xmlAttr(std::string_view s);                                // in quotes
Str locateFile(const Str &path);                                // a directory stands for its default.nix
const Str *virtualFile(const Str &path);                        // <nix/...>
inline constexpr size_t evalStackSize = (size_t)4 << 30;
