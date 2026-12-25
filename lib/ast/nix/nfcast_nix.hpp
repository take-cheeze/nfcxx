// nfcast-nix: the Nix language, the lazy member of the nfcast family (docs/notes/nfcast-nix.md).
//
//   nfcast::nix::Host host;                    // what the interpreter asks of its surroundings: files, messages, a store
//   nfcast::nix::State st(host);
//   nfcast::nix::Enter in(st);                 // st is this thread's interpreter until IN goes
//   nfcast::nix::setBuiltins();
//   nfcast::nix::Value v;
//   nfcast::nix::evalText("let xs = [ 1 (throw \"never\") ]; in builtins.head xs", "/", v);   // v: the integer 1
//
// A value is 16 bytes: a tag and what it holds. Three tags are for what is not evaluated yet: a thunk (an expression and its variables), an
// application, and a blackhole, which is a thunk that is being evaluated. force() puts the result in their place, so nothing is evaluated twice.
// All memory of a State is freed with it, and none before.
#pragma once
#include <csignal>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace nfcast::nix {

// --- text, files and JSON ---
using Str = std::string;
using Strs = std::vector<Str>;
using StrSet = std::set<Str>;
using StrMap = std::map<Str, Str>;

struct Error : std::runtime_error {
  using std::runtime_error::runtime_error;
};
[[noreturn]] void sysErr(const Str &what);

Strs splitStr(std::string_view s, char sep);        // keeps empty fields
Str joinStr(const Str &sep, const Strs &v);
Str trim(std::string_view s);
bool startsWith(std::string_view s, std::string_view p);
bool endsWith(std::string_view s, std::string_view p);
Str replaceAll(Str s, const Str &from, const Str &to);
Str readFile(const Str &path);
bool exists(const Str &path);   // lstat
bool isDir(const Str &path);
Str readLink(const Str &path);
Str canonPath(std::string_view path);   // lexical: no "." or "..", no trailing slash
Str baseName(std::string_view path);
Str dirName(std::string_view path);
Strs listDir(const Str &path);          // sorted
struct Json {
  enum Kind { Null, Bool, Int, Float, String, Array, Object } kind = Null;
  bool b = false;
  int64_t i = 0;
  double d = 0;
  Str s;
  std::vector<Json> a;
  std::map<Str, Json> o;
  Json() = default;
  Json(bool v) : kind(Bool), b(v) {}
  Json(int v) : kind(Int), i(v) {}
  Json(int64_t v) : kind(Int), i(v) {}
  Json(uint64_t v) : kind(Int), i((int64_t)v) {}
  Json(double v) : kind(Float), d(v) {}
  Json(const Str &v) : kind(String), s(v) {}
  Json(const char *v) : kind(String), s(v) {}
  static Json array() { Json j; j.kind = Array; return j; }
  static Json object() { Json j; j.kind = Object; return j; }
  Json &operator[](const Str &k);
  const Json *get(const Str &k) const;
  const Str &str(const Str &k) const;         // a string member that must exist
  Str strOr(const Str &k, const Str &def) const;
  void push(Json j) { kind = Array; a.push_back(std::move(j)); }
  Str dump(int indent = -1, int level = 0) const;
  static Json parse(std::string_view s);
  bool operator==(const Json &) const;
};
inline Json &Json::operator[](const Str &k) { if (kind == Null) kind = Object; return o[k]; }
inline const Json *Json::get(const Str &k) const { auto it = o.find(k); return it == o.end() ? nullptr : &it->second; }
inline bool Json::operator==(const Json &) const = default;
void jsonQuote(Str &out, std::string_view s);
Str jsonFloat(double d);

// --- values ---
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

// The names that the interpreter asks for: every State has them under the same numbers.
#define NFCAST_NIX_SYMBOLS(X) X(Name, "name") X(Type, "type") X(OutPath, "outPath") X(DrvPath, "drvPath") X(Functor, "__functor") X(ToString, "__toString") \
  X(Overrides, "__overrides") X(Value, "value") X(Key, "key") X(StartSet, "startSet") X(Operator, "operator") X(Success, "success") X(Builtins, "builtins")
enum KnownSym : Sym {
  noSym,
#define X(id, text) k##id,
  NFCAST_NIX_SYMBOLS(X)
#undef X
};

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
struct Env {
  Env *up;
  Value *v[];
};
Value *newValue();

struct AttrsBuilder {
  std::vector<Attr> a;
  Value &add(const Str &name) { Value *v = newValue(); v->mkNull(); a.push_back({intern(name), 0, v}); return *v; }
  void add(const Str &name, Value *v, Pos p = 0) { a.push_back({intern(name), p, v}); }
  void add(Sym name, Value *v, Pos p = 0) { a.push_back({name, p, v}); }
  Attrs *build();   // sorts; of equal names the first stays
  void into(Value &v) { v.mkAttrs(build()); }
};

// --- errors ---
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

// --- the interpreter ---
// What the language leaves to its surroundings. The defaults are those of a plain interpreter: all files can be read, and there is no store.
struct Host {
  virtual ~Host() = default;
  virtual void log(const Str &line);   // trace and warnings; on stderr
  virtual bool on(const char *setting);   // a boolean setting by its name in nix.conf, "show-trace", or "debugger"; false
  virtual Str text(const char *setting);  // one that is a text; ""
  virtual bool mayRead(const Str &path);          // true
  virtual void checkAccess(const Str &path);      // throws when it may not
  virtual const Str *virtualFile(const Str &path);   // the contents of a file that is not on the disk; null
  virtual Str copyPath(const Str &path);          // a path in a string: its name in the store. Throws
  virtual Str realise(const std::set<Str> &ctx, Str s);   // builds what S refers to and gives S with the paths of that; S
  virtual void fileContext(const Str &path, const Str &contents, std::set<Str> &ctx);   // what the text of a file refers to
  virtual void stopped(EvalError *e, const Str &why);   // the debugger: for an error, or anywhere
};

struct Owned {   // made with new, in the memory of the State, and destroyed with it
  Owned *before;
  Owned();
  Owned(const Owned &) = delete;
  virtual ~Owned() = default;
  static void *operator new(size_t n);
  static void operator delete(void *) {}
};
struct PrimOp : Owned {
  Str name;
  int arity;
  std::function<void(Value **args, Pos pos, Value &out)> fn;
  PrimOp(const Str &n, int a, std::function<void(Value **, Pos, Value &)> f) : name(n), arity(a), fn(std::move(f)) {}
};

struct StaticEnv;
struct DebugFrame {
  DebugFrame *up;
  Expr *e;      // its names are those of scopeOf(e), in ENV
  Env *env;
  Str text;     // empty: not shown
  Pos pos;
};
struct SrcText {
  Str file, text;
  uint32_t base;
  std::vector<uint32_t> lines = {};   // where each starts; made by the first posInfo()
};
struct Watch;   // of calls: State::watch()
[[noreturn]] void stackOverflow(Pos p);

struct State {
  Host &host;
  char *memory = nullptr, *memoryEnd = nullptr;   // the rest of the last chunk
  bool debugging = false, stepping = false;       // stepping: the next frame that is shown stops the evaluation
  Watch *watching = nullptr;
  int callDepth = 0, maxDepth = 10000;            // of calls, and values in values
  char *stackEnd = nullptr;                       // evaluation that comes below this address ends as "stack overflow"; null: is not looked at
  int tryDepth = 0;                               // the calls of tryEval that are running
  DebugFrame *debugTop = nullptr;
  std::vector<std::pair<void *, size_t>> chunks;
  Owned *owned = nullptr;
  std::vector<const Str *> names;
  std::unordered_map<std::string_view, Sym> symbols;
  std::vector<SrcText> sources;
  Pos nextBase = 1;
  std::unordered_map<Str, Value *> files;         // evaluated, by path
  std::unordered_map<Str, std::regex> regexes;
  std::unordered_map<Expr *, StaticEnv *> scopes;   // for the debugger only
  Value *builtins = nullptr;
  StaticEnv *scope = nullptr;                     // the outermost names, and their values
  Env *env = nullptr;

  explicit State(Host &h);
  ~State();
  State(const State &) = delete;
  // tells of each call (trace-function-calls), and looks HZ times a second which are running; 0: not
  void watch(bool trace, uint64_t hz);
  std::map<Str, uint64_t> samples() const;        // "OUTER;INNER" and how often it was seen
};
extern constinit thread_local State *interp;   // the one that this thread works with
struct Enter {
  State *was = interp;
  explicit Enter(State &s) { interp = &s; }
  ~Enter() { interp = was; }
  Enter(const Enter &) = delete;
};
extern volatile sig_atomic_t interrupted;   // for a signal handler: ends the evaluation
// While it lives, this thread's interpreter keeps to the stack that the thread has: evaluation that is too deep for it is an error like any other,
// SPARE bytes before the end. Does nothing on a stack that is not the thread's own (a coroutine's).
struct StackLimit {
  State *s = interp;
  char *was = s->stackEnd;
  explicit StackLimit(size_t spare = (size_t)256 << 10);
  ~StackLimit() { s->stackEnd = was; }
  StackLimit(const StackLimit &) = delete;
};
// runs F with this thread's interpreter on a stack of its own: lazy values are evaluated by recursion, as deep as the program makes them
inline void checkStack(State *s, Pos p) {
  if ((char *)__builtin_frame_address(0) < s->stackEnd) [[unlikely]] stackOverflow(p);
}
inline constexpr size_t evalStackSize = sizeof(void *) == 8 ? (size_t)(4ull << 30) : (size_t)256 << 20;
void onEvalStack(const std::function<void()> &f, size_t size = evalStackSize);

void *moreMemory(size_t n);
inline void *allocBytes(size_t n) {   // zeroed
  n = (n + 15) & ~(size_t)15;
  State *s = interp;
  if ((size_t)(s->memoryEnd - s->memory) < n) [[unlikely]] return moreMemory(n);
  void *r = s->memory;
  s->memory += n;
  return r;
}
inline void *Owned::operator new(size_t n) { return allocBytes(n); }
inline Owned::Owned() : before(interp->owned) { interp->owned = this; }
inline Value *newValue() { return (Value *)allocBytes(sizeof(Value)); }
inline Attrs *allocAttrs(size_t n) { return (Attrs *)allocBytes(sizeof(Attrs) + n * sizeof(Attr)); }
inline Env *allocEnv(size_t n) { return (Env *)allocBytes(sizeof(Env) + n * sizeof(Value *)); }
inline Value **allocList(size_t n) { return n ? (Value **)allocBytes(n * sizeof(Value *)) : nullptr; }

// --- the builtins ---
void addPrimOp(AttrsBuilder &b, const Str &name, int arity, std::function<void(Value **, Pos, Value &)> fn);
// makes the outermost scope: the builtins of the language and MORE, which count more. In it are, under their own names, those that Nix has so and
// those in PLAIN; all others have two underscores before it.
void setBuiltins(const AttrsBuilder &more = {}, const StrSet &plain = {});
inline Value &builtinsValue() { return *interp->builtins; }
inline StaticEnv *baseStatic() { return interp->scope; }
inline Env *baseEnv() { return interp->env; }
const Attr *needAttr(Attrs *at, Sym name, Pos p);   // throws when there is none
inline const Attr *needAttr(Attrs *at, const char *name, Pos p) { return needAttr(at, intern(name), p); }

// --- evaluation ---
void forceSlow(Value &v, Pos p);
inline void force(Value &v, Pos p = 0) { if (v.tag() <= tBlackhole) forceSlow(v, p); }
void forceDeep(Value &v);
void callFn(Value &f, size_t n, Value **args, Value &out, Pos p);
inline void callFn(Value &f, Value &a, Value &out, Pos p = 0) { Value *x = &a; callFn(f, 1, &x, out, p); }
Attrs *forceAttrs(Value &v, Pos p);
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
bool eqValues(Value &a, Value &b, Pos p);
bool lessValues(Value &a, Value &b, Pos p);
bool isDerivation(Value &v);
void evalFile(const Str &path, Value &out);
void evalText(const Str &text, const Str &baseDir, Value &out);
void forgetFiles();   // evalFile() reads them again
Str locateFile(const Str &path);                                // a directory stands for its default.nix

// --- values as text ---
Str typeName(Value &v, bool article = true);
Str printName(const Str &s);   // an attribute name, quoted if it has to be
Str printValue(Value &v, int depth = 1000, bool drvAsPath = true);
Json toJson(Value &v, CtxSet &ctx, Pos p, bool copy = true);
void jsonToValue(const Json &j, Value &v);
void tomlToValue(const Str &text, Value &v);
// as builtins.toXML gives it. Without DEEP, what is not evaluated is shown so; PLACES: with the places in the source
Str toXmlText(Value &v, CtxSet &ctx, Pos p, bool deep, bool places);
Str xmlAttr(std::string_view s);                                // in quotes
int compareVersions(std::string_view a, std::string_view b);   // of packages: -1, 0 or 1
std::pair<Str, Str> splitName(const Str &s);                    // "NAME-1.2" into its name and version

// --- string contexts: the store paths that a string depends on, as "path", "=drv" or "!out!drv" ---
// kind: 'p' path, 'd' deep, 'b' built output, of DRV or, when that is an output of a derivation itself, of "DRV!OUTPUT"
void parseDrvCtx(const Str &e, Str &drv, Str &output, char &kind);
inline Str outputCtx(const Str &ref, const Str &out) {   // the element for it
  size_t e = ref.rfind('!');
  return "!" + out + "!" + (e == Str::npos ? ref : outputCtx(ref.substr(0, e), ref.substr(e + 1)));
}

}  // namespace nfcast::nix
