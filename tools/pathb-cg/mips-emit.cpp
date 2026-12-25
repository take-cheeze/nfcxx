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
  void two(const char *s, int a, int b) { op(s), r(a), comma(), r(b), nl(); }
  void three(const char *s, int d, int a, int b) { op(s), r(d), comma(), r(a), comma(), r(b), nl(); }
  void threei(const char *s, int d, int a, int64_t v) { op(s), r(d), comma(), r(a), comma(), n(v), nl(); }
  void move(int d, int s) {
    if (d != s) two(isfreg(d - 1) ? "mov.s" : "move", d, s);
  }
  void number(int d, int64_t v) { op("li"), r(d), comma(), n((int32_t)v), nl(); }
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
    if (m.sym >= 0) {
      t("\tlui\t$1, %hi("), symbol(m), t(")\n");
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

  // The numbers that the general registers are known to hold, within a block: one that is there is not made again (the allocator makes a
  // constant anew at each use, which on this machine is an instruction each time, as for a store).
  int64_t held[32];
  uint32_t holds = 0;
  void ins(const MIns &i, bool last) {
    if (i.op == MImm && !i.fp && i.d > 2 && i.d < T8) {   // (not the emitter's own registers)
      uint32_t b = 1u << (i.d - 1);
      if ((holds & b) && held[i.d - 1] == (int32_t)i.imm) return;
      emit(i, last);
      holds |= b, held[i.d - 1] = (int32_t)i.imm;
      return;
    }
    emit(i, last);
    if (i.op == MCall || i.op == MCopyBig || i.op == MXchg || i.op == MEh || i.op == MRet) holds = 0;
    for (int32_t d : {i.d, i.d2})
      if (d > 0 && d <= 32) holds &= ~(1u << (d - 1));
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
    for (size_t q = 0; q < ord.size(); q++) {
      int32_t k = ord[q];
      MBlk &b = f.blk[k];
      int32_t next = q + 1 < ord.size() ? ord[q + 1] : -1;
      if (reached[k]) {
        lab(k);
        t(":\n");
      }
      if (b.pad >= 0) mark("p", k), t(":\n");
      if (reached[k] || b.pad >= 0 || b.pred.size() != 1) holds = 0;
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
          epilogue(!last);
          t("\tjr\t$31\n");
          restore(!last);
          break;
        case Jhlt: t("\tbreak\n"); break;
      }
    }
    t("\t.set\tat\n");
    finish();
  }
};

}  // namespace

void mips_emit(const Module &m, MFn &f, std::string &out, int label, std::vector<std::string> &refs) { MipsEmit(m, f, out, refs, label).run(); }

}  // namespace cg
