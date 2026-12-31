// pathb-c-emit: Path B IR (docs/notes/pathb-stage2.md) of a CUDA device unit to C, for processors that are not GPUs: the host itself
// (NFCXX_CUDA_TARGET=cpu) and Hexagon DSPs (NFCXX_CUDA_TARGET=hexagon). The counterpart of tools/pathb-ptx-emit, pathb-amdgpu-emit and
// pathb-vulkan-emit. docs/notes/cuda-cpu.md.
//
//   pathb-c-emit [--header=nfcxx_kernel.h] [--kernel=NAME]... [--var=NAME]... --out=FILE.c FILE.ir
//   pathb-c-emit --pack=IMAGE --arch=NAME FILE.so      # the image of the shared object that FILE.c and kernel_rt.c were compiled to
//
// --header names the header, whose functions are then the device functions the emitter knows: another one is refused here.
// --parts writes each kernel to a file of its own (FILE.c.K.c, listed in FILE.c.parts, their objects in FILE.c.objs), so that
// they compile at the same time; FILE.c has the module's table and its variables.
// --kernel-ir=NAME names a kernel by its name in the IR; --kernels=FILE has one name a line.
// --half-bits: an operation on halves takes and gives their bits only (the floats of a half are not kept beside it).
//
// Exit status: 0 emitted, 1 malformed IR, 3 refused (a construct the emitter does not lower; the message names it).
//
// The lowering:
// - A function of the IR is a C function with the thread (nfc_thr *T, lib/cuda/cpu/nfcxx_kernel.h) as its first parameter. A kernel
//   takes only the thread, and reads its arguments from T->args at the offsets of the module's table.
// - A register is a variable and a slot is an array of bytes; the C compiler makes registers of both. A pointer is a C pointer.
//   In memory it has 8 bytes, as the host's structures have it, on a 32-bit target too.
// - Control flow is the IR's: loops, switches and gotos.
// - A device function (__nfcxx_NAME) is nfc_NAME of the header. A barrier, a shuffle, a vote or a tensor-core product gives the
//   thread's words to the scheduler (lib/cuda/cpu/kernel_rt.c), which runs the other threads until they are there too.
// - The checks of the IR (bounds, null pointers) emit nothing, as nvcc has none. A division by zero and a shift by the width or
//   more give a value and go on, as a GPU does.
#include <algorithm>
#include <cmath>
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
const Ty kU16{"int", 2, false, false}, kU64{"int", 8, false, false}, kBool{"int", 1, false, true};
bool is_ptr(const Ty &t) { return t.kind == "ptr"; }
bool is_float(const Ty &t) { return t.kind == "float"; }
int size_of(const Ty &t) { return is_ptr(t) ? 8 : t.is_bool ? 1 : t.size; }

string cty(const Ty &t) {
  if (is_ptr(t)) return "u8 *";
  if (t.is_bool) return "bool";
  if (is_float(t)) {
    if (t.size != 4 && t.size != 8) throw Refused("a float of " + num(t.size) + " bytes");
    return t.size == 4 ? "f32" : "f64";
  }
  if (t.kind != "int") throw Refused("a value of type " + t.kind);
  return string(t.is_signed ? "i" : "u") + num(t.size * 8);
}
string mem_ty(const Ty &t) { return t.is_bool ? "u8" : cty(t); }
Ty sign(const Ty &t, bool s) { return Ty{"int", t.size, s, false}; }

bool truth(const Node &x) { return x.text == "true" || (x.text != "false" && as_int(&x) != 0); }
string int_text(const Ty &t, i128 v) {
  char s[64];
  if (t.size == 8) {
    std::snprintf(s, sizeof s, "%s0x%llxull%s", t.is_signed ? "(i64)" : "", static_cast<unsigned long long>(static_cast<uint64_t>(v)), "");
    return t.is_signed ? "(" + string(s) + ")" : s;
  }
  const ll n = norm_int(static_cast<ll>(v), t);
  if (t.size < 4) return "(" + cty(t) + ")" + (n < 0 ? "(" + num(n) + ")" : num(n));
  if (!t.is_signed) return num(static_cast<ll>(static_cast<uint32_t>(n))) + "u";
  if (n == -2147483648LL) return "(-2147483647 - 1)";
  return n < 0 ? "(" + num(n) + ")" : num(n);
}
string float_text(const string &text, const Ty &t) {
  char *end = nullptr;
  const double d = std::strtod(text.c_str(), &end);
  if (end == text.c_str() || *end) throw Refused("float constant " + text);
  char s[64];
  if (t.size == 8) {
    uint64_t b;
    std::memcpy(&b, &d, 8);
    if (std::isfinite(d)) std::snprintf(s, sizeof s, "(%a)", d);
    else std::snprintf(s, sizeof s, "nfc_f64_of(0x%llxull)", static_cast<unsigned long long>(b));
    return s;
  }
  const float f = static_cast<float>(d);
  uint32_t u;
  std::memcpy(&u, &f, 4);
  if (std::isfinite(f)) std::snprintf(s, sizeof s, "(%af)", static_cast<double>(f));
  else std::snprintf(s, sizeof s, "nfc_f32_of(0x%xu)", u);
  return s;
}

struct Agg { ll size = 0, align = 1; };
enum Space { Global, Shared, Const };
string c_string(const string &s);
const ll kVlaBytes = 32768;   // of a function's variable-length arrays
struct Data { Space sp = Global; ll off = 0, size = 0, align = 1; string var; };
// half: 0, or the number of halves the value has (1 or 2) when it has their floats beside it (var_l, var_h)
struct Slot { ll size = 0, align = 1; string var; ll cell = 0; std::vector<char> own, half; };   // cell: the bytes of one; own, half: of each cell
struct Reg { Ty ty; string var; int half = 0; };
struct Param { string reg; Ty ty; ll off = 0, size = 0, align = 1; bool byval = false, sret = false; };
struct Val {
  string e;
  Ty ty;
  string fl, fh;
  Val() = default;
  Val(string e_, Ty t_, string l = "", string h = "") : e(std::move(e_)), ty(std::move(t_)), fl(std::move(l)), fh(std::move(h)) {}
};   // fl, fh: the floats of its halves, when it has them

struct Fn;
struct Module {
  std::map<string, Agg> abi;
  std::map<string, Data> data;
  std::map<string, std::unique_ptr<Fn>> fns;
  std::vector<uint8_t> globals;
  std::vector<string> vars;
  ll shared_size = 0;
  bool dyn = false;
  bool half_floats = true;  // halves keep their floats beside their bits (--half-bits: not)
  bool split = false;       // a file for each kernel: the kernels and the variables are symbols of the module then
  string gname = "nfc_globals";   // the C name of the variables in global memory
  std::set<string> known;   // the nfc_ functions of the header ("" when it was not read)
  std::map<string, string> strings;   // the text of the string constants (a printf's format)
  // a constant table that holds addresses (a virtual table, an array of pointers to functions): the functions that a call
  // through it may reach, also through the tables it names
  std::map<string, std::set<string>> table_fns;
};

struct Fn {
  Module &m;
  const Node &form;
  string name, cname;
  std::set<string> tables;   // the tables with addresses that it names
  bool kernel = false;
  std::vector<Param> params;
  std::optional<Ty> ret;
  std::vector<const Node *> body;
  std::map<string, Slot> slots;
  std::vector<string> slot_order;
  std::map<string, Reg> regs;
  std::vector<string> reg_order;
  std::set<string> callees;
  bool sync = false;   // waits for other threads (itself; the module adds its callees')
  ll frame = 0;

  std::ostringstream out;
  std::vector<string> decls;
  std::map<string, int> labels;
  std::vector<int> loops;
  int nid = 0, indent = 1;

  Fn(Module &mm, const Node &f) : m(mm), form(f) {}

  static string clean(const string &s) {
    string r;
    for (char c : s) r += isalnum(static_cast<unsigned char>(c)) ? c : '_';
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
            q.reg = at(p, 1).text;
            q.size = q.align = 8;
          } else if (head_of(p) == "param") {
            q.reg = at(p, 1).text;
            if (head_of(at(p, 3)) == "byval") {
              const Node &b = at(p, 3);
              Agg a;
              if (b.items.size() >= 4) { a.size = int_of(b.items[2]); a.align = int_of(b.items[3]); }
              else a = agg(at(b, 1));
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
        add_slot(at(f, 1).text, s);
      } else if (h == "static" || h == "weak" || h == "always-inline" || h == "loc" || h == "section" || h == "noinline") {
      } else {
        body.push_back(&f);
      }
    }
    for (const Param &p : params) {
      new_reg(p.reg, p.ty);
      if (p.byval) {
        Slot s;
        s.size = std::max(1LL, p.size);
        s.align = p.align;
        add_slot("byval." + p.reg, s);
      }
    }
    for (const Node *s : body) scan(*s);
    if (m.half_floats) halves();
    frame = 64 + 8 * static_cast<ll>(regs.size());
    for (const auto &s : slots) frame += (s.second.size + 15) / 16 * 16;
    if (callees.count("__vla_alloc") || callees.count("__nfcxx_alloca")) frame += kVlaBytes;
    if (callees.count("printf")) frame += 16384;   // (the C library's formatting, on the thread's stack)
  }
  void add_slot(const string &n, Slot s) {
    s.var = "s" + num(static_cast<ll>(slot_order.size()));
    slots[n] = s;
    slot_order.push_back(n);
  }
  ll args_size() const { return params.empty() ? 0 : params.back().off + params.back().size; }
  Reg &new_reg(const string &n, const Ty &t) {
    auto it = regs.find(n);
    if (it != regs.end()) return it->second;
    Reg r;
    r.ty = t;
    r.var = "r" + clean(n.substr(1));
    reg_order.push_back(n);
    return regs[n] = r;
  }
  static bool waits(const string &n) {
    static const char *const w[] = {"__nfcxx_syncthreads", "__nfcxx_syncwarp", "__nfcxx_shfl_", "__nfcxx_ballot_sync", "__nfcxx_any_sync",
                                    "__nfcxx_all_sync", "__nfcxx_reduce_", "__nfcxx_match_any_sync"};
    for (const char *p : w) if (n.compare(0, std::strlen(p), p) == 0) return true;
    return false;
  }
  void scan(const Node &x) {
    if (x.kind != Node::List) return;
    const string &h = head_of(x);
    if (h == "let") {
      new_reg(at(x, 1).text, parse_type(&at(x, 2)));
    } else if (h == "set") {
      if (!regs.count(at(x, 1).text)) throw BadIR("set of " + at(x, 1).text + " before its let");
    } else if (h == "call" && is_sym(at(x, 2), '&')) {
      callees.insert(at(x, 2).text);
      if (waits(at(x, 2).text)) sync = true;
    } else if (h == "ptx-asm") {
      const string &t = at(x, 1).text;
      if (t.find("mma.sync") != string::npos || t.find("vote.sync") != string::npos) sync = true;
    }
    for (const Node &c : x.items) {
      if (is_sym(c, '&')) callees.insert(c.text);   // also a function whose address is taken: a call through it may reach it
      if (is_sym(c, '@')) {
        if (auto t = m.table_fns.find(c.text); t != m.table_fns.end()) { callees.insert(t->second.begin(), t->second.end()); tables.insert(c.text); }
      }
      scan(c);
    }
  }

  // ---------------------------------------------------------------- halves
  // A half is its bits in the IR, and an operation on halves is float -> half -> float between two of them. So a value that an
  // operation on halves made keeps the floats of its halves beside its bits (they are the bits' value exactly, a NaN too), the
  // next operation takes the floats, and the bits are made of the floats where something reads them; the C compiler drops what
  // nothing reads. The values go through slots, so a cell of a slot (4 bytes; 2 in a slot of 2) keeps the floats too when it is
  // the function's own: every use of the slot's address is a load or a store of a whole cell as an integer, a copy or a
  // zero-fill of whole cells, or an output of inline PTX, each at a constant offset. Another use takes the cells it may touch
  // out (all of them when the address goes somewhere else).
  std::map<string, std::pair<string, ll>> alias;   // a register that is an address in a slot and nothing else: the slot, the offset
  struct Cell { Slot *s = nullptr; ll i = 0; };
  static const std::map<string, std::pair<const char *, int>> &half_arith() {   // the operations that round: their float form, operands
    static const std::map<string, std::pair<const char *, int>> t = {
        {"hadd", {"nfc_hadd_f", 2}}, {"hsub", {"nfc_hsub_f", 2}}, {"hmul", {"nfc_hmul_f", 2}}, {"hmul_rn", {"nfc_hmul_f", 2}}, {"hfma_rn", {"nfc_hfma_f", 3}},
        {"h2add", {"nfc_hadd_f", 2}}, {"h2sub", {"nfc_hsub_f", 2}}, {"h2mul", {"nfc_hmul_f", 2}}, {"h2fma_rn", {"nfc_hfma_f", 3}}};
    return t;
  }
  static int half_result(const string &b) {   // the halves of what device function b gives, when it gives them with their floats
    if (half_arith().count(b)) return b[1] == '2' ? 2 : 1;
    if (b == "h2max" || b == "h2min" || b == "h2neg" || b == "h2abs" || b == "h2pack" || b == "f22h2_rn") return 2;
    if (b == "hmax" || b == "hmin" || b == "h2lane0" || b == "h2lane1" || b == "f2h_rn") return 1;
    return 0;
  }
  bool addr_of(const Node &x, string *slot, ll *off) const {   // x as an address in a slot
    if (is_sym(x, '$')) { *slot = x.text; *off = 0; return slots.count(x.text) != 0; }
    if (is_reg(x)) {
      auto it = alias.find(x.text);
      if (it == alias.end()) return false;
      *slot = it->second.first;
      *off = it->second.second;
      return true;
    }
    const string &h = head_of(x);
    i128 k;
    if (h == "offset" && literal_int(&at(x, 2), &k) && addr_of(at(x, 1), slot, off)) { *off += static_cast<ll>(k); return true; }
    if (h == "index" && !is_reg(at(x, 3)) && literal_int(&at(x, 2), &k) && addr_of(at(x, 1), slot, off)) { *off += static_cast<ll>(k) * int_of(at(x, 3)); return true; }
    if (h == "bitcast" && is_ptr(parse_type(&at(x, 1)))) return addr_of(at(x, 2), slot, off);
    return false;
  }
  static bool half_int(const Ty &t, ll size) { return t.kind == "int" && !t.is_bool && t.size == size && (size == 2 || size == 4); }
  void halves() {
    std::map<string, int> defs;
    std::function<void(const Node &)> count = [&](const Node &x) {
      if (x.kind != Node::List) return;
      const string &h = head_of(x);
      if (h == "let" || h == "set") defs[at(x, 1).text]++;
      for (const Node &c : x.items) count(c);
    };
    for (const Node *s : body) count(*s);
    for (const Param &p : params) defs[p.reg]++;
    for (bool more = true; more;) {
      more = false;
      std::function<void(const Node &)> find = [&](const Node &x) {
        if (x.kind != Node::List) return;
        if (head_of(x) == "let" && defs[at(x, 1).text] == 1 && !alias.count(at(x, 1).text) && is_ptr(parse_type(&at(x, 2)))) {
          string sl;
          ll off;
          if (addr_of(at(x, 3), &sl, &off)) { alias[at(x, 1).text] = {sl, off}; more = true; }
        }
        for (const Node &c : x.items) find(c);
      };
      for (const Node *s : body) find(*s);
    }
    for (auto &s : slots) {
      Slot &sl = s.second;
      sl.cell = sl.size == 2 ? 2 : sl.size >= 4 && sl.size % 4 == 0 && sl.size <= 4096 ? 4 : 0;
      if (s.first.compare(0, 6, "byval.") == 0) sl.cell = 0;
      if (sl.cell) { sl.own.assign(static_cast<size_t>(sl.size / sl.cell), 1); sl.half.assign(sl.own.size(), 0); }
    }
    // the cells of bytes [off, off + n) of a slot are not the function's own (n < 0: all of them)
    auto kill = [&](const string &name, ll off, ll n) {
      Slot &sl = slots.at(name);
      for (size_t i = 0; i < sl.own.size(); i++) {
        const ll lo = static_cast<ll>(i) * sl.cell;
        if (n < 0 || off < 0 || (lo < off + n && off < lo + sl.cell)) sl.own[i] = 0;
      }
    };
    auto lose = [&](const Node &x) {
      string sl;
      ll off;
      if (addr_of(x, &sl, &off)) kill(sl, 0, -1);
    };
    // an access of n bytes at x; whole: of cells as they are. false: x is not an address in a slot
    auto touch = [&](const Node &x, ll n, bool whole) {
      string name;
      ll off;
      if (!addr_of(x, &name, &off)) return false;
      const Slot &sl = slots.at(name);
      if (!sl.cell || !whole || off < 0 || off % sl.cell || n % sl.cell || off + n > sl.size) kill(name, off, off < 0 || off + n > sl.size ? -1 : n);
      return true;
    };
    std::function<void(const Node &)> use = [&](const Node &x) {
      if (x.kind != Node::List) { lose(x); return; }
      const string &h = head_of(x);
      if (h == "loc" || h == "likely" || h == "unlikely" || h == "unreachable" || h == "bounds" || h == "nonnull" || h == "barrier" || h == "decl" || h == "scope-end") return;
      if (h == "let" && alias.count(at(x, 1).text)) return;
      if ((h == "let" || h == "set") && head_of(at(x, h == "let" ? 3 : 2)) == "load") {
        const Node &l = at(x, h == "let" ? 3 : 2);
        const Ty t = parse_type(&at(l, 1));
        string name;
        ll off;
        const bool in = addr_of(at(l, 2), &name, &off);
        if (!touch(at(l, 2), size_of(t), in && half_int(t, slots.at(name).cell))) use(at(l, 2));
        return;
      }
      if (h == "store") {
        const Ty t = parse_type(&at(x, 1));
        string name;
        ll off;
        const bool in = addr_of(at(x, 2), &name, &off);
        if (!touch(at(x, 2), size_of(t), in && half_int(t, slots.at(name).cell))) use(at(x, 2));
        use(at(x, 3));
        return;
      }
      if (h == "copy" || h == "zero-fill") {
        for (size_t i = 2; i < (h == "copy" ? 4u : 3u); i++) {
          if (is_reg(at(x, 1))) lose(at(x, i));
          if (is_reg(at(x, 1)) || !touch(at(x, i), int_of(at(x, 1)), true)) use(at(x, i));
        }
        if (is_reg(at(x, 1))) use(at(x, 1));
        return;
      }
      if (h == "opnd" && at(x, 1).text == "out") {
        const Ty t = parse_type(&at(x, 3));
        string name;
        ll off;
        const bool in = addr_of(at(x, 2), &name, &off);
        if (touch(at(x, 2), size_of(t), in && half_int(t, slots.at(name).cell))) return;
      }
      for (size_t i = h.empty() ? 0 : 1; i < x.items.size(); i++) use(x.items[i]);
    };
    for (const Node *s : body) use(*s);
    // what has halves: the results of the operations, and what they are copied, stored and loaded to
    for (bool more = true; more;) {
      more = false;
      auto reg_half = [&](const Node &x, ll size) { return is_reg(x) && regs.count(x.text) && regs.at(x.text).half == size / 2; };
      auto set_half = [&](const Cell &c) { if (c.s && !c.s->half[static_cast<size_t>(c.i)]) { c.s->half[static_cast<size_t>(c.i)] = 1; more = true; } };
      std::function<void(const Node &)> flow = [&](const Node &x) {
        if (x.kind != Node::List) return;
        const string &h = head_of(x);
        if (h == "let" || h == "set") {
          Reg &r = regs.at(at(x, 1).text);
          const Node &v = at(x, h == "let" ? 3 : 2);
          const ll size = half_int(r.ty, r.ty.size) ? r.ty.size : 0;
          if (size && !r.half) {
            bool is = false;
            if (reg_half(v, size)) is = true;
            else if (head_of(v) == "load") { const Cell c = cell_at(at(v, 2), true); is = c.s && c.s->cell == size && c.s->half[static_cast<size_t>(c.i)]; }
            else if (head_of(v) == "call" && is_sym(at(v, 2), '&') && at(v, 2).text.compare(0, 8, "__nfcxx_") == 0) is = half_result(at(v, 2).text.substr(8)) == size / 2;
            else if (head_of(v) == "and" && size == 4) is = reg_half(at(v, 2), 4) || reg_half(at(v, 3), 4);
            if (is) { r.half = static_cast<int>(size / 2); more = true; }
          }
        } else if (h == "store") {
          const Cell c = cell_at(at(x, 2), true);
          if (c.s && reg_half(at(x, 3), c.s->cell)) set_half(c);
        } else if (h == "copy" && !is_reg(at(x, 1))) {
          const Cell d = cell_at(at(x, 2), true), f = cell_at(at(x, 3), true);
          if (d.s && f.s && d.s->cell == f.s->cell)
            for (ll k = 0; k < int_of(at(x, 1)) / d.s->cell; k++) {
              const size_t di = static_cast<size_t>(d.i + k), fi = static_cast<size_t>(f.i + k);
              if (di < d.s->own.size() && fi < f.s->own.size() && d.s->own[di] && f.s->own[fi] && f.s->half[fi]) set_half(Cell{d.s, d.i + k});
            }
        } else if (h == "ptx-asm" && at(x, 1).text.find("ex2.approx.f16x2") != string::npos) {
          const Cell c = cell_at(at(at(x, 2), 2), true);
          if (c.s && c.s->cell == 4) set_half(c);
        }
        for (const Node &c : x.items) flow(c);
      };
      for (const Node *s : body) flow(*s);
    }
    for (auto &s : slots) for (size_t i = 0; i < s.second.own.size(); i++) if (!s.second.own[i]) s.second.half[i] = 0;
  }
  // the cell at address x, when it is the function's own (any: also when it keeps no floats)
  Cell cell_at(const Node &x, bool any = false) {
    string name;
    ll off;
    if (!m.half_floats || !addr_of(x, &name, &off)) return {};
    Slot &s = slots.at(name);
    if (!s.cell || off < 0 || off % s.cell || off + s.cell > s.size) return {};
    const ll i = off / s.cell;
    if (!s.own[static_cast<size_t>(i)] || (!any && !s.half[static_cast<size_t>(i)])) return {};
    return Cell{&s, i};
  }
  static string cell_var(const Cell &c, int k) { return c.s->var + "_" + num(c.i) + (k ? "h" : "l"); }
  // the float of half k of x, a value of n halves
  string half_f(const Node &x, int n, int k) {
    if (is_reg(x)) {
      auto it = regs.find(x.text);
      if (it != regs.end() && it->second.half == n) return it->second.var + (k ? "_h" : "_l");
    }
    const string b = conv(operand(x), n == 2 ? kU32 : kU16);
    return k ? "nfc_h2f(0, (u16)((" + b + ") >> 16))" : "nfc_h2f(0, (u16)(" + b + "))";
  }
  // the cell's floats: of x, a value that was stored to it, or of the bits that are in it now
  void cell_floats(const Cell &c, const Node *x) {
    const int n = static_cast<int>(c.s->cell / 2);
    const string p = "(" + c.s->var + " + " + num(c.i * c.s->cell) + ")";
    for (int k = 0; k < n; k++) {
      if (x) line(cell_var(c, k) + " = " + half_f(*x, n, k) + ";");
      else if (n == 2) line(cell_var(c, k) + " = nfc_h2f(0, (u16)(NFC_LD(u32, " + p + ")" + (k ? " >> 16" : "") + "));");
      else line(cell_var(c, k) + " = nfc_h2f(0, NFC_LD(u16, " + p + "));");
    }
  }
  // after n bytes were written at x (from address `from`, when they were copied): the floats of the cells there
  void cells_written(const Node &x, ll n, const Node *from) {
    string name;
    ll off;
    if (!m.half_floats || !addr_of(x, &name, &off)) return;
    Slot &d = slots.at(name);
    if (!d.cell || off < 0 || off % d.cell) return;
    for (ll k = 0; k < n / d.cell; k++) {
      const Cell c{&d, off / d.cell + k};
      if (static_cast<size_t>(c.i) >= d.own.size() || !d.own[static_cast<size_t>(c.i)] || !d.half[static_cast<size_t>(c.i)]) continue;
      Cell f;
      string fname;
      ll foff;
      if (from && addr_of(*from, &fname, &foff)) {
        Slot &fs = slots.at(fname);
        const ll fo = foff + k * d.cell;
        if (fs.cell == d.cell && fo >= 0 && fo % fs.cell == 0 && fo + fs.cell <= fs.size && fs.own[static_cast<size_t>(fo / fs.cell)] && fs.half[static_cast<size_t>(fo / fs.cell)]) f = Cell{&fs, fo / fs.cell};
      }
      if (f.s) for (int j = 0; j < d.cell / 2; j++) line(cell_var(c, j) + " = " + cell_var(f, j) + ";");
      else cell_floats(c, nullptr);
    }
  }

  // ---------------------------------------------------------------- text
  void line(const string &s) { out << string(static_cast<size_t>(indent) * 2, ' ') << s << "\n"; }
  string temp(const string &type) {
    const string v = "t" + num(nid++);
    decls.push_back(type + " " + v + ";");
    return v;
  }

  // ---------------------------------------------------------------- values
  // v as type t
  static string conv(const Val &v, const Ty &t) {
    if (is_ptr(v.ty) && is_ptr(t)) return v.e;
    if (is_ptr(v.ty)) return t.is_bool ? "(" + v.e + " != 0)" : "(" + cty(t) + ")(uintptr_t)(" + v.e + ")";
    if (is_ptr(t)) return "(u8 *)(uintptr_t)(" + v.e + ")";
    if (t.is_bool) return v.ty.is_bool ? v.e : "((" + v.e + ") != 0)";
    if (cty(v.ty) == cty(t)) return v.e;
    return "(" + cty(t) + ")(" + v.e + ")";
  }
  Val operand(const Node &x) {
    if (is_reg(x)) {
      auto it = regs.find(x.text);
      if (it == regs.end()) throw BadIR("register " + x.text + " is used before it is set");
      if (it->second.half) return {it->second.var, it->second.ty, it->second.var + "_l", it->second.half == 2 ? it->second.var + "_h" : ""};
      return {it->second.var, it->second.ty};
    }
    if (is_sym(x, '$')) {
      auto it = slots.find(x.text);
      if (it == slots.end()) throw BadIR("slot " + x.text + " is not declared");
      return {"(u8 *)" + it->second.var, kPtr};
    }
    if (is_sym(x, '@')) {
      auto it = m.data.find(x.text);
      if (it == m.data.end()) throw Refused("object " + x.text + " is not data of this module");
      const Data &d = it->second;
      if (d.sp == Shared) return {"(T->shared + " + num(d.off) + ")", kPtr};
      if (d.sp == Const) return {"(u8 *)" + d.var, kPtr};
      return {"(" + m.gname + " + " + num(d.off) + ")", kPtr};
    }
    if (is_sym(x, '&')) {
      auto it = m.fns.find(x.text);
      if (it == m.fns.end() || it->second->kernel) throw Refused("the address of function " + x.text);
      return {"(u8 *)" + it->second->cname, kPtr};
    }
    const string &h = head_of(x);
    if (h == "const") {
      const Ty t = parse_type(&at(x, 1));
      if (t.is_bool) return {truth(at(x, 2)) ? "true" : "false", t};
      if (is_float(t)) return {float_text(at(x, 2).text, t), t};
      if (is_ptr(t)) return {int_of(at(x, 2)) == 0 ? "(u8 *)0" : "(u8 *)(uintptr_t)" + int_text(kU64, as_int(&at(x, 2))), kPtr};
      return {int_text(t, as_int(&at(x, 2))), t};
    }
    if (h == "null") {
      const Ty t = parse_type(&at(x, 1));
      if (t.is_bool) return {"false", t};
      if (is_float(t)) return {t.size == 4 ? "0.0f" : "0.0", t};
      if (is_ptr(t)) return {"(u8 *)0", kPtr};
      return {int_text(t, 0), t};
    }
    throw Refused("operand " + form_text(x));
  }
  string val(const Node &x, const Ty &t) { return conv(operand(x), t); }
  string pval(const Node &x) { return conv(operand(x), kPtr); }

  static string load_of(const string &p, const Ty &t, bool vol) {
    if (is_ptr(t)) return "NFC_LDP(" + p + ")";
    const string l = string(vol ? "NFC_LDV(" : "NFC_LD(") + mem_ty(t) + ", " + p + ")";
    return t.is_bool ? "(" + l + " != 0)" : l;
  }
  void store_to(const string &p, const Ty &t, const string &v, bool vol) {
    if (is_ptr(t)) line("NFC_STP(" + p + ", " + v + ");");
    else line(string(vol ? "NFC_STV(" : "NFC_ST(") + mem_ty(t) + ", " + p + ", " + (t.is_bool ? "(u8)(" + v + ")" : v) + ");");
  }
  static bool is_cmp(const string &h) {
    static const std::set<string> c = {"lt", "le", "gt", "ge", "eq", "ne"};
    return c.count(h.substr(0, h.find('.'))) != 0;
  }
  // the unsigned type an integer operation is done in: C's own for 32 and 64 bits, so nothing is promoted to a signed int
  static Ty work(const Ty &t) { return Ty{"int", t.size == 8 ? 8 : 4, false, false}; }

  Val rval(const Node &x, const Ty &dty) {
    const string &h = head_of(x);
    if (h.empty() || h == "const" || h == "null") return operand(x);
    static const std::map<string, string> wrap = {{"wadd", "+"}, {"wsub", "-"}, {"wmul", "*"}, {"nadd", "+"}, {"nsub", "-"}, {"nmul", "*"},
                                                  {"cadd", "+"}, {"csub", "-"}, {"cmul", "*"}, {"and", "&"},  {"or", "|"},   {"xor", "^"}};
    if (auto b = wrap.find(h); b != wrap.end()) {
      const Ty t = parse_type(&at(x, 1));
      if (h == "and" && m.half_floats && half_int(t, 4) && is_reg(at(x, 2)) && is_reg(at(x, 3)) && (regs.at(at(x, 2).text).half == 2 || regs.at(at(x, 3).text).half == 2)) {
        const bool first = regs.at(at(x, 2).text).half == 2;   // the one with the floats; the other is the mask
        const string v = regs.at(at(x, first ? 2 : 3).text).var, k = conv(operand(at(x, first ? 3 : 2)), kU32);
        Val r{"(" + cty(t) + ")(" + conv(operand(at(x, 2)), kU32) + " & " + conv(operand(at(x, 3)), kU32) + ")", t};
        r.fl = "nfc_hand_f(" + v + "_l, (u16)" + v + ", (u16)(" + k + "))";
        r.fh = "nfc_hand_f(" + v + "_h, (u16)((u32)" + v + " >> 16), (u16)((" + k + ") >> 16))";
        return r;
      }
      if (t.is_bool) return {"(bool)(" + val(at(x, 2), t) + " " + b->second + " " + val(at(x, 3), t) + ")", t};
      const Ty w = work(t);
      return {"(" + cty(t) + ")(" + conv({val(at(x, 2), t), t}, w) + " " + b->second + " " + conv({val(at(x, 3), t), t}, w) + ")", t};
    }
    static const std::map<string, string> fl = {{"fadd", "+"}, {"fsub", "-"}, {"fmul", "*"}, {"fdiv", "/"}};
    if (auto b = fl.find(h); b != fl.end()) {
      const Ty t = parse_type(&at(x, 1));
      return {"(" + val(at(x, 2), t) + " " + b->second + " " + val(at(x, 3), t) + ")", t};
    }
    if (h == "wneg" || h == "nneg" || h == "cneg") {
      const Ty t = parse_type(&at(x, 1)), w = work(t);
      return {"(" + cty(t) + ")(0 - " + conv({val(at(x, 2), t), t}, w) + ")", t};
    }
    if (h == "fneg") {
      const Ty t = parse_type(&at(x, 1));
      return {"(-" + val(at(x, 2), t) + ")", t};
    }
    if (h == "not") {
      const Ty t = parse_type(&at(x, 1));
      const string a = val(at(x, 2), t);
      return {t.is_bool ? "(!" + a + ")" : "(" + cty(t) + ")(~" + a + ")", t};
    }
    if (h == "cdiv" || h == "crem") {
      const Ty t = parse_type(&at(x, 1));
      if (t.kind != "int" || t.is_bool) throw Refused(h + " of a " + cty(t));
      const Ty w{"int", t.size == 8 ? 8 : 4, t.is_signed, false};
      const string f = string("nfc_") + (t.is_signed ? "s" : "u") + (h == "cdiv" ? "div" : "rem") + (t.size == 8 ? "64" : "32");
      return {"(" + cty(t) + ")" + f + "(" + conv({val(at(x, 2), t), t}, w) + ", " + conv({val(at(x, 3), t), t}, w) + ")", t};
    }
    if (h == "cshl" || h == "cshr") {
      const Ty t = parse_type(&at(x, 1));
      const int w = t.size * 8;
      const string a = val(at(x, 2), t);
      const Ty ut = work(t);
      i128 k;
      if (literal_int(&at(x, 3), &k) && k >= 0 && k < w) {
        if (h == "cshl") return {"(" + cty(t) + ")(" + conv({a, t}, ut) + " << " + num(static_cast<ll>(k)) + ")", t};
        return {"(" + cty(t) + ")(" + a + " >> " + num(static_cast<ll>(k)) + ")", t};
      }
      const string n = temp("u32");   // a count of the width or more: every bit is shifted out, as shl and shr do
      line(n + " = (u32)(" + operand(at(x, 3)).e + ");");
      if (h == "cshr" && t.is_signed) return {"(" + cty(t) + ")(" + a + " >> (" + n + " < " + num(w) + "u ? " + n + " : " + num(w - 1) + "u))", t};
      if (h == "cshl") return {"(" + n + " < " + num(w) + "u ? (" + cty(t) + ")(" + conv({a, t}, ut) + " << " + n + ") : (" + cty(t) + ")0)", t};
      return {"(" + n + " < " + num(w) + "u ? (" + cty(t) + ")(" + a + " >> " + n + ") : (" + cty(t) + ")0)", t};
    }
    if (h == "iconv" || h == "fconv" || h == "bitcast" || h == "i2p" || h == "p2i") {
      const Ty t = parse_type(&at(x, 1));
      return {conv(operand(at(x, 2)), t), t};
    }
    if (h == "i2f" || h == "u2f") {
      const Ty t = parse_type(&at(x, 1));
      const Val v = operand(at(x, 2));
      if (v.ty.kind != "int") throw BadIR(h + " of a " + v.ty.kind);
      const Ty from = v.ty.is_bool ? kS32 : sign(v.ty, h == "i2f");
      return {"(" + cty(t) + ")" + conv(v, from), t};
    }
    if (h == "cf2i") {   // saturating, as cvt.rzi
      const Ty t = parse_type(&at(x, 1));
      const string a = "(f64)(" + operand(at(x, 2)).e + ")";
      if (t.is_bool) return {"(" + operand(at(x, 2)).e + " != 0)", t};
      if (t.size == 8) return {string(t.is_signed ? "nfc_f2i64(" : "nfc_f2u64(") + a + ")", t};
      return {"(" + cty(t) + ")" + (t.is_signed ? "nfc_f2i32(" : "nfc_f2u32(") + a + ")", t};
    }
    if (is_cmp(h)) {
      static const std::map<string, string> ops = {{"lt", "<"}, {"le", "<="}, {"gt", ">"}, {"ge", ">="}, {"eq", "=="}, {"ne", "!="}};
      const size_t dot = h.find('.');
      const string op = ops.at(h.substr(0, dot)), suf = dot == string::npos ? "" : h.substr(dot + 1);
      Ty t = parse_type(&at(x, 1));
      if (is_ptr(t)) return {"((uintptr_t)" + pval(at(x, 2)) + " " + op + " (uintptr_t)" + pval(at(x, 3)) + ")", kBool};
      if (t.kind == "int" && !t.is_bool && (suf == "s" || suf == "u")) t = sign(t, suf == "s");
      return {"(" + val(at(x, 2), t) + " " + op + " " + val(at(x, 3), t) + ")", kBool};
    }
    if (h == "load" || h == "load.v") {
      const Ty t = parse_type(&at(x, 1));
      if (h == "load") if (const Cell c = cell_at(at(x, 2)); c.s) return {load_of(pval(at(x, 2)), t, false), t, cell_var(c, 0), c.s->cell == 4 ? cell_var(c, 1) : ""};
      return {load_of(pval(at(x, 2)), t, h == "load.v"), t};
    }
    if (h == "offset") return {"(" + pval(at(x, 1)) + " + " + num(int_of(at(x, 2))) + ")", kPtr};
    if (h == "index") {
      if (is_reg(at(x, 3))) throw Refused("an element of a size that is not constant");
      const Val i = operand(at(x, 2));
      const string e = i.ty.is_bool || i.ty.size < 8 ? "(intptr_t)" + conv(i, kS32) : "(intptr_t)" + i.e;
      const ll size = int_of(at(x, 3));
      return {"(" + pval(at(x, 1)) + " + " + e + (size == 1 ? "" : " * " + num(size)) + ")", kPtr};
    }
    if (h == "pdiff") {
      if (is_reg(at(x, 3))) throw Refused("a difference of pointers to elements of a size that is not constant");
      return {"(" + cty(dty) + ")((" + pval(at(x, 1)) + " - " + pval(at(x, 2)) + ") / " + num(int_of(at(x, 3))) + ")", dty};
    }
    if (h == "gpu") {
      string n = at(x, 2).text;
      std::replace(n.begin(), n.end(), '.', '_');
      known("__nfcxx_" + n);
      return {"nfc_" + n + "(T)", kU32};
    }
    if (h == "alloca") return {"(u8 *)__builtin_alloca(" + operand(at(x, 1)).e + ")", kPtr};
    if (h == "call") {
      const Ty t = parse_type(&at(x, 1));
      return call(x, t.kind == "void" ? nullptr : &t);
    }
    throw Refused("expression " + h);
  }

  // ---------------------------------------------------------------- calls
  void known(const string &n) const {
    if (!m.known.empty() && !m.known.count("nfc_" + n.substr(8))) throw Refused("device function " + n);
  }
  Val call(const Node &x, const Ty *ty) {
    std::vector<const Node *> a;
    for (size_t i = 3; i < x.items.size(); i++) a.push_back(&x.items[i]);
    if (!is_sym(at(x, 2), '&')) {
      // through a pointer: to a function of this module (the only addresses there are), with the arguments' types as its parameters'
      const Node &rt = at(x, 1);
      const bool none = rt.kind == Node::Atom && rt.text == "void";
      const Ty r = none ? kU32 : parse_type(&rt);
      string type = (none ? string("void") : cty(r)) + " (*)(nfc_thr *", list = "T";
      for (const Node *v : a) {
        if (v->kind == Node::List && head_of(*v) == "variadic") throw Refused("call through a pointer with a variadic argument");
        // a struct that is passed or returned in memory: its address, as a call by name passes it (the callee copies an argument)
        const bool mem = v->kind == Node::List && (head_of(*v) == "byval" || head_of(*v) == "sret");
        const Val o = mem ? Val{val(at(*v, 2), kPtr), kPtr} : operand(*v);
        type += ", " + cty(o.ty);
        list += ", " + o.e;
      }
      const string e = "((" + type + "))" + pval(at(x, 2)) + ")(" + list + ")";
      if (none) { line(e + ";"); return {"", kU32}; }
      const string t = temp(cty(r));
      line(t + " = " + e + ";");
      return {t, r};
    }
    const string &n = at(x, 2).text;
    if (n == "printf") return print(a);
    // a variable-length array: on the thread's stack until the function returns, kVlaBytes of them at most (a thread that
    // waits for others has a stack of the size that its kernel's frames need)
    if (n == "__vla_dealloc") return {"", kU32};
    if (n == "__nfcxx_alloca") {   // alloca: the same stack and the same bound
      if (a.size() != 1) throw Refused(n + " with " + num(static_cast<ll>(a.size())) + " arguments");
      if (std::find(decls.begin(), decls.end(), "size_t nfc_vla = 0;") == decls.end()) decls.push_back("size_t nfc_vla = 0;");
      const string t = temp("size_t"), r = temp("u8 *");
      line(t + " = ((size_t)(" + operand(*a[0]).e + ") + 15) & ~(size_t)15;");
      line("if (" + t + " > " + num(kVlaBytes) + " - nfc_vla) __builtin_trap();");
      line("nfc_vla += " + t + ";");
      line(r + " = (u8 *)__builtin_alloca(" + t + ");");
      return {r, kPtr};
    }
    if (n == "__vla_alloc") {
      if (a.size() != 2) throw Refused(n + " with " + num(static_cast<ll>(a.size())) + " arguments");
      if (std::find(decls.begin(), decls.end(), "size_t nfc_vla = 0;") == decls.end()) decls.push_back("size_t nfc_vla = 0;");
      const string t = temp("size_t");
      line(t + " = ((size_t)(" + operand(*a[1]).e + ") + 15) & ~(size_t)15;");
      line("if (" + t + " > " + num(kVlaBytes) + " - nfc_vla) __builtin_trap();");
      line("nfc_vla += " + t + ";");
      line("*(u8 **)" + pval(*a[0]) + " = (u8 *)__builtin_alloca(" + t + ");");
      return {"", kU32};
    }
    if (n.compare(0, 8, "__nfcxx_") == 0) return builtin(n, a, ty);
    if (n == "memset" || n == "memcpy" || n == "memmove") {
      if (a.size() != 3) throw Refused(n + " with " + num(static_cast<ll>(a.size())) + " arguments");
      const string r = temp("u8 *");
      line(r + " = (u8 *)__builtin_" + n + "(" + pval(*a[0]) + ", " + (n == "memset" ? val(*a[1], kS32) : pval(*a[1])) + ", (size_t)(" + operand(*a[2]).e + "));");
      return {r, kPtr};
    }
    // new and delete: the C library's heap, as a kernel's malloc and free
    if ((n == "_Znwm" || n == "_Znam") && a.size() == 1) return builtin("__nfcxx_malloc", a, ty);
    if ((n == "_ZdlPv" || n == "_ZdaPv" || n == "_ZdlPvm" || n == "_ZdaPvm") && !a.empty()) return builtin("__nfcxx_free", {a[0]}, nullptr);
    auto it = m.fns.find(n);
    if (it == m.fns.end()) throw Refused("call of " + n + " (not a function of this module)");
    Fn &f = *it->second;
    if (f.kernel) throw Refused("call of kernel " + n);
    if (a.size() != f.params.size()) throw Refused("call of " + n + " with " + num(static_cast<ll>(a.size())) + " arguments");
    string list = "T";
    for (size_t k = 0; k < a.size(); k++) {
      const Node &v = head_of(*a[k]) == "byval" || head_of(*a[k]) == "sret" ? at(*a[k], 2) : *a[k];
      list += ", " + val(v, f.params[k].ty);
    }
    const string e = f.cname + "(" + list + ")";
    if (!f.ret) { line(e + ";"); return {"", kU32}; }
    const string r = temp(cty(*f.ret));
    line(r + " = " + e + ";");
    return {r, *f.ret};
  }
  // printf: the C library's on this processor; a DSP keeps the text for the launch's answer (nfc_rt_printf, kernel_rt.c). The
  // format is a constant, as a GPU's has to be; each conversion gets the length of its argument's type, whatever the format
  // says (a long is 8 bytes in the source and 4 on a DSP).
  Val print(const std::vector<const Node *> &a) {
    size_t i = 0;
    if (i < a.size() && a[i]->kind == Node::List && head_of(*a[i]) == "variadic") i++;
    if (i >= a.size() || !is_sym(*a[i], '@') || !m.strings.count(a[i]->text)) throw Refused("printf format must be a string constant");
    const string &f = m.strings[a[i++]->text];
    auto arg = [&]() {
      if (i >= a.size()) throw Refused("printf with fewer arguments than its format has conversions");
      return operand(*a[i++]);
    };
    string fmt, list;
    for (size_t p = 0; p < f.size() && f[p]; p++) {
      if (f[p] != '%') { fmt += f[p]; continue; }
      size_t q = p + 1;
      if (q < f.size() && f[q] == '%') { fmt += "%%"; p = q; continue; }
      string spec = "%";
      while (q < f.size() && f[q] && std::strchr("-+ #0", f[q])) spec += f[q++];
      for (int part = 0; part < 2; part++) {   // the width, and after a point the precision
        if (part == 1) {
          if (q >= f.size() || f[q] != '.') break;
          spec += f[q++];
        }
        if (q < f.size() && f[q] == '*') { spec += f[q++]; list += ", (int)(" + conv(arg(), kS32) + ")"; }
        else while (q < f.size() && isdigit(static_cast<unsigned char>(f[q]))) spec += f[q++];
      }
      while (q < f.size() && f[q] && std::strchr("hlLqjzt", f[q])) q++;
      const char c = q < f.size() ? f[q] : 0;
      if (!c) throw Refused("printf format that ends in a conversion");
      const Val v = arg();
      if (std::strchr("diouxXc", c)) {
        if (is_ptr(v.ty) || is_float(v.ty)) throw Refused(string("printf %") + c + " of a " + cty(v.ty));
        const bool wide = size_of(v.ty) == 8 && c != 'c', sg = c == 'd' || c == 'i' || c == 'c';
        spec += wide ? "ll" : "";
        list += string(", (") + (wide ? (sg ? "long long" : "unsigned long long") : sg ? "int" : "unsigned") + ")(" + v.e + ")";
      } else if (std::strchr("fFeEgGaA", c)) {
        if (!is_float(v.ty)) throw Refused(string("printf %") + c + " of a " + cty(v.ty));
        list += ", (double)(" + v.e + ")";
      } else if (c == 's' || c == 'p') {
        if (!is_ptr(v.ty)) throw Refused(string("printf %") + c + " of a " + cty(v.ty));
        list += ", (void *)(" + v.e + ")";
      } else {
        throw Refused(string("printf conversion %") + c);
      }
      fmt += spec + c;
      p = q;
    }
    const string t = temp("i32");
    line(t + " = nfc_rt_printf(T, " + c_string(fmt) + list + ");");
    return {t, kS32};
  }
  Val builtin(const string &n, const std::vector<const Node *> &a, const Ty *ty) {
    const string b = n.substr(8);
    auto res = [&](const string &e, const Ty &t) { return Val{ty ? conv(Val{e, t}, *ty) : e, ty ? *ty : t}; };
    auto bits = [&](size_t i) {   // a 4-byte value as its bits
      const Val v = operand(*a.at(i));
      if (size_of(v.ty) != 4 || is_ptr(v.ty)) throw Refused(n + " of a " + cty(v.ty));
      return is_float(v.ty) ? "nfc_u32_of(" + v.e + ")" : conv(v, kU32);
    };
    auto back = [&](const string &e, size_t i) {   // and the bits as its type again
      const Ty t = operand(*a.at(i)).ty;
      const string r = temp(cty(t));
      line(r + " = " + (is_float(t) ? "nfc_f32_of(" + e + ")" : conv(Val{e, kU32}, t)) + ";");
      return res(r, t);
    };
    if (b == "launch_bounds" || b == "assume" || b == "nanosleep" || b == "unroll") return {"", kU32};
    if (b == "syncwarp") { line("nfc_syncwarp(T, " + (a.empty() ? string("0xffffffffu") : val(*a[0], kU32)) + ");"); return {"", kU32}; }
    if (b.compare(0, 5, "shfl_") == 0) {
      const bool up = b.compare(0, 7, "shfl_up") == 0;
      const char *kind = b.compare(0, 9, "shfl_sync") == 0 ? "NFC_SHFL_IDX" : b.compare(0, 8, "shfl_xor") == 0 ? "NFC_SHFL_XOR" : up ? "NFC_SHFL_UP" : "NFC_SHFL_DOWN";
      const string w = a.size() > 3 ? val(*a[3], kU32) : up ? "0u" : "31u";
      return back(string("nfc_shfl(T, ") + kind + ", " + val(*a.at(0), kU32) + ", " + bits(1) + ", " + val(*a.at(2), kU32) + ", " + w + ")", 1);
    }
    if (b == "ballot_sync" || b == "any_sync" || b == "all_sync") {
      const string t = temp("u32");
      line(t + " = nfc_" + b + "(T, " + val(*a.at(0), kU32) + ", " + val(*a.at(1), kBool) + ");");
      return res(t, kU32);
    }
    if (b.compare(0, 7, "reduce_") == 0) {
      const Val v = operand(*a.at(1));
      const string op = b.substr(7, b.find('_', 7) - 7);
      const bool uns = (b.size() > 2 && b.compare(b.size() - 2, 2, "_u") == 0) || !v.ty.is_signed || (op != "add" && op != "max" && op != "min");
      if (v.ty.kind != "int" || v.ty.size != 4) throw Refused(n + " of a " + cty(v.ty));
      const Ty t = sign(v.ty, !uns);
      const string f = "reduce_" + op + (uns ? "_u" : "_i"), d = temp(cty(t));
      known("__nfcxx_" + f);
      line(d + " = nfc_" + f + "(T, " + val(*a.at(0), kU32) + ", " + conv(v, t) + ");");
      return res(d, t);
    }
    if (b == "match_any_sync") {
      const string t = temp("u32");
      line(t + " = nfc_match_any_sync(T, " + val(*a.at(0), kU32) + ", " + bits(1) + ");");
      return res(t, kU32);
    }
    if (m.half_floats && (m.known.empty() || m.known.count("nfc_hr"))) {
      const int n = b.compare(0, 2, "h2") == 0 || b == "f22h2_rn" || b.find("2_mask") != string::npos ? 2 : 1;
      auto ftemp = [&](const string &e) { const string t = temp("f32"); line(t + " = " + e + ";"); return t; };
      auto made = [&](const string &l, const string &h2) {   // the bits of the floats
        Val v = res(n == 2 && !h2.empty() ? "nfc_hpk2(" + l + ", " + h2 + ")" : "nfc_hpk(" + l + ")", h2.empty() ? kU16 : kU32);
        v.fl = l;
        v.fh = h2;
        return v;
      };
      auto word = [&](size_t i) { return conv(operand(*a.at(i)), n == 2 ? kU32 : kU16); };
      if (auto it = half_arith().find(b); it != half_arith().end() && static_cast<int>(a.size()) == it->second.second) {
        string t[2];
        for (int k = 0; k < n; k++) {
          string l;
          for (size_t i = 0; i < a.size(); i++) l += (i ? ", " : "") + half_f(*a[i], n, k);
          t[k] = ftemp(string(it->second.first) + "(" + l + ")");
        }
        return made(t[0], t[1]);
      }
      if ((b == "hmax" || b == "hmin" || b == "h2max" || b == "h2min") && a.size() == 2) {   // one of the two, its bits as they are
        const string f = b.back() == 'x' ? "nfc_hmax_a(" : "nfc_hmin_a(";
        string c[2], t[2], e;
        for (int k = 0; k < n; k++) {
          const string x = half_f(*a[0], n, k), y = half_f(*a[1], n, k);
          c[k] = temp("bool");
          line(c[k] + " = " + f + x + ", " + y + ");");
          t[k] = ftemp(c[k] + " ? " + x + " : " + y);
        }
        const string x = word(0), y = word(1);
        if (n == 1) e = "(" + c[0] + " ? " + x + " : " + y + ")";
        else e = "(((" + c[0] + " ? " + x + " : " + y + ") & 0xffffu) | ((" + c[1] + " ? " + x + " : " + y + ") & 0xffff0000u))";
        Val v = res(e, n == 2 ? kU32 : kU16);
        v.fl = t[0];
        v.fh = t[1];
        return v;
      }
      if ((b == "h2neg" || b == "h2abs") && a.size() == 1) {
        Val v = res("nfc_" + b + "(T, " + word(0) + ")", kU32);
        const string f = b == "h2neg" ? "nfc_hneg_f(" : "nfc_habs_f(";
        v.fl = ftemp(f + half_f(*a[0], 2, 0) + ")");
        v.fh = ftemp(f + half_f(*a[0], 2, 1) + ")");
        return v;
      }
      static const std::map<string, string> cmp = {{"hgt", ">"}, {"hlt", "<"}, {"hge", ">="}, {"hle", "<="}, {"heq", "=="}};
      if (auto it = cmp.find(b.substr(0, 3)); it != cmp.end() && a.size() == 2 && (b.size() == 3 || b.substr(3) == "2_mask")) {
        string c[2];
        for (int k = 0; k < n; k++) c[k] = "(" + half_f(*a[0], n, k) + " " + it->second + " " + half_f(*a[1], n, k) + ")";
        if (n == 1) return res(c[0], kBool);
        return res("((" + c[0] + " ? 0xffffu : 0u) | (" + c[1] + " ? 0xffff0000u : 0u))", kU32);
      }
      if (b == "hne" && a.size() == 2) {
        const string x = half_f(*a[0], 1, 0), y = half_f(*a[1], 1, 0);
        return res("(" + x + " < " + y + " || " + x + " > " + y + ")", kBool);
      }
      if (b == "h2f" && a.size() == 1 && is_reg(*a[0]) && regs.at(a[0]->text).half == 1) return res(regs.at(a[0]->text).var + "_l", kF32);
      if (b == "f2h_rn" && a.size() == 1) return made(ftemp("nfc_hr(" + val(*a[0], kF32) + ")"), "");
      if (b == "f22h2_rn" && a.size() == 2) {
        const string l = ftemp("nfc_hr(" + val(*a[0], kF32) + ")");
        return made(l, ftemp("nfc_hr(" + val(*a[1], kF32) + ")"));
      }
      if (b == "h2pack" && a.size() == 2) {
        Val v = res("nfc_h2pack(T, " + conv(operand(*a[0]), kU16) + ", " + conv(operand(*a[1]), kU16) + ")", kU32);
        v.fl = ftemp(half_f(*a[0], 1, 0));
        v.fh = ftemp(half_f(*a[1], 1, 0));
        return v;
      }
      if ((b == "h2lane0" || b == "h2lane1") && a.size() == 1) {
        Val v = res("nfc_" + b + "(T, " + conv(operand(*a[0]), kU32) + ")", kU16);
        v.fl = ftemp(half_f(*a[0], 2, b == "h2lane1"));
        return v;
      }
    }
    string f = b;
    if (b.compare(0, 7, "atomic_") == 0) {   // atomic_OP_i, atomic_uOP_i (unsigned), atomic_OP_l, atomic_OP_f
      const char suffix = b.back();
      string op = b.substr(7, b.size() - 9);
      const bool uns = op.size() > 1 && op[0] == 'u' && op != "u";
      if (uns) op = op.substr(1);
      f = "atomic_" + op + "_" + (suffix == 'i' ? (uns ? "u" : "i") : suffix == 'l' ? (uns ? "ul" : "l") : string(1, suffix));
    }
    known("__nfcxx_" + f);
    // the other device functions: the header's function of the name, whose parameters convert the arguments
    string list = "T";
    for (const Node *v : a) {
      const Val o = operand(*v);
      list += ", " + (is_ptr(o.ty) ? "(void *)" + o.e : o.e);
    }
    const string e = "nfc_" + f + "(" + list + ")";
    if (!ty) { line(e + ";"); return {"", kU32}; }
    const string r = temp(cty(*ty));
    line(r + " = " + (is_ptr(*ty) ? "(u8 *)" + e : ty->is_bool ? "(" + e + " != 0)" : "(" + cty(*ty) + ")" + e) + ";");
    return {r, *ty};
  }

  // Inline PTX on halves whose result keeps its floats. false: asm_stmt's.
  bool asm_half(const Node &s) {
    if (!m.half_floats || (!m.known.empty() && !m.known.count("nfc_hr"))) return false;
    string t;
    for (char c : at(s, 1).text) if (!isspace(static_cast<unsigned char>(c))) t += c;
    if (t != "ex2.approx.f16x2%0,%1;" || s.items.size() != 4) return false;
    const Cell d = cell_at(at(at(s, 2), 2));
    if (!d.s || d.s->cell != 4 || size_of(parse_type(&at(at(s, 2), 3))) != 4) return false;
    const Node &in = at(at(s, 3), 2);
    const string l = temp("f32"), h = temp("f32");
    line(l + " = nfc_hex2_f(" + half_f(in, 2, 0) + ");");
    line(h + " = nfc_hex2_f(" + half_f(in, 2, 1) + ");");
    line("NFC_ST(u32, " + pval(at(at(s, 2), 2)) + ", nfc_hpk2(" + l + ", " + h + "));");
    line(cell_var(d, 0) + " = " + l + ";");
    line(cell_var(d, 1) + " = " + h + ";");
    return true;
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
    auto word = [&](size_t i) {
      const Val v = operand(at(*o.at(i), 2));
      return is_float(v.ty) ? "nfc_u32_of(" + v.e + ")" : conv(v, kU32);
    };
    auto set = [&](size_t i, const string &e, const Ty &from) {   // e, of type `from`: its bits as the operand's type
      const Ty to = ty(i);
      string v = e;
      if (is_float(from) != is_float(to)) {
        if (size_of(from) != 4 || size_of(to) != 4) throw Refused("inline PTX: " + t);
        v = is_float(to) ? "nfc_f32_of(" + e + ")" : conv({"nfc_u32_of(" + e + ")", kU32}, to);
      } else {
        v = conv({e, from}, to);
      }
      store_to(pval(at(*o.at(i), 2)), to, v, false);
    };
    auto addr = [&](size_t i) { return is_ptr(ty(i)) ? pval(at(*o.at(i), 2)) : "(u8 *)(uintptr_t)" + in(i, kU64); };
    auto shared_addr = [&](size_t i) { return is_ptr(ty(i)) ? pval(at(*o.at(i), 2)) : "(T->shared + " + in(i, kU32) + ")"; };
    auto starts = [&](const char *p) { return t.compare(0, std::strlen(p), p) == 0; };
    static const std::map<string, std::pair<string, string>> f1 = {
        {"rcp.approx.ftz.f32 %0, %1;", {"(1.0f / ", ")"}}, {"sqrt.approx.ftz.f32 %0, %1;", {"__builtin_sqrtf(", ")"}}, {"ex2.approx.ftz.f32 %0, %1;", {"__builtin_exp2f(", ")"}},
        {"rsqrt.approx.ftz.f32 %0, %1;", {"(1.0f / __builtin_sqrtf(", "))"}}, {"lg2.approx.ftz.f32 %0, %1;", {"__builtin_log2f(", ")"}}};
    if (auto it = f1.find(t); it != f1.end()) { set(0, it->second.first + in(1, kF32) + it->second.second, kF32); return; }
    if (starts("prefetch.") || t == "cp.async.wait_group 0;" || t == "cp.async.commit_group;") return;
    if (t == "div.approx.ftz.f32 %0, %1, %2;") { set(0, "(" + in(1, kF32) + " / " + in(2, kF32) + ")", kF32); return; }
    if (t == "ex2.approx.f16x2 %0, %1;") { set(0, "nfc_ex2_h2(" + in(1, kU32) + ")", kU32); return; }
    if (t == "mul.wide.u32 %0, %1, %2;") { set(0, "((u64)" + in(1, kU32) + " * (u64)" + in(2, kU32) + ")", kU64); return; }
    if (t == "{ .reg .pred p; .reg .b32 t; and.b32 t, %1, %2; setp.ne.u32 p, t, 0; vote.sync.ballot.b32 %0, p, 0xffffffff; }") {
      set(0, "nfc_ballot_sync(T, 0xffffffffu, (" + in(1, kU32) + " & " + in(2, kU32) + ") != 0u)", kU32);
      return;
    }
    if (t == "{ .reg .b32 t; shl.b32 t, %1, %2; shr.s32 %0, t, 31; }") { set(0, "((i32)(" + in(1, kU32) + " << (" + in(2, kU32) + " & 31u)) >> 31)", kS32); return; }
    if (t == "{ .reg .pred p; .reg .b32 t; and.b32 t, %1, %2; setp.ne.b32 p, t, 0; selp.b32 %0, %3, %4, p; }") {
      set(0, "((" + in(1, kU32) + " & " + in(2, kU32) + ") != 0u ? " + word(3) + " : " + word(4) + ")", kU32);
      return;
    }
    if (t == "{ .reg .pred p; setp.ne.b32 p, %0, 0; setp.neu.and.f32 p, %2, 0f00000000, p; @p red.relaxed.gpu.global.add.f32 [%1], %2; }") {
      const string v = temp("f32");
      line(v + " = " + in(2, kF32) + ";");
      line("if (" + in(0, kU32) + " != 0u && " + v + " != 0.0f) nfc_atomic_add_f(T, " + addr(1) + ", " + v + ");");
      return;
    }
    if (t == "st.relaxed.gpu.global.f32 [%0], %1;") { store_to(addr(0), kF32, in(1, kF32), true); return; }
    if (t == "ld.cg.u32 %0, [%1];") { set(0, load_of(addr(1), kU32, false), kU32); return; }
    if (t == "ld.cg.u16 %0, [%1];") { set(0, load_of(addr(1), kU16, false), kU16); return; }
    if (t == "ld.cg.v2.u32 {%0, %1}, [%2];") {
      const string p = temp("u8 *");
      line(p + " = " + addr(2) + ";");
      set(0, load_of(p, kU32, false), kU32);
      set(1, load_of("(" + p + " + 4)", kU32, false), kU32);
      return;
    }
    if (starts("cp.async.c")) {   // done at once
      const size_t c = t.rfind(", ");
      const ll n = std::strtoll(t.c_str() + c + 2, nullptr, 10);
      if (t.find(".shared.global [%0], [%1], ") == string::npos || n < 4 || n > 16) throw Refused("inline PTX: " + t);
      line("__builtin_memcpy(" + shared_addr(0) + ", " + addr(1) + ", " + num(n) + ");");
      return;
    }
    const bool wide = starts("mma.sync.aligned.m16n8k16.row.col.f32.f16.f16.f32 {%0, %1, %2, %3}, {%4, %5, %6, %7}, {%8, %9}, {%10, %10, %10, %10};");
    if (wide || starts("mma.sync.aligned.m16n8k8.row.col.f32.f16.f16.f32 {%0, %1, %2, %3}, {%4, %5}, {%6}, {%7, %7, %7, %7};")) {
      const string r = "t" + num(nid++);
      decls.push_back("f32 " + r + "[4];");
      string l = "T, " + r;
      const bool fl = m.half_floats && (m.known.empty() || m.known.count("nfc_mma16f"));   // the halves' floats, where they are kept
      for (size_t i = 4; i < (wide ? 10u : 7u); i++) {
        if (fl && size_of(operand(at(*o.at(i), 2)).ty) == 4 && !is_float(operand(at(*o.at(i), 2)).ty)) l += ", " + half_f(at(*o.at(i), 2), 2, 0) + ", " + half_f(at(*o.at(i), 2), 2, 1);
        else if (fl) l += ", NFC_HL(" + in(i, kU32) + ")";
        else l += ", " + in(i, kU32);
      }
      line(string(wide ? "nfc_mma16" : "nfc_mma8") + (fl ? "f(" : "(") + l + ", " + in(wide ? 10 : 7, kF32) + ");");
      for (size_t i = 0; i < 4; i++) set(i, r + "[" + num(static_cast<ll>(i)) + "]", kF32);
      return;
    }
    throw Refused("inline PTX: " + t);
  }

  // ---------------------------------------------------------------- statements
  void assign(const string &reg, const Node &v) {
    const Reg &r = regs.at(reg);
    const Val x = rval(v, r.ty);
    if (!x.e.empty()) line(r.var + " = " + conv(x, r.ty) + ";");
    if (r.half && !x.e.empty()) {
      const bool has = !x.fl.empty() && (r.half == 2) == !x.fh.empty() && size_of(x.ty) == r.ty.size;
      if (has && x.fl != r.var + "_l") {
        line(r.var + "_l = " + x.fl + ";");
        if (r.half == 2) line(r.var + "_h = " + x.fh + ";");
      } else if (!has) {
        line(r.var + "_l = nfc_h2f(0, (u16)" + r.var + ");");
        if (r.half == 2) line(r.var + "_h = nfc_h2f(0, (u16)((u32)" + r.var + " >> 16));");
      }
    }
  }
  static const Node *part(const Node &s, const char *h) {
    for (const Node &c : s.items) if (head_of(c) == h) return &c;
    return nullptr;
  }
  void list(const Node &x) {
    for (size_t i = 1; i < x.items.size(); i++) stmt(x.items[i]);
  }
  string label(const string &n) {
    auto it = labels.find(n);
    if (it == labels.end()) it = labels.emplace(n, static_cast<int>(labels.size())).first;
    return "L" + num(it->second);
  }
  void stmt(const Node &s) {
    const string &h = head_of(s);
    if (h == "block") {
      list(s);
    } else if (h == "let") {
      assign(at(s, 1).text, at(s, 3));
    } else if (h == "set") {
      assign(at(s, 1).text, at(s, 2));
    } else if (h == "store" || h == "store.v") {
      const Ty t = parse_type(&at(s, 1));
      store_to(pval(at(s, 2)), t, val(at(s, 3), t), h == "store.v");
      if (h == "store") if (const Cell c = cell_at(at(s, 2)); c.s) cell_floats(c, &at(s, 3));
    } else if (h == "copy") {
      line("__builtin_memmove(" + pval(at(s, 2)) + ", " + pval(at(s, 3)) + ", (size_t)(" + (is_reg(at(s, 1)) ? operand(at(s, 1)).e : num(int_of(at(s, 1)))) + "));");
      if (!is_reg(at(s, 1))) cells_written(at(s, 2), int_of(at(s, 1)), &at(s, 3));
    } else if (h == "zero-fill") {
      line("__builtin_memset(" + pval(at(s, 2)) + ", 0, (size_t)(" + (is_reg(at(s, 1)) ? operand(at(s, 1)).e : num(int_of(at(s, 1)))) + "));");
      if (!is_reg(at(s, 1))) cells_written(at(s, 2), int_of(at(s, 1)), nullptr);
    } else if (h == "if") {
      const Node *t = part(s, "then"), *e = part(s, "else");
      if (!t) throw BadIR("if without then");
      line("if (" + val(at(s, 1), kBool) + ") {");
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
      const Node *b = part(s, "body"), *st = part(s, "step");
      if (!b || !st) throw BadIR("loop without body and step");
      const int id = nid++;
      line("for (;;) {");
      indent++;
      loops.push_back(id);
      list(*b);
      loops.pop_back();
      line("c" + num(id) + ":;");
      list(*st);
      indent--;
      line("}");
    } else if (h == "switch") {
      const Node *b = part(s, "body");
      if (!b) throw BadIR("switch without body");
      const Val v = operand(at(s, 1));
      if (v.ty.kind != "int") throw Refused("switch on a " + cty(v.ty));
      line("switch (" + v.e + ") {");
      indent++;
      const std::vector<int> outer = loops;   // a continue inside goes to the loop around the switch
      list(*b);
      loops = outer;
      line(";");
      indent--;
      line("}");
    } else if (h == "case") {
      const Node &c = at(s, 1);
      const Ty t = parse_type(&at(c, 1));
      line("case " + (t.is_bool ? string(truth(at(c, 2)) ? "1" : "0") : int_text(t, as_int(&at(c, 2)))) + ":;");
    } else if (h == "default") {
      line("default:;");
    } else if (h == "goto") {
      line("goto " + label(at(s, 1).text) + ";");
    } else if (h == "label") {
      line(label(at(s, 1).text) + ":;");
    } else if (h == "break") {
      line("break;");
    } else if (h == "continue") {
      if (loops.empty()) throw BadIR("continue outside a loop");
      line("goto c" + num(loops.back()) + ";");
    } else if (h == "ptx-asm") {
      if (!asm_half(s)) {
        asm_stmt(s);
        for (size_t i = 2; i < s.items.size(); i++)
          if (at(s.items[i], 1).text == "out") if (const Cell c = cell_at(at(s.items[i], 2)); c.s) cell_floats(c, nullptr);
      }
    } else if (h == "return") {
      if (!ret) line("return;");
      else line("return " + val(at(s, 1), *ret) + ";");
    } else if (h == "trap") {
      line("nfc_rt_trap(T);");
    } else if (h == "eval") {
      const Node &c = at(s, 1);
      if (head_of(c) != "call") throw Refused("eval of " + form_text(c));
      call(c, nullptr);
    } else if (h == "fence") {
      line("nfc_threadfence(T);");
    } else if (h == "loc" || h == "likely" || h == "unlikely" || h == "own" || h == "dead" || h == "unreachable" || h == "bounds" || h == "nonnull" || h == "barrier" || h == "decl" || h == "scope-end") {
    } else {
      throw Refused("statement " + (h.empty() ? form_text(s) : h));
    }
  }

  string signature() const {
    if (kernel) return string(m.split ? "__attribute__((visibility(\"hidden\"))) " : "static ") + "void " + cname + "(nfc_thr *T)";
    string sig = "static " + (ret ? cty(*ret) : string("void")) + " " + cname + "(nfc_thr *T";
    for (size_t i = 0; i < params.size(); i++) sig += ", " + cty(params[i].ty) + " p" + num(static_cast<ll>(i));
    return sig + ")";
  }
  string compile() {
    out.str("");
    decls.clear();
    labels.clear();
    nid = 0;
    for (const string &n : slot_order) {
      const Slot &s = slots[n];
      decls.push_back("_Alignas(" + num(std::min(64LL, std::max(s.size >= 8 ? 8LL : s.size >= 4 ? 4LL : s.size >= 2 ? 2LL : 1LL, s.align))) + ") u8 " + s.var + "[" + num(std::max(1LL, s.size)) + "];");
      for (size_t i = 0; i < s.half.size(); i++)
        if (s.half[i]) decls.push_back("f32 " + s.var + "_" + num(static_cast<ll>(i)) + "l = 0" + (s.cell == 4 ? ", " + s.var + "_" + num(static_cast<ll>(i)) + "h = 0;" : ";"));
    }
    for (const string &n : reg_order) {
      decls.push_back(cty(regs[n].ty) + " " + regs[n].var + ";");
      if (regs[n].half) decls.push_back("f32 " + regs[n].var + "_l = 0" + (regs[n].half == 2 ? ", " + regs[n].var + "_h = 0;" : ";"));
    }
    int k = 0;
    for (const Param &p : params) {
      const Reg &r = regs.at(p.reg);
      const string a = "(T->args + " + num(p.off) + ")";
      if (p.byval) {
        const Slot &sl = slots.at("byval." + p.reg);
        line("__builtin_memcpy(" + sl.var + ", " + (kernel ? a : "p" + num(k)) + ", " + num(p.size) + ");");
        line(r.var + " = " + sl.var + ";");
      } else if (kernel) {
        line(r.var + " = " + load_of(a, p.ty, false) + ";");
      } else {
        line(r.var + " = p" + num(k) + ";");
      }
      if (r.half) {
        line(r.var + "_l = nfc_h2f(0, (u16)" + r.var + ");");
        if (r.half == 2) line(r.var + "_h = nfc_h2f(0, (u16)((u32)" + r.var + " >> 16));");
      }
      k++;
    }
    for (const Node *s : body) stmt(*s);
    if (ret) line("return " + string(is_ptr(*ret) ? "(u8 *)0" : ret->is_bool ? "false" : "0") + ";");
    string r = signature() + " {\n";
    for (const string &d : decls) r += "  " + d + "\n";
    return r + out.str() + "}\n";
  }
};

struct Input {
  bool parts = false, half_bits = false;
  string src, out, header;
  std::vector<string> kernels;
  std::set<string> vars;
};

// The bytes of an initializer: scalars and runs of zeros. nullopt for another form. With `addrs`, the addresses it has are
// put there (their bytes stay zero).
std::optional<std::vector<uint8_t>> init_bytes(const Node *init, ll size, std::vector<const Node *> *addrs = nullptr,
                                               const std::map<string, string> *strings = nullptr) {
  std::vector<uint8_t> b(static_cast<size_t>(std::max(0LL, size)), 0);
  if (!init) return b;
  for (size_t i = 1; i < init->items.size(); i++) {
    const Node &f = init->items[i];
    if (head_of(f) == "zero") continue;
    // the bytes of a string (a literal of an inline function is a global of its own): (bytes OFF N @"data")
    if (strings && head_of(f) == "bytes" && is_sym(at(f, 3), '@') && strings->count(at(f, 3).text)) {
      const string &text = strings->at(at(f, 3).text);
      const ll off = int_of(at(f, 1)), n = int_of(at(f, 2));
      if (off < 0 || n < 0 || off + n > size) return std::nullopt;
      for (ll k = 0; k < n && k < static_cast<ll>(text.size()); k++) b[static_cast<size_t>(off + k)] = static_cast<uint8_t>(text[static_cast<size_t>(k)]);
      continue;
    }
    if (addrs && head_of(f) == "addr") { addrs->push_back(&f); continue; }
    if (head_of(f) != "scalar") return std::nullopt;
    const ll off = int_of(at(f, 1));
    const Ty t = parse_type(&at(f, 2));
    const Node &c = at(f, 3);
    if (head_of(c) == "null") continue;
    if (head_of(c) != "const" || is_ptr(t) || off < 0 || off + size_of(t) > size) return std::nullopt;
    uint64_t v = 0;
    if (is_float(t) && t.size == 4) { const float x = static_cast<float>(std::strtod(at(c, 2).text.c_str(), nullptr)); std::memcpy(&v, &x, 4); }
    else if (is_float(t)) { const double d = std::strtod(at(c, 2).text.c_str(), nullptr); std::memcpy(&v, &d, 8); }
    else if (t.is_bool) v = truth(at(c, 2));
    else v = static_cast<uint64_t>(as_int(&at(c, 2)));
    for (int k = 0; k < size_of(t); k++) b[static_cast<size_t>(off + k)] = static_cast<uint8_t>(v >> (8 * k));
  }
  return b;
}
string byte_list(const std::vector<uint8_t> &b) {
  string s;
  for (size_t i = 0; i < b.size(); i++) s += (i ? "," : "") + std::to_string(b[i]);
  return s.empty() ? "0" : s;
}
string c_string(const string &s) {
  string r = "\"";
  for (unsigned char c : s) {
    char b[8];
    if (c == '"' || c == '\\' || c < 0x20 || c >= 0x7f) { std::snprintf(b, sizeof b, "\\%03o", c); r += b; }
    else r += static_cast<char>(c);
  }
  return r + "\"";
}

int run(const Input &in) {
  Module m;
  m.half_floats = !in.half_bits;
  if (!in.header.empty()) {
    std::ifstream f(in.header);
    if (!f) throw BadIR("cannot read " + in.header);
    std::ostringstream ss;
    ss << f.rdbuf();
    const string h = ss.str();
    // a function's name, also where a macro makes it: nfc_NAME( and NFC_X(NAME,
    for (size_t p = 0; (p = h.find("nfc_", p)) != string::npos;) {
      size_t e = p + 4;
      while (e < h.size() && (isalnum(static_cast<unsigned char>(h[e])) || h[e] == '_')) e++;
      if (e < h.size() && h[e] == '(') m.known.insert(h.substr(p, e - p));
      p = e;
    }
    for (size_t p = 0; (p = h.find("NFC_", p)) != string::npos;) {
      size_t e = h.find('(', p);
      if (e == string::npos) break;
      size_t q = e + 1;
      while (q < h.size() && (isalnum(static_cast<unsigned char>(h[q])) || h[q] == '_')) q++;
      if (q < h.size() && h[q] == ',' && q > e + 1) {
        const string macro = h.substr(p, e - p), n = h.substr(e + 1, q - e - 1);
        if (macro == "NFC_ATOMIC") for (const char *o : {"add", "and", "or", "xor", "exch", "cas", "max", "min"}) m.known.insert("nfc_atomic_" + string(o) + "_" + n);
        else if (macro == "NFC_REDUCE") m.known.insert("nfc_reduce_" + n);
        else m.known.insert("nfc_" + n);
      }
      p = e;
    }
  }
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
    if (h == "global") {
      // what a global's initializer names. A virtual table's type information is left out (a null word): nothing of a kernel
      // reads it, and it leads to the C++ library's own tables.
      const string &g = at(f, 1).text;
      std::function<void(const Node &)> walk = [&](const Node &x) {
        if (is_sym(x, '&') || (is_sym(x, '@') && !(g.rfind("_ZTV", 0) == 0 && x.text.rfind("_ZTI", 0) == 0))) refs[g].insert(x.text);
        for (const Node &c : x.items) walk(c);
      };
      for (size_t i = 5; i < f.items.size(); i++) if (head_of(f.items[i]) == "init") walk(f.items[i]);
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
  std::ostringstream tables;
  int ntab = 0;
  struct AddrTable { string name, var; ll size = 0; std::vector<uint8_t> bytes; std::vector<const Node *> addrs; string decl, def; };
  std::vector<AddrTable> atabs;
  std::map<string, string> all_strings;   // every string of the module, for the globals that are initialized from one
  for (const Node &f : forms)
    if (head_of(f) == "data" && f.items.size() > 3 && head_of(at(f, 3)) == "string") all_strings[at(f, 1).text] = at(at(f, 3), 1).text;
  for (const Node &f : forms) {
    const string &h = head_of(f);
    if (h == "data" && live.count(at(f, 1).text)) {
      const Node &c = at(f, 3);
      if (head_of(c) != "string") throw Refused("data " + at(f, 1).text);
      Data d;
      d.sp = Const;
      d.var = "c" + num(ntab++);
      d.size = static_cast<ll>(at(c, 1).text.size()) + 1;
      tables << "static const u8 " << d.var << "[] = " << c_string(at(c, 1).text) << ";\n";
      m.data[at(f, 1).text] = d;
      m.strings[at(f, 1).text] = at(c, 1).text;
      continue;
    }
    if (h != "global" || (!live.count(at(f, 1).text) && !in.vars.count(at(f, 1).text))) continue;
    const string &name = at(f, 1).text;
    Data d;
    d.size = int_of(at(f, 3));
    d.align = std::max(1LL, int_of(at(f, 4)));
    string link;
    const Node *init = nullptr;
    for (size_t i = 5; i < f.items.size(); i++) {
      const string &g = head_of(f.items[i]);
      if (link.empty() && (g == "static" || g == "weak" || g == "extern")) link = g;
      if (g == "init") init = &f.items[i];
    }
    if (link == "extern") throw Refused("global " + name + " is extern");
    const bool cst = head_of(at(f, 2)) == "const";
    std::vector<const Node *> addrs;
    auto b = init_bytes(init, d.size, &addrs, &all_strings);
    if (!b) throw Refused("the initializer of global " + name);
    if (!addrs.empty()) {
      // a constant table with addresses: a struct of its words, which the C compiler fills in
      if (!cst || in.vars.count(name)) throw Refused("the initializer of global " + name + ": addresses in a variable");
      d.sp = Const;
      const string v = "c" + num(ntab++);
      d.var = "&" + v;
      atabs.push_back(AddrTable{name, v, d.size, *b, addrs, "", ""});
      std::set<string> seen, &fns = m.table_fns[name];
      std::vector<string> go(refs[name].begin(), refs[name].end());
      while (!go.empty()) {
        const string r = go.back();
        go.pop_back();
        if (!seen.insert(r).second) continue;
        if (by_name.count(r)) fns.insert(r);
        else for (const string &c : refs[r]) go.push_back(c);
      }
      m.data[name] = d;
      continue;
    }
    const bool zero = std::all_of(b->begin(), b->end(), [](uint8_t c) { return c == 0; });
    if (!in.vars.count(name)) {
      if (zero && !cst && (link == "static" || (link == "weak" && name.rfind("_ZZ", 0) == 0))) d.sp = Shared;
      else if (cst || (link == "static" && !zero)) d.sp = Const;
    }
    if (d.sp == Shared) {
      const ll al = std::max(4LL, d.align);
      d.off = (m.shared_size + al - 1) / al * al;
      m.shared_size = d.off + d.size;
    } else if (d.sp == Const) {
      d.var = "c" + num(ntab++);
      tables << "static const _Alignas(" << std::min(64LL, std::max(4LL, d.align)) << ") u8 " << d.var << "[" << std::max(1LL, d.size) << "] = {" << byte_list(*b) << "};\n";
    } else {
      const size_t al = static_cast<size_t>(std::max(8LL, d.align));
      m.globals.resize((m.globals.size() + al - 1) / al * al);
      d.off = static_cast<ll>(m.globals.size());
      m.globals.insert(m.globals.end(), b->begin(), b->end());
      m.vars.push_back(name);
    }
    m.data[name] = d;
  }
  // In parts, the kernels and the variables have names that no other module of a program has: a tag of the kernels' names.
  string tag;
  if (in.parts) {
    uint64_t h = 1469598103934665603ull;
    for (const string &r : roots) for (unsigned char c : r + "\n") h = (h ^ c) * 1099511628211ull;
    char t[32];
    std::snprintf(t, sizeof t, "m%016llx_", static_cast<unsigned long long>(h));
    tag = t;
    m.split = true;
    m.gname = tag + "globals";
  }
  int nfn = 0;
  for (const string &n : order) {
    if (!live.count(n)) continue;
    auto f = std::make_unique<Fn>(m, *by_name[n]);
    f->kernel = std::find(roots.begin(), roots.end(), n) != roots.end();
    f->cname = (f->kernel ? tag : string()) + "f" + num(nfn++) + "_" + Fn::clean(n).substr(0, 48);
    m.fns[n] = std::move(f);
  }
  for (auto &f : m.fns) f.second->read();
  // the tables with addresses, now that the functions have their names
  std::map<string, AddrTable *> atab_of;
  for (AddrTable &t : atabs) {
    atab_of[t.name] = &t;
    std::map<ll, string> at_off;
    for (const Node *a : t.addrs) {
      const ll off = int_of(at(*a, 1)), add = int_of(at(*a, 4));
      const Ty ty = parse_type(&at(*a, 2));
      const Node &sym = at(*a, 3);
      if (off < 0 || off % 8 || off + 8 > t.size || size_of(ty) != 8) throw Refused("the initializer of global " + t.name + ": an address at offset " + num(off));
      string e;
      if (is_sym(sym, '&')) {
        auto it = m.fns.find(sym.text);
        if (it == m.fns.end() || it->second->kernel || add) throw Refused("the address of function " + sym.text + " in global " + t.name);
        e = "(const void *)" + it->second->cname;
      } else if (is_sym(sym, '@') && t.name.rfind("_ZTV", 0) == 0 && sym.text.rfind("_ZTI", 0) == 0) {
        e = "0";
      } else if (is_sym(sym, '@')) {
        auto it = m.data.find(sym.text);
        if (it == m.data.end() || it->second.sp == Shared) throw Refused("the address of " + sym.text + " in global " + t.name);
        e = it->second.sp == Const ? "(const void *)((const u8 *)" + it->second.var + " + " + num(add) + ")"
                                   : "(const void *)(" + m.gname + " + " + num(it->second.off + add) + ")";
      } else {
        throw Refused("the initializer of global " + t.name);
      }
      at_off[off] = e;
    }
    string members, values;
    for (ll o = 0; o < t.size;) {
      if (auto it = at_off.find(o); it != at_off.end()) {
        members += " nfc_aw a" + num(o) + ";";
        values += string(values.empty() ? "" : ", ") + "{" + it->second + "}";
        o += 8;
        continue;
      }
      auto nx = at_off.upper_bound(o);
      const ll e = nx == at_off.end() ? t.size : nx->first;
      members += " u8 b" + num(o) + "[" + num(e - o) + "];";
      values += string(values.empty() ? "" : ", ") + "{" + byte_list(std::vector<uint8_t>(t.bytes.begin() + o, t.bytes.begin() + e)) + "}";
      o = e;
    }
    t.decl = "static const struct " + t.var + "_t {" + members + " } " + t.var + ";\n";
    t.def = "static const struct " + t.var + "_t " + t.var + " = {" + values + "};\n";
  }
  // (a word that holds an address: 8 bytes on a 32-bit DSP too, the upper ones zero)
  const string aw = atabs.empty() ? "" : "typedef struct { const void *p;\n#if __SIZEOF_POINTER__ == 4\n  u32 hi;\n#endif\n} __attribute__((aligned(8))) nfc_aw;\n";
  // the tables a set of functions needs, with those the tables name
  auto tables_of = [&](const std::set<string> &fns, bool all) {
    std::set<string> need;
    std::vector<string> go;
    if (all) for (const AddrTable &t : atabs) need.insert(t.name);
    else for (const string &n : fns) for (const string &t : m.fns[n]->tables) go.push_back(t);
    while (!go.empty()) {
      const string r = go.back();
      go.pop_back();
      if (!atab_of.count(r) || !need.insert(r).second) continue;
      for (const string &c : refs[r]) go.push_back(c);
    }
    string text;
    for (const AddrTable &t : atabs) if (need.count(t.name)) text += t.decl;
    for (const AddrTable &t : atabs) if (need.count(t.name)) text += t.def;
    return text;
  };
  for (auto &f : m.fns)
    if (f.second->callees.count("__nfcxx_dynshared_addr")) m.dyn = true;
  // what a kernel reaches: whether it waits, and the deepest chain of frames
  std::map<string, std::pair<bool, ll>> reach;
  std::set<string> on;
  std::function<std::pair<bool, ll>(const string &)> visit = [&](const string &n) -> std::pair<bool, ll> {
    auto it = m.fns.find(n);
    if (it == m.fns.end()) return {false, 0};
    if (auto r = reach.find(n); r != reach.end()) return r->second;
    if (!on.insert(n).second) return {false, 1 << 20};   // recursion: a megabyte
    bool sync = it->second->sync;
    ll deep = 0;
    for (const string &c : it->second->callees) {
      const auto r = visit(c);
      sync = sync || r.first;
      deep = std::max(deep, r.second);
    }
    on.erase(n);
    return reach[n] = {sync, deep + it->second->frame};
  };

  std::ofstream o(in.out);
  if (!o) throw BadIR("cannot write " + in.out);
  o << "// generated by pathb-c-emit\n#include \"kernel_rt.h\"\n";
  o << (in.parts ? "__attribute__((visibility(\"hidden\"))) " : "static ") << "_Alignas(64) u8 " << m.gname << "[" << std::max<size_t>(8, m.globals.size()) << "] = {"
    << byte_list(m.globals) << "};\n";
  if (!in.parts) {
    o << tables.str() << aw;
    for (const string &n : order) if (m.fns.count(n)) o << m.fns[n]->signature() << ";\n";
    o << tables_of({}, true);
    for (const string &n : order) if (m.fns.count(n)) o << m.fns[n]->compile();
  } else {
    // FILE.c.K.c for kernel K, with the functions it reaches; FILE.c.parts and FILE.c.objs name them and their objects, a line each
    std::ofstream list(in.out + ".parts"), objs(in.out + ".objs");
    for (size_t k = 0; k < roots.size(); k++) {
      std::set<string> need;
      std::vector<string> todo2 = {roots[k]};
      while (!todo2.empty()) {
        const string n = todo2.back();
        todo2.pop_back();
        if (!m.fns.count(n) || !need.insert(n).second) continue;
        for (const string &c : m.fns[n]->callees) todo2.push_back(c);
      }
      const string file = in.out + "." + num(static_cast<ll>(k)) + ".c";
      std::ofstream q(file);
      if (!q) throw BadIR("cannot write " + file);
      q << "// generated by pathb-c-emit\n#include \"kernel_rt.h\"\nextern u8 " << m.gname << "[] __attribute__((visibility(\"hidden\")));\n" << tables.str() << aw;
      for (const string &n : order) if (need.count(n)) q << m.fns[n]->signature() << ";\n";
      q << tables_of(need, false);
      for (const string &n : order) if (need.count(n)) q << m.fns[n]->compile();
      list << file << "\n";
      objs << file << ".o\n";
      o << m.fns[roots[k]]->signature() << ";\n";
    }
  }
  const ll dyn = (m.shared_size + 15) / 16 * 16;
  for (size_t i = 0; i < roots.size(); i++) {
    const Fn &f = *m.fns.at(roots[i]);
    o << "static const u32 nfc_p" << i << "[] = {";
    for (const Param &p : f.params) o << p.off << "," << p.size << ",";
    o << "0};\n";
  }
  o << "static const nfc_kernel nfc_k[] = {\n";
  for (size_t i = 0; i < roots.size(); i++) {
    const Fn &f = *m.fns.at(roots[i]);
    const auto r = visit(roots[i]);
    o << "  {" << c_string(roots[i]) << ", " << f.cname << ", " << f.args_size() << ", " << (m.dyn ? dyn : m.shared_size) << ", "
      << (r.first ? 1 : 0) + (m.dyn ? 2 : 0) << ", " << std::min<ll>(r.second, 64 << 20) << ", " << f.params.size() << ", nfc_p" << i << "},\n";
  }
  o << "};\nstatic const nfc_var nfc_v[] = {\n";
  for (const string &v : m.vars) o << "  {" << c_string(v) << ", " << m.data[v].off << ", " << m.data[v].size << "},\n";
  o << "  {0, 0, 0}};\n";
  o << "NFC_TABLE const nfc_module nfc_module_table = {NFC_MAGIC, " << roots.size() << ", nfc_k, " << m.vars.size() << ", nfc_v, " << m.gname << ", "
    << m.globals.size() << ", nfc_work_size, nfc_run_blocks};\n";
  // where several modules are linked into one program, it finds them here
  o << "static const nfc_module *const nfc_module_ref __attribute__((used, section(\"nfc_modules\"))) = &nfc_module_table;\n";
  return o ? 0 : 1;
}

// --pack: the image that lib/cuda/cpu/runtime.cpp loads. "NFCXXCK1", the lengths of the text and of the shared object as 8 bytes
// each, the text ("arch NAME"), the shared object.
int pack(const string &image, const string &arch, const string &so) {
  std::ifstream f(so, std::ios::binary);
  if (!f) { std::cerr << "pathb-c-emit: cannot read " << so << "\n"; return 1; }
  std::ostringstream ss;
  ss << f.rdbuf();
  const string code = ss.str();
  string text = "arch " + arch + "\n";
  text.resize((text.size() + 7) / 8 * 8, '\n');
  const uint64_t n = text.size(), size = code.size();
  std::ofstream o(image, std::ios::binary);
  o << "NFCXXCK1";
  o.write(reinterpret_cast<const char *>(&n), 8);
  o.write(reinterpret_cast<const char *>(&size), 8);
  o << text << code;
  o.close();
  return o ? 0 : 1;
}

}  // namespace

int main(int argc, char **argv) {
  Input in;
  string path, image, arch;
  for (int i = 1; i < argc; i++) {
    const string a = argv[i];
    if (a.rfind("--kernel-ir=", 0) == 0) in.kernels.push_back("=" + a.substr(12));
    else if (a.rfind("--kernel=", 0) == 0) in.kernels.push_back(a.substr(9));
    else if (a.rfind("--kernels=", 0) == 0) { std::ifstream f(a.substr(10)); for (string l; std::getline(f, l);) if (!l.empty()) in.kernels.push_back(l); }
    else if (a.rfind("--var=", 0) == 0) in.vars.insert(a.substr(6));
    else if (a.rfind("--out=", 0) == 0) in.out = a.substr(6);
    else if (a.rfind("--header=", 0) == 0) in.header = a.substr(9);
    else if (a == "--parts") in.parts = true;
    else if (a == "--half-bits") in.half_bits = true;
    else if (a.rfind("--pack=", 0) == 0) image = a.substr(7);
    else if (a.rfind("--arch=", 0) == 0) arch = a.substr(7);
    else if (a.rfind("--", 0) == 0) { std::cerr << "pathb-c-emit: unknown option " << a << "\n"; return 1; }
    else path = a;
  }
  if (!image.empty()) {
    if (path.empty() || arch.empty()) { std::cerr << "usage: pathb-c-emit --pack=IMAGE --arch=NAME FILE.so\n"; return 1; }
    return pack(image, arch, path);
  }
  if (path.empty() || in.out.empty() || in.kernels.empty()) {
    std::cerr << "usage: pathb-c-emit [--header=nfcxx_kernel.h] --kernel=NAME... [--var=NAME]... --out=FILE.c FILE.ir\n";
    return 1;
  }
  std::ifstream f(path, std::ios::binary);
  if (!f) { std::cerr << "pathb-c-emit: cannot read " << path << "\n"; return 1; }
  std::ostringstream ss;
  ss << f.rdbuf();
  in.src = ss.str();
  try {
    return run(in);
  } catch (const Refused &e) {
    std::cerr << "refused: " << e.text << "\n";
    return 3;
  } catch (const BadIR &e) {
    std::cerr << "error: " << e.text << "\n";
    return 1;
  }
}
