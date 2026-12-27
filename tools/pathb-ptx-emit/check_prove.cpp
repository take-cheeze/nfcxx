// prove_checks (--check-prove, on by default): drops the device checks of a function's PTX text that can never fail.
//
// A check is the emitter's `setp.ge.u32 P, I, N; @P trap;` (an index against its array's length, Fn::stmt's (bounds)) or
// `setp.eq.u64 P, A, 0; @P trap;` (a null pointer). The pass computes, for each 32- and 64-bit integer register, an
// interval that holds every value the register ever takes in the function (flow-insensitive: the hull of what each of
// its definitions can produce, iterated to a fixpoint, a register redefined too often widened to "unknown"), and drops a
// check whose register's interval is inside the allowed range: that check's trap can never be taken.
//
// The intervals start from what is known of the special registers: %tid.{x,y,z} < .maxntid (the kernel's
// __launch_bounds__: a larger block does not launch), and the hardware's limits otherwise (1024, 1024, 64). A
// __builtin_assume(x) of the source adds facts: the emitter makes it a check of its own (`// nfcxx-assume Q` before
// `@Q trap;`, Fn::call_site), so x is tested, not trusted, and after that trap x holds. A fact that bounds an expression
// of special registers (32*threadIdx.y + threadIdx.x < 128 in llama.cpp's flash_attn_ext_vec) bounds each register of it
// (threadIdx.y <= 3): the special registers are constant in a thread, so the bound holds in the whole execution of any
// thread that passed the assume check. The intervals that use a fact are therefore used only for the checks the
// assume's trap dominates (in the control-flow graph of the text): a thread that reaches such a check has passed it.
// An assume whose fact no dropped check needed is a hint only, and its test goes too (as without checks).
//
// Repeated checks. A value a thread computes from immediates, special registers and kernel parameters alone (inv_key: the
// same pure operation of such values at every definition of its register) is the same wherever the thread reads it. A
// check of such a value whose trap is dominated by the trap of a check of the same value against no larger a bound (or,
// for a null check, of the same pointer) cannot fail: the thread passed the earlier one. llama.cpp's mul_mat_vec_q
// checks threadIdx.y - 1 < 3 at each of its eight shared stores and threadIdx.x < 32 in each row of its tail.
//
// Branch facts (--check-branch-facts). A check that stays may still be decided by the branches before it: a block entered
// from one branch only is entered with the branch's predicate known, and what the predicate's definition says of a
// register (tid < 64) bounds the register where no write of it lies between the test and the check (each_block_fact,
// bound_at). llama.cpp's flash_attn_ext_vec tests `tid < D` before its KQ[... + tid] reads, `j >= ncols` (break) before
// the sinks' KQ_max[j], and `tid < ncols` before dst_meta's KQ_max[tid].
//
// Warp traps (--check-vote). A check that stays traps in its own thread; ptxas then guards each later shuffle with a
// divergence test and WARPSYNC copies. Where ptxas knows the warp is converged (straight code from a barrier or the
// kernel's entry, past branches whose other way returns or whose predicate is the block's, and outside loops) and a
// shuffle or vote follows, the trap becomes the warp's: activemask, vote.sync.any of the predicate, a trap on the vote.
// A thread that fails takes part in the vote and the warp traps where it alone would have; the grid stops either way.
//
// fold_ranges (--range-fold) uses the same intervals to make an integer instruction that always gives one value a mov.
//
// Soundness. A dropped check is one that cannot fail: its register's interval holds every value the register can have in
// any execution that reaches the check. All definitions of a register are joined, wherever they are; an instruction
// whose result is not modelled makes its register unknown, as does a form whose registers the pass does not take apart
// (a vector, a|b, a call's results), and a register written only under a guard (it may keep a value nothing wrote). A
// register read before any write holds no value an instruction gave it: the emitter's registers are the IR's lets and
// promoted slots, and such a read is the source's read of an uninitialized variable (undefined behavior). The predicate
// of a dropped trap is the check's own setp (its one definition). No check is moved; checks are removed or made the
// warp's, so a failing access the analysis cannot bound still traps where it did. The intervals cost linear time: a
// worklist evaluates a definition again only when a register it reads changes, and a register widens to unknown after
// eight changes. The branch facts look at most 64 dominators up and 64 blocks back for a predicate's definition, and the
// reach sets of their path test have a budget.
#include <algorithm>
#include <cstdlib>
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "lower_arith.hpp"

namespace {

using i64 = long long;
using i128 = __int128;

const i64 kLimit32 = (1LL << 31) - 1;  // an interval stays inside [0, limit]: there the signed and unsigned values agree
const i64 kLimit64 = 1LL << 62;

struct Rng {
  int st = 0;  // 0: no value yet, 1: [lo, hi], 2: unknown
  i64 lo = 0, hi = 0;
};

Rng top() { return Rng{2, 0, 0}; }
Rng range(i64 lo, i64 hi) { return Rng{1, lo, hi}; }

struct Insn {
  size_t line = 0;
  bool guarded = false;
  std::string op;                 // the opcode with its suffixes (add.s32)
  std::vector<std::string> parts;  // op at its dots
  std::vector<std::string> ops;   // the operands, split at the commas outside braces and parentheses
};

std::string trim(const std::string &s) {
  const size_t a = s.find_first_not_of(" \t"), b = s.find_last_not_of(" \t");
  return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

// A register operand (%r12, %rd3, %p4); the special registers (%tid.x) have a dot.
bool is_reg(const std::string &t) {
  if (t.size() < 2 || t[0] != '%') return false;
  for (size_t i = 1; i < t.size(); i++)
    if (!(isalnum(static_cast<unsigned char>(t[i])) || t[i] == '_')) return false;
  return true;
}

bool parse_imm(const std::string &t, i64 &v) {
  if (t.empty()) return false;
  const char *s = t.c_str();
  char *end = nullptr;
  bool neg = false;
  if (*s == '-') {
    neg = true;
    s++;
  }
  if (!isdigit(static_cast<unsigned char>(*s))) return false;
  unsigned long long u = (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) ? std::strtoull(s + 2, &end, 16) : std::strtoull(s, &end, 10);
  if (end && (*end == 'U' || *end == 'u')) end++;
  if (!end || *end != 0 || u > static_cast<unsigned long long>(kLimit64)) return false;
  v = neg ? -static_cast<i64>(u) : static_cast<i64>(u);
  return true;
}

// the registers named in a text (a vector operand, a call's results)
void regs_in(const std::string &t, std::vector<std::string> &out) {
  for (size_t k = t.find('%'); k != std::string::npos; k = t.find('%', k + 1)) {
    size_t e = k + 1;
    while (e < t.size() && (isalnum(static_cast<unsigned char>(t[e])) || t[e] == '_')) e++;
    if (e < t.size() && t[e] == '.') continue;  // a special register
    out.push_back(t.substr(k, e - k));
  }
}

int type_bits(const std::string &t) {
  if (t == "s32" || t == "u32" || t == "b32") return 32;
  if (t == "s64" || t == "u64" || t == "b64") return 64;
  return 0;
}

std::vector<std::string> split_dots(const std::string &op) {
  std::vector<std::string> r;
  size_t p = 0;
  while (true) {
    const size_t q = op.find('.', p);
    r.push_back(op.substr(p, q == std::string::npos ? std::string::npos : q - p));
    if (q == std::string::npos) break;
    p = q + 1;
  }
  return r;
}

class Prover {
 public:
  Prover(std::vector<std::string> &lines, const std::vector<std::string> &prologue, long long maxntid, bool kernel,
         const std::function<std::string(const std::string &)> &fresh)
      : body_(lines), npro_(prologue.size()), kernel_(kernel), fresh_(fresh) {
    all_.reserve(prologue.size() + lines.size());
    for (const std::string &l : prologue) all_.push_back(&l);
    for (const std::string &l : lines) all_.push_back(&l);
    const i64 m = maxntid > 0 ? maxntid : 1024;
    spec0_["%tid.x"] = range(0, m - 1);
    spec0_["%tid.y"] = range(0, m - 1);
    spec0_["%tid.z"] = range(0, std::min<i64>(m, 64) - 1);
    spec0_["%ntid.x"] = range(1, m);
    spec0_["%ntid.y"] = range(1, m);
    spec0_["%ntid.z"] = range(1, std::min<i64>(m, 64));
    spec0_["%laneid"] = range(0, 31);
    for (const char *a : {"x", "y", "z"}) {
      spec0_[std::string("%ctaid.") + a] = range(0, kLimit32 - 1);
      spec0_[std::string("%nctaid.") + a] = range(1, kLimit32);
    }
  }

  // ---- low bits
  //
  // What is known of a register's low bits: its value is v modulo 2^n, at each of its definitions (n = 0: nothing, 64: the
  // value itself). A loop's counter that starts at 0 and goes by 16 is 0 modulo 16, where its interval is unknown. The
  // values of a register's definitions are joined to the bits they agree in, so the fixpoint only ever loses bits.
  struct Low {
    int n = -1;  // -1: no value yet
    unsigned long long v = 0;
  };
  static Low low(int n, unsigned long long v) { return Low{n, n >= 64 ? v : n <= 0 ? 0 : v & ((1ULL << n) - 1)}; }
  static int trailing_zeros(const Low &a) { return a.v == 0 ? a.n : std::min(a.n, __builtin_ctzll(a.v)); }

  template <class Get>
  static Low eval_low(const Insn &in, const Get &get) {
    const std::vector<std::string> &p = in.parts;
    const std::string &base = p[0];
    const bool wide = p.size() == 3 && p[1] == "wide";
    const int src = type_bits(p.back()), bits = base == "cvt" && p.size() == 3 ? type_bits(p[1]) : wide ? 2 * src : src;
    if (bits == 0 || src == 0 || bits > 64 || in.ops.size() < 2) return low(0, 0);
    std::vector<Low> a;
    for (size_t k = 1; k < in.ops.size(); k++) {
      a.push_back(get(in.ops[k]));
      if (a.back().n < 0) return Low{};
    }
    const Low none = low(0, 0);
    // a result in a 32-bit register: its low 32 bits are what is known at most. The operands of a wide instruction and of a
    // cvt are read as SRC bits
    auto fit = [&](int n, unsigned long long v) { return low(std::min(n, bits), v); };
    auto sum = [&](const Low &x, const Low &y) { return low(std::min(x.n, y.n), x.v + y.v); };
    auto product = [&](Low x, Low y) {
      x = low(std::min(x.n, src), x.v), y = low(std::min(y.n, src), y.v);
      // (x + i 2^m) (y + j 2^n) = x y + x j 2^n + y i 2^m + i j 2^(m + n)
      return low(std::min({trailing_zeros(x) + y.n, trailing_zeros(y) + x.n, 64}), x.v * y.v);
    };
    if (base == "mov" && p.size() == 2 && a.size() == 1) return fit(a[0].n, a[0].v);
    if (base == "cvt" && p.size() == 3 && a.size() == 1) return fit(std::min(a[0].n, src), a[0].v);
    if (base == "add" && p.size() == 2 && a.size() == 2) return fit(sum(a[0], a[1]).n, a[0].v + a[1].v);
    if (base == "sub" && p.size() == 2 && a.size() == 2) return fit(std::min(a[0].n, a[1].n), a[0].v - a[1].v);
    if ((base == "mul" || base == "mad") && p.size() == 3 && (wide || p[1] == "lo") && a.size() == (base == "mul" ? 2u : 3u)) {
      Low r = product(a[0], a[1]);
      if (base == "mad") r = sum(r, a[2]);
      return fit(r.n, r.v);
    }
    if ((base == "shl" || base == "shr") && p.size() == 2 && a.size() == 2 && a[1].n >= 32 && a[1].v < static_cast<unsigned>(bits)) {
      const int k = static_cast<int>(a[1].v), n = std::min(a[0].n, bits);
      return base == "shl" ? fit(std::min(n + k, 64), a[0].v << k) : fit(std::max(n - k, 0), low(n, a[0].v).v >> k);
    }
    if ((base == "and" || base == "or" || base == "xor") && p.size() == 2 && a.size() == 2) {
      int n = 0;
      unsigned long long v = 0;
      for (; n < bits; n++) {
        const bool kx = n < a[0].n, ky = n < a[1].n;
        const unsigned long long x = a[0].v >> n & 1, y = a[1].v >> n & 1;
        unsigned long long b = 0;
        if (kx && ky) b = base == "and" ? x & y : base == "or" ? x | y : x ^ y;
        else if (base == "and" && ((kx && !x) || (ky && !y))) b = 0;
        else if (base == "or" && ((kx && x) || (ky && y))) b = 1;
        else break;
        v |= b << n;
      }
      return low(n, v);
    }
    if ((base == "selp" && p.size() == 2 && a.size() == 3) || ((base == "min" || base == "max") && p.size() == 2 && a.size() == 2))
      return fit(join(a[0], a[1]).n, a[0].v);
    return none;
  }
  static Low join(const Low &a, const Low &b) {
    if (a.n < 0) return b;
    if (b.n < 0) return a;
    const unsigned long long d = a.v ^ b.v;
    return low(std::min({a.n, b.n, d == 0 ? 64 : __builtin_ctzll(d)}), a.v);
  }
  Low low_operand(const std::string &t, const std::vector<Low> &val) const {
    i64 v = 0;
    if (parse_imm(t, v)) return low(64, static_cast<unsigned long long>(v));
    auto it = is_reg(t) ? reg_id_.find(t) : reg_id_.end();
    return it == reg_id_.end() ? low(0, 0) : val[it->second];
  }
  std::vector<Low> low_fixpoint() const {
    const size_t n = reg_name_.size();
    std::vector<Low> val(n);
    std::vector<size_t> work;
    std::vector<char> queued(insns_.size(), 0);
    for (size_t r = 0; r < n; r++) {
      bool plain = false;   // as in fixpoint()
      for (size_t k : defs_[r]) plain = plain || !insns_[k].guarded;
      if (opaque_[r] || !plain) val[r] = low(0, 0);
      else
        for (size_t k : defs_[r]) {
          work.push_back(k);
          queued[k] = 1;
        }
    }
    std::reverse(work.begin(), work.end());
    while (!work.empty()) {
      const size_t k = work.back();
      work.pop_back();
      queued[k] = 0;
      Low &cur = val[dest_[k]];
      if (cur.n == 0) continue;
      const Low nv = join(cur, eval_low(insns_[k], [&](const std::string &t) { return low_operand(t, val); }));
      if (nv.n == cur.n) continue;  // a join only loses bits: with as many of them it is the same
      cur = nv;
      for (size_t u : users_[dest_[k]])
        if (!queued[u] && dest_[u] >= 0) {
          queued[u] = 1;
          work.push_back(u);
        }
    }
    for (Low &v : val)
      if (v.n < 0) v = low(0, 0);
    return val;
  }

  // fold_ranges: an integer instruction whose result the intervals show is one value c at each of its register's
  // definitions becomes mov c. llama.cpp's mul_mat_vec_q divides tid by 2 as a signed int (the emitter's shr.s32 t, x, 31;
  // shr.u32; add; shr.s32 sequence); tid is non-negative, so the sign's shift is 0 and ptxas folds the rest away (nvcc
  // divides unsigned there). So does one whose result the low bits of its operands give: `j >> 1 & 1` of a j that goes by 16.
  // What a 32-bit register holds, as a function of another one's value (Sym: of register ROOT as its write VER left it), followed through
  // the copies between two labels:
  //   Sum:   neg ? c - ROOT : ROOT + c
  //   Bits:  its low W bits are the bits of ROOT from C on (what is above them is not known)
  //   Top8:  bits C..C+7 of ROOT, in its top byte; the rest is 0
  // Two sequences become one instruction: 2^(e + 127 << 23) of an exponent e, (e + c) << k, is mad.lo e, 2^k, c << k (ptxas makes it a
  // LEA), and a signed byte of a word, ((x >> c) << 24) >> 24, is bfe.s32 x, c, 8.
  struct Sym {
    enum Kind { Sum, Bits, Top8 } kind = Sum;
    int root = -1;
    unsigned ver = 0;
    bool neg = false;
    unsigned c = 0;
    int w = 32;
  };
  std::unordered_map<int, Sym> sym_;
  std::vector<unsigned> writes_;

  // the instruction that replaces IN ("" for none); records what IN gives its register. KNOWN: an operand's constant
  template <class Known>
  std::string combine(const Insn &in, int dest, const Known &known) {
    const std::vector<std::string> &p = in.parts;
    const auto sym = [&](const std::string &t) {
      Sym v;
      auto it = is_reg(t) ? reg_id_.find(t) : reg_id_.end();
      if (it == reg_id_.end() || opaque_[it->second]) return v;   // (opaque: writes_ does not count all its writes)
      if (auto k = sym_.find(it->second); k != sym_.end()) return k->second;
      v.root = it->second;
      v.ver = writes_[it->second];
      return v;
    };
    const auto live = [&](const Sym &v) { return v.root >= 0 && writes_[v.root] == v.ver; };
    std::string out;
    Sym r;
    unsigned c = 0;
    const bool one = p.size() == 2 && type_bits(p[1]) == 32;
    if (!in.guarded && in.ops.size() >= 2) {
      const std::string &x = in.ops[1];
      if (in.ops.size() == 2) {
        const bool cvt = p[0] == "cvt" && p.size() == 3 && type_bits(p[1]) == 32 && type_bits(p[2]) == 32 && p[1][0] != 'f' && p[2][0] != 'f';
        if ((p[0] == "mov" && one && p[1][0] != 'f') || cvt) r = sym(x);
      } else if (in.ops.size() == 3 && one && p[1][0] != 'f') {
        const std::string &y = in.ops[2];
        const Sym v = sym(x);
        if (p[0] == "add" || p[0] == "sub") {
          if (known(y, c) && v.kind == Sym::Sum) {
            r = v;
            r.c += p[0] == "add" ? c : 0u - c;
          } else if (const Sym u = sym(y); known(x, c) && u.kind == Sym::Sum) {
            r = u;
            if (p[0] == "sub") r.neg = !u.neg, r.c = c - u.c;
            else r.c += c;
          }
        } else if ((p[0] == "shr" || p[0] == "and") && known(y, c) && ((v.kind == Sym::Sum && !v.neg && v.c == 0) || v.kind == Sym::Bits)) {
          const int w = v.kind == Sym::Bits ? v.w : 32;
          const int n = p[0] == "shr" ? (c < 32 ? w - static_cast<int>(c) : 0) : std::min(w, ~c == 0 ? 32 : __builtin_ctz(~c));
          if (n >= 8) {
            r = v;
            r.kind = Sym::Bits;
            r.w = n;
            r.c = (v.kind == Sym::Bits ? v.c : 0) + (p[0] == "shr" ? c : 0);
          }
        } else if (p[0] == "shl" && known(y, c) && c < 32) {
          if (v.kind == Sym::Sum && (v.neg || v.c != 0) && c >= 16 && live(v))
            out = "mad.lo.s32 " + in.ops[0] + ", " + reg_name_[v.root] + ", " + std::to_string(v.neg ? -(i64(1) << c) : i64(1) << c) + ", " +
                  std::to_string(static_cast<int>(v.c << c)) + ";";
          if (c == 24 && v.root >= 0 && ((v.kind == Sym::Sum && !v.neg && v.c == 0) || v.kind == Sym::Bits)) {
            r = v;
            r.kind = Sym::Top8;
            r.c = v.kind == Sym::Bits ? v.c : 0;
          }
        } else if (p[0] == "shr" && p[1] == "s32" && known(y, c) && c == 24 && v.kind == Sym::Top8 && live(v) && v.c != 0) {
          out = v.c == 24 ? "shr.s32 " + in.ops[0] + ", " + reg_name_[v.root] + ", 24;"
                          : "bfe.s32 " + in.ops[0] + ", " + reg_name_[v.root] + ", " + std::to_string(v.c) + ", 8;";
        }
      }
    }
    writes_[dest]++;
    if (r.root >= 0 && !opaque_[dest]) sym_[dest] = r;
    else sym_.erase(dest);
    return out;
  }

  void fold() {
    parse();
    writes_.assign(reg_name_.size(), 0);
    const std::vector<Rng> r0 = fixpoint(spec0_);
    const std::vector<Low> l0 = low_fixpoint();
    static const std::unordered_set<std::string> ops = {"add", "sub", "mul", "mad", "shl", "shr", "and", "or",
                                                       "xor", "rem", "div", "min", "max", "selp", "cvt"};
    // the low bits in the order of the text: between two labels a register holds what its last definition gave it (the
    // copies of an unrolled loop's body write the same registers: j + 2 in one, j + 4 in the next)
    std::unordered_map<int, Low> now;
    size_t from = 0;
    for (size_t k = 0; k < insns_.size(); k++) {
      const Insn &in = insns_[k];
      for (; from < in.line; from++)
        if (!all_[from]->empty() && all_[from]->back() == ':') now.clear(), sym_.clear();
      Low lo;
      std::string shorter;
      if (dest_[k] >= 0) {
        const auto held = [&](int r) { auto it = now.find(r); return it == now.end() ? l0[r] : it->second; };
        lo = opaque_[dest_[k]] ? low(0, 0) : eval_low(in, [&](const std::string &t) {
          auto it = is_reg(t) ? reg_id_.find(t) : reg_id_.end();
          return it == reg_id_.end() ? low_operand(t, l0) : held(it->second);
        });
        shorter = combine(in, dest_[k], [&](const std::string &t, unsigned &c) {
          auto it = is_reg(t) ? reg_id_.find(t) : reg_id_.end();
          const Low v = it == reg_id_.end() ? low_operand(t, l0) : opaque_[it->second] ? low(0, 0) : held(it->second);
          c = static_cast<unsigned>(v.v);
          return v.n >= 32;
        });
        if (opaque_[dest_[k]]) shorter.clear();
        now[dest_[k]] = in.guarded ? join(held(dest_[k]), lo) : lo;
      }
      if (!shorter.empty() && in.line >= npro_) {
        std::string &l = body_[in.line - npro_];
        l = l.substr(0, l.find_first_not_of(" \t")) + shorter;
      }
      if (in.guarded || in.line < npro_ || in.ops.empty() || !is_reg(in.ops[0]) || !ops.count(in.parts[0])) continue;
      const int r = reg_id_.at(in.ops[0]);
      Rng v = r0[r];
      if (v.st != 1 || v.lo != v.hi) {
        const int width = in.parts[0] == "cvt" ? (in.parts.size() == 3 ? type_bits(in.parts[1]) : 0) : type_bits(in.parts.back());
        const unsigned long long c = low(32, lo.v).v;
        if (width != 32 || in.parts[1] == "wide" || lo.n < 32 || c > static_cast<unsigned long long>(kLimit32)) continue;
        v = range(static_cast<i64>(c), static_cast<i64>(c));
      }
      int bits = in.parts[0] == "cvt" ? (in.parts.size() == 3 ? type_bits(in.parts[1]) : 0) : type_bits(in.parts.back());
      if (in.parts.size() >= 2 && in.parts[1] == "wide") bits *= 2;
      if (bits == 0) continue;
      std::string &l = body_[in.line - npro_];
      l = l.substr(0, l.find_first_not_of(" \t")) + "mov.b" + std::to_string(bits) + " " + in.ops[0] + ", " + std::to_string(v.lo) + ";";
    }
  }

  void run() {
    parse();
    if (checks_.empty() && facts_.empty()) return;
    std::vector<Rng> r0 = fixpoint(spec0_);
    r0_ = r0;
    // the facts of the assume checks, each over the intervals without facts
    std::vector<std::unordered_map<std::string, Rng>> fact_spec;
    for (const Fact &f : facts_) {
      spec_ = spec0_;
      changed_spec_ = false;
      pred_fact(f.pred, false, r0, 0);
      fact_spec.push_back(changed_spec_ ? spec_ : std::unordered_map<std::string, Rng>());
    }
    bool any_fact = false;
    for (const auto &s : fact_spec) any_fact = any_fact || !s.empty();
    if (any_fact) build_cfg();
    std::unordered_map<std::string, std::vector<Rng>> envs;  // by the set of facts that apply (a string of 0 and 1)
    std::vector<bool> drop(all_.size(), false);
    std::unordered_set<std::string> dropped_preds;
    std::vector<bool> fact_used(facts_.size(), false);
    std::vector<std::pair<std::string, size_t>> setp_lines;
    for (const Check &c : checks_) {
      std::string key(facts_.size(), '0');
      if (any_fact && cfg_ok_)
        for (size_t k = 0; k < facts_.size(); k++)
          if (!fact_spec[k].empty() && dominates(facts_[k].trap_line, c.trap_line)) key[k] = '1';
      const std::vector<Rng> *env = &r0;
      if (key.find('1') != std::string::npos) {
        auto it = envs.find(key);
        if (it == envs.end()) {
          std::unordered_map<std::string, Rng> spec = spec0_;
          for (size_t k = 0; k < facts_.size(); k++)
            if (key[k] == '1')
              for (const auto &[s, r] : fact_spec[k])
                if (r.st == 1 && spec[s].st == 1) spec[s] = range(std::max(spec[s].lo, r.lo), std::min(spec[s].hi, r.hi));
          it = envs.emplace(key, fixpoint(spec)).first;
        }
        env = &it->second;
      }
      const Insn *sd = single_def(c.pred);
      if (!sd || sd->line != c.setp_line) continue;  // the trap's predicate is the check's setp alone
      auto proved = [&](const std::vector<Rng> &e) {
        const Rng v = value_in(c.reg, e);
        return v.st == 1 && (c.null_check ? v.lo >= 1 : v.hi < c.bound);
      };
      if (proved(*env)) {
        if (env != &r0 && !proved(r0))
          for (size_t k = 0; k < facts_.size(); k++)
            if (key[k] == '1') fact_used[k] = true;
        drop[c.trap_line] = true;
        dropped_preds.insert(c.pred);
        if (c.setp_line >= npro_) setp_lines.emplace_back(c.pred, c.setp_line);
      }
    }
    // a check of a thread-invariant value (inv_key) that a passed check of the same value, against no larger a bound,
    // dominates cannot fail: llama.cpp's mul_mat_vec_q tests threadIdx.y - 1 < 3 at each of its eight shared stores and
    // threadIdx.x < 32 at each row of its tail
    if (checks_.size() > 1) {
      if (!cfg_ok_) build_cfg();
      std::unordered_map<std::string, std::vector<size_t>> by_key;  // value key => the checks of it (checks_ indices)
      for (size_t k = 0; k < checks_.size(); k++) {
        const Check &c = checks_[k];
        const Insn *sd = single_def(c.pred);
        if (!sd || sd->line != c.setp_line) continue;
        const std::string key = inv_key(c.reg, 0);
        if (!key.empty()) by_key[(c.null_check ? "n|" : "b|") + key].push_back(k);
      }
      for (const auto &[key, ks] : by_key)
        for (size_t k : ks) {
          const Check &c = checks_[k];
          if (drop[c.trap_line]) continue;
          for (size_t j : ks) {
            const Check &d = checks_[j];
            if (j == k || d.trap_line == c.trap_line || (!d.null_check && d.bound > c.bound)) continue;
            if (!dominates(d.trap_line, c.trap_line)) continue;
            drop[c.trap_line] = true;
            dropped_preds.insert(c.pred);
            if (c.setp_line >= npro_) setp_lines.emplace_back(c.pred, c.setp_line);
            break;
          }
        }
    }
    // a check the branches before it decide (each_block_fact)
    if (g_check_branch_facts) {
      if (!cfg_ok_) build_cfg();
      if (cfg_ok_)
        for (const Check &c : checks_) {
          if (drop[c.trap_line] || c.null_check) continue;
          const Insn *sd = single_def(c.pred);
          if (!sd || sd->line != c.setp_line) continue;
          const Rng v = bound_at(c.reg, c.setp_line, 0);
          if (v.st != 1 || v.hi >= c.bound) continue;
          drop[c.trap_line] = true;
          dropped_preds.insert(c.pred);
          if (c.setp_line >= npro_) setp_lines.emplace_back(c.pred, c.setp_line);
        }
    }
    // the warp's trap for a check that stays where the warp is known converged (g_check_vote)
    std::unordered_map<size_t, std::vector<std::string>> vote;
    if (g_check_vote && kernel_ && fresh_ && g_sm_num >= 70 && !checks_.empty()) {
      if (!cfg_ok_) build_cfg();
      size_t last_collective = 0;
      for (size_t li = npro_; li < all_.size(); li++) {
        const std::string &l = *all_[li];
        for (const char *w : {"shfl.sync", "vote.sync", "match.sync", "redux.sync", "bar.warp.sync"})
          if (l.find(w) != std::string::npos) last_collective = li;
      }
      if (cfg_ok_)
        for (const Check &c : checks_) {
          if (drop[c.trap_line] || c.trap_line >= last_collective || !converged_at(c.trap_line, vote, drop)) continue;
          const int b = block_of_[c.trap_line];
          if (b < 0 || reach(b, true)[b]) continue;  // in a loop: a vote there costs more than the divergence test
          const std::string &l = *all_[c.trap_line];
          const std::string ind = l.substr(0, l.find_first_not_of(" \t"));
          const std::string m = fresh_("r"), w = fresh_("p");
          vote[c.trap_line] = {ind + "activemask.b32 " + m + ";", ind + "vote.sync.any.pred " + w + ", " + c.pred + ", " + m + ";",
                               ind + "@" + w + " trap;"};
        }
    }
    // a dropped check's setp goes too when the trap was the only reader of its predicate
    if (!dropped_preds.empty()) {
      std::unordered_map<std::string, int> uses;
      for (size_t li = 0; li < all_.size(); li++) {
        if (drop[li]) continue;
        const std::string &l = *all_[li];
        for (size_t k = l.find("%p"); k != std::string::npos; k = l.find("%p", k + 2)) {
          size_t e = k + 2;
          while (e < l.size() && isdigit(static_cast<unsigned char>(l[e]))) e++;
          const std::string t = l.substr(k, e - k);
          if (dropped_preds.count(t)) uses[t]++;
        }
      }
      for (const auto &[pr, li] : setp_lines)
        if (uses[pr] == 1) drop[li] = true;  // the setp's own mention
    }
    // an assume no dropped check needed is only a hint: its test goes too (the vote and its operands are then dead)
    for (size_t k = 0; k < facts_.size(); k++) {
      drop[facts_[k].marker_line] = true;
      if (!fact_used[k]) drop[facts_[k].trap_line] = true;
    }
    std::vector<std::string> out;
    out.reserve(body_.size());
    for (size_t i = 0; i < body_.size(); i++) {
      if (drop[npro_ + i]) continue;
      auto v = vote.find(npro_ + i);
      if (v == vote.end()) out.push_back(std::move(body_[i]));
      else
        for (std::string &x : v->second) out.push_back(std::move(x));
    }
    body_ = std::move(out);
  }

 private:
  struct Check {
    size_t trap_line;
    std::string reg;
    i64 bound;
    bool null_check;
    size_t setp_line;
    std::string pred;
  };
  struct Fact {
    std::string pred;  // false after the trap
    size_t marker_line, trap_line;
  };

  std::vector<std::string> &body_;
  size_t npro_;
  bool kernel_;
  const std::function<std::string(const std::string &)> &fresh_;
  std::vector<const std::string *> all_;
  std::vector<Insn> insns_;
  std::unordered_map<std::string, int> reg_id_;
  std::vector<std::string> reg_name_;
  std::vector<std::vector<size_t>> defs_;  // register => the instructions (insns_ indices) that define it
  std::vector<std::vector<size_t>> users_;  // register => the definitions (insns_ indices) that read it
  std::vector<int> dest_;                   // instruction => the register it defines, or -1
  std::vector<int> insn_at_;                // line => its instruction (insns_ index), or -1
  std::vector<bool> opaque_;               // register => written by a form the pass does not read (a vector, a call)
  std::unordered_map<std::string, Rng> spec0_, spec_;
  bool changed_spec_ = false;
  std::vector<Check> checks_;
  std::vector<Fact> facts_;
  // the control-flow graph: the block of each line, and the immediate dominators
  bool cfg_ok_ = false;
  std::vector<int> block_of_, idom_, rpo_index_;
  struct Cond {
    std::string pred;  // "" when the block does not end in a guarded branch
    bool neg = false;  // @!P bra
    size_t line = 0;   // the branch's line
    int target = -1;   // the block it jumps to
  };
  std::vector<Cond> cond_;
  int nblocks_ = 0;
  std::vector<std::vector<int>> succ_, pred_;  // between reachable blocks
  std::vector<size_t> block_begin_, block_end_;  // a block's first and last line

  int id(const std::string &r) {
    auto it = reg_id_.find(r);
    if (it != reg_id_.end()) return it->second;
    const int n = static_cast<int>(reg_name_.size());
    reg_id_.emplace(r, n);
    reg_name_.push_back(r);
    defs_.emplace_back();
    users_.emplace_back();
    opaque_.push_back(false);
    return n;
  }

  static bool writes_nothing(const std::string &base) {
    // the instructions whose first operand is not written (a store's address, a branch's label); any other instruction
    // writes its first operand (a register, or the registers of a vector or of a|b), as PTX has it
    static const std::unordered_set<std::string> s = {"st",    "red",      "bra",       "trap",          "ret",
                                                      "exit",  "membar",   "fence",     "prefetch",      "prefetchu",
                                                      "griddepcontrol", "cp", "pmevent", "brkpt",        "call"};
    return s.count(base) > 0;
  }

  void parse() {
    insn_at_.assign(all_.size(), -1);
    std::unordered_map<std::string, size_t> setp_of;  // a check predicate => its setp (insns_ index)
    std::string pending_fact;
    size_t pending_marker = 0;
    for (size_t li = 0; li < all_.size(); li++) {
      const std::string &l = *all_[li];
      const size_t i = l.find_first_not_of(" \t");
      if (i == std::string::npos) continue;
      if (l.compare(i, 2, "//") == 0) {
        if (l.compare(i, 16, "// nfcxx-assume ") == 0 && li >= npro_) {
          pending_fact = trim(l.substr(i + 16));
          pending_marker = li;
        }
        continue;
      }
      const char c0 = l[i];
      if (c0 == '.' || c0 == '{' || c0 == '}' || l.back() == ':') continue;
      Insn in;
      in.line = li;
      size_t o = i;
      if (c0 == '@') {
        in.guarded = true;
        o = l.find_first_of(" \t", o);
        if (o == std::string::npos) continue;
        o = l.find_first_not_of(" \t", o);
        if (o == std::string::npos) continue;
      }
      const size_t e = l.find_first_of(" \t;", o);
      in.op = l.substr(o, e == std::string::npos ? std::string::npos : e - o);
      in.parts = split_dots(in.op);
      const size_t semi = l.rfind(';');
      if (e != std::string::npos && semi != std::string::npos && semi > e) {
        const std::string body = l.substr(e, semi - e);
        int depth = 0;
        std::string cur;
        for (char ch : body) {
          if (ch == '{' || ch == '(' || ch == '[') depth++;
          if (ch == '}' || ch == ')' || ch == ']') depth--;
          if (ch == ',' && depth == 0) {
            in.ops.push_back(trim(cur));
            cur.clear();
          } else {
            cur += ch;
          }
        }
        if (!trim(cur).empty() || !in.ops.empty()) in.ops.push_back(trim(cur));
      }
      const std::string base = in.op.substr(0, in.op.find('.'));
      // a check's trap
      if (in.guarded && base == "trap" && l[i + 1] == '%') {
        const std::string p = l.substr(i + 1, l.find_first_of(" \t", i) - i - 1);
        // the assume's trap: on its predicate, or on the warp's vote of it (Fn::call_site), a few lines after the marker
        if (!pending_fact.empty() && li <= code_line_after(pending_marker, 3)) {
          facts_.push_back(Fact{pending_fact, pending_marker, li});
        } else {
          auto s = setp_of.find(p);
          if (s != setp_of.end() && li >= npro_) {
            const Insn &st = insns_[s->second];
            i64 n = 0;
            if ((st.op == "setp.ge.u32" || st.op == "setp.ge.u64") && st.ops.size() == 3 && parse_imm(st.ops[2], n))
              checks_.push_back(Check{li, st.ops[1], n, false, st.line, p});
            else if (st.op == "setp.eq.u64" && st.ops.size() == 3 && st.ops[2] == "0")
              checks_.push_back(Check{li, st.ops[1], 0, true, st.line, p});
          }
        }
        pending_fact.clear();
      }
      // the registers it writes
      const size_t k = insns_.size();
      insn_at_[li] = static_cast<int>(k);
      dest_.push_back(-1);
      if (!writes_nothing(base) && !in.ops.empty()) {
        const std::string &d = in.ops[0];
        if (is_reg(d)) {
          const int r = id(d);
          defs_[r].push_back(k);
          dest_[k] = r;
          if (base == "setp") setp_of[d] = k;
          for (size_t j = 1; j < in.ops.size(); j++)
            if (is_reg(in.ops[j])) users_[id(in.ops[j])].push_back(k);
        } else {
          std::vector<std::string> rs;
          regs_in(d, rs);
          for (const std::string &r : rs) opaque_[id(r)] = true;
        }
      } else if (base == "call" && !in.ops.empty()) {
        std::vector<std::string> rs;
        regs_in(in.ops[0], rs);
        for (const std::string &r : rs) opaque_[id(r)] = true;
      }
      insns_.push_back(std::move(in));
    }
  }

  // the line of the N-th instruction after line LI
  size_t code_line_after(size_t li, int n) const {
    for (size_t k = li + 1; k < all_.size(); k++) {
      const std::string &l = *all_[k];
      const size_t i = l.find_first_not_of(" \t");
      if (i != std::string::npos && l.compare(i, 2, "//") != 0 && --n == 0) return k;
    }
    return all_.size();
  }

  // ---- intervals

  Rng operand(const std::string &t, const std::vector<Rng> &val, const std::unordered_map<std::string, Rng> &spec) const {
    i64 v = 0;
    if (parse_imm(t, v)) return range(v, v);
    if (is_reg(t)) {
      auto it = reg_id_.find(t);
      if (it == reg_id_.end()) return top();
      return val[it->second];
    }
    auto s = spec.find(t);
    return s != spec.end() ? s->second : top();
  }

  static Rng fit(i128 lo, i128 hi, int bits) {
    const i64 lim = bits == 64 ? kLimit64 : kLimit32;
    if (lo < 0 || hi > lim || lo > hi) return top();
    return range(static_cast<i64>(lo), static_cast<i64>(hi));
  }

  // what one definition can write, from the current intervals of its operands
  Rng eval(const Insn &in, const std::vector<Rng> &val, const std::unordered_map<std::string, Rng> &spec) const {
    return eval_with(in, [&](const std::string &t) { return operand(t, val, spec); });
  }
  template <class Get>
  Rng eval_with(const Insn &in, const Get &get) const {
    const std::vector<std::string> &p = in.parts;
    const std::string &base = p[0];
    // the width of the result: a cvt's is its first type
    const int bits = base == "cvt" ? (p.size() == 3 && type_bits(p[2]) != 0 ? type_bits(p[1]) : 0) : type_bits(p.back());
    if (bits == 0 || in.ops.empty()) return top();
    auto opnd = [&](size_t k) { return k < in.ops.size() ? get(in.ops[k]) : top(); };
    std::vector<Rng> a;
    for (size_t k = 1; k < in.ops.size(); k++) a.push_back(opnd(k));
    for (const Rng &r : a)
      if (r.st == 0) return Rng{};
    auto known = [&](size_t n) {
      if (a.size() < n) return false;
      for (size_t k = 0; k < n; k++)
        if (a[k].st != 1) return false;
      return true;
    };
    if (base == "mov" && p.size() == 2 && a.size() == 1) return a[0].st == 1 ? fit(a[0].lo, a[0].hi, bits) : top();
    if (base == "cvt" && a.size() == 1)
      return a[0].st == 1 ? fit(a[0].lo, a[0].hi, bits) : top();
    if (base == "add" && p.size() == 2 && known(2)) return fit(i128(a[0].lo) + a[1].lo, i128(a[0].hi) + a[1].hi, bits);
    if (base == "sub" && p.size() == 2 && known(2)) return fit(i128(a[0].lo) - a[1].hi, i128(a[0].hi) - a[1].lo, bits);
    if (base == "mul" && p.size() == 3 && (p[1] == "lo" || p[1] == "wide") && known(2)) {
      const int b = p[1] == "wide" ? 64 : bits;
      if (a[0].lo < 0 || a[1].lo < 0) return top();
      return fit(i128(a[0].lo) * a[1].lo, i128(a[0].hi) * a[1].hi, b);
    }
    if (base == "mad" && p.size() == 3 && (p[1] == "lo" || p[1] == "wide") && known(3)) {
      const int b = p[1] == "wide" ? 64 : bits;
      if (a[0].lo < 0 || a[1].lo < 0) return top();
      return fit(i128(a[0].lo) * a[1].lo + a[2].lo, i128(a[0].hi) * a[1].hi + a[2].hi, b);
    }
    if (base == "shl" && p.size() == 2 && known(2) && a[1].lo == a[1].hi && a[1].lo >= 0 && a[1].lo < bits)
      return fit(i128(a[0].lo) << a[1].lo, i128(a[0].hi) << a[1].lo, bits);
    if (base == "shr" && p.size() == 2 && a.size() == 2 && a[1].st == 1 && a[1].lo == a[1].hi && a[1].lo >= 0 && a[1].lo < bits) {
      const int k = static_cast<int>(a[1].lo);
      if (a[0].st == 1) return fit(a[0].lo >> k, a[0].hi >> k, bits);
      if (p[1][0] != 's' && k >= 1) return fit(0, ((i128(1) << bits) - 1) >> k, bits);  // any bits, shifted right
      return top();
    }
    if (base == "and" && p.size() == 2 && a.size() == 2) {
      // x & m <= m for m >= 0, whatever x is
      i64 hi = -1;
      for (const Rng &r : a)
        if (r.st == 1 && r.lo >= 0) hi = hi < 0 ? r.hi : std::min(hi, r.hi);
      return hi >= 0 ? fit(0, hi, bits) : top();
    }
    if (base == "rem" && p.size() == 2 && a.size() == 2 && a[1].st == 1 && a[1].lo == a[1].hi && a[1].lo > 0) {
      if (a[0].st == 1) return fit(0, std::min(a[0].hi, a[1].lo - 1), bits);
      if (p[1][0] == 'u') return fit(0, a[1].lo - 1, bits);
      return top();
    }
    if (base == "div" && p.size() == 2 && known(2) && a[1].lo > 0) return fit(a[0].lo / a[1].hi, a[0].hi / a[1].lo, bits);
    // only over non-negative operands: an immediate such as -1 is 0xffffffff to min.u32/max.u32, so a signed hull of it
    // would be wrong there (the registers' intervals are never negative; immediates can be)
    if ((base == "min" || base == "max") && p.size() == 2 && known(2) && a[0].lo >= 0 && a[1].lo >= 0)
      return base == "min" ? fit(std::min(a[0].lo, a[1].lo), std::min(a[0].hi, a[1].hi), bits)
                           : fit(std::max(a[0].lo, a[1].lo), std::max(a[0].hi, a[1].hi), bits);
    // one operand is known: a signed max is at least that, an unsigned min at most
    if (p.size() == 2 && a.size() == 2 && (a[0].st == 1) != (a[1].st == 1)) {
      const Rng &k = a[0].st == 1 ? a[0] : a[1];
      if (base == "max" && p[1][0] == 's' && k.lo >= 0) return fit(k.lo, static_cast<i64>((i128(1) << (bits - 1)) - 1), bits);
      if (base == "min" && p[1][0] == 'u' && k.lo >= 0) return fit(0, k.hi, bits);
    }
    if (base == "selp" && p.size() == 2 && a.size() == 3) {
      if (a[0].st != 1 || a[1].st != 1) return top();
      return fit(std::min(a[0].lo, a[1].lo), std::max(a[0].hi, a[1].hi), bits);
    }
    return top();
  }

  std::vector<Rng> fixpoint(const std::unordered_map<std::string, Rng> &spec) const {
    const size_t n = reg_name_.size();
    std::vector<Rng> val(n);
    std::vector<int> changes(n, 0);
    for (size_t r = 0; r < n; r++) {
      // a register written only under guards may keep a value no instruction wrote
      bool plain = false;
      for (size_t k : defs_[r]) plain = plain || !insns_[k].guarded;
      if (opaque_[r] || !plain) val[r] = top();
    }
    // a worklist of definitions: one is evaluated again when a register it reads changes
    std::vector<size_t> work;
    std::vector<char> queued(insns_.size(), 0);
    for (size_t r = 0; r < n; r++)
      if (val[r].st != 2)
        for (size_t k : defs_[r]) {
          work.push_back(k);
          queued[k] = 1;
        }
    std::reverse(work.begin(), work.end());  // popped from the back: in text order
    while (!work.empty()) {
      const size_t k = work.back();
      work.pop_back();
      queued[k] = 0;
      const int r = dest_[k];
      if (val[r].st == 2) continue;
      const Rng v = eval(insns_[k], val, spec);
      if (v.st == 0) continue;
      Rng &cur = val[r];
      Rng nv = v;
      if (cur.st == 1 && v.st == 1) nv = range(std::min(cur.lo, v.lo), std::max(cur.hi, v.hi));
      if (nv.st == cur.st && nv.lo == cur.lo && nv.hi == cur.hi) continue;
      cur = ++changes[r] > 8 ? top() : nv;  // a register that keeps growing (a loop's counter) is unknown
      for (size_t u : users_[r])
        if (!queued[u] && dest_[u] >= 0) {
          queued[u] = 1;
          work.push_back(u);
        }
    }
    for (Rng &v : val)
      if (v.st == 0) v = top();  // defined only from itself
    return val;
  }

  Rng value_in(const std::string &t, const std::vector<Rng> &env) const {
    i64 v = 0;
    if (parse_imm(t, v)) return range(v, v);
    auto it = reg_id_.find(t);
    return it == reg_id_.end() ? top() : env[it->second];
  }

  // ---- thread-invariant values

  // A key of register T's value when the value is the same wherever a thread reads it: an immediate, a special register
  // (%tid.x, %ctaid.y, ...), a kernel parameter (ld.param), or a pure operation of such values through one unguarded
  // definition (mov, cvt, add, sub, mul, mad, the shifts and logic, div and rem). Two registers with one key hold one
  // value. "" when T is not such a value (a load, a loop's counter, a register with several definitions).
  std::string inv_key(const std::string &t, int depth) {
    i64 v = 0;
    if (parse_imm(t, v)) return "#" + std::to_string(v);
    if (spec0_.count(t)) return t;
    if (!is_reg(t) || depth > 24) return "";
    if (auto m = inv_memo_.find(t); m != inv_memo_.end()) return m->second;
    inv_memo_[t] = "";  // (a cycle through a register's own definitions has no key)
    // every definition, each unguarded, gives the same key (the emitter's unrolled copies define a register again with
    // the same operation of the same values)
    std::string key;
    auto it = reg_id_.find(t);
    if (it != reg_id_.end() && !opaque_[it->second] && !defs_[it->second].empty()) {
      for (size_t di : defs_[it->second]) {
        const std::string k = def_key(insns_[di], depth);
        if (k.empty() || (!key.empty() && k != key)) {
          key.clear();
          break;
        }
        key = k;
      }
    }
    inv_memo_[t] = key;
    return key;
  }
  std::string def_key(const Insn &d, int depth) {
    static const std::unordered_set<std::string> pure = {"mov", "cvt", "add", "sub", "mul", "mad", "shl", "shr",
                                                        "and", "or",  "xor", "not", "div", "rem", "min", "max"};
    if (d.guarded) return "";
    const std::string &base = d.parts[0];
    if (base == "ld" && d.parts.size() >= 2 && d.parts[1] == "param" && d.ops.size() == 2) return d.op + " " + d.ops[1];
    if (!pure.count(base) || d.ops.size() < 2) return "";
    std::string key = d.op + "(";
    for (size_t k = 1; k < d.ops.size(); k++) {
      const std::string a = inv_key(d.ops[k], depth + 1);
      if (a.empty()) return "";
      key += (k > 1 ? "," : "") + a;
    }
    return key + ")";
  }
  std::unordered_map<std::string, std::string> inv_memo_;

  // ---- facts

  // the one definition of a register, unguarded, or nullptr
  const Insn *single_def(const std::string &r) const {
    auto it = reg_id_.find(r);
    if (it == reg_id_.end() || opaque_[it->second] || defs_[it->second].size() != 1) return nullptr;
    const Insn &in = insns_[defs_[it->second][0]];
    return in.guarded ? nullptr : &in;
  }

  // P has the value v wherever the fact applies
  void pred_fact(const std::string &pr, bool v, const std::vector<Rng> &r0, int depth) {
    if (depth > 32) return;
    const Insn *d = single_def(pr);
    if (!d) return;
    const std::vector<std::string> &p = d->parts;
    const std::string &base = p[0];
    if (base == "not" && d->ops.size() == 2) return pred_fact(d->ops[1], !v, r0, depth + 1);
    if (base == "and" && d->ops.size() == 3 && v) {
      pred_fact(d->ops[1], true, r0, depth + 1);
      pred_fact(d->ops[2], true, r0, depth + 1);
      return;
    }
    if (base == "or" && d->ops.size() == 3 && !v) {
      pred_fact(d->ops[1], false, r0, depth + 1);
      pred_fact(d->ops[2], false, r0, depth + 1);
      return;
    }
    if (base != "setp" || p.size() != 3 || d->ops.size() != 3 || type_bits(p[2]) == 0) return;
    std::string cmp = p[1];
    std::string x = d->ops[1], y = d->ops[2];
    i64 c = 0;
    const Rng yr = value_in(y, r0);
    if (yr.st == 1 && yr.lo == yr.hi && !parse_imm(y, c)) {
      c = yr.lo;  // a register that only ever holds one value
    } else if (!parse_imm(y, c)) {
      if (!parse_imm(x, c)) return;
      std::swap(x, y);  // C op X: X op' C
      static const std::unordered_map<std::string, std::string> flip = {{"lt", "gt"}, {"le", "ge"}, {"gt", "lt"},
                                                                        {"ge", "le"}, {"lo", "hi"}, {"ls", "hs"},
                                                                        {"hi", "lo"}, {"hs", "ls"}, {"eq", "eq"},
                                                                        {"ne", "ne"}};
      auto f = flip.find(cmp);
      if (f == flip.end()) return;
      cmp = f->second;
    }
    if (!v) {
      static const std::unordered_map<std::string, std::string> neg = {{"lt", "ge"}, {"le", "gt"}, {"gt", "le"},
                                                                       {"ge", "lt"}, {"lo", "hs"}, {"ls", "hi"},
                                                                       {"hi", "ls"}, {"hs", "lo"}, {"eq", "ne"},
                                                                       {"ne", "eq"}};
      auto f = neg.find(cmp);
      if (f == neg.end()) return;
      cmp = f->second;
    }
    if (cmp == "ne" && c == 0) return nonzero(x, r0, depth + 1);
    const bool is_signed = p[2][0] == 's' && cmp != "lo" && cmp != "ls";
    // a signed comparison bounds the unsigned value only when the value is known to be non-negative
    if (is_signed && value_in(x, r0).st != 1) return;
    if (cmp == "lt" || cmp == "lo") return narrow_upper(x, c - 1, r0, depth + 1);
    if (cmp == "le" || cmp == "ls") return narrow_upper(x, c, r0, depth + 1);
  }

  // X != 0 (an int of a bool: selp 1, 0, P)
  void nonzero(const std::string &x, const std::vector<Rng> &r0, int depth) {
    if (depth > 32) return;
    const Insn *d = single_def(x);
    if (!d) return;
    const std::string base = d->op.substr(0, d->op.find('.'));
    if (base == "mov" && d->ops.size() == 2 && is_reg(d->ops[1])) return nonzero(d->ops[1], r0, depth + 1);
    if (base == "selp" && d->ops.size() == 4) {
      if (d->ops[1] != "0" && d->ops[2] == "0") return pred_fact(d->ops[3], true, r0, depth + 1);
      if (d->ops[1] == "0" && d->ops[2] != "0") return pred_fact(d->ops[3], false, r0, depth + 1);
    }
  }

  // X <= ub wherever the fact applies: the special registers X is computed from get upper bounds
  void narrow_upper(const std::string &x, i64 ub, const std::vector<Rng> &r0, int depth) {
    if (depth > 64 || ub < 0) return;
    auto s = spec_.find(x);
    if (s != spec_.end()) {
      if (s->second.st == 1 && ub < s->second.hi) {
        s->second.hi = std::max(s->second.lo, ub);
        changed_spec_ = true;
      }
      return;
    }
    const Insn *d = single_def(x);
    if (!d) return;
    const std::vector<std::string> &p = d->parts;
    const std::string &base = p[0];
    const std::vector<std::string> &o = d->ops;
    auto rv = [&](const std::string &t) { return value_in(t, r0).st == 1 ? value_in(t, r0) : spec_value(t); };
    auto all_known = [&](std::initializer_list<size_t> ks) {
      for (size_t k : ks)
        if (k >= o.size() || rv(o[k]).st != 1 || rv(o[k]).lo < 0) return false;
      return true;
    };
    // the value of X is the exact result of its definition: each operand's interval (without facts) keeps the result
    // inside the register's width, so no step wraps
    if (value_in(x, r0).st != 1) return;
    if ((base == "mov" || base == "cvt") && o.size() == 2 && all_known({1})) return narrow_upper(o[1], ub, r0, depth + 1);
    if (base == "add" && o.size() == 3 && all_known({1, 2})) {
      narrow_upper(o[1], ub - rv(o[2]).lo, r0, depth + 1);
      narrow_upper(o[2], ub - rv(o[1]).lo, r0, depth + 1);
      return;
    }
    // a * b <= ub with b >= b.lo > 0: a <= ub / b.lo
    if (base == "mul" && p.size() == 3 && p[1] == "lo" && o.size() == 3 && all_known({1, 2})) {
      if (rv(o[2]).lo > 0) narrow_upper(o[1], ub / rv(o[2]).lo, r0, depth + 1);
      if (rv(o[1]).lo > 0) narrow_upper(o[2], ub / rv(o[1]).lo, r0, depth + 1);
      return;
    }
    if (base == "shl" && o.size() == 3 && all_known({1, 2}) && rv(o[2]).lo == rv(o[2]).hi && rv(o[2]).lo < 62)
      return narrow_upper(o[1], ub >> rv(o[2]).lo, r0, depth + 1);
    if (base == "mad" && p.size() == 3 && p[1] == "lo" && o.size() == 4 && all_known({1, 2, 3})) {
      const Rng a = rv(o[1]), b = rv(o[2]), d3 = rv(o[3]);
      if (b.lo > 0) narrow_upper(o[1], (ub - d3.lo) / b.lo, r0, depth + 1);
      if (a.lo > 0) narrow_upper(o[2], (ub - d3.lo) / a.lo, r0, depth + 1);
      narrow_upper(o[3], ub - a.lo * b.lo, r0, depth + 1);
    }
  }

  Rng spec_value(const std::string &t) const {
    auto s = spec0_.find(t);
    return s != spec0_.end() ? s->second : top();
  }

  // ---- control flow

  void build_cfg() {
    const size_t n = all_.size();
    cond_.clear();
    block_of_.assign(n, -1);
    std::unordered_map<std::string, int> label_block;
    std::vector<std::pair<std::string, bool>> exits;  // per block: its branch target ("" none) and whether it falls through
    std::vector<int> block_start;
    int cur = -1;
    bool need_new = true;
    std::vector<std::string> target;
    std::vector<bool> falls;
    for (size_t li = 0; li < n; li++) {
      const std::string &l = *all_[li];
      const size_t i = l.find_first_not_of(" \t");
      if (i == std::string::npos || l.compare(i, 2, "//") == 0) {
        block_of_[li] = cur < 0 ? 0 : cur;
        continue;
      }
      const std::string t = trim(l);
      if (t.back() == ':' && t[0] != '.') {
        const std::string name = t.substr(0, t.size() - 1);
        cur = static_cast<int>(target.size());
        target.emplace_back();
        falls.push_back(true);
        if (!label_block.emplace(name, cur).second) return;  // a label twice (scoped labels): no graph
        block_of_[li] = cur;
        need_new = false;
        continue;
      }
      if (need_new) {
        cur = static_cast<int>(target.size());
        target.emplace_back();
        falls.push_back(true);
        need_new = false;
      }
      block_of_[li] = cur;
      size_t o = i;
      const bool guarded = t[0] == '@';
      if (guarded) {
        o = l.find_first_of(" \t", i);
        if (o == std::string::npos) continue;
        o = l.find_first_not_of(" \t", o);
      }
      const size_t e = l.find_first_of(" \t;", o);
      const std::string op = l.substr(o, e == std::string::npos ? std::string::npos : e - o);
      const std::string base = op.substr(0, op.find('.'));
      if (base == "brx") return;  // an indirect branch: no graph
      if (base == "bra") {
        const size_t semi = l.rfind(';');
        target[cur] = trim(l.substr(e, semi - e));
        falls[cur] = guarded;
        if (guarded) {
          // @P bra or @!P bra: the predicate the block leaves on
          const bool neg = t[1] == '!';
          const size_t ps = neg ? 2 : 1;
          const std::string pr = t.substr(ps, t.find_first_of(" \t") - ps);
          if (cond_.size() <= static_cast<size_t>(cur)) cond_.resize(cur + 1);
          cond_[cur] = Cond{pr, neg, li};
        }
        need_new = true;
      } else if ((base == "ret" || base == "exit" || base == "trap") && !guarded) {
        falls[cur] = false;
        need_new = true;
      }
    }
    const int nb = static_cast<int>(target.size());
    if (nb == 0) return;
    cond_.resize(nb);
    std::vector<std::vector<int>> succ(nb), pred(nb);
    for (int b = 0; b < nb; b++) {
      if (!target[b].empty()) {
        auto it = label_block.find(target[b]);
        if (it == label_block.end()) return;
        succ[b].push_back(it->second);
        cond_[b].target = it->second;
      }
      if (falls[b] && b + 1 < nb) succ[b].push_back(b + 1);
      for (int s : succ[b]) pred[s].push_back(b);
    }
    nblocks_ = nb;
    // reverse post-order from block 0, then the immediate dominators (Cooper, Harvey and Kennedy)
    std::vector<int> order;
    std::vector<char> seen(nb, 0);
    std::vector<std::pair<int, size_t>> stack{{0, 0}};
    seen[0] = 1;
    while (!stack.empty()) {
      auto &[b, k] = stack.back();
      if (k < succ[b].size()) {
        const int s = succ[b][k++];
        if (!seen[s]) {
          seen[s] = 1;
          stack.push_back({s, 0});
        }
      } else {
        order.push_back(b);
        stack.pop_back();
      }
    }
    std::reverse(order.begin(), order.end());
    rpo_index_.assign(nb, -1);
    for (size_t k = 0; k < order.size(); k++) rpo_index_[order[k]] = static_cast<int>(k);
    idom_.assign(nb, -1);
    idom_[0] = 0;
    auto intersect = [&](int a, int b) {
      while (a != b) {
        while (rpo_index_[a] > rpo_index_[b]) a = idom_[a];
        while (rpo_index_[b] > rpo_index_[a]) b = idom_[b];
      }
      return a;
    };
    for (bool changed = true; changed;) {
      changed = false;
      for (size_t k = 1; k < order.size(); k++) {
        const int b = order[k];
        int nd = -1;
        for (int q : pred[b])
          if (idom_[q] >= 0) nd = nd < 0 ? q : intersect(q, nd);
        if (nd >= 0 && idom_[b] != nd) {
          idom_[b] = nd;
          changed = true;
        }
      }
    }
    // the edges of the blocks the entry reaches (an unreachable block's branch leads nowhere)
    succ_.assign(nb, {});
    pred_.assign(nb, {});
    for (int b = 0; b < nb; b++)
      if (rpo_index_[b] >= 0)
        for (int s2 : succ[b]) {
          succ_[b].push_back(s2);
          pred_[s2].push_back(b);
        }
    block_end_.assign(nb, 0);
    block_begin_.assign(nb, n);
    for (size_t li = 0; li < n; li++)
      if (block_of_[li] >= 0) {
        block_end_[block_of_[li]] = li;
        block_begin_[block_of_[li]] = std::min(block_begin_[block_of_[li]], li);
      }
    cfg_ok_ = true;
  }

  // Line LI is reached by the whole block's threads together, as far as ptxas knows: the code before it leads back to a
  // barrier (bar.sync, barrier.sync, bar.red) or to the kernel's entry through no label but of a block entered from one
  // other, no call, and no thread's own trap. A branch on the way counts when its other way only returns (llama.cpp's
  // mul_mat_vec_q: __syncthreads(); if (threadIdx.y > 0) return;): ptxas knows that a thread that left is no part of a
  // later shuffle; or when its predicate is the same in the whole block (uniform: mul_mat_vec_q's if (use_gate)). A trap of VOTE (already turned into the warp's), or a DROPped one, does not count against it.
  bool converged_at(size_t li, const std::unordered_map<size_t, std::vector<std::string>> &vote,
                    const std::vector<bool> &drop) {
    int b = block_of_[li];
    size_t k = li;
    for (int steps = 0; b >= 0 && steps < 64; steps++) {
      for (; k-- > 0 && block_of_[k] == b;) {
        if (k < all_.size() && drop[k]) continue;
        const int n = insn_at_[k];
        if (n < 0) continue;  // a comment, a label, a directive
        const Insn &in = insns_[n];
        const std::string &base = in.parts[0];
        if (base == "bra") continue;  // the block's own branch, toward the block the walk came from
        if (base == "brx" || base == "call" || base == "ret" || base == "exit") return false;
        if (base == "trap") {
          if (vote.count(k) || (in.guarded && is_warp_trap(k))) continue;
          return false;
        }
        if (!in.guarded && ((base == "bar" && in.parts.size() >= 2 && (in.parts[1] == "sync" || in.parts[1] == "red")) ||
                            (base == "barrier" && in.parts.size() >= 2 && in.parts[1] == "sync")))
          return true;
      }
      if (b == 0) return true;  // the kernel's entry
      if (pred_[b].size() != 1) return false;
      const int q = pred_[b][0];
      const Cond &c = cond_[q];
      if (!c.pred.empty()) {
        const int fall = q + 1 < nblocks_ ? q + 1 : -1;
        const int other = b == c.target ? fall : c.target;
        if (other != b && !only_returns(other, 0) && !uniform(c.pred, 0)) return false;
      }
      b = q;
      k = block_end_[q] + 1;
    }
    return false;
  }
  // T is the same in all the block's threads, as ptxas sees it: computed from immediates, kernel parameters and the
  // block's (not the thread's) special registers by plain operations, at each of its definitions (a performance guess
  // only: a warp's trap is sound wherever it is)
  bool uniform(const std::string &t, int depth) {
    i64 v = 0;
    if (parse_imm(t, v)) return true;
    if (spec0_.count(t)) return t.compare(0, 6, "%ctaid") == 0 || t.compare(0, 7, "%nctaid") == 0 || t.compare(0, 5, "%ntid") == 0;
    if (!is_reg(t) || depth > 32) return false;
    auto it = reg_id_.find(t);
    if (it == reg_id_.end() || opaque_[it->second] || defs_[it->second].empty()) return false;
    auto m = uniform_memo_.find(t);
    if (m != uniform_memo_.end()) return m->second;
    uniform_memo_[t] = true;  // (a cycle: a loop's counter of uniform steps)
    static const std::unordered_set<std::string> pure = {"mov", "cvt", "add", "sub", "mul", "mad", "shl", "shr", "and", "or",
                                                        "xor", "not", "div", "rem", "min", "max", "setp", "selp"};
    bool u = true;
    for (size_t k : defs_[it->second]) {
      const Insn &d = insns_[k];
      const std::string &base = d.parts[0];
      if (d.guarded) u = false;
      else if (base == "ld") u = d.parts.size() >= 2 && d.parts[1] == "param";
      else if (!pure.count(base)) u = false;
      else
        for (size_t j = 1; j < d.ops.size() && u; j++) u = uniform(d.ops[j], depth + 1);
      if (!u) break;
    }
    uniform_memo_[t] = u;
    return u;
  }
  std::unordered_map<std::string, bool> uniform_memo_;

  // block B (and what it leads to) only returns: ret or exit, after nothing but labels and comments
  bool only_returns(int b, int depth) const {
    if (b < 0 || b >= nblocks_ || depth > 8) return false;
    for (size_t k = block_begin_[b]; k <= block_end_[b] && k < all_.size(); k++) {
      if (block_of_[k] != b) continue;
      const int n = insn_at_[k];
      if (n < 0) continue;
      const Insn &in = insns_[n];
      if (in.guarded) return false;
      if (in.parts[0] == "ret" || in.parts[0] == "exit") return true;
      if (in.parts[0] == "bra") return cond_[b].target >= 0 && only_returns(cond_[b].target, depth + 1);
      return false;
    }
    return succ_[b].size() == 1 && only_returns(succ_[b][0], depth + 1);  // an empty block falls through
  }
  // the trap of line K is on a vote.sync's predicate (an assume's warp trap)
  bool is_warp_trap(size_t k) const {
    const std::string &l = *all_[k];
    const size_t a = l.find('@'), e = l.find(' ', a);
    if (a == std::string::npos || e == std::string::npos || l[a + 1] == '!') return false;
    const std::string p = l.substr(a + 1, e - a - 1);
    const Insn *d = single_def(p);
    return d && d->parts[0] == "vote";
  }

  // ---- branch facts
  //
  // A block entered only from one branch (its one reachable predecessor ends in @P bra, and the branch's two ways lead to
  // different blocks) is entered with P known: true on the jump to the label, false on the fall-through, @!P the other way.
  // What P's definition says of its registers then holds, each at the line that read it: a fact is (register R, R <= ub
  // when line L executed). The facts at a block are those of its entry and of its dominators' entries (each execution
  // reaching the block passed them all; the nearest 64 dominators are looked at). A fact of R at L applies to a read of R at U when no definition of R lies on any
  // path from L to U (every write counts: guarded, or of a vector or a call's results): R then holds the value it had at
  // L. llama.cpp's flash_attn_ext_vec: `if (j0 + nwarps > ncols && j >= ncols) break;` before the sinks' KQ_max[j],
  // `if (nthreads <= D || tid < D)` around the KQ[... + tid] reads, `tid < ncols && ...` before dst_meta's KQ_max[tid].
  //
  // P's definition is the one the branch reads: the last write of P before it in its block, else the writes that end the
  // paths into the block. A && or || of the source is a chain of such blocks (setp.ne P, 0, 0; @!Q bra; ...; mov.pred
  // P, R), so the writes of a constant P that contradicts the known value are no path the execution took; when exactly
  // one write is left, the execution passed it, so its block's facts apply as well.
  struct BFact {
    int reg;
    i64 ub;
    bool is_signed;  // R <= ub as a signed value (bounds R only where R is known non-negative)
    size_t line;
  };

  // the value of a setp of two immediates, or -1
  int const_setp(const Insn &d) const {
    if (d.parts.size() != 3 || d.parts[0] != "setp" || d.ops.size() != 3) return -1;
    i64 a = 0, b = 0;
    if (!parse_imm(d.ops[1], a) || !parse_imm(d.ops[2], b)) return -1;
    const std::string &c = d.parts[1];
    if (c == "eq") return a == b;
    if (c == "ne") return a != b;
    if (a < 0 || b < 0) return -1;  // the signed and unsigned orders agree on non-negative values only
    if (c == "lt" || c == "lo") return a < b;
    if (c == "le" || c == "ls") return a <= b;
    if (c == "gt" || c == "hi") return a > b;
    if (c == "ge" || c == "hs") return a >= b;
    return -1;
  }

  // the one write of predicate P that can be the last one before line AT when P is V there, or -1
  int reaching_def(const std::string &p, size_t at, bool v) const {
    auto it = reg_id_.find(p);
    if (it == reg_id_.end() || opaque_[it->second] || !cfg_ok_) return -1;
    const int r = it->second;
    std::vector<int> found;
    bool bad = false;
    // the last write of P in block b at a line before END (exclusive); true when one is there
    auto scan = [&](int b, size_t end) {
      for (size_t li = end; li-- > 0;) {
        if (block_of_[li] != b) break;
        const int k = insn_at_[li];
        if (k < 0 || dest_[k] != r) continue;
        if (insns_[k].guarded) bad = true;
        else found.push_back(k);
        return true;
      }
      return false;
    };
    const int b0 = block_of_[at];
    if (b0 < 0) return -1;
    if (scan(b0, at)) return bad ? -1 : found[0];
    std::vector<char> seen(nblocks_, 0);
    std::vector<int> work(pred_[b0].begin(), pred_[b0].end());
    if (b0 == 0) return -1;  // read before any write
    int visited = 0;
    while (!work.empty() && !bad) {
      const int b = work.back();
      work.pop_back();
      if (seen[b]) continue;
      seen[b] = 1;
      if (++visited > 64) return -1;
      if (scan(b, block_end_[b] + 1)) continue;
      if (b == 0) return -1;
      for (int q : pred_[b]) work.push_back(q);
    }
    if (bad) return -1;
    int one = -1;
    for (int k : found) {
      const int c = const_setp(insns_[k]);
      if (c >= 0 && (c == 1) != v) continue;  // a constant the branch contradicts: not the path taken
      if (one >= 0 && one != k) return -1;
      one = k;
    }
    return one;
  }

  // the facts that P == V at line AT gives
  void pred_facts(const std::string &p, bool v, size_t at, int depth, std::vector<BFact> &out) {
    if (depth > 12) return;
    const int k = reaching_def(p, at, v);
    if (k < 0) return;
    const Insn &d = insns_[k];
    const std::string &base = d.parts[0];
    if (block_of_[d.line] != block_of_[at])
      each_block_fact(block_of_[d.line], depth + 1, [&](const BFact &f) { out.push_back(f); });
    if (base == "mov" && d.ops.size() == 2 && is_reg(d.ops[1])) return pred_facts(d.ops[1], v, d.line, depth + 1, out);
    if (base == "not" && d.ops.size() == 2) return pred_facts(d.ops[1], !v, d.line, depth + 1, out);
    if (base == "and" && d.ops.size() == 3 && v) {
      pred_facts(d.ops[1], true, d.line, depth + 1, out);
      pred_facts(d.ops[2], true, d.line, depth + 1, out);
      return;
    }
    if (base == "or" && d.ops.size() == 3 && !v) {
      pred_facts(d.ops[1], false, d.line, depth + 1, out);
      pred_facts(d.ops[2], false, d.line, depth + 1, out);
      return;
    }
    if (base != "setp" || d.parts.size() != 3 || d.ops.size() != 3 || type_bits(d.parts[2]) == 0) return;
    std::string cmp = d.parts[1], x = d.ops[1], y = d.ops[2];
    i64 c = 0;
    // an immediate, or a register that only ever holds one value (the emitter's mov.s32 %r, 1 of a constant operand)
    auto konst = [&](const std::string &t) {
      if (parse_imm(t, c)) return true;
      const Rng r = value_in(t, r0_);
      if (!is_reg(t) || r.st != 1 || r.lo != r.hi) return false;
      c = r.lo;
      return true;
    };
    if (!konst(y)) {
      if (!konst(x)) return;
      std::swap(x, y);
      static const std::unordered_map<std::string, std::string> flip = {{"lt", "gt"}, {"le", "ge"}, {"gt", "lt"},
                                                                        {"ge", "le"}, {"lo", "hi"}, {"ls", "hs"},
                                                                        {"hi", "lo"}, {"hs", "ls"}, {"eq", "eq"},
                                                                        {"ne", "ne"}};
      auto f = flip.find(cmp);
      if (f == flip.end()) return;
      cmp = f->second;
    }
    if (!v) {
      static const std::unordered_map<std::string, std::string> neg = {{"lt", "ge"}, {"le", "gt"}, {"gt", "le"},
                                                                       {"ge", "lt"}, {"lo", "hs"}, {"ls", "hi"},
                                                                       {"hi", "ls"}, {"hs", "lo"}, {"eq", "ne"},
                                                                       {"ne", "eq"}};
      auto f = neg.find(cmp);
      if (f == neg.end()) return;
      cmp = f->second;
    }
    if (!is_reg(x)) return;
    const bool sgn = d.parts[2][0] == 's' && cmp != "lo" && cmp != "ls";
    i64 ub = 0;
    if (cmp == "lt" || cmp == "lo") ub = c - 1;
    else if (cmp == "le" || cmp == "ls" || (cmp == "eq" && c >= 0)) ub = c;
    else return;
    if (ub < 0) return;
    add_fact(x, ub, sgn && cmp != "eq", d.line, depth + 1, out);
  }

  // R <= ub at line L, and what it says of the registers R is a copy of (or a constant more than)
  void add_fact(const std::string &x, i64 ub, bool sgn, size_t line, int depth, std::vector<BFact> &out) {
    auto it = reg_id_.find(x);
    if (it == reg_id_.end() || depth > 24) return;
    out.push_back(BFact{it->second, ub, sgn, line});
    const Insn *d = single_def(x);
    if (!d) return;
    const std::string &base = d->parts[0];
    const std::vector<std::string> &o = d->ops;
    // X's value is the one its one definition wrote, from the operands it read there
    if (base == "mov" && d->parts.size() == 2 && o.size() == 2 && is_reg(o[1])) return add_fact(o[1], ub, sgn, d->line, depth + 1, out);
    // a cvt or an add of a constant keeps the value (plus the constant) when both sides are known non-negative and in range
    const Rng xr = r0_[it->second];
    if (xr.st != 1) return;
    if (base == "cvt" && o.size() == 2 && is_reg(o[1]) && value_in(o[1], r0_).st == 1)
      return add_fact(o[1], ub, false, d->line, depth + 1, out);
    if (base == "add" && d->parts.size() == 2 && o.size() == 3) {
      i64 c = 0;
      std::string y;
      if (parse_imm(o[2], c) && is_reg(o[1])) y = o[1];
      else if (parse_imm(o[1], c) && is_reg(o[2])) y = o[2];
      if (!y.empty() && value_in(y, r0_).st == 1 && ub - c >= 0) add_fact(y, ub - c, false, d->line, depth + 1, out);
    }
  }

  // the facts of block B's entry edge (its one predecessor's branch), which every execution entering B has passed
  const std::vector<BFact> &entry_facts(int b, int depth) {
    static const std::vector<BFact> none;
    if (b < 0 || b >= nblocks_ || depth > 12) return none;
    if (bf_state_.empty()) {
      bf_state_.assign(nblocks_, 0);
      bf_.assign(nblocks_, {});
    }
    if (bf_state_[b] == 2) return bf_[b];
    if (bf_state_[b] == 1) return none;  // (a cycle through a merge's writes)
    bf_state_[b] = 1;
    std::vector<BFact> f;
    if (pred_[b].size() == 1) {
      const int q = pred_[b][0];
      const Cond &c = cond_[q];
      const int fall = q + 1 < nblocks_ ? q + 1 : -1;
      if (!c.pred.empty() && c.target >= 0 && c.target != fall && (b == c.target || b == fall))
        pred_facts(c.pred, (b == c.target) != c.neg, c.line, depth + 1, f);
    }
    bf_[b] = std::move(f);
    bf_state_[b] = 2;
    return bf_[b];
  }
  // the facts of B's entry and of its dominators' entries (each execution reaching B passed them all), the nearest
  // kChain dominators
  static constexpr int kChain = 64;
  template <class F>
  void each_block_fact(int b, int depth, const F &f) {
    for (int x = b, steps = 0; x >= 0 && steps < kChain; steps++) {
      for (const BFact &bf : entry_facts(x, depth)) f(bf);
      if (x == 0 || idom_[x] < 0 || idom_[x] == x) break;
      x = idom_[x];
    }
  }
  std::vector<int> bf_state_;  // 0 not yet, 1 in progress, 2 done
  std::vector<std::vector<BFact>> bf_;

  // the blocks reachable from B's successors (fwd) or reaching B's predecessors (!fwd)
  const std::vector<char> &reach(int b, bool fwd) {
    auto &memo = fwd ? fwd_memo_ : bwd_memo_;
    auto m = memo.find(b);
    if (m != memo.end()) return m->second;
    reach_work_ += static_cast<size_t>(nblocks_);
    std::vector<char> seen(nblocks_, 0);
    std::vector<int> work(fwd ? succ_[b] : pred_[b]);
    while (!work.empty()) {
      const int x = work.back();
      work.pop_back();
      if (seen[x]) continue;
      seen[x] = 1;
      for (int y : fwd ? succ_[x] : pred_[x]) work.push_back(y);
    }
    return memo.emplace(b, std::move(seen)).first->second;
  }
  std::unordered_map<int, std::vector<char>> fwd_memo_, bwd_memo_;
  size_t reach_work_ = 0;  // the blocks the reach sets have cost so far (a budget: llama.cpp's largest kernels have
                           // about 10^6 lines)
  static constexpr size_t kReachBudget = size_t(1) << 26;

  // no write of register R lies on a path from line L to line U
  bool no_def_between(int r, size_t l, size_t u) {
    if (opaque_[r]) return false;
    const int bl = block_of_[l], bu = block_of_[u];
    if (bl < 0 || bu < 0) return false;
    if (reach_work_ > kReachBudget && (!fwd_memo_.count(bl) || !bwd_memo_.count(bu))) return false;
    const std::vector<char> &f = reach(bl, true), &bk = reach(bu, false);
    for (size_t k : defs_[r]) {
      const size_t ld = insns_[k].line;
      const int b = block_of_[ld];
      if (b < 0) return false;
      if (f[b] && bk[b]) return false;  // a block inside a path from bl to bu (bl or bu itself when on a cycle)
      if (bl == bu) {
        if (l < u ? (ld > l && ld < u) : (ld > l || ld < u)) return false;
      } else if ((b == bl && ld > l) || (b == bu && ld < u)) {
        return false;
      }
    }
    return true;
  }

  // an interval of register T's value when line U reads it: its interval everywhere (r0), narrowed by its one definition
  // over the operands' values there, and by the branch facts of U's block
  Rng bound_at(const std::string &t, size_t u, int depth) {
    i64 iv = 0;
    if (parse_imm(t, iv)) return range(iv, iv);
    if (!is_reg(t)) return spec_value(t);
    auto it = reg_id_.find(t);
    if (it == reg_id_.end()) return top();
    const int r = it->second;
    const std::pair<int, size_t> key{r, u};
    auto m = bound_memo_.find(key);
    if (m != bound_memo_.end()) return m->second;
    bound_memo_[key] = r0_[r];  // (a cycle of definitions: what holds everywhere)
    const Rng v = bound_at_uncached(t, r, u, depth);
    bound_memo_[key] = v;
    return v;
  }
  struct PairHash {
    size_t operator()(const std::pair<int, size_t> &p) const { return std::hash<size_t>()(p.second * 1000003u + p.first); }
  };
  std::unordered_map<std::pair<int, size_t>, Rng, PairHash> bound_memo_;
  Rng bound_at_uncached(const std::string &t, int r, size_t u, int depth) {
    Rng v = r0_[r];
    auto meet = [&](const Rng &e) {
      if (e.st != 1) return;
      if (v.st != 1) v = e;
      else v = range(std::max(v.lo, e.lo), std::max(std::max(v.lo, e.lo), std::min(v.hi, e.hi)));
    };
    const Insn *d = depth < 16 ? single_def(t) : nullptr;
    if (d) meet(eval_with(*d, [&](const std::string &o) { return bound_at(o, d->line, depth + 1); }));
    each_block_fact(block_of_[u], 0, [&](const BFact &f) {
      if (f.reg != r || (f.is_signed && v.st != 1)) return;
      if (!no_def_between(r, f.line, u)) return;
      meet(range(0, f.ub));
    });
    return v;
  }
  std::vector<Rng> r0_;

  // the line a dominates line b: every path from the function's entry to b passes a
  bool dominates(size_t a, size_t b) const {
    if (!cfg_ok_) return false;
    const int ba = block_of_[a], bb = block_of_[b];
    if (ba < 0 || bb < 0 || rpo_index_[bb] < 0) return false;
    if (ba == bb) return a < b;
    for (int x = bb; x != 0;) {
      x = idom_[x];
      if (x < 0) return false;
      if (x == ba) return true;
    }
    return ba == 0;
  }
};

}  // namespace

void fold_ranges(std::vector<std::string> &lines, const std::vector<std::string> &prologue, long long maxntid) {
  static const std::function<std::string(const std::string &)> none;
  Prover(lines, prologue, maxntid, false, none).fold();
}

void prove_checks(std::vector<std::string> &lines, const std::vector<std::string> &prologue, long long maxntid, bool kernel,
                  const std::function<std::string(const std::string &)> &fresh) {
  Prover(lines, prologue, maxntid, kernel, fresh).run();
}
