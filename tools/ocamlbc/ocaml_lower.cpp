// OCaml 4.14 bytecode -> Path B IR (the producer rule is docs/notes/pathb-stage2.md section 1; the design is
// docs/notes/ocaml-pathb.md).
//
//   ocaml_lower prog.byte --data prog_data.c > prog.ir
//
// The input is a bytecode executable written by `ocamlc` (the sections CODE, DATA and PRIM of the trailer). Every
// instruction of CODE, the linked standard library included, is lowered; nothing is interpreted at run time.
//
// The code is cut into regions: one starts at every function entry (the target of a CLOSURE or CLOSUREREC, or the
// RESTART before it) and at 0. Each region is one IR function
//
//   long ocf_N(long *st, long entry)
//
// that starts at the word offset `entry` (a switch over the region's entry points) and runs until control leaves
// through something only known at run time: an application, a return, a raise, STOP. It then stores the machine state
// back into `st` (sp, accu, env, extra_args, the pc of a raise) and returns the next code pointer (the address of a
// word of the code array, as the interpreter's pc), or a small status number (see kStatus*). The dispatcher in
// tools/ocamlbc/runtime/ocamlrt.c takes the place of the interpreter's `caml_interprete`: it maps the code pointer back
// to a region and calls it.
//
// The machine is the interpreter's: the same OCaml stack (Caml_state->extern_sp ...), the same return frames
// (PUSH_RETADDR pushes a code pointer), the same trap frames, the same closures (Code_val is a pointer into the code
// array). Values, the GC and every primitive are OCaml's own runtime (libcamlrun). Inside a region sp, accu, env and
// extra_args are IR registers; around a call that can run the GC they are on the OCaml stack, as in interp.c.
//
// A call or return whose target lands in the same region (a recursive call, the return into the caller of it) goes
// through the region's entry switch without leaving, unless the stack must grow or an action is pending. Allocation
// is the minor heap's bump pointer inline (Alloc_small); a few primitives are lowered inline with the results and
// exceptions of their C definitions (array and string access, float arithmetic and comparison); every other one is a
// direct call of its C function, named by the PRIM section.
//
// The code array itself is kept (written to the data file with DATA): closures point into it, the runtime's code
// fragment table, its backtraces and caml_callback use it, but its words are never executed.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

// caml/instruct.h, OCaml 4.14.
enum Op : int {
  ACC0, ACC1, ACC2, ACC3, ACC4, ACC5, ACC6, ACC7,
  ACC, PUSH,
  PUSHACC0, PUSHACC1, PUSHACC2, PUSHACC3,
  PUSHACC4, PUSHACC5, PUSHACC6, PUSHACC7,
  PUSHACC, POP, ASSIGN,
  ENVACC1, ENVACC2, ENVACC3, ENVACC4, ENVACC,
  PUSHENVACC1, PUSHENVACC2, PUSHENVACC3, PUSHENVACC4, PUSHENVACC,
  PUSH_RETADDR, APPLY, APPLY1, APPLY2, APPLY3,
  APPTERM, APPTERM1, APPTERM2, APPTERM3,
  RETURN, RESTART, GRAB,
  CLOSURE, CLOSUREREC,
  OFFSETCLOSUREM3, OFFSETCLOSURE0, OFFSETCLOSURE3, OFFSETCLOSURE,
  PUSHOFFSETCLOSUREM3, PUSHOFFSETCLOSURE0,
  PUSHOFFSETCLOSURE3, PUSHOFFSETCLOSURE,
  GETGLOBAL, PUSHGETGLOBAL, GETGLOBALFIELD, PUSHGETGLOBALFIELD, SETGLOBAL,
  ATOM0, ATOM, PUSHATOM0, PUSHATOM,
  MAKEBLOCK, MAKEBLOCK1, MAKEBLOCK2, MAKEBLOCK3, MAKEFLOATBLOCK,
  GETFIELD0, GETFIELD1, GETFIELD2, GETFIELD3, GETFIELD, GETFLOATFIELD,
  SETFIELD0, SETFIELD1, SETFIELD2, SETFIELD3, SETFIELD, SETFLOATFIELD,
  VECTLENGTH, GETVECTITEM, SETVECTITEM,
  GETBYTESCHAR, SETBYTESCHAR,
  BRANCH, BRANCHIF, BRANCHIFNOT, SWITCH, BOOLNOT,
  PUSHTRAP, POPTRAP, RAISE,
  CHECK_SIGNALS,
  C_CALL1, C_CALL2, C_CALL3, C_CALL4, C_CALL5, C_CALLN,
  CONST0, CONST1, CONST2, CONST3, CONSTINT,
  PUSHCONST0, PUSHCONST1, PUSHCONST2, PUSHCONST3, PUSHCONSTINT,
  NEGINT, ADDINT, SUBINT, MULINT, DIVINT, MODINT,
  ANDINT, ORINT, XORINT, LSLINT, LSRINT, ASRINT,
  EQ, NEQ, LTINT, LEINT, GTINT, GEINT,
  OFFSETINT, OFFSETREF, ISINT,
  GETMETHOD,
  BEQ, BNEQ, BLTINT, BLEINT, BGTINT, BGEINT,
  ULTINT, UGEINT,
  BULTINT, BUGEINT,
  GETPUBMET, GETDYNMET,
  STOP,
  EVENT, BREAK,
  RERAISE, RAISE_NOTRACE,
  GETSTRINGCHAR,
  FIRST_UNIMPLEMENTED_OP
};

const char *const kOpNames[] = {
    "ACC0", "ACC1", "ACC2", "ACC3", "ACC4", "ACC5", "ACC6", "ACC7", "ACC", "PUSH", "PUSHACC0", "PUSHACC1",
    "PUSHACC2", "PUSHACC3", "PUSHACC4", "PUSHACC5", "PUSHACC6", "PUSHACC7", "PUSHACC", "POP", "ASSIGN", "ENVACC1",
    "ENVACC2", "ENVACC3", "ENVACC4", "ENVACC", "PUSHENVACC1", "PUSHENVACC2", "PUSHENVACC3", "PUSHENVACC4",
    "PUSHENVACC", "PUSH_RETADDR", "APPLY", "APPLY1", "APPLY2", "APPLY3", "APPTERM", "APPTERM1", "APPTERM2",
    "APPTERM3", "RETURN", "RESTART", "GRAB", "CLOSURE", "CLOSUREREC", "OFFSETCLOSUREM3", "OFFSETCLOSURE0",
    "OFFSETCLOSURE3", "OFFSETCLOSURE", "PUSHOFFSETCLOSUREM3", "PUSHOFFSETCLOSURE0", "PUSHOFFSETCLOSURE3",
    "PUSHOFFSETCLOSURE", "GETGLOBAL", "PUSHGETGLOBAL", "GETGLOBALFIELD", "PUSHGETGLOBALFIELD", "SETGLOBAL", "ATOM0",
    "ATOM", "PUSHATOM0", "PUSHATOM", "MAKEBLOCK", "MAKEBLOCK1", "MAKEBLOCK2", "MAKEBLOCK3", "MAKEFLOATBLOCK",
    "GETFIELD0", "GETFIELD1", "GETFIELD2", "GETFIELD3", "GETFIELD", "GETFLOATFIELD", "SETFIELD0", "SETFIELD1",
    "SETFIELD2", "SETFIELD3", "SETFIELD", "SETFLOATFIELD", "VECTLENGTH", "GETVECTITEM", "SETVECTITEM",
    "GETBYTESCHAR", "SETBYTESCHAR", "BRANCH", "BRANCHIF", "BRANCHIFNOT", "SWITCH", "BOOLNOT", "PUSHTRAP", "POPTRAP",
    "RAISE", "CHECK_SIGNALS", "C_CALL1", "C_CALL2", "C_CALL3", "C_CALL4", "C_CALL5", "C_CALLN", "CONST0", "CONST1",
    "CONST2", "CONST3", "CONSTINT", "PUSHCONST0", "PUSHCONST1", "PUSHCONST2", "PUSHCONST3", "PUSHCONSTINT", "NEGINT",
    "ADDINT", "SUBINT", "MULINT", "DIVINT", "MODINT", "ANDINT", "ORINT", "XORINT", "LSLINT", "LSRINT", "ASRINT",
    "EQ", "NEQ", "LTINT", "LEINT", "GTINT", "GEINT", "OFFSETINT", "OFFSETREF", "ISINT", "GETMETHOD", "BEQ", "BNEQ",
    "BLTINT", "BLEINT", "BGTINT", "BGEINT", "ULTINT", "UGEINT", "BULTINT", "BUGEINT", "GETPUBMET", "GETDYNMET",
    "STOP", "EVENT", "BREAK", "RERAISE", "RAISE_NOTRACE", "GETSTRINGCHAR"};

// The status numbers a region returns instead of a code pointer (code pointers are 4-aligned and never this small).
constexpr int kStatusRaise = 1, kStatusStop = 2, kStatusNoEntry = 3, kStatusReraise = 5, kStatusRaiseNotrace = 6;

// caml_domain_state offsets (caml/domain_state.tbl: one 8-byte word each); ocamlrt.c checks them with static_assert.
constexpr int kYoungLimit = 0, kYoungPtr = 1, kStackThreshold = 19, kExternSp = 20, kTrapsp = 21;

// caml/mlvalues.h
constexpr int kMaxYoungWosize = 256;
constexpr int kClosureTag = 247, kInfixTag = 249, kDoubleTag = 253, kDoubleArrayTag = 254;
constexpr std::int64_t kClosinfo02 = 5;  // Make_closinfo(0, 2)

int operand_count(int op) {
  switch (op) {
    case PUSHACC: case ACC: case POP: case ASSIGN: case PUSHENVACC: case ENVACC: case PUSH_RETADDR: case APPLY:
    case APPTERM1: case APPTERM2: case APPTERM3: case RETURN: case GRAB: case PUSHGETGLOBAL: case GETGLOBAL:
    case SETGLOBAL: case PUSHATOM: case ATOM: case MAKEBLOCK1: case MAKEBLOCK2: case MAKEBLOCK3:
    case MAKEFLOATBLOCK: case GETFIELD: case GETFLOATFIELD: case SETFIELD: case SETFLOATFIELD: case BRANCH:
    case BRANCHIF: case BRANCHIFNOT: case PUSHTRAP: case C_CALL1: case C_CALL2: case C_CALL3: case C_CALL4:
    case C_CALL5: case CONSTINT: case PUSHCONSTINT: case OFFSETINT: case OFFSETREF: case OFFSETCLOSURE:
    case PUSHOFFSETCLOSURE:
      return 1;
    case APPTERM: case CLOSURE: case PUSHGETGLOBALFIELD: case GETGLOBALFIELD: case MAKEBLOCK: case C_CALLN:
    case BEQ: case BNEQ: case BLTINT: case BLEINT: case BGTINT: case BGEINT: case BULTINT: case BUGEINT:
    case GETPUBMET:
      return 2;
    default:
      return 0;
  }
}

struct Sections {
  std::vector<std::int32_t> code;
  std::vector<std::uint8_t> data;
  std::vector<std::string> prims;
  std::vector<std::string> dlls;
  std::vector<std::uint8_t> dbug;  // the debug events (ocamlc -g), empty without them
};

std::uint32_t be32(const std::uint8_t *p) {
  return (std::uint32_t(p[0]) << 24) | (std::uint32_t(p[1]) << 16) | (std::uint32_t(p[2]) << 8) | p[3];
}

// The trailer of a bytecode executable (bytecomp/bytesections.ml): the sections, then one (name, length) pair of 8
// bytes per section, then the section count and the 12-byte magic number.
Sections read_sections(const std::vector<std::uint8_t> &f) {
  const std::string magic = "Caml1999X031";  // 4.14's EXEC_MAGIC
  if (f.size() < 16 || std::memcmp(f.data() + f.size() - 12, magic.data(), 12) != 0) {
    std::string got = f.size() >= 12 ? std::string(reinterpret_cast<const char *>(f.data() + f.size() - 12), 12) : "";
    if (got.compare(0, 9, "Caml1999X") == 0)
      throw std::runtime_error("refused: bytecode of another OCaml version (" + got + "); this front end reads " +
                               magic + ", OCaml 4.14");
    throw std::runtime_error("not an OCaml bytecode executable (no " + magic + " trailer)");
  }
  std::size_t n = be32(f.data() + f.size() - 16);
  std::size_t table = f.size() - 16 - 8 * n;
  std::size_t pos = table;
  for (std::size_t i = 0; i < n; ++i) pos -= be32(f.data() + table + 8 * i + 4);
  Sections s;
  bool have_code = false, have_data = false;
  for (std::size_t i = 0; i < n; ++i) {
    std::string name(reinterpret_cast<const char *>(f.data() + table + 8 * i), 4);
    std::size_t len = be32(f.data() + table + 8 * i + 4);
    const std::uint8_t *p = f.data() + pos;
    if (name == "CODE") {
      if (len % 4) throw std::runtime_error("CODE section of " + std::to_string(len) + " bytes");
      s.code.resize(len / 4);
      for (std::size_t k = 0; k < len / 4; ++k)
        s.code[k] = std::int32_t(std::uint32_t(p[4 * k]) | (std::uint32_t(p[4 * k + 1]) << 8) |
                                 (std::uint32_t(p[4 * k + 2]) << 16) | (std::uint32_t(p[4 * k + 3]) << 24));
      have_code = true;
    } else if (name == "DATA") {
      s.data.assign(p, p + len);
      have_data = true;
    } else if (name == "DBUG") {
      s.dbug.assign(p, p + len);
    } else if (name == "PRIM" || name == "DLLS") {
      std::vector<std::string> &out = name == "PRIM" ? s.prims : s.dlls;
      std::string cur;
      for (std::size_t k = 0; k < len; ++k) {
        if (p[k] == 0) {
          out.push_back(cur);
          cur.clear();
        } else {
          cur += char(p[k]);
        }
      }
    }
    pos += len;
  }
  if (!have_code || !have_data) throw std::runtime_error("the executable has no CODE or DATA section");
  return s;
}

// The bytecode trailer appended to the native executable (as `ocamlc -custom` appends one to its runtime): only the
// DBUG section, so that the runtime's backtrace code (backtrace_byt.c read_main_debug_info, which opens the running
// executable) finds the debug events of `ocamlc -g`, or finds none, as ocamlrun does for a program without -g.
std::vector<std::uint8_t> exec_trailer(const Sections &s) {
  std::vector<std::uint8_t> t(s.dbug);
  auto put32 = [&](std::uint32_t v) {
    for (int sh = 24; sh >= 0; sh -= 8) t.push_back(std::uint8_t(v >> sh));
  };
  std::uint32_t n = s.dbug.empty() ? 0 : 1;
  if (n) {
    for (char c : std::string("DBUG")) t.push_back(std::uint8_t(c));
    put32(std::uint32_t(s.dbug.size()));
  }
  put32(n);
  for (char c : std::string("Caml1999X031")) t.push_back(std::uint8_t(c));
  return t;
}

struct Insn {
  int pc;   // word offset of the opcode
  int op;
  int len;  // words, the opcode included
};

class Lowerer {
 public:
  explicit Lowerer(const Sections &s) : s_(s), code_(s.code) {}

  void decode() {
    int n = int(code_.size());
    insn_at_.assign(n, -1);
    for (int pc = 0; pc < n;) {
      int op = code_[pc];
      if (op < 0 || op >= FIRST_UNIMPLEMENTED_OP)
        throw std::runtime_error("bad opcode " + std::to_string(op) + " at " + std::to_string(pc));
      int len = 1 + operand_count(op);
      if (op == SWITCH) {
        std::uint32_t sizes = std::uint32_t(arg(pc, 1));
        len = 2 + int(sizes & 0xFFFF) + int(sizes >> 16);
      } else if (op == CLOSUREREC) {
        len = 3 + arg(pc, 1);
      }
      insn_at_[pc] = int(insns_.size());
      insns_.push_back({pc, op, len});
      pc += len;
    }
    // Entry points and region starts.
    entries_.insert(0);
    starts_.insert(0);
    for (const Insn &i : insns_) {
      int pc = i.pc;
      switch (i.op) {
        case CLOSURE: {
          int t = pc + 2 + arg(pc, 2);
          add_function(t);
          break;
        }
        case CLOSUREREC: {
          int nf = arg(pc, 1);
          for (int k = 0; k < nf; ++k) add_function(pc + 3 + arg(pc, 3 + k));
          break;
        }
        case PUSH_RETADDR: case PUSHTRAP:
          entries_.insert(pc + 1 + arg(pc, 1));
          break;
        case APPLY1: case APPLY2: case APPLY3: case CHECK_SIGNALS:
          entries_.insert(pc + 1);
          break;
        case POPTRAP:
          entries_.insert(pc);
          break;
        default:
          break;
      }
    }
    for (int e : entries_) check_target(e, "entry");
    std::vector<int> st(starts_.begin(), starts_.end());
    region_of_.assign(n, 0);
    for (std::size_t r = 0; r < st.size(); ++r) {
      int end = r + 1 < st.size() ? st[r + 1] : n;
      for (int pc = st[r]; pc < end; ++pc) region_of_[pc] = int(r);
      regions_.push_back({st[r], end});
    }
    // A branch out of its region leaves through the dispatcher: its target becomes an entry.
    for (const Insn &i : insns_) {
      for (int t : branch_targets(i)) {
        check_target(t, "branch target");
        if (region_of_[t] != region_of_[i.pc]) entries_.insert(t);
      }
      bool falls = !ends_flow(i.op);
      int next = i.pc + i.len;
      if (falls && next < n && region_of_[next] != region_of_[i.pc]) entries_.insert(next);
    }
  }

  // The IR, as modules of about `part_bytes` bytes each (one when part_bytes is 0): the regions do not call each
  // other, so the modules are independent and can be emitted and assembled separately.
  std::vector<std::string> ir(const std::string &source, std::size_t part_bytes) {
    std::vector<std::string> parts;
    std::string cur;
    for (std::size_t r = 0; r < regions_.size(); ++r) {
      if (cur.empty()) cur = header(source, parts.size());
      cur += region(int(r));
      if (part_bytes && cur.size() >= part_bytes) {
        parts.push_back(std::move(cur));
        cur.clear();
      }
    }
    if (!cur.empty() || parts.empty()) parts.push_back(cur.empty() ? header(source, parts.size()) : cur);
    return parts;
  }

  std::string header(const std::string &source, std::size_t part) const {
    std::ostringstream out;
    out << "(ir-module \"" << source;
    if (part) out << "#" << part;
    out << "\" (layout (short 2) (int 4) (long 8) (long_long 8) (pointer 8) (float 4) (double 8) (long_double 16)))\n";
    out << "(producer \"ocaml-4.14-bytecode\")\n";
    out << "(global \"Caml_state\" (ptr long) 8 8 (extern))\n";
    out << "(global \"caml_global_data\" long 8 8 (extern))\n";
    out << "(global \"caml_atom_table\" (ptr long) 8 8 (extern))\n";
    out << "(global \"caml_something_to_do\" int 4 4 (extern))\n";
    out << "(global \"ocb_code\" (array " << code_.size() << " int) " << code_.size() * 4 << " 8 (extern))\n";
    return out.str();
  }

  std::string data_c() const {
    std::ostringstream out;
    out << "/* Generated by tools/ocamlbc/ocaml_lower: the sections of the bytecode executable and the region table. */\n";
    out << "#include <stdint.h>\n#include <stddef.h>\n";
    out << "int32_t ocb_code[" << code_.size() << "] __attribute__((aligned(8))) = {";
    for (std::size_t i = 0; i < code_.size(); ++i) out << (i % 16 ? "" : "\n") << code_[i] << ",";
    out << "\n};\nconst size_t ocb_code_size = " << code_.size() * 4 << ";\n";
    out << "char ocb_data[" << s_.data.size() + 1 << "] = {";
    for (std::size_t i = 0; i < s_.data.size(); ++i) out << (i % 24 ? "" : "\n") << int(s_.data[i]) << ",";
    out << "0\n};\nconst size_t ocb_data_size = " << s_.data.size() << ";\n";
    // The primitive table that `ocamlc -custom` generates (prims.c): libcamlrun.a leaves it to the link.
    out << "typedef long (*ocb_prim)(void);\n";
    for (const std::string &p : s_.prims) out << "extern long " << p << "(void);\n";
    out << "ocb_prim caml_builtin_cprim[] = {";
    for (const std::string &p : s_.prims) out << "\n" << p << ",";
    out << "\n0};\nconst char *caml_names_of_builtin_cprim[] = {";
    for (const std::string &p : s_.prims) out << "\n\"" << p << "\",";
    out << "\n0};\n";
    out << "typedef long (*ocb_fn)(long *, long);\n";
    for (std::size_t r = 0; r < regions_.size(); ++r) out << "long ocf_" << r << "(long *, long);\n";
    out << "const int ocb_nregions = " << regions_.size() << ";\n";
    out << "const int32_t ocb_region_start[] = {";
    for (std::size_t r = 0; r < regions_.size(); ++r) out << (r % 16 ? "" : "\n") << regions_[r].first << ",";
    out << "\n};\nconst ocb_fn ocb_fns[] = {";
    for (std::size_t r = 0; r < regions_.size(); ++r) out << (r % 8 ? "" : "\n") << "ocf_" << r << ",";
    out << "\n};\n";
    return out.str();
  }

  std::size_t regions() const { return regions_.size(); }
  std::size_t instructions() const { return insns_.size(); }

 private:
  const Sections &s_;
  const std::vector<std::int32_t> &code_;
  std::vector<Insn> insns_;
  std::vector<int> insn_at_;
  std::set<int> entries_, starts_;
  std::vector<int> region_of_;
  std::vector<std::pair<int, int>> regions_;

  // Per region.
  std::ostringstream o_;
  int next_reg_ = 0;
  std::set<int> labels_;
  int region_start_ = 0, region_end_ = 0;

  int arg(int pc, int k) const {
    if (pc + k >= int(code_.size())) throw std::runtime_error("operand past the end of CODE at " + std::to_string(pc));
    return code_[pc + k];
  }

  void check_target(int t, const char *what) const {
    if (t < 0 || t >= int(code_.size()) || insn_at_[t] < 0)
      throw std::runtime_error(std::string(what) + " " + std::to_string(t) + " is not an instruction");
  }

  void add_function(int t) {
    check_target(t, "closure target");
    entries_.insert(t);
    int start = t;
    if (t > 0 && insn_at_[t - 1] >= 0 && code_[t - 1] == RESTART) {
      start = t - 1;
      entries_.insert(start);
    }
    starts_.insert(start);
  }

  static bool ends_flow(int op) {
    switch (op) {
      case APPLY: case APPTERM: case APPTERM1: case APPTERM2: case APPTERM3: case RETURN: case BRANCH: case SWITCH:
      case RAISE: case RERAISE: case RAISE_NOTRACE: case STOP: case APPLY1: case APPLY2: case APPLY3:
        return true;
      default:
        return false;
    }
  }

  std::vector<int> branch_targets(const Insn &i) const {
    int pc = i.pc;
    switch (i.op) {
      case BRANCH: case BRANCHIF: case BRANCHIFNOT:
        return {pc + 1 + arg(pc, 1)};
      case BEQ: case BNEQ: case BLTINT: case BLEINT: case BGTINT: case BGEINT: case BULTINT: case BUGEINT:
        return {pc + 2 + arg(pc, 2)};
      case SWITCH: {
        std::uint32_t sizes = std::uint32_t(arg(pc, 1));
        int count = int(sizes & 0xFFFF) + int(sizes >> 16);
        std::vector<int> t;
        for (int k = 0; k < count; ++k) t.push_back(pc + 2 + arg(pc, 2 + k));
        return t;
      }
      default:
        return {};
    }
  }

  // ---- IR text helpers --------------------------------------------------------------------------------------------
  // Registers of every region function: %0 st, %1 entry, then the machine state.
  static constexpr const char *SP = "%2";      // (ptr long)
  static constexpr const char *ACCU = "%3";    // long
  static constexpr const char *ENV = "%4";     // long
  static constexpr const char *EXTRA = "%5";   // long
  static constexpr const char *CODE = "%6";    // long: the address of ocb_code
  static constexpr const char *CS = "%7";      // (ptr long): Caml_state
  static constexpr const char *RET = "%9";     // long: what the exit block returns
  static constexpr const char *ENTRY = "%10";  // long: the word offset the entry switch dispatches on

  std::string reg() { return "%" + std::to_string(next_reg_++); }
  static std::string cl(std::int64_t v) { return "(const long " + std::to_string(v) + ")"; }
  static std::string val_int(std::int64_t v) { return cl(2 * v + 1); }
  void line(const std::string &s) { o_ << "  " << s << "\n"; }

  std::string let(const char *type, const std::string &rv) {
    std::string r = reg();
    line("(let " + r + " " + type + " " + rv + ")");
    return r;
  }
  void set(const char *r, const std::string &operand) { line("(set " + std::string(r) + " " + operand + ")"); }

  std::string sp_addr(int k) { return let("(ptr long)", "(index " + std::string(SP) + " " + cl(k) + " 8)"); }
  std::string sp_load(int k) { return let("long", "(load long " + sp_addr(k) + ")"); }
  void sp_store(int k, const std::string &v) { line("(store long " + sp_addr(k) + " " + v + ")"); }
  void sp_add(int k) {
    if (k != 0) set(SP, sp_addr(k));
  }
  void push(const std::string &v) {
    sp_add(-1);
    line("(store long " + std::string(SP) + " " + v + ")");
  }
  // The address of field i of the block v (a long).
  std::string field_addr(const std::string &v, std::int64_t i) {
    std::string p = let("(ptr long)", "(i2p (ptr long) " + v + ")");
    return let("(ptr long)", "(index " + p + " " + cl(i) + " 8)");
  }
  std::string field_load(const std::string &v, std::int64_t i) { return let("long", "(load long " + field_addr(v, i) + ")"); }
  void field_store(const std::string &v, std::int64_t i, const std::string &x) {
    line("(store long " + field_addr(v, i) + " " + x + ")");
  }
  std::string cs_addr(int word) { return let("(ptr long)", "(index " + std::string(CS) + " " + cl(word) + " 8)"); }
  std::string code_ptr(int pc) { return let("long", "(wadd long " + std::string(CODE) + " " + cl(4LL * pc) + ")"); }
  std::string long_val(const std::string &v) { return let("long", "(cshr long " + v + " " + cl(1) + ")"); }
  std::string val_long(const std::string &n) {
    std::string a = let("long", "(wadd long " + n + " " + n + ")");
    return let("long", "(wadd long " + a + " " + cl(1) + ")");
  }
  std::string bool_val(const std::string &b) { return val_long(let("long", "(iconv long " + b + ")")); }
  std::string label(int pc) { return "\"L" + std::to_string(pc) + "\""; }
  std::string tag_of(const std::string &v) {
    std::string a = let("long", "(wsub long " + v + " " + cl(8) + ")");
    std::string p = let("(ptr unsigned_char)", "(i2p (ptr unsigned_char) " + a + ")");
    std::string t = let("unsigned_char", "(load unsigned_char " + p + ")");
    return let("long", "(iconv long " + t + ")");
  }
  std::string wosize_of(const std::string &v) {
    std::string h = field_load(v, -1);
    return let("long", "(cshr unsigned_long " + h + " " + cl(10) + ")");
  }

  // Store the machine state into st and return `what` (a code pointer or a status): through the region's one exit
  // block, which stores the state.
  void leave(const std::string &what) {
    set(RET, what);
    line("(goto \"X\")");
  }
  // A transfer to a code pointer known only at run time (a call, a return): when it lands in this region, and the
  // dispatcher has nothing to do first (the stack check and pending actions of interp.c's check_stacks), it goes
  // through the region's entry switch without leaving.
  void transfer(const std::string &target) {
    std::string off = let("long", "(cshr long " + let("long", "(wsub long " + target + " " + std::string(CODE) + ")") + " " + cl(2) + ")");
    std::string rel = let("long", "(wsub long " + off + " " + cl(region_start_) + ")");
    std::string in = let("bool", "(lt.u unsigned_long " + rel + " " + cl(region_end_ - region_start_) + ")");
    line("(if " + in + " (then");
    std::string thr = let("long", "(load long " + cs_addr(kStackThreshold) + ")");
    std::string spi = let("long", "(p2i long " + std::string(SP) + ")");
    std::string room = let("bool", "(le.u unsigned_long " + thr + " " + spi + ")");
    line("(if " + room + " (then");
    std::string f = let("int", "(load.v int @\"caml_something_to_do\")");
    std::string quiet = let("bool", "(eq int " + f + " (const int 0))");
    line("(if " + quiet + " (then");
    set(ENTRY, off);
    line("(goto \"E\")");
    line("))))))");
    leave(target);
  }

  void leave_status(int status, int pc) {
    line("(store long " + let("(ptr long)", "(index %0 " + cl(4) + " 8)") + " " + code_ptr(pc) + ")");
    leave(cl(status));
  }
  void jump(int from_pc, int target) {
    if (region_of_[target] == region_of_[from_pc]) {
      labels_.insert(target);
      line("(goto " + label(target) + ")");
    } else {
      leave(code_ptr(target));
    }
  }

  // The interpreter's Setup_for_gc / Restore_after_gc around a call that can run the GC.
  void gc_save(int pc) {
    sp_add(-3);
    sp_store(0, ACCU);
    sp_store(1, ENV);
    sp_store(2, code_ptr(pc));
    line("(store long " + cs_addr(kExternSp) + " " + let("long", "(p2i long " + std::string(SP) + ")") + ")");
  }
  void gc_restore() {
    std::string e = let("long", "(load long " + cs_addr(kExternSp) + ")");
    set(SP, let("(ptr long)", "(i2p (ptr long) " + e + ")"));
    set(ACCU, sp_load(0));
    set(ENV, sp_load(1));
    sp_add(3);
  }

  // Alloc_small: a block of wosize (<= Max_young_wosize) words in the minor heap. Its fields are not initialized.
  std::string alloc_small(std::int64_t wosize, int tag, int pc) {
    std::string yp_addr = cs_addr(kYoungPtr);
    std::string yp = let("long", "(load long " + yp_addr + ")");
    std::string nyp = let("long", "(wsub long " + yp + " " + cl(8 * (wosize + 1)) + ")");
    line("(store long " + yp_addr + " " + nyp + ")");
    std::string lim = let("long", "(load long " + cs_addr(kYoungLimit) + ")");
    std::string low = let("bool", "(lt.u unsigned_long " + nyp + " " + lim + ")");
    line("(if " + low + " (then");
    gc_save(pc);
    line("(eval (call void &\"ocrt_alloc_small_slow\" " + cl(wosize) + "))");
    gc_restore();
    line("))");
    std::string hp = let("long", "(load long " + cs_addr(kYoungPtr) + ")");
    std::string hpp = let("(ptr long)", "(i2p (ptr long) " + hp + ")");
    line("(store long " + hpp + " " + cl((wosize << 10) | tag) + ")");
    return let("long", "(wadd long " + hp + " " + cl(8) + ")");
  }


  // ---- primitives lowered inline (the same results and exceptions as their C definitions) ----------------------
  // The arguments are accu and sp[0 .. nargs-2]; the caller pops them afterwards, as for a C call.
  std::string arg_val(int k) { return k == 0 ? std::string(ACCU) : sp_load(k - 1); }

  // Raise from C as the C primitive would (Setup_for_c_call, then a function that does not return).
  void raise_from_c(int pc, const char *fn) {
    sp_add(-2);
    sp_store(0, ENV);
    sp_store(1, code_ptr(pc + 2));
    line("(store long " + cs_addr(kExternSp) + " " + let("long", "(p2i long " + std::string(SP) + ")") + ")");
    line("(eval (call void &\"" + std::string(fn) + "\"))");
    line("(unreachable)");
  }

  // caml_modify(addr, v) with the fast path of an immediate stored over an immediate (no barrier work to do).
  void modify(const std::string &addr, const std::string &v) {
    std::string old = let("long", "(load long " + addr + ")");
    std::string both = let("long", "(and long " + let("long", "(and long " + old + " " + v + ")") + " " + cl(1) + ")");
    std::string imm = let("bool", "(ne long " + both + " " + cl(0) + ")");
    line("(if " + imm + " (then (store long " + addr + " " + v + ")) (else (eval (call void &\"caml_modify\" " + addr +
         " " + v + "))))");
  }

  // The bounds check of caml_array_get_addr and friends: 0 <= idx < limit (unsigned compare).
  void bound_check(int pc, const std::string &idx, const std::string &limit) {
    std::string bad = let("bool", "(le.u unsigned_long " + limit + " " + idx + ")");
    line("(if " + bad + " (then");
    raise_from_c(pc, "caml_array_bound_error");
    line("))");
  }

  std::string string_length(const std::string &str) {
    std::string bosize = let("long", "(wmul long " + wosize_of(str) + " " + cl(8) + ")");
    std::string temp = let("long", "(wsub long " + bosize + " " + cl(1) + ")");
    std::string a = let("long", "(wadd long " + str + " " + temp + ")");
    std::string b = let("unsigned_char", "(load unsigned_char " + let("(ptr unsigned_char)", "(i2p (ptr unsigned_char) " + a + ")") + ")");
    return let("long", "(wsub long " + temp + " " + let("long", "(iconv long " + b + ")") + ")");
  }

  std::string double_val(const std::string &v) {
    return let("double", "(load double " + let("(ptr double)", "(i2p (ptr double) " + v + ")") + ")");
  }
  std::string box_double(const std::string &d, int pc) {
    std::string b = alloc_small(1, kDoubleTag, pc + 2);
    line("(store double " + let("(ptr double)", "(i2p (ptr double) " + b + ")") + " " + d + ")");
    return b;
  }

  bool inline_prim(int pc, const std::string &prim, int nargs) {
    if (nargs == 2 && (prim == "caml_array_get_addr" || prim == "caml_array_unsafe_get" || prim == "caml_array_get")) {
      bool generic = prim != "caml_array_get_addr";
      std::string arr = ACCU;
      std::string idx = long_val(arg_val(1));
      if (generic) {
        // A float array (Double_array_tag) boxes its element: the C primitive does that.
        std::string isf = let("bool", "(eq long " + tag_of(arr) + " " + cl(kDoubleArrayTag) + ")");
        line("(if " + isf + " (then");
        generic_c_call(pc, prim, nargs);
        line(") (else");
      }
      if (prim != "caml_array_unsafe_get") bound_check(pc, idx, wosize_of(arr));
      std::string p = let("(ptr long)", "(i2p (ptr long) " + arr + ")");
      set(ACCU, let("long", "(load long " + let("(ptr long)", "(index " + p + " " + idx + " 8)") + ")"));
      if (generic) line("))");
      return true;
    }
    if (nargs == 3 && (prim == "caml_array_set_addr" || prim == "caml_array_unsafe_set" || prim == "caml_array_set")) {
      bool generic = prim != "caml_array_set_addr";
      std::string arr = ACCU;
      if (generic) {
        std::string isf = let("bool", "(eq long " + tag_of(arr) + " " + cl(kDoubleArrayTag) + ")");
        line("(if " + isf + " (then");
        generic_c_call(pc, prim, nargs);
        line(") (else");
      }
      std::string idx = long_val(arg_val(1));
      std::string v = arg_val(2);
      if (prim != "caml_array_unsafe_set") bound_check(pc, idx, wosize_of(arr));
      std::string p = let("(ptr long)", "(i2p (ptr long) " + arr + ")");
      modify(let("(ptr long)", "(index " + p + " " + idx + " 8)"), v);
      set(ACCU, val_int(0));
      if (generic) line("))");
      return true;
    }
    if (nargs == 1 && (prim == "caml_ml_string_length" || prim == "caml_ml_bytes_length")) {
      set(ACCU, val_long(string_length(ACCU)));
      return true;
    }
    if (nargs == 2 && (prim == "caml_string_get" || prim == "caml_bytes_get")) {
      std::string idx = long_val(arg_val(1));
      bound_check(pc, idx, string_length(ACCU));
      std::string a = let("long", "(wadd long " + std::string(ACCU) + " " + idx + ")");
      std::string c = let("unsigned_char", "(load unsigned_char " + let("(ptr unsigned_char)", "(i2p (ptr unsigned_char) " + a + ")") + ")");
      set(ACCU, val_long(let("long", "(iconv long " + c + ")")));
      return true;
    }
    if (nargs == 3 && prim == "caml_bytes_set") {
      std::string idx = long_val(arg_val(1));
      std::string v = long_val(arg_val(2));
      bound_check(pc, idx, string_length(ACCU));
      std::string a = let("long", "(wadd long " + std::string(ACCU) + " " + idx + ")");
      line("(store unsigned_char " + let("(ptr unsigned_char)", "(i2p (ptr unsigned_char) " + a + ")") + " " +
           let("unsigned_char", "(iconv unsigned_char " + v + ")") + ")");
      set(ACCU, val_int(0));
      return true;
    }
    static const std::map<std::string, const char *> farith = {
        {"caml_add_float", "fadd"}, {"caml_sub_float", "fsub"}, {"caml_mul_float", "fmul"}, {"caml_div_float", "fdiv"}};
    if (nargs == 2 && farith.count(prim)) {
      std::string a = double_val(ACCU), b = double_val(arg_val(1));
      std::string r = let("double", std::string("(") + farith.at(prim) + " double " + a + " " + b + ")");
      set(ACCU, box_double(r, pc));
      return true;
    }
    if (nargs == 1 && prim == "caml_neg_float") {
      set(ACCU, box_double(let("double", "(fneg double " + double_val(ACCU) + ")"), pc));
      return true;
    }
    if (nargs == 1 && prim == "caml_float_of_int") {
      set(ACCU, box_double(let("double", "(i2f double " + long_val(ACCU) + ")"), pc));
      return true;
    }
    // caml_eq_float ...: IEEE comparisons (false on NaN except <>).
    if (nargs == 2 && (prim == "caml_eq_float" || prim == "caml_neq_float" || prim == "caml_lt_float" ||
                       prim == "caml_le_float" || prim == "caml_gt_float" || prim == "caml_ge_float")) {
      std::string a = double_val(ACCU), b = double_val(arg_val(1));
      std::string c;
      if (prim == "caml_eq_float") c = "(eq double " + a + " " + b + ")";
      else if (prim == "caml_neq_float") c = "(ne double " + a + " " + b + ")";
      else if (prim == "caml_lt_float") c = "(lt.f double " + a + " " + b + ")";
      else if (prim == "caml_le_float") c = "(le.f double " + a + " " + b + ")";
      else if (prim == "caml_gt_float") c = "(lt.f double " + b + " " + a + ")";
      else c = "(le.f double " + b + " " + a + ")";
      set(ACCU, bool_val(let("bool", c)));
      return true;
    }
    return false;
  }

  // Setup_for_c_call, the call, Restore_after_c_call.
  void c_call(int pc, const std::string &prim, int nargs) {
    if (nargs > 0 && inline_prim(pc, prim, nargs)) return;
    generic_c_call(pc, prim, nargs);
  }
  void generic_c_call(int pc, const std::string &prim, int nargs) {
    // Setup_for_c_call stores pc + 1 (pc being past the opcode): the word after the opcode.
    sp_add(-2);
    sp_store(0, ENV);
    sp_store(1, code_ptr(pc + 2));
    line("(store long " + cs_addr(kExternSp) + " " + let("long", "(p2i long " + std::string(SP) + ")") + ")");
    std::string args;
    if (nargs < 0) {
      args = " " + let("(ptr long)", "(index " + std::string(SP) + " " + cl(2) + " 8)") + " (const int " +
             std::to_string(-nargs) + ")";
    } else {
      args = std::string(" ") + ACCU;
      for (int k = 1; k < nargs; ++k) args += " " + sp_load(1 + k);
    }
    set(ACCU, let("long", "(call long &\"" + prim + "\"" + args + ")"));
    std::string e = let("long", "(load long " + cs_addr(kExternSp) + ")");
    set(SP, let("(ptr long)", "(i2p (ptr long) " + e + ")"));
    set(ENV, sp_load(0));
    sp_add(2);
  }

  std::string prim_name(int idx) const {
    if (idx < 0 || std::size_t(idx) >= s_.prims.size())
      throw std::runtime_error("primitive number " + std::to_string(idx) + " is not in PRIM");
    return s_.prims[idx];
  }

  // Binary integer op on accu and the popped top of stack.
  std::string pop_top() {
    std::string t = sp_load(0);
    sp_add(1);
    return t;
  }

  void cond_branch(const std::string &cond, int pc, int target) {
    line("(if " + cond + " (then");
    jump(pc, target);
    line("))");
  }

  void lower(const Insn &in) {
    int pc = in.pc;
    int op = in.op;
    switch (op) {
      case ACC0: case ACC1: case ACC2: case ACC3: case ACC4: case ACC5: case ACC6: case ACC7:
        set(ACCU, sp_load(op - ACC0));
        break;
      case PUSH: case PUSHACC0:
        push(ACCU);
        break;
      case PUSHACC1: case PUSHACC2: case PUSHACC3: case PUSHACC4: case PUSHACC5: case PUSHACC6: case PUSHACC7:
        push(ACCU);
        set(ACCU, sp_load(op - PUSHACC0));
        break;
      case PUSHACC:
        push(ACCU);
        set(ACCU, sp_load(arg(pc, 1)));
        break;
      case ACC:
        set(ACCU, sp_load(arg(pc, 1)));
        break;
      case POP:
        sp_add(arg(pc, 1));
        break;
      case ASSIGN:
        sp_store(arg(pc, 1), ACCU);
        set(ACCU, val_int(0));
        break;
      case ENVACC1: case ENVACC2: case ENVACC3: case ENVACC4:
        set(ACCU, field_load(ENV, op - ENVACC1 + 1));
        break;
      case PUSHENVACC1: case PUSHENVACC2: case PUSHENVACC3: case PUSHENVACC4:
        push(ACCU);
        set(ACCU, field_load(ENV, op - PUSHENVACC1 + 1));
        break;
      case PUSHENVACC:
        push(ACCU);
        set(ACCU, field_load(ENV, arg(pc, 1)));
        break;
      case ENVACC:
        set(ACCU, field_load(ENV, arg(pc, 1)));
        break;
      case PUSH_RETADDR: {
        int ret = pc + 1 + arg(pc, 1);
        sp_add(-3);
        sp_store(0, code_ptr(ret));
        sp_store(1, ENV);
        sp_store(2, val_long(EXTRA));
        break;
      }
      case APPLY: {
        set(EXTRA, cl(arg(pc, 1) - 1));
        set(ENV, ACCU);
        transfer(field_load(ACCU, 0));
        break;
      }
      case APPLY1: case APPLY2: case APPLY3: {
        int n = op - APPLY1 + 1;
        std::vector<std::string> a;
        for (int k = 0; k < n; ++k) a.push_back(sp_load(k));
        sp_add(-3);
        for (int k = 0; k < n; ++k) sp_store(k, a[k]);
        sp_store(n, code_ptr(pc + 1));
        sp_store(n + 1, ENV);
        sp_store(n + 2, val_long(EXTRA));
        set(EXTRA, cl(n - 1));
        set(ENV, ACCU);
        transfer(field_load(ACCU, 0));
        break;
      }
      case APPTERM: case APPTERM1: case APPTERM2: case APPTERM3: {
        int nargs = op == APPTERM ? arg(pc, 1) : op - APPTERM1 + 1;
        int slotsize = op == APPTERM ? arg(pc, 2) : arg(pc, 1);
        std::vector<std::string> a;
        for (int k = 0; k < nargs; ++k) a.push_back(sp_load(k));
        sp_add(slotsize - nargs);
        for (int k = 0; k < nargs; ++k) sp_store(k, a[k]);
        if (nargs != 1) set(EXTRA, let("long", "(wadd long " + std::string(EXTRA) + " " + cl(nargs - 1) + ")"));
        set(ENV, ACCU);
        transfer(field_load(ACCU, 0));
        break;
      }
      case RETURN: {
        sp_add(arg(pc, 1));
        std::string more = let("bool", "(lt.s long " + cl(0) + " " + EXTRA + ")");
        line("(if " + more + " (then");
        set(EXTRA, let("long", "(wsub long " + std::string(EXTRA) + " " + cl(1) + ")"));
        set(ENV, ACCU);
        transfer(field_load(ACCU, 0));
        line("))");
        std::string rpc = sp_load(0);
        set(ENV, sp_load(1));
        set(EXTRA, long_val(sp_load(2)));
        sp_add(3);
        transfer(rpc);
        break;
      }
      case RESTART: {
        leave_state_only();
        line("(eval (call void &\"ocrt_restart\" %0))");
        reload_state();
        break;
      }
      case GRAB: {
        int required = arg(pc, 1);
        std::string enough = let("bool", "(le.s long " + cl(required) + " " + EXTRA + ")");
        line("(if " + enough + " (then");
        set(EXTRA, let("long", "(wsub long " + std::string(EXTRA) + " " + cl(required) + ")"));
        line(") (else");
        leave_state_only();
        line("(return " + let("long", "(call long &\"ocrt_grab_partial\" %0 " + code_ptr(pc - 1) + ")") + ")");
        line("))");
        break;
      }
      case CLOSURE: {
        int nvars = arg(pc, 1);
        int target = pc + 2 + arg(pc, 2);
        if (nvars > 0) push(ACCU);
        if (nvars <= kMaxYoungWosize - 2) {
          std::string b = alloc_small(2 + nvars, kClosureTag, pc + 3);
          for (int i = 0; i < nvars; ++i) field_store(b, i + 2, sp_load(i));
          field_store(b, 0, code_ptr(target));
          field_store(b, 1, cl(kClosinfo02));
          set(ACCU, b);
        } else {
          set(ACCU, let("long", "(call long &\"ocrt_closure_shr\" " + std::string(SP) + " " + cl(nvars) + " " +
                                    code_ptr(target) + ")"));
        }
        sp_add(nvars);
        break;
      }
      case CLOSUREREC: {
        int nfuncs = arg(pc, 1);
        int nvars = arg(pc, 2);
        std::int64_t envofs = std::int64_t(nfuncs) * 3 - 1;
        std::int64_t blksize = envofs + nvars;
        if (nvars > 0) push(ACCU);
        std::string b;
        if (blksize <= kMaxYoungWosize) {
          b = alloc_small(blksize, kClosureTag, pc + 3 + nfuncs);
          for (int i = 0; i < nvars; ++i) field_store(b, envofs + i, sp_load(i));
        } else {
          b = let("long", "(call long &\"ocrt_closurerec_shr\" " + std::string(SP) + " " + cl(blksize) + " " +
                              cl(envofs) + " " + cl(nvars) + ")");
        }
        set(ACCU, b);
        sp_add(nvars);
        push(ACCU);
        field_store(ACCU, 0, code_ptr(pc + 3 + arg(pc, 3)));
        field_store(ACCU, 1, cl((envofs << 1) | 1));
        std::int64_t eo = envofs;
        for (int i = 1; i < nfuncs; ++i) {
          field_store(ACCU, 3 * i - 1, cl((std::int64_t(i) * 3 << 10) | kInfixTag));
          std::string infix = let("long", "(wadd long " + std::string(ACCU) + " " + cl(8LL * 3 * i) + ")");
          push(infix);
          field_store(ACCU, 3 * i, code_ptr(pc + 3 + arg(pc, 3 + i)));
          eo -= 3;
          field_store(ACCU, 3 * i + 1, cl((eo << 1) | 1));
        }
        break;
      }
      case PUSHOFFSETCLOSURE: case OFFSETCLOSURE:
        if (op == PUSHOFFSETCLOSURE) push(ACCU);
        set(ACCU, let("long", "(wadd long " + std::string(ENV) + " " + cl(8LL * arg(pc, 1)) + ")"));
        break;
      case PUSHOFFSETCLOSUREM3: case OFFSETCLOSUREM3:
        if (op == PUSHOFFSETCLOSUREM3) push(ACCU);
        set(ACCU, let("long", "(wsub long " + std::string(ENV) + " " + cl(24) + ")"));
        break;
      case PUSHOFFSETCLOSURE0: case OFFSETCLOSURE0:
        if (op == PUSHOFFSETCLOSURE0) push(ACCU);
        set(ACCU, ENV);
        break;
      case PUSHOFFSETCLOSURE3: case OFFSETCLOSURE3:
        if (op == PUSHOFFSETCLOSURE3) push(ACCU);
        set(ACCU, let("long", "(wadd long " + std::string(ENV) + " " + cl(24) + ")"));
        break;
      case PUSHGETGLOBAL: case GETGLOBAL: {
        if (op == PUSHGETGLOBAL) push(ACCU);
        std::string g = let("long", "(load long @\"caml_global_data\")");
        set(ACCU, field_load(g, arg(pc, 1)));
        break;
      }
      case PUSHGETGLOBALFIELD: case GETGLOBALFIELD: {
        if (op == PUSHGETGLOBALFIELD) push(ACCU);
        std::string g = let("long", "(load long @\"caml_global_data\")");
        set(ACCU, field_load(field_load(g, arg(pc, 1)), arg(pc, 2)));
        break;
      }
      case SETGLOBAL: {
        std::string g = let("long", "(load long @\"caml_global_data\")");
        line("(eval (call void &\"caml_modify\" " + field_addr(g, arg(pc, 1)) + " " + ACCU + "))");
        set(ACCU, val_int(0));
        break;
      }
      case PUSHATOM0: case ATOM0: case PUSHATOM: case ATOM: {
        if (op == PUSHATOM0 || op == PUSHATOM) push(ACCU);
        int tag = (op == ATOM || op == PUSHATOM) ? arg(pc, 1) : 0;
        std::string t = let("(ptr long)", "(load (ptr long) @\"caml_atom_table\")");
        std::string a = let("(ptr long)", "(index " + t + " " + cl(tag + 1) + " 8)");
        set(ACCU, let("long", "(p2i long " + a + ")"));
        break;
      }
      case MAKEBLOCK: case MAKEBLOCK1: case MAKEBLOCK2: case MAKEBLOCK3: {
        std::int64_t wosize = op == MAKEBLOCK ? arg(pc, 1) : op - MAKEBLOCK1 + 1;
        int tag = op == MAKEBLOCK ? arg(pc, 2) : arg(pc, 1);
        if (wosize <= kMaxYoungWosize) {
          std::string b = alloc_small(wosize, tag, pc + in.len);
          field_store(b, 0, ACCU);
          for (int i = 1; i < wosize; ++i) field_store(b, i, sp_load(i - 1));
          set(ACCU, b);
        } else {
          set(ACCU, let("long", "(call long &\"ocrt_makeblock_shr\" " + std::string(ACCU) + " " + SP + " " +
                                    cl(wosize) + " " + cl(tag) + ")"));
        }
        sp_add(int(wosize - 1));
        break;
      }
      case MAKEFLOATBLOCK: {
        std::int64_t size = arg(pc, 1);
        std::string b;
        if (size <= kMaxYoungWosize) {
          b = alloc_small(size, kDoubleArrayTag, pc + 2);
        } else {
          b = let("long", "(call long &\"caml_alloc_shr\" " + cl(size) + " " + cl(kDoubleArrayTag) + ")");
        }
        line("(store long " + field_addr(b, 0) + " " + field_load(ACCU, 0) + ")");
        for (int i = 1; i < size; ++i) line("(store long " + field_addr(b, i) + " " + field_load(sp_load(i - 1), 0) + ")");
        sp_add(int(size - 1));
        set(ACCU, b);
        break;
      }
      case GETFIELD0: case GETFIELD1: case GETFIELD2: case GETFIELD3:
        set(ACCU, field_load(ACCU, op - GETFIELD0));
        break;
      case GETFIELD:
        set(ACCU, field_load(ACCU, arg(pc, 1)));
        break;
      case GETFLOATFIELD: {
        std::string bits = field_load(ACCU, arg(pc, 1));
        std::string b = alloc_small(1, kDoubleTag, pc + 2);
        field_store(b, 0, bits);
        set(ACCU, b);
        break;
      }
      case SETFIELD0: case SETFIELD1: case SETFIELD2: case SETFIELD3: case SETFIELD: {
        int i = op == SETFIELD ? arg(pc, 1) : op - SETFIELD0;
        modify(field_addr(ACCU, i), pop_top());
        set(ACCU, val_int(0));
        break;
      }
      case SETFLOATFIELD: {
        std::string v = pop_top();
        field_store(ACCU, arg(pc, 1), field_load(v, 0));
        set(ACCU, val_int(0));
        break;
      }
      case VECTLENGTH:
        // Double_wosize is 1: a float array has as many words as elements.
        set(ACCU, val_long(wosize_of(ACCU)));
        break;
      case GETVECTITEM: {
        std::string i = long_val(pop_top());
        std::string p = let("(ptr long)", "(i2p (ptr long) " + std::string(ACCU) + ")");
        set(ACCU, let("long", "(load long " + let("(ptr long)", "(index " + p + " " + i + " 8)") + ")"));
        break;
      }
      case SETVECTITEM: {
        std::string i = long_val(sp_load(0));
        std::string v = sp_load(1);
        std::string p = let("(ptr long)", "(i2p (ptr long) " + std::string(ACCU) + ")");
        modify(let("(ptr long)", "(index " + p + " " + i + " 8)"), v);
        sp_add(2);
        set(ACCU, val_int(0));
        break;
      }
      case GETSTRINGCHAR: case GETBYTESCHAR: {
        std::string i = long_val(pop_top());
        std::string a = let("long", "(wadd long " + std::string(ACCU) + " " + i + ")");
        std::string c = let("unsigned_char", "(load unsigned_char " + let("(ptr unsigned_char)", "(i2p (ptr unsigned_char) " + a + ")") + ")");
        set(ACCU, val_long(let("long", "(iconv long " + c + ")")));
        break;
      }
      case SETBYTESCHAR: {
        std::string i = long_val(sp_load(0));
        std::string v = long_val(sp_load(1));
        std::string a = let("long", "(wadd long " + std::string(ACCU) + " " + i + ")");
        std::string c = let("unsigned_char", "(iconv unsigned_char " + v + ")");
        line("(store unsigned_char " + let("(ptr unsigned_char)", "(i2p (ptr unsigned_char) " + a + ")") + " " + c + ")");
        sp_add(2);
        set(ACCU, val_int(0));
        break;
      }
      case BRANCH:
        jump(pc, pc + 1 + arg(pc, 1));
        break;
      case BRANCHIF: case BRANCHIFNOT: {
        std::string c = let("bool", std::string(op == BRANCHIF ? "(ne" : "(eq") + " long " + ACCU + " " + val_int(0) + ")");
        cond_branch(c, pc, pc + 1 + arg(pc, 1));
        break;
      }
      case SWITCH: {
        std::uint32_t sizes = std::uint32_t(arg(pc, 1));
        int nconst = int(sizes & 0xFFFF), nblock = int(sizes >> 16);
        std::string isint = let("bool", "(ne long " + let("long", "(and long " + std::string(ACCU) + " " + cl(1) + ")") + " " + cl(0) + ")");
        line("(if " + isint + " (then");
        if (nconst > 0) {
          std::string idx = long_val(ACCU);
          line("(switch " + idx + " (body");
          for (int k = 0; k < nconst; ++k) {
            line("(case " + cl(k) + ")");
            jump(pc, pc + 2 + arg(pc, 2 + k));
          }
          line("(default) (unreachable)))");
        } else {
          line("(unreachable)");
        }
        line(") (else");
        if (nblock > 0) {
          std::string t = tag_of(ACCU);
          line("(switch " + t + " (body");
          for (int k = 0; k < nblock; ++k) {
            line("(case " + cl(k) + ")");
            jump(pc, pc + 2 + arg(pc, 2 + nconst + k));
          }
          line("(default) (unreachable)))");
        } else {
          line("(unreachable)");
        }
        line("))");
        line("(unreachable)");
        break;
      }
      case BOOLNOT:
        set(ACCU, let("long", "(wsub long " + cl(4) + " " + ACCU + ")"));
        break;
      case PUSHTRAP: {
        int handler = pc + 1 + arg(pc, 1);
        std::string tpa = cs_addr(kTrapsp);
        std::string tp = let("long", "(load long " + tpa + ")");
        sp_add(-4);
        sp_store(0, code_ptr(handler));
        std::string spi = let("long", "(p2i long " + std::string(SP) + ")");
        std::string diff = let("long", "(wsub long " + tp + " " + spi + ")");
        std::string words = let("long", "(cshr long " + diff + " " + cl(3) + ")");
        sp_store(1, val_long(words));
        sp_store(2, ENV);
        sp_store(3, val_long(EXTRA));
        line("(store long " + tpa + " " + spi + ")");
        break;
      }
      case POPTRAP: {
        signal_check_leave(pc);
        std::string link = long_val(sp_load(1));
        std::string tp = let("(ptr long)", "(index " + std::string(SP) + " " + link + " 8)");
        line("(store long " + cs_addr(kTrapsp) + " " + let("long", "(p2i long " + tp + ")") + ")");
        sp_add(4);
        break;
      }
      case RAISE: case RERAISE: case RAISE_NOTRACE:
        leave_status(op == RAISE ? kStatusRaise : op == RERAISE ? kStatusReraise : kStatusRaiseNotrace, pc);
        break;
      case CHECK_SIGNALS:
        signal_check_leave(pc + 1);
        break;
      case C_CALL1: case C_CALL2: case C_CALL3: case C_CALL4: case C_CALL5:
        c_call(pc, prim_name(arg(pc, 1)), op - C_CALL1 + 1);
        sp_add(op - C_CALL1);
        break;
      case C_CALLN: {
        int nargs = arg(pc, 1);
        push(ACCU);
        // Setup_for_c_call stores pc + 1 with pc past the first operand: c_call stores the word after the opcode + 1.
        c_call(pc + 1, prim_name(arg(pc, 2)), -nargs);
        sp_add(nargs);
        break;
      }
      case CONST0: case CONST1: case CONST2: case CONST3:
        set(ACCU, val_int(op - CONST0));
        break;
      case CONSTINT:
        set(ACCU, val_int(arg(pc, 1)));
        break;
      case PUSHCONST0: case PUSHCONST1: case PUSHCONST2: case PUSHCONST3:
        push(ACCU);
        set(ACCU, val_int(op - PUSHCONST0));
        break;
      case PUSHCONSTINT:
        push(ACCU);
        set(ACCU, val_int(arg(pc, 1)));
        break;
      case NEGINT:
        set(ACCU, let("long", "(wsub long " + cl(2) + " " + ACCU + ")"));
        break;
      case ADDINT: {
        std::string t = pop_top();
        std::string a = let("long", "(wadd long " + std::string(ACCU) + " " + t + ")");
        set(ACCU, let("long", "(wsub long " + a + " " + cl(1) + ")"));
        break;
      }
      case SUBINT: {
        std::string t = pop_top();
        std::string a = let("long", "(wsub long " + std::string(ACCU) + " " + t + ")");
        set(ACCU, let("long", "(wadd long " + a + " " + cl(1) + ")"));
        break;
      }
      case MULINT: {
        std::string t = long_val(pop_top());
        set(ACCU, val_long(let("long", "(wmul long " + long_val(ACCU) + " " + t + ")")));
        break;
      }
      case DIVINT: case MODINT: {
        std::string d = long_val(pop_top());
        std::string z = let("bool", "(eq long " + d + " " + cl(0) + ")");
        line("(if " + z + " (then");
        sp_add(-2);
        sp_store(0, ENV);
        sp_store(1, code_ptr(pc + 2));
        line("(store long " + cs_addr(kExternSp) + " " + let("long", "(p2i long " + std::string(SP) + ")") + ")");
        line("(eval (call void &\"caml_raise_zero_divide\"))");
        line("(unreachable)))");
        std::string a = long_val(ACCU);
        // min_int / -1 cannot overflow: the operands are 63-bit.
        set(ACCU, val_long(let("long", std::string(op == DIVINT ? "(cdiv" : "(crem") + " long " + a + " " + d + ")")));
        break;
      }
      case ANDINT:
        set(ACCU, let("long", "(and long " + std::string(ACCU) + " " + pop_top() + ")"));
        break;
      case ORINT:
        set(ACCU, let("long", "(or long " + std::string(ACCU) + " " + pop_top() + ")"));
        break;
      case XORINT: {
        std::string x = let("long", "(xor long " + std::string(ACCU) + " " + pop_top() + ")");
        set(ACCU, let("long", "(or long " + x + " " + cl(1) + ")"));
        break;
      }
      case LSLINT: case LSRINT: case ASRINT: {
        // The count is masked as x86-64 does (a count outside 0..63 is unspecified in OCaml).
        std::string n = let("long", "(and long " + long_val(pop_top()) + " " + cl(63) + ")");
        if (op == LSLINT) {
          std::string a = let("long", "(wsub long " + std::string(ACCU) + " " + cl(1) + ")");
          std::string s = let("long", "(cshl long " + a + " " + n + ")");
          set(ACCU, let("long", "(wadd long " + s + " " + cl(1) + ")"));
        } else {
          std::string s = let("long", std::string("(cshr ") + (op == LSRINT ? "unsigned_long " : "long ") + ACCU + " " + n + ")");
          set(ACCU, let("long", "(or long " + s + " " + cl(1) + ")"));
        }
        break;
      }
      case EQ: case NEQ: case LTINT: case LEINT: case GTINT: case GEINT: case ULTINT: case UGEINT: {
        std::string t = pop_top();
        std::string c;
        switch (op) {
          case EQ: c = "(eq long " + std::string(ACCU) + " " + t + ")"; break;
          case NEQ: c = "(ne long " + std::string(ACCU) + " " + t + ")"; break;
          case LTINT: c = "(lt.s long " + std::string(ACCU) + " " + t + ")"; break;
          case LEINT: c = "(le.s long " + std::string(ACCU) + " " + t + ")"; break;
          case GTINT: c = "(lt.s long " + t + " " + ACCU + ")"; break;
          case GEINT: c = "(le.s long " + t + " " + ACCU + ")"; break;
          case ULTINT: c = "(lt.u unsigned_long " + std::string(ACCU) + " " + t + ")"; break;
          default: c = "(le.u unsigned_long " + t + " " + ACCU + ")"; break;
        }
        set(ACCU, bool_val(let("bool", c)));
        break;
      }
      case BEQ: case BNEQ: case BLTINT: case BLEINT: case BGTINT: case BGEINT: case BULTINT: case BUGEINT: {
        std::string n = cl(arg(pc, 1));
        std::string v = long_val(ACCU);
        std::string c;
        switch (op) {
          case BEQ: c = "(eq long " + n + " " + v + ")"; break;
          case BNEQ: c = "(ne long " + n + " " + v + ")"; break;
          case BLTINT: c = "(lt.s long " + n + " " + v + ")"; break;
          case BLEINT: c = "(le.s long " + n + " " + v + ")"; break;
          case BGTINT: c = "(lt.s long " + v + " " + n + ")"; break;
          case BGEINT: c = "(le.s long " + v + " " + n + ")"; break;
          case BULTINT: c = "(lt.u unsigned_long " + n + " " + v + ")"; break;
          default: c = "(le.u unsigned_long " + v + " " + n + ")"; break;
        }
        cond_branch(let("bool", c), pc, pc + 2 + arg(pc, 2));
        break;
      }
      case OFFSETINT:
        set(ACCU, let("long", "(wadd long " + std::string(ACCU) + " " + cl(2LL * arg(pc, 1)) + ")"));
        break;
      case OFFSETREF: {
        std::string a = field_addr(ACCU, 0);
        std::string v = let("long", "(load long " + a + ")");
        line("(store long " + a + " " + let("long", "(wadd long " + v + " " + cl(2LL * arg(pc, 1)) + ")") + ")");
        set(ACCU, val_int(0));
        break;
      }
      case ISINT:
        set(ACCU, val_long(let("long", "(and long " + std::string(ACCU) + " " + cl(1) + ")")));
        break;
      case GETMETHOD: {
        std::string obj = sp_load(0);
        std::string meths = field_load(obj, 0);
        std::string p = let("(ptr long)", "(i2p (ptr long) " + meths + ")");
        set(ACCU, let("long", "(load long " + let("(ptr long)", "(index " + p + " " + long_val(ACCU) + " 8)") + ")"));
        break;
      }
      case GETPUBMET:
        push(ACCU);
        set(ACCU, let("long", "(call long &\"ocrt_getdynmet\" " + std::string(ACCU) + " " + val_int(arg(pc, 1)) + ")"));
        break;
      case GETDYNMET:
        set(ACCU, let("long", "(call long &\"ocrt_getdynmet\" " + sp_load(0) + " " + ACCU + ")"));
        break;
      case STOP:
        leave(cl(kStatusStop));
        break;
      default:
        throw std::runtime_error(std::string("refused: opcode ") + kOpNames[op] + " at " + std::to_string(pc) +
                                 " (only the debugger emits it)");
    }
  }

  // caml_something_to_do: leave to the dispatcher at `resume`, which runs the pending actions first.
  void signal_check_leave(int resume) {
    std::string f = let("int", "(load.v int @\"caml_something_to_do\")");
    std::string c = let("bool", "(ne int " + f + " (const int 0))");
    line("(if " + c + " (then");
    leave(code_ptr(resume));
    line("))");
  }

  // Store the state for a runtime helper that reads and writes st (RESTART, GRAB), without returning.
  void leave_state_only() {
    line("(store long %0 " + let("long", "(p2i long " + std::string(SP) + ")") + ")");
    line("(store long " + let("(ptr long)", "(index %0 " + cl(1) + " 8)") + " " + ACCU + ")");
    line("(store long " + let("(ptr long)", "(index %0 " + cl(2) + " 8)") + " " + ENV + ")");
    line("(store long " + let("(ptr long)", "(index %0 " + cl(3) + " 8)") + " " + EXTRA + ")");
  }
  void reload_state() {
    std::string s = let("long", "(load long %0)");
    set(SP, let("(ptr long)", "(i2p (ptr long) " + s + ")"));
    set(ACCU, let("long", "(load long " + let("(ptr long)", "(index %0 " + cl(1) + " 8)") + ")"));
    set(ENV, let("long", "(load long " + let("(ptr long)", "(index %0 " + cl(2) + " 8)") + ")"));
    set(EXTRA, let("long", "(load long " + let("(ptr long)", "(index %0 " + cl(3) + " 8)") + ")"));
  }

  std::string region(int r) {
    o_.str("");
    o_.clear();
    labels_.clear();
    next_reg_ = 11;
    auto [start, end] = regions_[r];
    region_start_ = start;
    region_end_ = end;
    // Body first (it records the labels that are jumped to), then the head with the entry switch.
    std::vector<std::pair<int, std::string>> parts;
    for (int pc = start; pc < end;) {
      const Insn &in = insns_[insn_at_[pc]];
      if (entries_.count(pc)) labels_.insert(pc);
      o_.str("");
      o_.clear();
      lower(in);
      pc += in.len;
      if (pc >= end && !ends_flow(in.op)) leave(code_ptr(pc));
      parts.push_back({in.pc, o_.str()});
    }
    std::string body;
    for (auto &[ipc, text] : parts) {
      if (labels_.count(ipc)) body += "  (label " + label(ipc) + ")\n";
      body += text;
    }
    o_.str("");
    o_.clear();
    line("(label \"X\")");
    line("(store long %0 " + let("long", "(p2i long " + std::string(SP) + ")") + ")");
    line("(store long " + let("(ptr long)", "(index %0 " + cl(1) + " 8)") + " " + ACCU + ")");
    line("(store long " + let("(ptr long)", "(index %0 " + cl(2) + " 8)") + " " + ENV + ")");
    line("(store long " + let("(ptr long)", "(index %0 " + cl(3) + " 8)") + " " + EXTRA + ")");
    line("(return " + std::string(RET) + ")");
    body += o_.str();
    o_.str("");
    o_.clear();
    std::string a1 = let("(ptr long)", "(index %0 " + cl(1) + " 8)");
    std::string a2 = let("(ptr long)", "(index %0 " + cl(2) + " 8)");
    std::string a3 = let("(ptr long)", "(index %0 " + cl(3) + " 8)");
    std::string head = o_.str();
    std::ostringstream f;
    f << "(function \"ocf_" << r << "\" (ret long) (params (param %0 \"st\" (ptr long)) (param %1 \"entry\" long))\n";
    f << head;
    f << "  (let %8 long (load long %0))\n";
    f << "  (let %2 (ptr long) (i2p (ptr long) %8))\n";
    f << "  (let %3 long (load long " << a1 << "))\n";
    f << "  (let %4 long (load long " << a2 << "))\n";
    f << "  (let %5 long (load long " << a3 << "))\n";
    f << "  (let %6 long (p2i long @\"ocb_code\"))\n";
    f << "  (let %7 (ptr long) (load (ptr long) @\"Caml_state\"))\n";
    f << "  (let %9 long (const long 0))\n";
    f << "  (let %10 long %1)\n";
    f << "  (label \"E\")\n";
    f << "  (switch %10 (body\n";
    for (int e : entries_) {
      if (e < start || e >= end) continue;
      f << "    (case " << cl(e) << ") (goto " << label(e) << ")\n";
    }
    f << "    (default) (return " << cl(kStatusNoEntry) << ")))\n";
    f << body;
    f << ")\n";
    return f.str();
  }
};

}  // namespace

int main(int argc, char **argv) {
  std::string input, data_out, parts_dir, trailer_out, name;
  bool stats = false;
  auto usage = [&]() {
    std::fprintf(stderr,
                 "usage: %s prog.byte --data prog_data.c [--parts DIR] [--trailer FILE] [--name NAME] [--stats] [> prog.ir]\n"
                 "  --parts DIR     write the IR as DIR/part-N.ir, modules of about 512 KB, instead of stdout\n"
                 "  --trailer FILE  the bytecode trailer (debug events) to append to the linked executable\n"
                 "  --name NAME     the module name in the IR header (default: the input path)\n",
                 argv[0]);
    return 2;
  };
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "--data" && i + 1 < argc) {
      data_out = argv[++i];
    } else if (a == "--name" && i + 1 < argc) {
      name = argv[++i];
    } else if (a == "--trailer" && i + 1 < argc) {
      trailer_out = argv[++i];
    } else if (a == "--parts" && i + 1 < argc) {
      parts_dir = argv[++i];
    } else if (a == "--stats") {
      stats = true;
    } else if (input.empty() && !a.empty() && a[0] != '-') {
      input = a;
    } else {
      return usage();
    }
  }
  if (input.empty() || data_out.empty()) return usage();
  std::ifstream in(input, std::ios::binary);
  if (!in) {
    std::fprintf(stderr, "%s: cannot open\n", input.c_str());
    return 1;
  }
  std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  try {
    Sections s = read_sections(bytes);
    if (!s.dlls.empty()) {
      std::string names;
      for (const std::string &d : s.dlls) names += " " + d;
      throw std::runtime_error("refused: the program needs shared stub libraries (DLLS:" + names +
                               "); only the standard library's primitives are linked");
    }
    Lowerer l(s);
    l.decode();
    std::vector<std::string> parts = l.ir(name.empty() ? input : name, parts_dir.empty() ? 0 : 512 * 1024);
    std::ofstream d(data_out, std::ios::binary);
    if (!d) throw std::runtime_error(data_out + ": cannot write");
    d << l.data_c();
    if (!trailer_out.empty()) {
      std::vector<std::uint8_t> t = exec_trailer(s);
      std::ofstream tf(trailer_out, std::ios::binary);
      if (!tf) throw std::runtime_error(trailer_out + ": cannot write");
      tf.write(reinterpret_cast<const char *>(t.data()), std::streamsize(t.size()));
    }
    if (parts_dir.empty()) {
      std::fwrite(parts[0].data(), 1, parts[0].size(), stdout);
    } else {
      for (std::size_t k = 0; k < parts.size(); ++k) {
        std::string name = parts_dir + "/part-" + std::to_string(k) + ".ir";
        std::ofstream p(name, std::ios::binary);
        if (!p) throw std::runtime_error(name + ": cannot write");
        p << parts[k];
      }
    }
    if (stats)
      std::fprintf(stderr, "ocaml_lower: %zu instructions, %zu regions, %zu primitives, %zu IR modules\n",
                   l.instructions(), l.regions(), s.prims.size(), parts.size());
  } catch (const std::exception &e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 3;
  }
  return 0;
}
