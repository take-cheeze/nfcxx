// The text of a function for the PSP's Allegrex (what psp-as reads, in its "reorder" mode: it fills the delay slots, and no instruction
// here is one of its macros that need $at). $1 is this file's own, for addresses and numbers that an instruction has no room for and for
// what a jump compares; $24 and $25 hold what moves between two slots, and $f10 and $f11 a float on its way.
#include "emit.h"

namespace cg {

namespace {

constexpr int AT = 2, A2 = 7, ENV = 16, T8 = 25, T9 = 26, SP = 30, FPR = 31, RA = 32, F10 = FP0 + 11;   // (registers + 1)

struct MipsEmit : Emit {
  using Emit::Emit;
  void r(int g) {   // a register + 1, or 0: zero
    if (!g) return t("$0");
    g--;
    if (isfreg(g)) t("$f"), n(g - FP0);
    else o += '$', n(g);
  }
  void op(const char *s) {
    o += '\t';
    t(s);
    o += '\t';
  }
  static bool i16(int64_t v) { return v >= -32768 && v < 32768; }
  int32_t atsym = -1;        // $1 has the high half of this symbol's address and this offset, or of none
  int64_t atdisp = 0;
  void two(const char *s, int a, int b) { op(s), r(a), comma(), r(b), nl(); }
  void three(const char *s, int d, int a, int b) {
    if (d == AT) atsym = -1;
    op(s), r(d), comma(), r(a), comma(), r(b), nl();
  }
  void threei(const char *s, int d, int a, int64_t v) {
    if (d == AT) atsym = -1;
    op(s), r(d), comma(), r(a), comma(), n(v), nl();
  }
  void move(int d, int s) {
    if (d != s) two(isfreg(d - 1) ? "mov.s" : "move", d, s);
  }
  void number(int d, int64_t v) {
    if (d == AT) atsym = -1;
    op("li"), r(d), comma(), n((int32_t)v), nl();
  }
  void sum(int d, int a, int64_t v) {   // d = a + v
    v = (int32_t)v;
    if (!v) return move(d, a);
    if (i16(v)) return threei("addiu", d, a, v);
    number(AT, v);
    three("addu", d, a, AT);
  }

  // ---- memory

  int32_t whole = 0;         // the frame
  int base = SP;             // what it is relative to
  struct At { int base; int64_t disp; };
  At at(const Mem &a) const {
    if (a.out >= 0) return {SP, a.out + a.disp};
    if (a.slot >= 0) {
      const FrameObj &x = f.objs[a.slot];
      return {base, x.off + a.disp + (x.incoming ? whole : 0)};
    }
    return {a.base, a.disp};
  }
  static Mem place(int32_t code) {   // the slot of an operand -(n + 1)
    Mem a;
    a.on = true;
    a.slot = -code - 1;
    return a;
  }
  void symbol(const Mem &a) {
    o += m.syms[a.sym];
    int32_t v = (int32_t)a.disp;
    if (v > 0) o += '+';
    if (v) n(v);
  }
  // S g, MEM; $1 has what is out of the instruction's reach
  void access(const char *s, int g, const Mem &m) {
    if (m.sym >= 0) {   // (the high half is not made again for the next access of the same place)
      if (atsym != m.sym || atdisp != (int32_t)m.disp) t("\tlui\t$1, %hi("), symbol(m), t(")\n");
      atsym = m.sym, atdisp = (int32_t)m.disp;
      op(s), r(g), t(", %lo("), symbol(m), t(")($1)\n");
      return;
    }
    At a = at(m);
    if (!i16(a.disp)) {
      int64_t low = (int16_t)a.disp;
      number(AT, a.disp - low);
      three("addu", AT, AT, a.base);
      a = {AT, low};
    }
    op(s), r(g), comma(), n(a.disp), o += '(', r(a.base), t(")\n");
  }
  void load(int d, const Mem &m, int size = 4, bool sign = false) {
    if (isfreg(d - 1)) return access("lwc1", d, m);
    access(size >= 4 ? "lw" : size == 2 ? sign ? "lh" : "lhu" : sign ? "lb" : "lbu", d, m);
  }
  void store(int s, const Mem &m, int size = 4) {
    if (s && isfreg(s - 1)) return access("swc1", s, m);
    access(size >= 4 ? "sw" : size == 2 ? "sh" : "sb", s, m);
  }

  std::vector<std::pair<int, int32_t>> keep;   // the saved registers and their places
  bool shared = false;       // the return's instructions are written, at .Lxret and the function's number
  void keepall(bool st) {
    for (auto &x : keep) {
      Mem a;
      a.on = true, a.base = SP, a.disp = x.second;
      st ? store(x.first + 1, a) : load(x.first + 1, a);
    }
  }
  void epilogue(bool state) {
    if (!whole) return;
    if (cfi && state) t("\t.cfi_remember_state\n");
    if (f.dynamic) t("\tmove\t$sp, $30\n");
    if (cfi && f.dynamic) t("\t.cfi_def_cfa 29, "), n(whole), nl();
    keepall(false);
    sum(SP, SP, whole);
    if (cfi) t("\t.cfi_def_cfa_offset 0\n");
  }
  void restore(bool state) {
    if (cfi && state && whole) t("\t.cfi_restore_state\n");
  }

  // ---- comparisons

  void fcompare(const MIns &i) {
    static const char *const Name[] = {"c.eq.s", "c.olt.s", "c.ole.s", "c.un.s"};
    two(Name[i.alu & 3], i.a, i.b);
  }
  void set(const MIns &i) {   // d = the comparison: it is written after the last read of a and b
    int d = i.d, a = i.a, b = i.b;
    if (i.afp) {
      fcompare(i);
      t("\tcfc1\t"), r(d), t(", $31\n");
      threei("srl", d, d, 23);
      threei("andi", d, d, 1);
      if (i.inv) threei("xori", d, d, 1);
      return;
    }
    bool u = i.cc == CcB || i.cc == CcBE || i.cc == CcA || i.cc == CcAE;
    switch (i.cc) {
      case CcE: case CcNE:
        if (i.hasimm && i.imm) threei("xori", d, a, i.imm), a = d;
        else if (b) three("xor", d, a, b), a = d;
        return i.cc == CcE ? threei("sltiu", d, a, 1) : three("sltu", d, 0, a);
      case CcL: case CcB: case CcGE: case CcAE:
        if (i.hasimm) threei(u ? "sltiu" : "slti", d, a, i.imm);
        else three(u ? "sltu" : "slt", d, a, b);
        if (i.cc == CcGE || i.cc == CcAE) threei("xori", d, d, 1);
        return;
      case CcG: case CcA: case CcLE: case CcBE:
        three(u ? "sltu" : "slt", d, b, a);
        if (i.cc == CcLE || i.cc == CcBE) threei("xori", d, d, 1);
        return;
    }
    throw Error{"a condition"};
  }
  void jump(const MIns &c, uint8_t cc, int32_t to) {
    if (c.afp) {   // (the selection's condition is CcNE: the comparison holds)
      fcompare(c);
      op((cc == CcNE) != c.inv ? "bc1t" : "bc1f"), lab(to), nl();
      return;
    }
    int a = c.a, b = c.b;
    bool u = cc == CcB || cc == CcBE || cc == CcA || cc == CcAE;
    if (cc == CcE || cc == CcNE) {
      op(cc == CcE ? "beq" : "bne"), r(a), comma(), r(b), comma(), lab(to), nl();
      return;
    }
    if (c.hasimm) {
      if (cc != CcL && cc != CcGE && cc != CcB && cc != CcAE) throw Error{"a comparison with a number"};
      threei(u ? "sltiu" : "slti", AT, a, c.imm);
      op(cc == CcL || cc == CcB ? "bne" : "beq"), t("$1, $0, "), lab(to), nl();
      return;
    }
    if (!b && !u) {
      op(cc == CcL ? "bltz" : cc == CcGE ? "bgez" : cc == CcLE ? "blez" : "bgtz"), r(a), comma(), lab(to), nl();
      return;
    }
    bool swap = cc == CcG || cc == CcLE || cc == CcA || cc == CcBE;
    if (swap) std::swap(a, b);
    three(u ? "sltu" : "slt", AT, a, b);
    op(cc == CcL || cc == CcB || cc == CcG || cc == CcA ? "bne" : "beq"), t("$1, $0, "), lab(to), nl();
  }

  // The numbers and the addresses of symbols that the general registers are known to hold, within a block: one that is there is not made
  // again, and one that takes two instructions is a copy of a register that has it (the allocator makes a constant anew at each use, which on
  // this machine is an instruction or two each time, as for a store).
  int64_t held[32];
  int32_t heldsym[32];       // the symbol, or -1: a number
  uint32_t holds = 0;
  void forget() { holds = 0, atsym = -1; }
  void ins(const MIns &i, bool last) {
    const bool num = i.op == MImm && !i.fp, addr = i.op == MLea && i.mem.sym >= 0 && !i.mem.thread;
    if ((num || addr) && i.d > 2 && i.d < T8) {   // (not the emitter's own registers)
      const int32_t sym = addr ? i.mem.sym : -1;
      const int64_t v = addr ? (int32_t)i.mem.disp : (int32_t)i.imm;
      const uint32_t b = 1u << (i.d - 1);
      if ((holds & b) && heldsym[i.d - 1] == sym && held[i.d - 1] == v) return;
      int from = 0;
      if (addr || (!i16(v) && (v < 0 || v > 65535) && (v & 0xffff)))
        for (int g = 3; g < T8 && !from; g++)
          if ((holds & (1u << (g - 1))) && heldsym[g - 1] == sym && held[g - 1] == v) from = g;
      if (from) move(i.d, from);
      else emit(i, last);
      holds |= b, heldsym[i.d - 1] = sym, held[i.d - 1] = v;
      return;
    }
    emit(i, last);
    if (i.op == MCall || i.op == MCopyBig || i.op == MXchg || i.op == MEh || i.op == MRet) forget();
    for (int32_t d : {i.d, i.d2})
      if (d > 0 && d <= 32) holds &= ~(1u << (d - 1));
  }

  // What the assembler puts in a jump's delay slot is the instruction before the jump, when the jump does not read what that writes. A
  // jump that compares has its comparison there, which it reads: an earlier instruction of the block that neither side of the way down
  // depends on goes behind the comparison, for the slot. FROM: where the function's instructions begin in the text.
  struct Line {
    size_t at, len;
    uint64_t def = 0, use = 0;         // registers: the general ones, and those of the FPU from bit 32
    uint8_t xdef = 0, xuse = 0;        // 1: HI and LO, 2: the FPU's condition
    bool ins = false, jump = false, load = false, store = false;
    bool call = false, jal = false, stop = false, cond = false, frame = false, directive = false;
    bool pre = false, post = false;    // .set noreorder before it, .set reorder behind it
    bool wide = false;                 // a number that takes two instructions
    bool likely = false, gone = false; // a jump whose slot runs only when it is taken; a line that is left out
    std::string text;                  // what is written in the line's place, when it is not empty
    std::string after;                 // a label behind the line, when it is not empty   // stop: nothing runs behind it; frame: a load from the frame
    std::string_view label, to;        // the label that the line is, and the one that it jumps to
  };
  // The registers that a call reads and writes (those that it keeps count as read: a landing pad may read them), and those that are
  // alive at a return.
  static constexpr uint64_t Args = 0xff0ull | 0xffull << 44 | 1ull << 29, Kept = 0xff0000ull | 7ull << 28 | 0xfffull << 52,
                            Lost = 0x300fffeull | 1ull << 31 | 0xfffffull << 32, Result = 0xcull | 1ull << 32 | 1ull << 31;
  static bool is(std::string_view m, std::initializer_list<const char *> names) {
    for (const char *n : names)
      if (m == n) return true;
    return false;
  }
  Line read(const std::string &s, size_t at, size_t len) const {
    Line l;
    l.at = at, l.len = len;
    if (len >= 2 && s[at] != '\t' && s[at + len - 2] == ':') l.label = std::string_view(s.data() + at, len - 2);
    l.directive = len < 2 || (s[at] == '\t' && len > 1 && s[at + 1] == '.') || (s[at] != '\t' && l.label.empty() && s[at] == '.');
    if (len < 3 || s[at] != '\t' || s[at + 1] == '.') return l;   // a label, a directive
    size_t e = at + 1;
    while (e < at + len && s[e] != '\t' && s[e] != ' ' && s[e] != '\n') e++;
    std::string_view m(s.data() + at + 1, e - at - 1);
    if (m == "break") return l.stop = true, l;
    if (is(m, {"jal", "jalr"})) {   // (a call: what is around it stays)
      l.call = true, l.use = Args | Kept, l.def = Lost;
      l.jal = m == "jal";
      if (m == "jalr") l.use |= ~0ull;   // (its register is not looked for)
      return l;
    }
    uint64_t regs[4];
    int n = 0;
    for (size_t k = e; k + 1 < at + len && n < 4; k++) {
      if (s[k] != '$') continue;
      const bool fp = s[k + 1] == 'f';
      size_t q = k + 1 + fp;
      if (q >= at + len || s[q] < '0' || s[q] > '9') {
        if (s.compare(k, 3, "$sp") == 0) regs[n++] = 1ull << 29;
        else return l;   // (a name that this does not know)
        continue;
      }
      int v = 0;
      while (q < at + len && s[q] >= '0' && s[q] <= '9') v = v * 10 + (s[q++] - '0');
      if (v > 31) return l;
      regs[n++] = fp ? 1ull << (32 + v) : v ? 1ull << v : 0;
      k = q - 1;
    }
    auto all = [&](int from) {
      uint64_t u = 0;
      for (int k = from; k < n; k++) u |= regs[k];
      return u;
    };
    l.ins = true;
    if (m == "li") {
      const size_t c = s.find(',', e);
      const long v = c < at + len ? strtol(s.c_str() + c + 1, nullptr, 10) : 0;
      l.wide = v < -32768 || v > 65535;
    }
    if (is(m, {"j", "jr", "beq", "bne", "bltz", "bgez", "blez", "bgtz", "bc1t", "bc1f"})) {
      l.jump = true, l.use = all(0);
      if (m[1] == 'c') l.xuse = 2;
      l.cond = m[0] == 'b';
      l.stop = !l.cond;
      if (m == "jr") l.use = regs[0] == 1ull << 31 ? Result | Kept : ~0ull;   // (a return; or a table's jump, to anywhere)
      else {
        size_t q = at + len - 1;
        while (q > e && s[q - 1] != ' ' && s[q - 1] != '\t' && s[q - 1] != ',') q--;
        l.to = std::string_view(s.data() + q, at + len - 1 - q);
      }
    } else if (is(m, {"sw", "sh", "sb", "swc1"})) l.store = true, l.use = all(0);
    else if (is(m, {"lw", "lh", "lhu", "lb", "lbu", "lwc1"}))
      l.load = true, l.def = n ? regs[0] : 0, l.use = all(1), l.frame = n == 2 && (regs[1] == 1ull << 29 || regs[1] == 1ull << 30);
    else if (is(m, {"mult", "multu", "div", "divu"})) l.use = all(0), l.xdef = 1;
    else if (is(m, {"mfhi", "mflo"})) l.def = n ? regs[0] : 0, l.xuse = 1;
    else if (m == "mtc1") l.use = n ? regs[0] : 0, l.def = n > 1 ? regs[1] : 0;
    else if (m.size() > 2 && m[0] == 'c' && m[1] == '.') l.use = all(0), l.xdef = 2;
    else if (m == "cfc1") l.def = n ? regs[0] : 0, l.xuse = 2;
    else if (is(m, {"ins", "movn", "movz"})) l.def = n ? regs[0] : 0, l.use = all(0);   // (the rest of its register stays, or all of it)
    else if (is(m, {"li", "lui", "move", "addiu", "addu", "subu", "and", "or", "xor", "nor", "andi", "ori", "xori", "sll", "srl", "sra", "sllv", "srlv",
                    "srav", "slt", "sltu", "slti", "sltiu", "seb", "seh", "ext", "mfc1", "mov.s", "neg.s", "add.s", "sub.s", "mul.s", "div.s",
                    "cvt.s.w", "trunc.w.s"}))
      l.def = n ? regs[0] : 0, l.use = all(1);
    else l.ins = false;   // (one that this does not know: nothing moves past it)
    return l;
  }
  // Which registers are alive before each line: IN, of the size of the lines and one more. False for a function with a jump out of it, or
  // a line that read() does not know.
  static bool liveness(const std::vector<Line> &ls, std::vector<long> &to, std::vector<uint64_t> &in) {
    const size_t n = ls.size();
    std::vector<std::pair<std::string_view, size_t>> labels;
    for (size_t i = 0; i < n; i++) {
      if (!ls[i].label.empty()) labels.emplace_back(ls[i].label, i);
      else if (!ls[i].ins && !ls[i].call && !ls[i].stop && !ls[i].directive) return false;
    }
    std::sort(labels.begin(), labels.end());
    to.assign(n, -1);
    for (size_t i = 0; i < n; i++) {
      if (!ls[i].jump || ls[i].to.empty()) continue;
      auto it = std::lower_bound(labels.begin(), labels.end(), std::make_pair(ls[i].to, (size_t)0));
      if (it == labels.end() || it->first != ls[i].to) return false;
      to[i] = (long)it->second;
    }
    in.assign(n + 1, 0);
    for (bool again = true; again;) {
      again = false;
      for (size_t i = n; i-- > 0;) {
        const Line &l = ls[i];
        uint64_t v;
        if (l.post && i > 0 && ls[i - 1].pre) continue;   // (a slot: with its jump)
        if (l.pre && i + 1 < n && ls[i + 1].post) {       // a jump or a call with its slot, x: after both, line i + 2
          const Line &x = ls[i + 1];
          const uint64_t there = to[i] >= 0 ? in[(size_t)to[i]] : 0, next = l.stop ? 0 : in[i + 2];
          // (a jump that runs x only when it is taken; any other: x, then where it goes. More than is alive, never less)
          if (l.likely) v = l.use | next | x.use | (there & ~x.def);
          else v = l.use | x.use | (((there | next) & ~l.def) & ~x.def);
          if (in[i + 1] != v) in[i + 1] = v;
        } else {
          uint64_t out = l.stop ? 0 : in[i + 1];
          if (to[i] >= 0) out |= in[(size_t)to[i]];
          v = l.use | (out & ~l.def);
        }
        if (v != in[i]) in[i] = v, again = true;
      }
    }
    return true;
  }
  // An instruction that may be written into a slot here, between .set noreorder and .set reorder, where the assembler adds nothing: none
  // of the FPU's, whose moves and comparisons want an instruction behind them on this machine, and none of HI and LO.
  static bool plain(const Line &x) { return x.ins && !x.jump && !x.wide && !x.xdef && !x.xuse && !((x.def | x.use) >> 32); }
  static bool blocked(const Line &p, const Line &b) { return (p.def & b.use) || (p.xdef & b.xuse); }
  void slots(size_t from) {
    std::string s(o.data() + from, o.size() - from);
    std::vector<Line> ls;
    for (size_t at = 0, first = 0; at < s.size();) {   // (a .loc is a part of the instruction behind it: -g changes no code)
      size_t e = s.find('\n', at);
      e = e == s.npos ? s.size() : e + 1;
      if (s.compare(at, 6, "\t.loc ") == 0 && e < s.size()) {
        at = e;
        continue;
      }
      Line l = read(s, at, e - at);
      l.at = first, l.len = e - first;
      ls.push_back(l);
      at = first = e;
    }
    bool moved = false;
    // 1. A jump that compares has its comparison before it, which it reads: an earlier instruction of the block that nothing on the way
    // down depends on goes behind the comparison, where the assembler takes it for the slot.
    for (size_t i = 1; i < ls.size(); i++) {
      const Line &b = ls[i];
      if (!b.jump) continue;
      const Line &p = ls[i - 1];
      if (!p.ins || p.jump || !blocked(p, b)) continue;   // (the assembler has one, or nothing may move here)
      Line m = p;   // what is between the candidate and the jump
      for (size_t j = i - 1, steps = 0; j-- > 0 && steps < 12; steps++) {
        const Line &c = ls[j];
        if (!c.ins || c.jump) break;
        // (an instruction behind a jump is no candidate: it may be what that jump's slot gets)
        const bool free = !(j > 0 && ls[j - 1].jump) && !(c.def & (m.def | m.use | b.use)) && !(c.use & m.def) && !(c.xdef & (m.xdef | m.xuse | b.xuse)) &&
                          !(c.xuse & m.xdef) && !(c.store && (m.load || m.store)) && !(c.load && m.store) && (c.def || c.store);
        if (free) {
          const Line x = c;
          ls.erase(ls.begin() + (long)j);
          ls.insert(ls.begin() + (long)i - 1, x);
          moved = true;
          break;
        }
        m.def |= c.def, m.use |= c.use, m.xdef |= c.xdef, m.xuse |= c.xuse, m.load = m.load || c.load, m.store = m.store || c.store;
      }
    }
    // 2. "if c goto A; x; goto B; A:", which is what an edge with one move looks like: "if not c goto B", with x in the slot of a jump that
    // runs its slot only when it is taken (beql and the like).
    for (size_t i = 0; i + 3 < ls.size(); i++) {
      Line &b = ls[i], &x = ls[i + 1], &j = ls[i + 2], &a = ls[i + 3];
      if (!b.cond || b.pre || b.xuse || !plain(x) || x.pre || x.post || !j.jump || j.cond || j.to.empty() || j.pre || a.label.empty() || a.label != b.to) continue;
      // (the jump's own line: a .loc may be before it)
      const size_t line = s.rfind('\n', b.at + b.len - 2), from = line == s.npos || line < b.at ? b.at : line + 1;
      const size_t m0 = from + 1, m1 = s.find('\t', m0);
      if (m1 == s.npos || m1 >= b.at + b.len) continue;
      const std::string name = s.substr(m0, m1 - m0);
      const char *other = name == "beq" ? "bnel" : name == "bne" ? "beql" : name == "bltz" ? "bgezl" : name == "bgez" ? "bltzl" : name == "blez" ? "bgtzl" : name == "bgtz" ? "blezl" : nullptr;
      const size_t comma = s.rfind(',', b.at + b.len - 1);
      if (!other || comma == s.npos || comma < m1) continue;
      b.text = s.substr(b.at, from - b.at) + "\t" + other + s.substr(m1, comma - m1) + ", " + std::string(j.to) + "\n";
      b.to = j.to, b.likely = true;
      b.pre = x.post = true;
      j.gone = true;
      moved = true;
      i += 2;
    }
    ls.erase(std::remove_if(ls.begin(), ls.end(), [](const Line &l) { return l.gone; }), ls.end());
    // 3. The instruction before a jump, or the call of a name, that does not read what it writes is written behind it. The assembler
    // would do that for some, but not for one that a label is at, nor near a slot that is written here.
    const uint64_t ra = 1ull << 31;
    for (size_t i = 1; i < ls.size(); i++) {
      Line &b = ls[i], &p = ls[i - 1];
      // (a call reads its arguments in what it calls, behind the slot)
      if (!(b.jump || b.jal) || b.pre || b.xuse || !plain(p) || p.post || (b.jal ? ((p.def | p.use) & ra) != 0 : blocked(p, b))) continue;
      std::swap(b, p);
      ls[i - 1].pre = ls[i].post = true;
      moved = true;
    }
    // 4. A jump that compares and still has nothing takes the instruction behind it, which then runs on both ways: one that cannot fault
    // and whose result nothing reads where the jump goes.
    std::vector<long> to;
    std::vector<uint64_t> in;
    if (liveness(ls, to, in)) {
      // (whether the assembler has an instruction for the slot of the jump at i)
      auto filled = [&](size_t i) {
        const Line &b = ls[i];
        if (b.pre) return true;
        if (i == 0) return false;
        const Line &p = ls[i - 1];
        return p.ins && !p.jump && !p.post && !blocked(p, b) && !(i > 1 && (!ls[i - 2].label.empty() || ls[i - 2].post));
      };
      for (size_t i = 0; i + 1 < ls.size(); i++) {
        Line &b = ls[i], &x = ls[i + 1];
        if (!b.cond || b.xuse || to[i] < 0 || !plain(x) || x.pre || x.post || x.store || (x.load && !x.frame) || !x.def || filled(i)) continue;
        if (x.def & in[(size_t)to[i]]) continue;   // (the jump has read its operands when the slot runs: x may write one)
        b.pre = x.post = true;
        moved = true;
        i++;
      }
      // 5. What is left takes a copy of the first instruction where it goes, and goes behind that: a jump that compares as one that
      // runs its slot only when it is taken.
      auto unmarked = [&](size_t k) { return k < ls.size() && (ls[k].jump || ls[k].call) && !ls[k].pre; };
      for (size_t i = 0; i < ls.size(); i++) {
        Line &b = ls[i];
        if (!b.jump || b.xuse || to[i] < 0 || !b.text.empty() || filled(i)) continue;
        size_t k = (size_t)to[i] + 1;
        while (k < ls.size() && !ls[k].label.empty()) k++;
        if (k >= ls.size() || k == i) continue;
        Line &x = ls[k];
        // (a label behind x must not be at what the assembler moves into a slot, or at the jump that takes it)
        if (!plain(x) || x.pre || x.post || unmarked(k + 1) || (k + 1 < ls.size() && ls[k + 1].ins && !ls[k + 1].jump && unmarked(k + 2))) continue;
        const size_t line = s.rfind('\n', b.at + b.len - 2), own = line == s.npos || line < b.at ? b.at : line + 1;
        const size_t m1 = s.find('\t', own + 1), name = (size_t)(b.to.data() - s.data());
        if (m1 == s.npos || name <= m1 || name >= b.at + b.len) continue;
        if (x.after.empty()) x.after = ".Lxs" + std::to_string(label) + "_" + std::to_string(k);
        b.text = s.substr(b.at, m1 - b.at) + (b.cond ? "l" : "") + s.substr(m1, name - m1) + x.after + "\n" + s.substr(x.at, x.len);
        b.pre = b.post = true;
        moved = true;
      }
    }
    if (!moved) return;
    o.resize(from);
    for (const Line &l : ls) {
      if (l.pre) t("\t.set\tnoreorder\n");
      if (!l.text.empty()) o += l.text;
      else o.append(s.data() + l.at, l.len);
      if (l.post) t("\t.set\treorder\n");
      if (!l.after.empty()) o += l.after, t(":\n");
    }
  }
  void emit(const MIns &i, bool last) {
    if ((i.op == MMov || i.op == MImm || i.op == MLea || i.op == MLoad) && i.d < 0) {   // to a slot, without a register
      MIns x = i;
      x.d = T8;
      x.fp = false;
      emit(x, last);
      return store(T8, place(i.d));
    }
    switch (i.op) {
      case MMov: return i.a < 0 ? load(i.d, place(i.a)) : move(i.d, i.a);
      case MFmov: return i.fp ? two("mtc1", i.a, i.d) : two("mfc1", i.d, i.a);
      case MImm:
        if (!i.fp || !isfreg(i.d - 1)) return number(i.d, i.imm);
        if (!(uint32_t)i.imm) return two("mtc1", 0, i.d);
        number(AT, i.imm);
        return two("mtc1", AT, i.d);
      case MLea: {
        const Mem &a = i.mem;
        if (a.sym >= 0) {
          op("lui"), r(i.d), t(", %hi("), symbol(a), t(")\n");
          op("addiu"), r(i.d), comma(), r(i.d), t(", %lo("), symbol(a), t(")\n");
          return;
        }
        At x = at(a);
        return sum(i.d, x.base, x.disp);
      }
      case MLoad: return load(i.d, i.mem, i.size, i.sign);
      case MStore:
        if (!i.hasimm) return store(i.a, i.mem, i.size);
        if (!i.imm) return store(0, i.mem, i.size);
        number(T8, i.imm);
        return store(T8, i.mem, i.size);
      case MAdd:
        if (i.hasimm) return sum(i.d, i.a, i.imm);
        return three("addu", i.d, i.a, i.b);
      case MAlu:
        switch (i.alu) {
          case AluFadd: return three("add.s", i.d, i.a, i.b);
          case AluFsub: return three("sub.s", i.d, i.a, i.b);
          case AluFmul: return three("mul.s", i.d, i.a, i.b);
          case AluFdiv: return three("div.s", i.d, i.a, i.b);
          case AluSub: return three("subu", i.d, i.a, i.b);
          case AluImul:
            two("mult", i.a, i.b);
            return op("mflo"), r(i.d), nl();
          case AluAnd: case AluOr: case AluXor: {
            const char *s = i.alu == AluAnd ? "and" : i.alu == AluOr ? "or" : "xor";
            if (!i.hasimm) return three(s, i.d, i.a, i.b);
            if (i.imm >= 0 && i.imm < 65536) return threei(i.alu == AluAnd ? "andi" : i.alu == AluOr ? "ori" : "xori", i.d, i.a, i.imm);
            if (uint32_t z = ~(uint32_t)i.imm; i.alu == AluAnd && z && !((z + (z & -z)) & z)) {   // all but one run of bits
              move(i.d, i.a);
              op("ins"), r(i.d), t(", $0, "), n(__builtin_ctz(z)), comma(), n(__builtin_popcount(z));
              return nl();
            }
            number(AT, i.imm);   // (the selection's part for all targets: the multiple that a dynamic allocation is rounded to)
            return three(s, i.d, i.a, AT);
          }
        }
        break;
      case MBfx:
        if (!i.sign) {
          if (!i.imm && i.size <= 16) return threei("andi", i.d, i.a, (1 << i.size) - 1);
          if (i.imm + i.size == 32) return threei("srl", i.d, i.a, i.imm);
          op("ext"), r(i.d), comma(), r(i.a), comma(), n(i.imm), comma(), n(i.size);
          return nl();
        }
        if (!i.imm && (i.size == 8 || i.size == 16)) return two(i.size == 8 ? "seb" : "seh", i.d, i.a);
        if (i.imm + i.size == 32) return threei("sra", i.d, i.a, i.imm);
        threei("sll", i.d, i.a, 32 - i.imm - i.size);
        return threei("sra", i.d, i.d, 32 - i.size);
      case MShift:
        if (i.hasimm) return i.imm & 31 ? threei(i.alu == Shl ? "sll" : i.alu == Shr ? "srl" : "sra", i.d, i.a, i.imm & 31) : move(i.d, i.a);
        return three(i.alu == Shl ? "sllv" : i.alu == Shr ? "srlv" : "srav", i.d, i.a, i.b);
      case MUn:
        if (isfreg(i.d - 1)) return two("neg.s", i.d, i.a);
        return i.alu ? three("nor", i.d, i.a, 0) : three("subu", i.d, 0, i.a);
      case MExt:
        if (i.size >= 4) return move(i.d, i.a);
        if (i.sign) return two(i.size == 2 ? "seh" : "seb", i.d, i.a);
        return threei("andi", i.d, i.a, i.size == 2 ? 65535 : 255);
      case MDiv:   // (the instruction alone: the assembler's macro traps a division by zero)
        op(i.sign ? "div" : "divu"), t("$0, "), r(i.a), comma(), r(i.b), nl();
        return op(i.alu ? "mfhi" : "mflo"), r(i.d), nl();
      case MMulh:
        two(i.sign ? "mult" : "multu", i.a, i.b);
        return op("mfhi"), r(i.d), nl();
      case MSet: return set(i);
      case MCmov: return three(i.cc == CcE ? "movz" : "movn", i.d, i.b, i.mem.base);   // (d is a)
      case MCvt:
        if (isfreg(i.d - 1)) return two("mtc1", i.a, F10), two("cvt.s.w", i.d, F10);
        return two("trunc.w.s", F10, i.a), two("mfc1", i.d, F10);
      case MAlloca:
        if (i.hasimm) sum(SP, SP, -i.imm);
        else three("subu", SP, SP, i.a);
        return sum(i.d, SP, f.outsize);
      case MCall: {
        const MCallInfo &c = f.calls[i.call];
        if (c.sym >= 0 && !m.syms[c.sym].compare(0, 8, "__pathb_")) throw Error{"a helper of the driver's (" + m.syms[c.sym] + ")"};
        bool site = eh && callsite(c.eh, pad);
        if (c.sym >= 0) op("jal"), o += m.syms[c.sym], nl();
        else if (i.a < 0) load(T9, place(i.a)), t("\tjalr\t$25\n");
        else op("jalr"), r(i.a ? i.a : ENV), nl();
        if (site) mark("e", sites.back().e), t(":\n");
        for (auto &x : c.into) {
          Mem a;
          a.on = true;
          a.slot = x.slot;
          a.disp = x.disp;
          store(x.r + 1, a);
        }
        return;
      }
      case MXchg: {
        int32_t x = i.d, y = i.a;
        if (x < 0) std::swap(x, y);
        if (x < 0) {
          load(T8, place(x)), load(T9, place(y));
          return store(T8, place(y)), store(T9, place(x));
        }
        int tmp = isfreg(x - 1) ? F10 : T8;
        move(tmp, x);
        if (y > 0) return move(x, y), move(y, tmp);
        return load(x, place(y)), store(tmp, place(y));
      }
      case MRet: case MEh: return;
      case MCopyBig:   // from [$5] to [$4]
        number(A2, i.imm);
        return t("\tjal\tmemcpy\n");
      case MCmp: throw Error{"a comparison before the end of its block"};
    }
    throw Error{"an instruction without a text"};
  }

  // From sp upwards: the outgoing arguments, the values and the objects, the saved registers, the registers of variadic arguments (right
  // below those that came on the stack). sp is a multiple of 8; $30 is what it was when it moves.
  void layout() {
    bool link = false;
    for (const MBlk &b : f.blk)
      for (const MIns &i : b.ins) link = link || i.op == MCall || i.op == MCopyBig;
    int32_t to = (int32_t)((f.outsize + 7) & ~7u);
    f.outsize = (uint32_t)to;
    std::vector<int32_t> ord;
    for (size_t k = 0; k < f.objs.size(); k++)
      if (!f.objs[k].incoming) ord.push_back((int32_t)k);
    std::stable_sort(ord.begin(), ord.end(), [&](int32_t a, int32_t b) { return f.objs[a].size < f.objs[b].size; });
    int64_t sum = to;
    for (int32_t k : ord) sum += ((int64_t)f.objs[k].size + 7) & ~7ll;
    if (sum > 0x3fffffff) throw Error{"a frame of that size"};
    for (int32_t k : ord) {
      FrameObj &x = f.objs[k];
      int32_t al = x.align >= 8 ? 8 : x.align >= 4 ? 4 : (int32_t)std::max(x.align, 1u);
      to = (to + al - 1) & -al;
      x.off = to;
      to += (int32_t)x.size;
    }
    to = (to + 3) & ~3;
    if (link) keep.emplace_back(RA - 1, to), to += 4;
    if (f.dynamic) keep.emplace_back(FPR - 1, to), to += 4, base = FPR;
    for (int g = 0; g < 64; g++)
      if (f.used & f.mc->saved & bit(g)) keep.emplace_back(g, to), to += 4;
    to = (to + 7) & ~7;
    if (f.vaobj >= 0) to += 32;
    whole = to;
  }

  void run() {
    layout();
    begin(".balign 4\n");
    t("\t.set\tnoat\n");
    if (whole) {
      sum(SP, SP, -(int64_t)whole);
      if (cfi) t("\t.cfi_def_cfa_offset "), n(whole), nl();
    }
    keepall(true);
    if (cfi)
      for (auto &s : keep) t("\t.cfi_offset "), n(isfreg(s.first) ? s.first - FP0 + 32 : s.first), comma(), n(s.second - whole), nl();
    if (f.dynamic) {
      t("\tmove\t$30, $sp\n");
      if (cfi) t("\t.cfi_def_cfa_register 30\n");
    }
    if (f.vaobj >= 0) {
      Mem a;
      a.on = true;
      a.slot = f.vaobj;
      for (int k = f.vaint; k < 8; k++) a.disp = 4 * k, store(5 + k, a);
    }
    blocks();
    const size_t body = o.size();
    for (size_t q = 0; q < ord.size(); q++) {
      int32_t k = ord[q];
      MBlk &b = f.blk[k];
      int32_t next = q + 1 < ord.size() ? ord[q + 1] : -1;
      if (reached[k]) {
        lab(k);
        t(":\n");
      }
      if (b.pad >= 0) mark("p", k), t(":\n");
      if (reached[k] || b.pad >= 0 || b.pred.size() != 1) forget();
      pad = b.eh;
      bool last = next < 0;
      const MIns *c = nullptr;   // the comparison of the jump
      for (const MIns &x : b.ins) {
        if (x.op == MCmp) {
          c = &x;
          continue;
        }
        line(x.loc);
        ins(x, last);
      }
      line(b.loc);
      switch (b.jt) {
        case Jjmp:
          if (b.s1 != next) op("j"), lab(b.s1), nl();
          break;
        case Jnz: {
          uint8_t cc = b.cc;
          int32_t x = b.s1, y = b.s2;
          if (!c) throw Error{"a jump without a comparison"};
          if (x == next) std::swap(x, y), cc = invert(cc);
          jump(*c, cc, x);
          if (y != next) op("j"), lab(y), nl();
          break;
        }
        case Jtab: {
          int64_t many = (int64_t)b.tab.size();
          if (many > 32767) throw Error{"a jump table of that size"};
          threei("sltiu", AT, b.jreg, many);
          t("\tbeq\t$1, $0, "), lab(b.s1), nl();
          std::string l = ".Lxjt" + std::to_string(label) + "_" + std::to_string(tablelabel++);
          threei("sll", AT, b.jreg, 2);
          t("\tlui\t$24, %hi("), o += l, t(")\n\taddu\t$1, $1, $24\n\tlw\t$1, %lo("), o += l, t(")($1)\n\tjr\t$1\n");
          Text save;
          save.swap(o);
          t("\t.balign 4\n"), o += l, t(":\n");
          for (int32_t x : b.tab) t("\t.word "), lab(x), nl();
          jumptables.append(o.data(), o.size());
          o.swap(save);
          break;
        }
        case Jret:
          // (one copy of a return that restores registers: the others jump to it)
          if (shared) {
            t("\tj\t.Lxret"), n(label), nl();
            break;
          }
          if (keep.size() + (whole != 0) + f.dynamic > 2) shared = true, t(".Lxret"), n(label), t(":\n");
          epilogue(!last);
          t("\tjr\t$31\n");
          restore(!last);
          break;
        case Jhlt: t("\tbreak\n"); break;
      }
    }
    slots(body);
    t("\t.set\tat\n");
    finish();
  }
};

}  // namespace

void mips_emit(const Module &m, MFn &f, std::string &out, int label, std::vector<std::string> &refs) { MipsEmit(m, f, out, refs, label).run(); }

}  // namespace cg
