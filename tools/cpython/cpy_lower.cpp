// CPython 3.13 .pyc -> Path B mid-level IR text (docs/notes/pathb-stage2.md is the IR; docs/notes/cpython-pathb.md has the
// design).
//
// The values are CPython's own objects: the program is linked with libpython, which supplies the object model and the C
// API, and the runtime (tests/cpython/runtime/pyc.c) gives each opcode's semantics as a C function over the C API, the way
// CPython's bytecodes.c does. The IR holds the control flow: one IR function per code object, whose body runs one runtime
// call per instruction on a frame (`PycFrame`: the fast locals, cells and the operand stack), and whose jumps, loops,
// returns and exception handlers (co_exceptiontable) are IR branches.
//
// Per module (a name such as numpy._core.numeric, mangled into SYM):
//   pymod_SYM(globals)    runs the module's code with that dict as its globals (the importer calls it);
//   pyb_SYM_K(frame)      the body of code object K (0 is the module; nested code objects are numbered depth-first in the
//                         order of co_consts), returning the result (a new reference) or NULL with an exception set;
//   pyv_SYM_K(...)        the vectorcall entry that MAKE_FUNCTION installs on a function object of code object K: it binds
//                         the arguments into a new frame (pyc_call) and runs pyb_SYM_K, or makes a generator of it.
// The .pyc's marshal data is embedded (pyblob_SYM): the runtime reads the code objects from it with libpython's marshal, so
// the constants, names and code objects that functions carry are CPython's.
#include "cpy_lower.hpp"

#include <cstdint>
#include <cstdio>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "cpy_opcodes.inc"   // kCpyOps: 3.13's opcode numbers, names, inline cache sizes and relative jumps

namespace cpy {

namespace {

[[noreturn]] void refuse(const std::string &what) { throw std::runtime_error("refused: " + what); }

// The opcode of a name, or -1.
int opnum(const char *name) {
  for (int i = 0; i < kCpyNumOpcodes; ++i) {
    if (kCpyOps[i].name && std::string(kCpyOps[i].name) == name) return i;
  }
  return -1;
}

// Escapes bytes for an IR (string "...") literal.
std::string ir_escape(const std::string &s) {
  std::string out;
  out.reserve(s.size());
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
// the unit after the instruction and its inline caches (the base of relative jumps, and the fall-through). Byte offsets.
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

// One entry of co_exceptiontable (3.13: per entry, the start, length, target and depth-and-lasti, each a big-endian varint
// of 6-bit groups with 0x40 marking a continuation; offsets in code units), as byte offsets.
struct Handler {
  std::size_t start, end, target;
  int depth;
  bool lasti;
};

std::vector<Handler> exception_table(const std::string &t) {
  std::vector<Handler> out;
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
    std::uint64_t start = varint(), len = varint(), target = varint(), dl = varint();
    out.push_back(Handler{2 * start, 2 * (start + len), 2 * target, static_cast<int>(dl >> 1), (dl & 1) != 0});
  }
  return out;
}

std::string lower_name(const std::string &n) {
  std::string s;
  for (char c : n) s += static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
  return s;
}

// A module name as a symbol part: [A-Za-z0-9] kept, '_' doubled, and any other byte as _XX.
std::string mangle(const std::string &name) {
  std::string out;
  char buf[8];
  for (unsigned char c : name) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
      out += static_cast<char>(c);
    } else if (c == '_') {
      out += "__";
    } else {
      std::snprintf(buf, sizeof buf, "_%02x", c);
      out += buf;
    }
  }
  return out;
}

struct Module {
  std::string sym;
  std::vector<const Code *> codes;   // codes[k]: depth-first over co_consts, the module first
  std::map<const Code *, int> index;
  void collect(const Code *c) {
    index[c] = static_cast<int>(codes.size());
    codes.push_back(c);
    for (const ObjPtr &o : c->consts) {
      if (o->kind == Obj::Kind::Code) collect(o->code.get());
    }
  }
};

class FnLower {
 public:
  FnLower(const Module &m, int k) : m_(m), k_(k), code_(*m.codes[static_cast<std::size_t>(k)]) {}

  std::string lower() {
    std::vector<Insn> insns = linear(code_);
    std::vector<Handler> handlers = exception_table(code_.exctable);
    for (const Insn &in : insns) at_[in.start] = &in;
    std::ostringstream out;
    out << "(function \"pyb_" << m_.sym << "_" << k_ << "\" (ret (ptr char)) (params (param %0 \"f\" (ptr char)))\n";
    // The code's bytecode (the frame's code_base): the frame header's instr_ptr is an address in it.
    code_base_ = reg();
    out << "  (let " << code_base_ << " (ptr char) (load (ptr char) (offset %0 " << kOffCodeBase << ")))\n";
    const Insn *prev = nullptr;
    for (const Insn &in : insns) {
      cur_.clear();
      // Errors go to the handler that covers the instruction, or out of the function.
      err_ = "unwind";
      for (std::size_t h = 0; h < handlers.size(); ++h) {
        if (in.op_off >= handlers[h].start && in.op_off < handlers[h].end) {
          err_ = "h" + std::to_string(h);
          break;
        }
      }
      off_ = in.op_off;
      step(in, prev);
      out << "  (label \"o" << in.start << "\")\n" << cur_;
      prev = &in;
    }
    // Past the last instruction (never reached: every path returns, raises or jumps).
    out << "  (label \"o" << code_.code.size() << "\")\n    (return (null (ptr char)))\n";
    for (std::size_t h = 0; h < handlers.size(); ++h) {
      out << "  (label \"h" << h << "\")\n";
      out << "    (eval (call int &\"pyc_enter_handler\" %0 (const int " << handlers[h].depth << ") (const int "
          << (handlers[h].lasti ? 1 : 0) << ")))\n";
      out << "    (goto \"o" << handlers[h].target << "\")\n";
    }
    out << "  (label \"unwind\")\n    (return (null (ptr char)))\n)\n";
    return out.str();
  }

 private:
  const Module &m_;
  int k_;
  const Code &code_;
  std::map<std::size_t, const Insn *> at_;
  std::string cur_, err_;
  std::size_t off_ = 0;   // the offset of the instruction being lowered
  int next_reg_ = 1;
  std::string code_base_;
  bool resumed_ = false;   // past the code's first RESUME (the prologue's instructions do not set instr_ptr)
  // PycFrame's offsets of code_base and of its frame header's instr_ptr (tests/cpython/runtime/pyc.h's
  // PYC_OFF_CODE_BASE and PYC_OFF_INSTR_PTR, which pyc_frame.c checks against CPython's frame header).
  static constexpr int kOffCodeBase = 8;
  static constexpr int kOffInstrPtr = 144;

  std::string reg() { return "%" + std::to_string(next_reg_++); }
  void line(const std::string &s) { cur_ += "    " + s + "\n"; }
  // A call of a runtime function that returns an int status (negative: an exception is set).
  std::string call(const std::string &fn, const std::string &args) {
    std::string r = reg();
    line("(let " + r + " int (call int &\"" + fn + "\" %0" + (args.empty() ? "" : " " + args) + "))");
    return r;
  }
  // A failed instruction: its traceback entry (the offset gives the line), then the handler or the way out.
  std::string raise_path() const {
    return "(eval (call int &\"pyc_traceback\" %0 (const int " + std::to_string(off_) + "))) (goto \"" + err_ + "\")";
  }
  void check(const std::string &r) {
    std::string c = reg();
    line("(let " + c + " bool (eq int " + r + " (const int -1)))");
    line("(if " + c + " (then " + raise_path() + "))");
  }
  static std::string iarg(int a) { return "(const int " + std::to_string(a) + ")"; }
  void go(std::size_t off) { line("(goto \"o" + std::to_string(off) + "\")"); }
  void go_if(const std::string &cond, std::size_t off) {
    std::string c = reg();
    line("(let " + c + " bool " + cond + ")");
    line("(if " + c + " (then (goto \"o" + std::to_string(off) + "\")))");
  }

  // Instructions that only move references in the frame: they call nothing that could look at the frame.
  static bool frame_local(const std::string &n) {
    static const char *const names[] = {
        "LOAD_FAST", "LOAD_FAST_CHECK", "LOAD_FAST_AND_CLEAR", "LOAD_FAST_LOAD_FAST", "STORE_FAST",
        "STORE_FAST_LOAD_FAST", "STORE_FAST_STORE_FAST", "LOAD_CONST", "RETURN_CONST", "RETURN_VALUE", "COPY", "SWAP",
        "PUSH_NULL", "END_FOR", "END_SEND", "LOAD_DEREF", "MAKE_CELL", "COPY_FREE_VARS", "BUILD_TUPLE", "BUILD_LIST",
        "POP_JUMP_IF_NONE", "POP_JUMP_IF_NOT_NONE", "JUMP_FORWARD", "JUMP_BACKWARD", "JUMP_BACKWARD_NO_INTERRUPT",
        "RAISE_VARARGS", "RERAISE", "PUSH_EXC_INFO", "POP_EXCEPT", "UNARY_NOT", "LOAD_GLOBAL", "RETURN_GENERATOR"};
    for (const char *x : names) {
      if (n == x) return true;
    }
    return false;
  }

  void step(const Insn &in, const Insn *prev) {
    const std::string &n = in.name;
    if (n == "RESUME") resumed_ = true;
    if (n == "RESUME" || n == "NOP" || n == "CACHE" || n == "RESERVED") return;
    // The frame header's instr_ptr, for an instruction that can call out: what CPython reads of a running frame
    // (f_lineno, f_lasti, warnings, tracebacks of its callees' frames).
    if (resumed_ && !frame_local(n)) {
      line("(store (ptr char) (offset %0 " + std::to_string(kOffInstrPtr) + ") (offset " + code_base_ + " " +
           std::to_string(off_) + "))");
    }
    if (n == "JUMP_FORWARD" || n == "JUMP_BACKWARD" || n == "JUMP_BACKWARD_NO_INTERRUPT") {
      go(jump_target(in));
      return;
    }
    if (n == "POP_JUMP_IF_TRUE" || n == "POP_JUMP_IF_FALSE" || n == "POP_JUMP_IF_NONE" || n == "POP_JUMP_IF_NOT_NONE") {
      std::string r = call("pyc_" + lower_name(n), "");
      check(r);
      go_if("(ne int " + r + " (const int 0))", jump_target(in));
      return;
    }
    if (n == "FOR_ITER") {
      // Exhausted: the iterator is popped, and the END_FOR and POP_TOP at the target are skipped (bytecodes.c).
      auto e = at_.find(jump_target(in));
      if (e == at_.end() || e->second->name != "END_FOR") throw std::runtime_error("pyc: FOR_ITER whose target is no END_FOR");
      std::size_t after = e->second->next;
      auto p = at_.find(after);
      if (p != at_.end() && p->second->name == "POP_TOP") after = p->second->next;
      std::string r = call("pyc_for_iter", "");
      check(r);
      go_if("(eq int " + r + " (const int 0))", after);
      return;
    }
    if (n == "SEND") {   // returned (not yielded): jump, with the result in place of the sent value
      std::string r = call("pyc_send", "");
      check(r);
      go_if("(ne int " + r + " (const int 0))", jump_target(in));
      return;
    }
    if (n == "RETURN_VALUE" || n == "RETURN_CONST") {
      std::string r = reg();
      if (n == "RETURN_VALUE") {
        line("(let " + r + " (ptr char) (call (ptr char) &\"pyc_pop\" %0))");
      } else {
        line("(let " + r + " (ptr char) (call (ptr char) &\"pyc_const\" %0 " + iarg(in.arg) + "))");
      }
      line("(return " + r + ")");
      return;
    }
    if (n == "RAISE_VARARGS" || n == "RERAISE") {   // a re-raise adds no traceback entry (as in CPython)
      call("pyc_op_" + lower_name(n), iarg(in.arg));
      line(n == "RERAISE" ? "(goto \"" + err_ + "\")" : raise_path());
      return;
    }
    if (n == "MAKE_FUNCTION") {
      // The code object is LOAD_CONST's, just before: its number names the vectorcall entry the function gets.
      if (!prev || prev->name != "LOAD_CONST") throw std::runtime_error("pyc: MAKE_FUNCTION without its LOAD_CONST");
      const Obj &c = *code_.consts.at(static_cast<std::size_t>(prev->arg));
      if (c.kind != Obj::Kind::Code) throw std::runtime_error("pyc: MAKE_FUNCTION of a constant that is no code object");
      int child = m_.index.at(c.code.get());
      check(call("pyc_make_function", "&\"pyv_" + m_.sym + "_" + std::to_string(child) + "\""));
      return;
    }
    if (n == "INTERPRETER_EXIT" || n == "ENTER_EXECUTOR" || n.rfind("INSTRUMENTED_", 0) == 0) {
      refuse("opcode " + n + " in a .pyc");
    }
    check(call("pyc_op_" + lower_name(n), iarg(in.arg)));
  }
};

}  // namespace

std::string module_symbol(const std::string &module_name) { return mangle(module_name); }

std::string lower_module(const Pyc &pyc, const std::vector<std::uint8_t> &bytes, const std::string &module_name) {
  Module m;
  m.sym = mangle(module_name);
  m.collect(pyc.main.get());
  std::ostringstream out;
  out << "(ir-module \"" << ir_escape(module_name) << "\" (layout (short 2) (int 4) (long 8) (long_long 8) (pointer 8)"
      << " (float 4) (double 8) (long_double 16)))\n";
  out << "(producer \"cpython-3.13\")\n";
  // The marshal data: the .pyc past its 16-byte header.
  std::string blob(bytes.begin() + 16, bytes.end());
  out << "(data \"pyblob_" << m.sym << "\" (const (array " << blob.size() + 1 << " (const char))) (string \""
      << ir_escape(blob) << "\\000\"))\n";
  for (std::size_t k = 0; k < m.codes.size(); ++k) {
    out << "\n" << FnLower(m, static_cast<int>(k)).lower();
    std::string ks = m.sym + "_" + std::to_string(k);
    out << "(function \"pyv_" << ks << "\" (ret (ptr char)) (params (param %0 \"fn\" (ptr char)) (param %1 \"args\" (ptr char))"
        << " (param %2 \"nargsf\" unsigned_long) (param %3 \"kwnames\" (ptr char)))\n"
        << "  (let %4 (ptr char) (call (ptr char) &\"pyc_call\" %0 %1 %2 %3 &\"pyb_" << ks << "\"))\n"
        << "  (return %4)\n)\n";
  }
  out << "(function \"pymod_" << m.sym << "\" (ret int) (params (param %0 \"globals\" (ptr char)))\n"
      << "  (let %1 int (call int &\"pyc_exec_module\" %0 @\"pyblob_" << m.sym << "\" (const long " << blob.size()
      << ") &\"pyb_" << m.sym << "_0\"))\n"
      << "  (return %1)\n)\n";
  return out.str();
}

}  // namespace cpy
