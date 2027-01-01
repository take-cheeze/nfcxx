// pathb-metal-emit: Path B IR (docs/notes/pathb-stage2.md) of a CUDA device unit to Metal Shading Language, the Metal
// counterpart of tools/pathb-vulkan-emit, whose lowering this is; the two differ in how it is written out. The runtime
// (lib/metal) compiles the source when the program runs. docs/notes/cuda-metal.md.
//
//   pathb-metal-emit [--kernel=NAME]... [--var=NAME]... --image=IMAGE FILE.ir   # the image that lib/metal loads
//   pathb-metal-emit ... --out=DIR FILE.ir                                      # DIR/kN.metal and DIR/manifest.txt
//
// --kernel-ir=NAME names a kernel by its name in the IR.
//
// Exit status: 0 emitted, 1 malformed IR, 3 refused (a construct the emitter does not lower; the message names it).
//
// The lowering:
// - One library per kernel. A CUDA block is a threadgroup and a warp a SIMD group of 32, which the runtime checks.
// - A kernel's functions are members of one struct, whose members are what a shader has as globals: the arguments, the
//   shared memory, the private memory and the thread's indices.
// - A pointer is in a memory space known here wherever that can be found (Space): global memory is a 64-bit device
//   address, shared, private and constant memory are byte offsets into arrays. Where it cannot be found, the pointer is
//   64 bits, a local one with 4, 5 or 6 in the top four (no address has these), and an access tests them.
// - Control flow is structured (MSL has no goto). A jump that leaves more than one construct sets a flag and breaks out.
// - double, and 64-bit atomic operations, are refused: Metal does not have them. But an and, or or xor whose old value is
//   not read is two 32-bit ones.
// - Products and sums are not contracted.
// - The checks of the IR (bounds, null pointers, zero divisors, shift counts) emit nothing, as nvcc has none.
#include <sys/stat.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "../pathb-ptx-emit/ir.hpp"
#include "../pathb-ptx-emit/lower_types.hpp"

namespace {

using std::string;
using ll = long long;

bool g_fmad = true;         // off (-fmad=false): each sum, difference and product is rounded on its own
bool g_fast_math = false;   // -use_fast_math: divisions and square roots as the device has them

const Node kNone;
const string kEmpty;
const string &head_of(const Node &x) {
  return x.kind != Node::List || x.items.empty() || x.items[0].kind != Node::Atom ? kEmpty : x.items[0].text;
}
const Node &at(const Node &x, size_t i) { return x.kind != Node::List || i >= x.items.size() ? kNone : x.items[i]; }
bool is_reg(const Node &x) { return x.kind == Node::Atom && !x.text.empty() && x.text[0] == '%'; }
bool is_sym(const Node &x, char sig) { return x.kind == Node::Sym && x.sig == sig; }
string num(ll v) { return std::to_string(v); }
ll int_of(const Node &x) { return static_cast<ll>(as_int(&x)); }

const Ty kPtr{"ptr", -1, false, false}, kU32{"int", 4, false, false}, kS32{"int", 4, true, false}, kF32{"float", 4, false, false}, kF64{"float", 8, false, false};
bool is_ptr(const Ty &t) { return t.kind == "ptr"; }
bool is_float(const Ty &t) { return t.kind == "float"; }
int size_of(const Ty &t) { return is_ptr(t) ? 8 : t.is_bool ? 1 : t.size; }

// The memory space of a pointer. None: no pointer seen yet (or only null). Any: more than one, or not known here.
enum Space { None, Global, Shared, Priv, Const, Any };
Space join(Space a, Space b) { return a == None ? b : b == None || a == b ? a : Any; }

string scalar(const Ty &t) {
  if (is_ptr(t)) return "uint64_t";
  if (t.is_bool) return "bool";
  if (is_float(t) && t.size == 8) throw Refused("double (Metal has none)");
  if (is_float(t)) return t.size == 4 ? "float" : "float16_t";
  const string u = t.is_signed ? "" : "u";
  return t.size == 4 ? u + "int" : u + "int" + num(t.size * 8) + "_t";
}
// a type's name in memory (a bool is a byte), which also names its buffer reference and its view of shared memory
string mem_ty(const Ty &t) { return t.is_bool ? "uint8_t" : scalar(t); }
string ptr_rep(Space s) { return s == Shared || s == Priv || s == Const ? "int" : "uint64_t"; }

// a value of type `from` with the bits of e as type `to` (the same size)
string bits(const string &e, const string &from, const string &to) {
  if (from == to) return e;
  static const std::map<std::pair<string, string>, string> f = {
      {{"float", "int"}, "floatBitsToInt"},   {{"float", "uint"}, "floatBitsToUint"},   {{"int", "float"}, "intBitsToFloat"},
      {{"uint", "float"}, "uintBitsToFloat"}, {{"double", "int64_t"}, "doubleBitsToInt64"}, {{"double", "uint64_t"}, "doubleBitsToUint64"},
      {{"int64_t", "double"}, "int64BitsToDouble"}, {{"uint64_t", "double"}, "uint64BitsToDouble"}};
  auto it = f.find({from, to});
  return (it == f.end() ? to : it->second) + "(" + e + ")";
}

float to_float(const string &text) {
  char *end = nullptr;
  const double d = std::strtod(text.c_str(), &end);
  if (end == text.c_str() || *end) throw Refused("float constant " + text);
  return static_cast<float>(d);
}
string float_text(const string &text, const Ty &t) {
  if (t.size == 8) throw Refused("double (Metal has none)");
  const float f = to_float(text);
  uint32_t u;
  std::memcpy(&u, &f, 4);
  char s[64];
  if ((u & 0x7f800000u) == 0x7f800000u || ((u & 0x7f800000u) == 0 && u != 0)) {
    std::snprintf(s, sizeof s, "uintBitsToFloat(0x%xu)", u);
    return s;
  }
  std::snprintf(s, sizeof s, "%.9g", static_cast<double>(f));
  string r = s;
  if (r.find_first_of(".e") == string::npos) r += ".0";
  return f < 0 || r[0] == '-' ? "(" + r + ")" : r;
}
// a bool constant: true, false or a number, which the IR also writes in hexadecimal
bool truth(const Node &x) { return x.text == "true" || (x.text != "false" && as_int(&x) != 0); }
string int_text(const Ty &t, i128 v) {
  char s[64];
  const uint64_t u = static_cast<uint64_t>(v);
  if (t.size == 8) {
    std::snprintf(s, sizeof s, "%s0x%llxul%s", t.is_signed ? "int64_t(" : "", static_cast<unsigned long long>(u), t.is_signed ? ")" : "");
    return s;
  }
  const ll n = norm_int(static_cast<ll>(v), t);
  if (t.size < 4) return scalar(t) + "(" + num(n) + ")";
  if (!t.is_signed) return num(static_cast<ll>(static_cast<uint32_t>(n))) + "u";
  if (n == -2147483648LL) return "int(0x80000000u)";
  return n < 0 ? "(" + num(n) + ")" : num(n);
}

struct Agg { ll size = 0, align = 1; };
struct Data { Space sp = Global; ll off = 0, size = 0, align = 1; };

struct Slot {
  ll size = 0, align = 1;
  bool whole = true;        // only loaded and stored whole, by its name, in one type size
  bool escapes = false;     // its address goes somewhere this function does not follow
  std::optional<Ty> ty;     // whole: the variable's type; an array: its element type, when all accesses agree in size
  bool mixed = false;       // accesses of different sizes
  Space sp = None;          // whole and a pointer: where it points
  string var;
  ll priv = -1;             // escapes: its offset in `priv`
  bool wrote = false;       // may be changed: a store, a copy to it, or a use that is not a load
  ll in_args = -1;          // a kernel's by-value argument that is read where it is: its offset in the arguments
};

// A register that is a constant or computed offset into one object, known where it is made.
struct Bound {
  string slot;              // a slot of the function; or else the object is the space `sp` itself
  Space sp = None;
};
struct Reg {
  Ty ty;
  bool multi = false;       // assigned more than once
  Space sp = None;
  std::optional<Bound> bound;
  string var;
};

struct Fn;
struct Module {
  std::map<string, Agg> abi;
  std::map<string, Data> data;
  std::map<string, std::unique_ptr<Fn>> fns;
  std::vector<uint8_t> consts, globals;   // the bytes of the constant tables, and of the variables in global memory
  std::vector<string> vars;               // the variables' names, in the order of their offsets
  bool local_ptr_in_memory = false;       // a pointer that is not global is stored in memory
  bool changed = false;
  void up(Space &s, Space v) {
    const Space j = join(s, v);
    if (j != s) { s = j; changed = true; }
  }
};

struct Param { string reg; Ty ty; ll off = 0, size = 0, align = 1; bool byval = false, sret = false; Space sp = None; };

// A pointer's value: an offset expression (and the slot it is in, when that has its own array), or a 64-bit address.
struct Ptr { Space sp = None; string e; string slot; };
struct Val { string e; Ty ty; };

// One shader: what its functions use.
struct Shader {
  std::set<string> bufs, vbufs, shareds, helpers;   // element types of buffer references, volatile ones, views of shared memory
  std::map<string, ll> shared_off;
  ll shared_size = 0, priv_size = 0;
  bool dyn = false, warp = false, consts = false, priv = false, any = false;
};

struct Con {   // an enclosing construct that `break` leaves
  enum Kind { Loop, Switch, Region } kind;
  string label;                                            // Region: its label ("" for the body of a loop, see loop())
  int id = 0;
  std::vector<std::pair<string, std::pair<int, bool>>> exits;   // the flags of jumps that cross it: (flag, (target, continue))
  bool step_in_region = false;                             // Loop: `continue` is the end of the region around its body
};

struct Fn {
  Module &m;
  const Node &form;
  string name;
  bool kernel = false;
  std::vector<Param> params;
  std::optional<Ty> ret;
  Space ret_sp = None;
  std::vector<const Node *> body;
  std::map<string, Slot> slots;
  std::vector<string> slot_order;
  std::map<string, Reg> regs;
  std::vector<string> reg_order;
  std::set<string> callees;
  std::set<string> data_used;
  std::set<const Node *> dead_results;   // the calls whose value nothing reads

  // Where the statements are: a stretch of a list without labels or cases, so that control goes through all of it or leaves the list.
  struct Stretch { int up, loops; };
  struct Place { int stretch, order; };
  std::vector<Stretch> stretches;
  struct Def { const Node *value; Place at; };
  std::map<string, std::vector<Def>> defs;           // of the registers and of the slots, in the order of the text
  struct Use { const Node *x; Place at; };
  std::vector<Use> mmas, floors;
  std::map<const Node *, const Node *> floor_of;     // the operand of a floor: the call of fma, rounded down, that it is the value of
  std::map<const Node *, string> weight_of;          // the operand B of an mma: the register or slot that has its value before the loop
  std::map<string, string> lanes_of;                 // such a register or slot: the variable with its words from the other lanes
  std::set<string> weights;                          // all of them

  Shader *sh = nullptr;
  std::ostringstream out;
  std::vector<string> decls;
  std::vector<Con> cons;
  std::set<string> flags;
  int nid = 0, indent = 1;
  bool unroll = false;

  Fn(Module &mm, const Node &f) : m(mm), form(f) {}

  // ---------------------------------------------------------------- reading the function
  static string clean(const string &s) {
    string r;
    for (char c : s) r += isalnum(static_cast<unsigned char>(c)) ? c : '_';
    size_t p;
    while ((p = r.find("__")) != string::npos) r.erase(p, 1);   // GLSL reserves names with two underscores
    return r;
  }
  Agg agg(const Node &type) const {
    const Node &t = head_of(type) == "const" && type.items.size() == 2 ? type.items[1] : type;
    auto it = m.abi.find(at(t, 1).text);
    if (it == m.abi.end()) throw Refused("aggregate " + form_text(type));
    return it->second;
  }
  void read() {
    name = at(form, 1).text;
    for (size_t i = 2; i < form.items.size(); i++) {
      const Node &f = form.items[i];
      const string &h = head_of(f);
      if (h == "ret") {
        Ty t = parse_type(&at(f, 1));
        if (t.kind != "void") ret = t;
      } else if (h == "params") {
        ll off = 0;
        for (size_t k = 1; k < f.items.size(); k++) {
          const Node &p = f.items[k];
          Param q;
          if (head_of(p) == "sret") {
            q.sret = true;
            q.ty = kPtr;
            q.reg = "%" + num(static_cast<ll>(k - 1));
          } else if (head_of(p) == "param") {
            q.reg = at(p, 1).text;
            if (head_of(at(p, 3)) == "byval") {
              const Agg a = agg(at(at(p, 3), 1));
              q.byval = true;
              q.ty = kPtr;
              q.size = a.size;
              q.align = std::max(1LL, a.align);
            } else {
              q.ty = parse_type(&at(p, 3));
              q.size = q.align = size_of(q.ty);
            }
          } else {
            throw Refused("parameter " + form_text(p));
          }
          off = (off + q.align - 1) / q.align * q.align;
          q.off = off;
          off += q.size;
          params.push_back(q);
        }
      } else if (h == "slot") {
        Slot s;
        if (f.items.size() >= 5) {
          s.size = int_of(f.items[3]);
          s.align = std::max(1LL, int_of(f.items[4]));
        } else {
          s.size = s.align = size_of(parse_type(&at(f, 2)));
        }
        slots[at(f, 1).text] = s;
        slot_order.push_back(at(f, 1).text);
      } else if (h == "static" || h == "weak" || h == "always-inline" || h == "loc" || h == "section" || h == "noinline") {
      } else {
        body.push_back(&f);
      }
    }
    for (Param &p : params) {
      Reg &r = new_reg(p.reg, p.ty);
      if (p.byval) {   // a slot of the callee: its copy
        Slot s;
        s.size = std::max(1LL, p.size);
        s.align = p.align;
        const string n = "byval." + p.reg;
        slots[n] = s;
        slot_order.push_back(n);
        r.bound = Bound{n, Priv};
      } else if (kernel && is_ptr(p.ty)) {
        r.sp = Global;
      }
    }
    for (const Node *s : body) scan(*s);
    find_dead_results(body);
    for (const Node *s : body) uses(*s);
    std::vector<const Node *> all;
    for (const Node *s : body) {
      if (head_of(*s) == "block") flatten(*s, 1, all);
      else all.push_back(s);
    }
    int order = 0;
    places(all, -1, 0, order);
    share();
    // A kernel's aggregate that nothing changes needs no copy, which is slow when each thread makes one of some hundred bytes. Only
    // arguments in a buffer: push constants may be indexed only by a value that all threads share.
    if (kernel && !args_inline())
      for (const Param &p : params) {
        if (!p.byval || p.off % 4) continue;
        Slot &s = slots.at("byval." + p.reg);
        if (s.wrote || s.escapes) continue;
        s.in_args = p.off;
        s.whole = false;
      }
    int k = 0;
    for (const string &n : slot_order) {
      Slot &s = slots[n];
      s.var = "s" + num(k++) + "_" + clean(n);
      if (s.var.back() == '_') s.var += "0";
      if (!s.whole && !s.escapes && (s.mixed || !s.ty)) s.ty.reset();
    }
  }
  ll args_size() const { return params.empty() ? 0 : params.back().off + params.back().size; }
  bool args_inline() const { return args_size() <= 224; }   // push constants hold 256 bytes, 28 of them the head; more are in a buffer
  Reg &new_reg(const string &n, const Ty &t) {
    auto it = regs.find(n);
    if (it != regs.end()) {
      it->second.multi = true;
      return it->second;
    }
    Reg r;
    r.ty = t;
    r.var = "r" + clean(n.substr(1));
    reg_order.push_back(n);
    return regs[n] = r;
  }
  // the registers, and which of them are offsets into one object
  void scan(const Node &x) {
    if (x.kind == Node::Sym && x.sig == '@') data_used.insert(x.text);
    if (x.kind != Node::List) return;
    const string &h = head_of(x);
    if (h == "let") {
      const Node &v = at(x, 3);
      Ty t = parse_type(&at(x, 2));
      const bool again = regs.count(at(x, 1).text) != 0;
      Reg &r = new_reg(at(x, 1).text, t);
      if (!again && is_ptr(t)) r.bound = object(v);
      if (again) r.bound.reset();
    } else if (h == "set") {
      auto it = regs.find(at(x, 1).text);
      if (it == regs.end()) throw BadIR("set of " + at(x, 1).text + " before its let");
      it->second.multi = true;
      it->second.bound.reset();
    } else if (h == "call" && is_sym(at(x, 2), '&')) {
      callees.insert(at(x, 2).text);
    }
    for (const Node &c : x.items) scan(c);
  }
  // A register is read when it is used by anything but a let that only passes it on (a copy or an iconv) into a register
  // that is not read. The results of 64-bit atomics are looked at: only those nobody reads can be lowered.
  struct Reads {
    std::set<string> used;
    std::map<string, std::vector<string>> passed;
    std::vector<std::pair<string, const Node *>> calls;
    void visit(const Node &x) {
      if (is_reg(x)) used.insert(x.text);
      if (x.kind != Node::List) return;
      if (head_of(x) == "let") {
        const Node &v = at(x, 3);
        const Node &from = head_of(v) == "iconv" ? at(v, 2) : v;
        if (is_reg(from)) { passed[from.text].push_back(at(x, 1).text); return; }
        if (head_of(v) == "call") calls.push_back({at(x, 1).text, &v});
        visit(v);
        return;
      }
      for (const Node &c : x.items) visit(c);
    }
    bool read(const string &r) const {
      if (used.count(r)) return true;
      auto it = passed.find(r);
      if (it != passed.end())
        for (const string &to : it->second)
          if (to != r && read(to)) return true;
      return false;
    }
  };
  void find_dead_results(const std::vector<const Node *> &body) {
    Reads reads;
    for (const Node *s : body) reads.visit(*s);
    for (const auto &c : reads.calls)
      if (!reads.read(c.first)) dead_results.insert(c.second);
  }
  void places(const std::vector<const Node *> &l, int up, int loops, int &order) {
    auto fresh = [&] { stretches.push_back({up, loops}); return static_cast<int>(stretches.size()) - 1; };
    int here = fresh();
    auto define = [&](const string &n, const Node *v) { defs[n].push_back({v, {here, order}}); };
    for (const Node *x : l) {
      const string &h = head_of(*x);
      order++;
      if (h == "label" || h == "case" || h == "default") {
        here = fresh();
      } else if (h == "let") {
        const Node &v = at(*x, 3);
        define(at(*x, 1).text, &v);
        if (head_of(v) == "call" && at(v, 2).text == "__nfcxx_floorf" && v.items.size() == 4) floors.push_back({&at(v, 3), {here, order}});
      } else if (h == "set") {
        define(at(*x, 1).text, nullptr);
      } else if (h == "store" || h == "store.v") {
        if (is_sym(at(*x, 2), '$')) define(at(*x, 2).text, &at(*x, 3));
      } else if (h == "ptx-asm" && at(*x, 1).text.find("mma.sync.aligned.m16n8k") != string::npos) {
        mmas.push_back({x, {here, order}});
      } else if (h == "if" || h == "loop" || h == "switch") {
        for (const Node &c : x->items) {
          const string &p = head_of(c);
          if (p != "then" && p != "else" && p != "body" && p != "step") continue;
          std::vector<const Node *> in;
          flatten(c, 1, in);
          places(in, here, loops + (h == "loop"), order);
        }
      }
    }
  }
  // Control that is at b went through a before, in the same turn of every loop around a.
  bool dominates(const Place &a, const Place &b) const {
    if (a.order >= b.order) return false;
    for (int s = b.stretch; s >= 0; s = stretches[static_cast<size_t>(s)].up) if (s == a.stretch) return true;
    return false;
  }
  // What sets n for a use at b: its one definition, on the way to b, or the last of several, in the same stretch as b.
  const Def *reaching(const string &n, const Place &b) const {
    auto d = defs.find(n);
    if (d == defs.end()) return nullptr;
    if (d->second.size() == 1) return dominates(d->second[0].at, b) ? &d->second[0] : nullptr;
    const Def *last = nullptr;
    for (const Def &e : d->second) if (e.at.order < b.order) last = &e;
    return last && last->at.stretch == b.stretch ? last : nullptr;
  }
  // The registers and slots that v has its value from, the nearest first. Each is set on the way to the next and to `at`, so all these
  // definitions have the same value there.
  struct Copy { string name; const Def *def; };
  std::vector<Copy> copies(const Node *v, const Place &at) const {
    std::vector<Copy> r;
    Place next = at;
    while (r.size() < 256) {
      string n;
      if (is_reg(*v)) {
        n = v->text;
        if (is_ptr(regs.at(n).ty)) break;
      } else if (head_of(*v) == "load" && is_sym(at_(*v, 2), '$')) {
        n = at_(*v, 2).text;
        auto sl = slots.find(n);
        if (sl == slots.end() || !sl->second.whole || sl->second.escapes || !sl->second.ty || is_ptr(*sl->second.ty)) break;
      } else {
        break;
      }
      const Def *d = reaching(n, next);
      if (!d || !d->value || !dominates(d->at, at)) break;
      r.push_back({n, d});
      next = d->at;
      v = d->value;
    }
    return r;
  }
  static const Node &at_(const Node &x, size_t i) { return at(x, i); }
  void share() {
    // Operand B of an mma is often the same in every turn of a loop. Its words are needed from other lanes, by shuffles that are slow on
    // AMD and that no driver takes out of the loop, so they are made where the value is set. All lanes take part in an mma, so all are there.
    for (const Use &m : mmas) {
      const bool wide = m.x->items.size() == 13;
      for (size_t i = wide ? 10 : 8; i < (wide ? 12u : 9u) && i < m.x->items.size(); i++) {
        const Node &v = at(at(*m.x, i), 2);
        if (!is_reg(v)) continue;
        auto loops = [&](const Place &p) { return stretches[static_cast<size_t>(p.stretch)].loops; };
        const Copy *best = nullptr;   // in the fewest loops, and of those the first
        const std::vector<Copy> cs = copies(&v, m.at);
        for (const Copy &c : cs)
          if (defs.at(c.name).size() == 1 && loops(c.def->at) < loops(m.at) && (!best || loops(c.def->at) <= loops(best->def->at))) best = &c;
        if (!best) continue;
        weight_of[&v] = best->name;
        weights.insert(best->name);
      }
    }
    for (const Use &f : floors) {
      const std::vector<Copy> c = copies(f.x, f.at);
      if (c.empty()) continue;
      const Def &d = *c.back().def;
      if (head_of(*d.value) != "call" || at(*d.value, 2).text != "__nfcxx_ffma_rm" || d.value->items.size() != 6) continue;
      bool same = true;   // the operands have the same values at the floor
      for (size_t i = 3; i < 6; i++) {
        const Node &x = at(*d.value, i);
        if (is_reg(x)) { auto e = defs.find(x.text); same = same && e != defs.end() && e->second.size() == 1 && dominates(e->second[0].at, d.at); }
        else same = same && head_of(x) == "const";
      }
      if (same) floor_of[f.x] = d.value;
    }
  }
  void share_weight(const string &n, const string &var, const Ty &t) {
    if (!weights.count(n)) return;
    string &v = lanes_of[n];
    if (v.empty()) {
      v = "mb" + num(static_cast<ll>(lanes_of.size()));
      decls.push_back("array<uint, 8> " + v + ";");
    }
    line(v + " = " + helper("mma_lanes") + "(" + bits(var, scalar(t), "uint") + ");");
    sh->warp = true;
  }
  std::optional<Bound> object(const Node &v) {
    if (is_sym(v, '$')) return Bound{v.text, Priv};
    if (is_reg(v)) {
      auto it = regs.find(v.text);
      return it == regs.end() ? std::nullopt : it->second.bound;
    }
    const string &h = head_of(v);
    if (h == "bitcast") return object(at(v, 2));
    if (h == "offset" || h == "index") return object(at(v, 1));
    return std::nullopt;
  }
  // The slot an address is in, when that is known; whole: the address is the slot itself.
  Slot *slot_at(const Node &a, bool *whole) {
    *whole = is_sym(a, '$');
    auto b = object(a);
    if (!b || b->slot.empty()) return nullptr;
    auto it = slots.find(b->slot);
    if (it == slots.end()) throw BadIR("slot " + b->slot + " is not declared");
    return &it->second;
  }
  void access(const Node &a, const Ty &t) {
    bool whole;
    Slot *s = slot_at(a, &whole);
    if (!s) return;
    if (!whole || s->size != size_of(t) || (s->ty && (s->ty->is_bool != t.is_bool || is_ptr(*s->ty) != is_ptr(t)))) s->whole = false;
    if (s->ty && size_of(*s->ty) != size_of(t)) s->mixed = true;
    if (!s->ty) s->ty = t;
    if (size_of(t) < 4) s->mixed = s->mixed || !whole;
  }
  void escape(const Node &a) {
    bool whole;
    if (Slot *s = slot_at(a, &whole)) { s->escapes = true; s->whole = false; }
  }
  void wrote(const Node &a) {
    bool whole;
    if (Slot *s = slot_at(a, &whole)) s->wrote = true;
  }
  static int chunk(ll n) { return n % 4 == 0 ? 4 : n % 2 == 0 ? 2 : 1; }
  static int copy_chunk(const Node &x) {   // (copy BYTES DST SRC [ALIGN])
    const int c = chunk(int_of(at(x, 1)));
    return x.items.size() > 4 ? std::max(1, std::min(c, chunk(int_of(at(x, 4))))) : c;
  }
  // how the slots are used: every form that takes an address
  void uses(const Node &x) {
    if (x.kind != Node::List) return;
    const string &h = head_of(x);
    if (h == "load" || h == "load.v") {
      access(at(x, 2), parse_type(&at(x, 1)));
    } else if (h == "store" || h == "store.v") {
      access(at(x, 2), parse_type(&at(x, 1)));
      wrote(at(x, 2));
      escape(at(x, 3));
    } else if (h == "copy") {
      wrote(at(x, 2));
      for (int k : {2, 3}) {
        access(at(x, static_cast<size_t>(k)), Ty{"int", copy_chunk(x), false, false});
        bool w;
        if (Slot *s = slot_at(at(x, static_cast<size_t>(k)), &w)) s->whole = false;
      }
    } else if (h == "let") {
      const Node &v = at(x, 3);
      if (is_reg(v) || is_sym(v, '$')) {
        if (!regs.at(at(x, 1).text).bound) escape(v);
      } else if (head_of(v) == "bitcast" || head_of(v) == "offset" || head_of(v) == "index") {
        const Node &b = at(v, head_of(v) == "bitcast" ? 2 : 1);
        bool w;
        if (Slot *s = slot_at(b, &w)) s->whole = false;
        if (!regs.at(at(x, 1).text).bound) escape(b);
      } else {
        uses(v);
      }
    } else if (h == "ptx-asm") {
      for (size_t i = 2; i < x.items.size(); i++) {
        const Node &o = x.items[i];
        if (at(o, 1).text == "in") escape(at(o, 2));
        else access(at(o, 2), parse_type(&at(o, 3))), wrote(at(o, 2));
      }
    } else if (h == "set") {
      escape(at(x, 2));
    } else if (h == "return") {
      escape(at(x, 1));
    } else if (h == "call") {
      for (size_t i = 3; i < x.items.size(); i++) {
        const Node &a = x.items[i];
        const string &ah = head_of(a);
        escape(ah == "byval" || ah == "sret" ? at(a, 2) : a);
      }
    } else if (h == "pdiff" || h == "p2i" || (is_cmp(h) && is_ptr(parse_type(&at(x, 1))))) {
      for (size_t i = 1; i < x.items.size(); i++) escape(x.items[i]);
    } else {
      for (const Node &c : x.items) {
        if (h != "nonnull" && (is_reg(c) || is_sym(c, '$'))) wrote(c);   // an atomic, or a form that is not known here
        uses(c);
      }
    }
  }
  static bool is_cmp(const string &h) {
    static const std::set<string> c = {"lt", "le", "gt", "ge", "eq", "ne"};
    return c.count(h.substr(0, h.find('.'))) != 0;
  }

  // ---------------------------------------------------------------- the spaces of the pointers (to a fixed point over the module)
  Space space_of(const Node &x) {
    if (is_reg(x)) {
      auto it = regs.find(x.text);
      if (it == regs.end()) throw BadIR("register " + x.text + " is used before it is set");
      return it->second.bound ? it->second.bound->sp : it->second.sp;
    }
    if (is_sym(x, '$')) return Priv;
    if (is_sym(x, '@')) {
      auto it = m.data.find(x.text);
      if (it == m.data.end()) throw Refused("object " + x.text + " is not data of this module");
      return it->second.sp;
    }
    if (head_of(x) == "const") return int_of(at(x, 2)) == 0 ? None : Global;
    return None;
  }
  Space value_space(const Node &v) {
    const string &h = head_of(v);
    if (h.empty() || h == "null" || h == "const") return space_of(v);
    if (h == "bitcast") return space_of(at(v, 2));
    if (h == "offset" || h == "index") return space_of(at(v, 1));
    if (h == "load" || h == "load.v") {
      bool whole;
      Slot *s = slot_at(at(v, 2), &whole);
      if (s && s->whole) return s->sp;
      return m.local_ptr_in_memory ? Any : Global;
    }
    if (h == "call") {
      const string &c = at(v, 2).text;
      if (c == "__nfcxx_dynshared_addr") return Shared;
      if (c == "memset") return space_of(at(v, 3));
      auto it = m.fns.find(c);
      return it == m.fns.end() ? Any : it->second->ret_sp;
    }
    return Global;   // i2p
  }
  void spaces(const Node &x) {
    if (x.kind != Node::List) return;
    const string &h = head_of(x);
    if (h == "let" || h == "set") {
      Reg &r = regs.at(at(x, 1).text);
      if (is_ptr(r.ty) && !r.bound) m.up(r.sp, value_space(at(x, h == "let" ? 3 : 2)));
    } else if ((h == "store" || h == "store.v") && is_ptr(parse_type(&at(x, 1)))) {
      bool whole;
      Slot *s = slot_at(at(x, 2), &whole);
      const Space v = space_of(at(x, 3));
      if (s && s->whole) {
        m.up(s->sp, v);
      } else if (v != Global && v != None && !m.local_ptr_in_memory) {
        m.local_ptr_in_memory = m.changed = true;
      }
    } else if (h == "return" && ret && is_ptr(*ret)) {
      m.up(ret_sp, space_of(at(x, 1)));
    } else if (h == "call") {
      auto it = m.fns.find(at(x, 2).text);
      if (it != m.fns.end())
        for (size_t i = 3; i < x.items.size() && i - 3 < it->second->params.size(); i++) {
          Param &p = it->second->params[i - 3];
          const Node &a = head_of(x.items[i]) == "byval" || head_of(x.items[i]) == "sret" ? at(x.items[i], 2) : x.items[i];
          if (!is_ptr(p.ty)) continue;
          m.up(p.sp, space_of(a));
          if (!p.byval) m.up(it->second->regs.at(p.reg).sp, p.sp);
        }
    }
    for (const Node &c : x.items) spaces(c);
  }

  // ---------------------------------------------------------------- text
  void line(const string &s) { out << string(static_cast<size_t>(indent) * 2, ' ') << s << "\n"; }
  string temp(const string &type) {
    const string v = "t" + num(nid++);
    decls.push_back(type + " " + v + ";");
    return v;
  }

  // ---------------------------------------------------------------- pointers
  Slot &slot(const string &n) {
    auto it = slots.find(n);
    if (it == slots.end()) throw BadIR("slot " + n + " is not declared");
    return it->second;
  }
  Ptr slot_ptr(const string &n) {
    Slot &s = slot(n);
    if (s.escapes) return {Priv, num(s.priv), ""};
    return {Priv, "0", n};
  }
  static bool literal(const string &e) { return !e.empty() && e.find_first_not_of("0123456789") == string::npos; }
  static string plus(const string &a, ll k) {
    if (k == 0) return a;
    if (literal(a) && std::stoll(a) + k >= 0) return num(std::stoll(a) + k);
    return "(" + a + (k < 0 ? " - " : " + ") + num(k < 0 ? -k : k) + ")";
  }
  Ptr ptr(const Node &x) {
    if (is_reg(x)) {
      auto it = regs.find(x.text);
      if (it == regs.end()) throw BadIR("register " + x.text + " is used before it is set");
      const Reg &r = it->second;
      if (!is_ptr(r.ty)) throw BadIR("register " + x.text + " is not a pointer");
      if (!r.bound) return {r.sp, r.var, ""};
      Slot &s = slot(r.bound->slot);
      return {Priv, r.var, s.escapes ? "" : r.bound->slot};
    }
    if (is_sym(x, '$')) return slot_ptr(x.text);
    if (is_sym(x, '@')) {
      const Data &d = m.data.at(x.text);
      if (d.sp == Shared) return {Shared, num(shared(x.text, d.size, d.align)), ""};
      if (d.sp == Const) { sh->consts = true; return {Const, num(d.off), ""}; }
      return {Global, "(pc.globals + " + num(d.off) + "ul)", ""};
    }
    const string &h = head_of(x);
    if (h == "null") return {None, "0ul", ""};
    if (h == "const") return int_of(at(x, 2)) == 0 ? Ptr{None, "0ul", ""} : Ptr{Global, int_text(Ty{"int", 8, false, false}, as_int(&at(x, 2))), ""};
    throw Refused("pointer operand " + form_text(x));
  }
  ll shared(const string &n, ll size, ll align) {
    auto it = sh->shared_off.find(n);
    if (it != sh->shared_off.end()) return it->second;
    align = std::max(4LL, align);
    const ll off = (sh->shared_size + align - 1) / align * align;
    sh->shared_size = off + size;
    return sh->shared_off[n] = off;
  }
  // the pointer as space `to` holds it
  string as(const Ptr &p, Space to) {
    if (!p.slot.empty()) throw Refused("the address of slot " + p.slot + " of " + name + " is used as a value");
    const bool off = ptr_rep(to) == "int";
    if (p.sp == None) return off ? "NULL_OFF" : "0ul";
    if (p.sp == to) return p.e;
    if (to == Any) {
      if (p.sp == Global) return p.e;
      sh->any = true;
      return "tagged(" + p.e + ", " + num(p.sp == Shared ? 1 : p.sp == Priv ? 2 : 3) + "u)";
    }
    if (p.sp == Any) return off ? "int(uint(" + p.e + "))" : p.e;
    if (to == None) return p.e;
    throw Refused("a pointer of " + name + " changes its memory space");
  }
  Ptr moved(const Ptr &b, const string &idx, ll size, ll k) {   // b + idx * size + k
    if (b.sp == None) return b;
    Ptr r = b;
    if (ptr_rep(b.sp) == "int") {
      if (!idx.empty()) {
        const string i = literal(idx) ? num(std::stoll(idx) * size) : size == 1 ? idx : idx + " * " + num(size);
        r.e = literal(i) ? plus(b.e, std::stoll(i)) : b.e == "0" ? "(" + i + ")" : "(" + b.e + " + " + i + ")";
      }
      r.e = plus(r.e, k);
      return r;
    }
    if (!idx.empty()) r.e = "(" + b.e + " + uint64_t(sext(" + idx + ")" + (size == 1 ? "" : " * " + num(size) + "l") + "))";
    if (k) r.e = "(" + r.e + (k < 0 ? " - " : " + ") + num(k < 0 ? -k : k) + "ul)";
    return r;
  }

  // ---------------------------------------------------------------- memory
  // a value at byte o of the words `a`; no name: of the kernel's arguments
  static string word_load(const string &a, const string &o, const Ty &t) {
    const string T = mem_ty(t);
    const auto w = [&](const string &i) { return a.empty() ? "arg(" + i + ")" : a + "[" + i + "]"; };
    switch (size_of(t)) {
      case 1: return T + "(bitfieldExtract(" + w("(" + o + ") >> 2") + ", ((" + o + ") & 3) * 8, 8))";
      case 2: return T + "(bitfieldExtract(" + w("(" + o + ") >> 2") + ", ((" + o + ") & 2) * 8, 16))";
      case 4: return bits(w(literal(o) ? num(std::stoll(o) / 4) : "(" + o + ") >> 2"), "uint", T);
      default: return bits("packUint2x32(uvec2(" + w("(" + o + ") >> 2") + ", " + w("((" + o + ") >> 2) + 1") + "))", "uint64_t", T);
    }
  }
  void word_store(const string &a, const string &o, const Ty &t, const string &v) {
    const string T = mem_ty(t), w = a + "[(" + o + ") >> 2]";
    switch (size_of(t)) {
      case 1: line(w + " = bitfieldInsert(" + w + ", uint(" + v + "), ((" + o + ") & 3) * 8, 8);"); break;
      case 2: line(w + " = bitfieldInsert(" + w + ", uint(" + v + "), ((" + o + ") & 2) * 8, 16);"); break;
      case 4: line(w + " = " + bits(v, T, "uint") + ";"); break;
      default: {
        const string t2 = temp("uvec2");
        line(t2 + " = unpackUint2x32(" + bits(v, T, "uint64_t") + ");");
        line(w + " = " + t2 + ".x; " + a + "[((" + o + ") >> 2) + 1] = " + t2 + ".y;");
      }
    }
  }
  string shared_at(const string &o, const string &T, int size) {
    sh->shareds.insert(T);
    const string i = size == 1 ? o : literal(o) ? num(std::stoll(o) / size) : "(" + o + ") >> " + num(size == 2 ? 1 : size == 4 ? 2 : 3);
    return "(reinterpret_cast<threadgroup " + T + " *>(shm))[" + i + "]";
  }
  static string buf_at(const string &e, const string &T, bool vol = false) {
    return string("(*reinterpret_cast<") + (vol ? "volatile " : "") + "device " + T + " *>(ulong(" + e + ")))";
  }
  static string from_mem(const string &e, const Ty &t) { return t.is_bool ? "(" + e + " != uint8_t(0))" : e; }
  static string to_mem(const string &e, const Ty &t) { return t.is_bool ? "uint8_t(" + e + ")" : e; }

  // the memory at p as an expression for each space it may be in: visit(space's lvalue)
  Val load(const Ptr &p, const Ty &t, bool vol) {
    const string T = mem_ty(t);
    const int n = size_of(t);
    if (!p.slot.empty()) {
      Slot &s = slot(p.slot);
      if (s.in_args >= 0) return {from_mem(word_load("", plus(p.e, s.in_args), t), t), t};
      if (s.whole) return {is_ptr(t) ? s.var : bits(s.var, scalar(*s.ty), scalar(t)), t};
      if (!s.ty) return {from_mem(word_load(s.var, p.e, t), t), t};
      return {bits(s.var + "[" + element(p.e, n) + "]", mem_ty(*s.ty), T), t};
    }
    switch (p.sp) {
      case Global:
      case None:
        if (vol && n == 4) return {bits("atomicLoad(" + buf_at(p.e, "uint") + ", gl_ScopeDevice, 0, gl_SemanticsRelaxed)", "uint", T), t};
        return {from_mem(buf_at(p.e, T, vol), t), t};
      case Shared:
        if (vol && n == 4) return {bits("atomicLoad(" + shared_at(p.e, "uint", 4) + ", gl_ScopeWorkgroup, 0, gl_SemanticsRelaxed)", "uint", T), t};
        return {from_mem(shared_at(p.e, T, n), t), t};
      case Priv: sh->priv = true; return {from_mem(word_load("priv", p.e, t), t), t};
      case Const: sh->consts = true; return {from_mem(word_load("ctab", p.e, t), t), t};
      default: break;
    }
    const string r = temp(T);
    each_space(p, [&](const Ptr &q) { line(r + " = " + (t.is_bool ? "uint8_t(" + load(q, t, vol).e + ")" : load(q, t, vol).e) + ";"); });
    return {from_mem(r, t), t};
  }
  static string element(const string &o, int n) {
    if (literal(o)) return num(std::stoll(o) / n);
    return "(" + o + ") >> " + num(n == 4 ? 2 : 3);
  }
  void store(const Ptr &p, const Ty &t, const string &v0, bool vol) {
    const string T = mem_ty(t);
    const int n = size_of(t);
    if (!p.slot.empty()) {
      Slot &s = slot(p.slot);
      if (s.whole) line(s.var + " = " + (is_ptr(t) ? v0 : bits(v0, scalar(t), scalar(*s.ty))) + ";");
      else if (!s.ty) word_store(s.var, p.e, t, to_mem(v0, t));
      else line(s.var + "[" + element(p.e, n) + "] = " + bits(v0, T, mem_ty(*s.ty)) + ";");
      return;
    }
    const string v = to_mem(v0, t);
    switch (p.sp) {
      case Global:
      case None:
        if (vol && n == 4) line("atomicStore(" + buf_at(p.e, "uint") + ", " + bits(v, T, "uint") + ", gl_ScopeDevice, 0, gl_SemanticsRelaxed);");
        else line(buf_at(p.e, T, vol) + " = " + v + ";");
        return;
      case Shared: line(shared_at(p.e, T, n) + " = " + v + ";"); return;
      case Priv: sh->priv = true; word_store("priv", p.e, t, v); return;
      case Const: throw Refused("a store to constant memory");
      default: break;
    }
    const string w = temp(scalar(t));
    line(w + " = " + v0 + ";");
    each_space(p, [&](const Ptr &q) { if (q.sp != Const) store(q, t, w, vol); });
  }
  // code for a pointer whose space is only known when the shader runs
  void each_space(const Ptr &p, const std::function<void(const Ptr &)> &f) {
    sh->any = true;
    const string a = temp("uint64_t"), t = temp("uint");
    line(a + " = " + p.e + "; " + t + " = uint(" + a + " >> 60); " + t + " = " + t + " - 4u < 3u ? " + t + " - 3u : 0u;");
    const string o = "int(uint(" + a + "))";
    int k = 0;
    for (Space s : {Global, Shared, Priv, Const}) {
      line((k ? "else if (" : "if (") + t + " == " + num(k) + "u) {");
      k++;
      indent++;
      f(Ptr{s, s == Global ? a : o, ""});
      indent--;
      line("}");
    }
  }

  // ---------------------------------------------------------------- values
  Val operand(const Node &x) {
    if (is_reg(x)) {
      auto it = regs.find(x.text);
      if (it == regs.end()) throw BadIR("register " + x.text + " is used before it is set");
      if (is_ptr(it->second.ty)) return {as(ptr(x), Any), kPtr};
      return {it->second.var, it->second.ty};
    }
    const string &h = head_of(x);
    if (h == "const") {
      const Ty t = parse_type(&at(x, 1));
      const string &v = at(x, 2).text;
      if (t.is_bool) return {truth(at(x, 2)) ? "true" : "false", t};
      if (is_float(t)) return {float_text(v, t), t};
      if (!is_ptr(t)) return {int_text(t, as_int(&at(x, 2))), t};
    }
    if (h == "null") {
      const Ty t = parse_type(&at(x, 1));
      if (t.is_bool) return {"false", t};
      if (is_float(t)) return {"0.0", t};
      if (!is_ptr(t)) return {int_text(t, 0), t};
    }
    return {as(ptr(x), Any), kPtr};
  }
  // v as an operand of type t: the IR has the types right, up to the sign of an integer
  static string conv(const Val &v, const Ty &t) {
    if (is_ptr(v.ty) || is_ptr(t)) return is_ptr(v.ty) && is_ptr(t) ? v.e : is_ptr(v.ty) ? scalar(t) + "(" + v.e + ")" : "uint64_t(" + v.e + ")";
    if (is_float(v.ty) != is_float(t)) throw BadIR("a value of type " + scalar(v.ty) + " used as " + scalar(t));
    const string a = scalar(v.ty), b = scalar(t);
    if (a == b) return v.e;
    if (!is_float(t) && !v.ty.is_bool && t.size == 8 && v.ty.size == 4 && v.ty.is_signed) return t.is_signed ? "sext(" + v.e + ")" : "uint64_t(sext(" + v.e + "))";
    if (is_float(t) || v.ty.is_bool || t.is_bool) return b + "(" + v.e + ")";
    if (t.size > v.ty.size && v.ty.is_signed != t.is_signed) return b + "(" + scalar(Ty{"int", t.size, v.ty.is_signed, false}) + "(" + v.e + "))";
    return b + "(" + v.e + ")";
  }
  string val(const Node &x, const Ty &t) { return conv(operand(x), t); }
  static Ty sign(const Ty &t, bool s) { return Ty{"int", t.size, s, false}; }

  static string unsigned_of(const Ty &t) { return t.size == 8 ? "uint64_t" : "uint"; }
  static string wrapped(const Ty &t, const string &p, const string &op, const string &q) {
    const string u = unsigned_of(t);
    return scalar(t) + "(" + u + "(" + p + ") " + op + " " + u + "(" + q + "))";
  }
  Val rval(const Node &x, const Ty &dty) {
    const string &h = head_of(x);
    if (h.empty() || h == "const" || h == "null") return operand(x);
    static const std::map<string, string> bin = {
        {"wadd", "+"}, {"wsub", "-"}, {"wmul", "*"}, {"nadd", "+"}, {"nsub", "-"}, {"nmul", "*"}, {"and", "&"}, {"or", "|"},
        {"xor", "^"},  {"fadd", "+"}, {"fsub", "-"}, {"fmul", "*"}, {"fdiv", "/"}};
    if (auto b = bin.find(h); b != bin.end()) {
      const Ty t = parse_type(&at(x, 1));
      const string p = val(at(x, 2), t), q = val(at(x, 3), t);
      if (h == "fdiv" && t.size == 4 && !g_fast_math) return {helper("fdiv_rn") + "(" + p + ", " + q + ")", t};
      if (!g_fmad && (h == "fadd" || h == "fsub" || h == "fmul")) return {helper((t.size == 8 ? "d" : t.size == 2 ? "h" : "f") + h.substr(1) + "_rn") + "(" + p + ", " + q + ")", t};
      if (t.is_bool) return {"(" + p + (h == "and" ? " && " : h == "or" ? " || " : " != ") + q + ")", t};
      if (t.kind == "int") return {wrapped(t, p, b->second, q), t};
      return {"(" + p + " " + b->second + " " + q + ")", t};
    }
    if (h == "wneg" || h == "nneg" || h == "fneg" || h == "not") {
      const Ty t = parse_type(&at(x, 1));
      const string a = val(at(x, 2), t);
      if (h == "not") return {t.is_bool ? "(!" + a + ")" : scalar(t) + "(~" + a + ")", t};
      if (t.kind == "int") return {wrapped(t, "0", "-", a), t};
      return {"(-" + a + ")", t};
    }
    if (h == "cdiv" || h == "crem") {
      const Ty t = parse_type(&at(x, 1));
      const string a = val(at(x, 2), t), b = val(at(x, 3), t);
      if (h == "cdiv") return {"(" + a + " / " + b + ")", t};
      if (t.is_signed) return {"(" + a + " - " + a + " / " + b + " * " + b + ")", t};   // GLSL's % is undefined for a negative operand
      return {"(" + a + " % " + b + ")", t};
    }
    if (h == "cshl" || h == "cshr") {
      const Ty t = parse_type(&at(x, 1));
      const Val c = operand(at(x, 3));
      i128 k;
      const int w = t.size * 8;
      if (!literal_int(&at(x, 3), &k) || k < 0 || k >= w) {   // a count of the width or more: every bit is shifted out, as shl and shr do
        const string n = temp("uint"), a = val(at(x, 2), t);
        line(n + " = uint(" + c.e + ");");
        if (h == "cshr" && t.is_signed) return {scalar(t) + "(" + a + " >> min(" + n + ", " + num(w - 1) + "u))", t};
        return {"(" + n + " < " + num(w) + "u ? " + scalar(t) + "(" + a + (h == "cshl" ? " << " : " >> ") + n + ") : " + scalar(t) + "(0))", t};
      }
      const string a = val(at(x, 2), t);
      if (h == "cshl") return {scalar(t) + "(" + unsigned_of(t) + "(" + a + ") << int(" + c.e + "))", t};
      return {scalar(t) + "(" + a + " >> int(" + c.e + "))", t};
    }
    if (h == "iconv" || h == "p2i") {
      const Ty t = parse_type(&at(x, 1));
      if (h == "p2i") return {scalar(t) + "(" + as(ptr(at(x, 2)), Any) + ")", t};
      return {conv(operand(at(x, 2)), t), t};
    }
    if (h == "fconv" || h == "i2f" || h == "u2f") {
      const Ty t = parse_type(&at(x, 1));
      return {scalar(t) + "(" + operand(at(x, 2)).e + ")", t};
    }
    if (h == "cf2i") {   // the hardware's conversion saturates, as cvt.rzi does
      const Ty t = parse_type(&at(x, 1));
      const string a = operand(at(x, 2)).e;
      if (t.size == 8) return {helper(t.is_signed ? "f2l" : "f2ul") + "(" + a + ")", t};
      if (t.size >= 4) return {scalar(t) + "(" + a + ")", t};
      return {scalar(t) + "(" + (t.is_signed ? "int" : "uint") + "(" + a + "))", t};
    }
    if (is_cmp(h)) {
      static const std::map<string, string> ops = {{"lt", "<"}, {"le", "<="}, {"gt", ">"}, {"ge", ">="}, {"eq", "=="}, {"ne", "!="}};
      const size_t dot = h.find('.');
      const string op = ops.at(h.substr(0, dot)), suf = dot == string::npos ? "" : h.substr(dot + 1);
      Ty t = parse_type(&at(x, 1));
      if (is_ptr(t)) {
        const Ptr a = ptr(at(x, 2)), b = ptr(at(x, 3));
        Space s = join(a.sp, b.sp);
        if (s == None) s = Global;
        return {"(" + as(a, s) + " " + op + " " + as(b, s) + ")", Ty{"int", 1, false, true}};
      }
      if (t.kind == "int" && !t.is_bool && (suf == "s" || suf == "u")) t = sign(t, suf == "s");
      return {"(" + val(at(x, 2), t) + " " + op + " " + val(at(x, 3), t) + ")", Ty{"int", 1, false, true}};
    }
    if (h == "load" || h == "load.v") {
      const Ty t = parse_type(&at(x, 1));
      return load(ptr(at(x, 2)), t, h == "load.v");
    }
    if (h == "pdiff") {
      const Ptr a = ptr(at(x, 1)), b = ptr(at(x, 2));
      const Space s = join(a.sp, b.sp);
      return {scalar(dty) + "((int64_t(" + as(a, s) + ") - int64_t(" + as(b, s) + ")) / " + num(int_of(at(x, 3))) + "l)", dty};
    }
    if (h == "gpu") {
      string n = at(x, 2).text;
      std::replace(n.begin(), n.end(), '.', '_');
      auto v = special("__nfcxx_" + n);
      if (!v) throw Refused("special register " + n);
      return {conv(*v, dty), dty};
    }
    if (h == "call") {
      const Ty t = parse_type(&at(x, 1));
      Val v = call(x, &t);
      return {conv(v, t), t};
    }
    throw Refused("expression " + h);
  }
  Ptr ptr_value(const Node &v) {
    const string &h = head_of(v);
    if (h.empty() || h == "null" || h == "const") return ptr(v);
    if (h == "bitcast") return ptr(at(v, 2));
    if (h == "offset") return moved(ptr(at(v, 1)), "", 1, int_of(at(v, 2)));
    if (h == "index") {
      const Val i = operand(at(v, 2));
      const Ptr b = ptr(at(v, 1));
      i128 k;
      if (literal_int(&at(v, 2), &k)) return moved(b, "", 1, static_cast<ll>(k) * int_of(at(v, 3)));
      const string e = ptr_rep(b.sp) == "int" ? conv(i, kS32) : i.ty.is_bool ? "int(" + i.e + ")" : i.ty.size == 4 ? conv(i, kS32) : i.e;
      return moved(b, e, int_of(at(v, 3)), 0);
    }
    if (h == "load" || h == "load.v") {
      bool whole;
      const Space s = value_space(v);
      Slot *sl = slot_at(at(v, 2), &whole);
      if (sl && sl->whole) return {sl->sp, sl->var, ""};
      return {s, load(ptr(at(v, 2)), kPtr, h == "load.v").e, ""};
    }
    if (h == "i2p") return {Global, conv(operand(at(v, 2)), Ty{"int", 8, false, false}), ""};
    if (h == "call") {
      if (at(v, 2).text == "__nfcxx_dynshared_addr") { sh->dyn = true; return {Shared, "DYN_BASE", ""}; }
      const Space s = value_space(v);
      if (at(v, 2).text == "memset") { call(v, nullptr); return ptr(at(v, 3)); }
      return {s, call(v, &kPtr).e, ""};
    }
    throw Refused("pointer expression " + h);
  }

  // ---------------------------------------------------------------- calls
  std::optional<Val> special(const string &n) {
    static const std::map<string, string> t = {{"tid", "tid_%()"}, {"ctaid", "gl_WorkGroupID.%"}, {"ntid", "B%"}, {"nctaid", "pc.grid.%"}};
    if (n.compare(0, 8, "__nfcxx_") != 0 || n.size() < 11 || n[n.size() - 2] != '_') return std::nullopt;
    auto it = t.find(n.substr(8, n.size() - 10));
    if (it == t.end() || n.back() < 'x' || n.back() > 'z') return std::nullopt;
    string e = it->second;
    e[e.find('%')] = it->first == "ntid" ? static_cast<char>(toupper(n.back())) : n.back();
    return Val{e, kU32};
  }
  string helper(const string &n) { sh->helpers.insert(n); return n; }
  Val call(const Node &x, const Ty *ty) {
    if (!is_sym(at(x, 2), '&')) throw Refused("indirect call");
    const string &n = at(x, 2).text;
    if (auto v = special(n)) return *v;
    std::vector<const Node *> a;
    for (size_t i = 3; i < x.items.size(); i++) a.push_back(&x.items[i]);
    // A 64-bit and, or and xor whose old value nothing reads is two of 32 bits: each bit is still changed atomically
    if (dead_results.count(&x) && a.size() == 2)
      for (const char *op : {"And", "Or", "Xor"})
        if (n.find("atomic_" + string(1, static_cast<char>(std::tolower(op[0]))) + (op + 1) + "_l") != string::npos) {
          const string v = temp("ulong");
          line(v + " = ulong(" + val(*a[1], Ty{"int", 8, false, false}) + ");");
          atomic(*a[0], "uint", 4, [&](const string &l) {
            return "(atomic" + string(op) + "(" + l + ", uint(" + v + ")), atomic" + op + "(*(&(" + l + ") + 1), uint(" + v + " >> 32)))";
          });
          return Val{"0ul", Ty{"int", 8, false, false}};
        }
    if (auto v = builtin(n, a, ty)) return *v;
    auto it = m.fns.find(n);
    if (it == m.fns.end()) throw Refused("call of " + n + " (not a function of this module)");
    Fn &f = *it->second;
    if (f.kernel) throw Refused("call of kernel " + n);
    if (a.size() != f.params.size()) throw Refused("call of " + n + " with " + num(static_cast<ll>(a.size())) + " arguments");
    string list;
    for (size_t k = 0; k < a.size(); k++) {
      const Node &v = head_of(*a[k]) == "byval" || head_of(*a[k]) == "sret" ? at(*a[k], 2) : *a[k];
      if (k) list += ", ";
      list += is_ptr(f.params[k].ty) ? as(ptr(v), f.params[k].sp) : val(v, f.params[k].ty);
    }
    const string e = "f_" + clean(n) + "(" + list + ")";
    if (!f.ret) { line(e + ";"); return {"", kU32}; }
    const string r = temp(is_ptr(*f.ret) ? ptr_rep(f.ret_sp) : scalar(*f.ret));
    line(r + " = " + e + ";");
    return {r, *f.ret};
  }
  // the memory of an atomic operation on a 4- or 8-byte integer or a float: f(lvalue) is the expression
  string atomic(const Node &p, const string &T, int size, const std::function<string(const string &)> &f) {
    const Ptr q = ptr(p);
    const string r = temp(T);
    auto one = [&](const Ptr &o) {
      if (o.sp == Global || o.sp == None) line(r + " = " + f(buf_at(o.e, T)) + ";");
      else if (o.sp == Shared) line(r + " = " + f(shared_at(o.e, T, size)) + ";");
      else if (q.sp != Any) throw Refused("an atomic operation on private memory");
    };
    if (q.sp == Any) each_space(q, one);
    else one(q);
    return r;
  }
  void barrier() {
    line("threadgroup_barrier(mem_flags::mem_threadgroup | mem_flags::mem_device);");
  }
  std::optional<Val> builtin(const string &n, const std::vector<const Node *> &a, const Ty *ty) {
    if (n.compare(0, 8, "__nfcxx_") != 0) {
      if (n != "memset") return std::nullopt;   // its value, the pointer, is in ptr_value
      i128 v, c;
      if (a.size() != 3 || !literal_int(a[1], &v) || !literal_int(a[2], &c)) throw Refused("memset with a value or count that is not constant");
      const int k = chunk(static_cast<ll>(c));
      const uint32_t w = static_cast<uint32_t>(v & 255) * 0x01010101u;
      const string i = temp("int");
      const Ptr p = ptr(*a[0]);
      line("for (" + i + " = 0; " + i + " < " + num(static_cast<ll>(c)) + "; " + i + " += " + num(k) + ") {");
      indent++;
      const Ty t{"int", k, false, false};
      store(moved(p, i, 1, 0), t, int_text(t, w), false);
      indent--;
      line("}");
      return Val{"", kU32};
    }
    const string b = n.substr(8);
    auto need = [&](size_t k) { if (a.size() != k) throw Refused(n + " takes " + num(static_cast<ll>(k)) + " arguments"); };
    auto f = [&](size_t i) { return val(*a.at(i), kF32); };
    auto u = [&](size_t i) { return val(*a.at(i), kU32); };
    auto s = [&](size_t i) { return val(*a.at(i), kS32); };
    auto h16 = [&](size_t i) { return "uint16BitsToFloat16(uint16_t(" + operand(*a.at(i)).e + "))"; };
    auto h2 = [&](size_t i) { return "unpackFloat2x16(" + u(i) + ")"; };
    auto res = [&](const string &e, const Ty &t) { return Val{ty && !is_ptr(*ty) ? conv(Val{e, t}, *ty) : e, ty ? *ty : t}; };
    auto hbits = [&](const string &e) { return res("float16BitsToUint16(" + e + ")", Ty{"int", 2, false, false}); };
    static const Ty kB{"int", 1, false, true};

    if (b == "launch_bounds" || b == "assume" || b == "nanosleep") return Val{"", kU32};
    if (b == "unroll") { unroll = true; return Val{"", kU32}; }
    if (b == "syncthreads") { barrier(); return Val{"", kU32}; }
    if (b == "syncthreads_or" || b == "syncthreads_and" || b == "syncthreads_count") {
      const string w = shared_at(num(shared("(barrier)", 4, 4)), "uint", 4), v = temp("uint"), p = temp("bool");
      line(p + " = " + operand(*a.at(0)).e + " != 0;");
      barrier();
      line("if (gl_LocalInvocationIndex == 0) " + w + " = 0u;");
      barrier();
      line("if (" + string(b == "syncthreads_and" ? "!" : "") + p + ") atomicAdd(" + w + ", 1u);");
      barrier();
      line(v + " = " + w + ";");
      barrier();
      return res(b == "syncthreads_count" ? "int(" + v + ")" : "int(" + v + (b == "syncthreads_or" ? " != 0u)" : " == 0u)"), kS32);
    }
    if (b == "syncwarp") {
      sh->warp = true;
      line("subgroupBarrier();");
      return Val{"", kU32};
    }
    if (b == "threadfence" || b == "threadfence_system" || b == "threadfence_block") {
      line("atomic_thread_fence(mem_flags::mem_device | mem_flags::mem_threadgroup, memory_order_seq_cst);");
      return Val{"", kU32};
    }
    if (b == "cvta_generic_to_shared") return res("uint(" + as(ptr(*a.at(0)), Shared) + ")", kU32);

    // the warp
    auto full = [&](size_t i) {
      i128 v;
      return literal_int(a.at(i), &v) && static_cast<uint32_t>(v) == 0xffffffffu;
    };
    if (b.compare(0, 5, "shfl_") == 0) {   // the mask only says which lanes take part, and a lane outside it has no defined value
      sh->warp = true;
      const Val v0 = operand(*a.at(1));
      if (size_of(v0.ty) != 4) throw Refused(n + " of a " + scalar(v0.ty));
      i128 k;
      const bool lit = literal_int(a.at(2), &k);
      const string lane = lit ? num(static_cast<ll>(k) & 31) : "(" + u(2) + " & 31u)";
      string e;
      if (b.compare(0, 9, "shfl_sync") == 0) {
        e = lit ? "subgroupBroadcast(" + v0.e + ", " + lane + "u)" : "subgroupShuffle(" + v0.e + ", " + lane + ")";
      } else if (b.compare(0, 8, "shfl_xor") == 0) {
        // a literal is the same in every lane, which Metal's own shuffle by xor wants; it is faster than the general one
        const string xor_call = lit ? "subgroupShuffleXorSame(" : "subgroupShuffleXor(";
        e = xor_call + v0.e + ", " + (lit ? lane + "u" : lane) + ")";
        if (b.back() == 'w') {   // within groups of WIDTH lanes: past the end of its group a lane gets its own value
          const string v = temp(scalar(v0.ty)), w = u(3);
          line(v + " = " + v0.e + ";");   // the last argument is shfl.sync.bfly's clamp: WIDTH - 1 in its low bits
          e = "((" + lane + (lit ? "u" : "") + " <= (" + w + " & 31u)) ? " + xor_call + v + ", " + lane + (lit ? "u" : "") + ") : " + v + ")";
        }
      } else {
        const bool down = b.compare(0, 9, "shfl_down") == 0;
        const string v = temp(scalar(v0.ty)), l = temp("uint"), r = temp(scalar(v0.ty)), me = "gl_SubgroupInvocationID";
        line(v + " = " + v0.e + "; " + l + " = " + (lit ? lane + "u" : u(2)) + ";");
        line(r + " = " + (down ? "subgroupShuffleDown(" : "subgroupShuffleUp(") + v + ", " + l + ");");
        e = down ? "(" + me + " + " + l + " < 32u ? " + r + " : " + v + ")" : "(" + me + " >= " + l + " ? " + r + " : " + v + ")";
      }
      const string t = temp(scalar(v0.ty));
      line(t + " = " + e + ";");
      return res(t, v0.ty);
    }
    if (b == "ballot_sync" || b == "any_sync" || b == "all_sync") {
      sh->warp = true;
      const Val p0 = operand(*a.at(1));
      const string p = p0.ty.is_bool ? p0.e : "(" + p0.e + " != 0)", mask = full(0) ? "" : " & " + u(0), t = temp("uint");
      if (b == "ballot_sync") {
        line(t + " = subgroupBallot(" + p + ").x" + mask + ";");
        return res(t, kU32);
      }
      if (mask.empty()) line(t + " = uint(" + (b == "any_sync" ? "subgroupAny(" : "subgroupAll(") + p + "));");
      else if (b == "any_sync") line(t + " = uint((subgroupBallot(" + p + ").x" + mask + ") != 0u);");
      else line(t + " = uint((subgroupBallot(!" + p + ").x" + mask + ") == 0u);");
      return res(t, kU32);
    }
    if (b.compare(0, 7, "reduce_") == 0) {
      sh->warp = true;
      if (!full(0)) throw Refused(n + " with a mask that is not the whole warp");
      const Val v = operand(*a.at(1));
      static const std::map<string, string> r = {{"add", "Add"}, {"max", "Max"}, {"min", "Min"}, {"and", "And"}, {"or", "Or"}, {"xor", "Xor"}};
      auto it = r.find(b.substr(7, b.find('_', 7) - 7));
      if (it == r.end()) throw Refused(n);
      Ty t = v.ty;
      if (b.size() > 2 && b.compare(b.size() - 2, 2, "_u") == 0) t = sign(t, false);
      const string d = temp(scalar(t));
      line(d + " = subgroup" + it->second + "(" + conv(v, t) + ");");
      return res(d, t);
    }
    if (b == "match_any_sync") {
      sh->warp = true;
      const string t = temp("uint");
      line(t + " = " + helper("match_any") + "(" + u(1) + ")" + (full(0) ? "" : " & " + u(0)) + ";");
      return res(t, kU32);
    }

    // atomics
    if (b.compare(0, 7, "atomic_") == 0) {
      const char suffix = b.back();
      string op = b.substr(7, b.size() - 9);
      const bool uns = op[0] == 'u' && op != "u";
      if (uns) op = op.substr(1);
      const string T = suffix == 'f' ? "float" : suffix == 'l' ? "uint64_t" : uns ? "uint" : op == "max" || op == "min" ? "int" : "uint";
      if (suffix == 'l') throw Refused(n + " (Metal has no 64-bit atomic operations of this kind)");
      const Ty t = suffix == 'f' ? kF32 : suffix == 'l' ? Ty{"int", 8, false, false} : Ty{"int", 4, T == "int", false};
      if (op == "cas") {
        const string c = val(*a.at(1), t), v = val(*a.at(2), t);
        return res(atomic(*a[0], T, size_of(t), [&](const string &l) { return "atomicCompSwap(" + l + ", " + c + ", " + v + ")"; }), t);
      }
      static const std::map<string, string> ops = {{"add", "Add"}, {"max", "Max"}, {"min", "Min"}, {"and", "And"}, {"or", "Or"}, {"xor", "Xor"}, {"exch", "Exchange"}};
      auto it = ops.find(op);
      if (it == ops.end() || (suffix == 'f' && op != "add" && op != "exch")) throw Refused(n);
      const string v = val(*a.at(1), t);
      return res(atomic(*a[0], T, size_of(t), [&](const string &l) { return "atomic" + it->second + "(" + l + ", " + v + ")"; }), t);
    }

    // integers
    if (b == "umulhi") return res(helper("umulhi") + "(" + u(0) + ", " + u(1) + ")", kU32);
    if (b == "popc") return res("bitCount(" + u(0) + ")", kS32);
    if (b == "brev") return res("bitfieldReverse(" + u(0) + ")", kU32);
    if (b == "clz") return res("(31 - findMSB(" + u(0) + "))", kS32);
    if (b == "bfind_shiftamt") return res(helper("bfind_shiftamt") + "(" + u(0) + ")", kU32);
    if (b == "byte_perm") return res(helper("byte_perm") + "(" + u(0) + ", " + u(1) + ", " + u(2) + ")", kU32);
    if (b == "float_bits") return res("floatBitsToUint(" + f(0) + ")", kU32);
    if (b == "bits_float") return res("uintBitsToFloat(" + u(0) + ")", kF32);
    if (b == "dp4a") return res(helper("dp4a") + "(" + s(0) + ", " + s(1) + ", " + s(2) + ")", kS32);
    if (b == "rmi_u32") return res("uint(floor(" + f(0) + "))", kU32);
    if (b == "rni_s32") return res("int(roundEven(" + f(0) + "))", kS32);

    // float operations of one rounding, which are not contracted
    static const std::set<string> rn = {"fadd_rn", "fsub_rn", "fmul_rn", "fdiv_rn", "ffma_rm", "fadd_rm", "fsub_rm", "fadd_rp", "fsub_rp", "ffma_rn"};
    // floor of a product and sum that is rounded down: the nearest value has the same floor, unless it is a whole number itself. So the
    // doubles, slow on most devices, are seldom needed
    if (b == "floorf" && a.size() == 1)
      if (auto d = floor_of.find(a[0]); d != floor_of.end())
        return res(helper("floor_fma_rm") + "(" + val(at(*d->second, 3), kF32) + ", " + val(at(*d->second, 4), kF32) + ", " + val(at(*d->second, 5), kF32) + ")", kF32);
    if (b == "fmaf") return res(helper("ffma_rn") + "(" + f(0) + ", " + f(1) + ", " + f(2) + ")", kF32);
    if (rn.count(b)) {
      string l = f(0);
      for (size_t i = 1; i < a.size(); i++) l += ", " + f(i);
      return res(helper(b) + "(" + l + ")", kF32);
    }
    static const std::map<string, std::pair<string, int>> f1 = {
        {"fabsf", {"abs", 1}},     {"floorf", {"floor", 1}},
        {"ceilf", {"ceil", 1}},    {"truncf", {"trunc", 1}}, {"rintf", {"roundEven", 1}}, {"fmaxf", {"max", 2}},
        {"fminf", {"min", 2}},     {"sin_approx", {"sin", 1}}, {"cos_approx", {"cos", 1}}, {"exp2_approx", {"exp2", 1}}, {"rsqrtf", {"inversesqrt", 1}},
        {"expf", {"exp", 1}},      {"logf", {"log", 1}}};
    if (auto it = f1.find(b); it != f1.end()) {
      need(static_cast<size_t>(it->second.second));
      string l = f(0);
      for (size_t i = 1; i < a.size(); i++) l += ", " + f(i);
      return res(it->second.first + "(" + l + ")", kF32);
    }
    if (b == "sqrt") throw Refused("sqrt of a double (Metal has none)");
    if (b == "fsqrt_rp" || b == "fsqrt_rm" || b == "fsqrt_rn") return res(helper(b) + "(" + f(0) + ")", kF32);
    if (b == "sqrtf" && !g_fast_math) return res(helper("fsqrt_rn") + "(" + f(0) + ")", kF32);
    if (b == "frcp_rn") return res(helper("fdiv_rn") + "(1.0, " + f(0) + ")", kF32);
    if (b == "sqrtf") return res("sqrt(" + f(0) + ")", kF32);
    if (b == "log2f") return res((g_fast_math ? "log2" : helper("flog2")) + "(" + f(0) + ")", kF32);
    if (b == "fdividef") return res("(" + f(0) + " / " + f(1) + ")", kF32);
    if (b == "saturatef") return res(helper("saturatef") + "(" + f(0) + ")", kF32);
    if (b == "tanh_approx") return res("tanh(" + f(0) + ")", kF32);

    // halves, as their bits
    if (b == "h2f") return res("float(" + h16(0) + ")", kF32);
    if (b == "f2h_rn") return res(helper("f2h") + "(" + f(0) + ")", Ty{"int", 2, false, false});
    if (b == "hfma_rn") return hbits("fma(" + h16(0) + ", " + h16(1) + ", " + h16(2) + ")");
    static const std::map<string, string> ho = {{"hadd", "+"}, {"hsub", "-"}, {"hmul", "*"}, {"hmul_rn", "*"}};
    if (auto it = ho.find(b); it != ho.end() && (!g_fmad || b == "hmul_rn")) return hbits(helper(b == "hmul_rn" ? b : b + "_rn") + "(" + h16(0) + ", " + h16(1) + ")");
    else if (it != ho.end()) return hbits("(" + h16(0) + " " + it->second + " " + h16(1) + ")");
    if (b == "hmax" || b == "hmin") return hbits((b == "hmax" ? "max(" : "min(") + h16(0) + ", " + h16(1) + ")");
    static const std::map<string, string> hc = {{"hgt", ">"}, {"hlt", "<"}, {"hge", ">="}, {"hle", "<="}, {"heq", "=="}};
    if (b == "hne") return res("(" + h16(0) + " < " + h16(1) + " || " + h16(0) + " > " + h16(1) + ")", kB);   // false for a NaN
    if (auto it = hc.find(b); it != hc.end()) return res("(" + h16(0) + " " + it->second + " " + h16(1) + ")", kB);
    if (b == "h2neg") return res("(" + u(0) + " ^ 0x80008000u)", kU32);
    if (b == "h2abs") return res("(" + u(0) + " & 0x7fff7fffu)", kU32);
    if (b == "h2pack") return res("(uint(uint16_t(" + operand(*a.at(0)).e + ")) | (uint(uint16_t(" + operand(*a.at(1)).e + ")) << 16))", kU32);
    if (b == "h2lane0") return res("uint16_t(" + u(0) + " & 0xffffu)", Ty{"int", 2, false, false});
    if (b == "h2lane1") return res("uint16_t(" + u(0) + " >> 16)", Ty{"int", 2, false, false});
    static const std::map<string, string> h2o = {{"h2add", "+"}, {"h2sub", "-"}, {"h2mul", "*"}};
    if (auto it = h2o.find(b); it != h2o.end() && !g_fmad) return res("packFloat2x16(" + helper(b + "_rn") + "(" + h2(0) + ", " + h2(1) + "))", kU32);
    else if (it != h2o.end()) return res("packFloat2x16(" + h2(0) + " " + it->second + " " + h2(1) + ")", kU32);
    if (b == "h2fma_rn") return res("packFloat2x16(fma(" + h2(0) + ", " + h2(1) + ", " + h2(2) + "))", kU32);
    if (b == "h2max" || b == "h2min") return res("packFloat2x16(" + string(b == "h2max" ? "max(" : "min(") + h2(0) + ", " + h2(1) + "))", kU32);
    if (b == "f22h2_rn") return res("(uint(" + helper("f2h") + "(" + f(0) + ")) | (uint(f2h(" + f(1) + ")) << 16))", kU32);
    static const std::map<string, string> hm = {{"hgt2_mask", "greaterThan"}, {"hlt2_mask", "lessThan"}, {"hge2_mask", "greaterThanEqual"}, {"hle2_mask", "lessThanEqual"}, {"heq2_mask", "equal"}};
    if (auto it = hm.find(b); it != hm.end()) return res(helper("mask2") + "(" + it->second + "(" + h2(0) + ", " + h2(1) + "))", kU32);
    throw Refused("device function " + n);
  }

  // Inline PTX: the templates below, each by its meaning.
  void asm_stmt(const Node &s) {
    string t;
    for (char c : at(s, 1).text) {
      if (!isspace(static_cast<unsigned char>(c))) t += c;
      else if (!t.empty() && t.back() != ' ') t += ' ';
    }
    while (!t.empty() && t.back() == ' ') t.pop_back();
    std::vector<const Node *> o;
    for (size_t i = 2; i < s.items.size(); i++) o.push_back(&s.items[i]);
    auto ty = [&](size_t i) { return parse_type(&at(*o.at(i), 3)); };
    auto in = [&](size_t i, const Ty &want) { return val(at(*o.at(i), 2), want); };
    auto set = [&](size_t i, const string &e, const Ty &from) { store(ptr(at(*o.at(i), 2)), ty(i), bits(e, scalar(from), scalar(ty(i))), false); };
    auto global = [&](size_t i) { return is_ptr(ty(i)) ? ptr(at(*o.at(i), 2)) : Ptr{Global, in(i, Ty{"int", 8, false, false}), ""}; };
    auto shared_ptr = [&](size_t i) { return is_ptr(ty(i)) ? ptr(at(*o.at(i), 2)) : Ptr{Shared, in(i, kS32), ""}; };
    auto starts = [&](const char *p) { return t.compare(0, std::strlen(p), p) == 0; };
    static const std::map<string, string> f1 = {{"rcp.approx.ftz.f32 %0, %1;", "(1.0 / "}, {"sqrt.approx.ftz.f32 %0, %1;", "sqrt("}, {"ex2.approx.ftz.f32 %0, %1;", "exp2("},
                                                {"rsqrt.approx.ftz.f32 %0, %1;", "inversesqrt("}, {"lg2.approx.ftz.f32 %0, %1;", "log2("}};
    if (auto it = f1.find(t); it != f1.end()) { set(0, it->second + in(1, kF32) + ")", kF32); return; }
    if (starts("prefetch.") || t == "cp.async.wait_group 0;" || t == "cp.async.commit_group;") return;
    if (t == "div.approx.ftz.f32 %0, %1, %2;") { set(0, "(" + in(1, kF32) + " / " + in(2, kF32) + ")", kF32); return; }
    if (t == "ex2.approx.f16x2 %0, %1;") { set(0, "packFloat2x16(exp2(unpackFloat2x16(" + in(1, kU32) + ")))", kU32); return; }
    if (t == "mul.wide.u32 %0, %1, %2;") { set(0, "(uint64_t(" + in(1, kU32) + ") * uint64_t(" + in(2, kU32) + "))", Ty{"int", 8, false, false}); return; }
    if (t == "{ .reg .pred p; .reg .b32 t; and.b32 t, %1, %2; setp.ne.u32 p, t, 0; vote.sync.ballot.b32 %0, p, 0xffffffff; }") {
      sh->warp = true;
      set(0, "subgroupBallot((" + in(1, kU32) + " & " + in(2, kU32) + ") != 0u).x", kU32);
      return;
    }
    if (t == "{ .reg .b32 t; shl.b32 t, %1, %2; shr.s32 %0, t, 31; }") { set(0, "(int(" + in(1, kU32) + " << " + in(2, kU32) + ") >> 31)", kS32); return; }
    if (t == "{ .reg .pred p; .reg .b32 t; and.b32 t, %1, %2; setp.ne.b32 p, t, 0; selp.b32 %0, %3, %4, p; }") {
      auto word = [&](size_t i) { return bits(operand(at(*o.at(i), 2)).e, scalar(operand(at(*o.at(i), 2)).ty), "uint"); };
      set(0, "((" + in(1, kU32) + " & " + in(2, kU32) + ") != 0u ? " + word(3) + " : " + word(4) + ")", kU32);
      return;
    }
    if (t == "{ .reg .pred p; setp.ne.b32 p, %0, 0; setp.neu.and.f32 p, %2, 0f00000000, p; @p red.relaxed.gpu.global.add.f32 [%1], %2; }") {
      const string v = in(2, kF32);
      line("if (" + in(0, kU32) + " != 0u && " + v + " != 0.0) atomicAdd(" + buf_at(global(1).e, "float") + ", " + v + ");");
      return;
    }
    if (t == "st.relaxed.gpu.global.f32 [%0], %1;") { store(global(0), kF32, in(1, kF32), true); return; }
    if (t == "ld.cg.u32 %0, [%1];") { set(0, load(global(1), kU32, false).e, kU32); return; }
    if (t == "ld.cg.u16 %0, [%1];") { const Ty h{"int", 2, false, false}; set(0, conv(load(global(1), h, false), ty(0)), ty(0)); return; }
    if (t == "ld.cg.v2.u32 {%0, %1}, [%2];") {
      const Ptr p = global(2);
      set(0, load(p, kU32, false).e, kU32);
      set(1, load(moved(p, "", 1, 4), kU32, false).e, kU32);
      return;
    }
    if (starts("cp.async.c")) {   // done at once
      const size_t c = t.rfind(", ");
      const ll n = std::strtoll(t.c_str() + c + 2, nullptr, 10);
      if (t.find(".shared.global [%0], [%1], ") == string::npos || n < 4 || n > 16) throw Refused("inline PTX: " + t);
      for (ll k = 0; k < n; k += 4) store(moved(shared_ptr(0), "", 1, k), kU32, load(moved(global(1), "", 1, k), kU32, false).e, false);
      return;
    }
    if (starts("mma.sync.aligned.m16n8k16.row.col.f32.f16.f16.f32 {%0, %1, %2, %3}, {%4, %5, %6, %7}, {%8, %9}, {%10, %10, %10, %10};") ||
        starts("mma.sync.aligned.m16n8k8.row.col.f32.f16.f16.f32 {%0, %1, %2, %3}, {%4, %5}, {%6}, {%7, %7, %7, %7};")) {
      sh->warp = true;
      const bool wide = o.size() == 11;
      const string r = temp("vec4");
      auto lanes = [&](size_t i) {
        const Node &x = at(*o.at(i), 2);
        if (auto w = weight_of.find(&x); w != weight_of.end())
          if (auto l = lanes_of.find(w->second); l != lanes_of.end()) return l->second;
        return helper("mma_lanes") + "(" + in(i, kU32) + ")";
      };
      line(r + " = " + helper(wide ? "mma16" : "mma8") + "(" + (wide ? "uvec4(" : "uvec2(") + in(4, kU32) + ", " + in(5, kU32) + (wide ? ", " + in(6, kU32) + ", " + in(7, kU32) : string()) + "), " +
           lanes(wide ? 8 : 6) + (wide ? ", " + lanes(9) : string()) + ") + vec4(" + in(wide ? 10 : 7, kF32) + ");");
      for (size_t i = 0; i < 4; i++) set(i, r + "[" + num(static_cast<ll>(i)) + "]", kF32);
      return;
    }
    throw Refused("inline PTX: " + t);
  }

  // ---------------------------------------------------------------- statements
  void assign(const string &reg, const Node &v, const Ty &t) {
    Reg &r = regs.at(reg);
    if (is_ptr(r.ty)) {
      const Ptr p = ptr_value(v);
      line(r.var + " = " + (r.bound ? p.e : as(p, r.sp)) + ";");
      return;
    }
    const Val x = rval(v, t);
    line(r.var + " = " + conv(Val{conv(x, t), t}, r.ty) + ";");
    share_weight(reg, r.var, r.ty);
  }
  static bool has_continue(const Node &x) {   // one that is of the loop around x
    const string &h = head_of(x);
    if (h == "continue") return true;
    if (h == "loop") return false;
    if (x.kind == Node::List)
      for (const Node &c : x.items) if (has_continue(c)) return true;
    return false;
  }
  static bool has_goto(const Node &x, const string &l) {
    if (head_of(x) == "goto") return at(x, 1).text == l;
    if (x.kind == Node::List)
      for (const Node &c : x.items) if (has_goto(c, l)) return true;
    return false;
  }
  void open(Con::Kind k, const string &label = "") {
    Con c;
    c.kind = k;
    c.label = label;
    c.id = nid++;
    cons.push_back(c);
  }
  // after the construct's closing brace: the jumps that crossed it go on
  void close() {
    const Con c = cons.back();
    cons.pop_back();
    for (const auto &e : c.exits) {
      const bool here = !cons.empty() && cons.back().id == e.second.first;
      if (here) line("if (" + e.first + ") { " + e.first + " = false; " + (e.second.second ? "continue" : "break") + "; }");
      else line("if (" + e.first + ") break;");
    }
  }
  void jump(size_t target, bool cont) {
    const size_t top = cons.size() - 1;
    if (target == top) { line(cont ? "continue;" : "break;"); return; }
    if (cont) {   // GLSL's continue passes a switch
      bool only = true;
      for (size_t i = target + 1; i <= top; i++) only = only && cons[i].kind == Con::Switch;
      if (only) { line("continue;"); return; }
    }
    const string f = string(cont ? "c" : "b") + num(cons[target].id) + "_out";
    if (flags.insert(f).second) decls.push_back("bool " + f + " = false;");
    for (size_t i = target + 1; i <= top; i++) {
      auto &e = cons[i].exits;
      if (std::none_of(e.begin(), e.end(), [&](const auto &p) { return p.first == f; })) e.push_back({f, {cons[target].id, cont}});
    }
    line(f + " = true; break;");
  }
  // A list of statements. A label is the end of a region around the statements before it, which a goto to it breaks out of.
  void stmts(const std::vector<const Node *> &l, size_t from, size_t to) {
    for (size_t j = to; j-- > from;) {
      if (head_of(*l[j]) != "label") continue;
      const string &n = at(*l[j], 1).text;
      for (size_t i = j + 1; i < to; i++) if (has_goto(*l[i], n)) throw Refused("a goto back to label " + n);
      bool used = false;
      for (size_t i = from; i < j; i++) used = used || has_goto(*l[i], n);
      if (used) {
        line("do {");
        indent++;
        open(Con::Region, n);
        stmts(l, from, j);
        indent--;
        line("} while (false);");
        close();
      } else {
        stmts(l, from, j);
      }
      stmts(l, j + 1, to);
      return;
    }
    for (size_t i = from; i < to; i++) stmt(*l[i]);
  }
  static void flatten(const Node &x, size_t from, std::vector<const Node *> &l) {   // blocks have no scope here
    for (size_t i = from; i < x.items.size(); i++) {
      if (head_of(x.items[i]) == "block") flatten(x.items[i], 1, l);
      else l.push_back(&x.items[i]);
    }
  }
  void list(const Node &x) {
    std::vector<const Node *> l;
    flatten(x, 1, l);
    stmts(l, 0, l.size());
  }
  static const Node *part(const Node &s, const char *h) {
    for (const Node &c : s.items) if (head_of(c) == h) return &c;
    return nullptr;
  }
  void loop(const Node &s) {
    const Node *b = part(s, "body"), *st = part(s, "step");
    if (!b || !st) throw BadIR("loop without body and step");
    if (unroll) line("#pragma unroll");
    unroll = false;
    const bool region = st->items.size() > 1 && has_continue(*b);
    line("for (;;) {");
    indent++;
    open(Con::Loop);
    if (region) {   // continue goes to the step: the end of a region around the body
      line("do {");
      indent++;
      cons.back().step_in_region = true;
      open(Con::Region);
      list(*b);
      indent--;
      line("} while (false);");
      close();
    } else {
      list(*b);
    }
    list(*st);
    indent--;
    line("}");
    close();
  }
  void switch_stmt(const Node &s) {
    const Node *b = part(s, "body");
    if (!b) throw BadIR("switch without body");
    const Val v = operand(at(s, 1));
    if (v.ty.kind != "int" || v.ty.size > 4) throw Refused("switch on a " + scalar(v.ty));
    std::vector<const Node *> l;
    flatten(*b, 1, l);
    line("switch (" + conv(v, kS32) + ") {");
    indent++;
    open(Con::Switch);
    size_t i = 0;
    while (i < l.size() && head_of(*l[i]) != "case" && head_of(*l[i]) != "default") i++;
    while (i < l.size()) {
      const string &h = head_of(*l[i]);
      if (h == "case") line("case " + num(static_cast<int32_t>(as_int(&at(at(*l[i], 1), 2)))) + ":");
      else line("default:");
      size_t j = ++i;
      while (j < l.size() && head_of(*l[j]) != "case" && head_of(*l[j]) != "default") j++;
      indent++;
      stmts(l, i, j);
      indent--;
      i = j;
    }
    line("  break;");
    indent--;
    line("}");
    close();
  }
  void stmt(const Node &s) {
    const string &h = head_of(s);
    if (h == "block") {
      list(s);
    } else if (h == "let") {
      assign(at(s, 1).text, at(s, 3), parse_type(&at(s, 2)));
    } else if (h == "set") {
      assign(at(s, 1).text, at(s, 2), regs.at(at(s, 1).text).ty);
    } else if (h == "store" || h == "store.v") {
      const Ty t = parse_type(&at(s, 1));
      const Ptr p = ptr(at(s, 2));
      if (is_ptr(t)) {
        Slot *sl = p.slot.empty() ? nullptr : &slot(p.slot);
        store(p, t, as(ptr(at(s, 3)), sl && sl->whole ? sl->sp : m.local_ptr_in_memory ? Any : Global), h == "store.v");
      } else {
        store(p, t, val(at(s, 3), t), h == "store.v");
        if (is_sym(at(s, 2), '$') && weights.count(at(s, 2).text)) { const Slot &sl = slot(p.slot); share_weight(at(s, 2).text, sl.var, *sl.ty); }
      }
    } else if (h == "copy") {
      const ll n = int_of(at(s, 1));
      const Ptr d = ptr(at(s, 2)), r = ptr(at(s, 3));
      const Ty t{"int", copy_chunk(s), false, false};
      std::vector<string> v;
      for (ll o = 0; o < n; o += t.size) {
        v.push_back(temp(scalar(t)));
        line(v.back() + " = " + load(moved(r, "", 1, o), t, false).e + ";");
      }
      for (ll o = 0; o < n; o += t.size) store(moved(d, "", 1, o), t, v[static_cast<size_t>(o / t.size)], false);
    } else if (h == "if") {
      const Node *t = part(s, "then"), *e = part(s, "else");
      if (!t) throw BadIR("if without then");
      line("if (" + operand(at(s, 1)).e + ") {");
      indent++;
      list(*t);
      indent--;
      if (e && e->items.size() > 1) {
        line("} else {");
        indent++;
        list(*e);
        indent--;
      }
      line("}");
    } else if (h == "loop") {
      loop(s);
    } else if (h == "switch") {
      switch_stmt(s);
    } else if (h == "goto") {
      const string &n = at(s, 1).text;
      for (size_t i = cons.size(); i-- > 0;)
        if (cons[i].kind == Con::Region && !cons[i].label.empty() && cons[i].label == n) { jump(i, false); return; }
      throw Refused("a goto to label " + n + ", which is not the end of a list around it");
    } else if (h == "label") {
    } else if (h == "break") {
      for (size_t i = cons.size(); i-- > 0;)
        if (cons[i].kind != Con::Region) { jump(i, false); return; }
      throw BadIR("break outside a loop or switch");
    } else if (h == "continue") {
      for (size_t i = cons.size(); i-- > 0;)
        if (cons[i].kind == Con::Loop) {
          if (cons[i].step_in_region) jump(i + 1, false);
          else jump(i, true);
          return;
        }
      throw BadIR("continue outside a loop");
    } else if (h == "ptx-asm") {
      asm_stmt(s);
    } else if (h == "return") {
      if (!ret) line("return;");
      else if (is_ptr(*ret)) line("return " + as(ptr(at(s, 1)), ret_sp) + ";");
      else line("return " + val(at(s, 1), *ret) + ";");
    } else if (h == "trap") {
      line(ret ? "return " + zero(*ret) + ";" : "return;");
    } else if (h == "eval") {
      const Node &c = at(s, 1);
      if (head_of(c) != "call") throw Refused("eval of " + form_text(c));
      call(c, nullptr);
    } else if (h == "loc" || h == "likely" || h == "unlikely" || h == "unreachable" || h == "bounds" || h == "nonnull") {
    } else {
      throw Refused("statement " + (h.empty() ? form_text(s) : h));
    }
  }
  string zero(const Ty &t) const {
    if (is_ptr(t)) return ptr_rep(ret_sp) + "(0)";
    return t.is_bool ? "false" : scalar(t) + "(0)";
  }

  // The function's GLSL.
  string signature() const {
    string sig = (ret ? is_ptr(*ret) ? ptr_rep(ret_sp) : scalar(*ret) : string("void")) + " f_" + clean(name) + "(";
    if (!kernel)
      for (size_t i = 0; i < params.size(); i++)
        sig += string(i ? ", " : "") + (is_ptr(params[i].ty) ? ptr_rep(params[i].sp) : scalar(params[i].ty)) + " p" + num(static_cast<ll>(i));
    return sig + ")";
  }
  string compile(Shader &shader) {
    sh = &shader;
    out.str("");
    decls.clear();
    flags.clear();
    cons.clear();
    lanes_of.clear();
    nid = 0;
    for (const string &n : slot_order) {
      Slot &s = slots[n];
      if (s.in_args >= 0) continue;
      if (s.escapes) {
        s.priv = (sh->priv_size + 7) / 8 * 8;
        sh->priv_size = s.priv + (s.size + 3) / 4 * 4;
        sh->priv = true;
      } else if (s.whole) {
        if (s.ty) decls.push_back((is_ptr(*s.ty) ? ptr_rep(s.sp) : scalar(*s.ty)) + " " + s.var + ";");
      } else if (s.ty) {
        decls.push_back(mem_ty(*s.ty) + " " + s.var + "[" + num(std::max(1LL, (s.size + size_of(*s.ty) - 1) / size_of(*s.ty))) + "];");
      } else {
        decls.push_back("uint " + s.var + "[" + num((s.size + 3) / 4) + "];");
      }
    }
    for (const string &n : reg_order) {
      const Reg &r = regs[n];
      decls.push_back((is_ptr(r.ty) ? r.bound ? string("int") : ptr_rep(r.sp) : scalar(r.ty)) + " " + r.var + ";");
    }
    int k = 0;
    for (const Param &p : params) {
      const Reg &r = regs.at(p.reg);
      if (p.byval) {
        const Ptr d = slot_ptr("byval." + p.reg);
        line(r.var + " = " + d.e + ";");
        const Slot &sl = slot("byval." + p.reg);
        if (sl.in_args >= 0) { k++; continue; }
        if (sl.whole && !sl.ty) { k++; continue; }   // not used
        const int c = std::max<int>(1, std::min<ll>(sl.ty && !sl.escapes ? size_of(*sl.ty) : 4, 8));
        const Ty t{"int", c, false, false};
        for (ll o = 0; o + c <= p.size; o += c) {
          const string v = kernel ? arg(p.off + o, t) : load(moved(Ptr{p.sp, "p" + num(k), ""}, "", 1, o), t, false).e;
          store(moved(d, "", 1, o), t, v, false);
        }
        for (ll o = p.size / c * c; o < p.size; o++) {
          const Ty b{"int", 1, false, false};
          store(moved(d, "", 1, o), b, kernel ? arg(p.off + o, b) : load(moved(Ptr{p.sp, "p" + num(k), ""}, "", 1, o), b, false).e, false);
        }
      } else if (kernel) {
        line(r.var + " = " + from_mem(arg(p.off, p.ty), p.ty) + ";");
      } else {
        line(r.var + " = p" + num(k) + ";");
      }
      k++;
    }
    std::vector<const Node *> l;
    for (const Node *s : body) {
      if (head_of(*s) == "block") flatten(*s, 1, l);
      else l.push_back(s);
    }
    stmts(l, 0, l.size());
    if (ret) line("return " + zero(*ret) + ";");
    string r = signature() + " {\n";
    for (const string &d : decls) r += "  " + d + "\n";
    return r + out.str() + "}\n";
  }
  // the bytes of the kernel's arguments at a constant offset
  static string arg(ll off, const Ty &t) {
    const string T = mem_ty(t);
    const string w = "arg(" + num(off / 4) + ")";
    switch (size_of(t)) {
      case 1: return T + "(bitfieldExtract(" + w + ", " + num(off % 4 * 8) + ", 8))";
      case 2: return T + "(bitfieldExtract(" + w + ", " + num(off % 4 * 8) + ", 16))";
      case 4: return bits(w, "uint", T);
      default: return bits("packUint2x32(uvec2(" + w + ", arg(" + num(off / 4 + 1) + ")))", "uint64_t", T);
    }
  }
};

// The helpers: members of the kernel's struct, in MSL. Nothing is contracted (the pragma of kHead), which the helpers of one
// rounding and the error-free sums rely on.
const std::vector<std::pair<string, string>> kHelpers = {
    {"umulhi", "uint umulhi(uint a, uint b) { return mulhi(a, b); }\n"},
    {"bfind_shiftamt", "uint bfind_shiftamt(uint a) { return a == 0u ? 0xffffffffu : uint(31 - findMSB(a)); }\n"},
    {"byte_perm", "uint byte_perm(uint a, uint b, uint s) {\n  uint r = 0u;\n  for (int i = 0; i < 4; i++) {\n"
                  "    uint k = (s >> (4 * i)) & 7u, w = k < 4u ? a : b;\n    r |= ((w >> ((k & 3u) * 8u)) & 255u) << (8 * i);\n  }\n  return r;\n}\n"},
    {"f2l", "long f2l(float x) { return !(x > -9223372036854775808.0f) ? long(0x8000000000000000ul) : x >= 9223372036854775808.0f ? long(0x7ffffffffffffffful) : long(x); }\n"},
    {"f2ul", "ulong f2ul(float x) { return isnan(x) ? 0x8000000000000000ul : x <= 0.0f ? 0ul : x >= 18446744073709551616.0f ? 0xfffffffffffffffful : ulong(x); }\n"},
    {"saturatef", "float saturatef(float x) { return min(max(x, 0.0f), 1.0f); }\n"},
    {"mask2", "uint mask2(bool2 b) { return (b.x ? 0xffffu : 0u) | (b.y ? 0xffff0000u : 0u); }\n"},
    // Each lane's value is read in turn. (Not the loop of pathb-vulkan-emit, in which the lanes that have their answer leave: Metal's
    // compiler does not keep those out of simd_broadcast_first, so every lane got the lanes equal to the first one's value.)
    {"match_any", "uint match_any(uint v) {\n  uint here = subgroupBallot(true).x;\n  uint r = 0u;\n  for (uint i = 0u; i < 32u; i++) {\n"
                  "    if ((here >> i & 1u) != 0u && simd_shuffle(v, ushort(i)) == v) r |= 1u << i;\n  }\n  return r;\n}\n"},
    {"dp4a", "int dp4a(int a, int b, int c) {\n  for (int i = 0; i < 4; i++) c += bitfieldExtract(a, 8 * i, 8) * bitfieldExtract(b, 8 * i, 8);\n  return c;\n}\n"},
    {"flog2", "float flog2(float x) { return x > 0.0f && x < 1.17549435e-38f ? log2(x * 18446744073709551616.0f) - 64.0f : log2(x); }\n"},
    {"f2h", "uint16_t f2h(float x) { return as_type<ushort>(half(x)); }\n"},
    {"ffma_rn", "float ffma_rn(float a, float b, float c) { return fma(a, b, c); }\n"},
    {"fadd_rn", "float fadd_rn(float a, float b) { return a + b; }\n"},
    {"fsub_rn", "float fsub_rn(float a, float b) { return a - b; }\n"},
    {"fmul_rn", "float fmul_rn(float a, float b) { return a * b; }\n"},
    {"hadd_rn", "half hadd_rn(half a, half b) { return a + b; }\n"},
    {"hsub_rn", "half hsub_rn(half a, half b) { return a - b; }\n"},
    {"hmul_rn", "half hmul_rn(half a, half b) { return a * b; }\n"},
    {"h2add_rn", "half2 h2add_rn(half2 a, half2 b) { return a + b; }\n"},
    {"h2sub_rn", "half2 h2sub_rn(half2 a, half2 b) { return a - b; }\n"},
    {"h2mul_rn", "half2 h2mul_rn(half2 a, half2 b) { return a * b; }\n"},
    // mma.sync m16n8k16 and k8, as tools/pathb-vulkan-emit has them: mma_lanes is a word of B from the lanes of columns 2t and
    // 2t + 1. The products of two halves are exact as floats.
    {"mma_lanes", "array<uint, 8> mma_lanes(uint b) {\n  uint t = 8u * (gl_SubgroupInvocationID & 3u);\n  array<uint, 8> r;\n"
                  "  for (uint s = 0u; s < 8u; s++) r[s] = subgroupShuffle(b, t + s);\n  return r;\n}\n"},
    {"mma8", "float dot2_add(half2 a, half2 b, float c) { return c + (float(a.x) * float(b.x) + float(a.y) * float(b.y)); }\n"
             "float4 mma8(uint2 a, array<uint, 8> b) {\n  uint l = gl_SubgroupInvocationID & ~3u;\n  float4 r = float4(0.0f);\n  for (uint s = 0u; s < 4u; s++) {\n"
             "    uint2 x = uint2(subgroupShuffle(a.x, l + s), subgroupShuffle(a.y, l + s));\n"
             "    half2 p = unpackFloat2x16(b[s]), q = unpackFloat2x16(b[4u + s]), u = unpackFloat2x16(x.x), v = unpackFloat2x16(x.y);\n"
             "    r = float4(dot2_add(u, p, r.x), dot2_add(u, q, r.y), dot2_add(v, p, r.z), dot2_add(v, q, r.w));\n  }\n  return r;\n}\n"},
    {"mma16", "float4 mma16(uint4 a, array<uint, 8> b, array<uint, 8> c) { return mma8(a.xy, b) + mma8(a.zw, c); }\n"},
    // a * b + c rounded down, in floats: the product and the sum as error-free pairs (there is no double)
    {"ffma_rm", "float ffma_rm(float a, float b, float c) {\n  float p = a * b, pe = fma(a, b, -p), s = p + c;\n"
                "  if (isnan(s) || isinf(s)) return isnan(s) || isinf(a) || isinf(b) || isinf(c) || s < 0.0f ? s : next_down(s);\n"
                "  float2 x = two_sum(p, c), y = two_sum(x.y, pe), z = two_sum(x.x, y.x);\n"
                "  float l = z.y != 0.0f ? z.y : y.y;\n  return l < 0.0f ? next_down(z.x) : z.x;\n}\n"},
    {"floor_fma_rm", "float floor_fma_rm(float a, float b, float c) {\n  float r = fma(a, b, c), f = floor(r);\n  if (f == r) f = floor(ffma_rm(a, b, c));\n  return f;\n}\n"},
    {"fdiv_core", "float fdiv_core(float a, float b) {\n  float y = 1.0f / b;\n  y = fma(fma(-b, y, 1.0f), y, y);\n  float q = a * y;\n"
                  "  q = fma(fma(-b, q, a), y, q);\n  return fma(fma(-b, q, a), y, q);\n}\n"},
    {"fdiv_rn", "float fdiv_rn(float a, float b) {\n  uint ea = (floatBitsToUint(a) >> 23) & 255u, eb = (floatBitsToUint(b) >> 23) & 255u;\n"
                "  if (ea - 40u < 180u && eb - 40u < 180u && ea + 100u - eb < 200u) return fdiv_core(a, b);\n"
                "  if (ea == 255u || eb == 255u || a == 0.0f || b == 0.0f) return a / b;\n"
                "  int i, j;\n  float x = frexp(a, i), y = frexp(b, j), q = fdiv_core(x, y);\n  return ldexp(q, i - j);\n}\n"},
    {"fsqrt_rn", "float fsqrt_rn(float x) {\n  if (!(x > 0.0f) || isinf(x)) return sqrt(x);\n  float k = 1.0f;\n"
                 "  if (x < 1e-30f) { x *= 18446744073709551616.0f; k = 2.3283064365386962890625e-10f; }\n"
                 "  float s = sqrt(x);\n  s = fma(fma(-s, s, x), 0.5f / s, s);\n  s = fma(fma(-s, s, x), 0.5f / s, s);\n  return s * k;\n}\n"},
    {"fsqrt_rp", "float fsqrt_rp(float x) { float s = fsqrt_rn(x); return fma(s, s, -x) < 0.0f ? -next_down(-s) : s; }\n"},
    {"fsqrt_rm", "float fsqrt_rm(float x) { float s = fsqrt_rn(x); return fma(s, s, -x) > 0.0f ? next_down(s) : s; }\n"},
    // the nearest sum f, and the sign of what it lacks: small - (f - big) is exact
    {"fadd_rm", "float fadd_rm(float a, float b) {\n  float f = a + b;\n  if (isnan(f) || isinf(f)) return isnan(f) || isinf(a) || isinf(b) || f < 0.0f ? f : next_down(f);\n"
                "  bool o = abs(a) >= abs(b);\n  float g = o ? a : b, s = o ? b : a, e = s - (f - g);\n  return e < 0.0f ? next_down(f) : f;\n}\n"},
    {"fsub_rm", "float fsub_rm(float a, float b) { return fadd_rm(a, -b); }\n"},
    {"fadd_rp", "float fadd_rp(float a, float b) { return -fadd_rm(-a, -b); }\n"},
    {"fsub_rp", "float fsub_rp(float a, float b) { return -fadd_rm(-a, b); }\n"}};

// The GLSL that the lowering writes, in MSL.
const char *kHead = R"(#include <metal_stdlib>
using namespace metal;
#pragma METAL fp contract(off)
typedef half float16_t;
typedef uint2 uvec2;
typedef uint4 uvec4;
typedef float4 vec4;
template <class T, class F> inline T nfc_bits(F v) { return as_type<T>(v); }
inline int floatBitsToInt(float x) { return as_type<int>(x); }
inline uint floatBitsToUint(float x) { return as_type<uint>(x); }
inline float intBitsToFloat(int x) { return as_type<float>(x); }
inline float uintBitsToFloat(uint x) { return as_type<float>(x); }
inline ulong packUint2x32(uint2 v) { return as_type<ulong>(v); }
inline uint2 unpackUint2x32(ulong v) { return as_type<uint2>(v); }
inline half2 unpackFloat2x16(uint v) { return as_type<half2>(v); }
inline uint packFloat2x16(half2 v) { return as_type<uint>(v); }
inline half uint16BitsToFloat16(ushort v) { return as_type<half>(v); }
inline ushort float16BitsToUint16(half v) { return as_type<ushort>(v); }
inline uint bitfieldExtract(uint v, int o, int n) { return extract_bits(v, uint(o), uint(n)); }
inline int bitfieldExtract(int v, int o, int n) { return extract_bits(v, uint(o), uint(n)); }
inline uint bitfieldInsert(uint v, uint i, int o, int n) { return insert_bits(v, i, uint(o), uint(n)); }
inline int bitCount(uint v) { return int(popcount(v)); }
inline uint bitfieldReverse(uint v) { return reverse_bits(v); }
inline int findMSB(uint v) { return 31 - int(clz(v)); }
template <class T> inline T inversesqrt(T v) { return rsqrt(v); }
template <class T> inline T roundEven(T v) { return rint(v); }
template <class T> inline bool2 lessThan(T a, T b) { return a < b; }
template <class T> inline bool2 greaterThan(T a, T b) { return a > b; }
template <class T> inline bool2 lessThanEqual(T a, T b) { return a <= b; }
template <class T> inline bool2 greaterThanEqual(T a, T b) { return a >= b; }
template <class T> inline bool2 equal(T a, T b) { return a == b; }
inline long sext(int x) { return x; }
inline long sext(long x) { return x; }
inline long sext(ulong x) { return long(x); }
inline float next_down(float x) { int i = as_type<int>(x); return x == 0.0f ? as_type<float>(0x80000001u) : as_type<float>(i > 0 ? i - 1 : i + 1); }
inline float2 two_sum(float a, float b) { float s = a + b, v = s - a; return float2(s, (a - (s - v)) + (b - v)); }
inline uint2 subgroupBallot(bool p) { return uint2(uint(ulong(static_cast<simd_vote::vote_t>(simd_ballot(p)))), 0u); }
#define subgroupAny simd_any
#define subgroupAll simd_all
#define subgroupAdd simd_sum
#define subgroupMax simd_max
#define subgroupMin simd_min
#define subgroupAnd simd_and
#define subgroupOr simd_or
#define subgroupXor simd_xor
#define subgroupBarrier() simdgroup_barrier(mem_flags::mem_threadgroup | mem_flags::mem_device)
#define NFC_ATOMICS(S, T) \
  inline T atomicAdd(S T &p, T v) { return atomic_fetch_add_explicit((S atomic<T> *)&p, v, memory_order_relaxed); } \
  inline T atomicMax(S T &p, T v) { return atomic_fetch_max_explicit((S atomic<T> *)&p, v, memory_order_relaxed); } \
  inline T atomicMin(S T &p, T v) { return atomic_fetch_min_explicit((S atomic<T> *)&p, v, memory_order_relaxed); } \
  inline T atomicAnd(S T &p, T v) { return atomic_fetch_and_explicit((S atomic<T> *)&p, v, memory_order_relaxed); } \
  inline T atomicOr(S T &p, T v) { return atomic_fetch_or_explicit((S atomic<T> *)&p, v, memory_order_relaxed); } \
  inline T atomicXor(S T &p, T v) { return atomic_fetch_xor_explicit((S atomic<T> *)&p, v, memory_order_relaxed); } \
  inline T atomicExchange(S T &p, T v) { return atomic_exchange_explicit((S atomic<T> *)&p, v, memory_order_relaxed); } \
  inline T atomicCompSwap(S T &p, T c, T v) { \
    T o = c; \
    while (!atomic_compare_exchange_weak_explicit((S atomic<T> *)&p, &o, v, memory_order_relaxed, memory_order_relaxed) && o == c) {} \
    return o; \
  }
NFC_ATOMICS(device, uint)
NFC_ATOMICS(device, int)
NFC_ATOMICS(threadgroup, uint)
NFC_ATOMICS(threadgroup, int)
inline float atomicAdd(device float &p, float v) { return atomic_fetch_add_explicit((device atomic<float> *)&p, v, memory_order_relaxed); }
inline float atomicExchange(device float &p, float v) { return atomic_exchange_explicit((device atomic<float> *)&p, v, memory_order_relaxed); }
inline float atomicExchange(threadgroup float &p, float v) { return as_type<float>(atomicExchange((threadgroup uint &)p, as_type<uint>(v))); }
// shared memory has no atomic add of floats: a loop of compare and swap
inline float atomicAdd(threadgroup float &p, float v) {
  threadgroup atomic_uint *a = (threadgroup atomic_uint *)&p;
  uint o = atomic_load_explicit(a, memory_order_relaxed);
  while (!atomic_compare_exchange_weak_explicit(a, &o, as_type<uint>(as_type<float>(o) + v), memory_order_relaxed, memory_order_relaxed)) {}
  return as_type<float>(o);
}
#define atomicLoad(p, a, b, c) nfc_load(p)
#define atomicStore(p, v, a, b, c) nfc_store(p, v)
inline uint nfc_load(device uint &p) { return atomic_load_explicit((device atomic_uint *)&p, memory_order_relaxed); }
inline uint nfc_load(threadgroup uint &p) { return atomic_load_explicit((threadgroup atomic_uint *)&p, memory_order_relaxed); }
inline void nfc_store(device uint &p, uint v) { atomic_store_explicit((device atomic_uint *)&p, v, memory_order_relaxed); }
constant uint BX [[function_constant(1)]];
constant uint BY [[function_constant(2)]];
constant uint BZ [[function_constant(4)]];
struct PC { ulong globals; ulong args; packed_uint3 grid; uint a[ARG_WORDS]; };
#define NULL_OFF int(0x80000000u)
)";

// the struct's own members: what a shader has as built-in variables
const char *kMembers = R"(  constant PC &pc;
  threadgroup uchar *shm;
  uint gl_LocalInvocationIndex;
  uint3 gl_WorkGroupID;
  uint gl_SubgroupInvocationID;
  uint tid_x() { return BY * BZ == 1u ? gl_LocalInvocationIndex : gl_LocalInvocationIndex % BX; }
  uint tid_y() { return BY == 1u ? 0u : BZ == 1u ? gl_LocalInvocationIndex / BX : gl_LocalInvocationIndex / BX % BY; }
  uint tid_z() { return BZ == 1u ? 0u : gl_LocalInvocationIndex / (BX * BY); }
  template <class T> T subgroupShuffle(T v, uint i) { return simd_shuffle(v, ushort(i & 31u)); }
  template <class T> T subgroupBroadcast(T v, uint i) { return simd_shuffle(v, ushort(i & 31u)); }
  template <class T> T subgroupShuffleXor(T v, uint i) { return simd_shuffle(v, ushort((gl_SubgroupInvocationID ^ i) & 31u)); }
  template <class T> T subgroupShuffleXorSame(T v, uint i) { return simd_shuffle_xor(v, ushort(i)); }
  template <class T> T subgroupShuffleDown(T v, uint i) { return simd_shuffle(v, ushort((gl_SubgroupInvocationID + i) & 31u)); }
  template <class T> T subgroupShuffleUp(T v, uint i) { return simd_shuffle(v, ushort((gl_SubgroupInvocationID - i) & 31u)); }
)";

struct Input {
  string src;
  std::vector<string> kernels;
  std::set<string> vars;
  string dir;
};

// The bytes of an initializer: scalars and runs of zeros. nullopt for another form.
std::optional<std::vector<uint8_t>> init_bytes(const Node *init, ll size) {
  std::vector<uint8_t> b(static_cast<size_t>(std::max(0LL, size)), 0);
  if (!init) return b;
  for (size_t i = 1; i < init->items.size(); i++) {
    const Node &f = init->items[i];
    if (head_of(f) == "zero") continue;
    if (head_of(f) != "scalar") return std::nullopt;
    const ll off = int_of(at(f, 1));
    const Ty t = parse_type(&at(f, 2));
    const Node &c = at(f, 3);
    if (head_of(c) == "null") continue;
    if (head_of(c) != "const" || is_ptr(t) || off < 0 || off + size_of(t) > size) return std::nullopt;
    uint64_t v = 0;
    if (is_float(t) && t.size == 4) { const float x = to_float(at(c, 2).text); std::memcpy(&v, &x, 4); }
    else if (is_float(t)) { const double d = std::strtod(at(c, 2).text.c_str(), nullptr); std::memcpy(&v, &d, 8); }
    else if (t.is_bool) v = truth(at(c, 2));
    else v = static_cast<uint64_t>(as_int(&at(c, 2)));
    for (int k = 0; k < size_of(t); k++) b[static_cast<size_t>(off + k)] = static_cast<uint8_t>(v >> (8 * k));
  }
  return b;
}

int run(const Input &in) {
  Module m;
  const std::vector<Node> forms = parse_forms_chunked(in.src);
  std::map<string, const Node *> by_name;
  std::vector<string> order;
  std::map<string, std::set<string>> refs;
  for (const Node &f : forms) {
    const string &h = head_of(f);
    if (h == "abi-type") m.abi[at(f, 1).text] = Agg{int_of(at(f, 2)), int_of(at(f, 3))};
    if (h == "function") {
      by_name[at(f, 1).text] = &f;
      order.push_back(at(f, 1).text);
      std::function<void(const Node &)> walk = [&](const Node &x) {
        if (is_sym(x, '&') || is_sym(x, '@')) refs[at(f, 1).text].insert(x.text);
        for (const Node &c : x.items) walk(c);
      };
      walk(f);
    }
  }
  // the kernels by their names in the IR: the name itself, or _Z<length><name>
  std::vector<string> roots;
  for (const string &k : in.kernels) {
    std::vector<string> hits;
    for (const string &n : order)
      if (k[0] == '=' ? n == k.substr(1) : n == k || n.rfind("_Z" + num(static_cast<ll>(k.size())) + k, 0) == 0) hits.push_back(n);
    if (hits.size() != 1) throw BadIR(num(static_cast<ll>(hits.size())) + " functions named " + k + " in the IR");
    roots.push_back(hits[0]);
  }
  std::set<string> live;
  std::vector<string> todo = roots;
  while (!todo.empty()) {
    const string n = todo.back();
    todo.pop_back();
    if (!live.insert(n).second) continue;
    for (const string &c : refs[n]) todo.push_back(c);
  }
  // The data the kernels reach, classified as pathb-ptx-emit does: a zero-initialized static that is not constant is __shared__,
  // an initialized static is a constant table, a variable of the host (--var) and any other object is in global memory.
  for (const Node &f : forms) {
    if (head_of(f) != "global" || (!live.count(at(f, 1).text) && !in.vars.count(at(f, 1).text))) continue;
    const string &name = at(f, 1).text;
    Data d;
    d.size = int_of(at(f, 3));
    d.align = std::max(1LL, int_of(at(f, 4)));
    string link;
    const Node *init = nullptr;
    for (size_t i = 5; i < f.items.size(); i++) {
      const string &h = head_of(f.items[i]);
      if (link.empty() && (h == "static" || h == "weak" || h == "extern")) link = h;
      if (h == "init") init = &f.items[i];
    }
    if (link == "extern") throw Refused("global " + name + " is extern");
    auto b = init_bytes(init, d.size);
    if (!b) throw Refused("the initializer of global " + name);
    const bool zero = std::all_of(b->begin(), b->end(), [](uint8_t c) { return c == 0; });
    const bool cst = head_of(at(f, 2)) == "const";
    if (!in.vars.count(name)) {
      if (zero && !cst && (link == "static" || (link == "weak" && name.rfind("_ZZ", 0) == 0))) d.sp = Shared;
      else if (cst || (link == "static" && !zero)) d.sp = Const;
    }
    if (d.sp != Shared) {
      auto &to = d.sp == Const ? m.consts : m.globals;
      const ll al = std::max(4LL, d.align);
      to.resize((to.size() + static_cast<size_t>(al) - 1) / static_cast<size_t>(al) * static_cast<size_t>(al));
      d.off = static_cast<ll>(to.size());
      to.insert(to.end(), b->begin(), b->end());
      if (d.sp == Global) m.vars.push_back(name);
    }
    m.data[name] = d;
  }
  for (const string &n : order) {
    if (!live.count(n)) continue;
    auto f = std::make_unique<Fn>(m, *by_name[n]);
    f->kernel = std::find(roots.begin(), roots.end(), n) != roots.end();
    m.fns[n] = std::move(f);
  }
  for (auto &f : m.fns) f.second->read();
  do {
    m.changed = false;
    for (auto &f : m.fns)
      for (const Node *s : f.second->body) f.second->spaces(*s);
  } while (m.changed);

  std::ofstream man(in.dir + "/manifest.txt");
  size_t index = 0;
  for (const string &k : roots) {
    Shader sh;
    std::vector<string> post;   // the functions, each after the ones it calls
    std::set<string> seen, on;
    std::function<void(const string &)> visit = [&](const string &n) {
      if (!m.fns.count(n)) return;
      if (on.count(n)) throw Refused("recursion through " + n);
      if (!seen.insert(n).second) return;
      on.insert(n);
      for (const string &c : m.fns.at(n)->callees) visit(c);
      on.erase(n);
      post.push_back(n);
    };
    visit(k);
    string body;
    for (const string &n : post) body += m.fns.at(n)->compile(sh);
    const Fn &f = *m.fns.at(k);
    const ll args = f.args_size();
    const bool inline_args = f.args_inline();
    for (const char *h : {"fsqrt_rp", "fsqrt_rm"}) if (sh.helpers.count(h)) sh.helpers.insert({"fsqrt_rn", "round_down"});
    if (sh.helpers.count("fdiv_rn")) sh.helpers.insert("fdiv_core");
    if (sh.helpers.count("fdiv_rn") || sh.helpers.count("fsqrt_rn")) sh.helpers.insert("ffma_rn");
    if (sh.helpers.count("floor_fma_rm")) sh.helpers.insert({"ffma_rn", "ffma_rm"});
    if (sh.helpers.count("mma16")) sh.helpers.insert("mma8");
    for (const char *h : {"fsub_rm", "fadd_rp", "fsub_rp"}) if (sh.helpers.count(h)) sh.helpers.insert("fadd_rm");
    for (const char *h : {"ffma_rm", "fadd_rm", "fsub_rm", "fadd_rp", "fsub_rp"}) if (sh.helpers.count(h)) sh.helpers.insert("round_down");
    if (sh.any) { sh.priv = sh.consts = true; }
    const string file = "k" + num(static_cast<ll>(index++)) + ".metal";
    std::ofstream o(in.dir + "/" + file);
    string head = kHead;
    head.replace(head.find("ARG_WORDS"), 9, num(inline_args ? std::max(1LL, (args + 3) / 4) : 1));
    o << head;
    const ll dyn = (sh.shared_size + 15) / 16 * 16;
    if (sh.dyn) o << "#define DYN_BASE " << dyn << "\n";
    if (sh.consts) {
      std::vector<uint8_t> c = m.consts;
      c.resize(std::max<size_t>(4, (c.size() + 3) / 4 * 4));
      o << "constant uint ctab[" << c.size() / 4 << "] = {";
      for (size_t i = 0; i < c.size(); i += 4) {
        uint32_t w;
        std::memcpy(&w, &c[i], 4);
        o << (i ? ", " : "") << w << "u";
      }
      o << "};\n";
    }
    o << "struct Kernel {\n" << kMembers;
    if (sh.priv) o << "  uint priv[" << std::max(1LL, (sh.priv_size + 3) / 4) << "];\n";
    o << "  uint arg(int i) { return " << (inline_args ? "pc.a[i]" : "(*reinterpret_cast<device uint *>(pc.args + ulong(i * 4)))") << "; }\n";
    o << "  ulong tagged(int o, uint space) { return o == NULL_OFF ? 0ul : (ulong(3u + space) << 60) | ulong(uint(o)); }\n";
    for (const auto &h : kHelpers) if (sh.helpers.count(h.first)) o << h.second;
    o << body << "};\n";
    o << "kernel void nfc_main(constant PC &pc [[buffer(0)]], threadgroup uchar *shm [[threadgroup(0)]],\n"
         "                     uint lid [[thread_index_in_threadgroup]], uint3 wg [[threadgroup_position_in_grid]],\n"
         "                     uint sid [[thread_index_in_simdgroup]]) {\n"
         "  Kernel k{pc, shm, lid, wg, sid};\n  k.f_" << Fn::clean(k) << "();\n}\n";
    // kernel NAME FILE ARGUMENT-BYTES SHARED-BYTES (before the dynamic part) FLAGS OFFSET:SIZE...
    man << "kernel " << k << " " << file << " " << args << " " << (sh.dyn ? dyn : sh.shared_size) << " " << (sh.warp ? 1 : 0) + (sh.dyn ? 2 : 0) + (inline_args ? 0 : 4);
    for (const Param &p : f.params) man << " " << p.off << ":" << p.size;
    man << "\n";
  }
  for (const string &v : m.vars) man << "var " << v << " " << m.data[v].off << " " << m.data[v].size << "\n";
  man << "globals " << m.globals.size() << " ";
  for (uint8_t c : m.globals) { char s[4]; std::snprintf(s, sizeof s, "%02x", c); man << s; }
  man << "\n";
  return 0;
}

// The image: "NFCXXMT1", the length of the text as 8 bytes, the text (the manifest, its FILE an "OFFSET:SIZE" of the
// source after the text), and the sources.
int pack(const string &image, const string &dir) {
  std::ifstream man(dir + "/manifest.txt");
  if (!man) { std::cerr << "pathb-metal-emit: cannot read " << dir << "/manifest.txt\n"; return 1; }
  string text, code;
  for (string l; std::getline(man, l);) {
    if (l.compare(0, 7, "kernel ") == 0) {
      const size_t a = l.find(' ', 7) + 1, b = l.find(' ', a);
      const string file = l.substr(a, b - a);
      std::ifstream f(dir + "/" + file, std::ios::binary);
      std::ostringstream ss;
      ss << f.rdbuf();
      const string c = ss.str();
      if (!f || c.empty()) { std::cerr << "pathb-metal-emit: cannot read " << dir << "/" << file << "\n"; return 1; }
      l.replace(a, b - a, std::to_string(code.size()) + ":" + std::to_string(c.size()));
      code += c;
    }
    text += l + "\n";
  }
  text.resize((text.size() + 7) / 8 * 8, '\n');
  const uint64_t n = text.size();
  std::ofstream o(image, std::ios::binary);
  o << "NFCXXMT1";
  o.write(reinterpret_cast<const char *>(&n), 8);
  o << text << code;
  o.close();
  return o ? 0 : 1;
}

}  // namespace

int main(int argc, char **argv) {
  Input in;
  string path, image;
  for (int i = 1; i < argc; i++) {
    const string a = argv[i];
    if (a.rfind("--kernel-ir=", 0) == 0) in.kernels.push_back("=" + a.substr(12));
    else if (a.rfind("--kernel=", 0) == 0) in.kernels.push_back(a.substr(9));
    else if (a.rfind("--kernels=", 0) == 0) { std::ifstream f(a.substr(10)); for (string l; std::getline(f, l);) if (!l.empty()) in.kernels.push_back(l); }
    else if (a == "--fast-math") g_fast_math = true;
    else if (a == "--fmad=off") g_fmad = false;
    else if (a.rfind("--var=", 0) == 0) in.vars.insert(a.substr(6));
    else if (a.rfind("--out=", 0) == 0) in.dir = a.substr(6);
    else if (a.rfind("--image=", 0) == 0) image = a.substr(8);
    else path = a;
  }
  if (in.dir.empty() && !image.empty()) in.dir = image + ".d";
  if (!in.dir.empty()) mkdir(in.dir.c_str(), 0777);
  if (path.empty() || in.dir.empty() || in.kernels.empty()) {
    std::cerr << "usage: pathb-metal-emit [--fast-math] [--fmad=off] --kernel=NAME... [--var=NAME]... --image=IMAGE FILE.ir\n";
    return 1;
  }
  std::ifstream f(path, std::ios::binary);
  if (!f) { std::cerr << "pathb-metal-emit: cannot read " << path << "\n"; return 1; }
  std::ostringstream ss;
  ss << f.rdbuf();
  in.src = ss.str();
  try {
    const int st = run(in);
    return st == 0 && !image.empty() ? pack(image, in.dir) : st;
  } catch (const Refused &e) {
    std::cerr << "refused: " << e.text << "\n";
    return 3;
  } catch (const BadIR &e) {
    std::cerr << "error: " << e.text << "\n";
    return 1;
  }
}
