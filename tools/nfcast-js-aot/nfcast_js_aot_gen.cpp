// nfcast-js-aot: writes C++ for the functions of JavaScript files, to be built into a player next to nfcast-js
// (docs/notes/nfcast-js.md, "Ahead of time").
//
//   nfcast-js-aot [--prelude] [--name IDENT] [--all] [--stats] file.js ... > lowered.cpp
//
// The output defines `extern const nfcast::js::AotTable IDENT` (default: nfcast_js_aot_table), to be given to
// nfcast::js::aot_register before the first State is made. --prelude also lowers the built-ins that are written in
// JavaScript. Functions that would spend their time entering and leaving the lowered code (short ones without a loop) are
// not lowered; --all lowers them too (the tests). A file ending in .mjs is compiled as a module. --stats: what was left to the evaluator, on stderr.
//
// One C++ function per FuncProto. A forward pass over the bytecode finds what each stack slot and local holds at each
// instruction (an integer with its range, a number, a boolean, or any value); the C++ is then written by the same code
// (Lower::step), so what is inferred and what is emitted cannot differ. Every instruction the lowering has no code for, and
// every operand that is not what the fast code wants, leaves to the evaluator at that instruction ("bail"), with the frame
// as the evaluator would have it; the evaluator comes back at the next entry.
#include <algorithm>
#include <cinttypes>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "nfcast_js_aot.hpp"
#include "nfcast_js_ast.hpp"

namespace nfcast {
namespace js {
namespace {

const std::int64_t kI32Min = -2147483648LL, kI32Max = 2147483647LL, kU32Max = 4294967295LL, kSafe = 9007199254740992LL;

enum Kind : std::uint8_t {
  DEAD,  // a local nothing reads any more
  INT,   // an integer in [lo, hi], not -0
  NUM,   // a number
  BOOL,
  VAL
};

struct T {
  Kind k = VAL;
  bool uninit = false;  // VAL: may be the marker of an uninitialized binding
  bool dirty = false;   // the frame's copy is not the current one
  std::uint8_t nil = 0;  // VAL: 1 null, 2 undefined, for sure
  std::int64_t lo = 0, hi = 0;
  bool operator==(const T& o) const { return k == o.k && uninit == o.uninit && dirty == o.dirty && nil == o.nil && lo == o.lo && hi == o.hi; }
  bool konst() const { return k == INT && lo == hi; }
  bool wide() const { return k == INT && (lo < kI32Min || hi > kI32Max); }
};
T val() { return T(); }
T num() {
  T t;
  t.k = NUM;
  return t;
}
T boolean() {
  T t;
  t.k = BOOL;
  return t;
}
T integer(std::int64_t lo, std::int64_t hi) {
  T t;
  t.k = INT;
  t.lo = lo;
  t.hi = hi;
  return t;
}
T int32() { return integer(kI32Min, kI32Max); }

// The range the join of a loop's rounds is taken to, so that the pass ends.
void widen(T& t) {
  static const std::int64_t los[] = {0, -1, kI32Min, -kSafe}, his[] = {1, 255, 65535, kI32Max, kU32Max, kSafe};
  for (std::int64_t x : los)
    if (t.lo >= x) {
      t.lo = x;
      break;
    }
  for (std::int64_t x : his)
    if (t.hi <= x) {
      t.hi = x;
      break;
    }
}

T join(const T& a, const T& b) {
  if (a == b) return a;
  T r;
  if (a.k == DEAD || b.k == DEAD) {
    r.k = DEAD;
    return r;
  }
  if (a.k == b.k) {
    r = a;
    if (a.k == INT && (a.lo != b.lo || a.hi != b.hi)) {
      r.lo = std::min(a.lo, b.lo);
      r.hi = std::max(a.hi, b.hi);
      if (r.lo != a.lo || r.hi != a.hi) widen(r);
    }
    r.uninit = a.uninit || b.uninit;
    r.nil = a.nil == b.nil ? a.nil : 0;
  } else if ((a.k == INT || a.k == NUM) && (b.k == INT || b.k == NUM)) {
    r = num();
  } else {
    r = val();
    r.uninit = a.uninit || b.uninit;
  }
  r.dirty = a.dirty || b.dirty;
  return r;
}

std::string fmt(const char* f, ...) {
  char buf[2048];
  va_list ap;
  va_start(ap, f);
  int n = vsnprintf(buf, sizeof buf, f, ap);
  va_end(ap);
  if (n < 0 || n >= static_cast<int>(sizeof buf)) {
    fprintf(stderr, "nfcast-js-aot: internal: a line too long\n");
    exit(1);
  }
  return buf;
}

std::map<std::string, int> left_ops, all_ops;  // --stats
bool lower_all = false;                         // --all
int least_run = 8;

struct Lower {
  const FuncProto* p;
  const std::vector<Ins>& code;
  int n, nl;
  typedef std::vector<T> State;  // the locals, then the operand stack
  std::vector<State> in;
  std::vector<char> reached, leader, supported_at;
  std::vector<std::vector<bool>> live;  // the locals an instruction and what follows it may read
  std::vector<bool> in_memory;          // a captured local: its slot holds a cell
  std::vector<bool> tdz;                // a local that INIT_SLOT makes uninitialized
  bool has_try = false;
  std::set<int> entries;
  std::vector<int> work;

  // emission
  bool emitting = false;
  int k = 0;
  State s;  // the state at the instruction being stepped, changed as it goes
  std::string body, cold;
  std::set<int> bails;
  std::set<std::string> vars;
  int temps = 0;

  explicit Lower(const FuncProto* p) : p(p), code(p->code), n(static_cast<int>(p->code.size())), nl(p->nlocals) {}

  static bool supported(int op) {
    switch (op) {
      case OP_PUSH_CONST: case OP_PUSH_INT: case OP_PUSH_UNDEF: case OP_PUSH_NULL: case OP_PUSH_TRUE: case OP_PUSH_FALSE:
      case OP_PUSH_THIS: case OP_POP: case OP_DUP: case OP_DUP2: case OP_SWAP: case OP_ROT3: case OP_ROT4: case OP_GET_LOCAL:
      case OP_GET_CELL: case OP_SET_LOCAL: case OP_SET_CELL: case OP_INIT_LOCAL: case OP_INIT_CELL: case OP_INIT_SLOT:
      case OP_NOP: case OP_GET_UPVAL: case OP_SET_UPVAL: case OP_GET_GLOBAL: case OP_SET_GLOBAL: case OP_GET_PROP:
      case OP_SET_PROP: case OP_GET_ELEM: case OP_SET_ELEM: case OP_GET_METHOD: case OP_GET_METHOD_ELEM: case OP_ADD: case OP_SUB:
      case OP_MUL: case OP_DIV: case OP_MOD: case OP_BAND: case OP_BOR: case OP_BXOR: case OP_SHL: case OP_SHR: case OP_USHR:
      case OP_EQ: case OP_NE: case OP_SEQ: case OP_SNE: case OP_LT: case OP_LE: case OP_GT: case OP_GE: case OP_NOT: case OP_NEG:
      case OP_PLUS: case OP_BNOT: case OP_TYPEOF: case OP_INC: case OP_DEC: case OP_TONUM: case OP_JMP: case OP_JMP_F: case OP_JMP_T:
      case OP_JMP_F_KEEP: case OP_JMP_T_KEEP: case OP_JMP_NN_KEEP: case OP_OPT_JMP: case OP_CALL: case OP_NEW: case OP_RETURN:
      case OP_RETURN_UNDEF: case OP_NEW_OBJECT: case OP_NEW_ARRAY: case OP_ARRAY_PUSH: case OP_INIT_PROP: case OP_INIT_ELEM: case OP_CLOSURE:
      case OP_JF_LT: case OP_JF_LE: case OP_JF_GT: case OP_JF_GE: case OP_INC_LOCAL: case OP_INC_CELL: case OP_TO_KEY:
      case OP_PUSH_NEW_TARGET: case OP_FOR_OF_NEXT: case OP_TRY_PUSH: case OP_TRY_POP: return true;
      default: return false;
    }
  }

  // ---- what each instruction needs ----

  void liveness() {
    live.assign(static_cast<std::size_t>(n) + 1, std::vector<bool>(static_cast<std::size_t>(nl), has_try));
    if (has_try) return;
    for (bool changed = true; changed;) {
      changed = false;
      for (int i = n - 1; i >= 0; i--) {
        int fall = 0, jump = 0;
        bool jumps, terminal;
        op_effect(code[i], fall, jump, jumps, terminal);
        std::vector<bool> l(static_cast<std::size_t>(nl));
        if (!terminal) l = live[i + 1];
        if (jumps)
          for (int j = 0; j < nl; j++)
            if (live[code[i].a][j]) l[j] = true;
        switch (code[i].op) {
          case OP_INIT_LOCAL: case OP_INIT_SLOT: l[code[i].a] = false; break;
          case OP_SET_LOCAL: l[code[i].a] = tdz[code[i].a]; break;  // it looks whether the binding is initialized
          case OP_GET_LOCAL: case OP_INC_LOCAL: case OP_ITER_CLOSE: l[code[i].a] = true; break;
          case OP_INIT_THIS:
            if (!code[i].b) l[code[i].a] = true;
            break;
          case OP_RETURN: case OP_RETURN_UNDEF:  // DERIVED_THIS: the caller takes `this` from its variable
            if (p->this_slot >= 0) l[p->this_slot] = true;
            break;
          default: break;
        }
        if (l != live[i]) {
          live[i] = l;
          changed = true;
        }
      }
    }
  }

  // How many values an instruction takes off the stack; -1: not one to look past.
  static int pops(const Ins& i) {
    switch (i.op) {
      case OP_PUSH_CONST: case OP_PUSH_INT: case OP_PUSH_THIS: case OP_GET_LOCAL: case OP_GET_CELL: case OP_GET_UPVAL: case OP_GET_GLOBAL: return 0;
      case OP_GET_PROP: case OP_GET_METHOD: case OP_BNOT: case OP_NEG: case OP_PLUS: return 1;
      case OP_GET_ELEM: return 2;
      default: return i.op >= OP_ADD && i.op <= OP_USHR ? 2 : -1;
    }
  }
  // Whether the value that instruction I pushes, at stack position POS, is only ever an operand of a bit operator.
  bool wants_int32(int i, int pos) {
    int d = pos + 1;
    for (int j = i + 1; j < n && !leader[j]; j++) {
      int c = pops(code[j]);
      if (c < 0) return false;
      if (d - c <= pos) return (code[j].op >= OP_BAND && code[j].op <= OP_USHR) || code[j].op == OP_BNOT;
      int fall = 0, jump = 0;
      bool jumps, terminal;
      op_effect(code[j], fall, jump, jumps, terminal);
      if (jumps || terminal) return false;
      d += fall;
    }
    return false;
  }

  // ---- C++ text ----

  void out(const std::string& t) {
    if (emitting) body += "  " + t + "\n";
  }
  static std::string lit(std::int64_t v) {
    if (v == kI32Min) return "(-2147483647 - 1)";
    if (v < kI32Min || v > kI32Max) return fmt("INT64_C(%" PRId64 ")", v);
    return v < 0 ? fmt("(%" PRId64 ")", v) : fmt("%" PRId64, v);
  }
  std::string var(int slot, const T& t) {
    const char* pre = t.k == INT ? (t.wide() ? "l" : "w") : t.k == NUM ? "d" : t.k == BOOL ? "b" : "v";
    std::string name = fmt("%s%d", pre, slot);
    if (emitting) vars.insert(name);
    return name;
  }
  std::string use(int slot, const T& t) { return t.konst() ? lit(t.lo) : var(slot, t); }
  std::string use(int slot) { return use(slot, s[slot]); }
  static std::string boxed(const std::string& e, const T& t) {
    if (t.k == INT) return "Value::number(static_cast<double>(" + e + "))";
    if (t.k == NUM) return "Value::number(" + e + ")";
    if (t.k == BOOL) return "Value::boolean(" + e + ")";
    return e;
  }
  std::string box(int slot) { return boxed(use(slot), s[slot]); }
  // SLOT holds E, whose type is T.
  void set(int slot, T t, const std::string& e) {
    t.dirty = true;
    s[slot] = t;
    if (t.konst()) return;
    out(var(slot, t) + " = " + e + ";");
  }
  int depth() const { return static_cast<int>(s.size()) - nl; }
  int top(int i = 1) const { return static_cast<int>(s.size()) - i; }
  void push(const T& t, const std::string& e) {
    s.push_back(t);
    set(top(), t, e);
  }
  void pop(int c = 1) { s.resize(s.size() - static_cast<std::size_t>(c)); }

  bool kept(int slot, const State& st, int at) const { return slot >= nl || (!in_memory[slot] && live[at][slot] && st[slot].k != DEAD); }
  // Writes what the frame does not have yet, of what the code from AT on may read.
  std::string spill(const State& st, int at) {
    std::string r;
    for (int i = 0; i < static_cast<int>(st.size()); i++)
      if (st[i].dirty && kept(i, st, at)) r += fmt("B[%d] = ", i) + boxed(use(i, st[i]), st[i]) + "; ";
    return r;
  }
  // A return from a derived class's constructor: see StateImpl::construct_result.
  std::string store_this() {
    int i = p->this_slot;
    return i >= 0 && !in_memory[i] && s[i].k != DEAD && s[i].dirty ? fmt("B[%d] = ", i) + boxed(use(i, s[i]), s[i]) + "; " : std::string();
  }
  // Leaves to the evaluator at this instruction, of which nothing has been done.
  std::string bail() {
    if (emitting) bails.insert(k);
    return fmt("goto X%d;", k);
  }
  std::string thrown() { return "{ " + (has_try && emitting ? spill(in[k], k) : std::string()) + "return A_THROW; }"; }
  // The answer of a slow path called as CALL.
  std::string slow(const std::string& call) {
    std::string r = fmt("f->pc = C + %d; ", k + 1);
    return r + "if (int r = " + call + ") { if (r == S_BAIL) " + bail() + " " + thrown() + " }";
  }

  // ---- edges ----

  static State settle(State st, const std::vector<bool>& l, const std::vector<bool>& mem, int nl) {
    for (int i = 0; i < nl; i++)
      if (!l[i] || mem[i]) {
        st[i] = T();
        st[i].k = DEAD;
      }
    return st;
  }
  void flow(int to, const State& from) {
    State st = settle(from, live[to], in_memory, nl);
    if (!reached[to]) {
      reached[to] = 1;
      in[to] = st;
      work.push_back(to);
      return;
    }
    if (st.size() != in[to].size()) {
      fprintf(stderr, "nfcast-js-aot: internal: stack depths differ at %d\n", to);
      exit(1);
    }
    bool changed = false;
    for (std::size_t i = 0; i < st.size(); i++) {
      T t = join(in[to][i], st[i]);
      if (!(t == in[to][i])) {
        in[to][i] = t;
        changed = true;
      }
    }
    if (changed) work.push_back(to);
  }
  // Control goes to TO with the state FROM: what has to change of representation, changes.
  std::string moves(int to, const State& from) {
    std::string r;
    const State& want = in[to];
    for (int i = 0; i < static_cast<int>(want.size()); i++) {
      const T &a = from[i], &b = want[i];
      if (b.k == DEAD || b.konst()) continue;
      bool same = a.k == b.k && !a.konst() && a.wide() == b.wide();
      if (same) continue;
      std::string e = use(i, a);
      if (b.k == VAL) e = boxed(e, a);
      else if (b.k == NUM) e = "static_cast<double>(" + e + ")";
      r += var(i, b) + " = " + e + "; ";
    }
    return r;
  }
  std::string go(int to, const State& from) {
    if (!emitting) {
      flow(to, from);
      return "";
    }
    std::string r;
    if (to <= k) r += "if (aot_poll(I)) { " + spill(from, to) + fmt("I.sp = B + %d; I.collect(); I.sp = TOP; } ", static_cast<int>(from.size()));
    return r + moves(to, from) + fmt("goto L%d;", to);
  }
  void fall(const State& from) {
    if (!emitting) return flow(k + 1, from);
    std::string m = moves(k + 1, from);
    if (!m.empty()) out(m);
  }

  // ---- operands ----

  bool numeric(int slot) const { return s[slot].k == INT || s[slot].k == NUM || s[slot].k == BOOL; }
  // The operand as the type arithmetic sees: a boolean is 0 or 1.
  T ntype(int slot) const { return s[slot].k == BOOL ? integer(0, 1) : s[slot].k == INT ? s[slot] : num(); }
  std::string dbl(int slot) {
    if (s[slot].k == NUM) return use(slot);
    if (s[slot].k == VAL) return use(slot) + ".n";
    return "static_cast<double>(" + use(slot) + ")";
  }
  std::string i32(int slot) {
    const T& t = s[slot];
    if (t.k == NUM || t.k == VAL) return "num_to_int32(" + dbl(slot) + ")";
    if (t.k == BOOL) return "static_cast<std::int32_t>(" + use(slot) + ")";
    if (t.wide()) return t.konst() ? lit(static_cast<std::int32_t>(static_cast<std::uint32_t>(static_cast<std::uint64_t>(t.lo)))) : "static_cast<std::int32_t>(static_cast<std::uint32_t>(static_cast<std::uint64_t>(" + use(slot) + ")))";
    return use(slot);
  }
  T i32type(int slot) const {
    T t = ntype(slot);
    return t.k == INT && !t.wide() ? integer(t.lo, t.hi) : int32();
  }
  std::string i64(int slot) { return "static_cast<std::int64_t>(" + use(slot) + ")"; }
  // Leaves unless the operand is a number.
  void need_number(int slot) {
    if (s[slot].k == VAL) out("if (!AOT_LIKELY(" + use(slot) + ".t == T_NUM)) " + bail());
  }
  std::string both_numbers(int a, int b) {
    std::string r;
    if (s[a].k == VAL) r = use(a) + ".t == T_NUM";
    if (s[b].k == VAL) r += (r.empty() ? "" : " && ") + use(b) + ".t == T_NUM";
    return r.empty() ? "true" : r;
  }
  // `cond` declares and sets the array index I that the slot holds; false when it is not one.
  std::string index(int slot, std::string& decl) {
    const T& t = s[slot];
    decl = "std::uint32_t i = 0; ";
    if (t.k == INT) {
      if (t.lo >= 0 && t.hi < kU32Max) {
        decl = "std::uint32_t i = static_cast<std::uint32_t>(" + use(slot) + "); ";
        return "true";
      }
      decl = "std::uint32_t i = static_cast<std::uint32_t>(" + use(slot) + "); ";
      return use(slot) + " >= 0 && " + (t.hi < kU32Max ? "true" : use(slot) + " < INT64_C(4294967295)");
    }
    if (t.k == NUM) return "is_index_num(" + use(slot) + ", i)";
    if (t.k == VAL) return use(slot) + ".t == T_NUM && is_index_num(" + use(slot) + ".n, i)";
    return "false";
  }
  std::string truth(int slot) {
    const T& t = s[slot];
    if (t.k == INT) return "(" + use(slot) + " != 0)";
    if (t.k == NUM) return "(" + use(slot) + " == " + use(slot) + " && " + use(slot) + " != 0)";
    if (t.k == BOOL) return use(slot);
    return "aot_truthy(I, " + use(slot) + ")";
  }
  static const char* rel(int op) { return op == OP_LT ? "<" : op == OP_LE ? "<=" : op == OP_GT ? ">" : ">="; }

  // ---- arithmetic ----

  static std::int64_t mask_of(std::int64_t hi) {
    std::int64_t m = 1;
    while (m <= hi) m <<= 1;
    return m - 1;
  }

  // Whether this addition steps a local: `i += 4`. Taken not to pass int32, and checked, so that a loop's counter stays
  // an integer.
  bool steps_local() const {
    if (k < 2 || k + 1 >= n || code[k - 1].op != OP_PUSH_INT || code[k - 2].op != OP_GET_LOCAL) return false;
    return (code[k + 1].op == OP_SET_LOCAL || code[k + 1].op == OP_INIT_LOCAL) && code[k + 1].a == code[k - 2].a;
  }

  void arith(int op) {
    int a = top(2), b = top(1);
    need_number(a);
    need_number(b);
    T x = ntype(a), y = ntype(b), r = num();
    std::string e;
    if (x.k == INT && y.k == INT) {
      double m = std::max(std::fabs(static_cast<double>(x.lo)), std::fabs(static_cast<double>(x.hi))) *
                 std::max(std::fabs(static_cast<double>(y.lo)), std::fabs(static_cast<double>(y.hi)));
      if (op == OP_ADD) r = integer(x.lo + y.lo, x.hi + y.hi);
      if (op == OP_SUB) r = integer(x.lo - y.hi, x.hi - y.lo);
      if (op == OP_MUL && m <= static_cast<double>(kSafe) && ((x.lo >= 0 && y.lo >= 0) || x.lo > 0 || y.lo > 0)) {  // no -0
        std::int64_t c[] = {x.lo * y.lo, x.lo * y.hi, x.hi * y.lo, x.hi * y.hi};
        r = integer(*std::min_element(c, c + 4), *std::max_element(c, c + 4));
      }
      if (op == OP_MOD && x.lo >= 0 && y.lo > 0) r = integer(0, std::min(x.hi, y.hi - 1));
      if (r.k == INT && (r.lo < -kSafe || r.hi > kSafe)) r = num();
    }
    if (r.k == INT) {
      bool wide = x.wide() || y.wide() || r.wide();
      const char* sign = op == OP_ADD ? "+" : op == OP_SUB ? "-" : op == OP_MUL ? "*" : "%";
      if ((op == OP_ADD || op == OP_SUB) && r.wide() && !x.wide() && !y.wide() && steps_local()) {
        r = integer(std::max(r.lo, kI32Min), std::min(r.hi, kI32Max));
        out("{ std::int64_t t = " + i64(a) + " " + sign + " " + i64(b) + "; if (t < INT64_C(-2147483648) || t > INT64_C(2147483647)) " + bail());
        pop(2);
        push(r, "static_cast<std::int32_t>(t)");
        out("}");
        return;
      }
      e = wide ? i64(a) + " " + sign + " " + i64(b) : num32(a) + " " + sign + " " + num32(b);
      if (wide && !r.wide()) e = "static_cast<std::int32_t>(" + e + ")";
    } else if (op == OP_MOD) {
      e = "aot_mod(" + dbl(a) + ", " + dbl(b) + ")";
    } else {
      e = dbl(a) + (op == OP_ADD ? " + " : op == OP_SUB ? " - " : op == OP_MUL ? " * " : " / ") + dbl(b);
    }
    pop(2);
    push(r, e);
  }
  std::string num32(int slot) { return s[slot].k == BOOL ? "static_cast<std::int32_t>(" + use(slot) + ")" : use(slot); }

  void bitop(int op) {
    int a = top(2), b = top(1);
    need_number(a);
    need_number(b);
    T x = i32type(a), y = i32type(b), r = int32();
    std::string p = i32(a), q = i32(b), e;
    if (op == OP_BAND || op == OP_BOR || op == OP_BXOR) {
      e = p + (op == OP_BAND ? " & " : op == OP_BOR ? " | " : " ^ ") + q;
      if (op == OP_BAND && (x.lo >= 0 || y.lo >= 0)) r = integer(0, x.lo < 0 ? y.hi : y.lo < 0 ? x.hi : std::min(x.hi, y.hi));
      if (op == OP_BOR && y.konst() && y.lo == 0) r = x, e = p;
      else if (op != OP_BAND && x.lo >= 0 && y.lo >= 0) r = integer(0, mask_of(std::max(x.hi, y.hi)));
    } else {
      std::string c = y.konst() ? lit(y.lo & 31) : "(" + q + " & 31)";
      int sh = static_cast<int>(y.lo & 31);
      if (op == OP_SHL) {
        e = "static_cast<std::int32_t>(static_cast<std::uint32_t>(" + p + ") << " + c + ")";
        if (y.konst() && x.lo >= 0 && (x.hi << sh) <= kI32Max) r = integer(x.lo << sh, x.hi << sh);
      } else if (op == OP_SHR) {
        e = p + " >> " + c;
        if (y.konst()) r = integer(x.lo >> sh, x.hi >> sh);
        else if (x.lo >= 0) r = integer(0, x.hi);
      } else {
        r = x.lo >= 0 ? integer(0, x.hi) : integer(0, kU32Max);
        if (y.konst()) r = x.lo >= 0 ? integer(x.lo >> sh, x.hi >> sh) : integer(0, kU32Max >> sh);
        e = "static_cast<std::uint32_t>(" + p + ") >> " + c;
        e = (r.wide() ? "static_cast<std::int64_t>(" : "static_cast<std::int32_t>(") + e + ")";
      }
    }
    pop(2);
    push(r, e);
  }

  // The addition of what may be strings.
  void add() {
    int a = top(2), b = top(1);
    if (numeric(a) && numeric(b)) return arith(OP_ADD);
    std::string x = box(a), y = box(b), fast = both_numbers(a, b), e = dbl(a) + " + " + dbl(b);
    out("{ Value t;");
    out("if (AOT_LIKELY(" + fast + ")) t = Value::number(" + e + ");");
    out("else { " + slow("aot_binary(I, OP_ADD, " + x + ", " + y + ")") + " t = I.aot_ret; }");
    pop(2);
    push(val(), "t");
    out("}");
  }

  // The condition of a relational operator, into `bool c`; the operands stay.
  void relation(int op) {
    int a = top(2), b = top(1);
    out("bool c;");
    if (ntype(a).k == INT && ntype(b).k == INT && numeric(a) && numeric(b)) {
      out("c = " + num32(a) + " " + rel(op) + " " + num32(b) + ";");
      return;
    }
    std::string cmp = "c = " + dbl(a) + " " + rel(op) + " " + dbl(b) + ";";
    if (numeric(a) && numeric(b)) return out(cmp);
    out("if (AOT_LIKELY(" + both_numbers(a, b) + ")) " + cmp);
    out("else { " + slow(std::string("aot_binary(I, ") + (op == OP_LT ? "OP_LT" : op == OP_LE ? "OP_LE" : op == OP_GT ? "OP_GT" : "OP_GE") + ", " + box(a) + ", " + box(b) + ")") + " c = I.aot_ret.b; }");
  }

  void equality(int op) {
    int a = top(2), b = top(1);
    bool neg = op == OP_NE || op == OP_SNE, strict = op == OP_SEQ || op == OP_SNE;
    out("{ bool c;");
    bool na = s[a].k == INT || s[a].k == NUM, nb = s[b].k == INT || s[b].k == NUM;
    if (na && nb) {
      if (s[a].k == INT && s[b].k == INT) out("c = " + use(a) + " == " + use(b) + ";");
      else out("c = " + dbl(a) + " == " + dbl(b) + ";");
    } else if (s[a].k == BOOL && s[b].k == BOOL) {
      out("c = " + use(a) + " == " + use(b) + ";");
    } else if (s[a].k == VAL && s[b].k == VAL && (s[a].nil || s[b].nil)) {
      int o = s[b].nil ? a : b;
      out("c = " + use(o) + (strict ? (s[s[b].nil ? b : a].nil == 1 ? ".t == T_NULL" : ".t == T_UNDEF") : ".is_nullish()") + ";");
    } else if (strict) {
      if (na || nb) {
        int o = na ? b : a, q = na ? a : b;
        if (s[o].k == BOOL) out("c = false;");
        else out("c = " + use(o) + ".t == T_NUM && " + use(o) + ".n == " + dbl(q) + ";");
      } else {
        out("c = aot_seq(I, " + box(a) + ", " + box(b) + ");");
      }
    } else {
      out("{ Value x = " + box(a) + ", y = " + box(b) + ";");
      out("if (x.t == T_NUM && y.t == T_NUM) c = x.n == y.n;");
      out("else { " + slow("aot_equals(I, x, y, c)") + " } }");
    }
    pop(2);
    push(boolean(), neg ? "!c" : "c");
    out("}");
  }

  void step_by(int slot, int by) {  // INC, DEC, INC_LOCAL
    need_number(slot);
    T x = ntype(slot);
    if (x.k == INT) {
      T r = integer(x.lo + by, x.hi + by);
      if (!x.wide()) {
        if (r.wide()) {
          std::int64_t edge = by > 0 ? kI32Max : kI32Min;
          out("if (" + num32(slot) + " == " + lit(edge) + ") " + bail());
          r = integer(std::max(r.lo, kI32Min), std::min(r.hi, kI32Max));
          if (r.lo > r.hi) r = int32();
        }
        set(slot, r, num32(slot) + (by > 0 ? " + 1" : " - 1"));
        return;
      }
      if (r.lo >= -kSafe && r.hi <= kSafe) return set(slot, r, use(slot) + (by > 0 ? " + 1" : " - 1"));
    }
    set(slot, num(), dbl(slot) + (by > 0 ? " + 1" : " - 1"));
  }

  // Stack slot i of the result takes what slot from[i] held (both counted from the top, 1 the uppermost).
  void permute(const std::vector<int>& from) {
    State was = s;
    std::string t = "{ ";
    int size = static_cast<int>(s.size());
    std::vector<std::string> tmp(from.size());
    for (std::size_t i = 0; i < from.size(); i++) {
      const T& x = was[size - from[i]];
      tmp[i] = x.konst() ? lit(x.lo) : fmt("t%d", static_cast<int>(i));
      if (!x.konst()) t += "auto " + tmp[i] + " = " + use(size - from[i], x) + "; ";
    }
    out(t);
    for (std::size_t i = 0; i < from.size(); i++) set(size - static_cast<int>(i) - 1, was[size - from[i]], tmp[i]);
    out("}");
  }

  static std::string site(int k) { return fmt("C + %d", k); }
  std::string name_of(const Ins& i) { return fmt("as_str(K[%d])", i.a); }

  // One instruction: the state after it, its edges and, when emitting, its C++. False: the evaluator has to run it.
  bool step() {
    const Ins& i = code[k];
    if (!supported(i.op)) return false;
    switch (i.op) {
      case OP_PUSH_CONST: {
        const Value& c = p->consts[i.a];
        if (c.t == T_NUM) {
          if (c.n == std::floor(c.n) && std::fabs(c.n) <= static_cast<double>(kSafe) && !(c.n == 0 && std::signbit(c.n))) push(integer(static_cast<std::int64_t>(c.n), static_cast<std::int64_t>(c.n)), "");
          else push(num(), std::isfinite(c.n) ? fmt("%a", c.n) : fmt("K[%d].n", i.a));
        } else {
          push(val(), fmt("K[%d]", i.a));
        }
        break;
      }
      case OP_PUSH_INT: push(integer(i.a, i.a), ""); break;
      case OP_PUSH_UNDEF: case OP_PUSH_NULL: {
        T t = val();
        t.nil = i.op == OP_PUSH_NULL ? 1 : 2;
        push(t, i.op == OP_PUSH_NULL ? "Value::null()" : "Value()");
        break;
      }
      case OP_PUSH_TRUE: push(boolean(), "true"); break;
      case OP_PUSH_FALSE: push(boolean(), "false"); break;
      case OP_PUSH_THIS:
        out("if (f->thisv.t == T_UNINIT) " + bail());
        push(val(), "f->thisv");
        break;
      case OP_PUSH_NEW_TARGET: push(val(), "f->new_target"); break;
      case OP_POP: pop(); break;
      case OP_NOP: break;
      case OP_DUP: {
        T t = s[top()];
        std::string e = use(top());
        push(t, e);
        break;
      }
      case OP_DUP2: {
        T x = s[top(2)], y = s[top(1)];
        std::string e = use(top(2)), g = use(top(1));
        push(x, e);
        push(y, g);
        break;
      }
      case OP_SWAP: permute({2, 1}); break;
      case OP_ROT3: permute({2, 3, 1}); break;
      case OP_ROT4: permute({2, 3, 4, 1}); break;

      case OP_GET_LOCAL: {
        if (s[i.a].uninit) out("if (" + use(i.a) + ".is_uninit()) " + bail());
        s[i.a].uninit = false;
        T t = s[i.a];
        push(t, use(i.a));
        break;
      }
      case OP_SET_LOCAL: case OP_INIT_LOCAL: {
        if (i.op == OP_SET_LOCAL && tdz[i.a] && s[i.a].uninit) out("if (" + use(i.a) + ".is_uninit()) " + bail());
        std::string e = use(top());
        set(i.a, s[top()], e);
        if (i.op == OP_INIT_LOCAL) pop();
        break;
      }
      case OP_INIT_SLOT: {
        if (in_memory[i.a]) return false;
        T t = val();
        t.uninit = true;
        set(i.a, t, "Value::uninit()");
        break;
      }
      case OP_INC_LOCAL: step_by(i.a, i.b); break;
      case OP_GET_CELL: case OP_GET_UPVAL: {
        std::string c = i.op == OP_GET_CELL ? fmt("aot_cell(B[%d])", i.a) : fmt("f->fn->upvals[%d]->v", i.a);
        out("{ const Value& t = " + c + "; if (t.is_uninit()) " + bail());
        push(val(), "t");
        out("}");
        break;
      }
      case OP_SET_CELL: case OP_SET_UPVAL: case OP_INIT_CELL: {
        std::string c = i.op != OP_SET_UPVAL ? fmt("aot_cell(B[%d])", i.a) : fmt("f->fn->upvals[%d]->v", i.a);
        bool check = i.op == OP_SET_CELL || (i.op == OP_SET_UPVAL && i.b >= 0);
        out("{ Value& t = " + c + "; " + (check ? "if (t.is_uninit()) " + bail() + " " : "") + "t = " + box(top()) + "; }");
        if (i.op == OP_INIT_CELL) pop();
        break;
      }
      case OP_INC_CELL:
        out(fmt("{ Value& t = aot_cell(B[%d]); if (t.t != T_NUM) ", i.a) + bail() + fmt(" t.n += %d; }", static_cast<int>(i.b)));
        break;
      case OP_GET_GLOBAL:
        out("{ Value t; Value* p = aot_global(I, " + name_of(i) + ", " + site(k) + ", false);");
        out("if (AOT_LIKELY(p != nullptr)) t = *p;");
        out("else { " + slow("aot_get_global(I, " + name_of(i) + ", " + site(k) + ")") + " t = I.aot_ret; }");
        push(val(), "t");
        out("}");
        break;
      case OP_SET_GLOBAL:
        out("{ Value* p = aot_global(I, " + name_of(i) + ", " + site(k) + ", true); if (!p) " + bail() + " *p = " + box(top()) + "; }");
        break;

      case OP_GET_PROP: {
        bool length = as_str(p->consts[i.a])->s == u"length";
        std::string b = box(top());
        out("{ Value t, o = " + b + ";");
        if (length) out("std::uint32_t n; if (AOT_LIKELY(aot_length(o, n))) t = Value::number(n); else");
        out("if (!AOT_LIKELY(aot_get_fast(o, " + name_of(i) + ", " + site(k) + ", t))) { " + slow("aot_get_prop(I, o, " + name_of(i) + ", " + site(k) + ")") + " t = I.aot_ret; }");
        pop();
        push(val(), "t");
        out("}");
        break;
      }
      case OP_GET_METHOD: {
        std::string b = box(top());
        out("{ Value t, o = " + b + ";");
        out("{ " + slow("aot_get_method(I, o, " + name_of(i) + ", " + site(k) + ")") + " t = I.aot_ret; }");
        pop();
        push(val(), "t");
        push(val(), "o");
        out("}");
        break;
      }
      case OP_SET_PROP: {
        T t = s[top()];
        std::string e = use(top());
        out("{ Value o = " + box(top(2)) + ", x = " + box(top()) + ";");
        out("if (!AOT_LIKELY(aot_set_fast(o, " + name_of(i) + ", " + site(k) + ", x))) { " + slow("aot_set_prop(I, o, " + name_of(i) + ", " + site(k) + ", x, f->code->strict)") + " }");
        pop(2);
        push(t, e);
        out("}");
        break;
      }
      case OP_GET_ELEM: case OP_GET_METHOD_ELEM: {
        int b = top(2), x = top(1);
        std::string decl, cond = index(x, decl);
        bool bits = i.op == OP_GET_ELEM && wants_int32(k, b);
        out("{ Value o = " + box(b) + "; " + decl + (bits ? "std::int32_t t = 0;" : "Value t;"));
        out("if (!(AOT_LIKELY(" + cond + ") && AOT_LIKELY(" + (bits ? "aot_elem_i32" : "aot_elem_fast") + "(o, i, t)))) {");
        out("  " + slow("aot_get_elem(I, o, " + box(x) + ")"));
        if (bits) out("  if (I.aot_ret.t == T_NUM) t = num_to_int32(I.aot_ret.n); else if (I.aot_ret.t != T_UNDEF) " + bail() + " }");
        else out("  t = I.aot_ret; }");
        pop(2);
        push(bits ? int32() : val(), "t");
        if (i.op == OP_GET_METHOD_ELEM) push(val(), "o");
        out("}");
        break;
      }
      case OP_SET_ELEM: {
        int b = top(3), x = top(2), v = top(1);
        T t = s[v];
        std::string decl, cond = index(x, decl), e = use(v);
        std::string store = t.k == INT && !t.wide() ? "aot_store_i32(I, o, i, " + e + ")" : t.k == INT || t.k == NUM ? "aot_store_num(I, o, i, " + dbl(v) + ")" : "aot_store_value(I, o, i, " + box(v) + ")";
        out("{ Value o = " + box(b) + "; " + decl);
        out("if (!(AOT_LIKELY(" + cond + ") && AOT_LIKELY(" + store + "))) { " + slow("aot_set_elem(I, o, " + box(x) + ", " + box(v) + ", f->code->strict)") + " } }");
        pop(3);
        push(t, e);
        break;
      }
      case OP_TO_KEY:
        if (s[top()].k == VAL) out("if (" + use(top()) + ".t == T_OBJ) " + bail());
        break;

      case OP_ADD: add(); break;
      case OP_SUB: case OP_MUL: case OP_DIV: case OP_MOD: arith(i.op); break;
      case OP_BAND: case OP_BOR: case OP_BXOR: case OP_SHL: case OP_SHR: case OP_USHR: bitop(i.op); break;
      case OP_EQ: case OP_NE: case OP_SEQ: case OP_SNE: equality(i.op); break;
      case OP_LT: case OP_LE: case OP_GT: case OP_GE:
        out("{");
        relation(i.op);
        pop(2);
        push(boolean(), "c");
        out("}");
        break;
      case OP_NOT: {
        std::string e = "!" + truth(top());
        pop();
        push(boolean(), e);
        break;
      }
      case OP_NEG: {
        need_number(top());
        T x = ntype(top());
        if (x.k == INT && (x.lo > 0 || x.hi < 0) && x.lo > -kSafe) {
          T r = integer(-x.hi, -x.lo);
          std::string e = r.wide() == x.wide() ? "-" + num32(top()) : r.wide() ? "-" + i64(top()) : "static_cast<std::int32_t>(-" + use(top()) + ")";
          pop();
          push(r, e);
        } else {
          std::string e = "-" + dbl(top());
          pop();
          push(num(), e);
        }
        break;
      }
      case OP_PLUS: case OP_TONUM: {
        need_number(top());
        if (s[top()].k == INT || s[top()].k == NUM) break;
        T t = ntype(top());
        std::string e = t.k == INT ? num32(top()) : dbl(top());
        pop();
        push(t, e);
        break;
      }
      case OP_INC: step_by(top(), 1); break;
      case OP_DEC: step_by(top(), -1); break;
      case OP_BNOT: {
        need_number(top());
        T x = i32type(top());
        std::string e = "~" + i32(top());
        pop();
        push(integer(~x.hi, ~x.lo), e);
        break;
      }
      case OP_TYPEOF: {
        std::string e = "mk(T_STR, I.type_name(" + box(top()) + "))";
        pop();
        push(val(), e);
        break;
      }

      case OP_JMP: out(go(i.a, s)); return true;
      case OP_JMP_F: case OP_JMP_T: {
        std::string c = truth(top());
        pop();
        out("if (" + std::string(i.op == OP_JMP_F ? "!" : "") + c + ") { " + go(i.a, s) + " }");
        break;
      }
      case OP_JF_LT: case OP_JF_LE: case OP_JF_GT: case OP_JF_GE:
        out("{");
        relation(OP_LT + (i.op - OP_JF_LT));
        pop(2);
        out("if (!c) { " + go(i.a, s) + " } }");
        break;
      case OP_JMP_F_KEEP: case OP_JMP_T_KEEP:
        out("if (" + std::string(i.op == OP_JMP_F_KEEP ? "!" : "") + truth(top()) + ") { " + go(i.a, s) + " }");
        pop();
        break;
      case OP_JMP_NN_KEEP: {
        std::string c = s[top()].k == VAL ? "!" + use(top()) + ".is_nullish()" : "true";
        out("if (" + c + ") { " + go(i.a, s) + " }");
        pop();
        break;
      }
      case OP_OPT_JMP: {
        int o = top(1 + i.b);
        std::string c = s[o].k == VAL ? use(o) + ".is_nullish()" : "false";
        State keep = s;
        out("if (" + c + ") {");
        if (i.b) pop(i.b);
        T u = val();
        u.nil = 2;
        set(top(), u, "Value()");
        out(go(i.a, s) + " }");
        s = keep;
        break;
      }

      case OP_CALL: case OP_NEW: {
        out(spill(s, k + 1) + fmt("I.sp = B + %d; f->pc = C + %d;", static_cast<int>(s.size()), k + 1));
        out(fmt("if (int r = %s(I, %d, K, %d); r != A_RETURN) return r;", i.op == OP_NEW ? "aot_new" : "aot_call", static_cast<int>(i.a), static_cast<int>(i.b)));
        for (int j = 0; j < static_cast<int>(s.size()); j++)
          if (kept(j, s, k + 1)) s[j].dirty = false;
        pop(i.a + 2);
        push(val(), "I.aot_ret");
        out("I.sp = TOP;");
        break;
      }
      case OP_RETURN:
        out(store_this() + "I.aot_ret = " + box(top()) + "; return A_RETURN;");
        return true;
      case OP_RETURN_UNDEF: out(store_this() + "I.aot_ret = Value(); return A_RETURN;"); return true;

      case OP_NEW_OBJECT: push(val(), fmt("aot_new_object(I, %d)", static_cast<int>(i.a))); break;
      case OP_NEW_ARRAY: {
        std::string e;
        for (int j = i.a; j >= 1; j--) e += (e.empty() ? "" : ", ") + box(top(j));
        out(i.a ? "{ const Value t[] = {" + e + "};" : "{ const Value* t = nullptr;");
        pop(i.a);
        push(val(), fmt("aot_array(I, t, %d)", static_cast<int>(i.a)));
        out("}");
        break;
      }
      case OP_ARRAY_PUSH:
        out("static_cast<Array*>(as_obj(" + use(top(2)) + "))->elems.push_back(" + box(top()) + ");");
        pop();
        break;
      case OP_INIT_PROP:
        out("aot_init_prop(I, as_obj(" + use(top(2)) + "), " + name_of(i) + ", " + box(top()) + ");");
        pop();
        break;
      case OP_INIT_ELEM:
        out("if (!aot_init_elem(as_obj(" + use(top(3)) + "), " + box(top(2)) + ", " + box(top()) + ")) " + bail());
        pop(2);
        break;
      case OP_CLOSURE: push(val(), fmt("ov(I.make_closure(f, %d))", static_cast<int>(i.a))); break;
      case OP_FOR_OF_NEXT:  // a built-in's iterator; any other is the evaluator's to call
        out("{ Value t; bool done; IterObj* it = static_cast<IterObj*>(as_obj(" + use(top()) + ")); if (it->mode == IT_USER) " + bail());
        out("if (!I.iter_step(it, t, done)) " + thrown());
        out("if (done) { " + go(i.a, s) + " }");
        push(val(), "t");
        out("}");
        break;
      case OP_TRY_PUSH: {
        // The handler finds the operands in the frame: nothing inside the try changes them. The locals are written when
        // something throws (thrown, OP_CALL); of what they hold then, nothing is known.
        std::string w;
        for (int j = nl; j < static_cast<int>(s.size()); j++) {
          if (s[j].dirty) w += fmt("B[%d] = ", j) + box(j) + "; ";
          s[j].dirty = false;
        }
        out(w + fmt("I.handlers.push_back(Handler{f, C + %d, B + %d, %s});", static_cast<int>(i.a), static_cast<int>(s.size()), i.b ? "true" : "false"));
        if (!emitting) {
          State h(static_cast<std::size_t>(nl));
          for (int j = 0; j < nl; j++) h[j].uninit = tdz[j];
          h.resize(s.size() + 1);
          enter(i.a, h);
        }
        break;
      }
      case OP_TRY_POP: out("I.handlers.pop_back();"); break;
      default: return false;
    }
    fall(s);
    return true;
  }

  // ---- the function ----

  // How many instructions from I on the lowered code would run in a row: an entry is not worth its dispatch for a few.
  bool worth(int i) const {
    for (int c = 0; i < n && c < 5; i++, c++) {
      if (!supported_at[i]) return false;
      if (code[i].op == OP_JMP) return true;
      if (code[i].op == OP_RETURN || code[i].op == OP_RETURN_UNDEF) return c >= 2;
    }
    return true;
  }
  void enter(int at, const State& st) {
    if (at >= n) return;
    if (worth(at)) entries.insert(at);
    flow(at, st);
  }

  // Whether the lowered code is likely to win back what entering it costs. Lowered functions call each other without the
  // evaluator, so a small one is worth it too: its callers would leave their own lowered code to have it evaluated. Not
  // worth it is code that runs once (a script without a loop), and one mostly left to the evaluator.
  bool pays() const {
    int left = 0;
    for (int i = 0; i < n; i++) {
      if ((code[i].op == OP_JMP || code[i].op == OP_JMP_T || code[i].op == OP_JMP_F) && code[i].a <= i) return true;
      if (!supported(code[i].op)) left++;
    }
    return !p->is_script && n >= least_run * left;
  }

  bool run(std::string& text, const std::string& name, std::vector<int>& at) {
    if (p->is_generator || p->is_async || n == 0) return false;
    in_memory.assign(static_cast<std::size_t>(nl), false);
    tdz.assign(static_cast<std::size_t>(nl), false);
    supported_at.assign(static_cast<std::size_t>(n), 0);
    leader.assign(static_cast<std::size_t>(n) + 1, 0);
    for (int c : p->cellvars) in_memory[c] = true;
    for (int i = 0; i < n; i++) {
      const Ins& x = code[i];
      if (x.op == OP_DIRECT_EVAL || x.op == OP_GEN_START || x.op == OP_YIELD) return false;
      if (x.op == OP_TRY_PUSH) has_try = true;
      if (x.op == OP_GET_CELL || x.op == OP_SET_CELL || x.op == OP_INIT_CELL || x.op == OP_NEW_CELL || x.op == OP_FRESH_CELL || x.op == OP_INC_CELL) in_memory[x.a] = true;
      if (x.op == OP_INIT_SLOT) tdz[x.a] = true;
      supported_at[i] = supported(x.op) && !(x.op == OP_INIT_ELEM && x.b);  // b: it names a function
      all_ops[op_name(x.op)]++;
      if (!supported_at[i]) left_ops[op_name(x.op)]++;
      int fall = 0, jump = 0;
      bool jumps, terminal;
      op_effect(x, fall, jump, jumps, terminal);
      if (jumps) leader[x.a] = 1;
      if (jumps && x.a <= i && supported_at[x.a]) entries.insert(x.a);  // a loop's head: after a bail the evaluator comes back here
    }
    liveness();
    in.assign(static_cast<std::size_t>(n) + 1, State());
    reached.assign(static_cast<std::size_t>(n) + 1, 0);
    std::set<int> heads = entries;
    entries.clear();
    State first(static_cast<std::size_t>(nl));
    for (int i = 0; i < nl; i++) first[i].uninit = tdz[i];
    enter(0, first);
    std::set<int> after;  // the instructions that follow a call: entered when it returns
    while (!work.empty()) {
      k = work.back();
      work.pop_back();
      if (k >= n) continue;
      s = in[k];
      int op = code[k].op;
      if (step()) {
        if (op == OP_CALL || op == OP_NEW) after.insert(k + 1);
        continue;
      }
      int fall = 0, jump = 0;
      bool jumps, terminal;
      op_effect(code[k], fall, jump, jumps, terminal);
      // The evaluator runs it. It writes no local that is not in a cell; of the stack, take nothing for granted.
      State st = in[k];
      for (T& t : st) t.dirty = false;
      auto with_depth = [&](int d) {
        State r(st.begin(), st.begin() + nl);
        r.resize(static_cast<std::size_t>(nl + d));
        return r;
      };
      int d = static_cast<int>(st.size()) - nl;
      if (jumps) enter(code[k].a, with_depth(d + jump));
      if (!terminal) enter(k + 1, with_depth(d + fall));
    }
    for (int h : heads)
      if (reached[h]) entries.insert(h);
    for (int h : after)
      if (reached[h] && h < n && supported_at[h]) entries.insert(h);
    for (auto it = entries.begin(); it != entries.end();) it = supported_at[*it] ? std::next(it) : entries.erase(it);
    if (entries.empty()) return false;

    emitting = true;
    std::vector<char> label(static_cast<std::size_t>(n) + 1, 0);
    bool open = false;  // control falls from the instruction before
    for (k = 0; k < n; k++) {
      if (!reached[k]) {
        open = false;
        continue;
      }
      s = in[k];
      body += fmt("L%d:;  // %s\n", k, op_name(code[k].op));
      if (!step()) {
        body += "  " + bail() + "\n";
        open = false;
        continue;
      }
      open = true;
    }
    (void)open;
    std::string heads_text = "  switch (at) {\n", tail;
    for (int e : entries) {
      heads_text += fmt("    case %d: goto E%d;\n", e, e);
      tail += fmt("E%d:\n", e);
      for (int i = 0; i < static_cast<int>(in[e].size()); i++) {
        const T& t = in[e][i];
        if (t.k == DEAD || (i < nl && in_memory[i])) continue;
        if (t.k == INT) tail += fmt("  { std::int64_t t; if (!aot_load_int(B[%d], %s, %s, t)) goto N; ", i, ("INT64_C(" + std::to_string(t.lo) + ")").c_str(), ("INT64_C(" + std::to_string(t.hi) + ")").c_str()) +
                                (t.konst() ? std::string() : var(i, t) + (t.wide() ? " = t; " : " = static_cast<std::int32_t>(t); ")) + "}\n";
        else if (t.k == NUM) tail += fmt("  if (B[%d].t != T_NUM) goto N;\n  ", i) + var(i, t) + fmt(" = B[%d].n;\n", i);
        else if (t.k == BOOL) tail += fmt("  if (B[%d].t != T_BOOL) goto N;\n  ", i) + var(i, t) + fmt(" = B[%d].b;\n", i);
        else {
          if (t.nil) tail += fmt("  if (B[%d].t != %s) goto N;\n", i, t.nil == 1 ? "T_NULL" : "T_UNDEF");
          else if (!t.uninit && i < nl && tdz[i]) tail += fmt("  if (B[%d].t == T_UNINIT) goto N;\n", i);
          tail += "  " + var(i, t) + fmt(" = B[%d];\n", i);
        }
      }
      tail += fmt("  I.sp = TOP; goto L%d;\n", e);
      at.push_back(e);
    }
    heads_text += "    default: break;\n  }\nN:\n  f->pc = C + at;\n  return A_INTERP;\n";
    for (int b : bails) tail += fmt("X%d: ", b) + spill(in[b], b) + fmt("f->pc = C + %d; I.sp = B + %d; return A_INTERP;\n", b, static_cast<int>(in[b].size()));
    std::string decls;
    std::map<char, std::string> by;
    for (const std::string& v : vars) by[v[0]] += (by[v[0]].empty() ? "" : ", ") + v;
    for (auto& e : by) decls += std::string("  ") + (e.first == 'w' ? "std::int32_t " : e.first == 'l' ? "std::int64_t " : e.first == 'd' ? "double " : e.first == 'b' ? "bool " : "Value ") + e.second + ";\n";
    text = "static int " + name + "(StateImpl& I, Frame* f, int at) {\n  Value* const B = f->base;\n  Ins* const C = const_cast<Ins*>(f->code->code.data());\n  const Value* const K = f->code->consts.data();\n" +
           fmt("  Value* const TOP = B + %d;\n  (void)C, (void)K;\n", nl + p->max_stack) + decls + heads_text + body + tail + "}\n";
    return true;
  }
};

struct Out {
  std::string text, table;
  std::set<std::pair<std::uint64_t, std::uint64_t>> seen;
  int functions = 0, lowered = 0;
  bool on = false;
} result;

std::string comment(const std::u16string& s) {
  std::string r;
  for (char16_t c : s) r += c >= 0x20 && c < 0x7f && c != '\\' && c != '/' && c != '*' ? static_cast<char>(c) : '_';
  return r;
}

void observe(StateImpl&, FuncProto* p) {
  if (!result.on) return;
  AotHash h = aot_hash(p);
  if (!result.seen.insert({h.a, h.b}).second) return;
  result.functions++;
  std::string text, name = "fn_" + std::to_string(result.functions);
  std::vector<int> at;
  Lower l(p);
  if (!lower_all && !l.pays()) return;
  if (!l.run(text, name, at)) return;
  result.lowered++;
  result.text += "// " + (p->is_script ? std::string("a script") : comment(p->name->s)) + (p->lines.empty() ? "" : ", line " + std::to_string(p->lines[0])) + "\n" + text;
  result.text += "static const int " + name + "_at[] = {";
  for (std::size_t i = 0; i < at.size(); i++) result.text += (i ? ", " : "") + std::to_string(at[i]);
  result.text += "};\n\n";
  result.table += "    {{UINT64_C(" + std::to_string(h.a) + "), UINT64_C(" + std::to_string(h.b) + ")}, " + name + ", " + name + "_at, " + std::to_string(at.size()) + "},\n";
}

}  // namespace
}  // namespace js
}  // namespace nfcast

int main(int argc, char** argv) {
  using namespace nfcast::js;
  bool prelude = false, stats = false;
  std::string ident = "nfcast_js_aot_table";
  std::vector<std::string> files;
  for (int i = 1; i < argc; i++) {
    std::string a = argv[i];
    if (a == "--prelude") prelude = true;
    else if (a == "--stats") stats = true;
    else if (a == "--all") lower_all = true;
    else if (a == "--name" && i + 1 < argc) ident = argv[++i];
    else if (!a.empty() && a[0] == '-') {
      fprintf(stderr, "usage: %s [--prelude] [--name IDENT] [--all] [--stats] file.js ...\n", argv[0]);
      return 2;
    } else files.push_back(a);
  }
  compile_observer = observe;
  result.on = prelude;
  State S;
  result.on = true;
  for (const std::string& f : files) {
    std::ifstream in(f, std::ios::binary);
    if (!in) {
      fprintf(stderr, "%s: cannot open\n", f.c_str());
      return 1;
    }
    std::string src((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    bool module = f.size() > 4 && f.compare(f.size() - 4, 4, ".mjs") == 0;
    Ast ast;
    ModuleCode code;
    if (!(module ? S.I->compile_module(src, f, ast, code) : S.I->compile(src, f) != nullptr)) {
      fprintf(stderr, "%s: does not compile\n", f.c_str());
      return 1;
    }
  }
  printf("// Written by nfcast-js-aot: do not edit.\n#include \"nfcast_js_aot.hpp\"\n#if defined(__GNUC__) && !defined(__clang__)\n#pragma GCC diagnostic ignored \"-Wmaybe-uninitialized\"\n#endif\n"
         "#if defined(__GNUC__)\n#pragma GCC diagnostic ignored \"-Wunused-label\"\n#pragma GCC diagnostic ignored \"-Wtype-limits\"\n#pragma GCC diagnostic ignored \"-Wunused-variable\"\n#pragma GCC diagnostic ignored \"-Wunused-but-set-variable\"\n#endif\n\nnamespace nfcast {\nnamespace js {\n\n");
  fwrite(result.text.data(), 1, result.text.size(), stdout);
  printf("static const AotFunction functions[] = {\n%s    {{0, 0}, nullptr, nullptr, 0}};\n\n}  // namespace js\n}  // namespace nfcast\n\n"
         "extern const nfcast::js::AotTable %s;\nconst nfcast::js::AotTable %s = {nfcast::js::functions, %d};\n",
         result.table.c_str(), ident.c_str(), ident.c_str(), result.lowered);
  if (stats) {
    fprintf(stderr, "%d functions, %d lowered\n", result.functions, result.lowered);
    std::vector<std::pair<int, std::string>> v;
    int all = 0, left = 0;
    for (auto& e : all_ops) all += e.second;
    for (auto& e : left_ops) v.push_back({e.second, e.first}), left += e.second;
    std::sort(v.rbegin(), v.rend());
    fprintf(stderr, "%d instructions, %d left to the evaluator:", all, left);
    for (auto& e : v) fprintf(stderr, " %s %d", e.second.c_str(), e.first);
    fprintf(stderr, "\n");
  }
  return 0;
}
