// The text of a function for C-SKY's CK803 (what GNU as and tools/csky-as read, which choose between the short and the long form of an
// instruction). r13 is this file's own.
#include "emit.h"

namespace cg {

namespace {

constexpr int R0 = 1, R1 = 2, FPR = 9, T = 14, SP = 15, LR = 16;   // (registers + 1)

struct CskyEmit : Emit {
  using Emit::Emit;
  void r(int g) {
    if (g == SP) return t("sp");
    o += 'r';
    n(g - 1);
  }
  void op(const char *s) {
    o += '\t';
    t(s);
    o += ' ';
  }
  void two(const char *s, int a, int b) { op(s), r(a), comma(), r(b), nl(); }
  void twoi(const char *s, int a, int64_t v) { op(s), r(a), comma(), n(v), nl(); }
  void three(const char *s, int d, int a, int b) { op(s), r(d), comma(), r(a), comma(), r(b), nl(); }
  void threei(const char *s, int d, int a, int64_t v) { op(s), r(d), comma(), r(a), comma(), n(v), nl(); }
  void move(int d, int s) {
    if (d != s) two("mov", d, s);
  }
  void number(int d, int64_t v) {
    uint32_t u = (uint32_t)v;
    if (u <= 0xffff) return twoi("movi", d, u);
    if (!(u & 0xffff)) return twoi("movih", d, u >> 16);
    if (~u <= 255 && d <= 8) return twoi("movi", d, ~u), two("not", d, d);
    twoi("lrw", d, u);   // (a literal: shared)
  }
  void sum(int d, int a, int64_t v) {   // d = a + v
    v = (int32_t)v;
    if (!v) return move(d, a);
    if (v > 0 && v <= 4096) return threei("addi", d, a, v);
    if (v < 0 && v >= -4096) return threei("subi", d, a, -v);
    number(T, v);
    three("addu", d, a, T);
  }

  // ---- memory

  int32_t whole = 0;         // the frame without the pushed registers
  int32_t entry = 0;         // from its base to what sp was at the entry
  int base = SP;             // what it is relative to
  int32_t moved = 0;         // what sp is lower at the moment
  struct At { int base; int64_t disp; };
  At at(const Mem &a) const {
    if (a.out >= 0) return {SP, a.out + a.disp + moved};
    if (a.slot >= 0) {
      const FrameObj &x = f.objs[a.slot];
      return {base, x.off + a.disp + (x.incoming ? entry : 0) + (base == SP ? moved : 0)};
    }
    return {a.base, a.disp};
  }
  static Mem place(int32_t code) {   // the slot of an operand -(n + 1)
    Mem a;
    a.on = true;
    a.slot = -code - 1;
    return a;
  }
  // The load or store KIND ("ld", "st") of SIZE bytes; r13 has an address that is out of reach.
  void access(const char *kind, int g, const Mem &m, int size, bool sign) {
    if (size > 4) size = 4;
    const char *z = size == 4 ? ".w" : size == 2 ? sign ? ".hs" : ".h" : sign ? ".bs" : ".b";
    o += '\t';
    t(kind);
    size_t mark = o.size();
    if (m.index) {
      o += 'r';
      t(z), o += ' ', r(g), t(", ("), r(m.base), comma(), r(m.index), t(" << "), n(m.scale == 8 ? 3 : m.scale / 2), t(")\n");
      return;
    }
    At a = at(m);
    if (a.disp >= 0 && a.disp % size == 0 && a.disp / size < 4096) {
      t(z), o += ' ', r(g), t(", ("), r(a.base), comma(), n(a.disp), t(")\n");
      return;
    }
    o.resize(mark - 1 - strlen(kind));
    number(T, a.disp);
    o += '\t';
    t(kind), o += 'r', t(z), o += ' ', r(g), t(", ("), r(a.base), t(", r13 << 0)\n");
  }
  void load(int d, const Mem &m, int size = 4, bool sign = false) { access("ld", d, m, size, sign); }
  void store(int s, const Mem &m, int size = 4) { access("st", s, m, size, false); }
  bool far(const Mem &m) const { return at(m).disp > 4095 * 4; }
  // Two registers for a moment.
  void borrow() {
    t("\tsubi sp, sp, 8\n\tst.w r0, (sp, 0)\n\tst.w r1, (sp, 4)\n");
    moved = 8;
  }
  void giveback() {
    t("\tld.w r0, (sp, 0)\n\tld.w r1, (sp, 4)\n\taddi sp, sp, 8\n");
    moved = 0;
  }

  int high = 0;              // r4 to this one are pushed (3: none)
  bool link = false;         // r15 is
  int32_t regs = -1;         // where all of r4 to r11 are kept for __builtin_setjmp and __builtin_unwind_init
  int pushed() const { return high - 3 + link; }
  void list() {
    if (high > 4) t("r4-r"), n(high);
    else if (high == 4) t("r4");
    if (link) t(high > 3 ? ", r15" : "r15");
    nl();
  }
  void epilogue() {
    if (f.dynamic) t("\tmov sp, r8\n");
    if (whole) sum(SP, SP, whole);
    if (!f.f->variadic || f.vaobj < 0) {
      if (!pushed()) t("\trts\n");
      else op("pop"), list();
      return;
    }
    // (pop returns: the arguments are above what it would take)
    int at = 0;
    for (int g = 4; g <= high; g++) op("ld.w"), r(g + 1), t(", (sp, "), n(at), t(")\n"), at += 4;
    if (link) t("\tld.w r15, (sp, "), n(at), t(")\n"), at += 4;
    sum(SP, SP, at + 16);
    t("\trts\n");
  }

  // ---- comparisons

  // Sets C; returns whether it is set when CC holds, else when it does not.
  bool compare(const MIns &i, uint8_t cc) {
    if (i.afp) {
      bool no = i.alu == FpEq || i.alu == FpOr;
      t("\tfmtvrl vr0, "), r(i.a), t("\n\tfmtvrl vr1, "), r(i.b), nl();
      t(i.alu == FpEq || i.alu == FpNe ? "\tfcmpnes" : i.alu == FpLt ? "\tfcmplts" : i.alu == FpGe ? "\tfcmphss" : "\tfcmpuos");
      t(" vr0, vr1\n");
      return no == (cc == CcE);
    }
    if (i.op == MCmp && i.size) {   // a bit
      twoi("btsti", i.a, i.size - 1);
      return cc == CcNE;
    }
    if (i.hasimm) {
      if (i.imm == 0 && (cc == CcL || cc == CcGE)) {
        t("\tbtsti "), r(i.a), t(", 31\n");
        return cc == CcL;
      }
      twoi(cc == CcE || cc == CcNE ? "cmpnei" : cc == CcL || cc == CcGE ? "cmplti" : "cmphsi", i.a, i.imm);
      return cc == CcNE || cc == CcL || cc == CcAE;
    }
    bool swap = cc == CcG || cc == CcLE || cc == CcA || cc == CcBE;
    int a = i.a, b = i.b;
    if (swap) std::swap(a, b);
    two(cc == CcE || cc == CcNE ? "cmpne" : cc == CcL || cc == CcGE || cc == CcG || cc == CcLE ? "cmplt" : "cmphs", a, b);
    return cc == CcNE || cc == CcL || cc == CcG || cc == CcAE || cc == CcBE;
  }
  void jump(const MIns &i, uint8_t cc, int32_t to) {
    const char *s = nullptr;
    if (i.hasimm && !i.size && !i.afp) {
      if (i.imm == 0) s = cc == CcE ? "jbez" : cc == CcNE ? "jbnez" : cc == CcL ? "jblz" : cc == CcGE ? "jbhsz" : nullptr;
      if (i.imm == 1) s = cc == CcL ? "jblsz" : cc == CcGE ? "jbhz" : nullptr;
    }
    if (s) return op(s), r(i.a), comma(), lab(to), nl();
    s = compare(i, cc) ? "jbt" : "jbf";
    op(s), lab(to), nl();
  }

  void special(const std::string &s, bool *was) {   // the driver's names for what only the function itself can do
    *was = true;
    if (s == "__pathb_retaddr") {
      Mem a;
      a.on = true, a.base = base, a.disp = whole + 4 * (pushed() - 1);
      return load(R0, a);
    }
    if (s == "__pathb_frameaddr") return sum(R0, base, entry);
    if (s == "__pathb_unwind_init") return keepall("st");
    if (s == "__pathb_blongjmp") return t("\tld.w r8, (r0, 0)\n\tld.w r13, (r0, 4)\n\tld.w sp, (r0, 8)\n\tjmp r13\n");
    if (s == "__pathb_bsetjmp") {   // gcc's buffer: the frame pointer, where to go on, sp
      std::string l = ".Lxsj" + std::to_string(label) + "_" + std::to_string(jumps++);
      keepall("st");
      t("\tst.w r8, (r0, 0)\n\tlrw r13, "), o += l, t("\n\tst.w r13, (r0, 4)\n\tst.w sp, (r0, 8)\n\tmovi r0, 0\n\tjbr "), o += l, t("e\n"), o += l, t(":\n");
      keepall("ld");
      t("\tmovi r0, 1\n"), o += l, t("e:\n");
      return;
    }
    *was = false;
  }
  int jumps = 0;
  void keepall(const char *kind) {   // (r8 is the frame's)
    Mem a;
    a.on = true, a.base = base, a.disp = regs;
    for (int g = 4; g <= 11; g++)
      if (g != 8) access(kind, g + 1, a, 4, false), a.disp += 4;
  }

  void ins(const MIns &i) {
    if ((i.op == MMov || i.op == MImm || i.op == MLea) && i.d < 0) {   // to a slot, without a register
      Mem d = place(i.d);
      MIns x = i;
      bool slow = far(d);
      if (slow) borrow();
      x.d = slow ? R0 : T;
      ins(x);
      store(x.d, d);
      if (slow) giveback();
      return;
    }
    switch (i.op) {
      case MMov: return i.a < 0 ? load(i.d, place(i.a)) : move(i.d, i.a);
      case MImm: return number(i.d, i.imm);
      case MLea: {
        const Mem &a = i.mem;
        if (a.sym >= 0) {
          op("lrw"), r(i.d), comma(), o += m.syms[a.sym];
          int32_t v = (int32_t)a.disp;
          if (v > 0) o += '+';
          if (v) n(v);
          return nl();
        }
        At x = at(a);
        return sum(i.d, x.base, x.disp);
      }
      case MLoad: return load(i.d, i.mem, i.size, i.sign);
      case MStore:
        if (!i.hasimm) return store(i.a, i.mem, i.size);
        if (far(i.mem)) {
          borrow();
          number(R0, i.imm), store(R0, i.mem, i.size);
          return giveback();
        }
        number(T, i.imm);
        return store(T, i.mem, i.size);
      case MAdd:
        if (i.hasimm) return sum(i.d, i.a, i.imm);
        return three(i.size == 2 ? "ixh" : i.size == 4 ? "ixw" : i.size == 8 ? "ixd" : "addu", i.d, i.a, i.b);
      case MAlu: {
        if (!i.hasimm) return three(i.alu == AluSub ? "subu" : i.alu == AluImul ? "mult" : i.alu == AluAnd ? "and" : i.alu == AluOr ? "or" : "xor", i.d, i.a, i.b);
        uint32_t u = (uint32_t)i.imm, v = i.alu == AluAnd ? ~u : u;
        if (i.alu != AluXor && v && !(v & (v - 1)) && (v > 0xfff || i.d == i.a)) return threei(i.alu == AluAnd ? "bclri" : "bseti", i.d, i.a, __builtin_ctz(v));
        if (i.alu == AluAnd && u > 4095) return threei("andni", i.d, i.a, v);
        return threei(i.alu == AluAnd ? "andi" : i.alu == AluOr ? "ori" : "xori", i.d, i.a, u);
      }
      case MBfx:
        op(i.sign ? "sext" : "zext"), r(i.d), comma(), r(i.a), comma(), n(i.imm + i.size - 1), comma(), n(i.imm);
        return nl();
      case MShift:
        if (i.hasimm) return i.imm ? threei(i.alu == Shl ? "lsli" : i.alu == Shr ? "lsri" : "asri", i.d, i.a, i.imm) : move(i.d, i.a);
        if (!i.size) threei("andi", T, i.b, 31);
        return three(i.alu == Shl ? "lsl" : i.alu == Shr ? "lsr" : "asr", i.d, i.a, i.size ? i.b : T);
      case MUn:
        if (i.alu) return two("not", i.d, i.a);
        if (i.d == i.a) return two("not", i.d, i.d), threei("addi", i.d, i.d, 1);
        return t("\tmovi "), r(i.d), t(", 0\n"), three("subu", i.d, i.d, i.a);
      case MExt:
        if (i.size >= 4) return move(i.d, i.a);
        return two(i.size == 2 ? i.sign ? "sexth" : "zexth" : i.sign ? "sextb" : "zextb", i.d, i.a);
      case MDiv: {
        const char *s = i.sign ? "divs" : "divu";
        if (!i.alu) return three(s, i.d, i.a, i.b);
        three(s, T, i.a, i.b);
        three("mult", T, T, i.b);
        return three("subu", i.d, i.a, T);
      }
      case MSet:
        if (i.hasimm && i.imm == 0 && i.cc == CcL) return threei("lsri", i.d, i.a, 31);
        if (i.hasimm && i.imm == 0 && i.cc == CcGE) return two("not", i.d, i.a), threei("lsri", i.d, i.d, 31);
        return op(compare(i, i.cc) ? "mvc" : "mvcv"), r(i.d), nl();
      case MFpw: {
        if (i.alu >= FpEq && i.alu <= FpOr) {
          MIns x = i;
          x.afp = true;
          return op(compare(x, CcNE) ? "mvc" : "mvcv"), r(i.d), nl();
        }
        static const char *const Name[] = {"fadds vr0, vr0, vr1", "fsubs vr0, vr0, vr1", "fmuls vr0, vr0, vr1", "fdivs vr0, vr0, vr1", "", "", "", "", "", "",
                                           "fstosi.rz vr0, vr0", "fstoui.rz vr0, vr0", "fsitos vr0, vr0", "fuitos vr0, vr0"};
        t("\tfmtvrl vr0, "), r(i.a), nl();
        if (i.b) t("\tfmtvrl vr1, "), r(i.b), nl();
        o += '\t', t(Name[i.alu]), t("\n\tfmfvrl "), r(i.d), t(", vr0\n");
        return;
      }
      case MAlloca:
        if (i.hasimm) sum(SP, SP, -i.imm);
        else three("subu", SP, SP, i.a);
        return sum(i.d, SP, f.outsize);
      case MCall: {
        const MCallInfo &c = f.calls[i.call];
        if (c.sym >= 0 && !m.syms[c.sym].compare(0, 8, "__pathb_")) {
          bool was;
          special(m.syms[c.sym], &was);
          if (was) return;
        }
        bool site = eh && callsite(c.eh, pad);
        if (c.sym >= 0) op("jbsr"), o += m.syms[c.sym], nl();
        else if (i.a < 0) load(T, place(i.a)), t("\tjsr r13\n");
        else op("jsr"), r(i.a ? i.a : 13), nl();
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
        if (x > 0 && y > 0) return move(T, x), move(x, y), move(y, T);
        if (x > 0 && !far(place(y))) return move(T, x), load(x, place(y)), store(T, place(y));
        borrow();
        if (x > 0) {
          int s = x == R0 ? R1 : R0;   // (what is borrowed may be X itself: its value is then in the memory that gives it back)
          load(s, place(y)), store(x, place(y));
          if (x <= R1) t("\tst.w "), r(s), t(", (sp, "), n(4 * (x - 1)), t(")\n");
          else move(x, s);
        } else {
          load(R0, place(x)), load(R1, place(y));
          store(R0, place(y)), store(R1, place(x));
        }
        return giveback();
      }
      case MRet: case MEh: return;
      case MCopyBig:   // from [r1] to [r0]
        number(3, i.imm);
        return t("\tjbsr memcpy\n");
      case MCmp: throw Error{"a comparison before the end of its block"};
    }
    throw Error{"an instruction without a text"};
  }

  // From sp upwards: the outgoing arguments, the values, the objects, what is pushed, the registers of variadic arguments. r8 is what sp
  // was when it moves.
  void layout() {
    high = 3;
    for (int g = 4; g < 12; g++)
      if (f.used & bit(g)) high = g;
    bool all = false;
    for (const MBlk &b : f.blk)
      for (const MIns &i : b.ins) {
        if (i.op == MCopyBig) link = true;
        if (i.op != MCall) continue;
        link = true;
        if (int32_t s = f.calls[i.call].sym; s >= 0) all = all || m.syms[s] == "__pathb_bsetjmp" || m.syms[s] == "__pathb_unwind_init";
      }
    if (f.dynamic) base = FPR, high = std::max(high, 8);
    if (all) high = 11;
    int32_t to = (int32_t)((f.outsize + 3) & ~3u);
    f.outsize = (uint32_t)to;
    std::vector<int32_t> ord;
    for (size_t k = 0; k < f.objs.size(); k++)
      if (!f.objs[k].incoming) ord.push_back((int32_t)k);
    std::stable_sort(ord.begin(), ord.end(), [&](int32_t a, int32_t b) { return f.objs[a].size < f.objs[b].size; });
    int64_t sum = to;
    for (int32_t k : ord) sum += (f.objs[k].size + 3) & ~3ll;
    if (sum > 0x3fffffff) throw Error{"a frame of 1 GB or more"};
    for (int32_t k : ord) {
      FrameObj &x = f.objs[k];
      x.off = to;
      to += (int32_t)((x.size + 3) & ~3u);
    }
    if (all) regs = to, to += 28;
    whole = to;
    entry = whole + 4 * pushed();
    // (what came in registers is below what came on the stack, and both have offsets from the latter)
    if (f.vaobj >= 0) entry += 16;
  }

  void run() {
    layout();
    begin(".balign 4\n");
    int32_t va = f.vaobj >= 0 ? 16 : 0;
    if (va) {
      t("\tsubi sp, sp, 16\n");
      for (int k = f.vaint; k < 4; k++) t("\tst.w "), r(k + 1), t(", (sp, "), n(4 * k), t(")\n");
    }
    if (pushed()) op("push"), list();
    if (cfi && pushed() + va) {
      t("\t.cfi_def_cfa_offset "), n(4 * pushed() + va), nl();
      int at = -4 * pushed() - va;
      for (int g = 4; g <= high; g++, at += 4) t("\t.cfi_offset "), n(g), comma(), n(at), nl();
      if (link) t("\t.cfi_offset 15, "), n(at), nl();
    }
    if (whole) {
      sum(SP, SP, -(int64_t)whole);
      if (cfi) t("\t.cfi_def_cfa_offset "), n(entry), nl();
    }
    if (f.dynamic) {
      t("\tmov r8, sp\n");
      if (cfi) t("\t.cfi_def_cfa_register 8\n");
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
      pad = b.eh;
      const MIns *c = nullptr;   // the comparison of the jump
      for (const MIns &x : b.ins) {
        if (x.op == MCmp) {
          c = &x;
          continue;
        }
        line(x.loc);
        ins(x);
      }
      line(b.loc);
      switch (b.jt) {
        case Jjmp:
          if (b.s1 != next) op("jbr"), lab(b.s1), nl();
          break;
        case Jnz: {
          uint8_t cc = b.cc;
          int32_t x = b.s1, y = b.s2;
          if (!c) throw Error{"a jump without a comparison"};
          if (x == next) std::swap(x, y), cc = invert(cc);
          jump(*c, cc, x);
          if (y != next) op("jbr"), lab(y), nl();
          break;
        }
        case Jtab: {
          int64_t many = (int64_t)b.tab.size();
          if (many <= 65536) twoi("cmphsi", b.jreg, many);
          else t("\tlrw r13, "), n(many), t("\n\tcmphs "), r(b.jreg), t(", r13\n");
          t("\tjbt "), lab(b.s1), nl();
          std::string l = ".Lxjt" + std::to_string(label) + "_" + std::to_string(tablelabel++);
          t("\tlrw r13, "), o += l, t("\n\tldr.w r13, (r13, "), r(b.jreg), t(" << 2)\n\tjmp r13\n");
          Text save;
          save.swap(o);
          t("\t.balign 4\n"), o += l, t(":\n");
          for (int32_t x : b.tab) t("\t.long "), lab(x), nl();
          jumptables.append(o.data(), o.size());
          o.swap(save);
          break;
        }
        case Jret: epilogue(); break;
        case Jhlt: t("\tbkpt\n"); break;
      }
    }
    finish();
  }
};

}  // namespace

void csky_emit(const Module &m, MFn &f, std::string &out, int label, std::vector<std::string> &refs) { CskyEmit(m, f, out, refs, label).run(); }

}  // namespace cg
