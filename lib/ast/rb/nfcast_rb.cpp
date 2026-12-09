// nfcast-rb: the interpreter of mrbbc's Path B IR (nfcast_rb.hpp; docs/notes/nfcast-rb.md).
//
// A module is parsed from its S-expression text, then each function becomes a tree of nodes (Expr, Stmt): an expression
// node returns its value as 64 bits (an int is kept sign-extended, a bool as 0 or 1, a pointer as its address), a statement
// returns how control leaves it (on, a goto, a return). Labels are at a function's top level, so a goto from inside an `if`
// returns to the top-level loop, which resumes at the label.
//
// A raise in the runtime longjmps past the interpreter's frames (mrbrt.c's runtime_guard). The interpreter holds nothing
// that needs a destructor while it runs: a call's registers and slots are on the C stack (alloca), the arguments of a call
// in a fixed array, and the tree is built before the program starts.
#include "nfcast_rb.hpp"

#include <alloca.h>
#include <dlfcn.h>

#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <climits>
#include <limits>
#include <cstdint>
#include <map>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nfcast_rb {

using u64 = std::uint64_t;
using i64 = std::int64_t;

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

// How a value of a type is kept in 64 bits.
// F64 is a double, kept as its 64 bits
enum class Rep : std::uint8_t { Void, Bool, S8, U8, S16, U16, S32, U32, W64, F64 };

struct Ty {
  Rep rep = Rep::W64;
  std::uint32_t size = 8, align = 8;
};

static u64 norm(Rep r, u64 v) {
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

struct Frame {
  u64* regs;
  unsigned char* slots;
  u64 ret = 0;
  int target = 0;  // the label of a pending goto
};

struct Expr {
  virtual ~Expr() = default;
  virtual u64 eval(Frame& f) = 0;
};

enum Flow { ON = 0, GOTO = 1, RETURN = 2 };

struct Stmt {
  virtual ~Stmt() = default;
  virtual int exec(Frame& f) = 0;
};

struct Fn {
  std::string name;
  Ty ret;
  std::vector<Ty> params;
  unsigned nregs = 0;
  std::size_t slots_size = 0;
  std::vector<std::unique_ptr<Stmt>> body;  // the top level
  std::vector<std::size_t> label_pos;       // label number -> index in body
  void* compiled = nullptr;                 // the compiled body (use_compiled), or null
  void* tramp = nullptr;                    // the trampoline into this function, once one is handed out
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
  void* so = nullptr;
};

static Module* g_module = nullptr;  // the module the trampolines run (one per process)

// ---- calls ----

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

// A call whose arguments include doubles (the bits in FMASK are the double ones): the integer-class arguments go in the
// integer registers and the doubles in the floating-point ones, each class in its own order (the SysV x86-64 and AAPCS64
// conventions both assign the two classes apart), so the callee is called through a type of 6 words and 8 doubles. The
// builder refuses a call that would need the stack.
static u64 call_native_mixed(void* p, const u64* a, int n, unsigned fmask) {
  using F = u64 (*)(u64, u64, u64, u64, u64, u64, double, double, double, double, double, double, double, double);
  u64 w[6] = {0, 0, 0, 0, 0, 0};
  double d[8] = {0, 0, 0, 0, 0, 0, 0, 0};
  int nw = 0, nd = 0;
  for (int i = 0; i < n; ++i) {
    if (fmask >> i & 1) std::memcpy(&d[nd++], &a[i], 8);
    else w[nw++] = a[i];
  }
  return reinterpret_cast<F>(p)(w[0], w[1], w[2], w[3], w[4], w[5], d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7]);
}

static int exec_top(Fn* fn, Frame& f);

static u64 call_fn(Fn* fn, const u64* a, int n) {
  Module* m = g_module;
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
  Frame f;
  f.regs = static_cast<u64*>(alloca(sizeof(u64) * (fn->nregs ? fn->nregs : 1)));
  f.slots = static_cast<unsigned char*>(alloca(fn->slots_size + 16));
  f.slots = reinterpret_cast<unsigned char*>((reinterpret_cast<std::uintptr_t>(f.slots) + 15) & ~std::uintptr_t{15});
  std::memset(f.slots, 0, fn->slots_size);
  for (int i = 0; i < n && i < static_cast<int>(fn->params.size()); ++i) f.regs[i] = norm(fn->params[i].rep, a[i]);
  exec_top(fn, f);
  return norm(fn->ret.rep, f.ret);
}

// The trampolines: C function pointers into the interpreter, one per module function whose address the C code gets.
constexpr int kTramps = 2048;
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

static void* tramp_of(Fn* fn) {
  if (fn->tramp) return fn->tramp;
  if (g_tramps_used >= kTramps) {
    std::fprintf(stderr, "nfcast-rb: more than %d functions are called from C\n", kTramps);
    std::abort();
  }
  g_tramp_fn[g_tramps_used] = fn;
  fn->tramp = reinterpret_cast<void*>(g_tramps[g_tramps_used++]);
  return fn->tramp;
}

// ---- expression nodes ----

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

enum class Op : std::uint8_t { Add, Sub, Mul, Shl, Shr, And, Or, Xor, Eq, Ne, Lt, Le, Gt, Ge };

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

// (eq long (and long X (const long 1)) (const long 1)): the small-integer test of a value, the commonest compare
struct LowBitSet final : Expr {
  std::unique_ptr<Expr> x;
  explicit LowBitSet(std::unique_ptr<Expr> e) : x(std::move(e)) {}
  u64 eval(Frame& f) override { return x->eval(f) & 1; }
};

constexpr int kMaxArgs = 16;

struct CallMod final : Expr {  // a call of a module function
  Fn* fn;
  std::vector<std::unique_ptr<Expr>> args;
  u64 eval(Frame& f) override {
    u64 a[kMaxArgs];
    int n = static_cast<int>(args.size());
    for (int i = 0; i < n; ++i) a[i] = args[i]->eval(f);
    return call_fn(fn, a, n);
  }
};
struct CallExt final : Expr {  // a call of a C function (the runtime)
  void* p;
  Rep r;
  unsigned fmask = 0;  // the arguments that are doubles
  std::vector<std::unique_ptr<Expr>> args;
  u64 eval(Frame& f) override {
    u64 a[kMaxArgs];
    int n = static_cast<int>(args.size());
    for (int i = 0; i < n; ++i) a[i] = args[i]->eval(f);
    return norm(r, fmask ? call_native_mixed(p, a, n, fmask) : call_native(p, a, n));
  }
};

// ---- checked arithmetic (cadd, csub, cmul, cdiv, crem): a signed overflow or a zero divisor traps, as abort() ----

enum class COp : std::uint8_t { Add, Sub, Mul, Div, Rem };
template <typename T>
static u64 checked(COp op, u64 xv, u64 yv) {
  T x = static_cast<T>(xv), y = static_cast<T>(yv), r = 0;
  bool bad = false;
  switch (op) {
    case COp::Add: bad = __builtin_add_overflow(x, y, &r); break;
    case COp::Sub: bad = __builtin_sub_overflow(x, y, &r); break;
    case COp::Mul: bad = __builtin_mul_overflow(x, y, &r); break;
    case COp::Div:
    case COp::Rem:
      bad = y == 0 || (x == std::numeric_limits<T>::min() && y == -1);
      if (!bad) r = op == COp::Div ? x / y : x % y;
      break;
  }
  if (bad) std::abort();
  return static_cast<u64>(static_cast<i64>(r));
}
struct CBin final : Expr {
  COp op;
  Rep r;
  std::unique_ptr<Expr> a, b;
  CBin(COp o, Rep rep, std::unique_ptr<Expr> x, std::unique_ptr<Expr> y)
      : op(o), r(rep), a(std::move(x)), b(std::move(y)) {}
  u64 eval(Frame& f) override {
    u64 x = a->eval(f), y = b->eval(f);
    switch (r) {
      case Rep::S8: return checked<std::int8_t>(op, x, y);
      case Rep::S16: return checked<std::int16_t>(op, x, y);
      case Rep::S32: return checked<std::int32_t>(op, x, y);
      default: return checked<i64>(op, x, y);
    }
  }
};

// ---- doubles ----

static double as_f(u64 v) {
  double d;
  std::memcpy(&d, &v, 8);
  return d;
}
static u64 of_f(double d) {
  u64 v;
  std::memcpy(&v, &d, 8);
  return v;
}
enum class FOp : std::uint8_t { Add, Sub, Mul, Div, Eq, Ne, Lt, Le, Gt, Ge };
struct FBin final : Expr {
  FOp op;
  std::unique_ptr<Expr> a, b;
  FBin(FOp o, std::unique_ptr<Expr> x, std::unique_ptr<Expr> y) : op(o), a(std::move(x)), b(std::move(y)) {}
  u64 eval(Frame& f) override {
    double x = as_f(a->eval(f)), y = as_f(b->eval(f));
    switch (op) {
      case FOp::Add: return of_f(x + y);
      case FOp::Sub: return of_f(x - y);
      case FOp::Mul: return of_f(x * y);
      case FOp::Div: return of_f(x / y);
      case FOp::Eq: return x == y;
      case FOp::Ne: return x != y;
      case FOp::Lt: return x < y;
      case FOp::Le: return x <= y;
      case FOp::Gt: return x > y;
      case FOp::Ge: return x >= y;
    }
    return 0;
  }
};
struct I2F final : Expr {  // a signed integer (kept sign-extended) to a double
  std::unique_ptr<Expr> x;
  explicit I2F(std::unique_ptr<Expr> e) : x(std::move(e)) {}
  u64 eval(Frame& f) override { return of_f(static_cast<double>(static_cast<i64>(x->eval(f)))); }
};

// ---- statement nodes ----

struct SetReg final : Stmt {
  unsigned i;
  std::unique_ptr<Expr> x;
  SetReg(unsigned r, std::unique_ptr<Expr> e) : i(r), x(std::move(e)) {}
  int exec(Frame& f) override {
    f.regs[i] = x->eval(f);
    return ON;
  }
};
struct EvalS final : Stmt {
  std::unique_ptr<Expr> x;
  explicit EvalS(std::unique_ptr<Expr> e) : x(std::move(e)) {}
  int exec(Frame& f) override {
    x->eval(f);
    return ON;
  }
};
struct Store final : Stmt {
  Rep r;
  std::unique_ptr<Expr> addr, val;
  Store(Rep rep, std::unique_ptr<Expr> a, std::unique_ptr<Expr> v) : r(rep), addr(std::move(a)), val(std::move(v)) {}
  int exec(Frame& f) override {
    u64 v = val->eval(f);
    store_rep(r, reinterpret_cast<void*>(addr->eval(f)), v);
    return ON;
  }
};
struct Store64RegOff final : Stmt {  // (store long|ptr (offset %r k) V)
  unsigned reg;
  i64 k;
  std::unique_ptr<Expr> val;
  Store64RegOff(unsigned r, i64 n, std::unique_ptr<Expr> v) : reg(r), k(n), val(std::move(v)) {}
  int exec(Frame& f) override {
    u64 v = val->eval(f);
    std::memcpy(reinterpret_cast<void*>(f.regs[reg] + static_cast<u64>(k)), &v, 8);
    return ON;
  }
};
struct StoreSlot64 final : Stmt {  // (store long|ptr ADDR V) where ADDR is a constant offset into the frame's slots
  std::size_t off;
  std::unique_ptr<Expr> val;
  StoreSlot64(std::size_t o, std::unique_ptr<Expr> v) : off(o), val(std::move(v)) {}
  int exec(Frame& f) override {
    u64 v = val->eval(f);
    std::memcpy(f.slots + off, &v, 8);
    return ON;
  }
};
struct Block {
  std::vector<std::unique_ptr<Stmt>> list;
  std::vector<std::pair<int, std::size_t>> labels;  // the labels inside this block (label number, index in list)
  int exec(Frame& f) {
    std::size_t pc = 0, n = list.size();
    while (pc < n) {
      int c = list[pc]->exec(f);
      if (c == ON) {
        ++pc;
        continue;
      }
      if (c == GOTO && !labels.empty()) {
        // a goto to a label of this block resumes here; any other leaves the block
        auto it = std::find_if(labels.begin(), labels.end(), [&](const auto& l) { return l.first == f.target; });
        if (it != labels.end()) {
          pc = it->second;
          continue;
        }
      }
      return c;
    }
    return ON;
  }
};
struct If final : Stmt {
  std::unique_ptr<Expr> c;
  Block then_b, else_b;
  int exec(Frame& f) override { return c->eval(f) ? then_b.exec(f) : else_b.exec(f); }
};
struct Goto final : Stmt {
  int label;
  explicit Goto(int l) : label(l) {}
  int exec(Frame& f) override {
    f.target = label;
    return GOTO;
  }
};
struct Return final : Stmt {
  std::unique_ptr<Expr> x;  // null for (return)
  int exec(Frame& f) override {
    if (x) f.ret = x->eval(f);
    return RETURN;
  }
};

constexpr std::size_t kNestedLabel = SIZE_MAX - 1;  // label_pos of a label inside a block (Block::labels has it)

static int exec_top(Fn* fn, Frame& f) {
  std::size_t pc = 0, n = fn->body.size();
  while (pc < n) {
    int c = fn->body[pc]->exec(f);
    if (c == ON) {
      ++pc;
    } else if (c == GOTO) {
      pc = fn->label_pos[f.target];
      if (pc == kNestedLabel) {
        std::fprintf(stderr, "nfcast-rb: %s: a goto into a block from outside it\n", fn->name.c_str());
        std::abort();
      }
    } else {
      return c;
    }
  }
  return ON;
}

// ---- building the tree ----

struct Builder {
  Module& m;
  Fn* fn = nullptr;
  std::map<std::string, std::size_t> slot_off;
  std::map<std::string, int> labels;
  std::unordered_map<unsigned, unsigned> reg_map;
  // registers the function defines once, by a let of a constant address in its slots: each use is that address, and
  // the let itself is dropped (the IR computes most slot addresses this way, one register per access)
  std::unordered_map<std::string, int> defs;
  std::unordered_map<std::string, std::size_t> slot_reg;
  std::vector<Rep> reg_rep;  // the type of each register (its let), for the operations on it
  std::unordered_set<std::string> f64_regs;  // the registers a let gives the type double (found before the body is built)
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
      if (s == "long" || s == "long_long" || s == "unsigned_long" || s == "unsigned_long_long") return {Rep::W64, 8, 8};
      if (s == "double") return {Rep::F64, 8, 8};
      fail("unsupported type " + s);
    }
    const std::string& h = t.head();
    if (h == "ptr") return {Rep::W64, 8, 8};
    if (h == "const" && t.kids.size() == 2) return type(t.kids[1]);
    if (h == "struct") return {Rep::W64, 8, 8};  // MV, by address only
    if (h == "array" && t.kids.size() == 3) {
      Ty e = type(t.kids[2]);
      std::uint32_t n = static_cast<std::uint32_t>(std::strtoul(t.kids[1].text.c_str(), nullptr, 10));
      return {Rep::W64, e.size * n, e.align};
    }
    fail("unsupported type " + h);
  }

  unsigned reg_index(const Sx& x) {
    if (x.kind != Sx::Atom || x.text.size() < 2 || x.text[0] != '%') fail("expected a register, got " + x.text);
    // the IR's register numbers are sparse (a parameter can be %90000): each function numbers its own densely, the
    // parameters first, in order
    unsigned name = static_cast<unsigned>(std::strtoul(x.text.c_str() + 1, nullptr, 10));
    auto [it, fresh] = reg_map.try_emplace(name, fn->nregs);
    if (fresh) ++fn->nregs;
    unsigned i = it->second;
    if (reg_rep.size() <= i) reg_rep.resize(i + 1, Rep::W64);
    return i;
  }

  Fn* module_fn(const std::string& name) {
    auto it = m.by_name.find(name);
    return it == m.by_name.end() ? nullptr : it->second;
  }

  void count_defs(const Sx& x) {
    if (x.kind != Sx::List) return;
    const std::string& h = x.head();
    if ((h == "let" || h == "set") && x.kids.size() >= 3 && x.kids[1].kind == Sx::Atom) ++defs[x.kids[1].text];
    if (h == "let" && x.kids.size() == 4 && x.kids[1].kind == Sx::Atom && x.kids[2].kind == Sx::Atom &&
        x.kids[2].text == "double")
      f64_regs.insert(x.kids[1].text);
    for (const Sx& k : x.kids) count_defs(k);
  }

  // whether the expression X is a double
  bool is_f64(const Sx& x) {
    if (x.kind == Sx::Atom) return !x.text.empty() && x.text[0] == '%' && f64_regs.count(x.text);
    const std::string& h = x.head();
    if (h == "i2f" || h == "fadd" || h == "fsub" || h == "fmul" || h == "fdiv") return true;
    if ((h == "load" || h == "call" || h == "const") && x.kids.size() >= 2) return x.kids[1].kind == Sx::Atom && x.kids[1].text == "double";
    return false;
  }

  // the constant offset into the slots that the address expression X is, or -1
  long long slot_const(const Sx& x) {
    if (x.kind == Sx::Str && x.prefix == '$') {
      auto it = slot_off.find(x.text);
      return it == slot_off.end() ? -1 : static_cast<long long>(it->second);
    }
    if (x.kind == Sx::Atom && !x.text.empty() && x.text[0] == '%') {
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

  std::unique_ptr<Expr> expr(const Sx& x) {
    if (x.kind == Sx::Atom) {
      if (!x.text.empty() && x.text[0] == '%') {
        auto it = slot_reg.find(x.text);
        if (it != slot_reg.end()) return std::make_unique<SlotAddr>(it->second);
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
        if (it == m.globals.end()) fail("unknown global " + x.text);
        return std::make_unique<Const>(reinterpret_cast<u64>(it->second));
      }
      if (x.prefix == '&') {
        if (Fn* f = module_fn(x.text)) return std::make_unique<FnAddr>(f);
        void* p = dlsym(RTLD_DEFAULT, x.text.c_str());
        if (!p) fail("unresolved function " + x.text);
        return std::make_unique<Const>(reinterpret_cast<u64>(p));
      }
      fail("unexpected string");
    }
    const std::string& h = x.head();
    if (h == "const" && x.kids.size() == 3) {
      Ty t = type(x.kids[1]);
      const std::string& v = x.kids[2].text;
      u64 bits = v[0] == '-' ? static_cast<u64>(std::strtoll(v.c_str(), nullptr, 10)) : std::strtoull(v.c_str(), nullptr, 10);
      if (v == "true") bits = 1;
      if (v == "false") bits = 0;
      return std::make_unique<Const>(norm(t.rep, bits));
    }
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
        if (b.kind == Sx::Atom && b.text[0] == '%') return std::make_unique<RegOffset>(reg_index(b), n);
        return std::make_unique<Offset>(expr(b), n);
      }
      return std::make_unique<OffsetDyn>(expr(x.kids[1]), expr(k));
    }
    if (h == "load" && x.kids.size() == 3) {
      Ty t = type(x.kids[1]);
      const Sx& a = x.kids[2];
      if (long long c = slot_const(a); c >= 0 && t.rep == Rep::W64 && t.size == 8)
        return std::make_unique<LoadSlot64>(static_cast<std::size_t>(c));
      if (t.rep == Rep::W64 && a.head() == "offset" && a.kids.size() == 3 && a.kids[1].kind == Sx::Atom &&
          a.kids[1].text[0] == '%' && a.kids[2].kind == Sx::Atom && a.kids[2].text[0] != '%')
        return std::make_unique<Load64RegOff>(reg_index(a.kids[1]), std::strtoll(a.kids[2].text.c_str(), nullptr, 10));
      return std::make_unique<Load>(t.rep, expr(a));
    }
    if (h == "call" && x.kids.size() >= 3) {
      Ty t = type(x.kids[1]);
      const Sx& target = x.kids[2];
      if (target.kind != Sx::Str || target.prefix != '&') fail("an indirect call");
      if (x.kids.size() - 3 > kMaxArgs) fail("a call of more than 16 arguments");
      if (Fn* f = module_fn(target.text)) {
        if (t.rep == Rep::F64) fail("a module function that returns a double");
        for (std::size_t i = 3; i < x.kids.size(); ++i)
          if (is_f64(x.kids[i])) fail("a double argument of a module function");
        auto c = std::make_unique<CallMod>();
        c->fn = f;
        for (std::size_t i = 3; i < x.kids.size(); ++i) c->args.push_back(expr(x.kids[i]));
        return c;
      }
      void* p = dlsym(RTLD_DEFAULT, target.text.c_str());
      if (!p) fail("unresolved function " + target.text);
      auto c = std::make_unique<CallExt>();
      c->p = p;
      c->r = t.rep;
      if (t.rep == Rep::F64) fail("a call of " + target.text + " that returns a double");
      int nw = 0, nd = 0;
      for (std::size_t i = 3; i < x.kids.size(); ++i) {
        if (is_f64(x.kids[i])) {
          c->fmask |= 1u << (i - 3);
          ++nd;
        } else {
          ++nw;
        }
        c->args.push_back(expr(x.kids[i]));
      }
      if (c->fmask && (nw > 6 || nd > 8)) fail("a call of " + target.text + " whose arguments do not fit in registers");
      return c;
    }
    static const std::map<std::string, FOp> fops = {
        {"fadd", FOp::Add}, {"fsub", FOp::Sub}, {"fmul", FOp::Mul}, {"fdiv", FOp::Div}, {"eq.f", FOp::Eq},
        {"ne.f", FOp::Ne},  {"lt.f", FOp::Lt},  {"le.f", FOp::Le},  {"gt.f", FOp::Gt},  {"ge.f", FOp::Ge}};
    if (auto fi = fops.find(h); fi != fops.end() && x.kids.size() == 4) {
      if (type(x.kids[1]).rep != Rep::F64) fail(h + " of a type other than double");
      return std::make_unique<FBin>(fi->second, expr(x.kids[2]), expr(x.kids[3]));
    }
    static const std::map<std::string, COp> cops = {
        {"cadd", COp::Add}, {"csub", COp::Sub}, {"cmul", COp::Mul}, {"cdiv", COp::Div}, {"crem", COp::Rem}};
    if (auto ci = cops.find(h); ci != cops.end() && x.kids.size() == 4) {
      Rep r = type(x.kids[1]).rep;
      if (r != Rep::S8 && r != Rep::S16 && r != Rep::S32 && r != Rep::W64) fail(h + " of an unsigned type");
      return std::make_unique<CBin>(ci->second, r, expr(x.kids[2]), expr(x.kids[3]));
    }
    if (h == "i2f" && x.kids.size() == 3) {
      if (type(x.kids[1]).rep != Rep::F64) fail("i2f into a type other than double");
      return std::make_unique<I2F>(expr(x.kids[2]));
    }
    static const std::map<std::string, std::pair<Op, int>> ops = {
        {"wadd", {Op::Add, 0}}, {"wsub", {Op::Sub, 0}}, {"wmul", {Op::Mul, 0}}, {"wshl", {Op::Shl, 0}},
        {"cshl", {Op::Shl, 0}}, {"cshr", {Op::Shr, 0}}, {"and", {Op::And, 0}}, {"or", {Op::Or, 0}},
        {"xor", {Op::Xor, 0}}, {"eq", {Op::Eq, 0}}, {"ne", {Op::Ne, 0}}, {"lt.s", {Op::Lt, 1}}, {"le.s", {Op::Le, 1}},
        {"gt.s", {Op::Gt, 1}}, {"ge.s", {Op::Ge, 1}}, {"lt.u", {Op::Lt, 2}}, {"le.u", {Op::Le, 2}},
        {"gt.u", {Op::Gt, 2}}, {"ge.u", {Op::Ge, 2}}};
    auto it = ops.find(h);
    if (it != ops.end() && x.kids.size() == 4) {
      Ty t = type(x.kids[1]);
      Op op = it->second.first;
      bool sgn = it->second.second == 1 || (it->second.second == 0 && is_signed(t.rep));
      // the small-integer test: (eq long (and long X (const long 1)) (const long 1))
      if (op == Op::Eq && t.rep == Rep::W64 && x.kids[2].head() == "and" && x.kids[2].kids.size() == 4) {
        const Sx& one = x.kids[3];
        const Sx& mask = x.kids[2].kids[3];
        if (one.head() == "const" && one.kids.size() == 3 && one.kids[2].text == "1" && mask.head() == "const" &&
            mask.kids.size() == 3 && mask.kids[2].text == "1")
          return std::make_unique<LowBitSet>(expr(x.kids[2].kids[2]));
      }
      // a comparison of a narrower type compares its normalized values: signed ones sign-extended, unsigned ones zero-
      // extended (norm), so the 64-bit comparison of BinT gives the narrow one's answer
      bool fast = op != Op::Shl && op != Op::Shr && op != Op::Xor;
      if (fast) return bin_node(op, t.rep, sgn, x.kids[2], x.kids[3]);
      return std::make_unique<Bin>(op, t.rep, sgn, expr(x.kids[2]), expr(x.kids[3]));
    }
    fail("unsupported expression (" + h + ")");
  }

  template <Op O>
  std::unique_ptr<Expr> bin_of(Rep r, bool sgn, const Sx& a, const Sx& b) {
    bool ra = a.kind == Sx::Atom && a.text[0] == '%' && !slot_reg.count(a.text);
    bool rb = b.kind == Sx::Atom && b.text[0] == '%' && !slot_reg.count(b.text);
    if (ra && b.head() == "const") {
      auto c = expr(b);
      Frame none{};
      return std::make_unique<BinRK<O>>(r, sgn, reg_index(a), c->eval(none));
    }
    if (ra && rb) return std::make_unique<BinRR<O>>(r, sgn, reg_index(a), reg_index(b));
    return std::make_unique<BinT<O>>(r, sgn, expr(a), expr(b));
  }
  std::unique_ptr<Expr> bin_node(Op op, Rep r, bool sgn, const Sx& a, const Sx& b) {
    switch (op) {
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

  // the statements of XS from FROM into OUT; BLK is the block OUT belongs to, or null at the function's top level
  void stmts(const std::vector<Sx>& xs, std::size_t from, std::vector<std::unique_ptr<Stmt>>& out, Block* blk) {
    for (std::size_t i = from; i < xs.size(); ++i) {
      const Sx& x = xs[i];
      const std::string& h = x.head();
      if (h == "slot") continue;
      if (h == "label") {
        int l = label(x.kids[1].text);
        if (fn->label_pos[static_cast<std::size_t>(l)] != SIZE_MAX) fail("a label defined twice");
        if (blk) {
          blk->labels.emplace_back(l, out.size());
          fn->label_pos[static_cast<std::size_t>(l)] = kNestedLabel;
        } else {
          fn->label_pos[static_cast<std::size_t>(l)] = out.size();
        }
        continue;
      }
      if (auto st = stmt(x)) out.push_back(std::move(st));
    }
  }

  int label(const std::string& name) {
    auto it = labels.find(name);
    if (it != labels.end()) return it->second;
    int n = static_cast<int>(labels.size());
    labels[name] = n;
    fn->label_pos.push_back(SIZE_MAX);
    return n;
  }

  std::unique_ptr<Stmt> stmt(const Sx& x) {
    const std::string& h = x.head();
    if (h == "let" && x.kids.size() == 4 && defs[x.kids[1].text] == 1) {
      if (long long c = slot_const(x.kids[3]); c >= 0) {
        slot_reg[x.kids[1].text] = static_cast<std::size_t>(c);
        return nullptr;
      }
    }
    if ((h == "let" && x.kids.size() == 4) || (h == "set" && x.kids.size() == 3)) {
      unsigned r = reg_index(x.kids[1]);
      if (h == "let") reg_rep[r] = type(x.kids[2]).rep;
      const Sx& e = x.kids.back();
      return std::make_unique<SetReg>(r, expr(e));
    }
    if (h == "eval" && x.kids.size() == 2) return std::make_unique<EvalS>(expr(x.kids[1]));
    if (h == "store" && x.kids.size() == 4) {
      Ty t = type(x.kids[1]);
      const Sx& a = x.kids[2];
      if (long long c = slot_const(a); c >= 0 && t.rep == Rep::W64 && t.size == 8)
        return std::make_unique<StoreSlot64>(static_cast<std::size_t>(c), expr(x.kids[3]));
      if (t.rep == Rep::W64 && a.head() == "offset" && a.kids.size() == 3 && a.kids[1].kind == Sx::Atom &&
          a.kids[1].text[0] == '%' && a.kids[2].kind == Sx::Atom && a.kids[2].text[0] != '%')
        return std::make_unique<Store64RegOff>(reg_index(a.kids[1]), std::strtoll(a.kids[2].text.c_str(), nullptr, 10),
                                               expr(x.kids[3]));
      return std::make_unique<Store>(t.rep, expr(a), expr(x.kids[3]));
    }
    if (h == "if" && x.kids.size() >= 3) {
      auto s = std::make_unique<If>();
      s->c = expr(x.kids[1]);
      for (std::size_t i = 2; i < x.kids.size(); ++i) {
        const Sx& part = x.kids[i];
        if (part.head() == "then") {
          stmts(part.kids, 1, s->then_b.list, &s->then_b);
        } else if (part.head() == "else") {
          stmts(part.kids, 1, s->else_b.list, &s->else_b);
        } else {
          fail("unexpected part of an if: " + part.head());
        }
      }
      return s;
    }
    if (h == "goto" && x.kids.size() == 2) return std::make_unique<Goto>(label(x.kids[1].text));
    if (h == "return") {
      auto s = std::make_unique<Return>();
      if (x.kids.size() == 2) s->x = expr(x.kids[1]);
      return s;
    }
    fail("unsupported statement (" + h + ")");
  }

  void function(const Sx& x, Fn* f) {
    fn = f;
    slot_off.clear();
    labels.clear();
    reg_rep.clear();
    reg_map.clear();
    defs.clear();
    f64_regs.clear();
    slot_reg.clear();
    count_defs(x);
    // the slots, in order, each aligned
    std::size_t off = 0;
    for (std::size_t i = 2; i < x.kids.size(); ++i) {
      const Sx& k = x.kids[i];
      if (k.head() != "slot") continue;
      if (k.kids.size() < 5) fail("malformed slot");
      std::size_t size = std::strtoull(k.kids[3].text.c_str(), nullptr, 10);
      std::size_t align = std::strtoull(k.kids[4].text.c_str(), nullptr, 10);
      if (align == 0) align = 1;
      off = (off + align - 1) / align * align;
      slot_off[k.kids[1].text] = off;
      off += size;
    }
    f->slots_size = off;
    std::size_t body_from = 2;
    while (body_from < x.kids.size() && (x.kids[body_from].head() == "ret" || x.kids[body_from].head() == "params"))
      ++body_from;
    for (std::size_t i = 2; i < body_from; ++i)
      if (x.kids[i].head() == "params")
        for (std::size_t k = 1; k < x.kids[i].kids.size(); ++k) reg_index(x.kids[i].kids[k].kids[1]);
    stmts(x.kids, body_from, f->body, nullptr);
    for (std::size_t p : f->label_pos)
      if (p == SIZE_MAX) fail("a goto to a label the function does not have");
    fn = nullptr;
  }
};

Module* load(const std::string& text, std::string* err) {
  auto m = std::make_unique<Module>();
  try {
    Reader rd(text);
    std::vector<Sx> top;
    while (!rd.at_end()) top.push_back(rd.read());
    Builder b(*m);
    // first the globals, the data and the functions' names and signatures (calls refer to functions defined later)
    for (const Sx& x : top) {
      const std::string& h = x.head();
      if (h == "global" || h == "data") {
        if (x.kids.size() < 4 || x.kids[1].kind != Sx::Str) throw ParseError{"malformed " + h};
        const std::string& name = x.kids[1].text;
        std::size_t size = 0;
        std::string bytes;
        if (h == "global") {
          size = std::strtoull(x.kids[3].text.c_str(), nullptr, 10);
          for (const Sx& k : x.kids)
            if (k.head() == "init")
              for (const Sx& v : k.kids)
                if (v.kind == Sx::List && v.head() != "zero" && v.head() != "addr")
                  throw ParseError{"global " + name + ": an initializer other than zero or an address"};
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
        for (const Sx& k : x.kids) {
          if (k.head() == "ret" && k.kids.size() == 2) f->ret = b.type(k.kids[1]);
          if (k.head() == "params")
            for (std::size_t i = 1; i < k.kids.size(); ++i) f->params.push_back(b.type(k.kids[i].kids.back()));
        }
        m->by_name[f->name] = f.get();
        m->fns.push_back(std::move(f));
      } else if (h == "ir-module" || h == "producer" || h == "abi-type") {
        continue;
      } else {
        throw ParseError{"unsupported top-level form (" + h + ")"};
      }
    }
    // then the globals' address initializers, (addr OFFSET TYPE @"name" ADDEND) or &"name": the address of a global, the
    // data or a function, at OFFSET in the global (every global has been allocated above, so the order does not matter)
    for (const Sx& x : top) {
      if (x.head() != "global") continue;
      const std::string& name = x.kids[1].text;
      auto* base = static_cast<unsigned char*>(m->globals[name]);
      std::size_t size = std::strtoull(x.kids[3].text.c_str(), nullptr, 10);
      for (const Sx& k : x.kids) {
        if (k.head() != "init") continue;
        for (const Sx& v : k.kids) {
          if (v.head() != "addr") continue;
          if (v.kids.size() != 5) throw ParseError{"global " + name + ": malformed addr"};
          std::size_t off = std::strtoull(v.kids[1].text.c_str(), nullptr, 10);
          if (off + 8 > size) throw ParseError{"global " + name + ": an addr past its end"};
          const Sx& t = v.kids[3];
          u64 addr = 0;
          if (t.kind == Sx::Str && t.prefix == '@') {
            auto it = m->globals.find(t.text);
            if (it == m->globals.end()) throw ParseError{"global " + name + ": unknown global " + t.text};
            addr = reinterpret_cast<u64>(it->second);
          } else if (t.kind == Sx::Str && t.prefix == '&') {
            auto it = m->by_name.find(t.text);
            void* p = it != m->by_name.end() ? tramp_of(it->second) : dlsym(RTLD_DEFAULT, t.text.c_str());
            if (!p) throw ParseError{"global " + name + ": unresolved function " + t.text};
            addr = reinterpret_cast<u64>(p);
          } else {
            throw ParseError{"global " + name + ": an addr of neither a global nor a function"};
          }
          addr += static_cast<u64>(std::strtoll(v.kids[4].text.c_str(), nullptr, 10));
          std::memcpy(base + off, &addr, 8);
        }
      }
    }
    std::size_t k = 0;
    for (const Sx& x : top)
      if (x.head() == "function") b.function(x, m->fns[k++].get());
  } catch (const ParseError& e) {
    if (err) *err = e.msg;
    return nullptr;
  }
  g_module = m.get();
  return m.release();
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

}  // namespace nfcast_rb
