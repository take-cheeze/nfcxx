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
// Soundness. A dropped check is one that cannot fail: its register's interval holds every value the register can have in
// any execution that reaches the check. All definitions of a register are joined, wherever they are; an instruction
// whose result is not modelled makes its register unknown, as does a form whose registers the pass does not take apart
// (a vector, a|b, a call's results), and a register written only under a guard (it may keep a value nothing wrote). A
// register read before any write holds no value an instruction gave it: the emitter's registers are the IR's lets and
// promoted slots, and such a read is the source's read of an uninitialized variable (undefined behavior). The predicate
// of a dropped trap is the check's own setp (its one definition). No check is moved; only checks are removed, so a
// failing access the analysis cannot bound still traps where it did. The cost is linear: a worklist evaluates a
// definition again only when a register it reads changes, and a register widens to unknown after eight changes.
#include <algorithm>
#include <cstdlib>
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
  Prover(std::vector<std::string> &lines, const std::vector<std::string> &prologue, long long maxntid)
      : body_(lines), npro_(prologue.size()) {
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

  void run() {
    parse();
    if (checks_.empty() && facts_.empty()) return;
    std::vector<Rng> r0 = fixpoint(spec0_);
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
    for (size_t i = 0; i < body_.size(); i++)
      if (!drop[npro_ + i]) out.push_back(std::move(body_[i]));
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
  std::vector<const std::string *> all_;
  std::vector<Insn> insns_;
  std::unordered_map<std::string, int> reg_id_;
  std::vector<std::string> reg_name_;
  std::vector<std::vector<size_t>> defs_;  // register => the instructions (insns_ indices) that define it
  std::vector<std::vector<size_t>> users_;  // register => the definitions (insns_ indices) that read it
  std::vector<int> dest_;                   // instruction => the register it defines, or -1
  std::vector<bool> opaque_;               // register => written by a form the pass does not read (a vector, a call)
  std::unordered_map<std::string, Rng> spec0_, spec_;
  bool changed_spec_ = false;
  std::vector<Check> checks_;
  std::vector<Fact> facts_;
  // the control-flow graph: the block of each line, and the immediate dominators
  bool cfg_ok_ = false;
  std::vector<int> block_of_, idom_, rpo_index_;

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
    const std::vector<std::string> &p = in.parts;
    const std::string &base = p[0];
    // the width of the result: a cvt's is its first type
    const int bits = base == "cvt" ? (p.size() == 3 && type_bits(p[2]) != 0 ? type_bits(p[1]) : 0) : type_bits(p.back());
    if (bits == 0 || in.ops.empty()) return top();
    auto opnd = [&](size_t k) { return k < in.ops.size() ? operand(in.ops[k], val, spec) : top(); };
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
        need_new = true;
      } else if ((base == "ret" || base == "exit" || base == "trap") && !guarded) {
        falls[cur] = false;
        need_new = true;
      }
    }
    const int nb = static_cast<int>(target.size());
    if (nb == 0) return;
    std::vector<std::vector<int>> succ(nb), pred(nb);
    for (int b = 0; b < nb; b++) {
      if (!target[b].empty()) {
        auto it = label_block.find(target[b]);
        if (it == label_block.end()) return;
        succ[b].push_back(it->second);
      }
      if (falls[b] && b + 1 < nb) succ[b].push_back(b + 1);
      for (int s : succ[b]) pred[s].push_back(b);
    }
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
    cfg_ok_ = true;
  }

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

void prove_checks(std::vector<std::string> &lines, const std::vector<std::string> &prologue, long long maxntid) {
  Prover(lines, prologue, maxntid).run();
}
