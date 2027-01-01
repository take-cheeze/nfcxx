// One function of the module: scripts/pathb-ptx-emit.rb's class Fn from setup to text (the statements, the calls of the
// module's functions, printf, the builtins that are not in lower_call.cpp). Each function is the Ruby one of the same
// name, with the same order of fresh registers and emitted lines, so the PTX text is the same.
#include <tuple>
#include "emit_fn.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <unordered_map>
#include <utility>

#include "tables.inc"

static bool fold_int_op(const Node &rhs, const std::function<bool(const Node &, long long &)> &val, long long &out);
static bool fold_int_cmp(const Node &rhs, const std::function<bool(const Node &, long long &)> &val, long long &out);
static bool int_literal_of(const Node &rhs, long long &out);

// What taken_path asks about the code before it: the constant of a register or literal, the constant (and size) a slot
// holds, and whether a slot's address is taken or a register is changed by a set (neither has a known value).
struct PathFacts {
  std::function<bool(const Node &, long long &)> reg;
  std::function<bool(const std::string &, long long &, long long &)> slot;
  std::function<bool(const std::string &)> taken;
  std::function<bool(const std::string &)> set_target;
};
static bool taken_path(const Node &x, const PathFacts &facts, std::vector<const Node *> &out);

namespace {

// The head atom of a non-empty list, or "" (the Ruby's head_of, which is nil there).
const std::string &head_of(const Node &x) {
  static const std::string none;
  if (x.kind != Node::List || x.items.empty() || x.items[0].kind != Node::Atom) return none;
  return x.items[0].text;
}

// x[i] of a list, or a static empty atom when out of range (the Ruby's nil).
const Node &at(const Node &x, size_t i) {
  static const Node none;
  return i < x.items.size() ? x.items[i] : none;
}

// Whether x[i] is the atom text (the Ruby's x[i] == "text").
bool atom_is(const Node &x, size_t i, const std::string &text) {
  const Node &a = at(x, i);
  return a.kind == Node::Atom && a.text == text;
}

// Whether the statements under x (null: none) define a label (a goto may reach them).
bool defines_label(const Node *x) {
  if (!x) return false;
  if (head_of(*x) == "label") return true;
  for (const Node &c : x->items)
    if (defines_label(&c)) return true;
  return false;
}

// Whether x names the slot $slot anywhere.
bool names_slot(const Node &x, const std::string &slot) {
  if (x.kind == Node::Sym) return x.sig == '$' && x.text == slot;
  for (const Node &c : x.items)
    if (names_slot(c, slot)) return true;
  return false;
}

// Whether x may leave the straight path or be entered from elsewhere: a break, continue, goto, return, label or switch.
bool has_jump(const Node &x) {
  const std::string &h = head_of(x);
  if (h == "break" || h == "continue" || h == "goto" || h == "return" || h == "label" || h == "switch") return true;
  for (const Node &c : x.items)
    if (has_jump(c)) return true;
  return false;
}

// The statement x after a store of a pointer to $slot (a slot whose address is not taken): 1 when x stores a pointer to
// the slot on every path through it before anything reads the slot (the earlier store is dead: no load sees its value),
// 0 when x may read the slot or leave the straight path, -1 when it does neither (the next statement decides).
// llama.cpp's mul_mat_vec_q sets vgate = nullptr and then vgate = fusion.gate: the null is never read.
int slot_overwritten(const Node &x, const std::string &slot) {
  const std::string &h = head_of(x);
  if (h == "store" && x.items.size() == 4 && x.items[2].kind == Node::Sym && x.items[2].sig == '$' &&
      x.items[2].text == slot)
    return !names_slot(x.items[3], slot) && parse_type(&x.items[1]).kind == "ptr" ? 1 : 0;
  if (h == "block") {
    for (size_t i = 1; i < x.items.size(); i++)
      if (const int r = slot_overwritten(x.items[i], slot); r >= 0) return r;
    return -1;
  }
  if (names_slot(x, slot)) return 0;
  if (h == "let" || h == "set" || h == "store" || h == "eval" || h == "nonnull" || h == "bounds" || h == "loc" ||
      h == "likely" || h == "unlikely")
    return -1;
  if (h == "if" && !has_jump(x)) return -1;
  return 0;
}

// The slots under x whose address is taken (named anywhere but as the address of a load or store: an offset, a cast,
// a call's argument, a copy), and the slots a store under x writes. A slot whose address is not taken changes only by
// its stores, so the constant a store puts in it is what a load reads until the next store or a join of paths.
void slot_facts(const Node &x, std::unordered_set<std::string> *taken, std::unordered_set<std::string> *stored) {
  if (x.kind == Node::Sym && x.sig == '$') {
    if (taken) taken->insert(x.text);
    return;
  }
  if (x.kind != Node::List) return;
  const std::string h = head_of(x);
  const bool access = (h == "load" && x.items.size() == 3) || (h == "store" && x.items.size() == 4);
  if (stored && h == "store" && x.items.size() == 4 && x.items[2].kind == Node::Sym && x.items[2].sig == '$')
    stored->insert(x.items[2].text);
  for (size_t i = 0; i < x.items.size(); i++) {
    if (access && i == 2 && x.items[i].kind == Node::Sym && x.items[i].sig == '$') continue;
    slot_facts(x.items[i], taken, stored);
  }
}

// The slot constants known on both of two paths that join.
std::map<std::string, std::pair<long long, long long>> meet(const std::map<std::string, std::pair<long long, long long>> &a,
                                                          const std::map<std::string, std::pair<long long, long long>> &b) {
  std::map<std::string, std::pair<long long, long long>> r;
  for (const auto &[k, v] : a)
    if (auto it = b.find(k); it != b.end() && it->second == v) r.emplace(k, v);
  return r;
}

// The slot constants known at the head of a loop (or a switch's arms): those of the entry that nothing under x stores.
std::map<std::string, std::pair<long long, long long>> unstored(std::map<std::string, std::pair<long long, long long>> known,
                                                              const Node &x) {
  if (known.empty()) return known;
  std::unordered_set<std::string> stored;
  slot_facts(x, nullptr, &stored);
  for (const std::string &s : stored) known.erase(s);
  return known;
}

// The forms of x from index i on (the Ruby's x[i..-1] or []).
std::vector<Node> tail(const Node &x, size_t i) {
  if (i >= x.items.size()) return {};
  return std::vector<Node>(x.items.begin() + static_cast<long>(i), x.items.end());
}

bool same_ty(const Ty &a, const Ty &b) {
  return a.kind == b.kind && a.size == b.size && a.is_signed == b.is_signed && a.is_bool == b.is_bool;
}

template <typename Entry>
const Entry *find_entry(const Entry *table, size_t n, const std::string &key) {
  for (size_t i = 0; i < n; i++)
    if (key == table[i].key) return &table[i];
  return nullptr;
}

// Whether a slot of type slot can live in a register with the value of an access of type t: a 4- or 8-byte integer
// (not a bool), a pointer or a float, the same type on both sides.
bool register_slot_type(const Ty &t) {
  if (t.kind == "ptr") return true;
  // a narrow integer is held as its canonical 32-bit value (every operation canonicalizes its result)
  // a bool is a 32-bit 0 or 1 in its register (a predicate where it is used; see FnCtx::memory and store_stmt)
  if (t.kind == "int") return t.is_bool || t.size == 1 || t.size == 2 || t.size == 4 || t.size == 8;
  if (t.kind == "float") return t.size == 4 || t.size == 8;
  return false;
}

// The slot operands ($name) in x, and those that are the whole address of a load or store of the slot's type.
// Whether the output of type t of an inline asm can be written to the register of a slot of type slot: the same type, not
// a bool; an integer of 2 bytes is extended to its canonical value there.
bool asm_output_fits(const Ty &t, const Ty &slot) {
  return !t.is_bool && t.kind == slot.kind && t.is_bool == slot.is_bool && t.is_signed == slot.is_signed && type_size(t) == type_size(slot) &&
         type_size(t) >= 2;
}

void count_slot_uses(const Node &x, std::map<std::string, int> &all, std::map<std::string, int> &whole,
                     const std::map<std::string, Ty> &types) {
  if (x.kind == Node::Sym && x.sig == '$') all[x.text]++;
  std::string h = head_of(x);
  if ((h == "load" || h == "store") && x.items.size() >= 3) {
    const Node &addr = x.items[2];
    auto it = addr.kind == Node::Sym && addr.sig == '$' ? types.find(addr.text) : types.end();
    if (it != types.end()) {
      try {
        Ty t = parse_type(&x.items[1]);
        // (another type of the same 4 or 8 bytes too, a float written and read as its bits: the register moves as bits)
        const bool bits = type_size(t) == type_size(it->second) && type_size(t) >= 4 && !t.is_bool && !it->second.is_bool &&
                          register_slot_type(t) && register_slot_type(it->second);
        if (bits || (t.kind == it->second.kind && t.size == it->second.size && t.is_bool == it->second.is_bool)) whole[addr.text]++;
      } catch (const Refused &) {
        // not the slot's type: the access stays a use of the address, and the slot is not promoted
      }
    }
  }
  // the output of an inline asm (rcp.approx's result, a select's): a store of the whole slot, after it was read for "+r"
  if (h == "opnd" && x.items.size() == 4 && x.items[1].text != "in" && x.items[2].kind == Node::Sym && x.items[2].sig == '$') {
    if (auto it = types.find(x.items[2].text); it != types.end()) {
      try {
        if (asm_output_fits(parse_type(&x.items[3]), it->second)) whole[x.items[2].text]++;
      } catch (const Refused &) {
      }
    }
  }
  for (const Node &c : x.items) count_slot_uses(c, all, whole, types);
}

// (load T $name): a load of the named slot.
bool is_load_of(const Node &x, const std::string &name) {
  return head_of(x) == "load" && x.items.size() == 3 && x.items[2].kind == Node::Sym && x.items[2].sig == '$' &&
         x.items[2].text == name;
}

// (const T N) with an integer N (and T an integer type): its value.
bool is_const_int(const Node &x, long long *v) {
  if (head_of(x) != "const" || x.items.size() != 3 || x.items[1].kind != Node::Atom) return false;
  *v = static_cast<long long>(as_int(&x.items[2]));
  return true;
}

// (call void &CTOR ATOM): the call of an array element's constructor that __cxa_vec_ctor stands for, with the element's
// address in ATOM (Fn::vec_ctor and scan_aliases make the same calls)
Node vec_ctor_call(const std::string &ctor, const std::string &atom) {
  Node call, sym, arg, ty;
  call.kind = Node::List;
  Node head;
  head.text = "call";
  ty.text = "void";
  sym.kind = Node::Sym;
  sym.sig = '&';
  sym.text = ctor;
  arg.text = atom;
  call.items = {head, ty, sym, arg};
  return call;
}

// The constructor function of a __cxa_vec_ctor call: its fourth argument, a function symbol or a register holding one
// (fn_values: the registers let to a function's address), or "" when it is neither.
std::string vec_ctor_fn(const Node &x, const std::map<std::string, std::string> &fn_values) {
  if (x.items.size() != 8) return "";
  const Node &cn = x.items[6];
  if (cn.kind == Node::Sym && cn.sig == '&') return cn.text;
  auto it = fn_values.find(cn.text);
  return it == fn_values.end() ? "" : it->second;
}

// Whether an unrolled body x leaves the copies as they are: no return; the counter is only read (a load), never stored
// or addressed; no name in atoms (the registers of the test, which the copies do not compute). A break or continue of
// the loop itself (outside the loops and switches the body contains) sets *exits: the copies then branch to the end or
// to the next copy (Fn::unroll_loop).
bool unroll_safe(const Node &x, const std::string &name, const std::vector<std::string> &atoms, int depth, bool *exits) {
  std::string h = head_of(x);
  // a goto and a label are allowed: unroll_plan checks that the body's gotos stay in it, and each copy gets its own labels
  if (h == "return") return false;
  if ((h == "break" || h == "continue") && depth == 0) {
    *exits = true;
    return true;
  }
  if (is_load_of(x, name)) return true;
  if (x.kind == Node::Sym && x.sig == '$' && x.text == name) return false;
  if (x.kind == Node::Atom && std::find(atoms.begin(), atoms.end(), x.text) != atoms.end()) return false;
  int d = depth + (h == "loop" || h == "switch" ? 1 : 0);
  for (const Node &c : x.items)
    if (!unroll_safe(c, name, atoms, d, exits)) return false;
  return true;
}

// The trip count of an unrolled loop is at most this; a longer one stays a loop.
constexpr size_t kMaxUnroll = 32;

// The register atoms (%N) of x, not counting the names its lets define.
void count_reg_atoms(const Node &x, std::map<std::string, int> &uses) {
  if (x.kind == Node::Atom && !x.text.empty() && x.text[0] == '%') uses[x.text]++;
  bool let = head_of(x) == "let";
  for (size_t i = 0; i < x.items.size(); i++)
    if (!(let && i == 1)) count_reg_atoms(x.items[i], uses);
}

// The loads whose address is a register, and the offset lets: (let X (ptr T) (offset BASE K)) gives offset_of[X] = BASE.
void count_addr_uses(const Node &x, std::map<std::string, int> &loads, std::map<std::string, std::string> &offset_of) {
  std::string h = head_of(x);
  if (h == "load" && x.items.size() == 3 && x.items[2].kind == Node::Atom) loads[x.items[2].text]++;
  if (h == "let" && x.items.size() == 4 && head_of(x.items[3]) == "offset" && x.items[3].items.size() == 3 &&
      x.items[3].items[1].kind == Node::Atom)
    offset_of[x.items[1].text] = x.items[3].items[1].text;
  for (const Node &c : x.items) count_addr_uses(c, loads, offset_of);
}

// Whether the body only reads through register reg: every use of it is a load's address or the base of an offset whose
// result is itself only a load's address.
bool reads_only(const std::vector<const Node *> &body, const std::string &reg) {
  std::map<std::string, int> uses, loads;
  std::map<std::string, std::string> offset_of;
  for (const Node *s : body) {
    count_reg_atoms(*s, uses);
    count_addr_uses(*s, loads, offset_of);
  }
  int offsets = 0;
  for (const auto &[x, base] : offset_of) {
    if (base != reg) continue;
    if (uses[x] != loads[x]) return false;
    offsets++;
  }
  return uses[reg] == loads[reg] + offsets;
}

// The inlined bodies nested in one another (--inline=device): a call past this depth stays a call.
// (--inline-depth=N, g_inline_depth: each level multiplies the copies, and ptxas needs memory and time that grow faster
// than the module does)

// How many small callees (Fn::small_callee) nest past the depth limit.
constexpr int kSmallDepth = 8;

// The half-precision helpers (the __nfcxx_half and __nfcxx_half2 functions: constructors, conversions, operators) are
// inlined at any depth: they sit under the flash kernel's call chain, past the depth limit, and their calls cost more than
// their bodies in the static count (a call is a frame and an ABI move each time).
bool always_inline(const std::string &name) {
  return name.find("__nfcxx_half") != std::string::npos;
}

// A special register name of the GPU (tid.x, ctaid.y, ...): the Ruby's special_register?.
bool special_register(const std::string &name) {
  size_t dot = name.find('.');
  if (dot == std::string::npos || name.find('.', dot + 1) != std::string::npos) return false;
  std::string a = name.substr(0, dot), b = name.substr(dot + 1);
  return (a == "tid" || a == "ctaid" || a == "ntid" || a == "nctaid") && (b == "x" || b == "y" || b == "z");
}

// Whether a form has a printf call of the printf symbol anywhere (the Ruby's contains_printf?).
bool contains_printf(const Node &f) {
  if (f.kind != Node::List) return false;
  if (head_of(f) == "call" && f.items.size() > 2 && f.items[2].kind == Node::Sym && f.items[2].sig == '&' &&
      f.items[2].text == "printf")
    return true;
  for (const Node &c : f.items)
    if (contains_printf(c)) return true;
  return false;
}

// The pieces of a copy of an aggregate (a byval parameter or argument, or an sret result): (offset, width) pairs, each as
// wide as the alignment allows (8, 4, 2 or 1 bytes) and at an offset that is a multiple of its width. Each piece is one
// ld and one st, as nvcc's struct parameters are moved (the parameter array is aligned to the struct's alignment).
std::vector<std::pair<long long, int>> agg_pieces(long long size, long long align) {
  std::vector<std::pair<long long, int>> out;
  for (long long off = 0; off < size;) {
    int w = 8;
    while (w > 1 && (w > align || off % w != 0 || off + w > size)) w /= 2;
    out.push_back({off, w});
    off += w;
  }
  return out;
}

// The register class of a copy piece of width w (bytes): a 16-bit piece is a .b16 register, the others .b32 or .b64.
std::string piece_reg(int w) { return w == 8 ? "rd" : w == 2 ? "h" : "r"; }

// The access type of a copy piece of width w: loads are unsigned (zero-extended), stores are untyped bits.
std::string piece_load(int w) { return "u" + std::to_string(w * 8); }
std::string piece_store(int w) { return "b" + std::to_string(w * 8); }

}  // namespace

std::map<std::string, AggShape> abi_shapes(const std::vector<Node> &forms) {
  std::map<std::string, AggShape> out;
  for (const Node &f : forms) {
    if (head_of(f) != "abi-type") continue;
    if (f.items.size() < 4 || f.items[1].kind != Node::Str) throw BadIR("abi-type form " + form_text(f));
    AggShape sh;
    sh.size = static_cast<long long>(as_int(&f.items[2]));
    sh.align = static_cast<long long>(as_int(&f.items[3]));
    sh.empty = f.items.size() == 5 && head_of(f.items[4]) == "empty";
    out[f.items[1].text] = sh;
  }
  return out;
}

Fn::Fn(std::string name, size_t index, Loader load) : load_(std::move(load)), index_(index), name_(std::move(name)) {}

AggShape Fn::aggregate(const Node &type) const {
  // A const-qualified struct passes the same bytes: (const (struct NAME)) is the struct.
  const Node &t = head_of(type) == "const" && type.items.size() == 2 ? type.items[1] : type;
  std::string h = head_of(t);
  if (!((h == "struct" || h == "union") && t.items.size() == 2 && t.items[1].kind == Node::Str))
    throw Refused("aggregate form " + form_text(type));
  const std::string &name = t.items[1].text;
  if (!aggs) throw Refused(h + " " + name + " passed by value (the module has no (abi-type) forms)");
  auto it = aggs->find(name);
  if (it == aggs->end()) throw Refused(h + " " + name + " has no (abi-type) form");
  if (it->second.size <= 0 || it->second.align <= 0) throw Refused(h + " " + name + " has no size");
  if (it->second.empty) return it->second;
  return it->second;
}

long long Fn::alloc_frame(long long size, long long align) {
  if (align < 1) align = 1;
  frame_align_ = std::max(frame_align_, align);
  frame_ = (frame_ + align - 1) / align * align;
  long long off = frame_;
  frame_ += size;
  return off;
}

int Fn::alloc_slot(const std::string &name) {
  auto sz = slot_sizes_.find(name);
  auto al = slot_aligns_.find(name);
  if (sz == slot_sizes_.end() || al == slot_aligns_.end()) throw BadIR("slot " + name + " has no size");
  const int off = static_cast<int>(alloc_frame(sz->second, al->second));
  if (inline_callee_) inline_slot_off_[inline_callee_][name] = off;
  return off;
}

void Fn::release() {
  body_.clear();
  form_.reset();
  lines.clear();
  lines.shrink_to_fit();
  prologue_.clear();
  prologue_.shrink_to_fit();
}

void Fn::label(const std::string &l) {
  lines.push_back(l + ":");
  // a label is where paths meet (an else, the end of an if, a loop's head and exit): what a slot held on one path (a value
  // plus a constant, see add_regs) is forgotten. A let's register is set once, so its facts hold past it.
  for (const std::string &r : add_slot_regs) add_regs.erase(r);
  add_slot_regs.clear();
  // (the parts computed before the label may not be on the other paths)
  wide_memo.clear();
  row_steps.clear();
  label_epoch++;
}

std::string Fn::named_label(const std::string &name) {
  auto it = named_labels_.find(name);
  if (it != named_labels_.end()) return it->second;
  std::string l = new_label();
  named_labels_[name] = l;
  return l;
}

// The PTX name of parameter k: the parameters are numbered as nvcc numbers them, without the sret result.
std::string Fn::param_name(size_t k) const {
  size_t n = 0;  // the PTX parameters before k: not the sret result, not a function's empty object
  for (size_t j = 0; j < k; j++)
    if (is_ptx_param(j)) n++;
  return name_ + "_param_" + std::to_string(n);
}

bool Fn::is_ptx_param(size_t k) const {
  if (sret && k == 0) return false;
  // a kernel's empty object is the host's one byte (the argument layout of the launch); a function's is not passed
  return kernel || !(agg_params[k] && agg_params[k]->empty);
}

std::string Fn::ret_bits(const Ty &t) const {
  if (t.kind == "int" && t.is_bool) return "b32";  // 0 or 1
  return t.kind == "float" ? "f" + std::to_string(t.size * 8) : bits_type(t);
}

void Fn::setup() {
  if (setup_done_) return;
  setup_done_ = true;
  if (!form_) form_ = load_();
  body_.clear();
  bool have_ret = false;
  const Node &form = *form_;
  // Each parameter (and the hidden result) has its entry in agg_params and agg_off_, parallel to params.
  auto add_param = [this](const Ty &t, std::optional<AggShape> agg, long long off) {
    params.push_back(t);
    agg_params.push_back(agg);
    agg_off_.push_back(off);
    ro_params.push_back(false);
  };
  for (size_t i = 2; i < form.items.size(); i++) {
    const Node &f = form.items[i];
    std::string h = head_of(f);
    if (h == "ret") {
      Ty t = parse_type(&at(f, 1));
      have_ret = true;
      if (t.kind == "void") {
        ret.reset();
      } else if (kernel) {
        throw Refused("kernel " + name_ + " returns a value");
      } else {
        // a bool is returned as 0 or 1 in 32 bits, as a bool parameter is passed
        bool ok = t.kind == "ptr" || (t.kind == "int" && (t.is_bool || t.size == 1 || t.size == 2 || t.size == 4 || t.size == 8)) ||
                  (t.kind == "float" && (t.size == 4 || t.size == 8));
        if (!ok) throw Refused("function " + name_ + " returns a " + t.kind + " (scalars only)");
        ret = t;
      }
    } else if (h == "params") {
      for (size_t k = 1; k < f.items.size(); k++) {
        const Node &p = f.items[k];
        size_t kk = k - 1;
        std::string ph = head_of(p);
        if (ph == "ellipsis") throw Refused("variadic function");
        if (ph == "sret") {
          // the hidden result of a function returning a struct: a .param array of the device function (nvcc's
          // func_retval0), not a PTX parameter. The IR's register is the address of the result object, which is a
          // frame slot here and copied to func_retval0 at each return.
          if (p.items.size() != 3) throw Refused("sret form " + form_text(p));
          if (!atom_is(p, 1, "%" + std::to_string(kk))) throw BadIR("sret register must be %" + std::to_string(kk));
          if (kernel) throw Refused("kernel " + name_ + " returns a struct");
          AggShape sh = aggregate(p.items[2]);
          sret = sh;
          add_param(Ty{"ptr", -1, false, false}, sh, alloc_frame(sh.size, sh.align));
          continue;
        }
        // (param %N "name" TYPE (noalias-ro)): a `const T *__restrict__` of a CUDA device unit (be/nfcxx_ir.c)
        const bool ro = p.items.size() == 5 && head_of(p.items[4]) == "noalias-ro";
        if (!(ph == "param" && (p.items.size() == 4 || ro))) throw Refused("parameter form " + form_text(p));
        if (!atom_is(p, 1, "%" + std::to_string(kk))) throw BadIR("parameter register must be %" + std::to_string(kk));
        if (head_of(p.items[3]) == "byval") {
          // a struct or union passed by value: the caller copies its bytes into a .param array (nvcc's convention), and
          // the callee copies them into the frame (compile), so its register is the address of that copy
          // (byval TYPE) or (byval TYPE SIZE ALIGN): the front end writes the size and alignment (be/nfcxx_ir.c)
          if (p.items[3].items.size() != 2 && p.items[3].items.size() != 4) throw Refused("byval form " + form_text(p.items[3]));
          AggShape sh = aggregate(p.items[3].items[1]);
          add_param(Ty{"ptr", -1, false, false}, sh, alloc_frame(sh.size, sh.align));
          continue;
        }
        Ty t = parse_type(&p.items[3]);
        bool ok = t.kind == "ptr" || (t.kind == "int" && !t.is_bool && (t.size == 1 || t.size == 2 || t.size == 4 || t.size == 8)) ||
                  (t.kind == "int" && t.is_bool) || (t.kind == "float" && (t.size == 4 || t.size == 8));
        if (!ok) throw Refused("parameter of type " + t.kind);
        add_param(t, std::nullopt, 0);
        ro_params.back() = ro && t.kind == "ptr";
      }
    } else if (h == "static" || h == "weak" || h == "always-inline") {
      // linkage of the function: no effect on the PTX (the entry or helper is emitted the same way); __forceinline__ is for
      // the IR's inliner
    } else if (h == "slot") {
      // (slot "x" TYPE) or (slot "x" TYPE SIZE ALIGN): the explicit size and alignment are the ones of the IR's layout
      if (!(f.items.size() == 3 || f.items.size() == 5)) throw Refused("slot form " + form_text(f));
      long long size, align;
      if (f.items.size() == 5) {
        size = static_cast<long long>(as_int(&f.items[3]));
        align = static_cast<long long>(as_int(&f.items[4]));
      } else {
        size = type_size(parse_type(&f.items[2]));
        align = size;
      }
      // a slot of 16 bytes or more is 16-byte aligned: a copy that names a 16-byte type (int4, float4) moves it with one
      // vector access, and CUDA code copies local arrays of smaller elements that way (ggml_cuda_memcpy_1<16> from a
      // half2[4] in flash attention's mma kernel), which nvcc keeps in registers and never reaches the frame with
      if (size >= 16) align = std::max<long long>(align, 16);
      slots[f.items[1].text] = -1;  // placed in the frame when its address is first taken (alloc_slot)
      slot_sizes_[f.items[1].text] = size;
      slot_aligns_[f.items[1].text] = align;
      if (g_promote_slots) {
        // a slot of another type (an aggregate, say) is not a candidate, and its uses are not read as its type
        try {
          Ty t = parse_type(&f.items[2]);
          if (register_slot_type(t)) slot_types_[f.items[1].text] = t;
        } catch (const Refused &) {
        }
      }
    } else {
      body_.push_back(&f);
    }
  }
  if (!have_ret) throw BadIR("function without a return type");
  frame_ = (frame_ + 7) / 8 * 8;
}

// Whether a byval parameter of a kernel can be read in place (ld.param at its offsets) instead of from a frame copy: its
// register, and every address made from it by an offset, an element index or a bitcast, is only the address of a load, the
// source of a copy or the operand of a nonnull. Anything else (a store, a call argument, an address kept in memory) needs
// the copy.
static bool byval_param_in_place(const std::vector<const Node *> &body, const std::string &reg) {
  std::set<std::string> names = {reg};
  std::function<void(const Node &)> derive = [&](const Node &x) {
    if (head_of(x) == "let" && x.items.size() == 4 && x.items[1].kind == Node::Atom) {
      const Node &v = x.items[3];
      std::string vh = head_of(v);
      if (vh == "offset" && v.items.size() == 3 && v.items[1].kind == Node::Atom && names.count(v.items[1].text) &&
          v.items[2].kind == Node::Atom)
        names.insert(x.items[1].text);
      if (vh == "index" && v.items.size() == 4 && v.items[1].kind == Node::Atom && names.count(v.items[1].text))
        names.insert(x.items[1].text);
      if (vh == "bitcast" && v.items.size() == 3 && v.items[2].kind == Node::Atom && names.count(v.items[2].text))
        names.insert(x.items[1].text);
    }
    for (const Node &c : x.items) derive(c);
  };
  size_t before;
  do {
    before = names.size();
    for (const Node *s : body) derive(*s);
  } while (names.size() != before);
  size_t all = 0, allowed = 0;
  std::function<void(const Node &)> count = [&](const Node &x) {
    if (x.kind == Node::Atom && names.count(x.text)) all++;
    std::string h = head_of(x);
    auto named = [&](size_t i) { return x.items.size() > i && x.items[i].kind == Node::Atom && names.count(x.items[i].text); };
    if (h == "load" && x.items.size() == 3 && named(2)) allowed++;
    if (h == "nonnull" && x.items.size() == 2 && named(1)) allowed++;
    if (h == "copy" && x.items.size() >= 4 && named(3)) allowed++;   // its bytes are read
    if (h == "let" && x.items.size() == 4 && named(1)) {
      allowed++;  // the name it defines
      const Node &v = x.items[3];
      if (head_of(v) == "offset" && v.items.size() == 3 && v.items[1].kind == Node::Atom && names.count(v.items[1].text)) allowed++;
      if (head_of(v) == "index" && v.items.size() == 4 && v.items[1].kind == Node::Atom && names.count(v.items[1].text)) allowed++;
      if (head_of(v) == "bitcast" && v.items.size() == 3 && v.items[2].kind == Node::Atom && names.count(v.items[2].text)) allowed++;
    }
    for (const Node &c : x.items) count(c);
  };
  for (const Node *s : body) count(*s);
  return all == allowed;
}

// Whether a register of the body being emitted (the function's, or an inlined callee's) is the target of a set.
bool Fn::set_target(const std::string &atom) {
  // keyed by the body's first statement (body_ is swapped for an inlined callee's, so its own address is the same)
  const void *key = body_.empty() ? nullptr : static_cast<const void *>(body_.front());
  auto it = set_targets_.find(key);
  if (it == set_targets_.end() || it->second.first != body_.size()) {
    std::set<std::string> targets;
    std::function<void(const Node &)> scan = [&](const Node &x) {
      if (head_of(x) == "set" && x.items.size() >= 2 && x.items[1].kind == Node::Atom) targets.insert(x.items[1].text);
      for (const Node &c : x.items) scan(c);
    };
    for (const Node *s : body_) scan(*s);
    it = set_targets_.insert_or_assign(key, std::make_pair(body_.size(), std::move(targets))).first;
  }
  return it->second.second.count(atom) > 0;
}

bool Fn::slot_taken(const std::string &slot) {
  const void *key = body_.empty() ? nullptr : static_cast<const void *>(body_.front());
  auto it = taken_slots_.find(key);
  if (it == taken_slots_.end() || it->second.first != body_.size()) {
    std::unordered_set<std::string> taken;
    for (const Node *s : body_) slot_facts(*s, &taken, nullptr);
    it = taken_slots_.insert_or_assign(key, std::make_pair(body_.size(), std::move(taken))).first;
  }
  return it->second.second.count(slot) > 0;
}

// The state space each pointer register of the body points into, as nvcc's address-space inference finds it: a
// register made from a __shared__ object (or the dynamic shared memory) by offsets, element addresses and casts is 'S',
// one made so from a pointer parameter of a kernel (global memory, as nvcc assumes of a kernel's pointer arguments) or a
// __device__ global is 'G'. The registers and slots are followed through lets, sets and the pointer slots whose address
// is not taken (an inlined callee's by-value pointer parameters, its locals): a register or slot whose definitions all
// agree has their space; a null pointer agrees with any (nothing is accessed through it). The answer is optimistic
// (a value starts unknown and each definition can only lower it), so a loop-carried pointer keeps its space when every
// definition around the loop has it. Anything else (a pointer loaded from memory, an integer cast) is generic.
char Fn::addr_space(const std::string &atom) {
  if (!addr_spaces_) addr_facts();
  auto v = addr_spaces_->find(atom);
  return v == addr_spaces_->end() || v->second == 'X' ? 0 : v->second;
}

// Whether a pointer register of the body is never null, by the same following of lets, sets and slots as addr_space: the
// address of a slot, of a module object or function, and an offset, element address or cast of a pointer that is never
// null (C++ pointer arithmetic stays inside its object, so it never reaches null). A (nonnull) check of such a register
// cannot trap, so it is left out.
bool Fn::addr_nonnull(const std::string &atom) {
  if (!addr_spaces_) addr_facts();
  auto v = addr_nonnull_.find(atom);
  return v != addr_nonnull_.end() && v->second == 'N';
}

void Fn::addr_facts() {
  std::unordered_set<std::string> taken;
  for (const Node *s : body_) slot_facts(*s, &taken, nullptr);
  // register "%N" or slot "$name" => 0 (no definition yet) or its fact: S, G or X (space), N or X (nonnull)
  std::unordered_map<std::string, char> space_val, nonnull_val;
  // the parameters: a kernel's pointers are global (and may be null); an inlined callee's are the call's arguments
  if (inline_depth_ == 0 && kernel) {
    for (size_t k = 0; k < params.size(); k++)
      if (params[k].kind == "ptr" && !(k < agg_params.size() && agg_params[k]))
        space_val["%" + std::to_string(k)] = g_nc && k < ro_params.size() && ro_params[k] ? 'R' : 'G';
  } else if (inline_depth_ > 0) {
    for (const auto &[k, v] : param_spaces_) space_val[k] = v;
    for (const auto &[k, v] : param_nonnull_) nonnull_val[k] = v;
  }
  std::vector<std::pair<std::string, const Node *>> defs;  // (register or slot, the value it is given)
  std::unordered_set<std::string> tracked;                // the pointer registers and slots that defs describe
  // the pointer stores to slots that a later store overwrites before any load (slot_overwritten): no value is read from
  // them, so they are no definitions
  std::unordered_set<const Node *> dead;
  auto dead_in = [&](size_t n, const std::function<const Node &(size_t)> &item) {
    for (size_t i = 0; i < n; i++) {
      const Node &c = item(i);
      if (head_of(c) != "store" || c.items.size() != 4 || c.items[2].kind != Node::Sym || c.items[2].sig != '$' ||
          taken.count(c.items[2].text) || parse_type(&c.items[1]).kind != "ptr")
        continue;
      for (size_t j = i + 1; j < n; j++)
        if (const int r = slot_overwritten(item(j), c.items[2].text); r >= 0) {
          if (r == 1) dead.insert(&c);
          break;
        }
    }
  };
  std::function<void(const Node &)> find_dead = [&](const Node &x) {
    if (x.kind != Node::List) return;
    dead_in(x.items.size(), [&](size_t i) -> const Node & { return x.items[i]; });
    for (const Node &c : x.items) find_dead(c);
  };
  dead_in(body_.size(), [&](size_t i) -> const Node & { return *body_[i]; });
  for (const Node *s : body_) find_dead(*s);
  std::function<void(const Node &)> scan = [&](const Node &x) {
    if (x.kind != Node::List) return;
    const std::string h = head_of(x);
    if (h == "let" && x.items.size() == 4 && x.items[1].kind == Node::Atom) {
      if (parse_type(&x.items[2]).kind == "ptr") {
        tracked.insert(x.items[1].text);
        defs.emplace_back(x.items[1].text, &x.items[3]);
      }
    } else if (h == "set" && x.items.size() == 3 && x.items[1].kind == Node::Atom) {
      defs.emplace_back(x.items[1].text, &x.items[2]);
    } else if (h == "store" && x.items.size() == 4 && x.items[2].kind == Node::Sym && x.items[2].sig == '$' &&
               !taken.count(x.items[2].text)) {
      const std::string k = "$" + x.items[2].text;
      if (parse_type(&x.items[1]).kind == "ptr") {
        tracked.insert(k);
        if (!dead.count(&x)) defs.emplace_back(k, &x.items[3]);
      } else {
        space_val[k] = nonnull_val[k] = 'X';
      }
    }
    for (const Node &c : x.items) scan(c);
  };
  for (const Node *s : body_) scan(*s);
  // one optimistic fixed point per fact; leaf gives the fact of a value that is not a register, a slot's load or a
  // pointer computed from another (0: agrees with any)
  auto solve = [&](std::unordered_map<std::string, char> &val, const std::function<char(const Node &)> &leaf) {
    for (const std::string &k : tracked) val.emplace(k, 0);
    std::function<char(const Node &)> fact = [&](const Node &e) -> char {
      if (e.kind == Node::Atom) {
        auto v = val.find(e.text);
        return v == val.end() ? 'X' : v->second;
      }
      const std::string h = head_of(e);
      if (h == "bitcast" && e.items.size() == 3) return fact(e.items[2]);
      if ((h == "offset" || h == "index") && e.items.size() >= 3) return fact(e.items[1]);
      if (h == "load" && e.items.size() == 3 && e.items[2].kind == Node::Sym && e.items[2].sig == '$') {
        auto v = val.find("$" + e.items[2].text);
        return v == val.end() ? 'X' : v->second;
      }
      return leaf(e);
    };
    for (bool changed = true; changed;) {
      changed = false;
      for (const auto &[k, e] : defs) {
        auto v = val.find(k);
        if (v == val.end() || v->second == 'X') continue;
        const char d = fact(*e);
        // global and read-only global meet in global (a pointer that may reach memory the kernel writes)
        const bool gr = (d == 'G' || d == 'R') && (v->second == 'G' || v->second == 'R');
        const char m = d == 0 ? v->second : (v->second == 0 || v->second == d) ? d : gr ? 'G' : 'X';
        if (m != v->second) {
          v->second = m;
          changed = true;
        }
      }
    }
  };
  auto dynshared = [](const Node &e) {
    return head_of(e) == "call" && e.items.size() == 3 && e.items[2].kind == Node::Sym && e.items[2].sig == '&' &&
           e.items[2].text == "__nfcxx_dynshared_addr";
  };
  // A pointer field of a kernel's byval aggregate parameter (llama.cpp's ggml_cuda_mm_fusion_args_device: the gate weights
  // and the biases) points to global memory, as a pointer parameter does: the host passed it. Only a parameter read in place
  // (byval_param_in_place: nothing in the body stores to it), so the field is the value the host passed.
  std::unordered_map<std::string, const Node *> let_of;  // pointer register => its let's value (offsets and bitcasts)
  for (const auto &[k, e] : defs)
    if (!k.empty() && k[0] == '%' && tracked.count(k)) let_of.emplace(k, e);
  std::unordered_map<std::string, bool> byval_in_place;  // "%k" => a kernel byval parameter read in place
  if (inline_depth_ == 0 && kernel && !sret)   // as the prologue's read in place (Fn::compile)
    for (size_t k = 0; k < params.size(); k++)
      if (k < agg_params.size() && agg_params[k] && is_ptx_param(k))
        byval_in_place["%" + std::to_string(k)] = byval_param_in_place(body_, "%" + std::to_string(k));
  // (elements: an element of an array in it at an index known only when it runs too)
  std::function<bool(const Node &, int, bool)> in_kernel_byval = [&](const Node &a, int depth, bool elements) -> bool {
    if (depth > 64) return false;
    if (a.kind == Node::Atom) {
      if (auto b = byval_in_place.find(a.text); b != byval_in_place.end()) return b->second;
      auto d = let_of.find(a.text);
      return d != let_of.end() && in_kernel_byval(*d->second, depth + 1, elements);
    }
    const std::string h = head_of(a);
    if (h == "offset" && a.items.size() >= 2) return in_kernel_byval(a.items[1], depth + 1, elements);
    if (h == "index" && a.items.size() == 4 && elements) return in_kernel_byval(a.items[1], depth + 1, elements);
    if (h == "bitcast" && a.items.size() == 3) return in_kernel_byval(a.items[2], depth + 1, elements);
    return false;
  };
  solve(space_val, [&](const Node &e) -> char {
    if (e.kind == Node::Sym && e.sig == '@') {
      if (mod && mod->shared.count(e.text)) return 'S';
      if (mod && mod->globals.count(e.text)) return 'G';
      return 'X';
    }
    if (head_of(e) == "null") return 0;
    if (head_of(e) == "load" && e.items.size() == 3 && parse_type(&e.items[1]).kind == "ptr" && in_kernel_byval(e.items[2], 0, true))
      return 'G';
    return dynshared(e) ? 'S' : 'X';
  });
  solve(nonnull_val, [&](const Node &e) -> char {
    if (e.kind == Node::Sym && (e.sig == '$' || e.sig == '@' || e.sig == '&')) return 'N';
    return dynshared(e) ? 'N' : 'X';
  });
  // the null roots: a kernel's pointer parameter that no set changes is its own (and so is a pointer field of a byval
  // parameter, below); a let, set or slot store of an offset, element address or cast of a value with a root has that
  // root, when every definition agrees
  std::unordered_map<std::string, std::string> root_val;
  if ((inline_depth_ == 0 && kernel) || inline_depth_ > 0) {
    std::unordered_set<std::string> set_regs;
    for (const auto &[k, e] : defs)
      if (!tracked.count(k)) set_regs.insert(k);   // a set of a register no let defines (a parameter)
    for (const auto &[k, e] : defs)
      if (tracked.count(k) && k[0] == '%') {
        // a let's register that a set also changes
        size_t n = 0;
        for (const auto &d : defs) n += d.first == k;
        if (n > 1) set_regs.insert(k);
      }
    for (const std::string &k : tracked) root_val.emplace(k, "");
    for (size_t k = 0; k < params.size(); k++) {
      const std::string r = "%" + std::to_string(k);
      if (inline_depth_ == 0 && params[k].kind == "ptr" && !(k < agg_params.size() && agg_params[k]) && !set_regs.count(r))
        root_val[r] = r;
    }
    // an inlined callee's parameters: the root of each pointer argument, "^" and the register that holds it (call_site)
    if (inline_depth_ > 0)
      for (const auto &[k, v] : param_roots_)
        if (!set_regs.count(k)) root_val[k] = v;
    // a let of a pointer field of a byval kernel parameter read in place (the fusion args' gate): the same value wherever
    // it is read, so its register is a root as a parameter is
    for (const auto &[k, e] : defs)
      if (inline_depth_ == 0 && k[0] == '%' && tracked.count(k) && !set_regs.count(k) && head_of(*e) == "load" && e->items.size() == 3 &&
          parse_type(&e->items[1]).kind == "ptr" && in_kernel_byval(e->items[2], 0, false))
        root_val[k] = k;
    std::function<std::string(const Node &)> root = [&](const Node &e) -> std::string {
      if (e.kind == Node::Atom) {
        auto v = root_val.find(e.text);
        return v == root_val.end() ? "X" : v->second;
      }
      const std::string h = head_of(e);
      if (h == "bitcast" && e.items.size() == 3) return root(e.items[2]);
      if ((h == "offset" || h == "index") && e.items.size() >= 3) return root(e.items[1]);
      if (h == "load" && e.items.size() == 3 && e.items[2].kind == Node::Sym && e.items[2].sig == '$') {
        auto v = root_val.find("$" + e.items[2].text);
        return v == root_val.end() ? "X" : v->second;
      }
      return "X";
    };
    for (bool changed = true; changed;) {
      changed = false;
      for (const auto &[k, e] : defs) {
        auto v = root_val.find(k);
        if (v == root_val.end() || v->second == "X" || v->first == v->second) continue;
        const std::string d = root(*e);
        const std::string m = d.empty() ? v->second : (v->second.empty() || v->second == d) ? d : "X";
        if (m != v->second) {
          v->second = m;
          changed = true;
        }
      }
    }
  }
  addr_spaces_ = std::move(space_val);
  addr_nonnull_ = std::move(nonnull_val);
  null_root_ = std::move(root_val);
}

// The kernel pointer parameter (or pointer field of a byval parameter) that the pointer atom is an offset, element address
// or cast of, whatever the path to it (addr_facts), or "". C++ pointer arithmetic stays inside its object, so such a
// pointer is null only where the root is (as addr_nonnull reasons): its null check tests the root, which does not change
// in a loop, so the test is not
// repeated with each element address, nor does it keep the address live past its load (in mul_mat_vec_q's unrolled
// loop, the eight registers ptxas needed for the checks of both copies' addresses).
std::string Fn::null_root(const std::string &atom) {
  if (!addr_spaces_) addr_facts();
  auto v = null_root_.find(atom);
  return v == null_root_.end() || v->second.empty() || v->second == "X" ? "" : v->second;
}

// --check-hoist: before a loop, the null checks of its body that test a root (null_root) whose register holds its value
// here and in every trip (a kernel's pointer parameter, or a let of the function's top level before any label), when the
// check runs on every trip before the body can leave its straight code. The body is
//   (let ...)* (if C (then) (else (break))) S...   or   S...
// the lets computing the entry test C from slots and arithmetic, and S the straight code: lets, sets, stores, checks and
// blocks of them, up to the first if, loop, call (but the unroll marker and the special registers), jump or anything else.
// The lets of the test are compiled here too, and one trap tests (root == 0 || ...) && C: the loop's first trip would
// reach each of the checks with the same root, so the trap is the one it would take, only earlier (before loads and
// stores of the trip that a trap ends anyway); later trips see the same root. A trap inside the loop cost llama.cpp's
// fused-gate mul_mat_vec_q 16 registers (96 against 80: five blocks an SM instead of six) wherever it was in the body.
std::vector<const Node *> Fn::hoist_loop_checks(const Node &body) {
  std::vector<const Node *> hits;
  // a label in the body: a goto may enter it without passing the preheader
  if (defines_label(&body)) return hits;
  if (!top_lets_) {
    top_lets_.emplace();
    for (const Node *s : body_) {
      if (head_of(*s) == "label") break;
      if (head_of(*s) == "let" && s->items.size() == 4 && s->items[1].kind == Node::Atom) top_lets_->insert(s->items[1].text);
    }
  }
  // a value the preheader may compute again: constants, registers, slot loads and arithmetic (no call, no memory load,
  // no division, which may trap)
  std::function<bool(const Node &)> plain = [&](const Node &v) -> bool {
    if (v.kind != Node::List) return true;
    const std::string &h = head_of(v);
    if (h == "call" || h == "copy" || h == "div" || h == "rem" || h == "cdiv" || h == "crem" || h == "udiv" ||
        h == "urem" || h == "sdiv" || h == "srem")
      return false;
    if (h == "load") return v.items.size() == 3 && v.items[2].kind == Node::Sym && v.items[2].sig == '$';
    for (size_t i = 1; i < v.items.size(); i++)
      if (!plain(v.items[i])) return false;
    return true;
  };
  size_t i = 1;
  std::vector<const Node *> prefix;
  const Node *guard = nullptr;
  bool enter_when = true;  // the loop is entered when C is enter_when
  for (; i < body.items.size(); i++) {
    const Node &x = body.items[i];
    const std::string &h = head_of(x);
    if (h == "let" && x.items.size() == 4 && x.items[1].kind == Node::Atom && plain(x.items[3]) && !set_target(x.items[1].text)) {
      prefix.push_back(&x);
      continue;
    }
    if (h == "if" && x.items.size() >= 3 && x.items[1].kind == Node::Atom) {
      const Node *then_f = nullptr, *else_f = nullptr;
      for (size_t k = 2; k < x.items.size(); k++) {
        if (!then_f && head_of(x.items[k]) == "then") then_f = &x.items[k];
        else if (!else_f && head_of(x.items[k]) == "else") else_f = &x.items[k];
      }
      auto is_break = [](const Node *f) { return f && f->items.size() == 2 && head_of(f->items[1]) == "break"; };
      auto empty = [](const Node *f) { return !f || f->items.size() == 1; };
      if (then_f && empty(then_f) && is_break(else_f)) guard = &x;
      else if (then_f && is_break(then_f) && empty(else_f)) guard = &x, enter_when = false;
    }
    break;
  }
  if (guard) {
    i++;
  } else {
    prefix.clear();
    i = 1;
  }
  std::vector<std::string> roots;
  auto special_call = [](const Node &v) {
    if (head_of(v) != "call" || v.items.size() < 3 || v.items[2].kind != Node::Sym || v.items[2].sig != '&') return false;
    // the device intrinsics that compute a value (dp4a, the half conversions, the special registers) and the unroll marker:
    // not a barrier, a warp operation, an atomic, an assume (a check of its own), a sleep or a fence
    const std::string &n = v.items[2].text;
    if (n.rfind("__nfcxx_", 0) != 0) return false;
    for (const char *bad : {"sync", "atomic", "assume", "sleep", "pdl", "fence", "shfl", "vote", "reduce", "match",
                            "clock", "timer", "trap", "printf", "launch", "activemask", "lanemask"})
      if (n.find(bad) != std::string::npos) return false;
    return true;
  };
  // no call but the special ones
  std::function<bool(const Node &)> callless = [&](const Node &v) -> bool {
    if (v.kind != Node::List) return true;
    if (head_of(v) == "call") return special_call(v);
    for (const Node &c : v.items)
      if (!callless(c)) return false;
    return true;
  };
  // false at the end of the straight code
  std::function<bool(const Node &)> walk = [&](const Node &x) -> bool {
    const std::string &h = head_of(x);
    if (h == "block") {
      for (size_t k = 1; k < x.items.size(); k++)
        if (!walk(x.items[k])) return false;
      return true;
    }
    if (h == "nonnull") {
      if (x.items.size() == 2 && x.items[1].kind == Node::Atom) {
        const std::string r = null_root(x.items[1].text);
        const bool caller_s = r.size() > 1 && r[0] == '^';  // a caller's register: set before this body
        const bool fixed = r.size() > 1 && r[0] == '%' &&
                           ((std::all_of(r.begin() + 1, r.end(), ::isdigit) && std::stoul(r.substr(1)) < params.size()) ||
                            top_lets_->count(r));
        if (caller_s || (fixed && regs.count(r))) {
          hits.push_back(&x);
          if (std::find(roots.begin(), roots.end(), r) == roots.end()) roots.push_back(r);
        }
      }
      return true;
    }
    if (h == "bounds" || h == "loc" || h == "likely" || h == "unlikely") return true;
    if (h == "let" || h == "set" || h == "store" || h == "eval") return callless(x);
    return false;
  };
  for (; i < body.items.size(); i++)
    if (!walk(body.items[i])) break;
  if (hits.empty()) return hits;
  for (const Node *p : prefix) stmt(*p);
  std::string c;
  if (guard) {
    Operand g = operand(guard->items[1]);
    if (!(reg_class(g.ty) == "p" && !g.text.empty() && g.text[0] == '%')) return {};
    c = g.text;
    if (!enter_when) {
      std::string n = fresh("p");
      emit("not.pred " + n + ", " + c + ";");
      c = n;
    }
  }
  std::string q;
  for (const std::string &r : roots) {
    std::string t = fresh("p");
    emit("setp.eq.u64 " + t + ", " + (r[0] == '^' ? r.substr(1) : regs.at(r).ptx) + ", 0;");
    if (!q.empty()) {
      std::string o = fresh("p");
      emit("or.pred " + o + ", " + q + ", " + t + ";");
      t = o;
    }
    q = t;
  }
  if (!c.empty()) {
    std::string a = fresh("p");
    emit("and.pred " + a + ", " + q + ", " + c + ";");
    q = a;
  }
  emit("@" + q + " trap;");
  return hits;
}

std::string Fn::shared_twin_of(const Node &v) {
  if (head_of(v) == "null") return "0";
  Operand o = operand(v);
  const std::string r = reg_of(o.text, o.ty);
  if (auto tw = shared_twin.find(r); tw != shared_twin.end()) return tw->second;
  std::string s = fresh("rd"), t = fresh("r");
  emit("cvta.to.shared.u64 " + s + ", " + r + ";");
  emit("cvt.u32.u64 " + t + ", " + s + ";");
  return t;
}

std::string Fn::stable_twin(const std::string &key) {
  auto it = stable_twins_.find(key);
  if (it == stable_twins_.end()) it = stable_twins_.emplace(key, fresh("r")).first;
  return it->second;
}

bool Fn::known_int(const Node &o, long long &k) {
  i128 lit = 0;
  if (literal_int(&o, &lit)) {
    k = static_cast<long long>(lit);
    return true;
  }
  // (a register a set changes holds its let's value only until the set)
  if (o.kind != Node::Atom || !regs.count(o.text) || set_target(o.text)) return false;
  auto c = const_regs.find(regs.at(o.text).ptx);
  if (c == const_regs.end()) return false;
  k = c->second;
  return true;
}

// A loop or switch whose path is known here (taken_path): the statements on it, with no branch.
bool Fn::stmt_taken_path(const Node &s) {
  PathFacts facts;
  facts.reg = [&](const Node &o, long long &v) { return known_int(o, v); };
  facts.slot = [&](const std::string &name, long long &v, long long &size) {
    if (auto c = const_slots.find(name); c != const_slots.end()) {
      v = c->second;
      auto t = slot_types_.find(name);
      size = t == slot_types_.end() ? 4 : type_size(t->second);
      return true;
    }
    auto k = slot_consts.find(name);
    if (k == slot_consts.end()) return false;
    std::tie(v, size) = k->second;
    return true;
  };
  facts.taken = [&](const std::string &name) { return slot_taken(name); };
  facts.set_target = [&](const std::string &reg) { return set_target(reg); };
  std::vector<const Node *> path;
  if (!taken_path(s, facts, path)) return false;
  for (const Node *p : path) stmt(*p);
  return true;
}

void Fn::forward_store(const Node &s) {
  if (s.items.size() != 4 || s.items[2].kind != Node::Sym || s.items[2].sig != '$') return;
  const std::string &slot = s.items[2].text;
  Ty t;
  try {
    t = parse_type(&s.items[1]);
  } catch (const Refused &) {
    slot_consts.erase(slot);
    return;
  }
  long long v = 0;
  // a register a set gave a constant, in the set's region (scan_aliases takes the same stores)
  auto set_const = [&](const Node &o, long long &k) {
    if (o.kind != Node::Atom) return false;
    auto sc = set_consts_.find(o.text);
    if (sc == set_consts_.end() || sc->second.second != branch_id_) return false;
    k = sc->second.first;
    return true;
  };
  if (t.kind == "int" && !t.is_bool && !slot_taken(slot) && (known_int(s.items[3], v) || set_const(s.items[3], v)))
    slot_consts[slot] = {v, type_size(t)};
  else slot_consts.erase(slot);
}

// The struct-slot scopes of the function being compiled (Fn::compile starts them again): its own and each inlined
// body's, so a token never names another body's slots. Per thread, and counted from the compile's start, so the
// tokens (and the order of the maps keyed by them) do not depend on what else compiled before or beside it.
static thread_local int g_sra_scopes = 0;

void Fn::compile() {
  setup();
  g_sra_scopes = 0;
  bool printf_in_body = false;
  for (const Node *s : body_) printf_in_body = printf_in_body || contains_printf(*s);
  // With --inline=device an inlined call takes its frame in this one (inline_call), so the frame pointer is set up for it.
  sp_set_ = frame_ > 0 || printf_in_body || g_inline_device || !slots.empty();
  if (sp_set_) {
    sp = fresh("rd");
    spl = fresh("rd");
    prologue_.push_back("mov.u64 " + spl + ", __local_depot" + std::to_string(index_) + ";");
    prologue_.push_back("cvta.local.u64 " + sp + ", " + spl + ";");
  }
  for (size_t k = 0; k < params.size(); k++) {
    const Ty ty = params[k];
    std::string r = fresh(reg_class(ty));
    regs["%" + std::to_string(k)] = RegInfo{r, ty};
    std::string pk = param_name(k);
    if (agg_params[k]) {
      // the register is the frame address of the object: a byval copy is loaded from the parameter array (its bytes),
      // the sret result is the frame slot that emit_return copies to func_retval0
      const AggShape &sh = *agg_params[k];
      prologue_.push_back("add.u64 " + r + ", " + sp + ", " + std::to_string(agg_off_[k]) + ";");
      if (kernel && is_ptx_param(k) && !sret && byval_param_in_place(body_, "%" + std::to_string(k))) {
        // read in place: every access of the object is a load, from the parameter space at its offset
        param_addr[r] = {pk, 0};
      } else if (is_ptx_param(k)) {
        for (auto [off, w] : agg_pieces(sh.size, sh.align)) {
          std::string t = fresh(piece_reg(w));
          prologue_.push_back("ld.param." + piece_load(w) + " " + t + ", [" + pk + "+" + std::to_string(off) + "];");
          prologue_.push_back("st." + piece_store(w) + " [" + r + "+" + std::to_string(off) + "], " + t + ";");
        }
      }
    } else if (ty.kind == "int" && ty.is_bool) {
      // a bool parameter is one byte (PTX has no predicate parameters): load it, then the predicate is value != 0
      std::string b = fresh("r");
      prologue_.push_back(std::string("ld.param.") + (kernel ? "u8" : "u32") + " " + b + ", [" + pk + "];");
      prologue_.push_back("setp.ne.u32 " + r + ", " + b + ", 0;");
    } else {
      prologue_.push_back("ld.param." + ptx_type(ty) + " " + r + ", [" + pk + "];");
    }
  }
  plan_struct_slots();
  promote_slots(body_, slot_types_);
  for (const Node *s : body_) stmt(*s);
  if (body_.empty() || head_of(*body_.back()) != "return") emit_return();
  if (g_addr_space && g_device_checks) drop_frame_null_checks();
  if (g_range_fold) fold_ranges(lines, prologue_, kernel ? maxntid_ : 0);
  if (g_device_checks && g_check_prove) prove_checks(lines, prologue_, kernel ? maxntid_ : 0, kernel, [this](const std::string &c) { return fresh(c); });
  if (g_device_checks && g_check_merge) merge_check_traps();
  if (g_device_checks && g_check_stop && g_sm_num >= 70) stop_threads();
  forward_halves();
  if (g_dead_frame) drop_dead_frame();
  if (g_mem_opt && g_addr_space) mem_opt(lines, prologue_, ptr_align, [this](const std::string &c) { return fresh(c); });
}

// --check-stop: in a function with warp-wide operations (.sync), a check that one thread can fail alone (@P trap, P not of a vote) stops
// the thread with a store to address 0, which faults and ends the grid, and an exit, so that the thread does nothing after it even
// before the fault is reported. ptxas takes a warp for split after a trap that not all of it takes, wherever the trap is, and guards each
// later shuffle and vote with a divergence test (BRA.DIV) and a second copy (WARPSYNC); after an exit it does not.
void Fn::stop_threads() {
  static const char *const WARP[] = {"shfl.sync", "vote.sync.ballot", "bar.warp.sync", "mma.sync"};
  std::unordered_set<std::string> voted;
  bool warp = false;
  std::vector<size_t> traps;
  for (size_t k = 0; k < lines.size(); k++) {
    const std::string &l = lines[k];
    const size_t i = l.find_first_not_of(" \t");
    if (i == std::string::npos || l.compare(i, 2, "//") == 0) continue;
    for (const char *w : WARP) warp = warp || l.find(w, i) != std::string::npos;
    if (l.compare(i, 19, "vote.sync.any.pred ") == 0) {
      voted.insert(l.substr(i + 19, l.find(',', i) - i - 19));
      warp = warp || l.find("0xffffffff;", i) != std::string::npos;
    }
    const size_t t = l.find(" trap;", i);
    if (l.compare(i, 3, "@%p") == 0 && t != std::string::npos && t + 6 == l.size() && l.find(' ', i) == t) traps.push_back(k);
  }
  if (!warp) return;
  std::string zero;
  for (auto k = traps.rbegin(); k != traps.rend(); ++k) {
    const std::string l = lines[*k];
    const size_t i = l.find('@');
    const std::string guard = l.substr(0, l.size() - 5);  // the indent, @P and a space
    if (voted.count(l.substr(i + 1, l.find(' ', i) - i - 1))) continue;
    if (zero.empty()) {
      zero = fresh("rd");
      prologue_.push_back("mov.u64 " + zero + ", 0;");
    }
    lines[*k] = guard + "st.global.u32 [" + zero + "], 0;";
    lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(*k) + 1, guard + "exit;");
  }
}

void Fn::drop_dead_frame() {
  if (!sp_set_ || sp.empty() || spl.empty()) return;
  // the %registers of a line, in order
  auto regs_of = [](const std::string &l) {
    std::vector<std::string> r;
    for (size_t k = l.find('%'); k != std::string::npos; k = l.find('%', k + 1)) {
      size_t e = k + 1;
      while (e < l.size() && (isalnum(static_cast<unsigned char>(l[e])) || l[e] == '_' || l[e] == '.')) e++;
      while (e > k + 1 && l[e - 1] == '.') e--;
      r.push_back(l.substr(k, e - k));
    }
    return r;
  };
  // the frame pointer's two definitions (mov of the depot, cvta.local), then the registers made from it by an unguarded
  // add of a constant or a copy, in the prologue and the body; any other mention of them (a load, a store, a call's
  // argument, a guarded line) keeps the frame
  std::unordered_set<std::string> frame = {sp, spl};
  auto derives = [&](const std::string &l) {
    const size_t i = l.find_first_not_of(" \t");
    if (i == std::string::npos || l[i] == '@') return false;
    const bool add = l.compare(i, 8, "add.u64 ") == 0 || l.compare(i, 8, "add.s64 ") == 0;
    const bool mov = l.compare(i, 8, "mov.u64 ") == 0 || l.compare(i, 8, "mov.b64 ") == 0;
    if (!add && !mov) return false;
    const std::vector<std::string> rs = regs_of(l);
    if (rs.size() != 2 || !frame.count(rs[1])) return false;
    if (add && l.substr(l.rfind(',') + 1).find('%') != std::string::npos) return false;
    frame.insert(rs[0]);
    return true;
  };
  std::vector<bool> pro_drop(prologue_.size(), false), drop(lines.size(), false);
  for (size_t k = 0; k < prologue_.size(); k++) {
    const std::vector<std::string> rs = regs_of(prologue_[k]);
    if (!rs.empty() && (rs[0] == sp || rs[0] == spl) && (rs.size() == 1 || frame.count(rs[1]))) pro_drop[k] = true;
    else pro_drop[k] = derives(prologue_[k]);
  }
  for (size_t k = 0; k < lines.size(); k++) drop[k] = derives(lines[k]);
  auto used = [&](const std::vector<std::string> &v, const std::vector<bool> &d) {
    for (size_t k = 0; k < v.size(); k++) {
      if (d[k]) continue;
      for (const std::string &r : regs_of(v[k]))
        if (frame.count(r)) return true;
    }
    return false;
  };
  if (used(prologue_, pro_drop) || used(lines, drop)) return;
  auto keep = [](std::vector<std::string> &v, const std::vector<bool> &d) {
    std::vector<std::string> out;
    out.reserve(v.size());
    for (size_t k = 0; k < v.size(); k++)
      if (!d[k]) out.push_back(std::move(v[k]));
    v = std::move(out);
  };
  keep(prologue_, pro_drop);
  keep(lines, drop);
  sp_set_ = false;
  frame_ = 0;
}

void Fn::merge_check_traps() {
  // the opcodes (the text before the first '.') of instructions that write no memory and do not change control flow
  static const std::unordered_set<std::string> pure = {
      "ld",    "ldu",   "mov",   "cvt",   "cvta",  "setp",  "set",   "selp",  "slct",  "add",  "sub",  "mul",
      "mad",   "fma",   "div",   "rem",   "abs",   "neg",   "min",   "max",   "and",   "or",   "xor",  "not",
      "cnot",  "shl",   "shr",   "bfe",   "bfi",   "prmt",  "popc",  "clz",   "brev",  "bfind", "lop3", "shf",
      "sad",   "mul24", "mad24", "dp4a",  "dp2a",  "rcp",   "sqrt",  "rsqrt", "sin",   "cos",  "lg2",  "ex2",
      "tanh",  "copysign", "testp", "fns", "mov", "isspacep"};
  std::vector<std::string> out;
  out.reserve(lines.size());
  std::string cond;    // the run's condition: empty when no check is pending
  std::string indent;  // the indentation of the run's first trap
  // A run's checks repeat: each access of y[...] in an unrolled loop tests the same pointer, through a fresh copy of its
  // register. A check whose test is one the run already ORed in is dropped, so the condition is a chain of the distinct
  // tests (ptxas keeps the chain serial: 73 dependent ISETP.OR in llama.cpp's fused-gate mmvq loop, which held back the
  // loads behind them once .maxntid let ptxas trade occupancy for registers). Values are tracked within the straight
  // code of a run only: each register written is a new version, a mov of a register is the same value, and a setp's
  // test is its comparison of the values.
  std::unordered_map<std::string, unsigned> version;     // register => times written (never reset: a run's tests name
                                                         // values by it, and a run lies within one straight stretch)
  std::unordered_map<std::string, std::string> copy_of;  // register => the value it holds, when a mov copied it
  std::unordered_map<std::string, std::string> test_of;  // predicate => its setp's test of values
  std::unordered_set<std::string> run_tests;             // the tests in the run's condition
  std::unordered_set<std::string> uniform;               // the predicates of vote.sync (the same in the whole warp)
  auto value = [&](const std::string &t) {
    if (t.empty() || t[0] != '%') return t;
    auto c = copy_of.find(t);
    if (c != copy_of.end()) return c->second;
    return t + "#" + std::to_string(version[t]);
  };
  auto forget = [&]() {
    copy_of.clear();
    test_of.clear();
  };
  auto flush = [&]() {
    run_tests.clear();
    if (cond.empty()) return;
    out.push_back(indent + "@" + cond + " trap;");
    cond.clear();
  };
  // the operands of an instruction (after the opcode, up to ';'), split at commas; empty for braces and vectors
  auto operands = [](const std::string &l, size_t o) {
    std::vector<std::string> r;
    const size_t s = l.find_first_of(" \t", o), e = l.rfind(';');
    if (s == std::string::npos || e == std::string::npos || e < s) return r;
    const std::string body = l.substr(s, e - s);
    if (body.find_first_of("{}|") != std::string::npos) return r;
    size_t p = 0;
    while (p <= body.size()) {
      size_t q = body.find(',', p);
      if (q == std::string::npos) q = body.size();
      const size_t a = body.find_first_not_of(" \t", p), b = body.find_last_not_of(" \t", q - 1);
      r.push_back(a != std::string::npos && a < q ? body.substr(a, b - a + 1) : "");
      p = q + 1;
    }
    return r;
  };
  // An assume's warp trap (activemask, vote.sync.any, @W trap: Fn::call_site) is held and placed at the end of the straight
  // code it starts, with the run's own trap, as a check's trap is: the loads after it may then be issued before it. A
  // branch before the trap keeps ptxas from moving a load above it, and llama.cpp's flash_attn_ext_vec tests its
  // assume just before it reads Q: the Q loads waited for the whole prologue (nvcc's are among its first instructions).
  // The held trap also passes griddepcontrol.wait (a wait, which writes nothing and moves no load).
  std::vector<std::string> warp;
  auto flush_warp = [&]() {
    for (std::string &w : warp) out.push_back(std::move(w));
    warp.clear();
  };
  auto stripped = [](const std::string &t) {
    const size_t a = t.find_first_not_of(" \t");
    return a == std::string::npos ? std::string() : t.substr(a);
  };
  auto warp_trap_at = [&](size_t k) {
    if (k + 2 >= lines.size()) return false;
    const std::string a = stripped(lines[k]), v = stripped(lines[k + 1]), t = stripped(lines[k + 2]);
    if (a.compare(0, 15, "activemask.b32 ") != 0 || a.back() != ';') return false;
    const std::string m = a.substr(15, a.size() - 16);
    if (v.compare(0, 19, "vote.sync.any.pred ") != 0) return false;
    const size_t c1 = v.find(',');
    if (c1 == std::string::npos || v.size() < m.size() + 2 || v.compare(v.size() - m.size() - 1, m.size() + 1, m + ";") != 0)
      return false;
    const std::string w = v.substr(19, c1 - 19);
    return t == "@" + w + " trap;";
  };
  for (size_t li = 0; li < lines.size(); li++) {
    const std::string &l = lines[li];
    const size_t i = l.find_first_not_of(" \t");
    if (i == std::string::npos || l.compare(i, 2, "//") == 0) {
      out.push_back(l);
      continue;
    }
    if (g_assume_sink && warp_trap_at(li)) {
      flush_warp();
      warp = {lines[li], lines[li + 1], lines[li + 2]};
      li += 2;
      continue;
    }
    // a check's trap: @%pN trap;
    if (l[i] == '@' && l.compare(i + 1, 2, "%p") == 0) {
      const size_t sp_ = l.find(' ', i);
      if (sp_ != std::string::npos && l.compare(sp_, std::string::npos, " trap;") == 0) {
        const std::string p = l.substr(i + 1, sp_ - i - 1);
        if (uniform.count(p)) {
          // a warp's trap (an assume check, Fn::call_site): or-ed with a thread's test it would not be uniform
          flush();
          out.push_back(l);
          continue;
        }
        auto t = test_of.find(p);
        if (t != test_of.end() && !run_tests.insert(t->second).second) continue;  // the run already tests it
        if (cond.empty()) {
          cond = p;
          indent = l.substr(0, i);
        } else {
          const std::string c = fresh("p");
          out.push_back(indent + "or.pred " + c + ", " + cond + ", " + p + ";");
          cond = c;
        }
        continue;
      }
    }
    // the opcode, after a guard (@P or @!P)
    size_t o = i;
    if (l[o] == '@') {
      o = l.find(' ', o);
      o = o == std::string::npos ? o : l.find_first_not_of(" \t", o);
    }
    bool keeps = false;
    if (o != std::string::npos) {
      const size_t e = l.find_first_of(". \t;", o);
      const std::string op = l.substr(o, e == std::string::npos ? std::string::npos : e - o);
      if (op == "vote" && l[i] != '@') {
        const std::vector<std::string> ops = operands(l, o);
        if (!ops.empty() && !ops[0].empty()) uniform.insert(ops[0]);
      }
      keeps = pure.count(op) > 0 && l.find_first_of("{}", o) == std::string::npos && op.back() != ':';
      // a vector load (ld.global.v4.b32 {%r1, %r2, %r3, %r4}, [a]) writes the registers of its braces and no memory: it
      // stays in the run (llama.cpp's flash_attn_ext_vec reads each V row with one; a trap before each split the loads)
      const bool vec_load = (op == "ld" || op == "ldu") && l.find('{', o) != std::string::npos;
      if (vec_load) {
        keeps = true;
        const size_t a = l.find('{', o), b = l.find('}', a);
        if (b == std::string::npos) {
          keeps = false;
        } else {
          const std::string grp = l.substr(a + 1, b - a - 1);
          for (size_t k = grp.find('%'); k != std::string::npos; k = grp.find('%', k + 1)) {
            size_t e = k + 1;
            while (e < grp.size() && (isalnum(static_cast<unsigned char>(grp[e])) || grp[e] == '_')) e++;
            const std::string d = grp.substr(k, e - k);
            version[d]++;
            copy_of.erase(d);
            test_of.erase(d);
          }
        }
      } else if (keeps) {
        // the values: the first operand is the register written (a pure opcode writes one), the rest are read
        const std::vector<std::string> ops = operands(l, o);
        const bool guarded = l[i] == '@';
        if (ops.empty() || ops[0].empty() || ops[0][0] != '%') {
          forget();  // a form not read here (a vector, a two-predicate setp): nothing known is kept
        } else {
          const std::string &d = ops[0];
          std::string v;  // the value written, when it is known: a copy, or a setp's test
          const std::string full = l.substr(o, l.find_first_of(" \t", o) - o);
          if (!guarded && op == "mov" && ops.size() == 2 && !ops[1].empty() && ops[1][0] == '%') v = value(ops[1]);
          std::string test;
          if (!guarded && op == "setp" && ops.size() == 3) test = full + " " + value(ops[1]) + " " + value(ops[2]);
          version[d]++;
          copy_of.erase(d);
          test_of.erase(d);
          uniform.erase(d);
          if (!v.empty()) copy_of[d] = v;
          if (!test.empty()) test_of[d] = test;
        }
      }
    }
    if (!keeps) {
      flush();
      forget();
      if (o == std::string::npos || l.compare(o, 20, "griddepcontrol.wait;") != 0) flush_warp();
    }
    out.push_back(l);
  }
  flush();
  flush_warp();
  lines = std::move(out);
}

// A half lives in a 32-bit register between the instructions that use it (canonical, see canon), so an f16 instruction's
// result is widened and the next one narrows it again; ptxas does not cancel the pair once it went through a few moves, and
// neither the split and the packing of a half2. Along each straight line of code (from a label to the next) the reader takes
// the 16-bit register, or the word, that the value came from.
void Fn::forward_halves() {
  if (count["h"] == 0) return;
  struct Fact {
    char kind;            // 'r': the register's value is src; 'h': the zero extension of src (16 bits); 'w': the word {src, src2};
    std::string src, src2; // '0', '1': the low or high half of src
    int v, v2;             // the versions of src and src2 it was made from
  };
  std::unordered_map<std::string, Fact> facts;
  std::unordered_map<std::string, int> version;
  auto ver = [&](const std::string &r) {
    auto it = version.find(r);
    return it == version.end() ? 0 : it->second;
  };
  auto fact = [&](const std::string &r) -> const Fact * {
    auto it = facts.find(r);
    if (it == facts.end() || ver(it->second.src) != it->second.v) return nullptr;
    if (!it->second.src2.empty() && ver(it->second.src2) != it->second.v2) return nullptr;
    return &it->second;
  };
  auto root = [&](const std::string &r) {
    const Fact *f = fact(r);
    return f && f->kind == 'r' ? f->src : r;
  };
  auto def = [&](const std::string &r) {
    version[r]++;
    facts.erase(r);
  };
  auto note = [&](const std::string &r, char kind, const std::string &src, const std::string &src2 = "") {
    if (r == src || r == src2) return;
    facts[r] = Fact{kind, src, src2, ver(src), src2.empty() ? 0 : ver(src2)};
  };
  auto trim = [](const std::string &s) {
    const size_t a = s.find_first_not_of(' '), b = s.find_last_not_of(' ');
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
  };
  auto is_reg = [](const std::string &s, const char *cls) {
    const size_t n = std::strlen(cls);
    return s.size() > n + 1 && s[0] == '%' && s.compare(1, n, cls) == 0 &&
           s.find_first_not_of("0123456789", n + 1) == std::string::npos;
  };
  std::vector<std::pair<size_t, std::string>> extra;   // (a line, the line to put after it)
  for (std::string &l : lines) {
    const size_t o = l.find_first_not_of(' ');
    if (o == std::string::npos || l.compare(o, 2, "//") == 0 || l.compare(o, 4, ".loc") == 0) continue;
    if (l.back() != ';' || l.find(';') != l.size() - 1 || l.find('(') != std::string::npos || l[o] == '{' || l[o] == '.' ||
        l.find('\n') != std::string::npos) {
      facts.clear();   // a label, a call, a declaration or text of an asm statement
      continue;
    }
    size_t p = o;
    const bool pred = l[p] == '@';
    if (pred) p = l.find_first_not_of(' ', std::min(l.find(' ', p), l.size() - 1));
    const size_t sp_ = l.find(' ', p);
    if (sp_ == std::string::npos) continue;   // no operand
    const std::string op = l.substr(p, sp_ - p);
    const std::string rest = trim(l.substr(sp_, l.size() - 1 - sp_));
    const bool group = rest[0] == '{';
    const size_t cut = group ? rest.find('}') : rest.find(',');
    const std::string dst = group ? rest.substr(1, cut - 1) : rest.substr(0, cut);
    size_t c = cut == std::string::npos ? cut : rest.find(',', cut);
    const std::string src = c == std::string::npos ? "" : trim(rest.substr(c + 1));
    const std::string ind = l.substr(0, o);
    if (!pred && !group && is_reg(dst, "r")) {
      if ((op == "mov.u32" || op == "mov.b32") && is_reg(src, "r")) {
        const Fact *f = fact(src);
        const Fact keep = f ? *f : Fact{'r', src, "", ver(src), 0};
        def(dst);
        if (keep.src != dst && keep.src2 != dst) facts[dst] = keep;
        continue;
      }
      if (op == "cvt.u32.u16" && is_reg(src, "h")) {
        def(dst);
        note(dst, 'h', root(src));
        continue;
      }
      if (op == "mov.b32" && src[0] == '{') {
        const size_t k = src.find(',');
        std::string a = trim(src.substr(1, k - 1)), b = trim(src.substr(k + 1, src.size() - k - 2));
        if (is_reg(a, "h") && is_reg(b, "h")) {
          a = root(a), b = root(b);
          const Fact *fa = fact(a), *fb = fact(b);
          std::string word;
          if (fa && fb && fa->kind == '0' && fb->kind == '1' && fa->src == fb->src) word = fa->src;
          def(dst);
          if (!word.empty() && word != dst) {
            l = ind + "mov.b32 " + dst + ", " + word + ";";
            note(dst, 'r', word);
          } else {
            l = ind + "mov.b32 " + dst + ", {" + a + ", " + b + "};";
            note(dst, 'w', a, b);
          }
          continue;
        }
      }
    }
    if (!pred && !group && op == "cvt.u16.u32" && is_reg(dst, "h") && is_reg(src, "r")) {
      const Fact *f = fact(src);
      const std::string h = f && f->kind == 'h' && f->src != dst ? f->src : "";
      def(dst);
      if (!h.empty()) {
        l = ind + "mov.u16 " + dst + ", " + h + ";";
        note(dst, 'r', h);
      }
      continue;
    }
    if (!pred && group && op == "mov.b32" && is_reg(src, "r")) {
      const size_t k = dst.find(',');
      const std::string a = trim(dst.substr(0, k)), b = k == std::string::npos ? "" : trim(dst.substr(k + 1));
      if (is_reg(a, "h") && is_reg(b, "h")) {
        const Fact *f = fact(src);
        const Fact w = f ? *f : Fact{'r', src, "", 0, 0};
        def(a);
        def(b);
        if (w.kind == 'w' && w.src != a && w.src != b && w.src2 != a && w.src2 != b) {
          l = ind + "mov.u16 " + a + ", " + w.src + ";";
          extra.emplace_back(&l - lines.data(), ind + "mov.u16 " + b + ", " + w.src2 + ";");
          note(a, 'r', w.src);
          note(b, 'r', w.src2);
        } else {
          const std::string s = w.kind == 'r' ? w.src : src;
          note(a, '0', s);
          note(b, '1', s);
        }
        continue;
      }
    }
    // any other instruction writes its first operand (a register, {several}, or p|q)
    for (size_t i = dst.find('%'); i != std::string::npos; i = dst.find('%', i + 1)) {
      const size_t e = dst.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_", i + 1);
      def(dst.substr(i, e == std::string::npos ? e : e - i));
    }
  }
  if (extra.empty()) return;
  std::vector<std::string> out;
  out.reserve(lines.size() + extra.size());
  size_t n = 0;
  for (size_t i = 0; i < lines.size(); i++) {
    out.push_back(std::move(lines[i]));
    for (; n < extra.size() && extra[n].first == i; n++) out.push_back(std::move(extra[n].second));
  }
  lines = std::move(out);
}

void Fn::drop_frame_null_checks() {
  // each 64-bit register => its definitions: 'Y' a frame or module address, 'X' anything else, or the registers it is a
  // copy or constant offset of
  std::unordered_map<std::string, std::vector<std::string>> from;
  std::unordered_set<std::string> bad;
  auto is_imm = [](const std::string &t) {
    return !t.empty() && t.find_first_not_of("-0123456789") == std::string::npos;
  };
  auto scan = [&](const std::string &line) {
    size_t i = line.find_first_not_of(" \t");
    if (i == std::string::npos) return;
    if (line[i] == '@') {  // a guard: the definition may happen
      i = line.find(' ', i);
      if (i == std::string::npos) return;
      i = line.find_first_not_of(" \t", i);
      if (i == std::string::npos) return;
    }
    if (line[i] == '/' || line[i] == '.' || line[i] == '$' || line[i] == '}' || line[i] == '{') return;
    const size_t sp_ = line.find(' ', i);
    if (sp_ == std::string::npos) return;
    const std::string op = line.substr(i, sp_ - i);
    if (op.back() == ':') return;  // a label
    const std::string rest = line.substr(sp_ + 1);
    // the destination: the first operand (a vector or a call's results: every register in it)
    const char open = rest.empty() ? 0 : rest[0];
    if (open == '{' || open == '(') {
      const size_t close = rest.find(open == '{' ? '}' : ')');
      const std::string grp = rest.substr(0, close);
      for (size_t k = grp.find("%rd"); k != std::string::npos; k = grp.find("%rd", k + 1)) {
        size_t e = k + 3;
        while (e < grp.size() && isdigit(static_cast<unsigned char>(grp[e]))) e++;
        bad.insert(grp.substr(k, e - k));
      }
      return;
    }
    if (rest.compare(0, 3, "%rd") != 0) return;
    std::vector<std::string> ops;
    std::string cur;
    for (char c : rest) {
      if (c == ',' || c == ';') {
        size_t a = cur.find_first_not_of(' '), b = cur.find_last_not_of(' ');
        ops.push_back(a == std::string::npos ? "" : cur.substr(a, b - a + 1));
        cur.clear();
        if (c == ';') break;
      } else {
        cur += c;
      }
    }
    if (ops.empty()) return;
    const std::string d = ops[0];  // a copy: a reference to ops[0] would conflict with the later ops[1] (non-const operator[] borrows ops exclusively)
    if ((op == "mov.u64" || op == "mov.b64") && ops.size() == 2 && ops[1].compare(0, 3, "%rd") == 0) {
      from[d].push_back(ops[1]);
    } else if ((op == "add.u64" || op == "add.s64") && ops.size() == 3 && ops[1].compare(0, 3, "%rd") == 0 && is_imm(ops[2])) {
      from[d].push_back(ops[1]);
    } else if ((op == "cvta.shared.u64" || op == "cvta.global.u64" || op == "cvta.const.u64" || op == "cvta.local.u64") &&
               ops.size() == 2 && ops[1].compare(0, 1, "%") != 0) {
      from[d].push_back("Y");
    } else {
      bad.insert(d);
    }
  };
  for (const std::string &l : prologue_) scan(l);
  for (const std::string &l : lines) scan(l);
  // the frame pointer is the generic address of the local depot (cvta.local of its local-space address)
  std::unordered_set<std::string> ok;
  for (const auto &[r, srcs] : from)
    if (!bad.count(r)) ok.insert(r);
  if (!sp.empty()) {
    ok.insert(sp);
    from[sp] = {"Y"};
    bad.erase(sp);
  }
  for (bool changed = true; changed;) {
    changed = false;
    for (auto it = ok.begin(); it != ok.end();) {
      bool all = true;
      for (const std::string &s : from[*it])
        if (s != "Y" && !ok.count(s)) all = false;
      if (!all) {
        it = ok.erase(it);
        changed = true;
      } else {
        ++it;
      }
    }
  }
  std::vector<std::string> out;
  out.reserve(lines.size());
  for (size_t k = 0; k < lines.size(); k++) {
    const std::string &l = lines[k];
    size_t i = l.find("setp.eq.u64 %p");
    if (i != std::string::npos && k + 1 < lines.size()) {
      const size_t c1 = l.find(", ", i), c2 = c1 == std::string::npos ? c1 : l.find(", ", c1 + 2);
      if (c2 != std::string::npos && l.compare(c2, 5, ", 0;") == 0 && l.size() == c2 + 4) {
        const std::string p = l.substr(i + 12, c1 - i - 12), r = l.substr(c1 + 2, c2 - c1 - 2);
        const std::string &n = lines[k + 1];
        const size_t j = n.find_first_not_of(" \t");
        if (ok.count(r) && j != std::string::npos && n.compare(j, std::string::npos, "@" + p + " trap;") == 0) {
          k++;  // the check and its trap
          continue;
        }
      }
    }
    out.push_back(l);
  }
  lines = std::move(out);
}

void Fn::emit_return() {
  // the sret result is copied from its frame slot to func_retval0 (a .param array) before the return
  if (sret && !sret->empty) {
    long long base = agg_off_[0];
    for (auto [off, w] : agg_pieces(sret->size, sret->align)) {
      std::string t = fresh(piece_reg(w));
      emit("ld." + piece_load(w) + " " + t + ", [" + sp + "+" + std::to_string(base + off) + "];");
      emit("st.param." + piece_store(w) + " [func_retval0+" + std::to_string(off) + "], " + t + ";");
    }
  }
  emit("ret;");
}

std::vector<std::string> Fn::header() const {
  std::vector<std::string> out;
  if (kernel) {
    out.push_back(".visible .entry " + name_ + "(");
  } else if (ret) {
    out.push_back(".func (.reg ." + ret_bits(*ret) + " %rv) " + name_ + "(");
  } else if (sret && !sret->empty) {
    out.push_back(".func (.param .align " + std::to_string(sret->align) + " .b8 func_retval0[" + std::to_string(sret->size) +
                  "]) " + name_ + "(");
  } else {
    out.push_back(".func " + name_ + "(");
  }
  std::vector<std::string> decls;
  for (size_t k = 0; k < params.size(); k++) {
    if (!is_ptx_param(k)) continue;  // the result, and an empty object, are not parameters
    const Ty &ty = params[k];
    std::string pk = param_name(k);
    if (agg_params[k]) {
      decls.push_back(".param .align " + std::to_string(agg_params[k]->align) + " .b8 " + pk + "[" +
                      std::to_string(agg_params[k]->size) + "]");
      continue;
    }
    // a kernel's bool parameter is the host's one byte; a device function's is 32 bits
    std::string bool_type = kernel ? "u8" : "u32";
    std::string t = (ty.kind == "int" && ty.is_bool) ? bool_type : ptx_type(ty);
    decls.push_back(".param ." + t + " " + pk);
  }
  for (size_t i = 0; i < decls.size(); i++)
    out.push_back("  " + decls[i] + (i + 1 < decls.size() ? "," : ""));
  out.push_back(")");
  return out;
}

std::string Fn::prototype() const {
  std::string text;
  for (const std::string &s : header()) text += s + "\n";
  text.insert(text.size() - 1, ";");
  return text;
}

std::string Fn::text() const {
  std::vector<std::string> out = header();
  if (kernel && maxntid_ > 0) {
    out.push_back(".maxntid " + std::to_string(maxntid_));  // one number, as nvcc writes it: the block's thread count
    if (minctas_ > 0) out.push_back(".minnctapersm " + std::to_string(minctas_));
  }
  out.push_back("{");
  auto count_of = [&](const char *c) { return count.at(c); };
  if (count_of("p") > 0) out.push_back("  .reg .pred %p<" + std::to_string(count_of("p")) + ">;");
  if (count_of("r") > 0) out.push_back("  .reg .b32 %r<" + std::to_string(count_of("r")) + ">;");
  if (count_of("rd") > 0) out.push_back("  .reg .b64 %rd<" + std::to_string(count_of("rd")) + ">;");
  if (count_of("f") > 0) out.push_back("  .reg .f32 %f<" + std::to_string(count_of("f")) + ">;");
  if (count_of("h") > 0) out.push_back("  .reg .b16 %h<" + std::to_string(count_of("h")) + ">;");
  if (count_of("fd") > 0) out.push_back("  .reg .f64 %fd<" + std::to_string(count_of("fd")) + ">;");
  if (frame_ > 0 || sp_set_) {
    out.push_back("  .local .align " + std::to_string(frame_align_) + " .b8 __local_depot" + std::to_string(index_) + "[" +
                  std::to_string(frame_ > 0 ? frame_ : 8) + "];");
  }
  for (const std::string &s : prologue_) out.push_back("  " + s);
  for (const std::string &s : lines) out.push_back(s);
  out.push_back("}");
  std::string text;
  for (const std::string &s : out) text += s + "\n";
  return text;
}

std::string Fn::choice_key(const Node &x) {
  if (long long v = 0; known_int(x, v)) return "=" + std::to_string(v);
  if (x.kind != Node::Atom) return "";
  if (auto it = slot_let_.find(x.text); it != slot_let_.end()) return "$" + it->second;
  return set_target(x.text) ? "" : x.text;
}

bool Fn::choice(const Node &cond, const std::string &pred, const Node *then_f, const Node *else_f) {
  if (!g_select || !then_f || !else_f) return false;
  // the arms: lets of loads from registers and at most two operations that cannot trap, then the set
  auto arm = [&](const Node &f) -> const Node * {
    if (f.items.size() < 2) return nullptr;
    const Node &last = f.items.back();
    if (head_of(last) != "set" || last.items.size() != 3) return nullptr;
    int ops = 0;
    for (size_t i = 1; i + 1 < f.items.size(); i++) {
      const Node &l = f.items[i];
      if (head_of(l) != "let" || l.items.size() != 4 || set_target(l.items[1].text)) return nullptr;
      const Ty ty = parse_type(&l.items[2]);
      if ((ty.kind != "int" && ty.kind != "float") || ty.is_bool) return nullptr;
      const Node &v = l.items[3];
      if (v.kind == Node::Atom) continue;
      const std::string h = head_of(v);
      if (h == "const") continue;
      if (h == "load") {
        if (v.items.size() != 3 || v.items[2].kind != Node::Sym || v.items[2].sig != '$' || !promoted_slot(v.items[2])) return nullptr;
        continue;
      }
      static const std::set<std::string> cheap = {"nadd", "nsub", "wadd", "wsub", "and", "or", "xor", "iconv", "fadd", "fsub", "fmul", "fneg"};
      if (!cheap.count(h) || ++ops > 2) return nullptr;
      for (size_t k = 1; k < v.items.size(); k++)
        if (v.items[k].kind == Node::Sym) return nullptr;
    }
    return &last;
  };
  const Node *a = arm(*then_f), *b = arm(*else_f);
  if (!a || !b || a->items[1].text != b->items[1].text) return false;
  const std::string name = a->items[1].text;
  auto it = regs.find(name);
  if (it == regs.end()) return false;
  const Ty ty = it->second.ty;
  if ((ty.kind != "int" && ty.kind != "float") || ty.is_bool || (type_size(ty) != 4 && type_size(ty) != 8)) return false;
  for (const Node *s : {a, b})
    if (s->items[2].kind == Node::Sym || !token_value(s->items[2]).empty()) return false;
  const std::string dest = it->second.ptx;
  for (const Node *f : {then_f, else_f})
    for (size_t i = 1; i + 1 < f->items.size(); i++) {
      const Node &l = f->items[i];
      if (const Node &v = l.items[3]; head_of(v) == "load") slot_let_[l.items[1].text] = v.items[2].text;
      stmt(l);
    }
  // the values compared and the values chosen are the same: min or max (not of floats: a NaN is not the source's choice)
  std::string op;
  if (auto c = compared_.find(cond.text); c != compared_.end() && ty.kind == "int" && c->second.ty == ptx_type(ty)) {
    const std::string x = choice_key(a->items[2]), y = choice_key(b->items[2]);
    const bool less = c->second.op == "lt" || c->second.op == "le";
    if (!x.empty() && !y.empty() && x != y && (less || c->second.op == "gt" || c->second.op == "ge")) {
      if (x == c->second.a && y == c->second.b) op = less ? "min" : "max";
      else if (x == c->second.b && y == c->second.a) op = less ? "max" : "min";
    }
  }
  const Operand x = operand(a->items[2]), y = operand(b->items[2]);
  expect(ty, x.ty);
  expect(ty, y.ty);
  reg_gen[dest]++;
  reg_vkey.erase(dest);
  set_consts_.erase(name);
  if (!op.empty()) {
    const bool swap = x.text[0] != '%';   // the immediate is the second operand
    emit(op + "." + ptx_type(ty) + " " + dest + ", " + reg_of(swap ? y.text : x.text, ty) + ", " + (swap ? x.text : y.text) + ";");
  } else {
    emit("selp." + ptx_type(ty) + " " + dest + ", " + x.text + ", " + y.text + ", " + pred + ";");
  }
  return true;
}

void Fn::stmt(const Node &s) {
  std::string h = head_of(s);
  if (h != "let" && h != "if") {
    slot_let_.clear();
    compared_.clear();
  }
  const bool unroll = std::exchange(unroll_next_, false);
  if (h == "store") forward_store(s);
  // a store of a shared address in a pointer slot: the slot's twin register gets its shared-state address (addr_space)
  if (h == "store" && g_addr_space && s.items.size() == 4 && s.items[2].kind == Node::Sym && s.items[2].sig == '$' &&
      parse_type(&s.items[1]).kind == "ptr" && addr_space("$" + s.items[2].text) == 'S')
    emit("mov.b32 " + stable_twin("$" + s.items[2].text) + ", " + shared_twin_of(s.items[3]) + ";");
  if (h == "block") {
    bool pending = unroll;  // the marker is for the first loop of this block
    for (size_t i = 1; i < s.items.size(); i++) {
      if (pending && head_of(s.items[i]) == "store" && i + 1 < s.items.size() && head_of(s.items[i + 1]) == "loop") {
        stmt(s.items[i]);
        if (!unroll_loop(s.items[i], s.items[i + 1])) stmt(s.items[i + 1]);
        pending = false;
        i++;
        continue;
      }
      stmt(s.items[i]);
    }
  } else if (h == "let") {
    const Node &v = at(s, 3);
    if (head_of(v) == "bitcast" && v.items.size() == 3 && v.items[2].kind == Node::Sym && v.items[2].sig == '&')
      fn_values_[at(s, 1).text] = v.items[2].text;
    Ty ty = parse_type(&at(s, 2));
    // the memset of a struct slot in registers (EDG's zeroing of an object before its constructor runs): its fields
    // are zero, and the value is the object's alias (scan_aliases took it as a zero range)
    if (const Node &c = at(s, 3); head_of(c) == "call" && c.items.size() == 6 && c.items[2].kind == Node::Sym &&
                                  c.items[2].text == "memset") {
      if (const std::string tok = token_value(c.items[3]); !tok.empty()) {
        long long n = 0, v = 1;
        if (!is_const_int(c.items[5], &n) || !is_const_int(c.items[4], &v) || v != 0) throw BadIR("memset of " + tok + " that is not a zero fill");
        sra_zero_range(tok, n);
        regs[at(s, 1).text] = RegInfo{tok, ty};
        return;
      }
    }
    if (std::string tok = token_rhs(at(s, 3)); !tok.empty()) {
      regs[at(s, 1).text] = RegInfo{tok, ty};
      return;
    }
    // the register held an alias token (a set of a struct slot in registers, below): this let gives it a value again
    if (auto r = regs.find(at(s, 1).text); r != regs.end() && !r->second.ptx.empty() && r->second.ptx[0] == '@') regs.erase(r);
    // what choice() reads: a slot's value, and what is compared
    slot_let_.erase(at(s, 1).text);
    compared_.erase(at(s, 1).text);
    if (head_of(v) == "call") {
      slot_let_.clear();
      compared_.clear();
    } else if (head_of(v) == "load" && v.items.size() == 3 && v.items[2].kind == Node::Sym && v.items[2].sig == '$') {
      slot_let_[at(s, 1).text] = v.items[2].text;
    } else if (ty.is_bool && v.items.size() == 4) {
      const std::string op = head_of(v).substr(0, 2);
      if ((op == "lt" || op == "le" || op == "gt" || op == "ge") && !set_target(at(s, 1).text)) {
        const Ty cty = parse_type(&v.items[1]);
        if (cty.kind == "int" && !cty.is_bool)
          if (const std::string ka = choice_key(v.items[2]), kb = choice_key(v.items[3]); !ka.empty() && !kb.empty())
            compared_[at(s, 1).text] = {op, ptx_type(cty), ka, kb};
      }
    }
    std::string dest = ir_reg(at(s, 1).text, ty);
    const_regs.erase(dest);
    if (set_target(at(s, 1).text)) let_branch_[at(s, 1).text] = branch_id_;
    set_consts_.erase(at(s, 1).text);
    // the register's generation: the same pure operation on the same operands again (an unrolled copy) keeps it, and
    // its facts; any other value is a new one
    if (std::string vk = set_target(at(s, 1).text) ? "" : value_key(at(s, 3)); vk.empty() || reg_vkey[dest] != vk) {
      reg_gen[dest]++;
      if (vk.empty()) reg_vkey.erase(dest);
      else reg_vkey[dest] = vk;
    }
    add_regs.erase(dest);  // what the register held before this let (rval and the fold below say what it holds now)
    ub_regs.erase(dest);
    local_regs.erase(dest);
    shared_twin.erase(dest);
    canonical_.clear();
    rval(at(s, 3), dest, ty);
    canon(dest, ty);
    if (at(s, 3).kind == Node::Atom && regs.count(at(s, 3).text) && shared_regs.count(regs.at(at(s, 3).text).ptx))
      shared_regs.insert(dest);
    if (at(s, 3).kind == Node::Atom && regs.count(at(s, 3).text))
      if (auto tw = shared_twin.find(regs.at(at(s, 3).text).ptx); tw != shared_twin.end()) shared_twin[dest] = tw->second;
    if (at(s, 3).kind == Node::Atom && regs.count(at(s, 3).text) && local_regs.count(regs.at(at(s, 3).text).ptx))
      local_regs[dest] = local_regs.at(regs.at(at(s, 3).text).ptx);
    // a register a set changes later (a merge of an if, a loop-carried value) may hold another address: generic, unless
    // every definition of it has the same space (addr_space)
    if (shared_regs.count(dest) && set_target(at(s, 1).text)) {
      shared_regs.erase(dest);
      shared_twin.erase(dest);
    }
    global_regs.erase(dest);
    nc_regs.erase(dest);
    if (ty.kind == "ptr" && g_addr_space) {
      if (const char sp_ = addr_space(at(s, 1).text); sp_ == 'S') {
        shared_regs.insert(dest);
        // its shared-state address: the one the value's lowering made, a slot's twin, or the generic one converted
        std::string tw;
        const Node &v = at(s, 3);
        if (auto t = shared_twin.find(dest); t != shared_twin.end()) tw = t->second;
        else if (head_of(v) == "load" && v.items.size() == 3 && v.items[2].kind == Node::Sym && v.items[2].sig == '$' &&
                 addr_space("$" + v.items[2].text) == 'S')
          tw = stable_twin("$" + v.items[2].text);
        else tw = shared_twin_of(at(s, 1));
        if (set_target(at(s, 1).text)) {
          const std::string st = stable_twin(at(s, 1).text);
          emit("mov.b32 " + st + ", " + tw + ";");
          tw = st;
        }
        shared_twin[dest] = tw;
      } else if (sp_ == 'G' || sp_ == 'R') {
        global_regs.insert(dest);
        if (sp_ == 'R') nc_regs.insert(dest);
      }
      if (addr_nonnull(at(s, 1).text)) nonnull_regs.insert(dest);
      else nonnull_regs.erase(dest);
    }
    if (local_regs.count(dest) && set_target(at(s, 1).text)) local_regs.erase(dest);
    // an integer operation on constants: its register is known constant (an index of a per-thread array, see token_rhs)
    auto const_operand = [&](const Node &o, long long &k) { return known_int(o, k); };
    if (long long v = 0; !set_target(at(s, 1).text) && (fold_int_op(at(s, 3), const_operand, v) || int_literal_of(at(s, 3), v)))
      const_regs[dest] = v;
    // a comparison of constants: an if on it compiles the branch it takes (see h == "if")
    if (long long v = 0; ty.kind == "int" && ty.is_bool && !set_target(at(s, 1).text) && fold_int_cmp(at(s, 3), const_operand, v))
      const_regs[dest] = v;
    // what the value is as a sum (add_regs, Lin) and its range (ub_regs), for the element addresses: see value_facts. A
    // register a set changes is not used.
    if (at(s, 3).kind == Node::Atom && regs.count(at(s, 3).text) && !set_target(at(s, 1).text)) {
      // a copy of a register: the copy is what the register is
      const std::string &src = regs.at(at(s, 3).text).ptx;
      if (const Lin *a = lin_get(src)) lin_set(dest, *a);
      if (auto u = ub_regs.find(src); u != ub_regs.end()) ub_regs[dest] = u->second;
    }
    if (set_target(at(s, 1).text)) {
      add_regs.erase(dest);
      ub_regs.erase(dest);
    } else {
      value_facts(at(s, 3), dest, ty);
    }
    // a pointer to a struct: the struct's alignment (from the module's aggregate table) is the object's
    if (head_of(at(s, 2)) == "ptr" && at(s, 2).items.size() == 2) {
      const Node &pointee = at(s, 2).items[1];
      if (head_of(pointee) == "const" || head_of(pointee) == "struct") {
        try {
          ptr_align[dest] = aggregate(pointee).align;
        } catch (const Refused &) {
          // not a struct (or not in the table): no alignment is known
        }
      }
    }
  } else if (h == "set") {
    auto it = regs.find(at(s, 1).text);
    if (it == regs.end()) throw BadIR("set of " + at(s, 1).text + " before its let");
    reg_gen[it->second.ptx]++;  // a new value (the facts made from the old one no longer hold)
    reg_vkey.erase(it->second.ptx);
    if (long long v = 0; it->second.ty.kind == "int" && !it->second.ty.is_bool && known_int(at(s, 2), v))
      set_consts_[at(s, 1).text] = {v, branch_id_};
    else
      set_consts_.erase(at(s, 1).text);
    // the address of a struct slot in registers: the register is its alias from here on (scan_aliases took the set only
    // where it is the register's value at each later use: on the let's own path, the ifs between them decided here too)
    if (std::string tok = token_value(at(s, 2)); !tok.empty()) {
      auto lb = let_branch_.find(at(s, 1).text);
      if (lb == let_branch_.end() || lb->second != branch_id_) throw BadIR("set of " + at(s, 1).text + " to a struct slot in registers under a branch");
      it->second.ptx = tok;
      return;
    }
    if (g_addr_space && it->second.ty.kind == "ptr" && addr_space(at(s, 1).text) == 'S')
      emit("mov.b32 " + stable_twin(at(s, 1).text) + ", " + shared_twin_of(at(s, 2)) + ";");
    Operand o = operand(at(s, 2));
    // the front end types `c ? x < y : x > y` as int and sets each comparison into it: 0 or 1
    if (o.ty.is_bool && it->second.ty.kind == "int" && !it->second.ty.is_bool && reg_class(it->second.ty) == "r") {
      emit("selp.u32 " + it->second.ptx + ", 1, 0, " + reg_of(o.text, o.ty) + ";");
      return;
    }
    expect(it->second.ty, o.ty);
    // a bool register is a predicate: its value is copied as a predicate (operand gives one for a bool)
    if (reg_class(it->second.ty) == "p") {
      emit("mov.pred " + it->second.ptx + ", " + o.text + ";");
    } else {
      emit("mov." + ptx_type(it->second.ty) + " " + it->second.ptx + ", " + o.text + ";");
    }
  } else if (h == "copy") {
    // (copy BYTES DST SRC): the bytes of an aggregate, moved through generic addresses, one byte at a time (the IR's
    // copy does not give the alignment of the objects, and a wider access of a struct with alignment 2 is misaligned)
    long long n = static_cast<long long>(as_int(&at(s, 1)));
    if (!token_value(at(s, 2)).empty() || !token_value(at(s, 3)).empty()) {
      // a struct slot in registers: the words move between its fields and memory (see FnCtx::copy_words)
      copy_words(n, at(s, 2), at(s, 3), s.items.size() > 4 ? static_cast<long long>(as_int(&at(s, 4))) : 1);
    } else {
      Operand d = operand(at(s, 2));
      Operand sr_ = operand(at(s, 3));
      std::string dr = reg_of(d.text, d.ty);
      std::string sr = reg_of(sr_.text, sr_.ty);
      // Between two frame slots the alignments are known (the frame keeps each offset aligned to its slot's alignment),
      // so the copy moves words of the widest size that divides the length and both alignments. Through a pointer the
      // alignment is not known: bytes.
      // the alignment of each side: a frame slot's, or a pointer's (its pointee struct's, from the type); bytes otherwise
      auto side_align = [&](const Node &x, const std::string &reg) -> long long {
        if (x.kind == Node::Sym && x.sig == '$') {
          auto it = slot_aligns_.find(x.text);
          return it != slot_aligns_.end() ? it->second : 1;
        }
        auto it = ptr_align.find(reg);
        return it != ptr_align.end() ? it->second : 1;
      };
      long long wa = side_align(at(s, 2), dr), wb = side_align(at(s, 3), sr);
    // the copy's aggregate type gives the alignment of both objects (the IR's last item; absent in older dumps)
    if (s.items.size() > 4) {
      const long long ta = static_cast<long long>(as_int(&at(s, 4)));
      wa = std::max(wa, ta);
      wb = std::max(wb, ta);
    }
      auto fits = [&](long long c) { return n % c == 0 && wa >= c && wa % c == 0 && wb >= c && wb % c == 0; };
      long long w = fits(8) ? 8 : fits(4) ? 4 : fits(2) ? 2 : 1;
      // both sides 16-byte aligned: two 8-byte words per vector access (nvcc's int4 copy)
      const bool vec16 = fits(16) && !param_addr.count(sr);
      if (vec16) {
        for (long long off = 0; off < n; off += 16) {
          std::string a = fresh("rd"), b = fresh("rd");
          emit("ld.v2.u64 {" + a + ", " + b + "}, [" + sr + "+" + std::to_string(off) + "];");
          emit("st.v2.u64 [" + dr + "+" + std::to_string(off) + "], {" + a + ", " + b + "};");
        }
      }
      for (long long off = 0; off < n && !vec16; off += w) {
        std::string t = fresh(piece_reg(static_cast<int>(w)));  // the register that holds a word of this size
        const std::string ty = "u" + std::to_string(w * 8);
        if (g_local_trace && frame_origin.count(sr)) emit("// frame " + frame_origin[sr] + " load");
        std::string sa, da;
        const std::string ss = param_addr.count(sr) ? "" : load_space_of(sr, sa), ds = space_of(dr, da);
        if (const std::string pa = param_at(sr, off); !pa.empty()) emit("ld.param." + ty + " " + t + ", " + pa + ";");
        else emit("ld" + ss + "." + ty + " " + t + ", [" + sa.substr(1, sa.size() - 2) + "+" + std::to_string(off) + "];");
        if (g_local_trace && frame_origin.count(dr)) emit("// frame " + frame_origin[dr] + " store");
        emit("st" + ds + "." + ty + " [" + da.substr(1, da.size() - 2) + "+" + std::to_string(off) + "], " + t + ";");
      }
    }
  } else if (h == "if") {
    Operand c = operand(at(s, 1));
    if (!(reg_class(c.ty) == "p" && !c.text.empty() && c.text[0] == '%')) throw BadIR("if condition is not a bool register");
    const Node *then_f = nullptr, *else_f = nullptr;
    for (size_t i = 2; i < s.items.size(); i++) {
      if (!then_f && head_of(s.items[i]) == "then") then_f = &s.items[i];
      if (!else_f && head_of(s.items[i]) == "else") else_f = &s.items[i];
    }
    if (!then_f) throw BadIR("if without then");
    // a condition known here (a comparison of constants): the branch it takes is the code, as scan_aliases sees it
    // (not when the other branch defines a label: a goto may reach it)
    if (auto k = const_regs.find(c.text);
        k != const_regs.end() && !set_target(at(s, 1).text) && !defines_label(k->second ? else_f : then_f)) {
      const Node *taken = k->second ? then_f : else_f;
      if (taken)
        for (size_t i = 1; i < taken->items.size(); i++) stmt(taken->items[i]);
      return;
    }
    if (choice(at(s, 1), c.text, then_f, else_f)) return;
    slot_let_.clear();
    compared_.clear();
    std::string lab_else = new_label();
    std::string lab_end = new_label();
    const size_t bra_at = lines.size();
    emit("@!" + c.text + " bra " + lab_else + ";");
    const int outer = branch_id_;
    branch_id_ = ++branch_seq_;
    const auto entry = slot_consts;  // each branch starts from it; the join keeps what both agree on
    // the sums the promoted slots hold here (add_regs): the else branch starts from them, and the join keeps those of
    // the slots neither branch stores (when no label in a branch lets another path in); their registers are set here
    std::vector<std::tuple<std::string, Lin, unsigned>> slot_facts;
    for (const std::string &r : add_slot_regs)
      if (const Lin *a = lin_get(r)) slot_facts.emplace_back(r, *a, slot_stores[r]);
    auto memo0 = wide_memo;
    const auto steps0 = row_steps;
    const unsigned epoch0 = label_epoch;
    // an address part made in a branch may move up before this if (FnCtx::hoist_part) when no label lets another path in
    const bool plain_if = !defines_label(then_f) && !(else_f && defines_label(else_f));
    if_heads.push_back({bra_at, plain_if ? &memo0 : nullptr});
    auto keep_slot_facts = [&](bool all) {
      for (const auto &[r, l, n] : slot_facts)
        if (all || slot_stores[r] == n) {
          add_regs[r] = l;
          add_slot_regs.insert(r);
        }
      wide_memo = memo0;
      row_steps = steps0;
      label_epoch = epoch0;
    };
    for (size_t i = 1; i < then_f->items.size(); i++) stmt(then_f->items[i]);
    auto after_then = std::exchange(slot_consts, entry);
    emit("bra " + lab_end + ";");
    label(lab_else);
    if (!defines_label(then_f) && !(else_f && defines_label(else_f))) keep_slot_facts(true);
    branch_id_ = ++branch_seq_;
    if (else_f)
      for (size_t i = 1; i < else_f->items.size(); i++) stmt(else_f->items[i]);
    branch_id_ = outer;
    slot_consts = meet(after_then, slot_consts);
    label(lab_end);
    if_heads.pop_back();
    if (!defines_label(then_f) && !(else_f && defines_label(else_f))) keep_slot_facts(false);
  } else if (h == "loop") {
    // repeat { body; L_cont: step }: break leaves to L_end, continue goes to L_cont (the step), as pathb-stage2 says
    const Node *body_f = nullptr, *step_f = nullptr;
    for (size_t i = 1; i < s.items.size(); i++) {
      if (!body_f && head_of(s.items[i]) == "body") body_f = &s.items[i];
      if (!step_f && head_of(s.items[i]) == "step") step_f = &s.items[i];
    }
    if (!body_f || !step_f) throw BadIR("loop without body and step");
    if (stmt_taken_path(s)) return;
    std::vector<const Node *> hoisted;
    if (g_check_hoist && g_device_checks && g_addr_space && kernel && inline_depth_ == 0) hoisted = hoist_loop_checks(*body_f);
    for (const Node *c : hoisted) hoisted_checks_.insert(c);
    std::string top = new_label();
    std::string lab_cont = new_label();
    std::string lab_end = new_label();
    label(top);
    loops_.push_back({lab_cont, lab_end});
    if_heads.push_back({lines.size(), nullptr});  // nothing moves out of a loop
    const int outer = branch_id_;
    branch_id_ = ++branch_seq_;
    // the head is reached from the entry and the back edge, the step from each continue, the end from each break: at
    // each, the constants of the entry that the loop does not store
    const auto head = unstored(slot_consts, s);
    slot_consts = head;
    for (size_t i = 1; i < body_f->items.size(); i++) stmt(body_f->items[i]);
    label(lab_cont);
    slot_consts = head;
    for (size_t i = 1; i < step_f->items.size(); i++) stmt(step_f->items[i]);
    slot_consts = head;
    branch_id_ = outer;
    loops_.pop_back();
    for (const Node *c : hoisted) hoisted_checks_.erase(hoisted_checks_.find(c));
    if_heads.pop_back();
    emit("bra " + top + ";");
    label(lab_end);
  } else if (h == "switch" && stmt_taken_path(s)) {
    return;
  } else if (h == "switch") {
    // The arms are a flat list with case and default markers (pathb-stage2 section 2). A dispatch chain compares the
    // operand with each case value and branches; the body follows, with C fallthrough between its markers. `break`
    // leaves to the end label (the switch is on the loop stack with no continue label).
    const Node *body_f = nullptr;
    for (size_t i = 1; i < s.items.size(); i++)
      if (!body_f && head_of(s.items[i]) == "body") body_f = &s.items[i];
    if (!body_f) throw BadIR("switch without body");
    Operand v = operand(at(s, 1));
    if (!(v.ty.kind == "int" && !v.ty.is_bool)) throw Refused("switch on a " + v.ty.kind);
    int vsize = type_size(v.ty);
    if (!(vsize == 4 || vsize == 8)) throw Refused("switch on a " + std::to_string(vsize) + "-byte integer (only 32 and 64 bits are lowered)");
    std::string vr = reg_of(v.text, v.ty);
    std::vector<const Node *> items;
    // the body's forms, with the blocks flattened
    std::function<void(const Node &)> expand = [&](const Node &f) {
      if (head_of(f) == "block") {
        for (size_t i = 1; i < f.items.size(); i++) expand(f.items[i]);
      } else {
        items.push_back(&f);
      }
    };
    for (size_t i = 1; i < body_f->items.size(); i++) expand(body_f->items[i]);
    std::string lab_end = new_label();
    struct Arm {
      size_t idx;
      std::string lab;
      bool is_default;
      i128 val;
    };
    std::vector<Arm> arms;
    std::string default_lab;
    for (size_t idx = 0; idx < items.size(); idx++) {
      const Node &it = *items[idx];
      std::string h2 = head_of(it);
      if (h2 == "case") {
        const Node &c = at(it, 1);
        if (head_of(c) != "const") throw BadIR("case value is not a constant");
        Ty cty = parse_type(&at(c, 1));
        if (!same_ty(cty, v.ty)) throw Refused("case of a different type than the switch");
        i128 val = as_int(&at(c, 2));
        for (const Arm &a : arms)
          if (!a.is_default && a.val == val) throw Refused("duplicate case " + i128_text(val));
        arms.push_back(Arm{idx, new_label(), false, val});
      } else if (h2 == "default") {
        if (!default_lab.empty()) throw Refused("two default labels");
        default_lab = new_label();
        arms.push_back(Arm{idx, default_lab, true, 0});
      }
    }
    std::string bits = bits_type(v.ty);
    for (const Arm &a : arms) {
      if (a.is_default) continue;
      std::string q = fresh("p");
      emit("setp.eq." + bits + " " + q + ", " + vr + ", " + imm(v.ty, a.val) + ";");
      emit("@" + q + " bra " + a.lab + ";");
    }
    emit("bra " + (default_lab.empty() ? lab_end : default_lab) + ";");
    loops_.push_back({"", lab_end});
    if_heads.push_back({lines.size(), nullptr});
    const int outer = branch_id_;
    branch_id_ = ++branch_seq_;
    // each arm is reached from the dispatch and by fallthrough, the end by each break: the entry's constants that the
    // switch does not store
    const auto arms_in = unstored(slot_consts, s);
    slot_consts = arms_in;
    for (size_t idx = 0; idx < items.size(); idx++) {
      const Arm *hit = nullptr;
      for (const Arm &a : arms)
        if (a.idx == idx) hit = &a;
      if (hit) {
        label(hit->lab);
        branch_id_ = ++branch_seq_;
        slot_consts = arms_in;
      } else {
        stmt(*items[idx]);
      }
    }
    slot_consts = arms_in;
    branch_id_ = outer;
    loops_.pop_back();
    if_heads.pop_back();
    label(lab_end);
  } else if (h == "label") {
    // code a goto reaches: a set before it is not a register's value on each path to what follows, nor a store's
    // constant a slot's
    branch_id_ = ++branch_seq_;
    slot_consts.clear();
    label(named_label(at(s, 1).text));
  } else if (h == "goto") {
    emit("bra " + named_label(at(s, 1).text) + ";");
  } else if (h == "break") {
    if (loops_.empty()) throw Refused("break outside a loop or switch");
    emit("bra " + loops_.back().second + ";");
  } else if (h == "continue") {
    // the innermost loop: a switch on the stack has no continue label
    const std::pair<std::string, std::string> *enclosing = nullptr;
    for (auto it = loops_.rbegin(); it != loops_.rend(); ++it)
      if (!it->first.empty()) {
        enclosing = &*it;
        break;
      }
    if (!enclosing) throw BadIR("continue outside a loop");
    emit("bra " + enclosing->first + ";");
  } else if (h == "loc" || h == "likely" || h == "unlikely") {
    // source position and branch hints (docs/notes/ubsan.md): no code
  } else if (h == "trap" || h == "unreachable") {
    // (trap) and (unreachable): an illegal instruction on the GPU; the IR spec says unreachable traps
    emit("trap;");
  } else if (h == "ptx-asm") {
    asm_stmt(s);
  } else if (h == "bounds") {
    // (bounds IDX N): traps unless 0 <= IDX < N. One unsigned compare does both ends of a signed index.
    i128 n = as_int(&at(s, 2));
    // a bool index is 0 or 1: only an array of one element needs a test
    if (at(s, 1).kind == Node::Atom && regs.count(at(s, 1).text) && regs.at(at(s, 1).text).ty.is_bool) {
      if (g_device_checks && n < 2) emit((n == 1 ? "@" + regs.at(at(s, 1).text).ptx + " " : std::string()) + "trap;");
      return;
    }
    // an index checked against one element is 0 where it is used (the struct-slot analysis reads it the same way)
    if (n == 1 && at(s, 1).kind == Node::Atom && regs.count(at(s, 1).text)) const_regs[regs.at(at(s, 1).text).ptx] = 0;
    if (!g_device_checks) return;
    Operand v = operand(at(s, 1));
    if (v.ty.kind != "int") throw Refused("bounds of a non-integer");
    std::string uty = v.ty.size * 8 == 64 ? "u64" : "u32";
    std::string q = fresh("p");
    emit("setp.ge." + uty + " " + q + ", " + reg_of(v.text, v.ty) + ", " + i128_text(n) + ";");
    emit("@" + q + " trap;");
  } else if (h == "nonnull") {
    // (nonnull P): a null pointer traps (pathb-stage2 section 4). A null constant always traps.
    if (!token_value(at(s, 1)).empty()) return;  // an alias is the address of a slot
    // the address of a function or of a module object is never null
    if (at(s, 1).kind == Node::Sym && (at(s, 1).sig == '&' || at(s, 1).sig == '@')) return;
    if (!g_device_checks) return;
    // the address of a parameter read in place, or of an element of one
    if (at(s, 1).kind == Node::Atom)
      if (auto r = regs.find(at(s, 1).text); r != regs.end() && param_addr.count(r->second.ptx)) return;
    // a pointer that is never null (Fn::addr_nonnull): the address of a slot or object, or computed from one
    if (g_addr_space && at(s, 1).kind == Node::Atom && addr_nonnull(at(s, 1).text)) return;
    // tested before its loop (hoist_loop_checks)
    if (hoisted_checks_.count(&s)) return;
    Operand p = operand(at(s, 1));
    if (p.ty.kind != "ptr") throw Refused("nonnull of " + form_text(at(s, 1)));
    if (at(s, 1).kind == Node::Atom && g_addr_space)
      if (const std::string r = null_root(at(s, 1).text); r.size() > 1 && r[0] == '^') {
        const std::string q = fresh("p");
        emit("setp.eq.u64 " + q + ", " + r.substr(1) + ", 0;");
        emit("@" + q + " trap;");
        return;
      }
    if (at(s, 1).kind == Node::Atom && g_addr_space)
      if (const std::string r = null_root(at(s, 1).text); !r.empty() && r != at(s, 1).text && regs.count(r)) {
        Node rn = at(s, 1);
        rn.text = r;
        p = operand(rn);
      }
    if (p.text == "0") {
      emit("trap;");
    } else {
      std::string q = fresh("p");
      emit("setp.eq.u64 " + q + ", " + reg_of(p.text, p.ty) + ", 0;");
      emit("@" + q + " trap;");
    }
  } else if (h == "return") {
    if (inline_depth_ > 0) {
      // a return of an inlined body: the value is the call's register, and the code after the call comes next
      if (inline_ret_) {
        if (s.items.size() != 2) throw Refused("return without a value in an inlined function");
        Operand v = operand(at(s, 1));
        expect(*inline_ret_, v.ty);
        if (!inline_dest_.empty() && inline_ret_->is_bool) {
          const std::string q = reg_of(v.text, v.ty);
          emit("or.pred " + inline_dest_ + ", " + q + ", " + q + ";");
        } else if (!inline_dest_.empty()) emit("mov." + ret_bits(*inline_ret_) + " " + inline_dest_ + ", " + reg_of(v.text, v.ty) + ";");
      } else if (s.items.size() > 1) {
        throw Refused("return with a value in a void function");
      }
      emit("bra " + inline_end_ + ";");
    } else if (!ret) {
      if (s.items.size() > 1) throw Refused("return with a value in a void function");
      emit_return();
    } else {
      if (s.items.size() != 2) throw Refused("return without a value in " + name_);
      Operand v = operand(at(s, 1));
      expect(*ret, v.ty);
      if (ret->is_bool) emit("selp.u32 %rv, 1, 0, " + reg_of(v.text, v.ty) + ";");
      else emit("mov." + ret_bits(*ret) + " %rv, " + reg_of(v.text, v.ty) + ";");
      emit("ret;");
    }
  } else if (h == "eval") {
    // an expression statement: only a call, whose value is discarded
    if (!(s.items.size() == 2 && head_of(at(s, 1)) == "call")) throw Refused("eval of " + form_text(at(s, 1)));
    const Node &callee = at(at(s, 1), 2);
    if (callee.kind == Node::Sym && callee.text == "__nfcxx_unroll") {
      // the marker of a #pragma unroll (the rewrite): the statement after it is the loop it is for
      unroll_next_ = g_unroll_loops;
    } else if (callee.kind == Node::Sym && callee.text == "__nfcxx_launch_bounds") {
      // the kernel's __launch_bounds__ (strip_launch_bounds in tools/cuda-rewrite): two constants, for the entry's header
      // (text()); nothing is emitted. In a .func (a kernel body called, not inlined) the hint is dropped, as it is when
      // the arguments are not constants.
      const Node &c = at(s, 1);
      long long nt = 0, mb = 0;
      if (kernel && c.items.size() == 5 && known_int(at(c, 3), nt) && known_int(at(c, 4), mb) && nt > 0 && mb >= 0) {
        maxntid_ = nt;
        minctas_ = mb;
      }
    } else {
      call_site(at(s, 1), "", nullptr);
    }
  } else if (store_stmt(h, s)) {
    // store and store.v (lower_mem.cpp)
  } else {
    throw Refused("statement " + (h.empty() ? form_text(s) : h));
  }
}

void Fn::rval(const Node &x, const std::string &dest, const Ty &dty) {
  std::string h = head_of(x);
  if (h == "call") {
    // The device intrinsics of a kernel are special-register reads and the builtins of lower_call.cpp. Any other callee is
    // a function of the module (call_site).
    Ty ty = parse_type(&at(x, 1));
    expect(dty, ty);
    call_value(x, dest, ty);
    return;
  }
  if (h == "null") {
    // a null pointer (or integer zero) as the value of a let: the same 0 the operand gives (lower_arith.cpp)
    Ty ty = parse_type(&at(x, 1));
    if (ty.is_bool) throw Refused("null of bool");
    expect(dty, ty);
    emit("mov." + ptx_type(ty) + " " + dest + ", 0;");
    return;
  }
  if (h == "gpu") {
    Ty ty = parse_type(&at(x, 1));
    expect(dty, ty);
    std::string n = at(x, 2).text;
    if (!special_register(n)) throw Refused("special register " + n);
    emit("mov.u32 " + dest + ", %" + n + ";");
    return;
  }
  if (h == "const") {
    Ty ty = parse_type(&at(x, 1));
    expect(dty, ty);
    if (ty.kind == "int" && ty.is_bool) {
      emit(bool_const_setp(dest, at(x, 2).text));
    } else {
      Operand o = operand(x);
      emit("mov." + ptx_type(ty) + " " + dest + ", " + o.text + ";");
    }
    return;
  }
  if (memory(h, x, dest, dty)) return;
  if (arith(h, x, dest, dty)) return;
  if (h.empty() && dty.kind == "int" && dty.is_bool) {  // a bool moved: a predicate has no mov
    Operand o = operand(x);
    const std::string q = reg_of(o.text, o.ty);
    emit("or.pred " + dest + ", " + q + ", " + q + ";");
    return;
  }
  if (h.empty()) {   // a bare operand as a value: a move (RVALUE ::= OPERAND)
    Operand o = operand(x);
    emit("mov." + ptx_type(dty) + " " + dest + ", " + o.text + ";");
    if (o.text[0] == '%' && o.ty.kind == "int" && !o.ty.is_bool && o.ty.size == dty.size && o.ty.is_signed == dty.is_signed) canonical_ = dest;
    return;
  }
  throw Refused("expression " + (h.empty() ? form_text(x) : h));
}

// The PTX comparison of a __nfcxx_h{gt,lt,ge,le,eq}2_mask builtin, or nullptr.
static const char *half2_compare(const std::string &name) {
  for (const char *c : {"gt", "lt", "ge", "le", "eq"})
    if (name == std::string("__nfcxx_h") + c + "2_mask") return c;
  return nullptr;
}

// The PTX comparison of a __nfcxx_h{gt,lt,ge,le,eq,ne} builtin (two halves, false for a NaN), or nullptr.
static const char *half_compare(const std::string &name) {
  for (const char *c : {"gt", "lt", "ge", "le", "eq", "ne"})
    if (name == std::string("__nfcxx_h") + c) return c;
  return nullptr;
}

void Fn::call_value(const Node &x, const std::string &dest, const Ty &ty) {
  const Node &callee = at(x, 2);
  std::string name = (callee.kind == Node::Sym && callee.sig == '&') ? callee.text : "";
  if (name == "__nfcxx_dynshared_addr") {
    // The dynamic shared memory of the launch (`extern __shared__ T buf[]`, rewritten by cuda-rewrite.rb): one
    // module-level extern .shared symbol, whose generic address is taken with cvta.shared (see emit_module).
    if (x.items.size() != 3) throw Refused("intrinsic " + name + " takes no arguments");
    if (ty.kind != "ptr") throw Refused("intrinsic " + name + " returns " + ty.kind + ", not a pointer");
    emit(std::string("cvta.shared.u64 ") + dest + ", " + DYNSHARED_SYM + ";");
    shared_regs.insert(dest);
    if (g_addr_space) {
      std::string tw = fresh("r");
      emit(std::string("mov.u32 ") + tw + ", " + DYNSHARED_SYM + ";");
      shared_twin[dest] = tw;
    }
    uses_dynshared = true;
    return;
  }
  if (!name.empty() && FnCtx::call(x, dest, ty)) return;
  if (name == "memset") {
    // (call (ptr void) &"memset" P V N), N a constant: EDG's zeroing of an object before its constructor runs (the
    // value-initialization of llama.cpp's mma tiles). Byte stores (the alignment of P is not known, as for copy); the
    // value is P.
    if (x.items.size() != 6) throw Refused("memset takes (pointer, value, count)");
    const Node &nn = at(x, 5);
    if (head_of(nn) != "const" || nn.items.size() != 3) throw Refused("memset of a size that is not a constant");
    const long long count = static_cast<long long>(as_int(&nn.items[2]));
    if (count < 0 || count > 4096) throw Refused("memset of " + std::to_string(count) + " bytes");
    Operand p = operand(at(x, 3)), v = operand(at(x, 4));
    if (p.ty.kind != "ptr") throw Refused("memset of a non-pointer");
    if (!(v.ty.kind == "int" && type_size(v.ty) == 4)) throw Refused("memset with a value of type " + v.ty.kind);
    const std::string base = reg_of(p.text, p.ty);
    const std::string b = reg_of(v.text, v.ty);  // st.u8 stores the low byte of a 32-bit register, as copy's do
    for (long long i = 0; i < count; i++) emit("st.u8 [" + base + "+" + std::to_string(i) + "], " + b + ";");
    if (ty.kind != "ptr") throw Refused("memset returns a pointer");
    emit("mov.u64 " + dest + ", " + base + ";");
    return;
  }
  if (name == "printf") {
    printf_call(x, dest, ty);
  } else if (find_entry(SCALAR_U32, SCALAR_U32_N, name)) {
    scalar_u32(name, x, dest, ty);
  } else if (find_entry(FLOAT_BUILTINS, FLOAT_BUILTINS_N, name)) {
    float_builtin(name, x, dest, ty);
  } else if (find_entry(FLOAT_TO_INT_BUILTINS, FLOAT_TO_INT_BUILTINS_N, name)) {
    float_to_int_builtin(name, x, dest, ty);
  } else if (name == "__nfcxx_h2pack" || name == "__nfcxx_h2lane0" || name == "__nfcxx_h2lane1") {
    half2_lanes(name, x, dest, ty);
  } else if (find_entry(HALF_BUILTINS, HALF_BUILTINS_N, name) || half_compare(name)) {
    half_builtin(name, x, dest, ty);
  } else if (find_entry(HALF2_BUILTINS, HALF2_BUILTINS_N, name) || name == "__nfcxx_f22h2_rn" ||
             half2_compare(name)) {
    half2_builtin(name, x, dest, ty);
  } else if (name == "__nfcxx_h2f" || name == "__nfcxx_f2h_rn") {
    half_convert(name, x, dest, ty);
  } else {
    call_site(x, dest, &ty);
  }
}

void Fn::scalar_u32(const std::string &name, const Node &x, const std::string &dest, const Ty &ty) {
  const KvOp *e = find_entry(SCALAR_U32, SCALAR_U32_N, name);
  std::vector<Node> args = tail(x, 3);
  if (dest.empty()) throw Refused(name + " has no value");
  if (static_cast<int>(args.size()) != e->n) throw Refused(name + " takes " + std::to_string(e->n) + " argument(s)");
  if (!(ty.kind == "int" && type_size(ty) == 4)) throw Refused(name + " returns " + ty.kind);
  std::vector<std::string> regs_;
  for (const Node &a : args) {
    Operand o = operand(a);
    if (!(o.ty.kind == "int" && o.ty.size == 4)) throw Refused(name + ": argument of type " + o.ty.kind);
    regs_.push_back(reg_of(o.text, o.ty));
  }
  std::string list;
  for (size_t i = 0; i < regs_.size(); i++) list += (i ? ", " : "") + regs_[i];
  emit(std::string(e->op) + " " + dest + ", " + list + ";");
}

void Fn::float_builtin(const std::string &name, const Node &x, const std::string &dest, const Ty &ty) {
  const KvFloatOp *e = find_entry(FLOAT_BUILTINS, FLOAT_BUILTINS_N, name);
  std::vector<Node> args = tail(x, 3);
  if (dest.empty()) throw Refused(name + " has no value");
  if (static_cast<int>(args.size()) != e->n) throw Refused(name + " takes " + std::to_string(e->n) + " argument(s)");
  std::string op = e->op;
  const int size = op.size() > 4 && op.compare(op.size() - 4, 4, ".f64") == 0 ? 8 : 4;
  if (!(ty.kind == "float" && type_size(ty) == size)) throw Refused(name + " returns " + ty.kind + ", not a " + std::to_string(size * 8) + "-bit float");
  std::vector<std::string> regs_;
  for (const Node &a : args) {
    Operand o = operand(a);
    if (!(o.ty.kind == "float" && o.ty.size == size)) throw Refused(name + ": argument of type " + o.ty.kind);
    regs_.push_back(reg_of(o.text, o.ty));
  }
  // exp and log are two instructions: expf(x) = 2^(x * log2(e)) and logf(x) = log2(x) * ln(2), with the scale in the f32
  // hex form (exact constants)
  const std::string ftz = g_fast_math ? ".ftz" : "";
  if (g_fast_math) {
    // -use_fast_math: the square root is approximate, and the approximate instructions flush subnormals
    if (op == "sqrt.rn.f32") op = "sqrt.approx.ftz.f32";
    else if (op == "rsqrt.approx.f32") op = "rsqrt.approx.ftz.f32";
    else if (op == "div.approx.f32") op = "div.approx.ftz.f32";
    else if (op == "lg2.approx.f32") op = "lg2.approx.ftz.f32";
    else if (op == "ex2.approx.f32") op = "ex2.approx.ftz.f32";
  }
  if (e->is_symbol && op == "exp") {
    std::string t = fresh("f");
    emit("mul.rn" + ftz + ".f32 " + t + ", " + regs_[0] + ", 0f3FB8AA3B;");  // log2(e)
    emit("ex2.approx" + ftz + ".f32 " + dest + ", " + t + ";");
  } else if (op == "tanh.approx.f32" && g_sm_num < 75) {
    // tanh.approx is sm_75 and up: 1 - 2 / (2^(2x log2(e)) + 1), with the sign of x (exact at +-inf and 0)
    std::string a = fresh("f"), b = fresh("f"), c = fresh("f"), d = fresh("f");
    emit("abs.f32 " + a + ", " + regs_[0] + ";");
    emit("mul.rn.ftz.f32 " + b + ", " + a + ", 0f4038AA3B;");  // 2 log2(e)
    emit("ex2.approx.ftz.f32 " + b + ", " + b + ";");
    emit("add.rn.ftz.f32 " + b + ", " + b + ", 0f3F800000;");
    emit("div.approx.ftz.f32 " + c + ", 0f40000000, " + b + ";");
    emit("sub.rn.ftz.f32 " + d + ", 0f3F800000, " + c + ";");
    emit("copysign.f32 " + dest + ", " + regs_[0] + ", " + d + ";");
  } else if (e->is_symbol && op == "log") {
    std::string t = fresh("f");
    emit("lg2.approx" + ftz + ".f32 " + t + ", " + regs_[0] + ";");
    emit("mul.rn" + ftz + ".f32 " + dest + ", " + t + ", 0f3F317218;");  // ln(2)
  } else {
    std::string list;
    for (size_t i = 0; i < regs_.size(); i++) list += (i ? ", " : "") + regs_[i];
    emit(op + " " + dest + ", " + list + ";");
  }
}

void Fn::float_to_int_builtin(const std::string &name, const Node &x, const std::string &dest, const Ty &ty) {
  const KvStr *e = find_entry(FLOAT_TO_INT_BUILTINS, FLOAT_TO_INT_BUILTINS_N, name);
  std::vector<Node> args = tail(x, 3);
  if (dest.empty()) throw Refused(name + " has no value");
  if (args.size() != 1) throw Refused(name + " takes 1 argument(s)");
  if (!(ty.kind == "int" && ty.is_signed && type_size(ty) == 4))
    throw Refused(name + " returns " + ty.kind + ", not a 32-bit signed integer");
  Operand v = operand(args[0]);
  if (!(v.ty.kind == "float" && v.ty.size == 4)) throw Refused(name + ": argument of type " + v.ty.kind);
  emit(std::string(e->value) + " " + dest + ", " + reg_of(v.text, v.ty) + ";");
}

// The device prelude's operations on a half, its 16 bits in an unsigned short: one f16 instruction. add, sub and mul are
// .rn unless --fmad=on (then ptxas may contract them, as with nvcc's __hmul and __hadd). min and max are sm_80 instructions
// (min.f32 and max.f32 of the two values before, which treat a NaN and the zeros the same).
void Fn::half_builtin(const std::string &name, const Node &x, const std::string &dest, const Ty &ty) {
  const char *cmp = half_compare(name);
  const KvOp *e = cmp ? nullptr : find_entry(HALF_BUILTINS, HALF_BUILTINS_N, name);
  const int n = cmp ? 2 : e->n;
  std::vector<Node> args = tail(x, 3);
  if (dest.empty()) throw Refused(name + " has no value");
  if (static_cast<int>(args.size()) != n) throw Refused(name + " takes " + std::to_string(n) + " argument(s)");
  if (cmp ? !(ty.kind == "int" && ty.is_bool) : !(ty.kind == "int" && !ty.is_signed && type_size(ty) == 2))
    throw Refused(name + " returns " + ty.kind + (cmp ? ", not a bool" : ", not a 16-bit unsigned integer"));
  std::vector<std::string> regs_;
  for (const Node &a : args) {
    Operand o = operand(a);
    if (!(o.ty.kind == "int" && o.ty.size == 2)) throw Refused(name + ": argument of type " + o.ty.kind);
    std::string t = fresh("h");
    emit("cvt.u16.u32 " + t + ", " + reg_of(o.text, o.ty) + ";");
    regs_.push_back(t);
  }
  if (cmp) {
    emit(std::string("setp.") + cmp + ".f16 " + dest + ", " + regs_[0] + ", " + regs_[1] + ";");
    return;
  }
  std::string r = fresh("h"), op = e->op;
  const bool minmax = op.compare(0, 3, "min") == 0 || op.compare(0, 3, "max") == 0;
  if (minmax && g_sm_num < 80) {
    std::string a = fresh("f"), b = fresh("f"), c = fresh("f");
    emit("cvt.f32.f16 " + a + ", " + regs_[0] + ";");
    emit("cvt.f32.f16 " + b + ", " + regs_[1] + ";");
    emit(op.substr(0, 3) + ".f32 " + c + ", " + a + ", " + b + ";");
    emit("cvt.rn.f16.f32 " + r + ", " + c + ";");
    emit("cvt.u32.u16 " + dest + ", " + r + ";");
    return;
  }
  if (!minmax && op.find(".rn") == std::string::npos && !g_fmad) op.insert(op.find('.'), ".rn");
  std::string list;
  for (size_t i = 0; i < regs_.size(); i++) list += (i ? ", " : "") + regs_[i];
  emit(op + " " + r + ", " + list + ";");
  emit("cvt.u32.u16 " + dest + ", " + r + ";");
}

// The device prelude's lanes of a half2's word: __nfcxx_h2pack(lo, hi) is the word of two halves, __nfcxx_h2lane0 and 1 are
// the halves of a word. Moves between a 32-bit register and two 16-bit ones, which ptxas reads as half selectors of the
// f16 instructions (shifts and masks are integer instructions to it).
void Fn::half2_lanes(const std::string &name, const Node &x, const std::string &dest, const Ty &ty) {
  const bool pack = name == "__nfcxx_h2pack";
  std::vector<Node> args = tail(x, 3);
  if (dest.empty()) throw Refused(name + " has no value");
  if (args.size() != (pack ? 2u : 1u)) throw Refused(name + " takes " + (pack ? "2 arguments" : "1 argument"));
  if (!(ty.kind == "int" && !ty.is_signed && !ty.is_bool && type_size(ty) == (pack ? 4 : 2))) throw Refused(name + " returns " + ty.kind);
  std::vector<std::string> rs;
  for (const Node &a : args) {
    Operand o = operand(a);
    if (!(o.ty.kind == "int" && o.ty.size == (pack ? 2 : 4))) throw Refused(name + ": argument of type " + o.ty.kind);
    rs.push_back(reg_of(o.text, o.ty));
  }
  std::string lo = fresh("h"), hi = fresh("h");
  if (pack) {
    emit("cvt.u16.u32 " + lo + ", " + rs[0] + ";");
    emit("cvt.u16.u32 " + hi + ", " + rs[1] + ";");
    emit("mov.b32 " + dest + ", {" + lo + ", " + hi + "};");
  } else {
    emit("mov.b32 {" + lo + ", " + hi + "}, " + rs[0] + ";");
    emit("cvt.u32.u16 " + dest + ", " + (name.back() == '0' ? lo : hi) + ";");
  }
}

// The device prelude's half2 operations on the packed word (a 32-bit unsigned, x in the low half): add, sub and mul are
// add.f16x2, sub.f16x2 and mul.f16x2 on the b32 register, .rn unless --fmad=on (then ptxas may contract a multiply and
// an add into an fma.rn.f16x2, as with nvcc's __hmul2 and __hadd2); __nfcxx_h2fma_rn is fma.rn.f16x2, and
// __nfcxx_f22h2_rn(lo, hi) is cvt.rn.f16x2.f32 from sm_80 (two cvt.rn.f16.f32 and a mov.b32 before).
void Fn::half2_builtin(const std::string &name, const Node &x, const std::string &dest, const Ty &ty) {
  std::vector<Node> args = tail(x, 3);
  if (dest.empty()) throw Refused(name + " has no value");
  if (!(ty.kind == "int" && !ty.is_signed && type_size(ty) == 4))
    throw Refused(name + " returns " + ty.kind + ", not a 32-bit unsigned integer");
  if (name == "__nfcxx_f22h2_rn") {
    if (args.size() != 2) throw Refused(name + " takes 2 arguments");
    std::vector<std::string> fs;
    for (const Node &a : args) {
      Operand o = operand(a);
      if (!(o.ty.kind == "float" && o.ty.size == 4)) throw Refused(name + ": argument of type " + o.ty.kind);
      fs.push_back(reg_of(o.text, o.ty));
    }
    if (g_sm_num >= 80) {
      emit("cvt.rn.f16x2.f32 " + dest + ", " + fs[1] + ", " + fs[0] + ";");  // the first source is the high half
    } else {
      std::string lo = fresh("h"), hi = fresh("h");
      emit("cvt.rn.f16.f32 " + lo + ", " + fs[0] + ";");
      emit("cvt.rn.f16.f32 " + hi + ", " + fs[1] + ";");
      emit("mov.b32 " + dest + ", {" + lo + ", " + hi + "};");
    }
    return;
  }
  if (const char *cmp = half2_compare(name)) {
    // __h*2_mask: 0xffff in each lane where the comparison holds (false for a NaN)
    if (args.size() != 2) throw Refused(name + " takes 2 arguments");
    std::string rs[2];
    for (int i = 0; i < 2; i++) {
      Operand o = operand(args[static_cast<size_t>(i)]);
      if (!(o.ty.kind == "int" && o.ty.size == 4)) throw Refused(name + ": argument of type " + o.ty.kind);
      rs[i] = reg_of(o.text, o.ty);
    }
    // One instruction that writes the mask, and no predicates: two of them and two selects cost InstantGS's backward render 20 instructions a
    // step, and there are only six predicates.
    emit(std::string("set.") + cmp + ".u32.f16x2 " + dest + ", " + rs[0] + ", " + rs[1] + ";");
    return;
  }
  const KvOp *e = find_entry(HALF2_BUILTINS, HALF2_BUILTINS_N, name);
  if (static_cast<int>(args.size()) != e->n) throw Refused(name + " takes " + std::to_string(e->n) + " argument(s)");
  std::string list;
  for (const Node &a : args) {
    Operand o = operand(a);
    if (!(o.ty.kind == "int" && o.ty.size == 4)) throw Refused(name + ": argument of type " + o.ty.kind);
    list += (list.empty() ? "" : ", ") + reg_of(o.text, o.ty);
  }
  std::string op = e->op;
  if (e->n == 2 && op.compare(0, 3, "min") != 0 && !g_fmad) op.insert(op.find('.'), ".rn");
  emit(op + " " + dest + ", " + list + ";");
}

// The device prelude's half conversions (the __half struct's float conversions): __nfcxx_h2f(bits) is cvt.f32.f16 and
// __nfcxx_f2h_rn(f) is cvt.rn.f16.f32, one instruction each, as nvcc's cuda_fp16.h. The half is its 16 bits in an
// unsigned short, which a register holds as its 32-bit value.
void Fn::half_convert(const std::string &name, const Node &x, const std::string &dest, const Ty &ty) {
  std::vector<Node> args = tail(x, 3);
  if (dest.empty()) throw Refused(name + " has no value");
  if (args.size() != 1) throw Refused(name + " takes 1 argument");
  Operand o = operand(args[0]);
  std::string h = fresh("h");
  if (name == "__nfcxx_h2f") {
    if (!(o.ty.kind == "int" && o.ty.size == 2)) throw Refused(name + ": argument of type " + o.ty.kind);
    if (!(ty.kind == "float" && type_size(ty) == 4)) throw Refused(name + " returns " + ty.kind + ", not a float");
    emit("cvt.u16.u32 " + h + ", " + reg_of(o.text, o.ty) + ";");
    emit("cvt.f32.f16 " + dest + ", " + h + ";");
  } else {
    if (!(o.ty.kind == "float" && o.ty.size == 4)) throw Refused(name + ": argument of type " + o.ty.kind);
    if (!(ty.kind == "int" && !ty.is_signed && type_size(ty) == 2))
      throw Refused(name + " returns " + ty.kind + ", not a 16-bit unsigned integer");
    emit("cvt.rn.f16.f32 " + h + ", " + reg_of(o.text, o.ty) + ";");
    emit("cvt.u32.u16 " + dest + ", " + h + ";");
  }
}

void Fn::printf_call(const Node &x, const std::string &dest, const Ty &ty) {
  if (!(ty.kind == "int" && type_size(ty) == 4)) throw Refused("printf returns " + ty.kind + ", not int");
  if (!(head_of(at(x, 3)) == "variadic" && x.items.size() >= 5 && as_int(&at(at(x, 3), 1)) == 1))
    throw Refused("printf is not a variadic call of one fixed argument");
  const Node &fmt = at(x, 4);
  if (!(fmt.kind == Node::Sym && fmt.sig == '@' && mod && mod->strings.count(fmt.text)))
    throw Refused("printf format must be a string constant");
  std::vector<Node> vargs = tail(x, 5);
  // the operands first (they may emit code), then the layout: each argument at its own size, naturally aligned
  std::vector<Operand> ops;
  for (const Node &a : vargs) ops.push_back(operand(a));
  struct Slot {
    Operand op;
    long long off;
  };
  std::vector<Slot> layout;
  long long off = 0;
  for (const Operand &o : ops) {
    const Ty &t = o.ty;
    if (!((t.kind == "int" && (t.size == 4 || t.size == 8)) || (t.kind == "float" && t.size == 8) || t.kind == "ptr"))
      throw Refused("printf argument of type " + t.kind + " " + std::to_string(t.size) +
                    " bytes (an int of 4 or 8 bytes, a double or a pointer)");
    long long size = t.kind == "ptr" ? 8 : t.size;
    off = (off + size - 1) / size * size;
    layout.push_back(Slot{o, off});
    off += size;
  }
  long long buf = (frame_ + 7) / 8 * 8;
  frame_ = buf + (off + 7) / 8 * 8;
  std::string base = fresh("rd");
  emit("add.u64 " + base + ", " + sp + ", " + std::to_string(buf) + ";");
  for (const Slot &sl : layout) {
    std::string value = reg_of(sl.op.text, sl.op.ty);
    std::string addr = fresh("rd");
    emit("add.u64 " + addr + ", " + base + ", " + std::to_string(sl.off) + ";");
    emit("st." + ptx_type(sl.op.ty) + " [" + addr + "], " + value + ";");
  }
  std::string fmt_reg = fresh("rd");
  emit("cvta.const.u64 " + fmt_reg + ", " + string_const_sym(mod->data_name(fmt.text)) + ";");
  int n = ++nlab;
  std::string N = std::to_string(n);
  emit("{");
  emit("  .param .b64 __pf_fmt_" + N + ";");
  emit("  .param .b64 __pf_buf_" + N + ";");
  emit("  .param .b32 __pf_rv_" + N + ";");
  emit("  st.param.b64 [__pf_fmt_" + N + "], " + fmt_reg + ";");
  emit("  st.param.b64 [__pf_buf_" + N + "], " + base + ";");
  emit("  call (__pf_rv_" + N + "), vprintf, (__pf_fmt_" + N + ", __pf_buf_" + N + ");");
  if (!dest.empty()) emit("  ld.param.b32 " + dest + ", [__pf_rv_" + N + "];");
  emit("}");
  uses_printf = true;
}

void Fn::call_site(const Node &x, const std::string &dest, const Ty *ty) {
  const Node &callee_sym = at(x, 2);
  if (!(callee_sym.kind == Node::Sym && callee_sym.sig == '&')) throw Refused("indirect call");
  const std::string cname = callee_sym.text;
  size_t n = x.items.size();
  if (cname == "__nfcxx_syncthreads") {
    // the block barrier: every thread of the block waits here, and shared memory is visible after it
    if (n != 3) throw Refused("__nfcxx_syncthreads takes no arguments");
    if (!dest.empty()) throw Refused("__nfcxx_syncthreads has no value");
    emit("bar.sync 0;");
    return;
  }
  if (cname == "__nfcxx_threadfence" || cname == "__nfcxx_threadfence_block") {
    // a memory fence visible to the device (membar.gl) or to the block (membar.cta)
    if (n != 3) throw Refused(cname + " takes no arguments");
    if (!dest.empty()) throw Refused(cname + " has no value");
    emit(cname == "__nfcxx_threadfence" ? "membar.gl;" : "membar.cta;");
    return;
  }
  if (cname == "__nfcxx_threadfence_system") {
    // a memory fence visible to the whole system (membar.sys); no operands, no value
    if (n != 3) throw Refused("__nfcxx_threadfence_system takes no arguments");
    if (!dest.empty()) throw Refused("__nfcxx_threadfence_system has no value");
    emit("membar.sys;");
    return;
  }
  if (cname == "__nfcxx_pdl_wait" || cname == "__nfcxx_pdl_launch") {
    // programmatic dependent launch (sm_90+): wait for the prerequisite grid, or let the dependent grid start
    if (n != 3) throw Refused(cname + " takes no arguments");
    if (!dest.empty()) throw Refused(cname + " has no value");
    emit(cname == "__nfcxx_pdl_wait" ? "griddepcontrol.wait;" : "griddepcontrol.launch_dependents;");
    return;
  }
  if (cname == "__nfcxx_clock64") {
    // clock64(): the SM's 64-bit cycle counter
    if (n != 3) throw Refused("__nfcxx_clock64 takes no arguments");
    if (dest.empty()) return;
    if (!(ty && ty->kind == "int" && type_size(*ty) == 8)) throw Refused("__nfcxx_clock64 returns a 64-bit integer");
    emit("mov.u64 " + dest + ", %clock64;");
    return;
  }
  if (cname == "__nfcxx_nanosleep") {
    // nanosleep.u32: suspend the thread for about the given number of nanoseconds (a hint)
    if (n != 4) throw Refused("__nfcxx_nanosleep takes (ns)");
    if (!dest.empty()) throw Refused("__nfcxx_nanosleep has no value");
    Operand nv = operand(at(x, 3));
    if (!(nv.ty.kind == "int" && nv.ty.size == 4)) throw Refused("__nfcxx_nanosleep: argument of type " + nv.ty.kind);
    emit("nanosleep.u32 " + reg_of(nv.text, nv.ty) + ";");
    return;
  }
  if (cname == "__nfcxx_syncthreads_or" || cname == "__nfcxx_syncthreads_and" || cname == "__nfcxx_syncthreads_count") {
    // the block barrier that also ORs or ANDs a predicate over the block (bar.red.or.pred, then 1 or 0 in the result), or
    // counts the threads where it is not 0 (bar.red.popc)
    if (n != 4) throw Refused(cname + " takes (predicate)");
    if (dest.empty()) throw Refused(cname + " has no value");
    if (!(ty && ty->kind == "int" && type_size(*ty) == 4))
      throw Refused(cname + " returns " + (ty ? ty->kind : std::string()) + ", not a 32-bit integer");
    Operand pv = operand(at(x, 3));
    if (!(pv.ty.kind == "int" && pv.ty.size == 4)) throw Refused(cname + ": predicate of type " + pv.ty.kind);
    std::string pr = fresh("p");
    std::string q = fresh("p");
    emit("setp.ne.s32 " + pr + ", " + reg_of(pv.text, pv.ty) + ", 0;");
    if (cname == "__nfcxx_syncthreads_count") {
      emit("bar.red.popc.u32 " + dest + ", 0, " + pr + ";");
      return;
    }
    emit(std::string(cname == "__nfcxx_syncthreads_or" ? "bar.red.or.pred " : "bar.red.and.pred ") + q + ", 0, " + pr + ";");
    emit("selp.s32 " + dest + ", 1, 0, " + q + ";");
    return;
  }
  if (cname == "__nfcxx_assume") {
    // __builtin_assume(x) (tools/cuda-rewrite: __nfcxx_assume((bool)(x))). Without device checks there is no code. With
    // them, x is a check of its own (a false x traps here), marked for Fn::prove_checks: the checks it dominates may use
    // x as a fact, so the assumption is tested once instead of taken on trust.
    if (n != 4) throw Refused("__nfcxx_assume takes one argument");
    if (!dest.empty()) throw Refused("__nfcxx_assume has no value");
    if (!g_device_checks) return;
    Operand v = operand(at(x, 3));
    if (v.ty.kind != "int") throw Refused("__nfcxx_assume: argument of type " + v.ty.kind);
    std::string q = fresh("p");
    if (v.ty.is_bool) {
      if (v.text == "0" || v.text == "1") {
        if (v.text == "0") emit("trap;");
        return;
      }
      emit("not.pred " + q + ", " + reg_of(v.text, v.ty) + ";");
    } else {
      emit("setp.eq." + std::string(type_size(v.ty) == 8 ? "s64 " : "s32 ") + q + ", " + reg_of(v.text, v.ty) + ", 0;");
    }
    emit("// nfcxx-assume " + q);
    if (g_sm_num >= 70) {
      // the warp traps when any of its active threads fails (vote.sync.any): the branch around the trap is the same in
      // every thread, so ptxas still knows the warp is converged after it. A thread's own trap (@q trap) would make it
      // guard each later shuffle with a divergence test and a WARPSYNC copy: llama.cpp's flash_attn_ext_vec tests
      // tid < nthreads before its main loop, and that loop ran so. A failing thread still traps (its own q is in the
      // vote); the others trap with it, as the grid stops at any trap anyway. merge_check_traps keeps it apart.
      const std::string m = fresh("r"), w = fresh("p");
      emit("activemask.b32 " + m + ";");
      emit("vote.sync.any.pred " + w + ", " + q + ", " + m + ";");
      emit("@" + w + " trap;");
    } else {
      emit("@" + q + " trap;");
    }
    return;
  }
  if (cname == "__nfcxx_syncwarp") {
    // the warp barrier of the mask: bar.warp.sync takes the mask (32 bits) as its operand
    if (n != 4) throw Refused("__nfcxx_syncwarp takes one mask argument");
    if (!dest.empty()) throw Refused("__nfcxx_syncwarp has no value");
    Operand mop = operand(at(x, 3));
    if (!(mop.ty.kind == "int" && type_size(mop.ty) == 4)) throw Refused("__nfcxx_syncwarp mask is not a 32-bit integer");
    emit("bar.warp.sync " + reg_of(mop.text, mop.ty) + ";");
    return;
  }
  if (cname == "__cxa_vec_ctor") {
    if (!dest.empty()) throw Refused("__cxa_vec_ctor has no value");
    vec_ctor(x);
    return;
  }
  if (find_entry(DEVICE_INTRINSICS, DEVICE_INTRINSICS_N, cname)) throw Refused("call of intrinsic " + cname + " as a statement");
  Fn *callee = nullptr;
  if (module_fns) {
    auto it = module_fns->find(cname);
    if (it != module_fns->end()) callee = it->second;
  }
  if (!callee) throw Refused("call of " + cname + " (not a function of this module)");
  if (callee->kernel) throw Refused("call of kernel " + cname);
  callee->setup();
  std::vector<Node> args = tail(x, 3);
  if (args.size() != callee->params.size())
    throw Refused("call of " + cname + " with " + std::to_string(args.size()) + " arguments, it takes " +
                  std::to_string(callee->params.size()));
  if (!dest.empty()) {
    if (!callee->ret) throw Refused("call of " + cname + " as a value, but it returns nothing");
    expect(*ty, *callee->ret);
  }
  if (callee->sret && head_of(args[0]) != "sret") throw BadIR("call of " + cname + " without its sret argument");
  if (g_inline_device &&
      (inline_depth_ < g_inline_depth || always_inline(cname) || (inline_depth_ < g_inline_depth + kSmallDepth && small_callee(callee))) &&
      inline_ok(callee) && !keep_big_call(callee)) {
    inline_call(callee, x, dest);
    return;
  }
  for (const Node &a : args)
    if (!token_value(a).empty()) throw BadIR("call of " + cname + " with a struct address, but it is not inlined");
  int nc = ++ncall_;
  std::string c = "$call" + std::to_string(nc);
  emit("{");
  std::vector<std::string> regs_;  // the address of each object argument, or the register of a scalar
  for (size_t k = 0; k < args.size(); k++) {
    // (byval (struct ...) OBJ) and (sret (struct ...) OBJ): the object's address is the argument
    const Node *a = &args[k];
    if (head_of(*a) == "byval" || head_of(*a) == "sret") a = &at(*a, 2);
    Operand o = operand(*a);
    expect(callee->params[k], o.ty);
    regs_.push_back(reg_of(o.text, o.ty));
  }
  // The PTX parameters: a scalar is one .param, a byval struct or union a .param array of its bytes (nvcc's convention).
  // The sret object is not one: the callee's result array is copied into it after the call.
  std::vector<size_t> ps;  // the argument indices that are PTX parameters
  for (size_t k = 0; k < args.size(); k++)
    if (callee->is_ptx_param(k)) ps.push_back(k);
  for (size_t i = 0; i < ps.size(); i++) {
    const size_t k = ps[i];
    std::string K = std::to_string(i);
    const std::optional<AggShape> &agg = callee->agg_params[k];
    if (agg) {
      emit("  .param .align " + std::to_string(agg->align) + " .b8 " + c + "_p" + K + "[" + std::to_string(agg->size) + "];");
      for (auto [off, w] : agg_pieces(agg->size, agg->align)) {
        std::string t = fresh(piece_reg(w));
        emit("  ld." + piece_load(w) + " " + t + ", [" + regs_[k] + "+" + std::to_string(off) + "];");
        emit("  st.param." + piece_store(w) + " [" + c + "_p" + K + "+" + std::to_string(off) + "], " + t + ";");
      }
      continue;
    }
    const Ty &pty = callee->params[k];
    if (pty.kind == "int" && pty.is_bool) {
      // a bool argument is one byte, 0 or 1 (the callee's bool parameter convention); ptxas does not take 8-bit
      // parameters of device functions, so it is 32 bits
      std::string b = fresh("r");
      emit("selp.u32 " + b + ", 1, 0, " + regs_[k] + ";");
      emit("  .param .u32 " + c + "_p" + K + ";");
      emit("  st.param.u32 [" + c + "_p" + K + "], " + b + ";");
    } else {
      emit("  .param ." + ptx_type(pty) + " " + c + "_p" + K + ";");
      emit("  st.param." + ptx_type(pty) + " [" + c + "_p" + K + "], " + regs_[k] + ";");
    }
  }
  std::string list;
  for (size_t i = 0; i < ps.size(); i++) list += (i ? ", " : "") + c + "_p" + std::to_string(i);
  if (callee->sret && !callee->sret->empty) {
    // the result array (func_retval0's shape), read after the call into the object's bytes
    const AggShape &sh = *callee->sret;
    emit("  .param .align " + std::to_string(sh.align) + " .b8 " + c + "_ret[" + std::to_string(sh.size) + "];");
    emit("  call (" + c + "_ret), " + cname + ", (" + list + ");");
    for (auto [off, w] : agg_pieces(sh.size, sh.align)) {
      std::string t = fresh(piece_reg(w));
      emit("  ld.param." + piece_load(w) + " " + t + ", [" + c + "_ret+" + std::to_string(off) + "];");
      emit("  st." + piece_store(w) + " [" + regs_[0] + "+" + std::to_string(off) + "], " + t + ";");
    }
  } else if (!dest.empty() && callee->ret && callee->ret->is_bool) {
    const std::string b = fresh("r");
    emit("  call (" + b + "), " + cname + ", (" + list + ");");
    emit("  setp.ne.u32 " + dest + ", " + b + ", 0;");
  } else if (!dest.empty()) {
    emit("  call (" + dest + "), " + cname + ", (" + list + ");");
  } else {
    emit("  call " + cname + ", (" + list + ");");
  }
  emit("}");
}

// (call void &"__cxa_vec_ctor" ARRAY COUNT SIZE CTOR DTOR): the default construction of an array of class objects (EDG's
// lowering of `T a[N];` when T's default constructor does something, as llama.cpp's mma tiles of half2 do). The count and
// the element size are constants, the constructor is a function of the module, and the destructor is null (device code
// has no exceptions to unwind): one direct call of the constructor per element, at ARRAY + i * SIZE.
// A callee of more than this many IR forms that a function calls at two places or more stays a call there: each inlined
// copy is the callee's whole code (flash attention's tile kernel for a head size of 256 inlined flash_attn_tile_iter,
// about 100K forms and 658K PTX lines after its unrolling, twice).
constexpr size_t kBigCalleeForms = 32768;

static size_t form_count(const Node &x) {
  size_t n = x.kind == Node::List ? 1 : 0;
  for (const Node &c : x.items) n += form_count(c);
  return n;
}

// The calls of name in x, but not those in the branch an if on a comparison of two literals never takes (Fn::stmt does
// not compile it): known holds those conditions' values.
static size_t calls_of(const Node &x, const std::string &name, const std::map<std::string, long long> &known) {
  size_t n = 0;
  if (x.kind == Node::List && x.items.size() > 2 && x.items[0].kind == Node::Atom && x.items[0].text == "call" &&
      x.items[2].kind == Node::Sym && x.items[2].sig == '&' && x.items[2].text == name)
    n++;
  if (head_of(x) == "if" && x.items.size() >= 3 && x.items[1].kind == Node::Atom) {
    if (auto k = known.find(x.items[1].text); k != known.end()) {
      const Node *then_f = nullptr, *else_f = nullptr;
      for (size_t i = 2; i < x.items.size(); i++) {
        if (!then_f && head_of(x.items[i]) == "then") then_f = &x.items[i];
        if (!else_f && head_of(x.items[i]) == "else") else_f = &x.items[i];
      }
      if (then_f && !defines_label(k->second ? else_f : then_f)) {
        const Node *taken = k->second ? then_f : else_f;
        return taken ? calls_of(*taken, name, known) : 0;
      }
    }
  }
  for (const Node &c : x.items) n += calls_of(c, name, known);
  return n;
}

bool Fn::keep_big_call(const Fn *callee) const {
  auto it = big_call_.find(callee);
  if (it != big_call_.end()) return it->second;
  bool keep = false;
  // the bools that are a comparison of two literals (an `if constexpr` the front end left as an if), not changed by a set
  std::map<std::string, long long> known;
  std::set<std::string> sets;
  std::function<void(const Node &)> find = [&](const Node &x) {
    const std::string h = head_of(x);
    if (h == "set" && x.items.size() >= 2 && x.items[1].kind == Node::Atom) sets.insert(x.items[1].text);
    auto literal = [](const Node &o, long long &v) {
      i128 lit = 0;
      if (!literal_int(&o, &lit)) return false;
      v = static_cast<long long>(lit);
      return true;
    };
    if (long long v = 0; h == "let" && x.items.size() == 4 && fold_int_cmp(x.items[3], literal, v)) known[x.items[1].text] = v;
    for (const Node &c : x.items) find(c);
  };
  for (const Node *s : body_) find(*s);
  for (const std::string &r : sets) known.erase(r);
  size_t calls = 0;
  for (const Node *s : body_) calls += calls_of(*s, callee->name(), known);
  if (calls > 1) {
    const Node *form = callee->form_.get();
    std::unique_ptr<Node> loaded;
    if (!form) {
      loaded = callee->load_();
      form = loaded.get();
    }
    keep = form_count(*form) > kBigCalleeForms;
  }
  big_call_[callee] = keep;
  return keep;
}

bool Fn::small_callee(const Fn *callee) const {
  const int limit = g_inline_small >= 0 ? g_inline_small : (g_inline_depth < 4 ? 150 : 0);
  if (limit == 0) return false;
  auto it = small_call_.find(callee);
  if (it != small_call_.end()) return it->second;
  const Node *form = callee->form_.get();
  std::unique_ptr<Node> loaded;
  if (!form) {
    loaded = callee->load_();
    form = loaded.get();
  }
  bool forced = false;
  for (const Node &f : form->items)
    if (head_of(f) == "always-inline") forced = true;
  const bool small = form_count(*form) <= static_cast<size_t>(forced ? limit : limit / 3);
  small_call_[callee] = small;
  return small;
}

bool Fn::inline_ok(const Fn *callee) const {
  if (callee->kernel || callee->recursive) return false;
  for (size_t k = 0; k < callee->params.size(); k++)
    if (callee->params[k].kind == "int" && callee->params[k].is_bool) return false;
  const Node *form = callee->form_.get();
  std::unique_ptr<Node> loaded;
  if (!form) {
    loaded = callee->load_();
    form = loaded.get();
  }
  for (const Node &f : form->items)
    if (contains_printf(f)) return false;
  return true;
}

bool Fn::writes_only_slots(const Node &x, int depth) const {
  std::string h = head_of(x);
  if (h == "copy" || h == "store.v" || h == "ptx-asm") return false;
  if (h == "store" && !(x.items.size() == 4 && x.items[2].kind == Node::Sym && x.items[2].sig == '$')) return false;
  if (h == "call") {
    const Node &sym = at(x, 2);
    if (depth == 0 || !module_fns || !(sym.kind == Node::Sym && sym.sig == '&')) return false;
    auto it = module_fns->find(sym.text);
    if (it == module_fns->end() || it->second->kernel) return false;
    if (!body_writes_only_slots(it->second, depth - 1)) return false;
  }
  for (const Node &c : x.items)
    if (!writes_only_slots(c, depth)) return false;
  return true;
}

bool Fn::body_writes_only_slots(const Fn *f, int depth) const {
  const Node *form = f->form_.get();
  std::unique_ptr<Node> loaded;
  if (!form) {
    loaded = f->load_();
    form = loaded.get();
  }
  for (size_t i = 2; i < form->items.size(); i++) {
    std::string h = head_of(form->items[i]);
    if (h == "ret" || h == "params" || h == "static" || h == "weak" || h == "always-inline" || h == "slot") continue;
    if (!writes_only_slots(form->items[i], depth)) return false;
  }
  return true;
}

void Fn::inline_call(Fn *callee, const Node &x, const std::string &dest) {
  // The callee's body is read from its form here, since a callee compiled before this one has released its own.
  const Node *form = callee->form_.get();
  std::unique_ptr<Node> loaded;
  if (!form) {
    loaded = callee->load_();
    form = loaded.get();
  }
  std::vector<const Node *> body;
  for (size_t i = 2; i < form->items.size(); i++) {
    std::string h = head_of(form->items[i]);
    if (h != "ret" && h != "params" && h != "static" && h != "weak" && h != "always-inline" && h != "slot") body.push_back(&form->items[i]);
  }
  // The callee's frame is part of this one: its slots are rebased to the frame made here for the call.
  // One frame region per callee in this function: inlined bodies never overlap in time (no recursion, and a body's locals
  // are dead when its code ends), so the later calls of the callee use the region the first one made.
  int base = 0;
  if (auto it = inline_base_.find(callee); it != inline_base_.end()) {
    base = it->second;
  } else if (callee->frame_ > 0) {
    base = static_cast<int>(alloc_frame(callee->frame_, callee->frame_align_));
    inline_base_[callee] = base;
  }
  bool pure = true;
  for (const Node *s : body) pure = pure && writes_only_slots(*s, 6);
  // The parameters are registers of the callee's own. A scalar is the argument's register. A struct passed by value is
  // copied into the callee's frame, as a call copies it into its parameter (its bytes are the callee's to change). The
  // sret result is the object the caller gives: the callee writes it where the call would have, so its register is it.
  std::map<std::string, RegInfo> callee_regs;
  std::set<std::string> token_params;  // the parameters that are alias tokens (a struct slot's address)
  std::vector<Node> args = tail(x, 3);
  for (size_t k = 0; k < args.size(); k++) {
    std::string tok = token_value(args[k]);
    // a struct slot in registers passed by value: the callee only reads it (scan_aliases checked), so its fields are read
    if (tok.empty() && head_of(args[k]) == "byval" && args[k].items.size() == 3) {
      tok = token_value(at(args[k], 2));
      if (!tok.empty() && !reads_only(body, "%" + std::to_string(k)))
        throw BadIR("inlined " + callee->name() + " writes its by-value copy of a struct slot in registers");
    }
    if (!tok.empty()) {
      callee_regs["%" + std::to_string(k)] = RegInfo{tok, callee->params[k]};
      token_params.insert("%" + std::to_string(k));
      continue;
    }
    if (callee->sret && k == 0) {
      Operand o = operand(at(args[k], 2));
      callee_regs["%0"] = RegInfo{reg_of(o.text, o.ty), Ty{"ptr", -1, false, false}};
    } else if (callee->agg_params[k] && pure && reads_only(body, "%" + std::to_string(k))) {
      // read-only, in a body that writes nothing else: the struct is read where the caller has it, with no copy
      Operand o = operand(at(args[k], 2));
      callee_regs["%" + std::to_string(k)] = RegInfo{reg_of(o.text, o.ty), callee->params[k]};
    } else if (callee->agg_params[k]) {
      const AggShape &sh = *callee->agg_params[k];
      Operand o = operand(at(args[k], 2));
      const std::string src = reg_of(o.text, o.ty);
      const long long at_off = base + callee->agg_off_[k];
      for (auto [off, w] : agg_pieces(sh.size, sh.align)) {
        std::string t = fresh(piece_reg(w));
        emit("ld." + piece_load(w) + " " + t + ", [" + src + "+" + std::to_string(off) + "];");
        emit("st." + piece_store(w) + " [" + sp + "+" + std::to_string(at_off + off) + "], " + t + ";");
      }
      std::string r = fresh("rd");
      emit("add.u64 " + r + ", " + sp + ", " + std::to_string(at_off) + ";");
      callee_regs["%" + std::to_string(k)] = RegInfo{r, callee->params[k]};
    } else {
      Operand o = operand(args[k]);
      expect(callee->params[k], o.ty);
      callee_regs["%" + std::to_string(k)] = RegInfo{reg_of(o.text, o.ty), callee->params[k]};
    }
  }
  // the spaces of the pointer arguments (Fn::addr_space): the callee's parameters point where they do
  std::map<std::string, char> callee_spaces, callee_nonnull;
  std::map<std::string, std::string> callee_roots;  // Fn::null_root of the arguments, as registers
  for (size_t k = 0; k < args.size() && k < callee->params.size(); k++) {
    const std::string pk = "%" + std::to_string(k);
    auto r = callee_regs.find(pk);
    if (callee->params[k].kind != "ptr" || callee->agg_params[k] || token_params.count(pk) || r == callee_regs.end()) continue;
    if (head_of(args[k]) == "null") callee_spaces[pk] = 0;
    else
      callee_spaces[pk] = shared_regs.count(r->second.ptx)  ? 'S'
                          : nc_regs.count(r->second.ptx)    ? 'R'
                          : global_regs.count(r->second.ptx) ? 'G'
                                                              : 'X';
    const Node &a = args[k];
    const bool nn = (a.kind == Node::Sym && (a.sig == '$' || a.sig == '@' || a.sig == '&')) ||
                    (a.kind == Node::Atom && addr_nonnull(a.text)) || nonnull_regs.count(r->second.ptx);
    callee_nonnull[pk] = nn ? 'N' : 'X';
    if (a.kind == Node::Atom && g_addr_space && g_device_checks)
      if (const std::string root = null_root(a.text); !root.empty()) {
        if (root[0] == '^') {
          callee_roots[pk] = root;
        } else if (regs.count(root)) {
          Node rn = a;
          rn.text = root;
          const Operand o = operand(rn);
          if (o.ty.kind == "ptr" && o.text != "0") callee_roots[pk] = "^" + reg_of(o.text, o.ty);
        }
      }
  }
  auto caller_spaces = std::exchange(addr_spaces_, std::nullopt);
  auto caller_nonnull = std::exchange(addr_nonnull_, {});
  auto caller_param_spaces = std::exchange(param_spaces_, std::move(callee_spaces));
  auto caller_param_nonnull = std::exchange(param_nonnull_, std::move(callee_nonnull));
  auto caller_param_roots = std::exchange(param_roots_, std::move(callee_roots));
  auto caller_null_root = std::exchange(null_root_, {});
  auto caller_twins = std::exchange(stable_twins_, {});
  std::map<std::string, int> callee_slots;
  {
    const auto &placed = inline_slot_off_[callee];
    for (const auto &[name, off] : callee->slots) {
      auto p = placed.find(name);
      callee_slots[name] = p == placed.end() ? -1 : p->second;
    }
  }
  const Fn *caller_callee = std::exchange(inline_callee_, callee);
  // This function's registers, slots and labels are set aside while the body is compiled.
  std::map<std::string, RegInfo> caller_regs = std::exchange(regs, std::move(callee_regs));
  std::map<std::string, int> caller_slots = std::exchange(slots, std::move(callee_slots));
  // the callee's slots have the callee's alignments (a copy between them uses those, not the caller's of the same name)
  std::map<std::string, long long> caller_aligns = std::exchange(slot_aligns_, callee->slot_aligns_);
  std::map<std::string, RegInfo> caller_promoted = std::exchange(promoted, {});
  std::map<std::string, long long> caller_const = std::exchange(const_slots, {});
  // The callee's pointer slots that carry an alias token stay as they are, and its struct slots are its own (not
  // promoted here): this function's struct slots are not visible to the callee's names.
  AliasFields callee_alias;
  // one scan for each parameter, as the scans that let the calls take their structs (scan_aliases' call_uses): two
  // parameters are two objects, whose fields do not overlap
  for (const std::string &p : token_params) {
    AliasFields one;
    scan_aliases(body, {}, {p}, inline_depth_ + 1, one);
    callee_alias.ok = callee_alias.ok && one.ok;
    callee_alias.carriers.insert(one.carriers.begin(), one.carriers.end());
  }
  if (!callee_alias.ok) throw BadIR("inlined " + callee->name() + " takes a struct address outside the alias forms");
  std::set<std::string> caller_sra = std::exchange(sra_slots, {});
  std::set<std::string> caller_carriers = std::exchange(carrier_slots, callee_alias.carriers);
  std::map<std::string, std::string> caller_carrier_val = std::exchange(carrier_val, {});
  auto caller_carrier_vals = std::exchange(carrier_vals, {});
  promote_slots(body, callee->slot_types_);
  // the callee's own struct slots live in registers too: planned as for its own compile (a fresh scope), with the caller's
  // fields and carriers kept (the callee's aliases of the caller's tokens use them)
  auto caller_sizes = std::exchange(slot_sizes_, callee->slot_sizes_);
  auto caller_types = std::exchange(slot_types_, callee->slot_types_);
  auto caller_body = std::exchange(body_, body);
  const int caller_sra_scope = sra_scope;
  std::map<std::string, RegInfo> caller_fields = std::exchange(sra_fields, {});
  const std::set<std::string> kept_carriers = carrier_slots;
  // planned at the depth the body is compiled at (the calls it makes are inlined or not as the emitter decides)
  inline_depth_++;
  plan_struct_slots();
  inline_depth_--;
  sra_fields.insert(caller_fields.begin(), caller_fields.end());
  carrier_slots.insert(kept_carriers.begin(), kept_carriers.end());
  std::map<std::string, std::string> caller_labels = std::exchange(named_labels_, {});
  std::vector<std::pair<std::string, std::string>> caller_loops = std::exchange(loops_, {});
  std::map<std::string, std::string> caller_fn_values = std::exchange(fn_values_, {});
  std::map<std::string, int> caller_let_branch = std::exchange(let_branch_, {});
  auto caller_set_consts = std::exchange(set_consts_, {});
  // the callee's slots are its own (a caller's slot it reaches has its address taken, so has no constant)
  auto caller_slot_consts = std::exchange(slot_consts, {});
  std::string caller_dest = std::exchange(inline_dest_, dest);
  std::string caller_scope = std::exchange(trace_scope, callee->name());
  std::string caller_end = std::exchange(inline_end_, new_label());
  std::optional<Ty> caller_ret = std::exchange(inline_ret_, callee->ret);
  inline_depth_++;
  for (const Node *s : body) stmt(*s);
  inline_depth_--;
  label(inline_end_);
  regs = std::move(caller_regs);
  slots = std::move(caller_slots);
  slot_aligns_ = std::move(caller_aligns);
  promoted = std::move(caller_promoted);
  const_slots = std::move(caller_const);
  named_labels_ = std::move(caller_labels);
  loops_ = std::move(caller_loops);
  fn_values_ = std::move(caller_fn_values);
  let_branch_ = std::move(caller_let_branch);
  set_consts_ = std::move(caller_set_consts);
  slot_consts = std::move(caller_slot_consts);
  inline_dest_ = std::move(caller_dest);
  inline_end_ = std::move(caller_end);
  inline_ret_ = caller_ret;
  trace_scope = std::move(caller_scope);
  sra_slots = std::move(caller_sra);
  carrier_slots = std::move(caller_carriers);
  carrier_val = std::move(caller_carrier_val);
  carrier_vals = std::move(caller_carrier_vals);
  slot_sizes_ = std::move(caller_sizes);
  slot_types_ = std::move(caller_types);
  body_ = std::move(caller_body);
  sra_scope = caller_sra_scope;
  sra_fields = std::move(caller_fields);
  addr_spaces_ = std::move(caller_spaces);
  addr_nonnull_ = std::move(caller_nonnull);
  param_nonnull_ = std::move(caller_param_nonnull);
  param_roots_ = std::move(caller_param_roots);
  null_root_ = std::move(caller_null_root);
  inline_callee_ = caller_callee;
  param_spaces_ = std::move(caller_param_spaces);
  stable_twins_ = std::move(caller_twins);
}

void Fn::promote_slots(const std::vector<const Node *> &body, const std::map<std::string, Ty> &types) {
  promoted.clear();
  if (!g_promote_slots) return;
  std::map<std::string, int> all, whole;
  for (const Node *s : body) count_slot_uses(*s, all, whole, types);
  for (const auto &[name, ty] : types) {
    // every use of the slot is a whole load or store of its type: no address is taken, nothing is a part of it
    if (carrier_slots.count(name)) continue;
    if (!register_slot_type(ty) || whole[name] == 0 || all[name] != whole[name]) continue;
    promoted[name] = RegInfo{fresh(ty.kind == "int" && ty.is_bool ? "r" : reg_class(ty)), ty};
  }
}

// --unroll=loops: why a loop marked by #pragma unroll is left a loop (NFCXX_UNROLL_LOG=1 prints it to stderr).
static bool unroll_reject(const char *why, const Node &init) {
  if (std::getenv("NFCXX_UNROLL_LOG"))
    std::fprintf(stderr, "unroll: %s (counter %s)\n", why,
                 init.items.size() > 2 ? init.items[2].text.c_str() : "?");
  return false;
}

// The unroll of a loop, shared by Fn::unroll_loop and the struct-slot analysis (which must see the same copies): the
// counter slot, the values it takes and the statements of each copy. unroll_plan returns "" and fills p when the loop is
// unrolled, else why it is not.
// An integer literal (const T N) of a 1- to 8-byte integer type (not a bool): its value (a let of it is a constant the
// way a folded operation's is; the IR optimizer's propagation leaves such lets).
static bool int_literal_of(const Node &rhs, long long &out) {
  if (head_of(rhs) != "const" || rhs.items.size() != 3) return false;
  Ty t;
  try {
    t = parse_type(&rhs.items[1]);
  } catch (const Refused &) {
    return false;
  }
  if (t.kind != "int" || t.is_bool || !(t.size == 1 || t.size == 2 || t.size == 4 || t.size == 8)) return false;
  i128 v = 0;
  if (!literal_int(&rhs, &v)) return false;
  out = static_cast<long long>(v);
  return true;
}

// An integer comparison of two known values: out is 1 or 0 (the bool). The operands are the comparison type's values
// (fold_int_op's, sign-extended when signed); an unsigned comparison looks at the type's bits.
static bool fold_int_cmp(const Node &rhs, const std::function<bool(const Node &, long long &)> &val, long long &out) {
  const std::string h = head_of(rhs);
  const std::string op = h.substr(0, h.find('.'));
  const std::string sfx = h.find('.') == std::string::npos ? "" : h.substr(h.find('.') + 1);
  if (rhs.items.size() != 4 || sfx == "f") return false;
  if (op != "lt" && op != "le" && op != "gt" && op != "ge" && op != "eq" && op != "ne") return false;
  Ty t;
  try {
    t = parse_type(&rhs.items[1]);
  } catch (const Refused &) {
    return false;
  }
  if (t.kind != "int" || !(t.size == 1 || t.size == 2 || t.size == 4 || t.size == 8)) return false;
  long long a = 0, b = 0;
  if (!val(rhs.items[2], a) || !val(rhs.items[3], b)) return false;
  const int bits = t.size * 8;
  const unsigned long long mask = bits == 64 ? ~0ull : (1ull << bits) - 1;
  const unsigned long long ua = static_cast<unsigned long long>(a) & mask, ub = static_cast<unsigned long long>(b) & mask;
  auto sx = [&](unsigned long long u) -> long long {
    if (bits < 64 && (u >> (bits - 1))) u |= ~mask;
    return static_cast<long long>(u);
  };
  const bool is_unsigned = sfx == "u" || (sfx.empty() && !t.is_signed);
  int c = 0;  // -1, 0, 1: a against b
  if (is_unsigned) c = ua < ub ? -1 : ua > ub ? 1 : 0;
  else c = sx(ua) < sx(ub) ? -1 : sx(ua) > sx(ub) ? 1 : 0;
  if (op == "lt") out = c < 0;
  else if (op == "le") out = c <= 0;
  else if (op == "gt") out = c > 0;
  else if (op == "ge") out = c >= 0;
  else if (op == "eq") out = c == 0;
  else out = c != 0;
  return true;
}

void FnCtx::lin_add(Lin &l, const std::string &s, long long m, bool varies) {
  for (LinTerm &t : l.t)
    if (t.s == s) {
      t.m += m;
      t.varies = t.varies || varies;
      return;
    }
  l.t.push_back({s, m, varies, gen_of(s)});
}

const Lin *FnCtx::lin_get(const std::string &r) {
  auto it = add_regs.find(r);
  if (it == add_regs.end()) return nullptr;
  bool ok = it->second.w.empty() || gen_of(it->second.w) == it->second.wg;
  for (const LinTerm &t : it->second.t) ok = ok && gen_of(t.s) == t.g;
  if (ok) return &it->second;
  add_regs.erase(it);
  return nullptr;
}

void FnCtx::lin_set(const std::string &r, Lin l) {
  l.wg = gen_of(l.w);
  for (LinTerm &t : l.t) t.g = gen_of(t.s);
  add_regs[r] = std::move(l);
}

// The key of a let's value when it is a pure operation of registers and constants (the special registers, a load of a
// promoted slot: its stores so far and the labels so far say which value it is), with each register named with its
// generation; "" otherwise (a load, a call, ...). A let whose key is its register's last one gives it the same value
// again (an unrolled copy of a statement whose operands did not change): the register keeps its generation.
std::string Fn::value_key(const Node &rv) {
  std::string out;
  std::function<bool(const Node &)> put = [&](const Node &n) -> bool {
    if (n.kind == Node::Atom) {
      if (!n.text.empty() && n.text[0] == '%') {
        auto r = regs.find(n.text);
        if (r == regs.end() || set_target(n.text)) return false;
        out += gname(r->second.ptx);
      } else {
        out += n.text;
      }
      return true;
    }
    if (n.kind == Node::Sym) {
      out += n.sig;
      out += n.text;
      return true;
    }
    if (n.kind == Node::Str) return false;
    static const std::set<std::string> pure = {"wadd", "wsub", "wmul", "nadd", "nsub", "nmul", "and", "or", "xor",
                                               "cshl", "cshr", "iconv", "bitcast", "offset", "index", "const", "eq",
                                               "ne", "lt.s", "lt.u", "le.s", "le.u", "not", "wneg"};
    const std::string h = head_of(n);
    out += '(';
    if (h == "load" && n.items.size() == 3) {
      const RegInfo *p = promoted_slot(n.items[2]);
      if (!p) return false;
      out += "load " + p->ptx + " " + std::to_string(slot_stores[p->ptx]) + " " + std::to_string(label_epoch);
      // the counter of an unrolled copy (Fn::unroll_loop) has its copy's constant with no store: the constant is the value
      if (n.items[2].kind == Node::Sym) {
        if (auto c = const_slots.find(n.items[2].text); c != const_slots.end()) out += " c" + std::to_string(c->second);
        if (auto c = slot_consts.find(n.items[2].text); c != slot_consts.end()) out += " k" + std::to_string(c->second.first);
      }
    } else if (h == "call" && n.items.size() == 3 && n.items[2].kind == Node::Sym &&
               (n.items[2].text.rfind("__nfcxx_tid_", 0) == 0 || n.items[2].text.rfind("__nfcxx_ntid_", 0) == 0 ||
                n.items[2].text.rfind("__nfcxx_ctaid_", 0) == 0 || n.items[2].text.rfind("__nfcxx_nctaid_", 0) == 0)) {
      out += "call " + n.items[2].text;
    } else if (pure.count(h) || (g_int_gpu && (h == "cdiv" || h == "crem"))) {
      for (const Node &c : n.items) {
        if (!put(c)) return false;
        out += ' ';
      }
    } else if (n.items.empty() || n.items[0].kind != Node::Atom) {
      return false;
    } else if (h == "ptr" || h == "array" || h == "struct" || h == "fn") {
      out += form_text(n);   // a type
    } else {
      return false;
    }
    out += ')';
    return true;
  };
  return put(rv) ? out : "";
}

// The facts of a let's value for the element addresses (lower_mem's index): the range of a 32-bit integer (ub_regs) and the
// value as a sum (add_regs, Lin). rv is the let's operation, dest its register (no set changes it), ty its type.
//
// A sum must be exact: the value the operation computes, not one modulo 2^32. That holds for nadd, nsub and nmul, the
// signed arithmetic the IR marks as not overflowing (pathb-dump --nsw: C++ leaves its overflow undefined, and nvcc assumes
// it away too), and for an unsigned or signed add or multiply whose operands' ranges keep the result below 2^31
// (threadIdx.y * 32 + (threadIdx.x & ~7) + c in flash_attn_ext_vec, an unsigned sum). A wrapping form is not taken
// otherwise: NFCXX_CUDA_NSW=0 leaves no marks, and an int index is then lowered as its 32-bit value.
//   x + c, x - c         the operand's sum and the constant (an index plus a constant: the load's offset)
//   x + y (in range)     a new 32-bit sum of the operand's part and y, with the operand's constant (a constant between
//                        two terms, threadIdx.y * 32 + k0 + threadIdx.x / 8, still goes last)
//   x * c, x << c        the operand's sum times c (x << c only in range: C++20 defines the shift's overflow)
//   x * n (nmul)         x = W + M * S + K: (W * n + M * (S * n)) + K * n, the products in 64 bits (mul.wide) and K * n
//                        the part that varies between unrolled copies (the rows (r + c) * nb11 of flash_attn_ext_vec)
//   (iconv) x            the operand's sum, when the range shows the conversion keeps the value
// Every 64-bit part is computed modulo 2^64; as the exact value fits 32 bits, the sum is that value sign-extended. The
// facts only change addresses: the int register keeps its 32-bit value for every other use (a bounds check tests it).
void Fn::value_facts(const Node &rv, const std::string &dest, const Ty &ty) {
  const std::string h = head_of(rv);
  // (a literal that is not an integer is not a known integer: the facts never refuse a form)
  auto kint = [&](const Node &o, long long &k) {
    try {
      return known_int(o, k);
    } catch (const BadIR &) {
      return false;
    }
  };
  // the PTX register of an operand that is a let's register (not changed by a set), or ""
  auto reg = [&](const Node &o) -> std::string {
    if (o.kind != Node::Atom || !regs.count(o.text) || set_target(o.text)) return "";
    return regs.at(o.text).ptx;
  };
  auto i32_ty = [](const Ty &t) { return t.kind == "int" && !t.is_bool && t.size == 4; };
  // the operand is in [0, u]: a constant, a register of ub_regs, or an unsigned integer narrower than 4 bytes
  auto ub_of = [&](const Node &o, long long &u) -> bool {
    long long k = 0;
    if (kint(o, k)) {
      u = k;
      return k >= 0;
    }
    const std::string r = reg(o);
    if (r.empty()) return false;
    if (auto it = ub_regs.find(r); it != ub_regs.end()) {
      u = it->second;
      return true;
    }
    const Ty &t = regs.at(o.text).ty;
    if (t.kind == "int" && !t.is_bool && !t.is_signed && t.size < 4) {
      u = (1LL << (8 * t.size)) - 1;
      return true;
    }
    return false;
  };
  constexpr long long kMax31 = 0x7fffffffLL;
  if (i32_ty(ty)) {
    const long long tmax = ty.is_signed ? kMax31 : 0xffffffffLL;
    const std::string w = wrap_op(h);
    long long u = -1;
    if (h == "call" && rv.items.size() == 3 && rv.items[2].kind == Node::Sym && rv.items[2].sig == '&') {
      // the special registers: a block has at most 1024 threads (64 in z), a grid 2^31 - 1 blocks in x and 65535 in y, z
      static const std::map<std::string, long long> special = {
          {"__nfcxx_tid_x", 1023},        {"__nfcxx_tid_y", 1023},       {"__nfcxx_tid_z", 63},
          {"__nfcxx_ntid_x", 1024},       {"__nfcxx_ntid_y", 1024},      {"__nfcxx_ntid_z", 64},
          {"__nfcxx_ctaid_x", kMax31 - 1}, {"__nfcxx_ctaid_y", 65534},    {"__nfcxx_ctaid_z", 65534},
          {"__nfcxx_nctaid_x", kMax31},   {"__nfcxx_nctaid_y", 65535},   {"__nfcxx_nctaid_z", 65535}};
      if (auto it = special.find(rv.items[2].text); it != special.end()) u = it->second;
    } else if (rv.items.size() == 4 && (w == "and" || w == "wadd" || w == "wmul" || h == "cdiv" || h == "cshr" ||
                                        h == "crem" || h == "cshl")) {
      // (the operands of these are integers: a call's may be a float literal)
      long long a = 0, b = 0, c = 0;
      const bool ka = ub_of(rv.items[2], a), kb = ub_of(rv.items[3], b);
      if (w == "and" && (ka || kb)) {
        // a mask that is not negative bounds the value whatever the other operand is
        u = ka && kb ? std::min(a, b) : (ka ? a : b);
      } else if (w == "wadd" && ka && kb && a + b <= tmax) {
        u = a + b;
      } else if (w == "wmul" && ka && kb && (a == 0 || b <= tmax / a)) {
        u = a * b;
      } else if ((h == "cdiv" || h == "cshr") && ka && kint(rv.items[3], c) && c > 0) {
        u = h == "cdiv" ? a / c : (c < 32 ? a >> c : 0);
      } else if (h == "crem" && kint(rv.items[3], c) && c > 0 && (ka || !ty.is_signed)) {
        u = ka ? std::min(a, c - 1) : c - 1;
      } else if (h == "cshl" && ka && kint(rv.items[3], c) && c >= 0 && c < 31 && (a << c) <= tmax) {
        u = a << c;
      }
    } else if (h == "iconv" && rv.items.size() == 3) {
      long long a = 0;
      if (ub_of(rv.items[2], a) && a <= tmax) u = a;
    }
    if (u >= 0) ub_regs[dest] = u;
  }
  // an 8-byte integer converted from a 4-byte one (dequantize_V's long long i0 of an unsigned in range): its sum, or the
  // register itself, as the value is the same
  if (ty.kind == "int" && !ty.is_bool && ty.size == 8 && h == "iconv" && rv.items.size() == 3 && g_index_fold) {
    const std::string r = reg(rv.items[2]);
    long long u = 0;
    if (r.empty() || !i32_ty(regs.at(rv.items[2].text).ty)) return;
    if (!regs.at(rv.items[2].text).ty.is_signed && !(ub_of(rv.items[2], u) && u <= kMax31)) return;
    if (const Lin *a = lin_get(r)) lin_set(dest, *a);
    else lin_set(dest, Lin{"", {{r, 1, false}}, 0});
    return;
  }
  if (i32_ty(ty)) {
    if (!g_index_fold) return;
    const std::string w = wrap_op(h);
    const bool nsw = (h == "nadd" || h == "nsub" || h == "nmul") && ty.is_signed;
    // the result is exact: marked, or an add or multiply that the range shows does not wrap (and is an int's value)
    auto ur = ub_regs.find(dest);
    const bool exact = nsw || ((w == "wadd" || w == "wmul" || h == "cshl") && ur != ub_regs.end() && ur->second <= kMax31);
    if (!exact && h != "iconv") return;
    // the sum of an operand: its fact (known), or the register itself (an unsigned one only below 2^31, where its sign
    // extension is its value)
    auto lin_of = [&](const Node &o, Lin &l, bool &known) -> bool {
      const std::string r = reg(o);
      if (r.empty() || !i32_ty(regs.at(o.text).ty)) return false;
      if (const Lin *a = lin_get(r)) {
        l = *a;
        known = true;
        return true;
      }
      known = false;
      long long u = 0;
      if (!regs.at(o.text).ty.is_signed && !(ub_of(o, u) && u <= kMax31)) return false;
      l = Lin{"", {{r, 1, false}}, 0};
      return true;
    };
    auto small = [](long long v, int bits) { return v > -(1LL << bits) && v < (1LL << bits); };
    auto fits = [&](const Lin &l) {
      if (l.t.size() > kLinTerms || !small(l.k, 40)) return false;
      for (const LinTerm &t : l.t)
        if (!small(t.m, 31)) return false;
      return true;
    };
    long long c = 0, oc = 0;
    Lin l;
    bool known = false;
    if ((w == "wadd" || w == "wsub") && rv.items.size() == 4) {
      const Node *other = nullptr;
      if (kint(rv.items[3], c)) other = &rv.items[2];
      else if (w == "wadd" && kint(rv.items[2], c)) other = &rv.items[3];
      if (other) {
        // x + c, x - c: the operand's sum and the constant (c may be 0: the first of the unrolled copies of x + c is a
        // sum as the others are)
        if (kint(*other, oc) || !lin_of(*other, l, known)) return;
        l.k = w == "wsub" ? l.k - c : l.k + c;
        if (fits(l)) lin_set(dest, l);
        return;
      }
      // x + y, x - y: the terms of both. When the ranges keep the sum below 2^31 it is one 32-bit term instead: the sum
      // itself, or, when an operand is a value S plus a constant K (K >= 0), S + y plus K (a constant between two terms,
      // threadIdx.y * 32 + k0 + threadIdx.x / 8, still goes last)
      Lin a, b;
      bool ka = false, kb = false;
      if (!lin_of(rv.items[2], a, ka) || !lin_of(rv.items[3], b, kb)) return;
      if (w == "wadd" && ur != ub_regs.end() && ur->second <= kMax31) {
        // an operand as a 32-bit part and a constant: a sum of terms with M >= 0 over registers in range and its K >= 0
        // (the part is then computed in 32 bits, as it is below 2^31), or the register itself
        struct Part {
          std::string r;
          const Lin *l = nullptr;
          long long c = 0, u = 0;
        };
        auto part = [&](const Node &o, const Lin &l, bool k, Part &p) {
          p = Part{reg(o), nullptr, 0, 0};
          if (!ub_of(o, p.u)) return false;
          if (!k || !l.w.empty() || l.t.empty() || l.k < 0) return true;
          long long u = 0;
          for (const LinTerm &t : l.t) {
            auto su = ub_regs.find(t.s);
            if (t.m < 0 || su == ub_regs.end() || (t.m && su->second > kMax31 / t.m)) return true;
            u += t.m * su->second;
            if (u > kMax31) return true;
          }
          p = Part{"", &l, l.k, u};
          return true;
        };
        // the 32-bit register of a part (its terms in 32 bits: below 2^31, so none wraps)
        auto part_reg = [&](const Part &p) {
          if (!p.l) return p.r;
          std::string cur;
          for (const LinTerm &t : p.l->t) {
            if (t.m == 1 && cur.empty()) {
              cur = t.s;
              continue;
            }
            const std::string c0 = cur;
            cur = memo_wide("mad32|" + gname(t.s) + "|" + std::to_string(t.m) + "|" + gname(c0), [&] {
              std::string r = fresh("r");
              if (c0.empty()) emit("mul.lo.s32 " + r + ", " + t.s + ", " + std::to_string(t.m) + ";");
              else emit("mad.lo.s32 " + r + ", " + t.s + ", " + std::to_string(t.m) + ", " + c0 + ";");
              return r;
            });
          }
          return cur;
        };
        Part pa, pb;
        if (part(rv.items[2], a, ka, pa) && part(rv.items[3], b, kb, pb) && pa.u + pb.u <= kMax31) {
          if (!pa.l && !pb.l) return;  // the sum is its own register
          const std::string ra = part_reg(pa), rb = part_reg(pb);
          const std::string t = memo_wide("add32|" + gname(ra) + "|" + gname(rb), [&] {
            std::string r = fresh("r");
            emit("add.s32 " + r + ", " + ra + ", " + rb + ";");
            return r;
          });
          ub_regs[t] = pa.u + pb.u;
          lin_set(dest, Lin{"", {{t, 1, false}}, pa.c + pb.c});
          return;
        }
      }
      const long long sg = w == "wsub" ? -1 : 1;
      if (!b.w.empty()) {
        if (sg < 0) return;
        if (a.w.empty()) {
          a.w = b.w;
        } else {
          std::string t = fresh("rd");
          emit("add.s64 " + t + ", " + a.w + ", " + b.w + ";");
          a.w = t;
        }
      }
      for (const LinTerm &t : b.t) lin_add(a, t.s, sg * t.m, t.varies);
      a.k += sg * b.k;
      if (fits(a)) lin_set(dest, a);
      return;
    }
    if ((w == "wmul" || h == "cshl") && rv.items.size() == 4) {
      const Node *other = nullptr;
      if (h == "cshl") {
        if (kint(rv.items[3], c) && c >= 0 && c < 31) {
          c = 1LL << c;
          other = &rv.items[2];
        }
      } else if (kint(rv.items[3], c)) {
        other = &rv.items[2];
      } else if (kint(rv.items[2], c)) {
        other = &rv.items[3];
      }
      if (other) {
        // x * c: the operand's sum times c
        if (kint(*other, oc) || !lin_of(*other, l, known) || !small(c, 20)) return;
        if (!l.w.empty()) {
          std::string t = fresh("rd");
          emit("mul.lo.s64 " + t + ", " + l.w + ", " + std::to_string(c) + ";");
          l.w = t;
        }
        for (LinTerm &t : l.t) t.m *= c;
        l.k *= c;
        if (fits(l)) lin_set(dest, l);
        return;
      }
      if (h == "cshl") return;
      // x * n with x a sum W + M * S ... + K: (W * n + M * (S * n) ...) + K * n, the products in 64 bits; K * n is the
      // term that varies between the unrolled copies (goes last)
      for (int i = 2; i <= 3; i++) {
        Lin n;
        bool nk = false;
        if (!lin_of(rv.items[i], l, known) || !known || !lin_of(rv.items[5 - i], n, nk)) continue;
        const std::string nr = reg(rv.items[5 - i]);
        std::string part;
        auto add_part = [&](const std::string &x) {
          if (part.empty()) {
            part = x;
          } else {
            const std::string p0 = part;
            part = memo_wide("add64|" + gname(p0) + "|" + gname(x), [&] {
              std::string t = fresh("rd");
              emit("add.s64 " + t + ", " + p0 + ", " + x + ";");
              return t;
            });
          }
        };
        for (const LinTerm &t : l.t) {
          if (t.m == 0) continue;
          add_part(memo_wide("mulw|" + gname(t.s) + "|" + gname(nr) + "|" + std::to_string(t.m), [&] {
            std::string p = fresh("rd");
            emit("mul.wide.s32 " + p + ", " + t.s + ", " + nr + ";");
            if (t.m != 1) {
              std::string q = fresh("rd");
              emit("mul.lo.s64 " + q + ", " + p + ", " + std::to_string(t.m) + ";");
              p = q;
            }
            return p;
          }));
        }
        if (!l.w.empty())
          add_part(memo_wide("mul64r|" + gname(l.w) + "|" + gname(nr), [&] {
            std::string p = fresh("rd");
            emit("mul.lo.s64 " + p + ", " + l.w + ", " + wide_of(nr) + ";");
            return p;
          }));
        if (part.empty() || !small(l.k, 31)) return;
        Lin r{part, {}, 0};
        if (l.k != 0) r.t.push_back({nr, l.k, true});
        lin_set(dest, r);
        return;
      }
      return;
    }
    if (h == "iconv" && rv.items.size() == 3) {
      // a conversion between int and unsigned int of a value in [0, 2^31): the same value
      const std::string r = reg(rv.items[2]);
      const Lin *it = r.empty() ? nullptr : lin_get(r);
      long long u = 0;
      if (it && i32_ty(regs.at(rv.items[2].text).ty) && ub_of(rv.items[2], u) && u <= kMax31) lin_set(dest, *it);
    }
    return;
  }
  // a pointer that is another plus a constant (offset, the address of a field; a bitcast keeps it) or an element address
  // through sums (lower_mem's index): an element address through it (lower_mem's index) takes the pointer's parts first and
  // the constant last, where it becomes the load's immediate offset as in nvcc's code (block_q4_0's qs at 2 and
  // block_q8_1's at 4 in mul_mat_vec_q), instead of a 64-bit add before the index's. Pointer arithmetic is modulo 2^64,
  // so the order of the sums does not change the address.
  if (ty.kind == "ptr" && !param_addr.count(dest) && !local_regs.count(dest)) {
    const Node *src = nullptr;
    long long k = 0;
    if (head_of(rv) == "offset" && rv.items.size() == 3 && rv.items[2].kind == Node::Atom) {
      try {
        k = static_cast<long long>(as_int(&rv.items[2]));
        src = &rv.items[1];
      } catch (const BadIR &) {
        // not a byte count: no fact
      }
    } else if (head_of(rv) == "bitcast" && rv.items.size() == 3) {
      src = &rv.items[2];
    }
    const std::string sr = src ? reg(*src) : "";
    if (!sr.empty()) {
      Lin l{sr, {}, 0};
      bool known = false;
      if (const Lin *b = lin_get(sr)) {
        l = *b;
        known = true;
      }
      l.k += k;
      if (!l.w.empty() && l.w[0] == '%' && (known || k != 0) && l.k > -(1LL << 40) && l.k < (1LL << 40)) lin_set(dest, l);
    }
  }
}

// Whether running x may leave it other than at its end: a break or continue of a loop or switch around x, a return, a
// goto, or a label (a goto may enter there).
static bool escapes(const Node &x, bool in_loop = false, bool in_switch = false) {
  const std::string &h = head_of(x);
  if (h == "return" || h == "goto" || h == "label") return true;
  if (h == "break") return !in_loop && !in_switch;
  if (h == "continue") return !in_loop;
  for (const Node &c : x.items)
    if (escapes(c, in_loop || h == "loop", in_switch || h == "switch")) return true;
  return false;
}

static bool has_switch(const Node &x) {
  if (head_of(x) == "switch") return true;
  for (const Node &c : x.items)
    if (has_switch(c)) return true;
  return false;
}

// The statements that run, in order, when x is a switch on a value known here, or a loop whose body runs once because
// it reaches a break by a path known here. An inlined function that returns from inside a switch is both: `operator[]`
// of a vector (switch (i) { case 0: return x; case 1: return y; ... }) stores the address it returns in each arm of a
// switch, in a loop that ends after one turn. With i known only one arm is code, and the address is one field's, so the
// vector can stay in registers. False (out is not used) when the path is not known. scan_aliases and Fn::stmt both ask
// this, so they see the same code.
static bool taken_path(const Node &x, const PathFacts &facts, std::vector<const Node *> &out) {
  const bool loop = head_of(x) == "loop";
  if (!loop && head_of(x) != "switch") return false;
  // what this path puts in slots (the value and its size) and registers; no value: not known
  std::map<std::string, std::optional<std::pair<long long, long long>>> slots;
  std::map<std::string, std::optional<long long>> regs;
  const std::function<bool(const Node &, long long &)> val = [&](const Node &o, long long &v) {
    if (o.kind == Node::Atom)
      if (auto r = regs.find(o.text); r != regs.end()) {
        if (r->second) v = *r->second;
        return r->second.has_value();
      }
    return facts.reg(o, v);
  };
  auto type_of = [](const Node &t) {
    try {
      return parse_type(&t);
    } catch (const Refused &) {
      return Ty{};
    }
  };
  auto bool_literal = [&](const Node &c, long long &v) {
    i128 lit = 0;
    if (head_of(c) != "const" || c.items.size() != 3 || !type_of(c.items[1]).is_bool || !literal_int(&c, &lit)) return false;
    v = lit != 0;
    return true;
  };
  auto is_marker = [](const Node &n) {
    return head_of(n) == "eval" && n.items.size() == 2 && head_of(n.items[1]) == "call" &&
           at(n.items[1], 2).kind == Node::Sym && at(n.items[1], 2).text == "__nfcxx_unroll";
  };
  enum class Path { End, Break, Unknown };
  std::function<Path(const std::vector<const Node *> &)> run = [&](const std::vector<const Node *> &list) {
    for (const Node *n : list) {
      const std::string &h = head_of(*n);
      if (h == "break") return Path::Break;
      if (h == "continue" || h == "goto" || h == "return" || h == "label" || h == "unreachable") return Path::Unknown;
      long long v = 0;
      if (h == "block" && (escapes(*n) || has_switch(*n))) {
        // (the marker of an unrolled loop is for the block's first loop: such a block stays whole)
        if (!out.empty() && is_marker(*out.back())) return Path::Unknown;
        std::vector<const Node *> items;
        for (size_t i = 1; i < n->items.size(); i++) items.push_back(&n->items[i]);
        if (const Path p = run(items); p != Path::End) return p;
        continue;
      }
      if (h == "if" && n->items.size() >= 3 && escapes(*n)) {
        if (!val(n->items[1], v)) return Path::Unknown;
        std::vector<const Node *> items;
        for (size_t i = 2; i < n->items.size(); i++)
          if (head_of(n->items[i]) == (v ? "then" : "else"))
            for (size_t j = 1; j < n->items[i].items.size(); j++) items.push_back(&n->items[i].items[j]);
        if (const Path p = run(items); p != Path::End) return p;
        continue;
      }
      if (h == "switch" && n->items.size() >= 2 && val(n->items[1], v)) {
        std::vector<const Node *> items;
        std::function<void(const Node &)> expand = [&](const Node &f) {
          if (head_of(f) == "block") {
            for (size_t i = 1; i < f.items.size(); i++) expand(f.items[i]);
          } else {
            items.push_back(&f);
          }
        };
        for (size_t i = 2; i < n->items.size(); i++)
          if (head_of(n->items[i]) == "body")
            for (size_t j = 1; j < n->items[i].items.size(); j++) expand(n->items[i].items[j]);
        size_t start = items.size(), other = items.size();
        for (size_t i = 0; i < items.size(); i++) {
          if (head_of(*items[i]) == "default") other = i;
          if (head_of(*items[i]) != "case") continue;
          const Node &c = at(*items[i], 1);
          long long cv = 0;
          if (head_of(c) != "const" || !int_literal_of(c, cv)) return Path::Unknown;
          const Ty ct = type_of(c.items[1]);
          if (start == items.size() && norm_int(cv, ct) == norm_int(v, ct)) start = i;
        }
        if (start == items.size()) start = other;
        std::vector<const Node *> arm;  // with C's fallthrough into the arms after it
        for (size_t i = start; i < items.size(); i++)
          if (head_of(*items[i]) != "case" && head_of(*items[i]) != "default") arm.push_back(items[i]);
        if (run(arm) == Path::Unknown) return Path::Unknown;  // (a break ends the switch)
        continue;
      }
      if (escapes(*n)) return Path::Unknown;
      // a statement that runs whole
      if (h == "let" && n->items.size() == 4 && n->items[1].kind == Node::Atom) {
        const Node &rhs = n->items[3];
        std::optional<long long> known;
        if (facts.set_target(n->items[1].text)) {
        } else if (head_of(rhs) == "load" && rhs.items.size() == 3 && rhs.items[2].kind == Node::Sym && rhs.items[2].sig == '$') {
          const std::string &name = rhs.items[2].text;
          const Ty t = type_of(rhs.items[1]);
          long long size = 0;
          bool have = t.kind == "int" && !facts.taken(name);
          if (auto o = slots.find(name); have && o != slots.end()) {
            have = o->second.has_value();
            if (have) std::tie(v, size) = *o->second;
          } else if (have) {
            have = !t.is_bool && facts.slot(name, v, size);
          }
          if (have && size == type_size(t)) known = t.is_bool ? v : norm_int(v, t);
        } else if (fold_int_op(rhs, val, v) || int_literal_of(rhs, v) || fold_int_cmp(rhs, val, v)) {
          known = v;
        }
        regs[n->items[1].text] = known;
      } else if (h == "store" && n->items.size() == 4 && n->items[2].kind == Node::Sym && n->items[2].sig == '$') {
        const Ty t = type_of(n->items[1]);
        auto &slot = slots[n->items[2].text];
        slot.reset();
        if (t.kind == "int" && (t.is_bool ? bool_literal(n->items[3], v) : val(n->items[3], v))) slot = {{v, type_size(t)}};
      } else {
        std::unordered_set<std::string> stored;
        slot_facts(*n, nullptr, &stored);
        for (const std::string &name : stored) slots[name].reset();
      }
      out.push_back(n);
    }
    return Path::End;
  };
  // (run takes a switch on a value that is not known as one statement: x itself)
  if (!loop) return run({&x}) == Path::End && !(out.size() == 1 && out[0] == &x);
  std::vector<const Node *> body;
  for (const Node &c : x.items)
    if (head_of(c) == "body")
      for (size_t i = 1; i < c.items.size(); i++) body.push_back(&c.items[i]);
  return run(body) == Path::Break;
}

// The value of an integer operation on constants: (OP T A B) for wadd, wsub, wmul, cdiv, crem, cshl, cshr, and, or and
// xor, and (iconv T A), with each operand's value from val (a literal, or a register known to hold a constant). The
// result is T's value (wrapped to its width, with its sign). Used by the struct-slot analysis and by the lowering, which
// must agree on which element of a per-thread array an index names.
static bool fold_int_op(const Node &rhs, const std::function<bool(const Node &, long long &)> &val, long long &out) {
  std::string h = wrap_op(head_of(rhs));
  const bool binary = h == "wadd" || h == "wsub" || h == "wmul" || h == "cdiv" || h == "crem" || h == "cshl" ||
                      h == "cshr" || h == "and" || h == "or" || h == "xor";
  if (!((binary && rhs.items.size() == 4) || (h == "iconv" && rhs.items.size() == 3))) return false;
  Ty t;
  try {
    t = parse_type(&rhs.items[1]);
  } catch (const Refused &) {
    return false;
  }
  if (t.kind != "int" || t.is_bool || !(t.size == 1 || t.size == 2 || t.size == 4 || t.size == 8)) return false;
  long long a = 0, b = 0;
  if (!val(rhs.items[2], a)) return false;
  if (binary && !val(rhs.items[3], b)) return false;
  const int bits = t.size * 8;
  auto norm = [&](unsigned long long u) -> long long {
    if (bits < 64) {
      u &= (1ull << bits) - 1;
      if (t.is_signed && (u >> (bits - 1))) u |= ~((1ull << bits) - 1);
    }
    return static_cast<long long>(u);
  };
  const unsigned long long ua = static_cast<unsigned long long>(norm(static_cast<unsigned long long>(a)));
  const unsigned long long ub = static_cast<unsigned long long>(norm(static_cast<unsigned long long>(b)));
  const unsigned long long mask = bits == 64 ? ~0ull : (1ull << bits) - 1;
  if (h == "iconv") out = norm(static_cast<unsigned long long>(a));
  else if (h == "wadd") out = norm(ua + ub);
  else if (h == "wsub") out = norm(ua - ub);
  else if (h == "wmul") out = norm(ua * ub);
  else if (h == "and") out = norm(ua & ub);
  else if (h == "or") out = norm(ua | ub);
  else if (h == "xor") out = norm(ua ^ ub);
  else if (h == "cshl" || h == "cshr") {
    if (b < 0 || b >= bits) return false;
    if (h == "cshl") out = norm(ua << b);
    else if (t.is_signed) out = norm(static_cast<unsigned long long>(norm(ua) >> b));
    else out = norm((ua & mask) >> b);
  } else {
    // cdiv and crem: C's truncating division; no value for a zero divisor or the one overflowing quotient
    const long long sa = norm(ua), sb = norm(ub);
    if (sb == 0) return false;
    if (t.is_signed) {
      if (sb == -1 && sa == norm(1ull << (bits - 1))) return false;
      out = norm(static_cast<unsigned long long>(h == "cdiv" ? sa / sb : sa % sb));
    } else {
      out = norm(h == "cdiv" ? (ua & mask) / (ub & mask) : (ua & mask) % (ub & mask));
    }
  }
  return true;
}

struct UnrollPlan {
  std::string name;
  bool exits = false;  // the body breaks out of the loop or continues it (the copies get an end and a next label)
  std::vector<std::string> labels;  // the labels the body defines: each copy has its own (named_labels_ is reset)
  long long start = 0, fin = 0;    // the counter's first value, and the value the loop leaves it with
  std::vector<const Node *> body;  // the statements of each copy (after the test)
  std::vector<long long> values;   // the counter's value in each copy
};

// Whether the counter indexes an array in the body: a bounds check of a register loaded from the counter, or an element
// address (index) into a slot of the function whose index is computed from the counter (a per-thread array that the body
// reaches through a pointer, as an inlined callee's parameter: llama.cpp's mmq vec_dot adds to `sum[(j0/8 + n)*4 + l]` of
// its caller's accumulator). Those loops are unrolled whatever their length (up to kMaxUnroll): the copies are what make a
// per-thread array's elements constant.
static bool indexes_array(const std::vector<const Node *> &body, const std::string &counter) {
  std::set<std::string> loaded;     // the registers loaded from the counter
  std::set<std::string> derived;    // the registers computed from those (and those)
  std::set<std::string> slot_addr;  // the registers that hold an address into a slot
  std::function<bool(const Node &)> uses_derived = [&](const Node &y) {
    if (y.kind == Node::Atom) return derived.count(y.text) > 0;
    for (const Node &c : y.items)
      if (uses_derived(c)) return true;
    return false;
  };
  auto is_slot_addr = [&](const Node &b) {
    return (b.kind == Node::Sym && b.sig == '$') || (b.kind == Node::Atom && slot_addr.count(b.text));
  };
  bool found = false;
  std::function<void(const Node &)> find_loads = [&](const Node &x) {
    if (head_of(x) == "let" && x.items.size() == 4 && x.items[1].kind == Node::Atom) {
      const Node &rhs = x.items[3];
      const std::string rh = head_of(rhs);
      if (rh == "load" && rhs.items.size() == 3 && rhs.items[2].kind == Node::Sym && rhs.items[2].text == counter) {
        loaded.insert(x.items[1].text);
        derived.insert(x.items[1].text);
      } else if (rh != "load" && uses_derived(rhs)) {
        derived.insert(x.items[1].text);
      }
      if ((rh == "bitcast" && rhs.items.size() == 3 && is_slot_addr(rhs.items[2])) ||
          ((rh == "offset" || rh == "index") && rhs.items.size() >= 3 && is_slot_addr(rhs.items[1])))
        slot_addr.insert(x.items[1].text);
      if (rh == "index" && rhs.items.size() >= 3 && is_slot_addr(rhs.items[1]) && rhs.items[2].kind == Node::Atom &&
          derived.count(rhs.items[2].text))
        found = true;
    }
    for (const Node &c : x.items) find_loads(c);
  };
  for (const Node *s : body) find_loads(*s);
  if (found) return true;
  std::function<void(const Node &)> find_bounds = [&](const Node &x) {
    if (head_of(x) == "bounds" && x.items.size() >= 2 && x.items[1].kind == Node::Atom && loaded.count(x.items[1].text))
      found = true;
    for (const Node &c : x.items) find_bounds(c);
  };
  for (const Node *s : body) find_bounds(*s);
  return found;
}

// A loop without an array that the counter indexes is unrolled when it is short and its body has no loop of its own (the
// warp reductions' `for (offset = 16; offset > 0; offset >>= 1)`, whose copies make each shuffle's lane offset an immediate),
// or when its copies stay within a size budget (IR nodes of the body times the trip count), as nvcc unrolls a #pragma
// unroll loop of constant trip count: the per-thread arrays the copies index are then constant-indexed (flash attention's
// `for (i_KQ_0 ...)`, whose body indexes Q_reg and KQ_reg through inner loops).
constexpr size_t kMaxShortUnroll = 8;
constexpr size_t kUnrollNodeBudget = 262144;

static bool is_unroll_marker(const Node &x) {
  return head_of(x) == "eval" && x.items.size() == 2 && head_of(x.items[1]) == "call" &&
         at(x.items[1], 2).kind == Node::Sym && at(x.items[1], 2).text == "__nfcxx_unroll";
}

// The size of x once the marked loops in it are unrolled, as Fn::stmt unrolls them: a marked loop that unroll_plan takes
// counts its body once per value. A budget over the copies of an outer loop then sees what its inner loops become (the
// flash attention tile kernel's `for (k_KQ_0 ...)`, whose inlined body unrolls loops of its own, grows past 6M PTX lines
// when only the body as written is counted). pending is the marker state Fn::stmt keeps in unroll_next_.
using SlotValue = std::function<bool(const std::string &, long long &)>;
std::string unroll_plan(const Node &init, const Node &loop, UnrollPlan &p, const SlotValue &slot_value = nullptr);
static size_t expanded_count(const Node &x, bool &pending) {
  const bool marked = std::exchange(pending, false);
  if (is_unroll_marker(x)) {
    pending = g_unroll_loops;
    return 1;
  }
  size_t n = 1;
  bool inner = false;
  if (head_of(x) == "block") {
    bool first = marked;  // the marker is for the first loop of this block
    for (size_t i = 1; i < x.items.size(); i++) {
      if (first && head_of(x.items[i]) == "store" && i + 1 < x.items.size() && head_of(x.items[i + 1]) == "loop") {
        n += expanded_count(x.items[i], inner);
        UnrollPlan p;
        if (unroll_plan(x.items[i], x.items[i + 1], p).empty()) {
          size_t body = 0;
          bool b = false;
          for (const Node *s : p.body) body += expanded_count(*s, b);
          n += body * p.values.size();
        } else {
          n += expanded_count(x.items[i + 1], inner);
        }
        first = false;
        i++;
        continue;
      }
      n += expanded_count(x.items[i], inner);
    }
    return n;
  }
  for (const Node &c : x.items) n += expanded_count(c, inner);
  return n;
}

static bool contains_loop(const Node &x) {
  if (head_of(x) == "loop") return true;
  for (const Node &c : x.items)
    if (contains_loop(c)) return true;
  return false;
}

std::string unroll_plan(const Node &init, const Node &loop, UnrollPlan &p, const SlotValue &slot_value) {
  // init: store T $name START; loop: body (the test: let c = load $name; let t = CMP T c N (or N c); if t (then) (else
  // (break)), then the body) and step (let c = load; let n = OP T c K; store $name n), as the front end lowers a for
  // statement. CMP is lt, le (signed or unsigned) or ne; OP is wadd, wsub, wmul, cshl or cshr by a constant. The counter's
  // values are found by running the test and the step on the constants.
  if (head_of(init) != "store" || init.items.size() != 4 || init.items[2].kind != Node::Sym || init.items[2].sig != '$')
    return "init is not a store of a counter slot";
  Ty cty = parse_type(&init.items[1]);
  if (cty.kind != "int" || cty.is_bool || !(cty.size == 4 || cty.size == 8)) return "counter is not a 4- or 8-byte int";
  if (!is_const_int(init.items[3], &p.start)) return "start is not a constant";
  p.name = init.items[2].text;
  const std::string &name = p.name;
  const Node *body_f = nullptr, *step_f = nullptr;
  for (size_t i = 1; i < loop.items.size(); i++) {
    if (!body_f && head_of(loop.items[i]) == "body") body_f = &loop.items[i];
    if (!step_f && head_of(loop.items[i]) == "step") step_f = &loop.items[i];
  }
  if (!body_f || !step_f) return "no body or step form";
  const Node &b = *body_f, &st = *step_f;
  if (b.items.size() < 4) return "body is too short";
  if (st.items.size() != 4) return "step is not three statements";
  // The bound may be a load of a slot whose value slot_value knows (a const local: flash attention's
  // `k_KQ_0 < k0_stop`, with k0_stop a ?: of constants): (let B (load T $slot)) between the counter's load and the test.
  size_t bi = 0;  // the index of the bound's load in the body, or 0
  long long slot_bound = 0;
  if (slot_value && b.items.size() >= 5 && head_of(b.items[2]) == "let" && b.items[2].items.size() == 4 &&
      head_of(b.items[2].items[3]) == "load" && b.items[2].items[3].items.size() == 3 &&
      b.items[2].items[3].items[2].kind == Node::Sym && b.items[2].items[3].items[2].sig == '$' &&
      b.items[2].items[3].items[2].text != name && slot_value(b.items[2].items[3].items[2].text, slot_bound))
    bi = 2;
  const Node &l1 = b.items[1];
  if (!(head_of(l1) == "let" && l1.items.size() == 4 && is_load_of(l1.items[3], name))) return "test does not load the counter";
  // A 4-byte counter compared as an 8-byte integer: (let X T8 (iconv T8 c)) before the test, as C converts the int of
  // `for (int ksc = 0; ksc < sizeof(int); ++ksc)` (llama.cpp's q6_K mmq vec_dot) to the size_t of the bound. The
  // conversion keeps the value (sign-extends an int), so the test compares the counter's value in 64 bits.
  bool wide = false;
  if (!bi && cty.size == 4 && b.items.size() >= 5 && head_of(b.items[2]) == "let" && b.items[2].items.size() == 4 &&
      head_of(b.items[2].items[3]) == "iconv" && b.items[2].items[3].items.size() == 3 &&
      b.items[2].items[3].items[2].kind == Node::Atom && b.items[2].items[3].items[2].text == l1.items[1].text) {
    Ty wt;
    try {
      wt = parse_type(&b.items[2].items[2]);
    } catch (const Refused &) {
      wt = Ty{};
    }
    wide = wt.kind == "int" && !wt.is_bool && wt.size == 8;
  }
  const size_t ci = bi || wide ? 3 : 2;  // the test's let
  const Node &l2 = b.items[ci], &iff = b.items[ci + 1];
  const Node &cmp = l2.items.size() == 4 ? l2.items[3] : l2;
  const std::string ch = head_of(cmp);
  if (!(head_of(l2) == "let" && l2.items.size() == 4 && cmp.items.size() == 4 &&
        (ch == "lt.s" || ch == "le.s" || ch == "lt.u" || ch == "le.u" || ch == "ne")))
    return "test is not a comparison (lt, le or ne)";
  const std::string &c = wide ? b.items[2].items[1].text : l1.items[1].text;
  bool counter_left;
  long long bound = 0;
  auto bound_of = [&](const Node &x, long long *v) {
    if (bi && x.kind == Node::Atom && x.text == b.items[bi].items[1].text) {
      *v = slot_bound;
      return true;
    }
    return is_const_int(x, v);
  };
  if (cmp.items[2].kind == Node::Atom && cmp.items[2].text == c && bound_of(cmp.items[3], &bound)) counter_left = true;
  else if (cmp.items[3].kind == Node::Atom && cmp.items[3].text == c && bound_of(cmp.items[2], &bound)) counter_left = false;
  else return "test does not compare the loaded counter with a constant";
  if (!(head_of(iff) == "if" && iff.items.size() == 4 && iff.items[1].kind == Node::Atom &&
        iff.items[1].text == l2.items[1].text && head_of(iff.items[3]) == "else" && iff.items[3].items.size() == 2 &&
        head_of(iff.items[3].items[1]) == "break"))
    return "test is not an if-break";
  const Node &ld = st.items[1], &add = st.items[2], &sto = st.items[3];
  if (!(head_of(ld) == "let" && ld.items.size() == 4 && is_load_of(ld.items[3], name))) return "step does not load the counter";
  const Node &w = add.items.size() == 4 ? add.items[3] : add;
  const std::string sh = wrap_op(head_of(w));
  long long k = 0;
  if (!(head_of(add) == "let" && add.items.size() == 4 && w.items.size() == 4 && w.items[2].kind == Node::Atom &&
        w.items[2].text == ld.items[1].text && is_const_int(w.items[3], &k) &&
        (sh == "wadd" || sh == "wsub" || sh == "wmul" || sh == "cshl" || sh == "cshr")))
    return "step is not wadd, wsub, wmul, cshl or cshr of the counter by a constant";
  if ((sh == "cshl" || sh == "cshr") && (k < 0 || k >= cty.size * 8)) return "step shifts by a count out of range";
  if (!(head_of(sto) == "store" && sto.items.size() == 4 && sto.items[2].kind == Node::Sym && sto.items[2].sig == '$' &&
        sto.items[2].text == name && sto.items[3].kind == Node::Atom && sto.items[3].text == add.items[1].text))
    return "step does not store the new value in the counter";
  // the copies run the body's statements after the test: the test's registers are not used there
  std::vector<std::string> atoms = {l1.items[1].text, l2.items[1].text};
  if (bi) atoms.push_back(b.items[bi].items[1].text);
  if (wide) atoms.push_back(b.items[2].items[1].text);
  p.body.clear();
  p.exits = false;
  for (size_t i = ci + 2; i < b.items.size(); i++) {
    if (!unroll_safe(b.items[i], name, atoms, 0, &p.exits)) return "body statement is not unrolling-safe";
    p.body.push_back(&b.items[i]);
  }
  // a goto in the body goes to a label of the body (a switch's arms): the copies then do not jump into each other
  std::set<std::string> defined, targets;
  std::function<void(const Node &)> find_labels = [&](const Node &x) {
    std::string h = head_of(x);
    if ((h == "label" || h == "goto") && x.items.size() >= 2) (h == "label" ? defined : targets).insert(x.items[1].text);
    for (const Node &c : x.items) find_labels(c);
  };
  for (const Node *s : p.body) find_labels(*s);
  for (const std::string &t : targets)
    if (!defined.count(t)) return "a goto in the body leaves it";
  p.labels.assign(defined.begin(), defined.end());
  // the values, in the counter's type: a 4-byte counter wraps at 32 bits (wadd, wsub and wmul are two's complement)
  const int bits = cty.size * 8;
  auto norm = [&](unsigned long long u) -> long long {
    if (bits == 64) return static_cast<long long>(u);
    u &= 0xffffffffull;
    return cty.is_signed ? static_cast<long long>(static_cast<int32_t>(static_cast<uint32_t>(u))) : static_cast<long long>(u);
  };
  auto as_u = [&](long long v) -> unsigned long long {
    return bits == 64 ? static_cast<unsigned long long>(v) : (static_cast<unsigned long long>(v) & 0xffffffffull);
  };
  // (wide: the bound is an 8-byte constant, and the counter's value, sign-extended as its type gives it, is compared in 64 bits)
  const long long bnd = wide ? bound : norm(static_cast<unsigned long long>(bound));
  auto test = [&](long long v) {
    long long a = counter_left ? v : bnd, z = counter_left ? bnd : v;
    auto u = [&](long long x) { return wide ? static_cast<unsigned long long>(x) : as_u(x); };
    if (ch == "lt.s") return a < z;
    if (ch == "le.s") return a <= z;
    if (ch == "lt.u") return u(a) < u(z);
    if (ch == "le.u") return u(a) <= u(z);
    return a != z;
  };
  auto step = [&](long long v) -> long long {
    unsigned long long u = as_u(v), ku = static_cast<unsigned long long>(k);
    if (sh == "wadd") return norm(u + ku);
    if (sh == "wsub") return norm(u - ku);
    if (sh == "wmul") return norm(u * ku);
    if (sh == "cshl") return norm(u << k);
    // cshr: arithmetic for a signed counter, logical for an unsigned one
    if (cty.is_signed) return norm(static_cast<unsigned long long>(v >> k));
    return norm(u >> k);
  };
  p.values.clear();
  long long v = norm(static_cast<unsigned long long>(p.start));
  p.start = v;
  while (test(v)) {
    if (p.values.size() == kMaxUnroll) return "more than 32 iterations";
    p.values.push_back(v);
    v = step(v);
  }
  p.fin = v;
  if (!indexes_array(p.body, name)) {
    bool short_flat = p.values.size() <= kMaxShortUnroll;
    for (const Node *s : p.body)
      if (contains_loop(*s)) short_flat = false;
    size_t nodes = 0;
    bool pending = false;
    for (const Node *s : p.body) nodes += expanded_count(*s, pending);
    if (!short_flat && nodes * p.values.size() > kUnrollNodeBudget)
      return "the counter does not index an array, and the copies are over the size budget";
  }
  return "";
}

// A loop bound read from a slot: its constant where the loop starts, when the loop does not store the slot (a 4- or
// 8-byte value, the counter's width is checked by unroll_plan's test).
SlotValue loop_slot_value(const std::map<std::string, std::pair<long long, long long>> &known, const Node &loop) {
  auto kept = std::make_shared<std::map<std::string, std::pair<long long, long long>>>(unstored(known, loop));
  return [kept](const std::string &slot, long long &v) {
    auto it = kept->find(slot);
    if (it == kept->end() || (it->second.second != 4 && it->second.second != 8)) return false;
    v = it->second.first;
    return true;
  };
}

bool Fn::unroll_loop(const Node &init, const Node &loop) {
  UnrollPlan p;
  if (std::string why = unroll_plan(init, loop, p, loop_slot_value(slot_consts, loop)); !why.empty())
    return unroll_reject(why.c_str(), init);
  // nothing is emitted before the checks above: the loop is either unrolled here or left for the caller
  // (store T $counter (const T v)): the counter's value in memory
  auto counter_store = [&](long long v) {
    Node atom_const;
    atom_const.kind = Node::Atom;
    atom_const.text = "const";
    Node atom_str;
    atom_str.kind = Node::Atom;
    atom_str.text = std::to_string(v);
    Node value;
    value.kind = Node::List;
    value.items = {atom_const, init.items[3].items[1], atom_str};
    Node st;
    st.kind = Node::List;
    st.items = {init.items[0], init.items[1], init.items[2], value};
    return st;
  };
  // A body that breaks or continues the loop: a break branches to the end, a continue to the next copy, and each copy
  // starts by storing its counter value (the slot holds it where a break leaves). A copy after the first is reached by
  // fallthrough and by a continue, the end by each break: their slot constants are the entry's that the loop does not
  // store, and each is a region of its own (Fn::stmt's set rule; scan_aliases does the same).
  const std::string lab_end = p.exits ? new_label() : "";
  const auto entry = p.exits ? unstored(slot_consts, loop) : decltype(slot_consts){};
  bool first = true;
  for (long long v : p.values) {
    std::string lab_next;
    if (p.exits) {
      branch_id_ = ++branch_seq_;
      if (!std::exchange(first, false)) slot_consts = entry;
      stmt(counter_store(v));
      lab_next = new_label();
      loops_.push_back({lab_next, lab_end});
    }
    const_slots[p.name] = v;
    for (const std::string &l : p.labels) named_labels_.erase(l);
    for (const Node *s : p.body) stmt(*s);
    if (p.exits) {
      loops_.pop_back();
      label(lab_next);
    }
  }
  const_slots.erase(p.name);
  // the counter ends at the value the loop leaves it with (the uses after the loop read the slot)
  if (p.exits) slot_consts = entry;
  stmt(counter_store(p.fin));
  if (p.exits) {
    label(lab_end);
    branch_id_ = ++branch_seq_;
    slot_consts = entry;
  }
  return true;
}

std::vector<const Node *> Fn::body_forms(const Fn *f, std::unique_ptr<Node> &holder) const {
  const Node *form = f->form_.get();
  if (!form) {
    holder = f->load_();
    form = holder.get();
  }
  std::vector<const Node *> body;
  for (size_t i = 2; i < form->items.size(); i++) {
    std::string h = head_of(form->items[i]);
    if (h != "ret" && h != "params" && h != "static" && h != "weak" && h != "always-inline" && h != "slot") body.push_back(&form->items[i]);
  }
  return body;
}

// The width of the words a copy of n bytes moves, given the object's alignment: 4, else 2 (a half, or a struct of
// halves: copy_words moves it as 16-bit accesses), or 0 when neither divides.
long long copy_word(long long n, long long typed) {
  if (n > 0 && n % 4 == 0 && typed >= 4) return 4;
  return n > 0 && n % 2 == 0 && typed >= 2 ? 2 : 0;
}

// A use the alias scan does not take: the struct stays in memory.
// NFCXX_SRA_LOG=1: the emitter line of each refusal of a struct slot's scalar replacement, on stderr
static void sra_fail(AliasFields &out, int line) {
  if (out.ok && std::getenv("NFCXX_SRA_LOG")) std::fprintf(stderr, "sra: refused at emit_fn.cpp:%d\n", line);
  out.ok = false;
}

Fn::BodyFacts Fn::body_facts(const std::vector<const Node *> &body) {
  BodyFacts f;
  std::function<void(const Node &)> find_sets = [&](const Node &x) {
    if (head_of(x) == "set" && x.items.size() >= 2 && x.items[1].kind == Node::Atom) f.set_targets.insert(x.items[1].text);
    for (const Node &c : x.items) find_sets(c);
  };
  for (const Node *s : body) find_sets(*s);
  for (const Node *s : body) slot_facts(*s, &f.taken, nullptr);
  std::function<void(const Node &)> find_named = [&](const Node &x) {
    if (x.kind == Node::Sym && x.sig == '$') f.named.insert(x.text);
    for (const Node &c : x.items) find_named(c);
  };
  for (const Node *s : body) find_named(*s);
  return f;
}

void Fn::scan_aliases(const std::vector<const Node *> &body, const std::set<std::string> &seed_slots,
                      const std::set<std::string> &seed_regs, int depth, AliasFields &out, const BodyFacts *facts) const {
  std::map<std::string, long long> reg_off;      // an alias register => the offset of the object it points to
  // The counter slots of the unrolled copies being visited (their value), and the registers that hold a counter's value.
  std::map<std::string, long long> const_slot, const_reg;
  bool unroll_pending = false;  // a __nfcxx_unroll() marker was the last statement (the next statement is its loop)
  std::map<std::string, long long> carrier_off;  // a pointer slot holding an alias => that offset
  for (const std::string &r : seed_regs) reg_off[r] = 0;
  // The straight-line region being visited and the region of each register's let, as Fn::stmt numbers them (a branch of
  // an if, a loop body, a switch arm, the code after a label): a set of a register to an alias is taken only in its let's
  // region, where it is the register's value at each use that follows. The registers a set changes are not constants.
  int region = 0, region_seq = 0;
  std::map<std::string, int> let_region;
  BodyFacts own;
  if (!facts) own = body_facts(body);
  const std::unordered_set<std::string> &set_targets = facts ? facts->set_targets : own.set_targets;
  // Fn::forward_store's constants of the slots whose address is not taken, with the same joins as Fn::stmt
  const std::unordered_set<std::string> &taken = facts ? facts->taken : own.taken;
  // (and the offset a carrier holds on this path, with the size kCarrierSize)
  std::map<std::string, std::pair<long long, long long>> slot_known;
  // A pointer slot's stores, for its loads where the paths that join do not agree on the offset (or a label hides it):
  // such a load is the alias only when every store of the slot is the same one. Checked after the scan: a store after
  // the load reaches it in a loop.
  std::map<std::string, std::set<long long>> carrier_stores;
  std::set<std::string> other_stores;   // slots stored a pointer that is not an alias
  std::set<std::string> any_path;       // carriers loaded where no one store is known to reach
  std::set<std::string> plain_loads;    // pointer slots loaded before any store of an alias to them
  // Fn::set_consts_: the constant a set put in a register, and the set's region; a store of it in that region is the
  // slot's constant (Fn::forward_store)
  std::map<std::string, std::pair<long long, int>> set_const;
  auto alias_of = [&](const Node &x, long long &off) {
    if (x.kind == Node::Sym && x.sig == '$' && seed_slots.count(x.text)) {
      off = 0;
      return true;
    }
    if (x.kind == Node::Atom && reg_off.count(x.text)) {
      off = reg_off[x.text];
      return true;
    }
    return false;
  };
  auto carrier = [&](const Node &x) { return x.kind == Node::Sym && x.sig == '$' && carrier_off.count(x.text) > 0; };
  // an index known at this point: a literal, or a counter of an unrolled copy
  auto index_const = [&](const Node &x, long long &k) {
    i128 v = 0;
    if (literal_int(&x, &v)) {
      k = static_cast<long long>(v);
      return true;
    }
    if (x.kind == Node::Atom && const_reg.count(x.text) && !set_targets.count(x.text)) {
      k = const_reg[x.text];
      return true;
    }
    return false;
  };
  std::function<bool(const Node &)> mentions = [&](const Node &x) {
    long long o = 0;
    if (alias_of(x, o) || carrier(x)) return true;
    for (const Node &c : x.items)
      if (mentions(c)) return true;
    return false;
  };
  // A field is keyed by its offset and its ptx type, and a narrow integer's ptx type is u32 or s32 whatever its width:
  // an access of another width at the same offset (a byte of a halfword) or an overlapping one would share the key, so
  // any access that overlaps a field it is not exactly equal to keeps the struct in memory.
  auto add_field_entry = [&](long long off, const Ty &t) {
    const long long sz = type_size(t);
    // a 2-byte integer (a half's bits) may be a half of a 4-byte word: plan_struct_slots places it. The only field that
    // may overlap a half is a 4-byte integer that covers it.
    auto covers = [](long long wo, const Ty &wt, long long h) {
      return wt.kind == "int" && type_size(wt) == 4 && wo <= h && h + 2 <= wo + 4;
    };
    const bool half = t.kind == "int" && sz == 2 && off % 2 == 0;
    for (const auto &[h, hty] : out.halves) {
      if (half || !(h < off + sz && off < h + 2) || covers(off, t, h)) continue;
      if (out.ok && std::getenv("NFCXX_SRA_LOG")) std::fprintf(stderr, "sra: field %lld+%lld overlaps half %lld\n", off, sz, h);
      sra_fail(out, __LINE__);
      return;
    }
    if (half) {
      for (const auto &[key, ety] : out.fields) {
        if (!(key.first < off + 2 && off < key.first + type_size(ety)) || covers(key.first, ety, off)) continue;
        if (out.ok && std::getenv("NFCXX_SRA_LOG")) std::fprintf(stderr, "sra: half %lld overlaps %lld\n", off, key.first);
        sra_fail(out, __LINE__);
        return;
      }
      out.halves[off] = t;
      return;
    }
    for (const auto &[key, ety] : out.fields) {
      const long long eo = key.first, es = type_size(ety);
      if (eo < off + sz && off < eo + es && !(eo == off && es == sz)) {
        if (out.ok && std::getenv("NFCXX_SRA_LOG"))
          std::fprintf(stderr, "sra: field %lld+%lld overlaps %lld+%lld\n", off, sz, eo, es);
        sra_fail(out, __LINE__);
        return;
      }
    }
    out.fields[{off, ptx_type(t)}] = t;
  };
  auto add_field = [&](long long off, const Node &type_node) {
    Ty t = parse_type(&type_node);
    bool ok = t.kind == "ptr" || (t.kind == "int" && !t.is_bool && (t.size == 1 || t.size == 2 || t.size == 4 || t.size == 8)) ||
              (t.kind == "float" && (t.size == 4 || t.size == 8));
    if (!ok) {
      sra_fail(out, __LINE__);
      return;
    }
    if (std::getenv("NFCXX_SRA_LOG") && type_size(t) == 8) std::fprintf(stderr, "sra:   8-byte field %lld %s\n", off, form_text(type_node).c_str());
    add_field_entry(off, t);
  };
  std::map<std::string, std::string> fn_vals;  // a register let to a function's address => the function
  std::function<void(const Node &)> call_uses;
  call_uses = [&](const Node &c) {
    // __cxa_vec_ctor of an alias (an array of class objects, `tile<16, 8, half2> Q_B[4]` when the class's member
    // initializers make its default constructor do something): one call of the constructor per element, at the
    // element's offset, as Fn::vec_ctor makes them
    if (at(c, 2).kind == Node::Sym && at(c, 2).text == "__cxa_vec_ctor" && c.items.size() == 8) {
      long long ao = 0, count = 0, size = 0;
      if (!alias_of(c.items[3], ao)) {
        for (size_t i = 3; i < c.items.size(); i++)
          if (mentions(c.items[i])) sra_fail(out, __LINE__);
        return;
      }
      const std::string ctor = vec_ctor_fn(c, fn_vals);
      if (ctor.empty() || !is_const_int(c.items[4], &count) || !is_const_int(c.items[5], &size) || count < 0 ||
          count > 4096 || head_of(c.items[7]) != "null") {
        sra_fail(out, __LINE__);
        return;
      }
      for (long long i = 0; i < count && out.ok; i++) {
        const std::string atom = "%vc.scan";
        reg_off[atom] = ao + i * size;
        call_uses(vec_ctor_call(ctor, atom));
        reg_off.erase(atom);
      }
      return;
    }
    std::vector<std::pair<size_t, long long>> aliased;  // the argument index, the offset of the alias
    std::set<size_t> byval;  // the arguments among them that are (byval T ALIAS): a copy the callee only reads
    for (size_t i = 3; i < c.items.size(); i++) {
      long long o = 0;
      if (alias_of(c.items[i], o)) {
        aliased.push_back({i - 3, o});
      } else if (head_of(c.items[i]) == "byval" && c.items[i].items.size() == 3 && alias_of(c.items[i].items[2], o)) {
        aliased.push_back({i - 3, o});
        byval.insert(i - 3);
      } else if (mentions(c.items[i])) {
        sra_fail(out, __LINE__);
        return;
      }
    }
    if (aliased.empty()) return;
    const Node &sym = at(c, 2);
    // (a struct in registers needs its callee inlined: with --inline=off it stays in memory)
    if (!module_fns || !g_inline_device || !(sym.kind == Node::Sym && sym.sig == '&')) {
      sra_fail(out, __LINE__);
      return;
    }
    auto found = module_fns->find(sym.text);
    if (found == module_fns->end()) {
      if (out.ok && std::getenv("NFCXX_SRA_LOG")) std::fprintf(stderr, "sra: callee %s not in the module\n", sym.text.substr(0, 160).c_str());
      sra_fail(out, __LINE__);
      return;
    }
    Fn *cf = found->second;
    cf->setup();
    // (the call's own test: Fn::call)
    if (depth >= g_inline_depth && !always_inline(sym.text) && !(depth < g_inline_depth + kSmallDepth && small_callee(cf))) {
      sra_fail(out, __LINE__);
      return;
    }
    if (cf->kernel || cf->params.size() != c.items.size() - 3 || !inline_ok(cf) || keep_big_call(cf)) {
      if (out.ok && std::getenv("NFCXX_SRA_LOG"))
        std::fprintf(stderr, "sra: callee %s not inlined (inline_ok %d, big %d)\n", sym.text.substr(0, 120).c_str(),
                     (int)inline_ok(cf), (int)keep_big_call(cf));
      sra_fail(out, __LINE__);
      return;
    }
    // a struct passed by value is the callee's copy: the alias stands for it only when the callee reads it and no
    // other argument reaches the same object (a write through that one would show in the copy)
    if (!byval.empty() && aliased.size() > byval.size()) {
      sra_fail(out, __LINE__);
      return;
    }
    for (const auto &[i, o] : aliased) {
      std::unique_ptr<Node> holder;
      std::vector<const Node *> cbody = body_forms(cf, holder);
      if (byval.count(i) && (!cf->agg_params[i] || !reads_only(cbody, "%" + std::to_string(i)))) {
        sra_fail(out, __LINE__);
        return;
      }
      AliasFields sub;
      scan_aliases(cbody, {}, {"%" + std::to_string(i)}, depth + 1, sub);
      if (!sub.ok) {
        sra_fail(out, __LINE__);
        return;
      }
      if (std::getenv("NFCXX_SRA_LOG"))
        for (const auto &[key, ty] : sub.fields)
          std::fprintf(stderr, "sra:   callee %s field %lld %s\n", sym.text.substr(0, 90).c_str(), key.first + o, key.second.c_str());
      for (const auto &[key, ty] : sub.fields) add_field_entry(key.first + o, ty);
      for (const auto &[h, ty] : sub.halves) add_field_entry(h + o, ty);
      for (const auto &[a, w] : sub.word_offs) out.word_offs.insert({a + o, w});
      for (const auto &[a, w] : sub.zero_ranges) out.zero_ranges.insert({a + o, w});
    }
  };
  std::function<void(const Node &)> visit;
  visit = [&](const Node &x) {
    if (!out.ok) return;
    std::string h = head_of(x);
    long long o = 0;
    if (h == "loop" || h == "switch") {
      PathFacts pf;
      pf.reg = index_const;
      pf.slot = [&](const std::string &name, long long &v, long long &size) {
        if (auto c = const_slot.find(name); c != const_slot.end()) {
          v = c->second;
          auto t = slot_types_.find(name);
          size = t == slot_types_.end() ? 4 : type_size(t->second);
          return true;
        }
        auto k = slot_known.find(name);
        if (k == slot_known.end()) return false;
        std::tie(v, size) = k->second;
        return true;
      };
      pf.taken = [&](const std::string &name) { return taken.count(name) > 0; };
      pf.set_target = [&](const std::string &reg) { return set_targets.count(reg) > 0; };
      std::vector<const Node *> path;
      if (taken_path(x, pf, path)) {
        unroll_pending = false;
        for (const Node *p : path) visit(*p);
        return;
      }
    }
    // a statement takes the marker that came before it, as Fn::stmt does
    const bool marked = std::exchange(unroll_pending, false);
    if (h == "eval" && x.items.size() == 2 && head_of(x.items[1]) == "call" && at(x.items[1], 2).kind == Node::Sym &&
        at(x.items[1], 2).text == "__nfcxx_unroll") {
      unroll_pending = g_unroll_loops;
      return;
    }
    if (h == "block") {
      bool pending = marked;  // the marker is for the first loop of this block
      for (size_t i = 1; i < x.items.size(); i++) {
        if (pending && head_of(x.items[i]) == "store" && i + 1 < x.items.size() && head_of(x.items[i + 1]) == "loop") {
          visit(x.items[i]);
          UnrollPlan p;
          if (unroll_plan(x.items[i], x.items[i + 1], p, loop_slot_value(slot_known, x.items[i + 1])).empty()) {
            // the copies: the counter is a constant in each, so its element indexes are constants too (a body that
            // breaks or continues: Fn::unroll_loop's regions and joins)
            const auto entry = p.exits ? unstored(slot_known, x.items[i + 1]) : decltype(slot_known){};
            bool first = true;
            for (long long v : p.values) {
              if (p.exits) {
                region = ++region_seq;
                if (!std::exchange(first, false)) slot_known = entry;
              }
              const_slot[p.name] = v;
              for (const Node *s : p.body) visit(*s);
            }
            const_slot.erase(p.name);
            if (p.exits) {
              region = ++region_seq;
              slot_known = entry;
            }
            slot_known.erase(p.name);  // (Fn::unroll_loop stores the final value; not taken here)
          } else {
            visit(x.items[i + 1]);
          }
          pending = false;
          i++;
          continue;
        }
        visit(x.items[i]);
      }
      return;
    }
    if (h == "let" && x.items.size() == 4) {
      const Node &rhs = x.items[3];
      std::string rh = head_of(rhs);
      long long k = 0;
      if (rh == "bitcast" && rhs.items.size() == 3 && rhs.items[2].kind == Node::Sym && rhs.items[2].sig == '&')
        fn_vals[x.items[1].text] = rhs.items[2].text;
      // a register a set changes has this let's value from here (an unrolled copy runs the let again, after the set of
      // the copy before)
      if (!set_targets.empty() && set_targets.count(x.items[1].text)) {
        reg_off.erase(x.items[1].text);
        let_region[x.items[1].text] = region;
      }
      set_const.erase(x.items[1].text);
      if (rh == "load" && rhs.items.size() == 3 && rhs.items[2].kind == Node::Sym && rhs.items[2].sig == '$' &&
          const_slot.count(rhs.items[2].text)) {
        const_reg[x.items[1].text] = const_slot[rhs.items[2].text];
        return;
      }
      if (rh == "load" && rhs.items.size() == 3 && rhs.items[2].kind == Node::Sym && rhs.items[2].sig == '$' &&
          slot_known.count(rhs.items[2].text) && !set_targets.count(x.items[1].text)) {
        Ty lt;
        try {
          lt = parse_type(&rhs.items[1]);
        } catch (const Refused &) {
          lt = Ty{};
        }
        const auto &kv = slot_known.at(rhs.items[2].text);
        if (lt.kind == "int" && !lt.is_bool && kv.second == type_size(lt)) {
          const_reg[x.items[1].text] = norm_int(kv.first, lt);
          return;
        }
      }
      if (long long v = 0; (fold_int_op(rhs, index_const, v) || int_literal_of(rhs, v)) && !set_targets.count(x.items[1].text)) {
        const_reg[x.items[1].text] = v;
        return;
      }
      // a comparison of constants (the bool an if folds on, as Fn::stmt does); not a register a set changes
      if (long long v = 0; fold_int_cmp(rhs, index_const, v) && !set_targets.count(x.items[1].text)) {
        const_reg[x.items[1].text] = v;
        return;
      }
      if (rhs.kind == Node::Atom && alias_of(rhs, o)) {
        reg_off[x.items[1].text] = o;  // a copy of an alias register (a returned reference)
      } else if (rh == "bitcast" && rhs.items.size() == 3 && alias_of(rhs.items[2], o)) {
        reg_off[x.items[1].text] = o;
      } else if (rh == "offset" && rhs.items.size() == 3 && alias_of(rhs.items[1], o)) {
        reg_off[x.items[1].text] = o + static_cast<long long>(as_int(&rhs.items[2]));
      } else if (rh == "load" && rhs.items.size() == 3 && carrier(rhs.items[2])) {
        const std::string &name = rhs.items[2].text;
        auto k = slot_known.find(name);
        const bool one = k != slot_known.end() && k->second.second == kCarrierSize;
        reg_off[x.items[1].text] = one ? k->second.first : carrier_off[name];
        if (!one) any_path.insert(name);
      } else if (rh == "load" && rhs.items.size() == 3 && alias_of(rhs.items[2], o)) {
        add_field(o, rhs.items[1]);
      } else if (rh == "load" && rhs.items.size() == 3 && rhs.items[2].kind == Node::Sym && rhs.items[2].sig == '$') {
        plain_loads.insert(rhs.items[2].text);
      } else if (rh == "index" && rhs.items.size() == 4 && alias_of(rhs.items[1], o) && index_const(rhs.items[2], k)) {
        // an element of the object, at a constant index
        reg_off[x.items[1].text] = o + k * static_cast<long long>(as_int(&rhs.items[3]));
      } else if (rh == "call" && rhs.items.size() == 6 && rhs.items[2].kind == Node::Sym && rhs.items[2].text == "memset" &&
                 alias_of(rhs.items[3], o)) {
        // a zero fill of the object (Fn::stmt's let of a memset): its value is the alias
        long long n = 0, v = 1;
        if (!is_const_int(rhs.items[5], &n) || !is_const_int(rhs.items[4], &v) || v != 0 || n <= 0) {
          sra_fail(out, __LINE__);
          return;
        }
        out.zero_ranges.insert({o, n});
        reg_off[x.items[1].text] = o;
      } else if (rh == "call") {
        call_uses(rhs);
      } else if (mentions(rhs)) {
        if (out.ok && std::getenv("NFCXX_SRA_LOG")) std::fprintf(stderr, "sra: let of %s\n", form_text(rhs).substr(0, 160).c_str());
        sra_fail(out, __LINE__);
      }
      return;
    }
    if (h == "store" && x.items.size() == 4) {
      const Node &addr = x.items[2], &val = x.items[3];
      long long vo = 0;
      bool val_alias = alias_of(val, vo);
      if (addr.kind == Node::Sym && addr.sig == '$') {
        long long v = 0;
        Ty st;
        try {
          st = parse_type(&x.items[1]);
        } catch (const Refused &) {
          st = Ty{};
        }
        auto set_known = [&](const Node &o, long long &k) {
          if (o.kind != Node::Atom) return false;
          auto sc = set_const.find(o.text);
          if (sc == set_const.end() || sc->second.second != region) return false;
          k = sc->second.first;
          return true;
        };
        if (st.kind == "int" && !st.is_bool && !taken.count(addr.text) && !seed_slots.count(addr.text) &&
            (index_const(val, v) || set_known(val, v)))
          slot_known[addr.text] = {v, type_size(st)};
        else
          slot_known.erase(addr.text);
      }
      if (addr.kind == Node::Sym && addr.sig == '$' && !seed_slots.count(addr.text)) {
        if (!val_alias) {
          if (carrier(addr) || mentions(val)) sra_fail(out, __LINE__);
          other_stores.insert(addr.text);
          return;
        }
        if (parse_type(&x.items[1]).kind != "ptr") {
          sra_fail(out, __LINE__);
          return;
        }
        carrier_off[addr.text] = vo;
        carrier_stores[addr.text].insert(vo);
        slot_known[addr.text] = {vo, kCarrierSize};
        out.carriers.insert(addr.text);
        return;
      }
      if (alias_of(addr, o)) {
        if (val_alias || mentions(val)) {
          sra_fail(out, __LINE__);
          return;
        }
        i128 zv = 1;
        Ty zt = parse_type(&x.items[1]);
        if (zt.kind == "int" && !zt.is_bool && literal_int(&val, &zv) && zv == 0) {
          out.zero_ranges.insert({o, type_size(zt)});
          return;
        }
        add_field(o, x.items[1]);
        return;
      }
      if (val_alias || mentions(addr) || mentions(val)) sra_fail(out, __LINE__);
      return;
    }
    if (h == "eval" && x.items.size() == 2 && head_of(x.items[1]) == "call") {
      call_uses(x.items[1]);
      return;
    }
    // the control flow, with Fn::stmt's regions; an if on a known condition is the branch it takes, as Fn::stmt compiles it
    if (h == "if" && x.items.size() >= 3) {
      const Node *then_f = nullptr, *else_f = nullptr;
      for (size_t i = 2; i < x.items.size(); i++) {
        if (!then_f && head_of(x.items[i]) == "then") then_f = &x.items[i];
        if (!else_f && head_of(x.items[i]) == "else") else_f = &x.items[i];
      }
      if (mentions(x.items[1])) sra_fail(out, __LINE__);
      long long cv = 0;
      if (then_f && x.items[1].kind == Node::Atom && index_const(x.items[1], cv) && !defines_label(cv ? else_f : then_f)) {
        if (const Node *taken = cv ? then_f : else_f)
          for (size_t i = 1; i < taken->items.size(); i++) visit(taken->items[i]);
        return;
      }
      const int outer = region;
      const auto entry = slot_known;
      std::map<std::string, std::pair<long long, long long>> after_then;
      for (const Node *b : {then_f, else_f}) {
        region = ++region_seq;
        slot_known = entry;
        if (b)
          for (size_t i = 1; i < b->items.size(); i++) visit(b->items[i]);
        if (b == then_f) after_then = slot_known;
      }
      slot_known = meet(after_then, slot_known);
      region = outer;
      return;
    }
    if (h == "loop") {
      const int outer = region;
      region = ++region_seq;
      const auto head = unstored(slot_known, x);
      for (const Node &c : x.items) {
        slot_known = head;  // the body from the head, the step from each continue
        visit(c);
      }
      slot_known = head;
      region = outer;
      return;
    }
    if (h == "switch") {
      if (x.items.size() > 1 && mentions(x.items[1])) sra_fail(out, __LINE__);
      const int outer = region;
      region = ++region_seq;
      const auto arms_in = unstored(slot_known, x);
      slot_known = arms_in;
      std::function<void(const Node &)> arms = [&](const Node &f) {
        const std::string fh = head_of(f);
        if (fh == "block") {
          for (size_t i = 1; i < f.items.size(); i++) arms(f.items[i]);
        } else if (fh == "case" || fh == "default") {
          region = ++region_seq;
          slot_known = arms_in;
        } else {
          visit(f);
        }
      };
      for (size_t i = 2; i < x.items.size(); i++)
        if (head_of(x.items[i]) == "body")
          for (size_t j = 1; j < x.items[i].items.size(); j++) arms(x.items[i].items[j]);
      slot_known = arms_in;
      region = outer;
      return;
    }
    if (h == "label") {
      region = ++region_seq;
      slot_known.clear();
      return;
    }
    if (h == "set" && x.items.size() == 3 && x.items[1].kind == Node::Atom) {
      long long v = 0;
      // (an integer: a set of a float literal is not one)
      const bool int_value = head_of(x.items[2]) == "const" ? int_literal_of(x.items[2], v) : index_const(x.items[2], v);
      if (int_value) set_const[x.items[1].text] = {v, region};
      else set_const.erase(x.items[1].text);
    }
    // a set of a register to an alias in its let's region (a merge of a ?: of two struct lvalues, after its if folded):
    // the register is the alias from here on
    if (h == "set" && x.items.size() == 3 && x.items[1].kind == Node::Atom && alias_of(x.items[2], o)) {
      auto lr = let_region.find(x.items[1].text);
      if (lr == let_region.end() || lr->second != region) {
        sra_fail(out, __LINE__);
        return;
      }
      reg_off[x.items[1].text] = o;
      return;
    }
    // an inline asm output (out or inout) through an alias: a 4-byte word of the object, which the asm reads and writes
    // in its field register (FnCtx::asm_stmt), as a copy moves it (llama.cpp's mma accumulators, "+r"(Dxi[k]) over a
    // tile's floats). An input is a value.
    if (h == "ptx-asm") {
      for (size_t i = 2; i < x.items.size(); i++) {
        const Node &op = x.items[i];
        if (head_of(op) != "opnd" || op.items.size() < 4) {
          if (mentions(op)) sra_fail(out, __LINE__);
          continue;
        }
        const std::string kind = op.items[1].text;
        long long ao = 0;
        if (kind != "in" && alias_of(op.items[2], ao)) {
          Ty t;
          try {
            t = parse_type(&op.items[3]);
          } catch (const Refused &) {
            t = Ty{};
          }
          if (!((t.kind == "int" && !t.is_bool && t.size == 4) || (t.kind == "float" && t.size == 4))) {
            sra_fail(out, __LINE__);
            return;
          }
          out.word_offs.insert({ao, 4});
        } else if (mentions(op)) {
          sra_fail(out, __LINE__);
          return;
        }
      }
      return;
    }
    if (h == "nonnull" && x.items.size() == 2) return;
    if (h == "bounds" && x.items.size() == 3) {
      // an index checked against one element is 0 where it is used (any other value traps, or is undefined)
      if (x.items[1].kind == Node::Atom && !x.items[1].text.empty() && x.items[1].text[0] == '%' &&
          x.items[2].kind == Node::Atom && as_int(&x.items[2]) == 1)
        const_reg[x.items[1].text] = 0;
      if (mentions(x)) sra_fail(out, __LINE__);
      return;
    }
    if (h == "copy" && x.items.size() >= 4) {
      // a copy of an alias moves its words through the field registers: each word needs a 4-byte field
      long long n = static_cast<long long>(as_int(&x.items[1])), od = 0, os = 0;
      const bool ad = alias_of(x.items[2], od), as = alias_of(x.items[3], os);
      if (!ad && !as) {
        if (mentions(x)) sra_fail(out, __LINE__);
        return;
      }
      // the words need the object's alignment, which the IR gives as the copy's last item
      const long long typed = x.items.size() > 4 ? static_cast<long long>(as_int(&x.items[4])) : 0;
      const long long w = copy_word(n, typed);
      if (n <= 0 || w == 0) {
        sra_fail(out, __LINE__);
        return;
      }
      for (long long k = 0; k < n; k += w) {
        if (ad) out.word_offs.insert({od + k, w});
        if (as) out.word_offs.insert({os + k, w});
      }
      return;
    }
    if (x.kind != Node::List) {
      if (mentions(x)) sra_fail(out, __LINE__);
      return;
    }
    for (const Node &c : x.items) visit(c);
  };
  try {
    for (const Node *s : body) visit(*s);
  } catch (const Refused &e) {
    sra_fail(out, __LINE__);
  }
  for (const std::string &name : any_path)
    if (carrier_stores[name].size() > 1 || other_stores.count(name)) sra_fail(out, __LINE__);
  for (const std::string &name : plain_loads)
    if (carrier_stores.count(name)) sra_fail(out, __LINE__);
}

void Fn::plan_struct_slots() {
  sra_scope = ++g_sra_scopes;
  sra_slots.clear();
  carrier_slots.clear();
  sra_fields.clear();
  carrier_val.clear();
  carrier_vals.clear();
  if (!g_struct_slots) return;
  // The candidates: the slots that are not scalars (a scalar is a register already, see promote_slots).
  std::map<std::string, AliasFields> found;
  std::set<std::string> all_carriers;
  const BodyFacts facts = body_facts(body_);
  // (NFCXX_SRA_MAX: the largest slot taken, in bytes; 256 by default, which holds flash attention's per-thread mma
  // tiles: VKQ_C, Q_B and KQ_C of tile<16, 8, ...>[4] are 64 bytes for a head size of 64, 256 for 256)
  static const long long max_sra = std::getenv("NFCXX_SRA_MAX") ? std::atoll(std::getenv("NFCXX_SRA_MAX")) : 256;
  for (const auto &[name, size] : slot_sizes_) {
    if (slot_types_.count(name) || size <= 0 || size > max_sra) continue;
    // a slot the body never names has no use to scan (an inlined body's slot of a part it does not reach)
    if (!facts.named.count(name)) continue;
    AliasFields res;
    if (std::getenv("NFCXX_SRA_LOG")) std::fprintf(stderr, "sra: slot %s\n", name.c_str());
    scan_aliases(body_, {name}, {}, inline_depth_, res, &facts);
    // a slot that only copies move (a temporary between two copies, or an array of copied words) has their words
    if (!res.ok || (res.fields.empty() && res.word_offs.empty() && res.halves.empty())) continue;
    found[name] = res;
    all_carriers.insert(res.carriers.begin(), res.carriers.end());
  }
  for (const auto &[name, found_res] : found) {
    AliasFields res = found_res;
    // a pointer slot that holds an address is not a struct slot itself
    if (all_carriers.count(name)) continue;
    bool fits = true;
    // a word that only a copy moves gets a register of its own, unless a field overlaps it (4-byte words first: they
    // may hold the 2-byte fields inside them)
    auto add_words = [&](long long width) {
      for (const auto &[a, w] : res.word_offs) {
        if (w != width) continue;
        bool have = false, overlap = false;
        for (const auto &[key, ty] : res.fields) {
          if (key.first == a && type_size(ty) == w) have = true;
          else if (key.first < a + w && key.first + type_size(ty) > a) overlap = true;
        }
        if (!have && !overlap) res.fields[{a, "u32"}] = Ty{"int", static_cast<int>(w), false, false};
      }
    };
    add_words(4);
    // a 2-byte field inside a 4-byte integer field is that register's low or high half (bfe and bfi); otherwise it is
    // a field of its own, as is a 2-byte copy word outside one
    auto container = [&](long long h) -> long long {
      for (long long c : {h, h - 2}) {
        auto u = res.fields.find({c, "u32"});
        if (u != res.fields.end() && u->second.kind == "int" && type_size(u->second) == 4) return c;
        auto s = res.fields.find({c, "s32"});
        if (s != res.fields.end() && s->second.kind == "int" && type_size(s->second) == 4) return c;
      }
      return -1;
    };
    std::map<long long, long long> subs;  // a 2-byte field's offset => the offset of the 4-byte register holding it
    // (a half with no 4-byte register is the low half of one of its own: each read extends it as its type says, so a
    // u16 and an s16 access of the same bytes agree)
    for (const auto &[h, ty] : res.halves) {
      long long c = container(h);
      if (c < 0) res.fields[{c = h, "u32"}] = Ty{"int", 2, false, false};
      subs[h] = c;
    }
    for (const auto &[a, w] : res.word_offs)
      if (long long c = w == 2 ? container(a) : -1; c >= 0) subs[a] = c;
    add_words(2);
    long long end = 0;
    for (const auto &[key, ty] : res.fields) {
      long long off = key.first, sz = type_size(ty);
      if (off < end || off + sz > slot_sizes_.at(name)) fits = false;
      end = std::max(end, off + sz);
    }
    // each word a copy moves is a field register the accesses already make: a field of the word's width (or a half of one)
    for (const auto &[a, w] : res.word_offs) {
      bool have = w == 2 && subs.count(a);
      for (const auto &[key, ty] : res.fields) have = have || (key.first == a && type_size(ty) == w);
      fits = fits && have;
    }
    // a zero store sets the fields and words inside its range: none may cross the range's edge, or leave the object (a
    // 2-byte zero store of a half is a bfi of that half)
    for (const auto &[zo, zn] : res.zero_ranges) {
      if (zo < 0 || zo + zn > slot_sizes_.at(name)) fits = false;
      if (zn == 2 && subs.count(zo)) continue;
      for (const auto &[key, ty] : res.fields) {
        const long long fo = key.first, fz = type_size(ty);
        if (fo < zo + zn && fo + fz > zo && !(fo >= zo && fo + fz <= zo + zn)) fits = false;
      }
    }
    if (!fits) {
      if (std::getenv("NFCXX_SRA_LOG")) std::fprintf(stderr, "sra: slot %s: its fields do not fit\n", name.c_str());
      continue;
    }
    sra_slots.insert(name);
    carrier_slots.insert(res.carriers.begin(), res.carriers.end());
    std::string base = "@" + std::to_string(sra_scope) + ":" + name;
    // each 2-byte field is a 16-bit register (FnCtx::sra_half); a 4-byte register over halves is the pair of them
    std::map<long long, std::string> half_reg;
    for (const auto &[h, c] : subs) half_reg[h] = fresh("h");
    std::set<long long> pairs;
    for (const auto &[h, c] : subs)
      if (c != h || type_size(res.fields.count({c, "u32"}) ? res.fields.at({c, "u32"}) : res.fields.at({c, "s32"})) == 4)
        pairs.insert(c);
    for (const auto &[key, ty] : res.fields) {
      const std::string fk = base + "|" + std::to_string(key.first) + "|" + key.second;
      if (subs.count(key.first) && subs.at(key.first) == key.first && !pairs.count(key.first)) continue;  // a lone half
      if (pairs.count(key.first) && ty.kind == "int" && type_size(ty) == 4) {
        auto half = [&](long long o) { return half_reg.count(o) ? half_reg.at(o) : half_reg[o] = fresh("h"); };
        const std::string lo = half(key.first), hi = half(key.first + 2);
        sra_fields[fk] = RegInfo{"{" + lo + ", " + hi + "}", ty};
        continue;
      }
      sra_fields[fk] = RegInfo{fresh(reg_class(ty)), ty};
    }
    // (both halves of a pair have keys: a zero fill of the pair sets them)
    for (const auto &[h, r] : half_reg) sra_fields[base + "|" + std::to_string(h) + "|h16"] = RegInfo{r, Ty{"int", 2, false, false}};
  }
}

void Fn::copy_words(long long n, const Node &dst, const Node &src, long long typed) {
  const std::string td = token_value(dst), ts = token_value(src);
  // the memory side is accessed a word at a time: its alignment must be 4 or more (the copy statement's rule)
  auto align_of = [&](const Node &x, const std::string &reg) -> long long {
    long long a = 1;
    if (x.kind == Node::Sym && x.sig == '$') {
      auto it = slot_aligns_.find(x.text);
      a = it != slot_aligns_.end() ? it->second : 1;
    } else {
      auto it = ptr_align.find(reg);
      a = it != ptr_align.end() ? it->second : 1;
    }
    return std::max(a, typed);  // the object's type gives its alignment too
  };
  std::string dmem, smem;
  if (td.empty()) {
    Operand d = operand(dst);
    dmem = reg_of(d.text, d.ty);
  }
  if (ts.empty()) {
    Operand s = operand(src);
    smem = reg_of(s.text, s.ty);
  }
  // the memory side's state space: a frame slot's address is .local, a shared array's .shared (as loads and stores
  // say it, FnCtx::space_of), else generic
  std::string mem_sp, mem_at;
  const std::string &mreg = td.empty() ? dmem : smem;
  const bool param = ts.empty() && param_addr.count(smem);   // a byval kernel parameter read in place
  if (!mreg.empty() && !param) {
    if (g_local_trace && frame_origin.count(mreg)) emit("// frame " + frame_origin[mreg] + (td.empty() ? " store" : " load"));
    mem_sp = td.empty() ? space_of(mreg, mem_at) : load_space_of(mreg, mem_at);
    mem_at = mem_at.substr(1, mem_at.size() - 2);
  }
  const long long w = copy_word(n, typed);
  // the memory side's alignment: 4-byte words move four (or two) at a time through one vector access, as nvcc's
  // int4 and int2 copies do (a 16-byte copy of K or V in flash attention is one ld.v4)
  const long long mem_align = td.empty() ? align_of(dst, dmem) : (ts.empty() ? align_of(src, smem) : 0);
  for (long long k = 0; k < n;) {
    const std::string off = std::to_string(k);
    long long vn = 0;
    if (w == 4 && (td.empty() != ts.empty()) && !param) {
      if (mem_align % 16 == 0 && k % 16 == 0 && k + 16 <= n) vn = 4;
      else if (mem_align % 8 == 0 && k % 8 == 0 && k + 8 <= n) vn = 2;
    }
    if (vn) {
      std::vector<std::string> t;
      for (long long i = 0; i < vn; i++) t.push_back(fresh("r"));
      std::string list;
      for (long long i = 0; i < vn; i++) list += (i ? ", " : "") + t[i];
      const std::string v = mem_sp + ".v" + std::to_string(vn) + ".b32 ";
      if (!td.empty()) {
        emit("ld" + v + "{" + list + "}, [" + mem_at + "+" + off + "];");
        for (long long i = 0; i < vn; i++) emit("mov.b32 " + sra_word(td, k + 4 * i, 4)->ptx + ", " + t[i] + ";");
      } else {
        for (long long i = 0; i < vn; i++) emit("mov.b32 " + t[i] + ", " + sra_word(ts, k + 4 * i, 4)->ptx + ";");
        emit("st" + v + "[" + mem_at + "+" + off + "], {" + list + "};");
      }
      k += 4 * vn;
      continue;
    }
    // a word of 2 bytes is a 16-bit access; the register holds it zero-extended (the fields keep canonical values)
    const std::string ld = "ld" + mem_sp + (w == 4 ? ".b32 " : ".u16 "), st = "st" + mem_sp + (w == 4 ? ".b32 " : ".u16 ");
    // a 2-byte word in a 16-bit register is zero-extended to 32 bits and truncated back; a pair of halves is packed and
    // unpacked
    auto get = [&](const std::string &tok) -> std::string {
      if (const RegInfo *c = w == 2 ? sra_half(tok, k) : nullptr) {
        std::string t = fresh("r");
        emit("cvt.u32.u16 " + t + ", " + c->ptx + ";");
        return t;
      }
      return field_get32(*sra_word(tok, k, w));
    };
    auto put = [&](const std::string &tok, const std::string &v) {
      if (const RegInfo *c = w == 2 ? sra_half(tok, k) : nullptr) emit("cvt.u16.u32 " + c->ptx + ", " + v + ";");
      else field_put32(*sra_word(tok, k, w), v);
    };
    if (!td.empty() && !ts.empty()) {
      put(td, get(ts));
    } else if (!td.empty()) {
      std::string t = fresh("r");
      if (param) emit("ld.param" + std::string(w == 4 ? ".b32 " : ".u16 ") + t + ", " + param_at(smem, k) + ";");
      else emit(ld + t + ", [" + mem_at + "+" + off + "];");
      put(td, t);
    } else {
      std::string t = fresh("r");
      emit("mov.b32 " + t + ", " + get(ts) + ";");
      emit(st + "[" + mem_at + "+" + off + "], " + t + ";");
    }
    k += w;
  }
}

void Fn::vec_ctor(const Node &x) {
  if (x.items.size() != 8) throw Refused("__cxa_vec_ctor takes (array, count, size, constructor, destructor)");
  auto constant = [&](const Node &c, const char *what) {
    if (head_of(c) != "const" || c.items.size() != 3) throw Refused(std::string("__cxa_vec_ctor: the ") + what + " is not a constant");
    return static_cast<long long>(as_int(&c.items[2]));
  };
  const long long count = constant(at(x, 4), "count"), size = constant(at(x, 5), "element size");
  if (count < 0 || count > 4096) throw Refused("__cxa_vec_ctor of " + std::to_string(count) + " elements");
  if (head_of(at(x, 7)) != "null") throw Refused("__cxa_vec_ctor with a destructor");
  const Node &cn = at(x, 6);
  std::string ctor;
  if (cn.kind == Node::Sym && cn.sig == '&') ctor = cn.text;
  else if (fn_values_.count(cn.text)) ctor = fn_values_[cn.text];
  else throw Refused("__cxa_vec_ctor: the constructor is not a known function");
  Fn *callee = nullptr;
  if (module_fns) {
    auto it = module_fns->find(ctor);
    if (it != module_fns->end()) callee = it->second;
  }
  if (!callee) throw Refused("__cxa_vec_ctor: constructor " + ctor + " is not a function of this module");
  callee->setup();
  if (callee->params.size() != 1 || callee->params[0].kind != "ptr" || callee->ret)
    throw Refused("__cxa_vec_ctor: constructor " + ctor + " does not take (this)");
  // an array that is a struct slot in registers (scan_aliases took the construction as one call per element): each
  // element's constructor is a call of it with the element's alias, which call_site inlines
  if (const std::string tok = token_value(at(x, 3)); !tok.empty()) {
    const size_t plus = tok.rfind('+');
    const long long off = std::stoll(tok.substr(plus + 1));
    for (long long i = 0; i < count; i++) {
      const std::string atom = "%vc." + std::to_string(++ncall_);
      regs[atom] = RegInfo{tok.substr(0, plus + 1) + std::to_string(off + i * size), callee->params[0]};
      call_site(vec_ctor_call(ctor, atom), "", nullptr);
      regs.erase(atom);
    }
    return;
  }
  Operand arr = operand(at(x, 3));
  if (arr.ty.kind != "ptr") throw Refused("__cxa_vec_ctor of a non-pointer");
  const std::string base = reg_of(arr.text, arr.ty);
  for (long long i = 0; i < count; i++) {
    std::string p = fresh("rd");
    emit("add.u64 " + p + ", " + base + ", " + std::to_string(i * size) + ";");
    const std::string c = "$call" + std::to_string(++ncall_);
    emit("{");
    emit("  .param ." + ptx_type(callee->params[0]) + " " + c + "_p0;");
    emit("  st.param." + ptx_type(callee->params[0]) + " [" + c + "_p0], " + p + ";");
    emit("  call " + ctor + ", (" + c + "_p0);");
    emit("}");
  }
}
