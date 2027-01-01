// nfcast-rb: the interpreter of mrbbc's Path B IR (nfcast_rb.hpp; docs/notes/nfcast-rb.md).
//
// A module is parsed from its S-expression text, then each function becomes a tree of nodes (Expr, Stmt): an expression
// node returns its value as 64 bits (an int is kept sign-extended, a bool as 0 or 1, a pointer as its address), a statement
// runs and then tail-calls the statement after it. A function's statements are linked: an `if` is a branch to the first
// statement of one block or the other, a goto a link to its label's statement (Builder, "control flow").
//
// The interpreter runs any producer's IR of this shape, not only mrbbc's: tools/phpfe's PHP runs on it too (lib/poly's
// "php", docs/notes/poly.md). A process may load several modules (each eval of a script is one); each function runs in
// its own module. A `(let %r int (call int &"_setjmp" BUF))` (phpfe's try) arms BUF from a C frame that stays live while
// the call runs (setjmp_at, "setjmp" below), so that a longjmp to BUF comes back into the interpreted function.
//
// A raise in the runtime longjmps past the interpreter's frames (mrbrt.c's runtime_guard). The interpreter holds nothing
// that needs a destructor while it runs: a call's registers and slots are on the C stack (alloca), the arguments of a call
// in a fixed array, and the tree is built before the program starts.
#include "nfcast_rb.hpp"

#include <alloca.h>
#include <dlfcn.h>
#if NFCAST_RB_STATIC_CALLS
#include "nfcast_rb_static.hpp"
#endif

#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <climits>
#include <cstdint>
#include <map>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

namespace nfcast_rb {

using u64 = std::uint64_t;
using i64 = std::int64_t;

// A symbol of the host: in the process's global scope, else in the image that links the interpreter (an Android app's
// library is loaded RTLD_LOCAL, out of the global scope).
static void* host_sym(const char* name) {
  if (void* p = dlsym(RTLD_DEFAULT, name)) return p;
  static void* const self = [] {
    Dl_info info;
    return dladdr(reinterpret_cast<void*>(&host_sym), &info) && info.dli_fname
               ? dlopen(info.dli_fname, RTLD_NOW | RTLD_NOLOAD)
               : nullptr;
  }();
  return self ? dlsym(self, name) : nullptr;
}

// ---- S-expressions ----

struct Sx {
  enum Kind { List, Atom, Str } kind = Atom;
  char prefix = 0;  // for Str: '$' (a slot), '@' (a global), '&' (a function), or 0 (a plain string)
  std::string text;
  std::vector<Sx> kids;
  const std::string& head() const {
    static const std::string none;
    return kind == List && !kids.empty() && kids[0].kind == Atom ? kids[0].text : none;
  }
};

struct ParseError {
  std::string msg;
};

struct Reader {
  const std::string& s;
  std::size_t i = 0;
  explicit Reader(const std::string& text) : s(text) {}
  void skip() {
    while (i < s.size()) {
      if (s[i] == ';') {
        while (i < s.size() && s[i] != '\n') ++i;
      } else if (s[i] == ' ' || s[i] == '\n' || s[i] == '\t' || s[i] == '\r') {
        ++i;
      } else {
        break;
      }
    }
  }
  bool at_end() {
    skip();
    return i >= s.size();
  }
  std::string string_body() {
    // s[i] is the opening quote
    std::string out;
    ++i;
    while (i < s.size() && s[i] != '"') {
      char c = s[i++];
      if (c != '\\') {
        out += c;
        continue;
      }
      if (i >= s.size()) break;
      char e = s[i++];
      if (e >= '0' && e <= '7') {
        int v = e - '0';
        for (int k = 0; k < 2 && i < s.size() && s[i] >= '0' && s[i] <= '7'; ++k) v = v * 8 + (s[i++] - '0');
        out += static_cast<char>(v);
      } else if (e == 'n') {
        out += '\n';
      } else if (e == 't') {
        out += '\t';
      } else if (e == 'r') {
        out += '\r';
      } else if (e == 'x') {
        int v = 0;
        for (int k = 0; k < 2 && i < s.size() && std::isxdigit(static_cast<unsigned char>(s[i])); ++k) {
          char h = s[i++];
          v = v * 16 + (h <= '9' ? h - '0' : (h | 0x20) - 'a' + 10);
        }
        out += static_cast<char>(v);
      } else {
        out += e;
      }
    }
    if (i >= s.size()) throw ParseError{"unterminated string"};
    ++i;
    return out;
  }
  Sx read() {
    skip();
    if (i >= s.size()) throw ParseError{"unexpected end of the module"};
    Sx x;
    char c = s[i];
    if (c == '(') {
      ++i;
      x.kind = Sx::List;
      for (;;) {
        skip();
        if (i >= s.size()) throw ParseError{"unclosed list"};
        if (s[i] == ')') {
          ++i;
          break;
        }
        x.kids.push_back(read());
      }
      return x;
    }
    if (c == ')') throw ParseError{"unexpected )"};
    if (c == '"') {
      x.kind = Sx::Str;
      x.text = string_body();
      return x;
    }
    if ((c == '$' || c == '@' || c == '&') && i + 1 < s.size() && s[i + 1] == '"') {
      ++i;
      x.kind = Sx::Str;
      x.prefix = c;
      x.text = string_body();
      return x;
    }
    std::size_t start = i;
    while (i < s.size() && s[i] != ' ' && s[i] != '\n' && s[i] != '\t' && s[i] != '\r' && s[i] != '(' && s[i] != ')') ++i;
    x.text = s.substr(start, i - start);
    return x;
  }
};

// ---- types ----

// How a value of a type is kept in 64 bits. F64: a double, as its bits.
enum class Rep : std::uint8_t { Void, Bool, S8, U8, S16, U16, S32, U32, W64, F64 };

struct Ty {
  Rep rep = Rep::W64;
  std::uint32_t size = 8, align = 8;
};

static inline u64 norm(Rep r, u64 v) {
  switch (r) {
    case Rep::Void: return 0;
    case Rep::Bool: return (v & 0xff) != 0;
    case Rep::S8: return static_cast<u64>(static_cast<i64>(static_cast<std::int8_t>(v)));
    case Rep::U8: return v & 0xff;
    case Rep::S16: return static_cast<u64>(static_cast<i64>(static_cast<std::int16_t>(v)));
    case Rep::U16: return v & 0xffff;
    case Rep::S32: return static_cast<u64>(static_cast<i64>(static_cast<std::int32_t>(v)));
    case Rep::U32: return v & 0xffffffffu;
    case Rep::W64: case Rep::F64: return v;
  }
  return v;
}

static double f64_of(u64 v) {
  double d;
  std::memcpy(&d, &v, 8);
  return d;
}
static u64 bits_of_f64(double d) {
  u64 v;
  std::memcpy(&v, &d, 8);
  return v;
}

static bool is_signed(Rep r) { return r == Rep::S8 || r == Rep::S16 || r == Rep::S32 || r == Rep::W64; }

static unsigned bits_of(Rep r) {
  switch (r) {
    case Rep::Bool: case Rep::S8: case Rep::U8: return 8;
    case Rep::S16: case Rep::U16: return 16;
    case Rep::S32: case Rep::U32: return 32;
    default: return 64;
  }
}

// ---- the tree ----

struct Fn;
struct Module;
struct SetjmpStmt;
struct SjCtx;

struct Frame {
  u64* regs;
  unsigned char* slots;
  u64 ret = 0;
  SetjmpStmt* sj_pending = nullptr;  // the _setjmp statement that handed control back to run_from
  SjCtx* sj = nullptr;               // the live C frames that armed this call's jmp_bufs, innermost first
};

struct Expr {
  virtual ~Expr() = default;
  virtual u64 eval(Frame& f) = 0;
};

// A statement does its work and then runs the statement that follows it (its `next`, or an arm of a branch) by a tail
// call, so a run of statements is a chain of jumps, not a loop of calls. The chain ends at a backward goto, which returns
// its target to exec_top's loop, and at a return or the function's end, which return null. Builder links a function's
// statements so, the `if`s flattened into branches and a forward goto into the links that lead to it ("control flow" in
// Builder). The tail calls need the compiler's sibling-call optimization (-O2, or -foptimize-sibling-calls, which
// scripts/nfcast-rb-build.rb passes); without it a run is a recursion, as deep as the statements between two backward
// gotos.
// Every statement's work is a step: a function of this one type, so the step of one statement can tail-call the step of the
// next with [[clang::musttail]] (NFCAST_RB_TAIL), which clang requires to be a jump. A virtual exec could not be: its callee's
// implicit `this` (Stmt*) differs from the caller's (the derived type), and clang rejects that signature.
// Clang guarantees the tail calls; GCC has no such attribute, so there they rest on -foptimize-sibling-calls.
#if defined(__clang__)
#define NFCAST_RB_TAIL [[clang::musttail]]
#else
#define NFCAST_RB_TAIL
#endif
struct Stmt;
using StepFn = Stmt* (*)(Stmt*, Frame&);
struct Stmt {
  Stmt* next = nullptr;
  StepFn step;
  explicit Stmt(StepFn s) : step(s) {}
  virtual ~Stmt() = default;
};

struct Fn {
  std::string name;
  Ty ret;
  std::vector<Ty> params;
  bool raw_params = true;  // every parameter is a 64-bit word: the arguments need no normalization
  unsigned nregs = 0;
  std::size_t slots_size = 0;
  // the slots zeroed on entry, (offset, size): every slot but the register frame and the GC record, which mrbbc_gc_enter
  // sets (pathb-c-emit.rb's rule)
  std::vector<std::pair<std::size_t, std::size_t>> zero;
  std::vector<std::unique_ptr<Stmt>> nodes;  // the statements, owned
  Stmt* entry = nullptr;                      // the first statement, or null for an empty body
  void* compiled = nullptr;                   // the compiled body (use_compiled), or null
  void* osr = nullptr;  // the compiled continuation from a loop header (on-stack replacement, nfcast_rb_osr.inc), or null
  void* tramp = nullptr;                      // the trampoline into this function, once one is handed out
  int method_id = -1;                         // N of a method body mrb_mN (set_enter_hook), -1 for any other function
  Module* mod = nullptr;                      // the module the function is of (its statistics and hooks)
};

struct Module {
  std::vector<std::unique_ptr<Fn>> fns;
  std::unordered_map<std::string, Fn*> by_name;
  std::vector<std::unique_ptr<unsigned char[]>> storage;  // the globals and the data
  std::unordered_map<std::string, void*> globals;
  Stats stats;
  std::uint64_t hook_every = 0, hook_count = 0;
  void (*hook)(Module*, void*) = nullptr;
  void* hook_data = nullptr;
  void (*enter)(int, const std::uint64_t*, int, void*) = nullptr;  // set_enter_hook
  void* enter_data = nullptr;
  void* so = nullptr;
};

// ---- calls ----

// The host's functions and objects by name: host_sym, or the static build's table (NFCAST_RB_STATIC_CALLS,
// nfcast_rb_static.hpp), as a wasm host has no dynamic symbols
static void* host_symbol(const std::string& name) {
#if NFCAST_RB_STATIC_CALLS
  const StaticSym* sym = static_symbol(name.c_str());
  return sym ? sym->addr : nullptr;
#else
  return host_sym(name.c_str());
#endif
}

static u64 call_native(void* p, const u64* a, int n) {
  using F = u64 (*)(u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64);
  // Every argument is of the integer class (a pointer, an integer or a bool; the module has no floating-point argument), so
  // the call passes 16 words: the callee reads the ones it takes, in the registers and stack slots the ABI gives them.
  using F6 = u64 (*)(u64, u64, u64, u64, u64, u64);
  if (n <= 6) {
    u64 v[6] = {0, 0, 0, 0, 0, 0};
    for (int i = 0; i < n; ++i) v[i] = a[i];
    return reinterpret_cast<F6>(p)(v[0], v[1], v[2], v[3], v[4], v[5]);
  }
  u64 w[16] = {0};
  for (int i = 0; i < n; ++i) w[i] = a[i];
  return reinterpret_cast<F>(p)(w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9], w[10], w[11], w[12], w[13],
                                w[14], w[15]);
}

// The loop that runs a function's statements: a chain of them runs until a backward goto (a Goto node, the one place a
// loop goes round) returns its target, or the function returns (null). Every other transfer is a link that Builder set.
// A _setjmp statement returns kSetjmp with itself in f.sj_pending: the rest of the call runs from setjmp_at.
static void setjmp_at(Frame& f, SetjmpStmt* st);
struct Marker final : Stmt {
  Marker() : Stmt(&run) {}
  static Stmt* run(Stmt*, Frame&) { return nullptr; }
};
static Marker g_setjmp_marker;
static Stmt* const kSetjmp = &g_setjmp_marker;

static void run_from(Frame& f, Stmt* s) {
  while (s) {
    s = s->step(s, f);
    if (s == kSetjmp) {
      setjmp_at(f, f.sj_pending);
      return;
    }
  }
}

static void exec_top(Fn* fn, Frame& f) { run_from(f, fn->entry); }

static u64 call_fn(Fn* fn, const u64* a, int n) {
  Module* m = fn->mod;
  if (fn->compiled) {
    ++m->stats.compiled_calls;
    return norm(fn->ret.rep, call_native(fn->compiled, a, n));
  }
  ++m->stats.interpreted_calls;
  if (m->hook_every && ++m->hook_count >= m->hook_every) {
    m->hook_count = 0;
    m->hook(m, m->hook_data);
    if (fn->compiled) return call_fn(fn, a, n);
  }
  if (m->enter && fn->method_id >= 0) m->enter(fn->method_id, a, n, m->enter_data);
  Frame f;
  f.regs = static_cast<u64*>(alloca(sizeof(u64) * (fn->nregs ? fn->nregs : 1)));
  f.slots = static_cast<unsigned char*>(alloca(fn->slots_size + 16));
  f.slots = reinterpret_cast<unsigned char*>((reinterpret_cast<std::uintptr_t>(f.slots) + 15) & ~std::uintptr_t{15});
  for (const auto& z : fn->zero) std::memset(f.slots + z.first, 0, z.second);
  int np = n < static_cast<int>(fn->params.size()) ? n : static_cast<int>(fn->params.size());
  if (fn->raw_params) {
    for (int i = 0; i < np; ++i) f.regs[i] = a[i];
  } else {
    for (int i = 0; i < np; ++i) f.regs[i] = norm(fn->params[i].rep, a[i]);
  }
  exec_top(fn, f);
  return norm(fn->ret.rep, f.ret);
}

// The trampolines: C function pointers into the interpreter, one per module function whose address the C code gets.
// NFCAST_RB_TRAMPOLINES sets how many (each is a function of its own, so more cost compile time): a World takes about four a
// module, and nfcpoly's Ruby, which loads a module per new snippet, builds with more (scripts/setup-poly-rb.rb).
#ifndef NFCAST_RB_TRAMPOLINES
#define NFCAST_RB_TRAMPOLINES 2048
#endif
constexpr int kTramps = NFCAST_RB_TRAMPOLINES;
static Fn* g_tramp_fn[kTramps];
static int g_tramps_used = 0;

template <int K>
static u64 tramp(u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5, u64 a6, u64 a7) {
  const u64 a[8] = {a0, a1, a2, a3, a4, a5, a6, a7};
  Fn* fn = g_tramp_fn[K];
  return call_fn(fn, a, static_cast<int>(fn->params.size() < 8 ? fn->params.size() : 8));
}

using TrampFn = u64 (*)(u64, u64, u64, u64, u64, u64, u64, u64);
template <int... K>
static constexpr std::array<TrampFn, sizeof...(K)> make_tramps(std::integer_sequence<int, K...>) {
  return {&tramp<K>...};
}
static const std::array<TrampFn, kTramps> g_tramps = make_tramps(std::make_integer_sequence<int, kTramps>{});

#if NFCAST_RB_STATIC_CALLS
// A wasm host calls a function pointer with its exact signature, so the static build has trampolines of each signature a
// module function given to C has on an ILP32 host: N word (i32) parameters, and no result or a word. A rescue or protected
// body, void(void *), is most of them (NFCAST_RB_TRAMPOLINES); each module's dispatchers (mrbbc_user_yield, mrbbc_user_call
// and _kw: 4, 5 and 6 words, no result), which a World routes to, one each (a quarter as many); 16 of each other kind.
using W32 = std::uint32_t;
constexpr int kTrampsSmall = kTramps / 4 > 16 ? kTramps / 4 : 16;
static constexpr int tramps_of(int n, bool r) { return !r && n >= 4 ? kTrampsSmall : 16; }
static Fn* g_tramp_small_fn[2][7][kTrampsSmall];
static int g_tramps_small_used[2][7];
template <int N, bool R, int K, std::size_t... I>
static auto tramp_w_impl(std::index_sequence<I...>) {
  return +[](typename std::conditional<true, W32, decltype(I)>::type... w) -> typename std::conditional<R, W32, void>::type {
    const u64 a[N > 0 ? N : 1] = {static_cast<u64>(w)...};
    Fn* fn = N == 1 && !R ? g_tramp_fn[K] : g_tramp_small_fn[R][N][K];
    u64 v = call_fn(fn, a, N);
    if constexpr (R) return static_cast<W32>(v);
    else (void)v;
  };
}
template <int N, bool R, int K>
static void* tramp_w() {
  return reinterpret_cast<void*>(tramp_w_impl<N, R, K>(std::make_index_sequence<N>{}));
}
template <int N, bool R, int... K>
static std::array<void*, sizeof...(K)> make_tramps_w(std::integer_sequence<int, K...>) {
  return {tramp_w<N, R, K>()...};
}
template <int N, bool R>
static void* tramp_small(int k) {
  static const std::array<void*, tramps_of(N, R)> t =
      make_tramps_w<N, R>(std::make_integer_sequence<int, tramps_of(N, R)>{});
  return t[k];
}
static void* tramp_small_of(int n, bool r, int k) {
  static void* (*const table[2][7])(int) = {
      {&tramp_small<0, false>, &tramp_small<1, false>, &tramp_small<2, false>, &tramp_small<3, false>,
       &tramp_small<4, false>, &tramp_small<5, false>, &tramp_small<6, false>},
      {&tramp_small<0, true>, &tramp_small<1, true>, &tramp_small<2, true>, &tramp_small<3, true>, &tramp_small<4, true>,
       &tramp_small<5, true>, &tramp_small<6, true>}};
  return table[r][n](k);
}
static const std::array<void*, kTramps> g_tramps_p = make_tramps_w<1, false>(std::make_integer_sequence<int, kTramps>{});
#endif

static void* tramp_of(Fn* fn) {
  if (fn->tramp) return fn->tramp;
  if (g_tramps_used >= kTramps) {
    std::fprintf(stderr, "nfcast-rb: more than %d functions are called from C\n", kTramps);
    std::abort();
  }
#if NFCAST_RB_STATIC_CALLS
  {
    bool words = fn->params.size() <= 6 && (fn->ret.rep == Rep::Void || fn->ret.size <= 4);
    for (const Ty& t : fn->params) words = words && t.size <= 4 && t.rep != Rep::F64;
    if (!words) {
      std::fprintf(stderr, "nfcast-rb: %s, whose address C takes, is not of word parameters (6 at most) and result\n",
                   fn->name.c_str());
      std::abort();
    }
    const int n = static_cast<int>(fn->params.size());
    const bool r = fn->ret.rep != Rep::Void;
    if (n == 1 && !r) {
      g_tramp_fn[g_tramps_used] = fn;
      fn->tramp = g_tramps_p[g_tramps_used++];
      return fn->tramp;
    }
    int& used = g_tramps_small_used[r][n];
    if (used >= tramps_of(n, r)) {
      std::fprintf(stderr, "nfcast-rb: more than %d functions of %s's signature are called from C\n", tramps_of(n, r),
                   fn->name.c_str());
      std::abort();
    }
    g_tramp_small_fn[r][n][used] = fn;
    fn->tramp = tramp_small_of(n, r, used++);
  }
#else
  g_tramp_fn[g_tramps_used] = fn;
  fn->tramp = reinterpret_cast<void*>(g_tramps[g_tramps_used++]);
#endif
  return fn->tramp;
}

// ---- expression nodes ----
//
// Each is `final`: a statement node that holds one by value (SetRegT<E> and the others below) calls its eval directly,
// and the compiler inlines it, so the commonest statements run as one dispatch.

struct Const final : Expr {
  u64 v;
  explicit Const(u64 x) : v(x) {}
  u64 eval(Frame&) override { return v; }
};
struct Reg final : Expr {
  unsigned i;
  explicit Reg(unsigned r) : i(r) {}
  u64 eval(Frame& f) override { return f.regs[i]; }
};
struct SlotAddr final : Expr {
  std::size_t off;
  explicit SlotAddr(std::size_t o) : off(o) {}
  u64 eval(Frame& f) override { return reinterpret_cast<u64>(f.slots + off); }
};
struct FnAddr final : Expr {
  Fn* fn;
  explicit FnAddr(Fn* x) : fn(x) {}
  u64 eval(Frame&) override { return reinterpret_cast<u64>(fn->compiled ? fn->compiled : tramp_of(fn)); }
};
struct Offset final : Expr {
  std::unique_ptr<Expr> base;
  i64 k;
  Offset(std::unique_ptr<Expr> b, i64 n) : base(std::move(b)), k(n) {}
  u64 eval(Frame& f) override { return base->eval(f) + static_cast<u64>(k); }
};
// (offset %r k) and (offset $"slot" k), the common shapes
struct RegOffset final : Expr {
  unsigned r;
  i64 k;
  RegOffset(unsigned reg, i64 n) : r(reg), k(n) {}
  u64 eval(Frame& f) override { return f.regs[r] + static_cast<u64>(k); }
};
struct OffsetDyn final : Expr {
  std::unique_ptr<Expr> base, k;
  OffsetDyn(std::unique_ptr<Expr> b, std::unique_ptr<Expr> n) : base(std::move(b)), k(std::move(n)) {}
  u64 eval(Frame& f) override { return base->eval(f) + k->eval(f); }
};
// any other expression, called through its vtable: the fallback of the statement templates
struct Dyn final : Expr {
  std::unique_ptr<Expr> x;
  explicit Dyn(std::unique_ptr<Expr> e) : x(std::move(e)) {}
  u64 eval(Frame& f) override { return x->eval(f); }
};

// (iconv T A): A's value normalized for T
struct Conv final : Expr {
  Rep r;
  std::unique_ptr<Expr> a;
  Conv(Rep rep, std::unique_ptr<Expr> x) : r(rep), a(std::move(x)) {}
  u64 eval(Frame& f) override { return norm(r, a->eval(f)); }
};

static u64 load_rep(Rep r, const void* p) {
  switch (r) {
    case Rep::Bool: case Rep::U8: return *static_cast<const std::uint8_t*>(p);
    case Rep::S8: return norm(r, *static_cast<const std::uint8_t*>(p));
    case Rep::S16: case Rep::U16: { std::uint16_t v; std::memcpy(&v, p, 2); return norm(r, v); }
    case Rep::S32: case Rep::U32: { std::uint32_t v; std::memcpy(&v, p, 4); return norm(r, v); }
    default: { u64 v; std::memcpy(&v, p, 8); return v; }
  }
}
static void store_rep(Rep r, void* p, u64 v) {
  switch (r) {
    case Rep::Bool: case Rep::S8: case Rep::U8: { std::uint8_t b = static_cast<std::uint8_t>(v); std::memcpy(p, &b, 1); break; }
    case Rep::S16: case Rep::U16: { std::uint16_t b = static_cast<std::uint16_t>(v); std::memcpy(p, &b, 2); break; }
    case Rep::S32: case Rep::U32: { std::uint32_t b = static_cast<std::uint32_t>(v); std::memcpy(p, &b, 4); break; }
    default: std::memcpy(p, &v, 8); break;
  }
}

struct Load final : Expr {
  Rep r;
  std::unique_ptr<Expr> addr;
  Load(Rep rep, std::unique_ptr<Expr> a) : r(rep), addr(std::move(a)) {}
  u64 eval(Frame& f) override { return load_rep(r, reinterpret_cast<const void*>(addr->eval(f))); }
};
struct Load64RegOff final : Expr {  // (load long|ptr (offset %r k))
  unsigned reg;
  i64 k;
  Load64RegOff(unsigned r, i64 n) : reg(r), k(n) {}
  u64 eval(Frame& f) override {
    u64 v;
    std::memcpy(&v, reinterpret_cast<const void*>(f.regs[reg] + static_cast<u64>(k)), 8);
    return v;
  }
};

struct LoadSlot64 final : Expr {  // (load long|ptr ADDR) where ADDR is a constant offset into the frame's slots
  std::size_t off;
  explicit LoadSlot64(std::size_t o) : off(o) {}
  u64 eval(Frame& f) override {
    u64 v;
    std::memcpy(&v, f.slots + off, 8);
    return v;
  }
};

struct LoadAbs64 final : Expr {  // (load long|ptr ADDR), ADDR a constant (a global's field)
  u64 addr;
  explicit LoadAbs64(u64 a) : addr(a) {}
  u64 eval(Frame&) override {
    u64 v;
    std::memcpy(&v, reinterpret_cast<const void*>(addr), 8);
    return v;
  }
};

// An operand read in place, without a call of a node: a register, a constant, a slot's address, a 64-bit word loaded
// from a slot, a constant address or a register plus a constant; anything else is an expression node (E).
struct Opnd {
  enum Kind : std::uint8_t { R, K, S, LS, LA, LR, E } k = K;
  unsigned r = 0;  // LR: the register
  u64 v = 0;
  std::unique_ptr<Expr> e;
  static u64 word(u64 a) {
    u64 w;
    std::memcpy(&w, reinterpret_cast<const void*>(a), 8);
    return w;
  }
  u64 get(Frame& f) const {
    if (k <= S) {
      // without a branch on the kind: a constant is v, a slot's address v past the slots, a register the word at v
      u64 x = v + (k == S ? reinterpret_cast<u64>(f.slots) : 0);
      return k == R ? f.regs[v] : x;
    }
    switch (k) {
      case LS: return word(reinterpret_cast<u64>(f.slots) + v);
      case LA: return word(v);
      case LR: return word(f.regs[r] + v);
      default: return e->eval(f);
    }
  }
};

struct LoadInd64 final : Expr {  // (load long|ptr A), A an operand (a loaded pointer)
  Opnd a;
  explicit LoadInd64(Opnd x) : a(std::move(x)) {}
  u64 eval(Frame& f) override { return Opnd::word(a.get(f)); }
};

enum class Op : std::uint8_t { Add, Sub, Mul, Shl, Shr, And, Or, Xor, Eq, Ne, Lt, Le, Gt, Ge, Div, Rem };

struct Bin final : Expr {
  Op op;
  Rep r;      // the operands' type
  bool sgn;   // signed comparison or shift
  std::unique_ptr<Expr> a, b;
  Bin(Op o, Rep rep, bool s, std::unique_ptr<Expr> x, std::unique_ptr<Expr> y)
      : op(o), r(rep), sgn(s), a(std::move(x)), b(std::move(y)) {}
  u64 eval(Frame& f) override {
    u64 x = a->eval(f), y = b->eval(f);
    switch (op) {
      case Op::Add: return norm(r, x + y);
      case Op::Sub: return norm(r, x - y);
      case Op::Mul: return norm(r, x * y);
      case Op::Shl: return norm(r, x << (y & 63));
      case Op::Shr: {
        unsigned n = static_cast<unsigned>(y & 63);
        if (sgn) return norm(r, static_cast<u64>(static_cast<i64>(x) >> n));
        u64 mask = bits_of(r) == 64 ? ~u64{0} : ((u64{1} << bits_of(r)) - 1);
        return norm(r, (x & mask) >> n);
      }
      case Op::And: return x & y;
      case Op::Or: return x | y;
      case Op::Xor: return norm(r, x ^ y);
      case Op::Eq: return x == y;
      case Op::Ne: return x != y;
      case Op::Div: case Op::Rem: {
        // cdiv and crem: the IR's checked division, whose divisor the lowered code has tested (0, and -1 for the
        // smallest signed integer, take the runtime's path); the compiled code traps where this aborts
        u64 mask = bits_of(r) == 64 ? ~u64{0} : ((u64{1} << bits_of(r)) - 1);
        if ((y & mask) == 0 || (sgn && static_cast<i64>(y) == -1 && x == norm(r, u64{1} << (bits_of(r) - 1)))) {
          std::fprintf(stderr, "nfcast-rb: %s out of range\n", op == Op::Div ? "cdiv" : "crem");
          std::abort();
        }
        if (sgn) {
          i64 a = static_cast<i64>(x), b = static_cast<i64>(y);
          return norm(r, static_cast<u64>(op == Op::Div ? a / b : a % b));
        }
        return norm(r, op == Op::Div ? (x & mask) / (y & mask) : (x & mask) % (y & mask));
      }
      default: break;
    }
    bool lt, eq = x == y;
    if (sgn) {
      lt = static_cast<i64>(x) < static_cast<i64>(y);
    } else {
      u64 mask = bits_of(r) == 64 ? ~u64{0} : ((u64{1} << bits_of(r)) - 1);
      lt = (x & mask) < (y & mask);
    }
    switch (op) {
      case Op::Lt: return lt;
      case Op::Le: return lt || eq;
      case Op::Gt: return !lt && !eq;
      case Op::Ge: return !lt;
      default: return 0;
    }
  }
};

// One node class per operator and operand shape (the general Bin above is the fallback): no switch at run time, and a
// constant right operand read from the node.
template <Op O>
static inline u64 apply(Rep r, bool sgn, u64 x, u64 y) {
  if constexpr (O == Op::Add) return norm(r, x + y);
  else if constexpr (O == Op::Sub) return norm(r, x - y);
  else if constexpr (O == Op::Mul) return norm(r, x * y);
  else if constexpr (O == Op::Shl) return norm(r, x << (y & 63));
  else if constexpr (O == Op::Shr) {
    unsigned n = static_cast<unsigned>(y & 63);
    if (sgn) return norm(r, static_cast<u64>(static_cast<i64>(x) >> n));
    u64 mask = bits_of(r) == 64 ? ~u64{0} : ((u64{1} << bits_of(r)) - 1);
    return norm(r, (x & mask) >> n);
  } else if constexpr (O == Op::Xor) return norm(r, x ^ y);
  else if constexpr (O == Op::And) return x & y;
  else if constexpr (O == Op::Or) return x | y;
  else if constexpr (O == Op::Eq) return x == y;
  else if constexpr (O == Op::Ne) return x != y;
  else if constexpr (O == Op::Lt) return sgn ? static_cast<i64>(x) < static_cast<i64>(y) : x < y;
  else if constexpr (O == Op::Le) return sgn ? static_cast<i64>(x) <= static_cast<i64>(y) : x <= y;
  else if constexpr (O == Op::Gt) return sgn ? static_cast<i64>(x) > static_cast<i64>(y) : x > y;
  else return sgn ? static_cast<i64>(x) >= static_cast<i64>(y) : x >= y;
}
template <Op O>
struct BinT final : Expr {
  Rep r;
  bool sgn;
  std::unique_ptr<Expr> a, b;
  BinT(Rep rep, bool s, std::unique_ptr<Expr> x, std::unique_ptr<Expr> y)
      : r(rep), sgn(s), a(std::move(x)), b(std::move(y)) {}
  u64 eval(Frame& f) override {
    u64 x = a->eval(f);
    return apply<O>(r, sgn, x, b->eval(f));
  }
};
template <Op O>
struct BinRK final : Expr {  // a register and a constant
  Rep r;
  bool sgn;
  unsigned reg;
  u64 k;
  BinRK(Rep rep, bool s, unsigned g, u64 c) : r(rep), sgn(s), reg(g), k(c) {}
  u64 eval(Frame& f) override { return apply<O>(r, sgn, f.regs[reg], k); }
};
template <Op O>
struct BinRR final : Expr {  // two registers
  Rep r;
  bool sgn;
  unsigned ra, rb;
  BinRR(Rep rep, bool s, unsigned a, unsigned b) : r(rep), sgn(s), ra(a), rb(b) {}
  u64 eval(Frame& f) override { return apply<O>(r, sgn, f.regs[ra], f.regs[rb]); }
};

template <Op O>
struct BinOO final : Expr {  // two operands read in place
  Rep r;
  bool sgn;
  Opnd a, b;
  BinOO(Rep rep, bool s, Opnd x, Opnd y) : r(rep), sgn(s), a(std::move(x)), b(std::move(y)) {}
  u64 eval(Frame& f) override {
    u64 x = a.get(f);
    return apply<O>(r, sgn, x, b.get(f));
  }
};

// (eq long (and long X (const long 1)) (const long 1)): the small-integer test of a value, the commonest compare
struct LowBitSet final : Expr {
  std::unique_ptr<Expr> x;
  explicit LowBitSet(std::unique_ptr<Expr> e) : x(std::move(e)) {}
  u64 eval(Frame& f) override { return x->eval(f) & 1; }
};
struct LowBitR final : Expr {  // the same test of a register
  unsigned r;
  explicit LowBitR(unsigned reg) : r(reg) {}
  u64 eval(Frame& f) override { return f.regs[r] & 1; }
};
struct LowBitRR final : Expr {  // (eq (and (and %a %b) 1) 1): both operands of an integer operator small integers
  unsigned a, b;
  LowBitRR(unsigned x, unsigned y) : a(x), b(y) {}
  u64 eval(Frame& f) override { return f.regs[a] & f.regs[b] & 1; }
};

// The Floats of the word layouts (mrb_lower.cpp's flt_inline): doubles, which the IR converts from integers (i2f), adds,
// subtracts, multiplies, divides and compares (lt.f, le.f), loads from a Float object and passes to the runtime
// (mrbbc_flt_box).
enum class FOp : std::uint8_t { Add, Sub, Mul, Div, Lt, Le, Eq, Ne };  // Eq, Ne: phpfe's float paths
template <FOp O>
struct FBin final : Expr {
  std::unique_ptr<Expr> a, b;
  FBin(std::unique_ptr<Expr> x, std::unique_ptr<Expr> y) : a(std::move(x)), b(std::move(y)) {}
  u64 eval(Frame& f) override {
    double x = f64_of(a->eval(f)), y = f64_of(b->eval(f));
    if constexpr (O == FOp::Add) return bits_of_f64(x + y);
    else if constexpr (O == FOp::Sub) return bits_of_f64(x - y);
    else if constexpr (O == FOp::Mul) return bits_of_f64(x * y);
    else if constexpr (O == FOp::Div) return bits_of_f64(x / y);
    else if constexpr (O == FOp::Lt) return x < y;
    else if constexpr (O == FOp::Eq) return x == y;
    else if constexpr (O == FOp::Ne) return x != y;
    else return x <= y;
  }
};
struct I2F final : Expr {  // (i2f double X): X is an integer, kept sign-extended (an unsigned one is below 2^63 here)
  std::unique_ptr<Expr> x;
  explicit I2F(std::unique_ptr<Expr> e) : x(std::move(e)) {}
  u64 eval(Frame& f) override { return bits_of_f64(static_cast<double>(static_cast<i64>(x->eval(f)))); }
};

struct F2I final : Expr {  // (cf2i long X): the truncation of a double that fits a long; any other aborts, as the IR's trap
  std::unique_ptr<Expr> x;
  explicit F2I(std::unique_ptr<Expr> e) : x(std::move(e)) {}
  u64 eval(Frame& f) override {
    double d = f64_of(x->eval(f));
    if (!(d >= -9223372036854775808.0 && d < 9223372036854775808.0)) std::abort();
    return static_cast<u64>(static_cast<i64>(d));
  }
};

constexpr int kMaxArgs = 16;

struct CallMod final : Expr {  // a call of a module function
  Fn* fn;
  std::vector<Opnd> args;
  u64 eval(Frame& f) override {
    u64 a[kMaxArgs];
    int n = static_cast<int>(args.size());
    for (int i = 0; i < n; ++i) a[i] = args[i].get(f);
    return call_fn(fn, a, n);
  }
};
struct CallExt final : Expr {  // a call of a C function (the runtime), the general form
  void* p;
  Rep r;
  std::vector<Opnd> args;
  u64 eval(Frame& f) override {
    u64 a[kMaxArgs];
    int n = static_cast<int>(args.size());
    for (int i = 0; i < n; ++i) a[i] = args[i].get(f);
    return norm(r, call_native(p, a, n));
  }
};
template <std::size_t>
using Word = u64;
// A call of a C function of N arguments, all of the integer class, through a pointer of its own arity, whose result is
// normalized as an R (W64 also for void: no normalization).
template <int N, Rep R>
struct CallExtN final : Expr {
  void* p = nullptr;
  std::array<Opnd, N> a;
  template <std::size_t... I>
  u64 invoke(const u64* v, std::index_sequence<I...>) {
    return reinterpret_cast<u64 (*)(Word<I>...)>(p)(v[I]...);
  }
  u64 eval(Frame& f) override {
    u64 v[N > 0 ? N : 1];
    for (int i = 0; i < N; ++i) v[i] = a[i].get(f);  // in order: an argument can be a call
    return norm(R, invoke(v, std::make_index_sequence<N>{}));
  }
};
// A call of a C function that takes or returns a double: the integer-class arguments go in the integer registers and the
// doubles in the floating-point ones, each in order (System V on x86-64 and AArch64), so the call passes 6 words and 8
// doubles. The builder refuses a call that would need the stack.
struct CallExtF final : Expr {
  void* p;
  Rep r;
  std::vector<std::unique_ptr<Expr>> args;
  std::vector<bool> is_f;
  u64 eval(Frame& f) override {
    u64 w[6] = {0, 0, 0, 0, 0, 0};
    double d[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    int nw = 0, nd = 0;
    for (std::size_t i = 0; i < args.size(); ++i) {
      u64 v = args[i]->eval(f);
      if (is_f[i]) d[nd++] = f64_of(v);
      else w[nw++] = v;
    }
    if (r == Rep::F64) {
      using G = double (*)(u64, u64, u64, u64, u64, u64, double, double, double, double, double, double, double, double);
      return bits_of_f64(reinterpret_cast<G>(p)(w[0], w[1], w[2], w[3], w[4], w[5], d[0], d[1], d[2], d[3], d[4], d[5], d[6],
                                                d[7]));
    }
    using G = u64 (*)(u64, u64, u64, u64, u64, u64, double, double, double, double, double, double, double, double);
    return norm(r, reinterpret_cast<G>(p)(w[0], w[1], w[2], w[3], w[4], w[5], d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7]));
  }
};

#if NFCAST_RB_STATIC_CALLS
// A call of a host function through its thunk in the static table, which converts the words to its parameters' types and
// its result back (doubles as their bits)
struct CallThunk final : Expr {
  u64 (*call)(const u64*);
  Rep r;
  std::vector<Opnd> args;
  u64 eval(Frame& f) override {
    u64 a[kMaxArgs > 0 ? kMaxArgs : 1];
    for (std::size_t i = 0; i < args.size(); ++i) a[i] = args[i].get(f);  // in order: an argument can be a call
    return norm(r, call(a));
  }
};
#endif

// ---- statement nodes ----
//
// The commonest statements are templates over the expression they evaluate, held by value (`E` is one of the final
// expression nodes above, Dyn for any other): the statement and its expression are one call.

template <class E>
struct SetRegT final : Stmt {  // (let %r E), (set %r E)
  unsigned i;
  E e;
  SetRegT(E&& x, unsigned r) : Stmt(&run), i(r), e(std::move(x)) {}
  static Stmt* run(Stmt* s, Frame& f) {
    auto* self = static_cast<SetRegT*>(s);
    f.regs[self->i] = self->e.E::eval(f);
    NFCAST_RB_TAIL return self->next->step(self->next, f);
  }
};
template <class E>
struct EvalT final : Stmt {  // (eval E)
  E e;
  explicit EvalT(E&& x) : Stmt(&run), e(std::move(x)) {}
  static Stmt* run(Stmt* s, Frame& f) {
    auto* self = static_cast<EvalT*>(s);
    self->e.E::eval(f);
    NFCAST_RB_TAIL return self->next->step(self->next, f);
  }
};
template <class E>
struct StoreSlotT final : Stmt {  // (store long|ptr|double ADDR E), ADDR a constant offset into the frame's slots
  std::size_t off;
  E e;
  StoreSlotT(E&& x, std::size_t o) : Stmt(&run), off(o), e(std::move(x)) {}
  static Stmt* run(Stmt* s, Frame& f) {
    auto* self = static_cast<StoreSlotT*>(s);
    u64 v = self->e.E::eval(f);
    std::memcpy(f.slots + self->off, &v, 8);
    NFCAST_RB_TAIL return self->next->step(self->next, f);
  }
};
template <class E>
struct StoreRegOffT final : Stmt {  // (store long|ptr|double (offset %r k) E)
  unsigned reg;
  i64 k;
  E e;
  StoreRegOffT(E&& x, unsigned r, i64 n) : Stmt(&run), reg(r), k(n), e(std::move(x)) {}
  static Stmt* run(Stmt* s, Frame& f) {
    auto* self = static_cast<StoreRegOffT*>(s);
    u64 v = self->e.E::eval(f);
    std::memcpy(reinterpret_cast<void*>(f.regs[self->reg] + static_cast<u64>(self->k)), &v, 8);
    NFCAST_RB_TAIL return self->next->step(self->next, f);
  }
};
struct Store final : Stmt {
  Rep r;
  std::unique_ptr<Expr> addr, val;
  Store(Rep rep, std::unique_ptr<Expr> a, std::unique_ptr<Expr> v)
      : Stmt(&run), r(rep), addr(std::move(a)), val(std::move(v)) {}
  static Stmt* run(Stmt* s, Frame& f) {
    auto* self = static_cast<Store*>(s);
    u64 v = self->val->eval(f);
    store_rep(self->r, reinterpret_cast<void*>(self->addr->eval(f)), v);
    NFCAST_RB_TAIL return self->next->step(self->next, f);
  }
};
// (if C (then ...) (else ...)): the arms are the first statements of the blocks, or where an empty one leads
struct Branch : Stmt {
  Stmt* then_ = nullptr;
  Stmt* else_ = nullptr;
  explicit Branch(StepFn s) : Stmt(s) {}
};
template <class E>
struct BranchT final : Branch {
  E e;
  explicit BranchT(E&& x) : Branch(&run), e(std::move(x)) {}
  static Stmt* run(Stmt* s, Frame& f) {
    auto* self = static_cast<BranchT*>(s);
    Stmt* arm = self->e.E::eval(f) ? self->then_ : self->else_;
    NFCAST_RB_TAIL return arm->step(arm, f);
  }
};
// (let %r E) (if %r ...): the register set and the branch taken in one statement
template <class E>
struct SetBranchT final : Branch {
  unsigned i;
  E e;
  SetBranchT(E&& x, unsigned r) : Branch(&run), i(r), e(std::move(x)) {}
  static Stmt* run(Stmt* s, Frame& f) {
    auto* self = static_cast<SetBranchT*>(s);
    u64 v = self->e.E::eval(f);
    f.regs[self->i] = v;
    Stmt* arm = v ? self->then_ : self->else_;
    NFCAST_RB_TAIL return arm->step(arm, f);
  }
};
template <class E, class C>
struct LoadBranchT final : Branch {
  unsigned i;
  E e;
  C c;
  LoadBranchT(E&& x, C&& y, unsigned r) : Branch(&run), i(r), e(std::move(x)), c(std::move(y)) {}
  static Stmt* run(Stmt* s, Frame& f) {
    auto* self = static_cast<LoadBranchT*>(s);
    f.regs[self->i] = self->e.E::eval(f);
    Stmt* arm = self->c.C::eval(f) ? self->then_ : self->else_;
    NFCAST_RB_TAIL return arm->step(arm, f);
  }
};
static bool osr_back_edge(Fn* fn, int label, Frame& f);

// A backward goto: the statement through which every loop goes round, back to exec_top. (A forward goto is no statement:
// Builder::jump links the statements before it to its label.) It is the loop's back-edge, where the call can move to
// compiled code (osr_back_edge): then the call is over here.
struct Goto final : Stmt {
  Stmt* to = nullptr;
  Fn* fn = nullptr;
  int label = 0;  // Builder's number of the label
  Goto() : Stmt(&run) {}
  static Stmt* run(Stmt* s, Frame& f) {
    auto* self = static_cast<Goto*>(s);
    return osr_back_edge(self->fn, self->label, f) ? nullptr : self->to;
  }
};
// Where a function's statements run out: it returns. Every link that would lead nowhere leads here.
struct End final : Stmt {
  End() : Stmt(&run) {}
  static Stmt* run(Stmt*, Frame&) { return nullptr; }
};
static End g_end;
struct Return final : Stmt {
  std::unique_ptr<Expr> x;  // null for (return)
  Return() : Stmt(&run) {}
  static Stmt* run(Stmt* s, Frame& f) {
    auto* self = static_cast<Return*>(s);
    if (self->x) f.ret = self->x->eval(f);
    return nullptr;
  }
};

// ---- setjmp ----
//
// (let %r int (call int &"_setjmp" BUF)): setjmp must run in a C frame that is live when the runtime longjmps to BUF, so
// the statement does not call it. It returns to run_from (kSetjmp), and setjmp_at arms BUF in a frame of its own
// (sj_frame), which then runs the rest of the call: %r is 0 there at first, and the value passed to longjmp when the
// runtime jumps back. One such frame owns each buffer of the call. A buffer armed again (a try in a loop, or phprt's
// handler of the same depth, whose jmp_bufs are an array by depth) is armed again in its owner frame, reached by a
// longjmp to the frame's own `rearm`: the frames above it are dropped (their buffers belong to handlers deeper than this
// one, which are popped by now), so a loop around a try does not grow the C stack. The interpreter's frames hold nothing
// that needs a destructor, so a longjmp may drop them.
struct SetjmpStmt final : Stmt {
  unsigned reg = 0;
  std::unique_ptr<Expr> buf;
  SetjmpStmt() : Stmt(&run) {}
  static Stmt* run(Stmt* s, Frame& f) {
    f.sj_pending = static_cast<SetjmpStmt*>(s);
    return kSetjmp;
  }
};

// _setjmp and _longjmp on a buffer of words, declared here and not through <setjmp.h>: nfcxx's gcc back end declares
// _setjmp so itself (EDG's exceptions run on it) in the C it makes, which glibc's declaration would contradict. A
// jmp_buf is 200 bytes on x86-64 and 312 on AArch64.
extern "C" {
__attribute__((returns_twice)) int _setjmp(long* env);
[[noreturn]] void _longjmp(long* env, int val);
}

struct SjCtx {
  void* buf;
  SjCtx* outer;
  SetjmpStmt* volatile cur;  // the statement whose _setjmp armed buf last (read again after a longjmp)
  alignas(16) long rearm[48];
};

[[gnu::noinline]] static void sj_frame(Frame& f, SetjmpStmt* st, void* buf) {
  SjCtx c;
  c.buf = buf;
  c.outer = f.sj;
  c.cur = st;
  f.sj = &c;
  _setjmp(c.rearm);  // a later _setjmp of the same buffer comes back here (c.cur is its statement)
  f.sj = &c;        // the frames above this one are gone (a longjmp to rearm or to buf dropped them)
  int r = _setjmp(static_cast<long*>(c.buf));
  f.sj = &c;
  SetjmpStmt* cur = c.cur;
  f.regs[cur->reg] = norm(Rep::S32, static_cast<u64>(static_cast<i64>(r)));
  run_from(f, cur->next);
}

static void setjmp_at(Frame& f, SetjmpStmt* st) {
  void* buf = reinterpret_cast<void*>(st->buf->eval(f));
  for (SjCtx* c = f.sj; c; c = c->outer)
    if (c->buf == buf) {
      c->cur = st;
      _longjmp(c->rearm, 1);
    }
  sj_frame(f, st, buf);
}

// The expression types a statement template is made for: the statement takes the expression node out of the tree into
// itself when it is one of them (special), and wraps it in Dyn otherwise.
template <class... T>
struct Types {};
#define NFCAST_RB_OPS(N) N<Op::Add>, N<Op::Sub>, N<Op::Mul>, N<Op::And>, N<Op::Or>, N<Op::Eq>, N<Op::Ne>, N<Op::Lt>, \
                         N<Op::Le>, N<Op::Gt>, N<Op::Ge>, N<Op::Shl>, N<Op::Shr>, N<Op::Xor>
#define NFCAST_RB_CALLS_OF(R) CallExtN<0, R>, CallExtN<1, R>, CallExtN<2, R>, CallExtN<3, R>, CallExtN<4, R>, \
    CallExtN<5, R>, CallExtN<6, R>
#define NFCAST_RB_CALLS CallMod, NFCAST_RB_CALLS_OF(Rep::W64), NFCAST_RB_CALLS_OF(Rep::Bool), NFCAST_RB_CALLS_OF(Rep::S32)
using AnyExpr = Types<Const, Reg, SlotAddr, LoadSlot64, Load64RegOff, LoadAbs64, LoadInd64, RegOffset, LowBitR, LowBitRR,
                      NFCAST_RB_OPS(BinRK), NFCAST_RB_OPS(BinRR), NFCAST_RB_OPS(BinOO), NFCAST_RB_CALLS>;
using CallExpr = Types<NFCAST_RB_CALLS>;
using ValueExpr = Types<Const, Reg, SlotAddr, LoadSlot64, Load64RegOff, LoadAbs64, LoadInd64, RegOffset, NFCAST_RB_OPS(BinRR)>;
using CondExpr = Types<Reg, LowBitR, LowBitRR, NFCAST_RB_OPS(BinRK), NFCAST_RB_OPS(BinRR), NFCAST_RB_OPS(BinOO),
                       NFCAST_RB_CALLS>;
// (let %r (load ...)) (if C ...) where C reads %r: the load and the test in one statement (LoadBranchT)
using LoadExpr = Types<LoadSlot64, Load64RegOff>;
using TestExpr = Types<LowBitR, LowBitRR, NFCAST_RB_OPS(BinRK), NFCAST_RB_OPS(BinRR)>;
#undef NFCAST_RB_OPS
#undef NFCAST_RB_CALLS
#undef NFCAST_RB_CALLS_OF

// The dispatch over a list of node types is a fold that stops at the first match, not a recursion over the list: a
// list has some 70 types, past the instantiation depth some compilers allow (EDG's, when nfcxx builds the interpreter
// for lib/poly's PHP backend).
template <template <class> class S, class T, class... A>
static std::unique_ptr<Stmt> special_one(std::unique_ptr<Expr>& e, A... a) {
  if (auto* p = dynamic_cast<T*>(e.get())) return std::make_unique<S<T>>(std::move(*p), a...);
  return nullptr;
}
template <template <class> class S, class... Ts, class... A>
static std::unique_ptr<Stmt> special(Types<Ts...>, std::unique_ptr<Expr>& e, A... a) {
  std::unique_ptr<Stmt> r;
  (void)(... || static_cast<bool>(r = special_one<S, Ts>(e, a...)));
  if (!r) r = std::make_unique<S<Dyn>>(Dyn(std::move(e)), a...);
  return r;
}

// the statement S<E, C> when E and C are of the types listed, or null (and E and C untouched)
template <template <class, class> class S, class E, class C, class... A>
static std::unique_ptr<Stmt> special_c_one(E& e, std::unique_ptr<Expr>& c, A... a) {
  if (auto* p = dynamic_cast<C*>(c.get())) return std::make_unique<S<E, C>>(std::move(e), std::move(*p), a...);
  return nullptr;
}
template <template <class, class> class S, class E, class... Cs, class... A>
static std::unique_ptr<Stmt> special_c(Types<Cs...>, E& e, std::unique_ptr<Expr>& c, A... a) {
  std::unique_ptr<Stmt> r;
  (void)(... || static_cast<bool>(r = special_c_one<S, E, Cs>(e, c, a...)));
  return r;
}
template <template <class, class> class S, class T, class CL, class... A>
static std::unique_ptr<Stmt> special2_one(CL cl, std::unique_ptr<Expr>& e, std::unique_ptr<Expr>& c, A... a) {
  if (auto* p = dynamic_cast<T*>(e.get())) return special_c<S, T>(cl, *p, c, a...);
  return nullptr;
}
template <template <class, class> class S, class... Ts, class CL, class... A>
static std::unique_ptr<Stmt> special2(Types<Ts...>, CL cl, std::unique_ptr<Expr>& e, std::unique_ptr<Expr>& c, A... a) {
  std::unique_ptr<Stmt> r;
  (void)(... || static_cast<bool>(r = special2_one<S, Ts>(cl, e, c, a...)));
  return r;
}

// ---- building the tree ----

static bool is_reg(const Sx& x) { return x.kind == Sx::Atom && x.text.size() > 1 && x.text[0] == '%'; }

struct Builder {
  Module& m;
  Fn* fn = nullptr;
  std::map<std::string, std::size_t> slot_off;
  std::unordered_map<unsigned, unsigned> reg_map;
  // registers the function defines once, by a let of a constant address in its slots: each use is that address, and
  // the let itself is dropped (the IR computes most slot addresses this way, one register per access)
  std::unordered_map<std::string, int> defs;
  std::unordered_map<std::string, int> uses;  // the reads of each register
  std::unordered_map<std::string, std::size_t> slot_reg;
  std::unordered_map<std::string, Sx> const_reg;  // registers defined once by a constant expression: that expression
  std::unordered_map<std::string, bool> dbl_reg;  // the registers of type double (their lets)
  // ILP32: the module's (layout ...) has 4-byte longs and pointers (mrbbc_lower --pointer=4, a wasm32 host)
  bool ilp32 = false;
  explicit Builder(Module& mod) : m(mod) {}

  [[noreturn]] void fail(const std::string& what) { throw ParseError{fn ? fn->name + ": " + what : what}; }

  Ty type(const Sx& t) {
    Ty r;
    if (t.kind == Sx::Atom) {
      const std::string& s = t.text;
      if (s == "void") return {Rep::Void, 0, 1};
      if (s == "bool") return {Rep::Bool, 1, 1};
      if (s == "char" || s == "signed_char") return {Rep::S8, 1, 1};
      if (s == "unsigned_char") return {Rep::U8, 1, 1};
      if (s == "short") return {Rep::S16, 2, 2};
      if (s == "unsigned_short") return {Rep::U16, 2, 2};
      if (s == "int") return {Rep::S32, 4, 4};
      if (s == "unsigned_int" || s == "unsigned") return {Rep::U32, 4, 4};
      if (ilp32 && s == "long") return {Rep::S32, 4, 4};
      if (ilp32 && s == "unsigned_long") return {Rep::U32, 4, 4};
      if (s == "long" || s == "long_long" || s == "unsigned_long" || s == "unsigned_long_long") return {Rep::W64, 8, 8};
      if (s == "double") return {Rep::F64, 8, 8};
      fail("unsupported type " + s);
    }
    const std::string& h = t.head();
    if (h == "ptr" || h == "struct") return ilp32 ? Ty{Rep::U32, 4, 4} : Ty{Rep::W64, 8, 8};  // a struct (MV): by address only
    if (h == "const" && t.kids.size() == 2) return type(t.kids[1]);
    if (h == "array" && t.kids.size() == 3) {
      Ty e = type(t.kids[2]);
      std::uint32_t n = static_cast<std::uint32_t>(std::strtoul(t.kids[1].text.c_str(), nullptr, 10));
      return {Rep::W64, e.size * n, e.align};
    }
    fail("unsupported type " + h);
  }

  unsigned reg_index(const Sx& x) {
    if (!is_reg(x)) fail("expected a register, got " + x.text);
    // the IR's register numbers are sparse (a parameter can be %90000): each function numbers its own densely, the
    // parameters first, in order
    unsigned name = static_cast<unsigned>(std::strtoul(x.text.c_str() + 1, nullptr, 10));
    auto [it, fresh] = reg_map.try_emplace(name, fn->nregs);
    if (fresh) ++fn->nregs;
    return it->second;
  }

  Fn* module_fn(const std::string& name) {
    auto it = m.by_name.find(name);
    return it == m.by_name.end() ? nullptr : it->second;
  }

  void count_defs(const Sx& x) {
    if (x.kind != Sx::List) return;
    const std::string& h = x.head();
    if ((h == "let" || h == "set") && x.kids.size() >= 3 && x.kids[1].kind == Sx::Atom) ++defs[x.kids[1].text];
    if (h == "let" && x.kids.size() == 4 && x.kids[2].kind == Sx::Atom && x.kids[2].text == "double") dbl_reg[x.kids[1].text] = true;
    for (const Sx& k : x.kids) count_defs(k);
  }

  // the constant offset into the slots that the address expression X is, or -1
  long long slot_const(const Sx& x) {
    if (x.kind == Sx::Str && x.prefix == '$') {
      auto it = slot_off.find(x.text);
      return it == slot_off.end() ? -1 : static_cast<long long>(it->second);
    }
    if (is_reg(x)) {
      auto it = slot_reg.find(x.text);
      return it == slot_reg.end() ? -1 : static_cast<long long>(it->second);
    }
    if (x.head() == "offset" && x.kids.size() == 3 && x.kids[2].kind == Sx::Atom && x.kids[2].text[0] != '%') {
      long long b = slot_const(x.kids[1]);
      if (b < 0) return -1;
      long long k = std::strtoll(x.kids[2].text.c_str(), nullptr, 10);
      return b + k >= 0 ? b + k : -1;
    }
    return -1;
  }

  // ---- the function's statements rewritten before the nodes are made ----
  //
  // 1. A register the function defines once, by a let of a constant address in its slots, is that address at each use;
  //    the let goes (slot_reg). So does one defined once by a constant expression (const_reg), and an `if` on a constant
  //    keeps only the block it takes (branch).
  // 2. A register defined once and read once, by a statement of the same block after its let, is replaced by its
  //    expression there, and the let goes: (let %a (and %x 1)) (let %b (eq %a 1)) (if %b ...) is
  //    (if (eq (and %x 1) 1) ...), whose test is one node. The expression is evaluated later than the let would have, but
  //    before anything else that statement does: it may read memory only if neither that statement nor one in between
  //    calls anything, and call only if it moves to the very next statement, which reads no memory and calls nothing else.
  //    Only lets and sets that do not write the registers it reads may be in between.

  // the kept statements move down over the folded ones, so a long body is rewritten in linear time
  void fold_slots(std::vector<Sx>& xs, std::size_t from) {
    std::size_t kept = from;
    for (std::size_t i = from; i < xs.size(); ++i) {
      Sx& x = xs[i];
      if (x.head() == "let" && x.kids.size() == 4 && defs[x.kids[1].text] == 1) {
        if (long long c = slot_const(x.kids[3]); c >= 0) {
          slot_reg[x.kids[1].text] = static_cast<std::size_t>(c);
          continue;
        }
        if (constant(x.kids[3])) {
          const_reg[x.kids[1].text] = x.kids[3];
          continue;
        }
      }
      if (x.head() == "if")
        for (std::size_t k = 2; k < x.kids.size(); ++k) fold_slots(x.kids[k].kids, 1);
      if (kept != i) xs[kept] = std::move(x);
      ++kept;
    }
    if (kept < xs.size()) xs.erase(xs.begin() + static_cast<std::ptrdiff_t>(kept), xs.end());
  }

  bool constant(const Sx& x) {
    if (x.kind != Sx::List) return is_reg(x) && const_reg.count(x.text);
    if (x.head() == "const" || x.head() == "null") return true;
    if (x.head() == "load" || x.head() == "call" || x.head() == "offset" || x.head() == "cdiv" || x.head() == "crem")
      return false;
    if (!movable(x, false, false)) return false;
    for (std::size_t k = 2; k < x.kids.size(); ++k)
      if (!constant(x.kids[k])) return false;
    return true;
  }

  void count_uses(const Sx& x) {
    if (x.kind == Sx::Atom) {
      if (is_reg(x)) ++uses[x.text];
      return;
    }
    if (x.kind != Sx::List) return;
    const std::string& h = x.head();
    if (h == "params" || h == "slot") return;
    std::size_t from = (h == "let" || h == "set") ? 2 : 1;
    for (std::size_t k = from; k < x.kids.size(); ++k) count_uses(x.kids[k]);
  }

  // the parts of statement Y that it evaluates before it does anything else
  static std::vector<Sx*> evaluated(Sx& y) {
    const std::string& h = y.head();
    std::vector<Sx*> out;
    if (h == "if" && y.kids.size() >= 2) out.push_back(&y.kids[1]);
    if (h == "let" && y.kids.size() == 4) out.push_back(&y.kids[3]);
    if (h == "set" && y.kids.size() == 3) out.push_back(&y.kids[2]);
    if ((h == "eval" || h == "return") && y.kids.size() == 2) out.push_back(&y.kids[1]);
    if (h == "store" && y.kids.size() == 4) {
      out.push_back(&y.kids[2]);
      out.push_back(&y.kids[3]);
    }
    return out;
  }
  static int occurrences(const Sx& x, const std::string& r) {
    if (x.kind == Sx::Atom) return x.text == r;
    int n = 0;
    for (const Sx& k : x.kids) n += occurrences(k, r);
    return n;
  }
  // (call T &"_setjmp" ...) (or setjmp): armed by SetjmpStmt, never called as a function
  static bool is_setjmp_call(const Sx& x) {
    return x.kind == Sx::List && x.head() == "call" && x.kids.size() == 4 && x.kids[2].kind == Sx::Str &&
           x.kids[2].prefix == '&' && (x.kids[2].text == "_setjmp" || x.kids[2].text == "setjmp");
  }
  static bool calls_setjmp(const Sx& x) {
    if (is_setjmp_call(x)) return true;
    if (x.kind != Sx::List) return false;
    for (const Sx& k : x.kids)
      if (calls_setjmp(k)) return true;
    return false;
  }
  static bool has_head(const Sx& x, const char* h) {
    if (x.kind != Sx::List) return false;
    if (x.head() == h) return true;
    for (const Sx& k : x.kids)
      if (has_head(k, h)) return true;
    return false;
  }
  // an expression the substitution may move: operators, constants, addresses, registers; loads and calls if allowed
  static bool movable(const Sx& x, bool loads, bool calls) {
    if (x.kind != Sx::List) return true;
    const std::string& h = x.head();
    if (h == "const" || h == "null") return true;
    std::size_t from = 2;  // past the head and the type
    if (h == "offset") {
      from = 1;
    } else if (h == "load") {
      if (!loads) return false;
    } else if (h == "call") {
      if (!calls) return false;
      from = 3;
    } else {
      static const char* const ops[] = {"wadd", "wsub", "wmul", "wshl", "cshl", "cshr", "and", "or", "xor", "eq", "ne",
                                        "lt.s", "le.s", "gt.s", "ge.s", "lt.u", "le.u", "gt.u", "ge.u", "i2f", "fadd",
                                        "fsub", "fmul", "fdiv", "lt.f", "le.f"};
      if (std::find_if(std::begin(ops), std::end(ops), [&](const char* o) { return h == o; }) == std::end(ops)) return false;
    }
    for (std::size_t k = from; k < x.kids.size(); ++k)
      if (!movable(x.kids[k], loads, calls)) return false;
    return true;
  }
  static void replace(Sx& x, const std::string& r, const Sx& e) {
    if (x.kind == Sx::Atom && x.text == r) {
      x = e;
      return;
    }
    for (Sx& k : x.kids) replace(k, r, e);
  }
  bool substitute_into(const Sx& x, Sx& y) {
    const std::string& r = x.kids[1].text;
    std::vector<Sx*> parts = evaluated(y);
    int n = 0;
    bool loads = false, calls = false;
    for (Sx* p : parts) {
      n += occurrences(*p, r);
      loads = loads || has_head(*p, "load");
      calls = calls || has_head(*p, "call");
    }
    if (n != 1 || !movable(x.kids[3], !calls, !calls && !loads)) return false;
    for (Sx* p : parts) replace(*p, r, x.kids[3]);
    return true;
  }
  // the let at xs[i] into the statement that reads its register: the next one, or a later one past lets and sets that do
  // not write what its expression reads (nor call anything, if it loads; it may not call)
  // gone[j]: statement j was substituted into a later one (substitute removes them all at once)
  bool substitute_at(std::vector<Sx>& xs, const std::vector<char>& gone, std::size_t i) {
    const Sx& x = xs[i];
    if (x.head() != "let" || x.kids.size() != 4 || !is_reg(x.kids[1])) return false;
    if (calls_setjmp(x.kids[3])) return false;  // a _setjmp stays a statement of its own (SetjmpStmt)
    const std::string& r = x.kids[1].text;
    if (defs[r] != 1 || uses[r] != 1) return false;
    const Sx& e = x.kids[3];
    bool e_loads = has_head(e, "load"), e_calls = has_head(e, "call");
    bool next = true;  // y is the statement right after xs[i]
    for (std::size_t j = i + 1; j < xs.size(); ++j) {
      if (gone[j]) continue;
      Sx& y = xs[j];
      if (occurrences(y, r) > 0) return (next || !e_calls) && substitute_into(xs[i], y);
      next = false;
      const std::string& h = y.head();
      if (e_calls || !((h == "let" && y.kids.size() == 4) || (h == "set" && y.kids.size() == 3))) return false;
      if (occurrences(e, y.kids[1].text) > 0 || (e_loads && has_head(y, "call"))) return false;
    }
    return false;
  }
  void substitute(std::vector<Sx>& xs, std::size_t from) {
    for (std::size_t i = from; i < xs.size(); ++i)
      if (xs[i].head() == "if")
        for (std::size_t k = 2; k < xs[i].kids.size(); ++k) substitute(xs[i].kids[k].kids, 1);
    std::vector<char> gone(xs.size(), 0);
    std::vector<std::size_t> before;  // the statements kept before i, to retry the nearest after a removal
    for (std::size_t i = from; i < xs.size();) {
      if (gone[i]) {
        ++i;
      } else if (substitute_at(xs, gone, i)) {
        gone[i] = 1;
        if (before.empty()) {
          ++i;
        } else {
          i = before.back();
          before.pop_back();
        }
      } else {
        before.push_back(i);
        ++i;
      }
    }
    std::size_t kept = from;
    for (std::size_t i = from; i < xs.size(); ++i) {
      if (gone[i]) continue;
      if (kept != i) xs[kept] = std::move(xs[i]);
      ++kept;
    }
    if (kept < xs.size()) xs.erase(xs.begin() + static_cast<std::ptrdiff_t>(kept), xs.end());
  }

  // ---- expressions ----

  std::unique_ptr<Expr> expr(const Sx& x) {
    if (x.kind == Sx::Atom) {
      if (is_reg(x)) {
        auto it = slot_reg.find(x.text);
        if (it != slot_reg.end()) return std::make_unique<SlotAddr>(it->second);
        if (auto k = const_reg.find(x.text); k != const_reg.end()) return expr(k->second);
        return std::make_unique<Reg>(reg_index(x));
      }
      fail("unexpected atom " + x.text);
    }
    if (x.kind == Sx::Str) {
      if (x.prefix == '$') {
        auto it = slot_off.find(x.text);
        if (it == slot_off.end()) fail("unknown slot " + x.text);
        return std::make_unique<SlotAddr>(it->second);
      }
      if (x.prefix == '@') {
        auto it = m.globals.find(x.text);
        if (it != m.globals.end()) return std::make_unique<Const>(reinterpret_cast<u64>(it->second));
        // a global the module does not declare is the host's (an undeclared extern, as the emitter takes it)
        void* p = host_symbol(x.text);
        if (!p) fail("unknown global " + x.text);
        m.globals[x.text] = p;
        return std::make_unique<Const>(reinterpret_cast<u64>(p));
      }
      if (x.prefix == '&') {
        if (Fn* f = module_fn(x.text)) return std::make_unique<FnAddr>(f);
        void* p = host_symbol(x.text);
        if (!p) fail("unresolved function " + x.text);
        return std::make_unique<Const>(reinterpret_cast<u64>(p));
      }
      fail("unexpected string");
    }
    const std::string& h = x.head();
    if (h == "const" && x.kids.size() == 3) {
      Ty t = type(x.kids[1]);
      const std::string& v = x.kids[2].text;
      if (t.rep == Rep::F64) return std::make_unique<Const>(bits_of_f64(std::strtod(v.c_str(), nullptr)));
      u64 bits = v[0] == '-' ? static_cast<u64>(std::strtoll(v.c_str(), nullptr, 10)) : std::strtoull(v.c_str(), nullptr, 10);
      if (v == "true") bits = 1;
      if (v == "false") bits = 0;
      return std::make_unique<Const>(norm(t.rep, bits));
    }
    if (h == "null" && x.kids.size() == 2) return std::make_unique<Const>(0);  // (null TYPE): a null pointer
    if (h == "offset" && x.kids.size() == 3) {
      if (long long c = slot_const(x); c >= 0) return std::make_unique<SlotAddr>(static_cast<std::size_t>(c));
      const Sx& k = x.kids[2];
      if (k.kind == Sx::Atom && k.text[0] != '%') {
        i64 n = std::strtoll(k.text.c_str(), nullptr, 10);
        const Sx& b = x.kids[1];
        if (b.kind == Sx::Str && b.prefix == '$') {
          auto it = slot_off.find(b.text);
          if (it == slot_off.end()) fail("unknown slot " + b.text);
          return std::make_unique<SlotAddr>(it->second + static_cast<std::size_t>(n));
        }
        if (is_reg(b) && !slot_reg.count(b.text) && !const_reg.count(b.text)) return std::make_unique<RegOffset>(reg_index(b), n);
        auto be = expr(b);
        if (auto* c = dynamic_cast<Const*>(be.get())) return std::make_unique<Const>(c->v + static_cast<u64>(n));
        return std::make_unique<Offset>(std::move(be), n);
      }
      return std::make_unique<OffsetDyn>(expr(x.kids[1]), expr(k));
    }
    if (h == "load" && x.kids.size() == 3) {
      Ty t = type(x.kids[1]);
      const Sx& a = x.kids[2];
      bool w64 = t.size == 8 && (t.rep == Rep::W64 || t.rep == Rep::F64);
      if (long long c = slot_const(a); c >= 0 && w64) return std::make_unique<LoadSlot64>(static_cast<std::size_t>(c));
      if (w64 && a.head() == "offset" && a.kids.size() == 3 && is_reg(a.kids[1]) && !slot_reg.count(a.kids[1].text) &&
          !const_reg.count(a.kids[1].text) && a.kids[2].kind == Sx::Atom && a.kids[2].text[0] != '%')
        return std::make_unique<Load64RegOff>(reg_index(a.kids[1]), std::strtoll(a.kids[2].text.c_str(), nullptr, 10));
      if (w64) {
        Opnd o = opnd(a);
        if (o.k == Opnd::K) return std::make_unique<LoadAbs64>(o.v);
        return std::make_unique<LoadInd64>(std::move(o));
      }
      return std::make_unique<Load>(t.rep, expr(a));
    }
    // integer conversions: the operand is normalized for its own type (zero- or sign-extended), so the conversion is the
    // normalization for the new type; a pointer and an integer, and a 64-bit bitcast, are the same bits
    if ((h == "iconv" || h == "p2i" || h == "i2p" || h == "bitcast") && x.kids.size() == 3) {
      Ty t = type(x.kids[1]);
      if (h == "bitcast" && t.size != 8) fail("a bitcast to a type of " + std::to_string(t.size) + " bytes");
      auto a = expr(x.kids[2]);
      if (t.rep == Rep::W64 || t.rep == Rep::F64) return a;
      return std::make_unique<Conv>(t.rep, std::move(a));
    }
    if (h == "i2f" && x.kids.size() == 3) {
      if (type(x.kids[1]).rep != Rep::F64) fail("i2f into a type other than double");
      auto e = expr(x.kids[2]);
      if (auto* c = dynamic_cast<Const*>(e.get()))
        return std::make_unique<Const>(bits_of_f64(static_cast<double>(static_cast<i64>(c->v))));
      return std::make_unique<I2F>(std::move(e));
    }
    if (h == "cf2i" && x.kids.size() == 3) {
      if (Ty t = type(x.kids[1]); t.rep != Rep::W64 || t.size != 8) fail("cf2i into a type other than a 64-bit integer");
      if (!is_double(x.kids[2])) fail("cf2i of an operand that is not a double");
      return std::make_unique<F2I>(expr(x.kids[2]));
    }
    static const std::map<std::string, FOp> fops = {{"fadd", FOp::Add}, {"fsub", FOp::Sub}, {"fmul", FOp::Mul},
                                                     {"fdiv", FOp::Div}, {"lt.f", FOp::Lt}, {"le.f", FOp::Le}};
    if (auto fo = fops.find(h); fo != fops.end() && x.kids.size() == 4) {
      if (type(x.kids[1]).rep != Rep::F64) fail(h + " of a type other than double");
      auto a = expr(x.kids[2]), b = expr(x.kids[3]);
      switch (fo->second) {
        case FOp::Add: return std::make_unique<FBin<FOp::Add>>(std::move(a), std::move(b));
        case FOp::Sub: return std::make_unique<FBin<FOp::Sub>>(std::move(a), std::move(b));
        case FOp::Mul: return std::make_unique<FBin<FOp::Mul>>(std::move(a), std::move(b));
        case FOp::Div: return std::make_unique<FBin<FOp::Div>>(std::move(a), std::move(b));
        case FOp::Lt: return std::make_unique<FBin<FOp::Lt>>(std::move(a), std::move(b));
        default: return std::make_unique<FBin<FOp::Le>>(std::move(a), std::move(b));
      }
    }
    if (h == "call" && x.kids.size() >= 3) return call(x);
    static const std::map<std::string, std::pair<Op, int>> ops = {
        {"wadd", {Op::Add, 0}}, {"wsub", {Op::Sub, 0}}, {"wmul", {Op::Mul, 0}}, {"wshl", {Op::Shl, 0}},
        {"cshl", {Op::Shl, 0}}, {"cshr", {Op::Shr, 0}}, {"and", {Op::And, 0}}, {"or", {Op::Or, 0}},
        {"xor", {Op::Xor, 0}}, {"eq", {Op::Eq, 0}}, {"ne", {Op::Ne, 0}}, {"lt.s", {Op::Lt, 1}}, {"le.s", {Op::Le, 1}},
        {"gt.s", {Op::Gt, 1}}, {"ge.s", {Op::Ge, 1}}, {"lt.u", {Op::Lt, 2}}, {"le.u", {Op::Le, 2}},
        {"gt.u", {Op::Gt, 2}}, {"ge.u", {Op::Ge, 2}}, {"cdiv", {Op::Div, 0}}, {"crem", {Op::Rem, 0}}};
    auto it = ops.find(h);
    if (it != ops.end() && x.kids.size() == 4) {
      Ty t = type(x.kids[1]);
      Op op = it->second.first;
      if (t.rep == Rep::F64) {  // eq and ne of doubles (NaN is unequal to itself); the other integer operators are refused
        if (op != Op::Eq && op != Op::Ne) fail(h + " of a double");
        auto a = expr(x.kids[2]), b = expr(x.kids[3]);
        if (op == Op::Eq) return std::make_unique<FBin<FOp::Eq>>(std::move(a), std::move(b));
        return std::make_unique<FBin<FOp::Ne>>(std::move(a), std::move(b));
      }
      bool sgn = it->second.second == 1 || (it->second.second == 0 && is_signed(t.rep));
      // an unsigned type of 64 bits has no rep of its own (W64): its cshr is still a logical shift, as the compiled code's
      if (op == Op::Shr && x.kids[1].kind == Sx::Atom && x.kids[1].text.rfind("unsigned", 0) == 0) sgn = false;
      // the small-integer test: (eq long (and long X (const long 1)) (const long 1))
      if (op == Op::Eq && t.rep == Rep::W64 && x.kids[2].head() == "and" && x.kids[2].kids.size() == 4) {
        const Sx& one = x.kids[3];
        const Sx& mask = x.kids[2].kids[3];
        if (one.head() == "const" && one.kids.size() == 3 && one.kids[2].text == "1" && mask.head() == "const" &&
            mask.kids.size() == 3 && mask.kids[2].text == "1") {
          auto v = expr(x.kids[2].kids[2]);
          if (auto* r = dynamic_cast<Reg*>(v.get())) return std::make_unique<LowBitR>(r->i);
          if (auto* rr = dynamic_cast<BinRR<Op::And>*>(v.get())) return std::make_unique<LowBitRR>(rr->ra, rr->rb);
          return std::make_unique<LowBitSet>(std::move(v));
        }
      }
      // a comparison of a narrower type compares its normalized values: signed ones sign-extended, unsigned ones zero-
      // extended (norm), so the 64-bit comparison of BinT gives the narrow one's answer
      if (op != Op::Div && op != Op::Rem) return bin_node(op, t.rep, sgn, x.kids[2], x.kids[3]);
      return std::make_unique<Bin>(op, t.rep, sgn, expr(x.kids[2]), expr(x.kids[3]));
    }
    fail("unsupported expression (" + h + ")");
  }

  // whether the expression X is a double (a call's arguments are passed by their class)
  bool is_double(const Sx& x) {
    if (x.kind == Sx::Atom) return is_reg(x) && dbl_reg.count(x.text);
    const std::string& h = x.head();
    if (h == "fadd" || h == "fsub" || h == "fmul" || h == "fdiv" || h == "i2f") return true;
    if ((h == "load" || h == "const" || h == "call") && x.kids.size() >= 3) return type(x.kids[1]).rep == Rep::F64;
    return false;
  }

  Opnd opnd(const Sx& x) { return opnd_of(expr(x)); }
  static bool in_place(const Expr* e) {
    return dynamic_cast<const LoadSlot64*>(e) || dynamic_cast<const LoadAbs64*>(e) || dynamic_cast<const Load64RegOff*>(e) ||
           dynamic_cast<const Reg*>(e) || dynamic_cast<const Const*>(e) || dynamic_cast<const SlotAddr*>(e);
  }
  static Opnd opnd_of(std::unique_ptr<Expr> e) {
    Opnd o;
    if (auto* l = dynamic_cast<LoadSlot64*>(e.get())) {
      o.k = Opnd::LS;
      o.v = l->off;
    } else if (auto* la = dynamic_cast<LoadAbs64*>(e.get())) {
      o.k = Opnd::LA;
      o.v = la->addr;
    } else if (auto* lr = dynamic_cast<Load64RegOff*>(e.get())) {
      o.k = Opnd::LR;
      o.r = lr->reg;
      o.v = static_cast<u64>(lr->k);
    } else if (auto* r = dynamic_cast<Reg*>(e.get())) {
      o.k = Opnd::R;
      o.v = r->i;
    } else if (auto* c = dynamic_cast<Const*>(e.get())) {
      o.k = Opnd::K;
      o.v = c->v;
    } else if (auto* s = dynamic_cast<SlotAddr*>(e.get())) {
      o.k = Opnd::S;
      o.v = s->off;
    } else {
      o.k = Opnd::E;
      o.e = std::move(e);
    }
    return o;
  }

  template <int N, Rep R>
  std::unique_ptr<Expr> call_ext_n(void* p, const Sx& x) {
    auto c = std::make_unique<CallExtN<N, R>>();
    c->p = p;
    for (int i = 0; i < N; ++i) c->a[static_cast<std::size_t>(i)] = opnd(x.kids[3 + static_cast<std::size_t>(i)]);
    return c;
  }
  template <Rep R>
  std::unique_ptr<Expr> call_ext(void* p, Rep r, const Sx& x) {
    switch (x.kids.size() - 3) {
      case 0: return call_ext_n<0, R>(p, x);
      case 1: return call_ext_n<1, R>(p, x);
      case 2: return call_ext_n<2, R>(p, x);
      case 3: return call_ext_n<3, R>(p, x);
      case 4: return call_ext_n<4, R>(p, x);
      case 5: return call_ext_n<5, R>(p, x);
      case 6: return call_ext_n<6, R>(p, x);
      default: {
        auto c = std::make_unique<CallExt>();
        c->p = p;
        c->r = r;
        for (std::size_t i = 3; i < x.kids.size(); ++i) c->args.push_back(opnd(x.kids[i]));
        return c;
      }
    }
  }

  std::unique_ptr<Expr> call(const Sx& x) {
    Ty t = type(x.kids[1]);
    const Sx& target = x.kids[2];
    if (target.kind != Sx::Str || target.prefix != '&') fail("an indirect call");
    if (x.kids.size() - 3 > kMaxArgs) fail("a call of more than 16 arguments");
    bool any_dbl = false;
    for (std::size_t i = 3; i < x.kids.size(); ++i) any_dbl = any_dbl || is_double(x.kids[i]);
    if (Fn* f = module_fn(target.text)) {
      if (any_dbl) fail("a double argument to a module function");
      auto c = std::make_unique<CallMod>();
      c->fn = f;
      for (std::size_t i = 3; i < x.kids.size(); ++i) c->args.push_back(opnd(x.kids[i]));
      return c;
    }
#if NFCAST_RB_STATIC_CALLS
    {
      const StaticSym* sym = static_symbol(target.text.c_str());
      if (!sym || !sym->call) fail("unresolved function " + target.text);
      auto c = std::make_unique<CallThunk>();
      c->call = sym->call;
      c->r = t.rep;
      for (std::size_t i = 3; i < x.kids.size(); ++i) c->args.push_back(opnd(x.kids[i]));
      return c;
    }
#endif
    void* p = host_symbol(target.text);
    if (!p) fail("unresolved function " + target.text);
    if (any_dbl || t.rep == Rep::F64) {
      auto c = std::make_unique<CallExtF>();
      c->p = p;
      c->r = t.rep;
      int nw = 0, nd = 0;
      for (std::size_t i = 3; i < x.kids.size(); ++i) {
        c->is_f.push_back(is_double(x.kids[i]));
        ++(c->is_f.back() ? nd : nw);
        c->args.push_back(expr(x.kids[i]));
      }
      if (nw > 6 || nd > 8) fail("a call of " + target.text + " with arguments on the stack and a double");
      return c;
    }
    if (t.rep == Rep::W64 || t.rep == Rep::Void) return call_ext<Rep::W64>(p, t.rep, x);
    if (t.rep == Rep::Bool) return call_ext<Rep::Bool>(p, t.rep, x);
    if (t.rep == Rep::S32) return call_ext<Rep::S32>(p, t.rep, x);
    auto c = std::make_unique<CallExt>();
    c->p = p;
    c->r = t.rep;
    for (std::size_t i = 3; i < x.kids.size(); ++i) c->args.push_back(opnd(x.kids[i]));
    return c;
  }

  template <Op O>
  std::unique_ptr<Expr> bin_of(Rep r, bool sgn, const Sx& a, const Sx& b) {
    auto x = expr(a), y = expr(b);
    auto* kx = dynamic_cast<Const*>(x.get());
    auto* ky = dynamic_cast<Const*>(y.get());
    if (kx && ky) return std::make_unique<Const>(apply<O>(r, sgn, kx->v, ky->v));  // folded
    // a constant on the left: (le.s K %r) is (ge.s %r K)
    if (kx && dynamic_cast<Reg*>(y.get())) {
      constexpr Op S = O == Op::Lt ? Op::Gt : O == Op::Gt ? Op::Lt : O == Op::Le ? Op::Ge : O == Op::Ge ? Op::Le : O;
      constexpr bool swaps = S != O || O == Op::Add || O == Op::Mul || O == Op::And || O == Op::Or || O == Op::Xor ||
                             O == Op::Eq || O == Op::Ne;
      if constexpr (swaps) return std::make_unique<BinRK<S>>(r, sgn, static_cast<Reg*>(y.get())->i, kx->v);
    }
    auto* rx = dynamic_cast<Reg*>(x.get());
    if (rx && ky) return std::make_unique<BinRK<O>>(r, sgn, rx->i, ky->v);
    if (auto* ry = dynamic_cast<Reg*>(y.get()); rx && ry) return std::make_unique<BinRR<O>>(r, sgn, rx->i, ry->i);
    if (in_place(x.get()) && in_place(y.get()))
      return std::make_unique<BinOO<O>>(r, sgn, opnd_of(std::move(x)), opnd_of(std::move(y)));
    return std::make_unique<BinT<O>>(r, sgn, std::move(x), std::move(y));
  }
  std::unique_ptr<Expr> bin_node(Op op, Rep r, bool sgn, const Sx& a, const Sx& b) {
    switch (op) {
      case Op::Shl: return bin_of<Op::Shl>(r, sgn, a, b);
      case Op::Shr: return bin_of<Op::Shr>(r, sgn, a, b);
      case Op::Xor: return bin_of<Op::Xor>(r, sgn, a, b);
      case Op::Add: return bin_of<Op::Add>(r, sgn, a, b);
      case Op::Sub: return bin_of<Op::Sub>(r, sgn, a, b);
      case Op::Mul: return bin_of<Op::Mul>(r, sgn, a, b);
      case Op::And: return bin_of<Op::And>(r, sgn, a, b);
      case Op::Or: return bin_of<Op::Or>(r, sgn, a, b);
      case Op::Eq: return bin_of<Op::Eq>(r, sgn, a, b);
      case Op::Ne: return bin_of<Op::Ne>(r, sgn, a, b);
      case Op::Lt: return bin_of<Op::Lt>(r, sgn, a, b);
      case Op::Le: return bin_of<Op::Le>(r, sgn, a, b);
      case Op::Gt: return bin_of<Op::Gt>(r, sgn, a, b);
      default: return bin_of<Op::Ge>(r, sgn, a, b);
    }
  }

  // ---- control flow ----
  //
  // The one place where gotos and labels are resolved. Statements are emitted in order; `open` holds the links (a `next`,
  // an arm of a branch, Fn::entry) that lead to whatever is emitted next, and `here` the labels placed since the last
  // statement, which name it. A goto to a label already bound is backward: it is a Goto node. A forward goto is no
  // statement: the open links wait for its label (fixups), and a label placed right before it is the same place as its
  // target (alias). A label at the end of the function names null: the function returns there.

  struct Label {
    Stmt* at = nullptr;
    bool bound = false;   // `at` is set: the label's statement was emitted, or the function ended after it
    bool placed = false;  // the function has the label
    int alias = -1;       // the label is where this one is (a label right before a forward goto)
    std::vector<Stmt**> fixups;
  };
  std::map<std::string, int> label_ids;
  std::vector<Label> labels;
  std::vector<Stmt**> open;
  std::vector<int> here;

  int label(const std::string& name) {
    auto [it, fresh] = label_ids.try_emplace(name, static_cast<int>(labels.size()));
    if (fresh) labels.emplace_back();
    return it->second;
  }

  Stmt* emit(std::unique_ptr<Stmt> s) {
    Stmt* p = s.get();
    fn->nodes.push_back(std::move(s));
    for (Stmt** l : open) *l = p;
    for (int k : here) {
      labels[static_cast<std::size_t>(k)].at = p;
      labels[static_cast<std::size_t>(k)].bound = true;
    }
    here.clear();
    open.assign(1, &p->next);
    return p;
  }

  void place(int k) {
    labels[static_cast<std::size_t>(k)].placed = true;
    here.push_back(k);
  }

  void jump(int k) {
    Label& l = labels[static_cast<std::size_t>(k)];
    if (l.bound || std::find(here.begin(), here.end(), k) != here.end()) {
      auto g = std::make_unique<Goto>();
      g->fn = fn;
      g->label = k;
      Goto* p = g.get();
      emit(std::move(g));
      p->to = labels[static_cast<std::size_t>(k)].at;
      open.clear();
      return;
    }
    l.fixups.insert(l.fixups.end(), open.begin(), open.end());
    for (int h : here) labels[static_cast<std::size_t>(h)].alias = k;
    here.clear();
    open.clear();
  }

  void finish() {
    for (int k : here) {
      labels[static_cast<std::size_t>(k)].at = &g_end;  // the function returns there
      labels[static_cast<std::size_t>(k)].bound = true;
    }
    here.clear();
    for (Stmt** l : open) *l = &g_end;
    open.clear();
    for (Label& l : labels) {
      if (!l.placed) fail("a goto to a label the function does not have");
      const Label* t = &l;
      for (std::size_t steps = 0; t->alias >= 0; ++steps) {
        if (steps > labels.size()) fail("a cycle of gotos");
        t = &labels[static_cast<std::size_t>(t->alias)];
      }
      for (Stmt** f : l.fixups) *f = t->at;
    }
  }

  // ---- statements ----

  void stmts(const std::vector<Sx>& xs, std::size_t from) {
    for (std::size_t i = from; i < xs.size(); ++i) {
      const Sx& x = xs[i];
      const std::string& h = x.head();
      if (h == "slot") continue;
      if (h == "label") {
        place(label(x.kids[1].text));
        continue;
      }
      // (let %r E) (if C ...) where C reads %r: one statement when it can
      if (((h == "let" && x.kids.size() == 4) || (h == "set" && x.kids.size() == 3)) && i + 1 < xs.size() &&
          !calls_setjmp(x.kids.back()) && xs[i + 1].head() == "if" && xs[i + 1].kids.size() >= 3 && occurrences(xs[i + 1].kids[1], x.kids[1].text) > 0) {
        set_and_branch(x, xs[i + 1]);
        ++i;
        continue;
      }
      stmt(x);
    }
  }

  // (if C (then ...) (else ...)) on the condition E built from C
  void branch(const Sx& x, std::unique_ptr<Expr> e) {
    if (auto* k = dynamic_cast<Const*>(e.get()); k && !has_head(x, "label")) {
      // a constant test: the block it takes, in line, and no branch
      for (std::size_t i = 2; i < x.kids.size(); ++i)
        if ((x.kids[i].head() == "then") == (k->v != 0)) stmts(x.kids[i].kids, 1);
      return;
    }
    arms(x, static_cast<Branch*>(emit(special<BranchT>(CondExpr{}, e))));
  }

  // the blocks of the `if` X, after its branch B
  void arms(const Sx& x, Branch* b) {
    std::vector<Stmt**> ends;
    std::vector<int> ends_here;
    bool has_then = false, has_else = false;
    for (std::size_t i = 2; i < x.kids.size(); ++i) {
      const Sx& part = x.kids[i];
      bool then = part.head() == "then";
      if (!then && part.head() != "else") fail("unexpected part of an if: " + part.head());
      (then ? has_then : has_else) = true;
      open.assign(1, then ? &b->then_ : &b->else_);
      stmts(part.kids, 1);
      ends.insert(ends.end(), open.begin(), open.end());
      ends_here.insert(ends_here.end(), here.begin(), here.end());
      here.clear();
    }
    if (!has_then) ends.push_back(&b->then_);
    if (!has_else) ends.push_back(&b->else_);
    open = std::move(ends);
    here = std::move(ends_here);
  }

  // (let %r E) (if C ...) where C reads %r
  void set_and_branch(const Sx& x, const Sx& y) {
    unsigned r = reg_index(x.kids[1]);
    auto e = expr(x.kids.back());
    const Sx& c = y.kids[1];
    if (is_reg(c) && c.text == x.kids[1].text) {  // C is %r
      arms(y, static_cast<Branch*>(emit(special<SetBranchT>(AnyExpr{}, e, r))));
      return;
    }
    auto ce = expr(c);
    if (auto st = special2<LoadBranchT>(LoadExpr{}, TestExpr{}, e, ce, r)) {
      arms(y, static_cast<Branch*>(emit(std::move(st))));
      return;
    }
    emit(special<SetRegT>(AnyExpr{}, e, r));
    branch(y, std::move(ce));
  }

  void stmt(const Sx& x) {
    const std::string& h = x.head();
    if (((h == "let" && x.kids.size() == 4) || (h == "set" && x.kids.size() == 3)) && is_setjmp_call(x.kids.back())) {
      if (module_fn(x.kids.back().kids[2].text)) fail("a module function named " + x.kids.back().kids[2].text);
      auto s = std::make_unique<SetjmpStmt>();
      s->reg = reg_index(x.kids[1]);
      s->buf = expr(x.kids.back().kids[3]);
      emit(std::move(s));
      return;
    }
    if ((h == "let" && x.kids.size() == 4) || (h == "set" && x.kids.size() == 3)) {
      if (calls_setjmp(x.kids.back())) fail("a _setjmp that is not a statement's whole value");
      unsigned r = reg_index(x.kids[1]);
      auto e = expr(x.kids.back());
      emit(special<SetRegT>(AnyExpr{}, e, r));
      return;
    }
    if (h == "eval" && x.kids.size() == 2) {
      if (calls_setjmp(x.kids[1])) fail("a _setjmp whose value is not kept");
      auto e = expr(x.kids[1]);
      emit(special<EvalT>(CallExpr{}, e));
      return;
    }
    if (h == "store" && x.kids.size() == 4) {
      Ty t = type(x.kids[1]);
      const Sx& a = x.kids[2];
      bool w64 = t.size == 8 && (t.rep == Rep::W64 || t.rep == Rep::F64);
      if (long long c = slot_const(a); c >= 0 && w64) {
        auto v = expr(x.kids[3]);
        emit(special<StoreSlotT>(ValueExpr{}, v, static_cast<std::size_t>(c)));
        return;
      }
      if (w64 && a.head() == "offset" && a.kids.size() == 3 && is_reg(a.kids[1]) && a.kids[2].kind == Sx::Atom &&
          a.kids[2].text[0] != '%') {
        unsigned r = reg_index(a.kids[1]);
        i64 k = std::strtoll(a.kids[2].text.c_str(), nullptr, 10);
        auto v = expr(x.kids[3]);
        emit(special<StoreRegOffT>(ValueExpr{}, v, r, k));
        return;
      }
      // the value first, then the address (as before the rewriting: a substituted load in either is read before this
      // store writes)
      auto v = expr(x.kids[3]);
      auto ad = expr(a);
      emit(std::make_unique<Store>(t.rep, std::move(ad), std::move(v)));
      return;
    }
    if (h == "if" && x.kids.size() >= 3) {
      branch(x, expr(x.kids[1]));
      return;
    }
    if (h == "goto" && x.kids.size() == 2) {
      jump(label(x.kids[1].text));
      return;
    }
    if (h == "return") {
      auto s = std::make_unique<Return>();
      if (x.kids.size() == 2) s->x = expr(x.kids[1]);
      emit(std::move(s));
      open.clear();
      return;
    }
    if (h == "own" || h == "dead") return;   // (what a code generator may do with a slot's stores: nothing to run)
    if (h == "likely" || h == "unlikely") return;   // (a hint about the statements behind it: nothing to run)
    fail("unsupported statement (" + h + ")");
  }

  void function(const Sx& src, Fn* f) {
    fn = f;
    slot_off.clear();
    label_ids.clear();
    labels.clear();
    reg_map.clear();
    defs.clear();
    uses.clear();
    slot_reg.clear();
    const_reg.clear();
    dbl_reg.clear();
    open.assign(1, &f->entry);
    here.clear();
    count_defs(src);
    // the slots, in order, each aligned
    std::size_t off = 0;
    for (std::size_t i = 2; i < src.kids.size(); ++i) {
      const Sx& k = src.kids[i];
      if (k.head() != "slot") continue;
      if (k.kids.size() < 5) fail("malformed slot");
      std::size_t size = std::strtoull(k.kids[3].text.c_str(), nullptr, 10);
      std::size_t align = std::strtoull(k.kids[4].text.c_str(), nullptr, 10);
      if (align == 0) align = 1;
      off = (off + align - 1) / align * align;
      slot_off[k.kids[1].text] = off;
      if (k.kids[1].text != "frame" && k.kids[1].text != "gcf" && size > 0) f->zero.emplace_back(off, size);
      off += size;
    }
    f->slots_size = off;
    std::size_t body_from = 2;
    // the header: (ret T) (params ...), then the linkage markers (static), (weak), (weak attr), which the interpreter
    // needs not: the module's functions are found by name in the module, the others by dlsym
    auto header = [](const std::string& h) { return h == "ret" || h == "params" || h == "static" || h == "weak"; };
    while (body_from < src.kids.size() && header(src.kids[body_from].head())) ++body_from;
    for (std::size_t i = 2; i < body_from; ++i)
      if (src.kids[i].head() == "params")
        for (std::size_t k = 1; k < src.kids[i].kids.size(); ++k) reg_index(src.kids[i].kids[k].kids[1]);
    Sx x = src;
    fold_slots(x.kids, body_from);
    count_uses(x);
    substitute(x.kids, body_from);
    stmts(x.kids, body_from);
    finish();
    // adjacent zeroed slots are one memset
    std::vector<std::pair<std::size_t, std::size_t>> z;
    for (const auto& r : f->zero) {
      if (!z.empty() && z.back().first + z.back().second + 16 >= r.first) z.back().second = r.first + r.second - z.back().first;
      else z.push_back(r);
    }
    f->zero = std::move(z);
    for (const Ty& t : f->params) f->raw_params = f->raw_params && t.rep == Rep::W64;
    fn = nullptr;
  }
};

// A global's static initializer (init ITEM*), as the emitter (scripts/pathb-qbe-emit.rb, global_items) reads it: zero-fill
// items, scalar constants (and null) and addresses of a global, a data object or a function plus an addend. The storage is
// already zero, so a zero item writes nothing.
static void fill_init(Module& m, Builder& b, const std::string& name, const Sx& init, std::size_t size) {
  unsigned char* mem = static_cast<unsigned char*>(m.globals.at(name));
  auto put = [&](long long off, std::size_t n, u64 v) {
    if (off < 0 || static_cast<std::size_t>(off) + n > size) throw ParseError{"global " + name + ": an item past its size"};
    std::memcpy(mem + off, &v, n);  // little-endian: the low n bytes
  };
  for (const Sx& v : init.kids) {
    if (v.kind != Sx::List) continue;
    const std::string& h = v.head();
    if (h == "zero") continue;
    if (h == "scalar" && v.kids.size() == 4) {
      const long long off = std::strtoll(v.kids[1].text.c_str(), nullptr, 10);
      const Ty t = b.type(v.kids[2]);
      const Sx& val = v.kids[3];
      if (val.head() == "null") { put(off, t.size, 0); continue; }
      if (val.head() != "const" || val.kids.size() != 3) throw ParseError{"global " + name + ": a scalar item of a non-constant"};
      const std::string& text = val.kids[2].text;
      if (t.rep == Rep::F64 && t.size == 4) {
        const float f = std::strtof(text.c_str(), nullptr);
        std::uint32_t w;
        std::memcpy(&w, &f, 4);
        put(off, 4, w);
      } else if (t.rep == Rep::F64) {
        put(off, 8, bits_of_f64(std::strtod(text.c_str(), nullptr)));
      } else {
        u64 bits = text[0] == '-' ? static_cast<u64>(std::strtoll(text.c_str(), nullptr, 10)) : std::strtoull(text.c_str(), nullptr, 10);
        if (text == "true") bits = 1;
        if (text == "false") bits = 0;
        put(off, t.size, bits);
      }
      continue;
    }
    if (h == "addr" && v.kids.size() == 5 && v.kids[3].kind == Sx::Str) {
      const long long off = std::strtoll(v.kids[1].text.c_str(), nullptr, 10);
      const long long add = std::strtoll(v.kids[4].text.c_str(), nullptr, 10);
      const Sx& target = v.kids[3];
      void* p = nullptr;
      if (target.prefix == '@') {
        auto it = m.globals.find(target.text);
        p = it != m.globals.end() ? it->second : host_symbol(target.text);
      } else if (target.prefix == '&') {
        auto it = m.by_name.find(target.text);
        p = it != m.by_name.end() ? tramp_of(it->second) : host_symbol(target.text);
      }
      if (!p) throw ParseError{"global " + name + ": unresolved address item " + target.text};
      put(off, sizeof(void*), reinterpret_cast<u64>(static_cast<unsigned char*>(p) + add));
      continue;
    }
    throw ParseError{"global " + name + ": an initializer item (" + h + ") the interpreter does not read"};
  }
}

// ---- on-stack replacement ----
#include "nfcast_rb_osr.inc"

// The module of TEXT, its tree built. With osr_out, also the IR of each function's on-stack replacement entry (osr_function).
static std::unique_ptr<Module> build(const std::string& text, std::string* err, std::string* osr_out) {
  auto m = std::make_unique<Module>();
  try {
    Reader rd(text);
    std::vector<Sx> top;
    while (!rd.at_end()) top.push_back(rd.read());
    Builder b(*m);
    struct Init { std::string name; const Sx* form; std::size_t size; };
    std::vector<Init> inits;  // the globals' initializers, filled once every global and function is known
    // first the globals, the data and the functions' names and signatures (calls refer to functions defined later)
    for (const Sx& x : top) {
      const std::string& h = x.head();
      if (h == "global" || h == "data") {
        if (x.kids.size() < 4 || x.kids[1].kind != Sx::Str) throw ParseError{"malformed " + h};
        const std::string& name = x.kids[1].text;
        std::size_t size = 0;
        std::string bytes;
        if (h == "global") {
          bool is_extern = false;
          for (const Sx& k : x.kids) is_extern = is_extern || k.head() == "extern";
          if (is_extern) {  // a declaration: the object is the host's
            void* p = host_symbol(name);
            if (!p) throw ParseError{"unresolved global " + name};
            m->globals[name] = p;
            continue;
          }
          size = std::strtoull(x.kids[3].text.c_str(), nullptr, 10);
          for (const Sx& k : x.kids)
            if (k.head() == "init") inits.push_back({name, &k, size});
        } else {
          const Sx& init = x.kids[3];
          if (init.head() != "string" || init.kids.size() != 2) throw ParseError{"data " + name + ": not a string"};
          bytes = init.kids[1].text;
          size = std::max<std::size_t>(bytes.size(), b.type(x.kids[2]).size);
        }
        auto mem = std::make_unique<unsigned char[]>(size + 16);
        std::memset(mem.get(), 0, size + 16);
        std::memcpy(mem.get(), bytes.data(), bytes.size());
        m->globals[name] = mem.get();
        m->storage.push_back(std::move(mem));
      } else if (h == "function") {
        auto f = std::make_unique<Fn>();
        f->name = x.kids[1].text;
        f->mod = m.get();
        for (const Sx& k : x.kids) {
          if (k.head() == "ret" && k.kids.size() == 2) f->ret = b.type(k.kids[1]);
          if (k.head() == "params")
            for (std::size_t i = 1; i < k.kids.size(); ++i) f->params.push_back(b.type(k.kids[i].kids.back()));
        }
        bool has_f = f->ret.rep == Rep::F64;
        for (const Ty& t : f->params) has_f = has_f || t.rep == Rep::F64;
        if (has_f) throw ParseError{f->name + ": a function of double parameters or result"};
        m->by_name[f->name] = f.get();
        m->fns.push_back(std::move(f));
      } else if (h == "ir-module") {
        for (const Sx& k : x.kids)
          if (k.head() == "layout")
            for (const Sx& e : k.kids)
              if (e.kind == Sx::List && e.kids.size() == 2 && e.kids[0].text == "pointer") b.ilp32 = e.kids[1].text == "4";
#if UINTPTR_MAX > 0xffffffffu
        if (b.ilp32) throw ParseError{"a module lowered for 4-byte pointers on a 64-bit host"};
#else
        if (!b.ilp32) throw ParseError{"a module lowered for 8-byte pointers on a 32-bit host"};
#endif
      } else if (h == "producer" || h == "abi-type") {
        continue;
      } else {
        throw ParseError{"unsupported top-level form (" + h + ")"};
      }
    }
    for (const Init& in : inits) fill_init(*m, b, in.name, *in.form, in.size);
    std::size_t k = 0;
    for (const Sx& x : top) {
      if (x.head() != "function") continue;
      b.function(x, m->fns[k++].get());
      if (osr_out) osr_function(b, x, *osr_out);
    }
  } catch (const ParseError& e) {
    if (err) *err = e.msg;
    return nullptr;
  }
  return m;
}

Module* load(const std::string& text, std::string* err) {
  std::unique_ptr<Module> m = build(text, err, nullptr);
  if (!m) return nullptr;
  return m.release();
}

std::vector<std::string> function_names(Module* m) {
  std::vector<std::string> out;
  for (const auto& f : m->fns) out.push_back(f->name);
  return out;
}

std::string osr_ir(const std::string& text) {
  std::string out;
  return build(text, nullptr, &out) ? out : std::string();
}

void* function_address(Module* m, const char* name) {
  auto it = m->by_name.find(name);
  if (it == m->by_name.end()) return nullptr;
  Fn* f = it->second;
  return f->compiled ? f->compiled : tramp_of(f);
}

bool use_compiled(Module* m, const std::string& path, std::string* err) {
  // RTLD_LOCAL: the object's own functions stay its own; its calls of the runtime resolve to the host's (exported) runtime
  void* so = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (!so) {
    if (err) *err = dlerror();
    return false;
  }
  m->so = so;
  for (auto& f : m->fns) {
    // the object is linked -Bsymbolic: its own calls between its functions stay inside it, so the interpreter's tree and
    // the compiled code each call the other only at a module function's boundary (here, and through the trampolines)
    void* p = dlsym(so, f->name.c_str());
    if (p) f->compiled = p;
    if (p) f->osr = dlsym(so, (f->name + kOsrSuffix).c_str());
  }
  return true;
}

Stats stats(Module* m) { return m->stats; }

void set_call_hook(Module* m, std::uint64_t every, void (*hook)(Module*, void*), void* data) {
  m->hook_every = hook ? every : 0;
  m->hook_count = 0;
  m->hook = hook;
  m->hook_data = data;
}

void set_enter_hook(Module* m, void (*hook)(int, const std::uint64_t*, int, void*), void* data) {
  for (auto& f : m->fns) {
    const std::string& n = f->name;
    f->method_id = -1;
    if (n.size() > 5 && n.compare(0, 5, "mrb_m") == 0 &&
        n.find_first_not_of("0123456789", 5) == std::string::npos)
      f->method_id = std::atoi(n.c_str() + 5);
  }
  m->enter = hook;
  m->enter_data = data;
}

}  // namespace nfcast_rb
