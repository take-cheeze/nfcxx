// CPython 3.13 .pyc -> Path B mid-level IR text (docs/notes/pathb-stage2.md is the IR; docs/notes/cpython-pathb.md has the
// design). Each code object becomes one IR function `pyf_K(PV *ret, PV *args)`: pyf_0 is the module's code, and the functions
// defined at module level are pyf_1, pyf_2, ... in the order of their definitions.
//
// A PV is 32 bytes: { i64 tag; i64 a; i64 b; i64 c } (tags below). The operand stack and the fast locals are two frame arrays,
// `stk` and `loc`, so the stack depth of an instruction gives a fixed address. The value of an operation is computed by a
// runtime helper (tests/cpython/runtime/pyrt.c), which also raises the Python exception it raises: the IR holds the control
// flow, the frame and the calls, and no integer arithmetic of its own. The values that are not a word (floats aside: strs,
// tuples, lists, numpy's arrays, ...) live in the runtime's heap; the IR only moves their PVs.
//
// Stack entries have a kind that is known at lowering time: a value (Val), the NULL that CALL expects, a function object
// (Func, which is a module-level def bound to one name), the builtin range (Range), an iterator (Iter: range()'s, or one
// that GET_ITER made of a value), a code object waiting for MAKE_FUNCTION (Code), and the self of a method that LOAD_ATTR
// looked up (Self: the object, or the runtime's NULL when the attribute is no method, as CPython's LOAD_ATTR leaves it). A
// Func or Range entry can only be called, so a function used as a value is refused. Any other callee is a value, called
// through the runtime (a builtin, numpy's functions, a method). Labels are the byte offsets of the instructions; every jump
// is a goto.
#include "cpy_lower.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "../common/stack_slots.hpp"
#include "cpy_opcodes.inc"   // kCpyOps: 3.13's opcode numbers, names, inline cache sizes and relative jumps

namespace cpy {

namespace {

constexpr int kTagUnbound = 0, kTagInt = 1, kTagBool = 2, kTagNone = 3, kTagFunc = 4, kTagFloat = 6;
constexpr int kPvBytes = 32;
constexpr std::int64_t kConstLimit = std::int64_t{1} << 62;   // integer constants the runtime represents exactly
// co_flags (CO_*) and co_localspluskinds (CO_FAST_*) bits (cpython/code.h, Include/cpython/code.h)
constexpr int kCoVarargs = 0x04, kCoVarkeywords = 0x08, kCoGenerator = 0x20, kCoCoroutine = 0x80,
              kCoIterableCoroutine = 0x100, kCoAsyncGenerator = 0x200;
constexpr int kFastHidden = 0x10, kFastLocal = 0x20, kFastCell = 0x40, kFastFree = 0x80;

[[noreturn]] void refuse(const std::string &what) { throw std::runtime_error("refused: " + what); }

// The opcode of a name, or -1 (the table is indexed by number, so the number is found once).
int opnum(const char *name) {
  for (int i = 0; i < kCpyNumOpcodes; ++i) {
    if (kCpyOps[i].name && std::string(kCpyOps[i].name) == name) return i;
  }
  return -1;
}

bool valid_ident(const std::string &s) {
  if (s.empty()) return false;
  for (std::size_t k = 0; k < s.size(); ++k) {
    unsigned char c = static_cast<unsigned char>(s[k]);
    bool alpha = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
    bool digit = c >= '0' && c <= '9';
    if (!(alpha || (k > 0 && digit))) return false;
  }
  return true;
}

// Escapes a string for an IR (string "...") literal, the way lua54_lower does.
std::string ir_escape(const std::string &s) {
  std::string out;
  char buf[8];
  for (unsigned char ch : s) {
    if (ch == '"' || ch == '\\') {
      out += '\\';
      out += static_cast<char>(ch);
    } else if (ch >= 0x20 && ch < 0x7f) {
      out += static_cast<char>(ch);
    } else {
      std::snprintf(buf, sizeof buf, "\\%03o", ch);
      out += buf;
    }
  }
  return out;
}

// One instruction: `start` is the first code unit (an EXTENDED_ARG prefix, if any), `op_off` the opcode's unit, and `next`
// the unit after the instruction and its inline caches (the base of relative jumps, and the fall-through).
struct Insn {
  std::size_t start = 0, op_off = 0, next = 0;
  int op = 0;
  std::string name;
  int arg = 0;
};

Insn decode(const Code &c, std::size_t start) {
  const std::string &code = c.code;
  int arg = 0;
  std::size_t off = start;
  static const int kExtArg = opnum("EXTENDED_ARG");
  for (;;) {
    if (off + 1 >= code.size()) throw std::runtime_error("pyc: the code ends inside an instruction");
    int op = static_cast<unsigned char>(code[off]);
    arg = (arg << 8) | static_cast<unsigned char>(code[off + 1]);
    if (op == kExtArg) {
      off += 2;
      continue;
    }
    const char *nm = (op < kCpyNumOpcodes) ? kCpyOps[op].name : nullptr;
    if (!nm) throw std::runtime_error("pyc: opcode " + std::to_string(op) + " is not a CPython 3.13 opcode");
    Insn in;
    in.start = start;
    in.op_off = off;
    in.op = op;
    in.name = nm;
    in.arg = arg;
    in.next = off + 2 + 2 * static_cast<std::size_t>(kCpyOps[op].caches);
    return in;
  }
}

// Every instruction of the code, in order (the caches are skipped): for the pre-pass over the module's text.
std::vector<Insn> linear(const Code &c) {
  std::vector<Insn> out;
  std::size_t start = 0;
  while (start < c.code.size()) {
    Insn in = decode(c, start);
    out.push_back(in);
    start = in.next;
  }
  return out;
}

// The offset a relative jump goes to: forward from `next`, or backward (JUMP_BACKWARD*) from it.
std::size_t jump_target(const Insn &in) {
  bool back = in.name.rfind("JUMP_BACKWARD", 0) == 0;
  std::int64_t t = static_cast<std::int64_t>(in.next) + (back ? -2 : 2) * static_cast<std::int64_t>(in.arg);
  if (t < 0) throw std::runtime_error("pyc: a jump goes before the start of the code");
  return static_cast<std::size_t>(t);
}

// The kind of a stack entry at lowering time (see the header comment).
struct Kind {
  enum K { Val, Null, Func, Range, Iter, Code, Self } k = Val;
  int idx = 0;   // Func: the function index; Code: the index into co_consts
  bool operator==(const Kind &o) const { return k == o.k && idx == o.idx; }
};
using Stack = std::vector<Kind>;

const char *kind_name(const Kind &k) {
  switch (k.k) {
    case Kind::Val: return "a value";
    case Kind::Null: return "the NULL of a call";
    case Kind::Func: return "a function object";
    case Kind::Range: return "the builtin range";
    case Kind::Iter: return "a range iterator";
    case Kind::Code: return "a code object";
    case Kind::Self: return "a method's self";
  }
  return "?";
}

// What the whole module needs, shared by the functions.
struct Module {
  std::vector<const Code *> fns;                 // fns[k] is pyf_k's code; fns[0] is the module
  std::map<const Code *, int> fn_of;             // code object -> its index (defs only)
  std::vector<std::string> def_name;             // per fn: the name its def binds ("" for the module)
  std::map<std::string, int> def_of;             // a def's name -> its index, when the name is bound once
  std::map<std::string, int> stores;             // name -> the number of STORE_NAME/STORE_GLOBAL to it
  std::set<std::string> globals;                 // the names that get a global object
  int max_params = 1;                            // the most parameters of a def (the size of a call's argument block)
  std::map<std::string, std::string> str_sym;    // name text -> the data item holding it
  std::vector<std::string> data;                 // data items (strings)
  int nstr = 0;

  std::string str(const std::string &text) {
    auto it = str_sym.find(text);
    if (it != str_sym.end()) return it->second;
    std::string sym = "pystr_" + std::to_string(nstr++);
    str_sym[text] = sym;
    data.push_back("(data \"" + sym + "\" (const (array " + std::to_string(text.size() + 1) + " (const char))) (string \"" +
                   ir_escape(text) + "\\000\"))\n");
    return sym;
  }
};

// The name of a global object's symbol: pyg_NAME (the driver reads pyg_result).
std::string gsym(const std::string &name) { return "pyg_" + name; }
// The globals holding def K's defaults (its __defaults__ tuple and __kwdefaults__ dict; UNBOUND when it has none).
std::string defaults_sym(int k) { return "pyd_" + std::to_string(k); }
std::string kwdefaults_sym(int k) { return "pykw_" + std::to_string(k); }

// The builtins the runtime has (pyrt.c's builtin_names), besides range, which the lowering handles itself.
const char *const kBuiltins[] = {"print", "len", "abs", "float", "int", "bool", "str", "min", "max", "sum", "round",
                                 "list", "tuple", "enumerate", "zip", "sorted", "reversed", "any", "all", "dict", "format"};

bool is_builtin(const std::string &name) {
  for (const char *b : kBuiltins) {
    if (name == b) return true;
  }
  return false;
}

// The modules an import may name: numpy's runtime (tests/cpython/runtime/pynp.c) is the only library.
bool importable(const std::string &name) {
  return name == "numpy" || name == "numpy.linalg" || name == "numpy.random";
}

// A constant as the runtime's pyrt_const decodes it (pyrt.c decode_const): N None, T True, F False, E Ellipsis,
// i<decimal>; an int, f<16 hex digits> a float's bits, s<length>:<bytes> a str, t<count>: and the items a tuple.
std::string encode_const(const Obj &c) {
  switch (c.kind) {
    case Obj::Kind::None: return "N";
    case Obj::Kind::True: return "T";
    case Obj::Kind::False: return "F";
    case Obj::Kind::Ellipsis: return "E";
    case Obj::Kind::Int:
      if (c.big || c.i >= kConstLimit || c.i <= -kConstLimit) refuse("integer constant wider than 62 bits not lowered yet");
      return "i" + std::to_string(c.i) + ";";
    case Obj::Kind::Float: {
      char buf[24];
      std::snprintf(buf, sizeof buf, "f%016llx", static_cast<unsigned long long>(c.fbits));
      return buf;
    }
    case Obj::Kind::Str: return "s" + std::to_string(c.s.size()) + ":" + c.s;
    case Obj::Kind::Tuple: {
      std::string out = "t" + std::to_string(c.items.size()) + ":";
      for (const auto &it : c.items) out += encode_const(*it);
      return out;
    }
    case Obj::Kind::Bytes: refuse("bytes constant not lowered yet");
    case Obj::Kind::Code: refuse("code constant in this position not lowered yet");
    case Obj::Kind::Other:
      switch (c.other) {
        case 'x': case 'y': refuse("complex constant not lowered yet");
        case 'S': refuse("StopIteration constant not lowered yet");
        default: refuse("constant of this kind not lowered yet");
      }
  }
  refuse("constant of an unknown kind");
}

// The handlers of co_exceptiontable (3.13's format: per entry, the start, length, target and depth-and-lasti, each a
// big-endian varint of 6-bit groups with 0x40 marking a continuation), as byte offsets.
std::vector<std::size_t> handler_offsets(const std::string &t) {
  std::vector<std::size_t> out;
  std::size_t i = 0;
  auto varint = [&]() {
    if (i >= t.size()) throw std::runtime_error("pyc: the exception table ends inside an entry");
    std::uint64_t v = static_cast<unsigned char>(t[i]) & 63;
    while (static_cast<unsigned char>(t[i]) & 64) {
      if (++i >= t.size()) throw std::runtime_error("pyc: the exception table ends inside an entry");
      v = (v << 6) | (static_cast<unsigned char>(t[i]) & 63);
    }
    ++i;
    return v;
  };
  while (i < t.size()) {
    varint();
    varint();
    out.push_back(static_cast<std::size_t>(2 * varint()));
    varint();
  }
  return out;
}

// An inlined comprehension's handler only puts its hidden locals back and re-raises (SWAP, POP_TOP, STORE_FAST,
// RERAISE). A run-time error ends the program here, so such a handler is never entered, and the region needs nothing.
bool comprehension_cleanup(const Code &c, std::size_t at) {
  while (at < c.code.size()) {
    Insn in = decode(c, at);
    if (in.name == "RERAISE") return true;
    if (in.name != "SWAP" && in.name != "POP_TOP" && in.name != "STORE_FAST" && in.name != "STORE_FAST_STORE_FAST" &&
        in.name != "STORE_FAST_MAYBE_NULL") {
      return false;
    }
    at = in.next;
  }
  return false;
}

// What a code object must look like to be lowered at all: a plain function or the module. Refused before anything is
// lowered, so the reason is the construct's and not a call site's (a call to a *args function is refused here).
void check_code(const Code &c, int k) {
  auto refuse_in = [&](const std::string &what) {
    refuse(what + " (in " + (k == 0 ? std::string("the module") : "function " + c.name) + ")");
  };
  if (c.flags & (kCoVarargs | kCoVarkeywords)) refuse_in("*args or **kwargs (CO_VARARGS/CO_VARKEYWORDS) not lowered yet");
  if (c.flags & (kCoGenerator | kCoCoroutine | kCoIterableCoroutine | kCoAsyncGenerator)) {
    refuse_in("generator or coroutine not lowered yet");
  }
  for (std::size_t h : handler_offsets(c.exctable)) {
    if (!comprehension_cleanup(c, h)) refuse_in("exception table (a try or with region) not lowered yet");
  }
  if (static_cast<std::size_t>(c.argcount) > c.localsplusnames.size()) refuse_in("malformed parameter list");
  for (std::size_t i = 0; i < c.localspluskinds.size(); ++i) {
    int kind = static_cast<unsigned char>(c.localspluskinds[i]);
    if (kind & (kFastCell | kFastFree)) refuse_in("closure (a cell or free variable) not lowered yet");
    if (!(kind & kFastLocal)) refuse_in("local of an unknown kind not lowered yet");
    if (!valid_ident(c.localsplusnames[i])) refuse_in("local name '" + c.localsplusnames[i] + "' is not an ASCII identifier");
  }
}

// Lowers one code object to the text of its IR function.
class FnLower {
 public:
  FnLower(Module &m, int k) : m_(m), k_(k), code_(*m.fns[static_cast<std::size_t>(k)]) {
    std::size_t last = 0;
    bool first = true;
    for (const Insn &in : linear(code_)) {
      if (!first) prev_[in.start] = last;
      last = in.start;
      first = false;
    }
  }

  std::string lower() {
    // The walk is the shared one (tools/common): each instruction is lowered once, from the stack it is entered with.
    stack_slots::Flow flow = stack_slots::analyze(
        0, [this](std::size_t s, const stack_slots::State &in) { return process(s, in); }, stack_slots::Order::Fifo);
    if (flow.join) refuse("stack shape differs where two paths join (offset " + std::to_string(flow.join->pc) + ")");
    // The frame and the prologue: the stack and locals are slots, the locals are zeroed (UNBOUND), and the arguments are
    // copied into the first locals. The prologue's registers are numbered after the body's.
    std::ostringstream out;
    std::size_t nloc = code_.localsplusnames.size();
    std::size_t stkbytes = (flow.max_depth + 1) * kPvBytes;
    out << "(function \"pyf_" << k_ << "\" (ret void) (params (param %0 \"ret\" (ptr (struct \"PV\"))) (param %1 \"args\" (ptr (struct \"PV\"))))\n";
    out << "  (slot \"loc\" (struct \"PV\") " << std::max<std::size_t>(nloc, 1) * kPvBytes << " 8)\n";
    out << "  (slot \"stk\" (struct \"PV\") " << stkbytes << " 8)\n";
    out << "  (slot \"tmp\" (struct \"PV\") " << kPvBytes << " 8)\n";
    out << "  (slot \"cargs\" (struct \"PV\") " << m_.max_params * kPvBytes << " 8)\n";
    out << "  (let %2 (ptr (struct \"PV\")) $\"stk\")\n";
    out << "  (let %3 (ptr (struct \"PV\")) $\"loc\")\n";
    out << "  (let %4 (ptr (struct \"PV\")) $\"tmp\")\n";
    out << "  (eval (call void &\"pyrt_init_frame\" %3 (const long " << nloc << ")))\n";
    int argc = k_ == 0 ? 0 : code_.argcount + code_.kwonlyargcount;
    for (int i = 0; i < argc; ++i) {
      std::string dst = reg(), src = reg();
      out << "  (let " << dst << " (ptr (struct \"PV\")) (offset %3 " << i * kPvBytes << "))\n";
      out << "  (let " << src << " (ptr (struct \"PV\")) (offset %1 " << i * kPvBytes << "))\n";
      out << "  (copy " << kPvBytes << " " << dst << " " << src << ")\n";
    }
    for (const auto &b : blocks_) out << b.second;
    out << ")\n";
    return out.str();
  }

 private:
  Module &m_;
  int k_;
  const Code &code_;
  std::map<std::size_t, std::string> blocks_;   // offset -> label and body
  std::map<std::size_t, std::size_t> prev_;     // offset -> the offset of the instruction before it
  std::string cur_;                             // the body of the instruction being lowered
  int next_reg_ = 5;
  std::size_t at_ = 0;                          // the offset being lowered, for messages

  std::string where() const {
    return std::string(" (in ") + (k_ == 0 ? "the module" : "function " + code_.name) + ", offset " + std::to_string(at_) + ")";
  }
  [[noreturn]] void fail(const std::string &what) const { refuse(what + where()); }

  std::string reg() { return "%" + std::to_string(next_reg_++); }
  void line(const std::string &s) { cur_ += "    " + s + "\n"; }
  std::string stkp(std::size_t d) {
    std::string r = reg();
    line("(let " + r + " (ptr (struct \"PV\")) (offset %2 " + std::to_string(stack_slots::slot(0, d) * kPvBytes) + "))");
    return r;
  }
  std::string locp(int i) {
    std::string r = reg();
    line("(let " + r + " (ptr (struct \"PV\")) (offset %3 " + std::to_string(i * kPvBytes) + "))");
    return r;
  }
  std::string globp(const std::string &name) {
    std::string r = reg();
    line("(let " + r + " (ptr (struct \"PV\")) @\"" + gsym(name) + "\")");
    return r;
  }
  std::string field(const std::string &p, int off) {
    std::string r = reg();
    line("(let " + r + " (ptr long) (offset " + p + " " + std::to_string(off) + "))");
    return r;
  }
  void copy(const std::string &dst, const std::string &src) { line("(copy " + std::to_string(kPvBytes) + " " + dst + " " + src + ")"); }
  void set_tag(const std::string &p, int tag, std::int64_t a) {
    line("(store long " + field(p, 0) + " (const long " + std::to_string(tag) + "))");
    line("(store long " + field(p, 8) + " (const long " + std::to_string(a) + "))");
  }
  void helper(const std::string &name, const std::vector<std::string> &args) {
    std::string call = "(eval (call void &\"" + name + "\"";
    for (const std::string &a : args) call += " " + a;
    line(call + "))");
  }

  // Writes a constant into the PV at p: a word (an int, a bool, None, a float) is stored, and any other constant (a str, a
  // tuple, Ellipsis) is made by the runtime from its encoding (once per site; it is immutable).
  void constant_into(const std::string &p, const Obj &c) {
    switch (c.kind) {
      case Obj::Kind::Int:
        if (c.big || c.i >= kConstLimit || c.i <= -kConstLimit) fail("integer constant wider than 62 bits not lowered yet");
        set_tag(p, kTagInt, c.i);
        return;
      case Obj::Kind::True: set_tag(p, kTagBool, 1); return;
      case Obj::Kind::False: set_tag(p, kTagBool, 0); return;
      case Obj::Kind::None: set_tag(p, kTagNone, 0); return;
      case Obj::Kind::Float: set_tag(p, kTagFloat, static_cast<std::int64_t>(c.fbits)); return;
      default: break;
    }
    std::string enc;
    try {
      enc = encode_const(c);
    } catch (const std::runtime_error &e) {
      std::string msg = e.what();
      fail(msg.substr(std::string("refused: ").size()));
    }
    helper("pyrt_const", {p, "@\"" + m_.str(enc) + "\""});
  }

  // The stack's kinds as the shared walk keeps them: each entry is its kind and index (the depth is the entry count).
  static stack_slots::State state_of(const Stack &st) {
    stack_slots::State s;
    s.depth = st.size();
    for (const Kind &k : st) {
      s.ctx.push_back(k.k);
      s.ctx.push_back(k.idx);
    }
    return s;
  }
  static Stack stack_of(const stack_slots::State &s) {
    Stack st;
    for (std::size_t i = 0; i + 1 < s.ctx.size(); i += 2) st.push_back(Kind{static_cast<Kind::K>(s.ctx[i]), static_cast<int>(s.ctx[i + 1])});
    return st;
  }

  // Lowers the instruction at `s`, entered with `in`, and returns its successors: the jump target first, then the
  // fall-through. The fall-through stack is the one step leaves in its place; a jump takes the stack it left.
  stack_slots::Step process(std::size_t s, const stack_slots::State &in_state) {
    Insn in = decode(code_, s);
    at_ = s;
    Stack st = stack_of(in_state);
    cur_.clear();
    std::size_t jump_to = 0;
    Stack jump_st;
    bool has_jump = false, falls = true;
    step(in, st, jump_to, jump_st, has_jump, falls);
    blocks_[s] = "  (label \"o" + std::to_string(s) + "\")\n" + cur_;
    stack_slots::Step out;
    out.high = in_state.depth;
    if (has_jump) {
      if (jump_to >= code_.code.size()) fail("a jump leaves the code");
      out.succ.push_back({jump_to, state_of(jump_st)});
    }
    if (falls) {
      if (in.next >= code_.code.size()) fail("a jump leaves the code");
      out.succ.push_back({in.next, state_of(st)});
    }
    return out;
  }

  Kind pop(Stack &st) {
    if (st.empty()) fail("the stack underflows");
    Kind k = st.back();
    st.pop_back();
    return k;
  }
  // `what` names the use, e.g. "as a binary operator operand": the refusal reads "<kind> <what> not lowered yet".
  void need_val(const Kind &k, const char *what) {
    if (k.k != Kind::Val) fail(std::string(kind_name(k)) + " " + what + " not lowered yet");
  }
  // A call's argument: a value, or a range() that the runtime reads as its range (list(range(3))).
  void need_arg(const Kind &k) {
    if (k.k != Kind::Val && k.k != Kind::Iter) fail(std::string(kind_name(k)) + " as a call argument not lowered yet");
  }

  // A call of def K: the arguments go to the parameters (by position, then by the keyword names that CALL_KW's LOAD_CONST
  // pushed), and the runtime fills what is missing from the def's defaults, or raises TypeError as CPython does. A call
  // that Python would reject whatever the values (too many positional arguments, an unknown or repeated keyword) is refused.
  void call_def(const Insn &in, int k, std::size_t base, int arg, bool kw) {
    const Code *c = m_.fns[static_cast<std::size_t>(k)];
    int nparams = c->argcount + c->kwonlyargcount;
    std::vector<std::string> kwn;
    if (kw) {
      auto pv = prev_.find(in.start);
      if (pv == prev_.end()) fail("CALL_KW without its keyword names");
      Insn ld = decode(code_, pv->second);
      if (ld.name != "LOAD_CONST") fail("CALL_KW whose keyword names are not a constant");
      const Obj &t = *code_.consts.at(static_cast<std::size_t>(ld.arg));
      if (t.kind != Obj::Kind::Tuple) fail("CALL_KW whose keyword names are not a tuple");
      for (const auto &it : t.items) kwn.push_back(it->s);
    }
    int npos = arg - static_cast<int>(kwn.size());
    const std::string fname = m_.def_name[static_cast<std::size_t>(k)];
    if (npos > c->argcount) {
      fail("call with " + std::to_string(npos) + " positional arguments to '" + fname + "', which takes " +
           std::to_string(c->argcount) + " (a TypeError) not lowered yet");
    }
    std::vector<int> slot(kwn.size());
    std::vector<bool> given(static_cast<std::size_t>(nparams), false);
    for (int i = 0; i < npos; ++i) given[static_cast<std::size_t>(i)] = true;
    for (std::size_t q = 0; q < kwn.size(); ++q) {
      int j = -1;
      for (int i = c->posonlyargcount; i < nparams; ++i) {
        if (c->localsplusnames[static_cast<std::size_t>(i)] == kwn[q]) j = i;
      }
      if (j < 0) fail("keyword argument '" + kwn[q] + "' that '" + fname + "' has no parameter for (a TypeError) not lowered yet");
      if (given[static_cast<std::size_t>(j)]) fail("argument '" + kwn[q] + "' given twice to '" + fname + "' (a TypeError) not lowered yet");
      given[static_cast<std::size_t>(j)] = true;
      slot[q] = j;
    }
    std::string ret = stkp(base);
    if (!kw && npos == nparams) {
      line("(eval (call void &\"pyf_" + std::to_string(k) + "\" " + ret + " " + stkp(base + 2) + "))");
      return;
    }
    std::string cargs = reg();
    line("(let " + cargs + " (ptr (struct \"PV\")) $\"cargs\")");
    auto cargp = [&](int i) {
      std::string r = reg();
      line("(let " + r + " (ptr (struct \"PV\")) (offset " + cargs + " " + std::to_string(i * kPvBytes) + "))");
      return r;
    };
    for (int i = 0; i < npos; ++i) copy(cargp(i), stkp(base + 2 + static_cast<std::size_t>(i)));
    for (std::size_t q = 0; q < kwn.size(); ++q) copy(cargp(slot[q]), stkp(base + 2 + static_cast<std::size_t>(npos) + q));
    bool missing = false;
    for (bool g : given) missing = missing || !g;
    if (missing) {
      // fname|argcount|kwonly|given flags|parameter names
      std::string spec = fname + "|" + std::to_string(c->argcount) + "|" + std::to_string(c->kwonlyargcount) + "|";
      for (bool g : given) spec += g ? '1' : '0';
      spec += "|";
      for (int i = 0; i < nparams; ++i) spec += (i ? "," : "") + c->localsplusnames[static_cast<std::size_t>(i)];
      std::string dflt = reg(), kwd = reg();
      line("(let " + dflt + " (ptr (struct \"PV\")) @\"" + defaults_sym(k) + "\")");
      line("(let " + kwd + " (ptr (struct \"PV\")) @\"" + kwdefaults_sym(k) + "\")");
      helper("pyrt_fill_args", {cargs, "@\"" + m_.str(spec) + "\"", dflt, kwd});
    }
    line("(eval (call void &\"pyf_" + std::to_string(k) + "\" " + ret + " " + cargs + "))");
  }

  // The name of a global load or store: a def bound once (a Func), or a value. Builtins other than range are refused.
  void load_name(const std::string &name, bool push_null, Stack &st) {
    if (!valid_ident(name)) fail("name '" + name + "' is not an ASCII identifier");
    if (name == "range" && !m_.stores.count("range")) {
      st.push_back(Kind{Kind::Range, 0});
      if (push_null) st.push_back(Kind{Kind::Null, 0});
      return;
    }
    if (!m_.stores.count(name)) {
      if (!is_builtin(name)) fail("name '" + name + "' is never assigned in the module (that builtin is not lowered yet)");
      std::string dst = stkp(st.size());
      helper("pyrt_builtin", {dst, "@\"" + m_.str(name) + "\""});
      st.push_back(Kind{Kind::Val, 0});
      if (push_null) st.push_back(Kind{Kind::Null, 0});
      return;
    }
    m_.globals.insert(name);
    std::string g = globp(name);
    line("(eval (call void &\"pyrt_check_name\" " + g + " @\"" + m_.str(name) + "\"))");
    auto def = m_.def_of.find(name);
    std::size_t d = st.size();
    if (def != m_.def_of.end()) {
      st.push_back(Kind{Kind::Func, def->second});
    } else {
      std::string dst = stkp(d);
      copy(dst, g);
      st.push_back(Kind{Kind::Val, 0});
    }
    if (push_null) st.push_back(Kind{Kind::Null, 0});
  }

  void store_name(const std::string &name, Stack &st) {
    if (!valid_ident(name)) fail("name '" + name + "' is not an ASCII identifier");
    m_.globals.insert(name);
    Kind top = pop(st);
    std::size_t d = st.size();
    if (top.k == Kind::Val) {
      std::string g = globp(name);
      copy(g, stkp(d));
      return;
    }
    if (top.k == Kind::Func && m_.def_name[static_cast<std::size_t>(top.idx)] == name) {
      std::string g = globp(name);
      set_tag(g, kTagFunc, top.idx);
      return;
    }
    fail("storing " + std::string(kind_name(top)) + " into '" + name + "' not lowered yet");
  }

  void step(const Insn &in, Stack &st, std::size_t &jump_to, Stack &jump_st, bool &has_jump, bool &falls) {
    const std::string &n = in.name;
    int arg = in.arg;
    std::size_t d = st.size();
    if (n == "RESUME" || n == "NOP") return;

    if (n == "LOAD_CONST") {
      const Obj &c = *code_.consts.at(static_cast<std::size_t>(arg));
      if (c.kind == Obj::Kind::Code) {
        st.push_back(Kind{Kind::Code, arg});
        return;
      }
      constant_into(stkp(d), c);
      st.push_back(Kind{Kind::Val, 0});
      return;
    }
    if (n == "PUSH_NULL") {
      st.push_back(Kind{Kind::Null, 0});
      return;
    }
    if (n == "POP_TOP") {
      pop(st);
      return;
    }
    if (n == "COPY") {
      if (arg < 1 || static_cast<std::size_t>(arg) > d) fail("COPY past the stack");
      Kind src = st[d - static_cast<std::size_t>(arg)];
      if (src.k == Kind::Iter) fail("copy of a range iterator not lowered yet");
      copy(stkp(d), stkp(d - static_cast<std::size_t>(arg)));
      st.push_back(src);
      return;
    }
    if (n == "SWAP") {
      if (arg < 2 || static_cast<std::size_t>(arg) > d) fail("SWAP past the stack");
      std::size_t other = d - static_cast<std::size_t>(arg);
      std::string a = stkp(d - 1), b = stkp(other), t = reg();
      line("(let " + t + " (ptr (struct \"PV\")) (offset %4 0))");
      copy(t, a);
      copy(a, b);
      copy(b, t);
      std::swap(st[d - 1], st[other]);
      return;
    }
    if (n == "LOAD_FAST" || n == "LOAD_FAST_CHECK") {
      if (static_cast<std::size_t>(arg) >= code_.localsplusnames.size()) fail("local index out of range");
      if (n == "LOAD_FAST_CHECK") {
        line("(eval (call void &\"pyrt_check_local\" " + locp(arg) + " @\"" + m_.str(code_.localsplusnames[arg]) + "\"))");
      }
      copy(stkp(d), locp(arg));
      st.push_back(Kind{Kind::Val, 0});
      return;
    }
    if (n == "LOAD_FAST_LOAD_FAST") {
      int hi = arg >> 4, lo = arg & 15;
      copy(stkp(d), locp(hi));
      st.push_back(Kind{Kind::Val, 0});
      copy(stkp(d + 1), locp(lo));
      st.push_back(Kind{Kind::Val, 0});
      return;
    }
    if (n == "STORE_FAST") {
      Kind top = pop(st);
      if (top.k != Kind::Val) fail("storing " + std::string(kind_name(top)) + " in a local not lowered yet");
      copy(locp(arg), stkp(d - 1));
      return;
    }
    if (n == "STORE_FAST_LOAD_FAST") {
      Kind top = pop(st);
      if (top.k != Kind::Val) fail("storing " + std::string(kind_name(top)) + " in a local not lowered yet");
      copy(locp(arg >> 4), stkp(d - 1));
      copy(stkp(d - 1), locp(arg & 15));
      st.push_back(Kind{Kind::Val, 0});
      return;
    }
    if (n == "STORE_FAST_STORE_FAST") {
      Kind top = pop(st);
      Kind next = pop(st);
      if (top.k != Kind::Val || next.k != Kind::Val) fail("storing a non-value in a local not lowered yet");
      copy(locp(arg >> 4), stkp(d - 1));
      copy(locp(arg & 15), stkp(d - 2));
      return;
    }
    if (n == "LOAD_NAME") {
      load_name(code_.names.at(static_cast<std::size_t>(arg)), false, st);
      return;
    }
    if (n == "LOAD_GLOBAL") {
      load_name(code_.names.at(static_cast<std::size_t>(arg >> 1)), (arg & 1) != 0, st);
      return;
    }
    if (n == "STORE_NAME" || n == "STORE_GLOBAL") {
      store_name(code_.names.at(static_cast<std::size_t>(arg)), st);
      return;
    }
    if (n == "MAKE_FUNCTION") {
      if (k_ != 0) fail("a def inside a function (a closure or nested function) not lowered yet");
      Kind top = pop(st);
      if (top.k != Kind::Code) fail("MAKE_FUNCTION of " + std::string(kind_name(top)) + " not lowered yet");
      const Code *c = code_.consts.at(static_cast<std::size_t>(top.idx))->code.get();
      auto it = m_.fn_of.find(c);
      if (it == m_.fn_of.end()) fail("a function object that is not bound by a def not lowered yet");
      st.push_back(Kind{Kind::Func, it->second});
      return;
    }
    if (n == "SET_FUNCTION_ATTRIBUTE") {   // [value, function] -> function
      if (d < 2 || st[d - 1].k != Kind::Func) fail("SET_FUNCTION_ATTRIBUTE without a def");
      int fk = st[d - 1].idx;
      if (arg == 1 || arg == 2) {
        need_val(st[d - 2], "as a def's defaults");
        std::string g = reg();
        line("(let " + g + " (ptr (struct \"PV\")) @\"" + (arg == 1 ? defaults_sym(fk) : kwdefaults_sym(fk)) + "\")");
        copy(g, stkp(d - 2));
      } else if (arg != 4) {   // 4: annotations, which nothing reads here
        fail("a closure (SET_FUNCTION_ATTRIBUTE " + std::to_string(arg) + ") not lowered yet");
      }
      st.erase(st.end() - 2);
      return;
    }

    if (n == "BINARY_OP") {
      // NB_* (0..12), and 13 and up for the in-place forms (+=, ...), which change a list or an array in place
      if (arg < 0 || arg > 25) fail("binary operator (NB_* " + std::to_string(arg) + ") not lowered yet");
      if (d < 2) fail("BINARY_OP past the stack");
      need_val(st[d - 2], "as a binary operator operand");
      need_val(st[d - 1], "as a binary operator operand");
      std::string dst = stkp(d - 2), a = stkp(d - 2), b = stkp(d - 1);
      helper("pyrt_binop", {"(const long " + std::to_string(arg) + ")", dst, a, b});
      pop(st);
      return;
    }
    if (n == "COMPARE_OP") {
      int cmp = arg >> 5;
      if (cmp > 5) fail("comparison " + std::to_string(cmp) + " not lowered yet");
      if (d < 2) fail("COMPARE_OP past the stack");
      need_val(st[d - 2], "as a comparison operand");
      need_val(st[d - 1], "as a comparison operand");
      std::string dst = stkp(d - 2), a = stkp(d - 2), b = stkp(d - 1);
      helper("pyrt_cmp", {"(const long " + std::to_string(cmp) + ")", dst, a, b});
      // bit 16: the result is converted to a bool (a comparison that a branch tests; an array's raises there)
      if (arg & 16) helper("pyrt_unop", {"(const long 2)", dst, dst});
      pop(st);
      return;
    }
    if (n == "UNARY_NEGATIVE" || n == "UNARY_NOT" || n == "TO_BOOL" || n == "UNARY_INVERT" ||
        (n == "CALL_INTRINSIC_1" && arg == 5)) {   // INTRINSIC_UNARY_POSITIVE
      if (d < 1) fail(n + " past the stack");
      need_val(st[d - 1], "as an operand of a unary operator");
      int op = n == "UNARY_NEGATIVE" ? 0 : n == "UNARY_NOT" ? 1 : n == "TO_BOOL" ? 2 : n == "UNARY_INVERT" ? 3 : 4;
      std::string p = stkp(d - 1);
      helper("pyrt_unop", {"(const long " + std::to_string(op) + ")", p, p});
      return;
    }
    if (n == "POP_JUMP_IF_FALSE" || n == "POP_JUMP_IF_TRUE") {
      Kind top = pop(st);
      if (top.k != Kind::Val) fail("branch on " + std::string(kind_name(top)) + " not lowered yet");
      std::string c = reg(), b = reg();
      line("(let " + c + " int (call int &\"pyrt_truth\" " + stkp(d - 1) + "))");
      line("(let " + b + " bool (" + std::string(n == "POP_JUMP_IF_TRUE" ? "ne" : "eq") + " int " + c + " (const int 0)))");
      line("(if " + b + " (then (goto \"o" + std::to_string(jump_target(in)) + "\")))");
      jump_to = jump_target(in);
      jump_st = st;
      has_jump = true;
      return;
    }
    if (n == "POP_JUMP_IF_NONE" || n == "POP_JUMP_IF_NOT_NONE") {
      Kind top = pop(st);
      if (top.k != Kind::Val) fail("branch on " + std::string(kind_name(top)) + " not lowered yet");
      std::string tag = field(stkp(d - 1), 0), v = reg(), b = reg();
      line("(let " + v + " long (load long " + tag + "))");
      line("(let " + b + " bool (" + std::string(n == "POP_JUMP_IF_NONE" ? "eq" : "ne") + " long " + v + " (const long " +
           std::to_string(kTagNone) + ")))");
      line("(if " + b + " (then (goto \"o" + std::to_string(jump_target(in)) + "\")))");
      jump_to = jump_target(in);
      jump_st = st;
      has_jump = true;
      return;
    }
    if (n == "JUMP_FORWARD" || n == "JUMP_BACKWARD" || n == "JUMP_BACKWARD_NO_INTERRUPT") {
      line("(goto \"o" + std::to_string(jump_target(in)) + "\")");
      jump_to = jump_target(in);
      jump_st = st;
      has_jump = true;
      falls = false;
      return;
    }
    if (n == "RETURN_VALUE") {
      Kind top = pop(st);
      if (top.k != Kind::Val) fail("return of " + std::string(kind_name(top)) + " not lowered yet");
      copy("%0", stkp(d - 1));
      line("(return)");
      falls = false;
      return;
    }
    if (n == "RETURN_CONST") {
      constant_into("%0", *code_.consts.at(static_cast<std::size_t>(arg)));
      line("(return)");
      falls = false;
      return;
    }
    if (n == "CALL" || n == "CALL_KW") {
      bool kw = n == "CALL_KW";
      std::size_t top = kw ? d - 1 : d;   // CALL_KW's keyword names are on top, above the arguments
      if (arg < 0 || d < static_cast<std::size_t>(arg) + 2 + (kw ? 1 : 0)) fail(n + " past the stack");
      std::size_t base = top - static_cast<std::size_t>(arg) - 2;
      Kind callee = st[base], self = st[base + 1];
      for (std::size_t i = base + 2; i < top; ++i) need_arg(st[i]);
      if (callee.k == Kind::Val) {
        // a value: a builtin, numpy's function or scalar type, or a method (self is LOAD_ATTR's); the runtime calls it
        if (self.k == Kind::Null) set_tag(stkp(base + 1), kTagUnbound, 0);
        else if (self.k != Kind::Self) fail("a call with " + std::string(kind_name(self)) + " as its self not lowered yet");
        if (kw) {
          need_val(st[d - 1], "as the keyword names of a call");
          helper("pyrt_call_kw", {stkp(base), "(const long " + std::to_string(arg) + ")", stkp(d - 1)});
        } else {
          helper("pyrt_call", {stkp(base), "(const long " + std::to_string(arg) + ")"});
        }
        st.resize(base);
        st.push_back(Kind{Kind::Val, 0});
        return;
      }
      if (kw && callee.k != Kind::Func) fail("keyword arguments in a call of " + std::string(kind_name(callee)) + " not lowered yet");
      if (self.k != Kind::Null) fail("a method call (an object as self) not lowered yet");
      for (std::size_t i = base + 2; i < top; ++i) need_val(st[i], "as a call argument");
      if (callee.k == Kind::Func) {
        call_def(in, callee.idx, base, arg, kw);
      } else if (callee.k == Kind::Range) {
        if (arg < 1 || arg > 3) fail("range() with " + std::to_string(arg) + " arguments not lowered yet");
        std::string ret = stkp(base), argp = stkp(base + 2);
        helper("pyrt_range", {ret, "(const long " + std::to_string(arg) + ")", argp});
        st.resize(base);
        st.push_back(Kind{Kind::Iter, 0});
        return;
      } else {
        fail("call of " + std::string(kind_name(callee)) + " not lowered yet (only a def or range())");
      }
      st.resize(base);
      st.push_back(Kind{Kind::Val, 0});
      return;
    }
    if (n == "GET_ITER") {
      if (d < 1) fail("GET_ITER past the stack");
      if (st.back().k == Kind::Iter) return;   // range() is its own iterator here
      need_val(st.back(), "iterated");
      std::string p = stkp(d - 1);
      helper("pyrt_get_iter", {p, p});
      st.back() = Kind{Kind::Iter, 0};
      return;
    }
    if (n == "FOR_ITER") {
      if (d < 1 || st.back().k != Kind::Iter) fail("FOR_ITER without an iterator");
      std::string r = reg(), ex = reg();
      line("(let " + r + " int (call int &\"pyrt_for_iter\" " + stkp(d - 1) + " " + stkp(d) + "))");
      line("(let " + ex + " bool (eq int " + r + " (const int 0)))");
      std::size_t target = jump_target(in);
      line("(if " + ex + " (then (goto \"o" + std::to_string(target) + "\")))");
      // Exhausted: the target sees one dummy entry more (END_FOR pops it), as dis.stack_effect gives for FOR_ITER's jump.
      jump_to = target;
      jump_st = st;
      jump_st.push_back(Kind{Kind::Null, 0});
      has_jump = true;
      st.push_back(Kind{Kind::Val, 0});
      return;
    }
    if (n == "END_FOR") {
      pop(st);
      return;
    }
    if (n == "LOAD_FAST_AND_CLEAR") {   // a comprehension saves its hidden local (perhaps unbound) and clears it
      std::string l = locp(arg);
      copy(stkp(d), l);
      set_tag(l, kTagUnbound, 0);
      st.push_back(Kind{Kind::Val, 0});
      return;
    }
    if (n == "LIST_APPEND" || n == "MAP_ADD") {
      std::size_t nv = n == "MAP_ADD" ? 2 : 1;   // the value (MAP_ADD: key, value) is popped; the container is below
      if (arg < 1 || d < nv + static_cast<std::size_t>(arg)) fail(n + " past the stack");
      for (std::size_t i = d - nv; i < d; ++i) need_val(st[i], "added to a comprehension's result");
      std::string cont = stkp(d - nv - static_cast<std::size_t>(arg));
      if (nv == 1) helper("pyrt_list_append", {cont, stkp(d - 1)});
      else helper("pyrt_map_add", {cont, stkp(d - 2), stkp(d - 1)});
      st.resize(d - nv);
      return;
    }
    if (n == "BUILD_MAP" || n == "BUILD_CONST_KEY_MAP") {
      std::size_t cnt = n == "BUILD_MAP" ? 2 * static_cast<std::size_t>(arg) : static_cast<std::size_t>(arg) + 1;
      if (arg < 0 || cnt > d) fail(n + " past the stack");
      std::size_t lo = d - cnt;
      for (std::size_t i = lo; i < d; ++i) need_val(st[i], "in a dict display");
      std::string p = stkp(lo);
      helper(n == "BUILD_MAP" ? "pyrt_build_map" : "pyrt_build_const_key_map", {p, p, "(const long " + std::to_string(arg) + ")"});
      st.resize(lo);
      st.push_back(Kind{Kind::Val, 0});
      return;
    }
    if (n == "DICT_UPDATE") {   // {**a}: the dict is arg below the popped mapping
      if (arg < 1 || static_cast<std::size_t>(arg) + 1 > d) fail("DICT_UPDATE past the stack");
      need_val(st[d - 1], "merged into a dict");
      helper("pyrt_dict_update", {stkp(d - 1 - static_cast<std::size_t>(arg)), stkp(d - 1)});
      pop(st);
      return;
    }
    if (n == "CONTAINS_OP" || n == "IS_OP") {   // [a, b] -> a in b / a is b; arg 1 inverts
      if (d < 2) fail(n + " past the stack");
      need_val(st[d - 2], "as an operand of in or is");
      if (n == "IS_OP") need_val(st[d - 1], "as an operand of is");
      else need_arg(st[d - 1]);   // a range() is a container here
      std::string p = stkp(d - 2);
      helper(n == "CONTAINS_OP" ? "pyrt_contains" : "pyrt_is", {p, p, stkp(d - 1), "(const long " + std::to_string(arg & 1) + ")"});
      pop(st);
      return;
    }
    if (n == "DELETE_SUBSCR") {   // [container, key]
      if (d < 2) fail("DELETE_SUBSCR past the stack");
      need_val(st[d - 2], "in a del");
      need_val(st[d - 1], "in a del");
      helper("pyrt_delitem", {stkp(d - 2), stkp(d - 1)});
      st.resize(d - 2);
      return;
    }
    if (n == "CONVERT_VALUE") {   // 1 str(), 2 repr(), 3 ascii()
      if (d < 1) fail("CONVERT_VALUE past the stack");
      if (arg == 3) fail("the ascii() conversion (!a) not lowered yet");
      need_val(st[d - 1], "formatted");
      std::string p = stkp(d - 1);
      helper("pyrt_convert", {p, p, "(const long " + std::to_string(arg) + ")"});
      return;
    }
    if (n == "FORMAT_SIMPLE") {
      if (d < 1) fail("FORMAT_SIMPLE past the stack");
      need_val(st[d - 1], "formatted");
      std::string p = stkp(d - 1), none = reg();
      line("(let " + none + " (ptr (struct \"PV\")) (offset %4 0))");
      set_tag(none, kTagUnbound, 0);
      helper("pyrt_format", {p, p, none});
      return;
    }
    if (n == "FORMAT_WITH_SPEC") {   // [value, spec]
      if (d < 2) fail("FORMAT_WITH_SPEC past the stack");
      need_val(st[d - 2], "formatted");
      need_val(st[d - 1], "as a format spec");
      std::string p = stkp(d - 2);
      helper("pyrt_format", {p, p, stkp(d - 1)});
      pop(st);
      return;
    }
    if (n == "BUILD_STRING") {
      if (arg < 0 || static_cast<std::size_t>(arg) > d) fail("BUILD_STRING past the stack");
      std::size_t lo = d - static_cast<std::size_t>(arg);
      for (std::size_t i = lo; i < d; ++i) need_val(st[i], "in an f-string");
      std::string p = stkp(lo);
      helper("pyrt_build_string", {p, p, "(const long " + std::to_string(arg) + ")"});
      st.resize(lo);
      st.push_back(Kind{Kind::Val, 0});
      return;
    }
    if (n == "IMPORT_NAME") {
      // [level, fromlist] -> the module; numpy is the only module the runtime has
      const std::string &name = code_.names.at(static_cast<std::size_t>(arg));
      if (!importable(name)) fail("import of module '" + name + "' (only numpy, numpy.linalg and numpy.random are lowered)");
      if (d < 2) fail("IMPORT_NAME past the stack");
      need_val(st[d - 2], "as an import's level");
      need_val(st[d - 1], "as an import's from-list");
      helper("pyrt_import", {stkp(d - 2), "@\"" + m_.str(name) + "\"", stkp(d - 1)});
      pop(st);
      return;
    }
    if (n == "IMPORT_FROM") {
      if (d < 1) fail("IMPORT_FROM past the stack");
      need_val(st[d - 1], "as a module");
      const std::string &name = code_.names.at(static_cast<std::size_t>(arg));
      helper("pyrt_getattr", {stkp(d), stkp(d - 1), "@\"" + m_.str(name) + "\""});
      st.push_back(Kind{Kind::Val, 0});
      return;
    }
    if (n == "LOAD_ATTR") {
      if (d < 1) fail("LOAD_ATTR past the stack");
      need_val(st[d - 1], "as an object whose attribute is read");
      const std::string &name = code_.names.at(static_cast<std::size_t>(arg >> 1));
      std::string sym = "@\"" + m_.str(name) + "\"";
      if (arg & 1) {
        // the method form: [method, self] or [attribute, NULL], decided at run time
        helper("pyrt_load_method", {stkp(d - 1), sym});
        st.push_back(Kind{Kind::Self, 0});
      } else {
        std::string p = stkp(d - 1);
        helper("pyrt_getattr", {p, p, sym});
      }
      return;
    }
    if (n == "BUILD_LIST" || n == "BUILD_TUPLE" || n == "BUILD_SLICE") {
      if (arg < 0 || static_cast<std::size_t>(arg) > d) fail(n + " past the stack");
      if (n == "BUILD_SLICE" && arg != 2 && arg != 3) fail("BUILD_SLICE of " + std::to_string(arg) + " items");
      std::size_t lo = d - static_cast<std::size_t>(arg);
      for (std::size_t i = lo; i < d; ++i) need_val(st[i], "as an item");
      std::string p = stkp(lo);
      helper(n == "BUILD_LIST" ? "pyrt_build_list" : n == "BUILD_TUPLE" ? "pyrt_build_tuple" : "pyrt_build_slice",
             {p, p, "(const long " + std::to_string(arg) + ")"});
      st.resize(lo);
      st.push_back(Kind{Kind::Val, 0});
      return;
    }
    if (n == "LIST_EXTEND") {
      if (arg < 1 || static_cast<std::size_t>(arg) + 1 > d) fail("LIST_EXTEND past the stack");
      need_val(st[d - 1], "extending a list");
      need_val(st[d - 1 - static_cast<std::size_t>(arg)], "as the list LIST_EXTEND extends");
      helper("pyrt_list_extend", {stkp(d - 1 - static_cast<std::size_t>(arg)), stkp(d - 1)});
      pop(st);
      return;
    }
    if (n == "BINARY_SUBSCR") {
      if (d < 2) fail("BINARY_SUBSCR past the stack");
      need_val(st[d - 2], "subscripted");
      need_val(st[d - 1], "as a subscript");
      std::string p = stkp(d - 2);
      helper("pyrt_getitem", {p, p, stkp(d - 1)});
      pop(st);
      return;
    }
    if (n == "STORE_SUBSCR") {   // [value, container, key]
      if (d < 3) fail("STORE_SUBSCR past the stack");
      for (std::size_t i = d - 3; i < d; ++i) need_val(st[i], "in an item assignment");
      helper("pyrt_setitem", {stkp(d - 2), stkp(d - 1), stkp(d - 3)});
      st.resize(d - 3);
      return;
    }
    if (n == "BINARY_SLICE") {   // [container, start, stop]
      if (d < 3) fail("BINARY_SLICE past the stack");
      for (std::size_t i = d - 3; i < d; ++i) need_val(st[i], "in a slice");
      std::string p = stkp(d - 3);
      helper("pyrt_getslice", {p, p, stkp(d - 2), stkp(d - 1)});
      st.resize(d - 2);
      return;
    }
    if (n == "STORE_SLICE") {   // [value, container, start, stop]
      if (d < 4) fail("STORE_SLICE past the stack");
      for (std::size_t i = d - 4; i < d; ++i) need_val(st[i], "in a slice assignment");
      helper("pyrt_setslice", {stkp(d - 3), stkp(d - 2), stkp(d - 1), stkp(d - 4)});
      st.resize(d - 4);
      return;
    }
    if (n == "UNPACK_SEQUENCE") {
      if (d < 1) fail("UNPACK_SEQUENCE past the stack");
      need_val(st[d - 1], "unpacked");
      helper("pyrt_unpack", {stkp(d - 1), "(const long " + std::to_string(arg) + ")"});
      pop(st);
      for (int i = 0; i < arg; ++i) st.push_back(Kind{Kind::Val, 0});
      return;
    }
    fail(opcode_reason(n) + " not lowered yet");
  }

  // The refusal's name for an opcode, by the construct it belongs to.
  static std::string opcode_reason(const std::string &n) {
    auto starts = [&](const char *p) { return n.rfind(p, 0) == 0; };
    if (n == "RETURN_GENERATOR" || n == "YIELD_VALUE" || n == "SEND" || n == "END_SEND" || n == "GET_AWAITABLE" ||
        n == "GET_YIELD_FROM_ITER") {
      return "generator (" + n + ")";
    }
    if (n == "LOAD_BUILD_CLASS") return "class definition (" + n + ")";
    if (n == "IMPORT_STAR") return "import * (" + n + ")";
    if (n == "STORE_FAST_MAYBE_NULL") return "comprehension (" + n + ")";
    if (n == "BUILD_SET" || n == "SET_ADD" || n == "SET_UPDATE") return "set (" + n + ")";
    if (n == "DICT_MERGE") return "** arguments (" + n + ")";
    if (n == "MAKE_CELL" || n == "COPY_FREE_VARS" || starts("LOAD_DEREF") || starts("STORE_DEREF") || n == "LOAD_CLOSURE" ||
        n == "DELETE_DEREF" || n == "LOAD_FROM_DICT_OR_DEREF") {
      return "closure (" + n + ")";
    }
    if (starts("RAISE") || starts("RERAISE") || n == "PUSH_EXC_INFO" || n == "POP_EXCEPT" || n == "CHECK_EXC_MATCH" ||
        n == "WITH_EXCEPT_START" || n == "CHECK_EG_MATCH" || n == "LOAD_ASSERTION_ERROR") {
      return "exception handling (" + n + ")";
    }
    if (n == "CALL_FUNCTION_EX") return "star arguments (" + n + ")";
    if (n == "CALL_INTRINSIC_1" || n == "CALL_INTRINSIC_2") return "intrinsic (" + n + ")";
    if (n == "DELETE_NAME" || n == "DELETE_FAST" || n == "DELETE_GLOBAL") return "del (" + n + ")";
    return "opcode " + n;
  }
};

}  // namespace

std::string lower_module(const Pyc &pyc, const std::string &source_name) {
  Module m;
  m.fns.push_back(pyc.main.get());
  m.def_name.push_back("");
  // Pass 1: the module's defs. A def is LOAD_CONST code, MAKE_FUNCTION, STORE_NAME name in the module's own code. A function
  // object with attributes (defaults, annotations) is refused here: its MAKE_FUNCTION is followed by SET_FUNCTION_ATTRIBUTE.
  std::vector<Insn> top = linear(*pyc.main);
  std::map<std::string, int> def_count;
  bool has_class = false;
  for (const Insn &in : top) has_class = has_class || in.name == "LOAD_BUILD_CLASS";
  for (std::size_t i = 0; i < top.size(); ++i) {
    const Insn &in = top[i];
    if (in.name != "LOAD_CONST" || i + 1 >= top.size() || top[i + 1].name != "MAKE_FUNCTION") continue;
    const Obj &c = *pyc.main->consts.at(static_cast<std::size_t>(in.arg));
    if (c.kind != Obj::Kind::Code) continue;
    std::size_t after = i + 2;   // past the def's SET_FUNCTION_ATTRIBUTEs (defaults, annotations)
    while (after < top.size() && top[after].name == "SET_FUNCTION_ATTRIBUTE") ++after;
    int k = static_cast<int>(m.fns.size());
    m.fns.push_back(c.code.get());
    m.fn_of[c.code.get()] = k;
    m.max_params = std::max(m.max_params, c.code->argcount + c.code->kwonlyargcount);
    std::string bound;
    if (after < top.size() && top[after].name == "STORE_NAME") {
      bound = pyc.main->names.at(static_cast<std::size_t>(top[after].arg));
      def_count[bound] += 1;
    }
    m.def_name.push_back(bound);
  }
  // Pass 2: every store of a name, in the module and in its functions.
  for (std::size_t k = 0; k < m.fns.size(); ++k) {
    for (const Insn &in : linear(*m.fns[k])) {
      if (in.name == "STORE_NAME" || in.name == "STORE_GLOBAL") {
        m.stores[m.fns[k]->names.at(static_cast<std::size_t>(in.arg))] += 1;
      }
    }
  }
  // A def binds its name once; a name a def binds and something else also binds is refused, and so is a def without
  // a name of its own.
  for (std::size_t k = 0; k < m.fns.size(); ++k) check_code(*m.fns[k], static_cast<int>(k));
  for (std::size_t k = 1; k < m.fns.size(); ++k) {
    const std::string &name = m.def_name[k];
    if (name.empty()) {
      if (has_class) refuse("class definition (LOAD_BUILD_CLASS) not lowered yet");
      refuse("a function object that is not bound by a def not lowered yet");
    }
    if (def_count[name] != 1 || m.stores[name] != 1) refuse("function '" + name + "' is bound more than once not lowered yet");
    m.def_of[name] = static_cast<int>(k);
  }

  std::vector<std::string> fn_text;
  for (std::size_t k = 0; k < m.fns.size(); ++k) {
    fn_text.push_back(FnLower(m, static_cast<int>(k)).lower());
  }

  std::ostringstream out;
  out << "(ir-module \"" << source_name << "\" (layout (short 2) (int 4) (long 8) (long_long 8) (pointer 8) (float 4)"
      << " (double 8) (long_double 16)))\n";
  out << "(producer \"cpython-3.13\")\n";
  out << "(abi-type \"PV\" 32 8 (memory))\n";
  // The name the driver prints is always a global, even when the module never assigns it.
  m.globals.insert("result");
  for (const std::string &g : m.globals) {
    out << "(global \"" << gsym(g) << "\" (struct \"PV\") " << kPvBytes << " 8 (init (zero 0 " << kPvBytes << ")))\n";
  }
  for (std::size_t k = 1; k < m.fns.size(); ++k) {
    for (const std::string &g : {defaults_sym(static_cast<int>(k)), kwdefaults_sym(static_cast<int>(k))}) {
      out << "(global \"" << g << "\" (struct \"PV\") " << kPvBytes << " 8 (init (zero 0 " << kPvBytes << ")))\n";
    }
  }
  for (const std::string &d : m.data) out << d;
  for (const std::string &f : fn_text) out << "\n" << f;
  return out.str();
}

}  // namespace cpy
