// The text of a function for riscv64 (what GNU as and tools/qbe-as read). t6 is this file's own: the addresses and numbers that an
// instruction has no room for.
#include "emit.h"

namespace cg {

namespace {

constexpr int RA = 1, SP = 2, S0 = 8, A0 = 10, Itmp = 29, T6 = 31;

struct R64Emit : Emit {
  using Emit::Emit;
  void r(int g) {   // a register + 1, or 0: zero
    static const char *const Int[32] = {"zero", "ra", "sp", "gp", "tp", "t0", "t1", "t2", "s0", "s1", "a0", "a1", "a2", "a3", "a4", "a5",
                                        "a6", "a7", "s2", "s3", "s4", "s5", "s6", "s7", "s8", "s9", "s10", "s11", "t3", "t4", "t5", "t6"};
    if (!g) return t("zero");
    g--;
    if (!isfreg(g)) return t(Int[g]);
    g -= FP0;
    o += 'f';
    if (g < 8) o += 't', n(g);
    else if (g < 10) o += 's', n(g - 8);
    else if (g < 18) o += 'a', n(g - 10);
    else if (g < 28) o += 's', n(g - 16);
    else o += 't', n(g - 20);
  }
  void op(const char *s, const char *suffix = "") {
    o += '\t';
    t(s);
    t(suffix);
    o += '\t';
  }
  static bool i12(int64_t v) { return v >= -2048 && v < 2048; }
  void two(const char *s, int d, int a) { op(s), r(d), comma(), r(a), nl(); }
  void three(const char *s, int d, int a, int b) { op(s), r(d), comma(), r(a), comma(), r(b), nl(); }
  void threei(const char *s, int d, int a, int64_t v) { op(s), r(d), comma(), r(a), comma(), n(v), nl(); }
  void move(int d, int s, int size) {
    if (d == s) return;
    two(isfreg(d - 1) ? size == 8 ? "fmv.d" : "fmv.s" : "mv", d, s);
  }
  void number(int d, int64_t v) { op("li"), r(d), comma(), n(v), nl(); }
  void sum(int d, int a, int64_t v, int size = 8) {   // d = a + v; of a itself only once d has a part of it
    const char *s = size == 4 ? "addiw" : "addi";
    if (!v && size == 8) return move(d, a, 8);
    if (i12(v)) return threei(s, d, a, v);
    if (v >= -4096 && v <= 4094 && !(d == SP + 1 && v % 16)) {
      int64_t h = v < 0 ? -2048 : d == SP + 1 ? 2032 : 2047;
      if (i12(v - h)) return threei("addi", d, a, h), threei(s, d, d, v - h);
    }
    number(T6 + 1, v);
    three(size == 4 ? "addw" : "add", d, a, T6 + 1);
  }

  void at(int base) { t(", ("), r(base), o += ')'; }

  // ---- memory

  int32_t whole = 0;         // the frame
  int base = SP + 1;         // what it is relative to
  struct At { int base; int64_t disp; };
  At at(const Mem &a) const {
    if (a.out >= 0) return {SP + 1, a.out + a.disp};
    if (a.slot >= 0) {
      const FrameObj &x = f.objs[a.slot];
      return {base, x.off + a.disp + (x.incoming ? whole : 0)};
    }
    return {a.base, a.disp};
  }
  void symbol(const Mem &a) {
    if (a.fcon >= 0) return t(".Lxfp"), n(a.fcon);
    o += m.syms[a.sym];
    if (a.disp > 0) o += '+';
    if (a.disp) n(a.disp);
  }
  // S g, MEM. lost: the register that it writes may have the address before; else t6 has one that is out of its reach
  void access(const char *s, int g, const Mem &m, bool lost) {
    if (m.fcon >= 0 || m.sym >= 0) {
      op(s), r(g), comma(), symbol(m);
      if (!lost) t(", t6");
      return nl();
    }
    At a = at(m);
    if (!i12(a.disp)) {
      int64_t low = (int64_t)((uint64_t)a.disp << 52) >> 52;
      number(T6 + 1, a.disp - low);
      three("add", T6 + 1, T6 + 1, a.base);
      a = {T6 + 1, low};
    }
    op(s), r(g), comma(), n(a.disp), o += '(', r(a.base), t(")\n");
  }
  void load(int d, const Mem &m, int size, bool sign, int sz) {
    if (isfreg(d - 1)) return access(size == 8 ? "fld" : "flw", d, m, false);
    access(size == 8 ? "ld" : size == 4 ? sign || sz == 4 ? "lw" : "lwu" : size == 2 ? sign ? "lh" : "lhu" : sign ? "lb" : "lbu", d, m, true);
  }
  void store(int s, const Mem &m, int size) {
    if (s && isfreg(s - 1)) return access(size == 8 ? "fsd" : "fsw", s, m, false);
    access(size == 8 ? "sd" : size == 4 ? "sw" : size == 2 ? "sh" : "sb", s, m, false);
  }

  int guards = 0;
  Mem guard;                 // where the guard word is
  std::vector<std::pair<int, int32_t>> keep;   // the saved registers and their places
  void keepall(bool store) {
    int32_t from = 0;   // (above so many outgoing arguments that an offset has no room for them)
    if (!keep.empty() && keep.back().second > 2040) from = keep[0].second, sum(T6 + 1, SP + 1, from);
    for (auto &x : keep) {
      bool fp = isfreg(x.first);
      op(store ? fp ? "fsd" : "sd" : fp ? "fld" : "ld"), r(x.first + 1), comma(), n(x.second - from), t(from ? "(t6)\n" : "(sp)\n");
    }
  }
  void epilogue(bool state) {
    if (f.guard) {
      std::string l = ".Lxsg" + std::to_string(label) + "_" + std::to_string(guards++);
      t("\tlga\tt4, __stack_chk_guard\n\tld\tt4, 0(t4)\n");
      load(6, guard, 8, false, 8);   // (t0)
      t("\tbeq\tt0, t4, "), o += l, t("\n\tcall\t__stack_chk_fail\n\tebreak\n"), o += l, t(":\n");
    }
    if (!whole) return;
    if (cfi && state) t("\t.cfi_remember_state\n");
    if (f.dynamic) t("\tmv\tsp, s0\n");
    if (cfi && f.dynamic) t("\t.cfi_def_cfa sp, "), n(whole), nl();
    keepall(false);
    sum(SP + 1, SP + 1, whole);
    if (cfi) t("\t.cfi_def_cfa_offset 0\n");
  }
  void restore(bool state) {
    if (cfi && state && whole) t("\t.cfi_restore_state\n");
  }

  void set(const MIns &i) {   // d = the comparison: it is written last, or after the last read of a and b
    int d = i.d, a = i.a, b = i.b;
    if (i.afp) {
      const char *eq = i.size == 8 ? "feq.d" : "feq.s", *lt = i.size == 8 ? "flt.d" : "flt.s", *le = i.size == 8 ? "fle.d" : "fle.s";
      switch (i.cc) {
        case CcE: case CcFE: return three(eq, d, a, b);
        case CcNE: case CcFNE: return three(eq, d, a, b), threei("xori", d, d, 1);
        case CcB: return three(lt, d, a, b);
        case CcBE: return three(le, d, a, b);
        case CcA: return three(lt, d, b, a);
        case CcAE: return three(le, d, b, a);
        case CcP: case CcNP:
          three(eq, T6 + 1, a, a);
          three(eq, d, b, b);
          three("and", d, d, T6 + 1);
          if (i.cc == CcP) threei("xori", d, d, 1);
          return;
      }
      throw Error{"a condition"};
    }
    bool u = i.cc == CcB || i.cc == CcBE || i.cc == CcA || i.cc == CcAE;
    const char *lt = u ? "sltu" : "slt";
    switch (i.cc) {
      case CcE: case CcNE:
        if (i.hasimm) threei("addi", d, a, -i.imm), a = d;
        else if (b) three("sub", d, a, b), a = d;
        return two(i.cc == CcE ? "seqz" : "snez", d, a);
      case CcL: case CcB: case CcGE: case CcAE:
        if (i.hasimm) threei(u ? "sltiu" : "slti", d, a, i.imm);
        else three(lt, d, a, b);
        if (i.cc == CcGE || i.cc == CcAE) threei("xori", d, d, 1);
        return;
      case CcG: case CcA: case CcLE: case CcBE:
        three(lt, d, b, a);
        if (i.cc == CcLE || i.cc == CcBE) threei("xori", d, d, 1);
        return;
    }
    throw Error{"a condition"};
  }
  void ins(const MIns &i, bool last) {
    const char *w = i.sz == 4 ? "w" : "", *fs = i.sz == 4 ? ".s" : ".d";
    switch (i.op) {
      case MMov: return move(i.d, i.a, i.sz);
      case MFmov: return two(i.fp ? i.sz == 8 ? "fmv.d.x" : "fmv.w.x" : i.sz == 8 ? "fmv.x.d" : "fmv.x.w", i.d, i.a);
      case MImm:
        if (!i.fp) return number(i.d, i.sz == 4 ? (int64_t)(int32_t)i.imm : i.imm);
        if (i.imm) throw Error{"a float without a constant"};
        return two(i.sz == 8 ? "fmv.d.x" : "fmv.w.x", i.d, 0);
      case MLea: {
        const Mem &a = i.mem;
        if (a.sym >= 0) {
          if (a.thread) {   // (its address is in the global offset table)
            op("lga"), r(i.d), comma(), o += m.syms[a.sym], nl();
            return sum(i.d, i.d, a.disp);
          }
          op("lla"), r(i.d), comma(), symbol(a);
          return nl();
        }
        At x = at(a);
        return sum(i.d, x.base, x.disp);
      }
      case MTls: {
        const Mem &a = i.mem;
        if (a.thread) {
          op("la.tls.ie"), r(i.d), comma(), o += m.syms[a.sym], nl();
          three("add", i.d, i.d, 5);
          return sum(i.d, i.d, a.disp);
        }
        op("lui"), r(i.d), t(", %tprel_hi("), symbol(a), t(")\n");
        op("add"), r(i.d), comma(), r(i.d), t(", tp, %tprel_add("), symbol(a), t(")\n");
        op("addi"), r(i.d), comma(), r(i.d), t(", %tprel_lo("), symbol(a), t(")\n");
        return;
      }
      case MLoad: return load(i.d, i.mem, i.size, i.sign, i.sz);
      case MStore: return store(i.hasimm ? 0 : i.a, i.mem, i.size);
      case MAdd:
        if (i.hasimm) return sum(i.d, i.a, i.imm, i.sz);
        return three(i.sz == 4 ? "addw" : "add", i.d, i.a, i.b);
      case MAlu: {
        const char *s = nullptr;
        bool logic = false;
        switch (i.alu) {
          case AluFadd: s = "fadd"; break;
          case AluFsub: s = "fsub"; break;
          case AluFmul: s = "fmul"; break;
          case AluFdiv: s = "fdiv"; break;
          case AluSub: s = "sub"; break;
          case AluImul: s = "mul"; break;
          case AluAnd: s = "and", logic = true; break;
          case AluOr: s = "or", logic = true; break;
          case AluXor: s = "xor", logic = true; break;
        }
        if (!s) break;
        op(s, i.hasimm ? "i" : logic ? "" : i.alu >= AluFadd ? fs : w), r(i.d), comma(), r(i.a), comma();
        if (i.hasimm) n(i.imm);
        else r(i.b);
        return nl();
      }
      case MBfx:
        threei("slli", i.d, i.a, 64 - i.imm - i.size);
        return threei(i.sign ? "srai" : "srli", i.d, i.d, 64 - i.size);
      case MShift: {
        const char *s = i.alu == Shl ? "sll" : i.alu == Shr ? "srl" : "sra";
        op(s, i.hasimm ? i.sz == 4 ? "iw" : "i" : w), r(i.d), comma(), r(i.a), comma();
        if (i.hasimm) n(i.imm);
        else r(i.b);
        return nl();
      }
      case MUn:
        if (isfreg(i.d - 1)) return two(i.sz == 8 ? "fneg.d" : "fneg.s", i.d, i.a);
        return two(i.sz == 4 ? "negw" : "neg", i.d, i.a);
      case MExt:
        if (i.size == 4 && (i.sign || i.sz == 4)) return two("sext.w", i.d, i.a);
        if (i.size == 1 && !i.sign) return threei("andi", i.d, i.a, 255);
        threei("slli", i.d, i.a, 64 - 8 * i.size);
        return threei(i.sign ? "srai" : "srli", i.d, i.d, 64 - 8 * i.size);
      case MDiv:
        op(i.alu ? "rem" : "div", i.sign ? w : i.sz == 4 ? "uw" : "u"), r(i.d), comma(), r(i.a), comma(), r(i.b);
        return nl();
      case MMulh: return three(i.sign ? "mulh" : "mulhu", i.d, i.a, i.b);
      case MSet: return set(i);
      case MCvt: {
        bool to = isfreg(i.d - 1);
        const char *fd = i.sz == 8 ? "d" : "s", *fa = i.size == 8 ? "d" : "s";
        auto word = [](int size, bool sign) { return size == 8 ? sign ? "l" : "lu" : sign ? "w" : "wu"; };
        t("\tfcvt."), t(to ? fd : word(i.sz, i.sign)), o += '.', t(i.afp ? fa : word(i.size, i.sign)), o += '\t';
        r(i.d), comma(), r(i.a);
        if (!to) t(", rtz");
        return nl();
      }
      case MSqrt: return two(i.sz == 8 ? "fsqrt.d" : "fsqrt.s", i.d, i.a);
      case MAlloca:
        if (i.hasimm) sum(SP + 1, SP + 1, -i.imm);
        else three("sub", SP + 1, SP + 1, i.a);
        return sum(i.d, SP + 1, f.outsize);
      case MCall: {
        const MCallInfo &c = f.calls[i.call];
        if (c.tail) epilogue(!last);
        if (c.sym >= 0 && !c.tail && !m.syms[c.sym].compare(0, 8, "__pathb_")) {   // the driver's helpers for the frame, which need one with s0
          const std::string &s = m.syms[c.sym];
          if (s == "__pathb_retaddr") {
            if (!i12(f.outsize)) return sum(A0 + 1, base, f.outsize), t("\tld\ta0, 0(a0)\n");
            return op("ld"), r(A0 + 1), comma(), n((int64_t)f.outsize), o += '(', r(base), t(")\n");
          }
          if (s == "__pathb_frameaddr") return sum(A0 + 1, base, whole);
        }
        bool site = eh && callsite(c.eh, pad);
        if (c.sym >= 0) op(c.tail ? "tail" : "call"), o += m.syms[c.sym];
        else t(c.tail ? "\tjr\tt4" : "\tjalr\tt4");
        nl();
        if (site) mark("e", sites.back().e), t(":\n");
        for (auto &x : c.into) {
          Mem a;
          a.on = true;
          a.slot = x.slot;
          a.disp = x.disp;
          store(x.r + 1, a, x.size);
        }
        if (c.tail) restore(!last);
        return;
      }
      case MXchg: {   // (without a register: rare)
        auto slot = [&](int32_t x) {
          Mem a;
          a.on = true;
          a.slot = -x - 1;
          return a;
        };
        int32_t x = i.d, y = i.a;
        if (x < 0) std::swap(x, y);
        if (x < 0 || (y < 0 && !i12(at(slot(y)).disp))) {   // (t6 may be for an address: t0 and t1, or one of them, are free once they are saved)
          int g = x == 6 ? 7 : 6;
          Mem v = slot(y), u = x < 0 ? slot(x) : v;
          if (base == SP + 1) u.disp += 16, v.disp += 16;
          t("\taddi\tsp, sp, -16\n\tsd\tt0, 0(sp)\n\tsd\tt1, 8(sp)\n");
          if (x < 0) load(6, u, 8, false, 8), load(7, v, 8, false, 8), store(6, v, 8), store(7, u, 8);
          else move(g, x, 8), load(x, v, 8, false, 8), store(g, v, 8);
          if (x != 6) t("\tld\tt0, 0(sp)\n");
          if (x != 7) t("\tld\tt1, 8(sp)\n");
          t("\taddi\tsp, sp, 16\n");
          return;
        }
        move(T6 + 1, x, 8);
        if (y > 0) move(x, y, 8), move(y, T6 + 1, 8);
        else load(x, slot(y), 8, false, 8), store(T6 + 1, slot(y), 8);
        return;
      }
      // (sequentially consistent, as the psABI has them; a result may be in an operand's register)
      case MXadd: {
        const char *sz = i.sz == 8 ? "d" : "w";
        if (!i.cc) return op("amoadd.", sz), o.back() = '.', t("aqrl\t"), r(i.d), comma(), r(i.a), at(i.mem.base), nl();
        t(i.cc == 1 ? "\tfence\trw, rw\n" : "\tfence\trw, w\n");
        op(i.cc == 1 ? "l" : "s", i.size == 8 ? "d" : i.size == 4 ? "w" : i.size == 2 ? i.cc == 1 ? "hu" : "h" : i.cc == 1 ? "bu" : "b");
        r(i.cc == 1 ? i.d : i.a), t(", 0("), r(i.mem.base), t(i.cc == 1 ? ")\n\tfence\tr, rw\n" : ")\n\tfence\trw, rw\n");
        return;
      }
      case MCmpxchg: {
        const char *sz = i.sz == 8 ? "d" : "w";
        std::string l = ".Lxat" + std::to_string(label) + "_" + std::to_string(copies++);
        o += l, t(":\n"), op("lr.", sz), o.back() = '.', t("aqrl\tt6"), at(i.mem.base), nl();
        op("bne"), t("t6, "), r(i.a), comma(), o += l, t("e\n");
        op("sc.", sz), o.back() = '.', t("rl\tt4, "), r(i.b), at(i.mem.base), t("\n\tbnez\tt4, "), o += l, nl();
        o += l, t("e:\n");
        return i.d ? move(i.d, T6 + 1, 8) : void();
      }
      case MRet: case MEh: return;
      case MCmp: throw Error{"a comparison before the end of its block"};
      case MCopyBig: {   // from [t1] to [t0]
        std::string l = ".Lxcp" + std::to_string(label) + "_" + std::to_string(copies++);
        sum(8, 7, i.imm & ~7ll);
        o += l;
        t(":\n\tld\tt6, 0(t1)\n\taddi\tt1, t1, 8\n\tsd\tt6, 0(t0)\n\taddi\tt0, t0, 8\n\tbne\tt1, t2, "), o += l, nl();
        int at = 0;
        for (int z : {4, 2, 1})
          if (i.imm & z) {
            const char *s = z == 4 ? "w" : z == 2 ? "h" : "b";
            t("\tl"), t(s), t("\tt6, "), n(at), t("(t1)\n\ts"), t(s), t("\tt6, "), n(at), t("(t0)\n");
            at += z;
          }
        return;
      }
    }
    throw Error{"an instruction without a text"};
  }
  int copies = 0;

  // From sp upwards: the outgoing arguments, the saved registers, the values, the objects, the registers of variadic arguments. s0 is
  // what sp was when it moves.
  void layout() {
    f.outsize = (f.outsize + 15) & ~15u;
    int32_t to = (int32_t)f.outsize;
    if (!leaf) keep.emplace_back(RA, to), to += 8;
    if (f.dynamic) keep.emplace_back(S0, to), to += 8, base = S0 + 1;
    for (int g = 0; g < 64; g++)
      if (f.used & f.mc->saved & bit(g)) keep.emplace_back(g, to), to += 8;
    std::vector<int32_t> ord;
    for (size_t k = 0; k < f.objs.size(); k++)
      if (!f.objs[k].incoming) ord.push_back((int32_t)k);
    std::stable_sort(ord.begin(), ord.end(), [&](int32_t a, int32_t b) {
      if (f.guard) return f.inner(a, b);   // (what overflows meets no value, and then the guard)
      return f.objs[a].size < f.objs[b].size;
    });
    for (int32_t k : ord) {
      FrameObj &x = f.objs[k];
      to = (to + (int32_t)x.align - 1) & -(int32_t)x.align;
      x.off = to;
      to += (int32_t)x.size;
    }
    if (f.guard) {
      FrameObj x;
      x.size = x.align = 8;
      x.off = to = (to + 7) & ~7;
      to += 8;
      guard.on = true;
      guard.slot = (int32_t)f.objs.size();
      f.objs.push_back(x);
    }
    if (f.vaobj >= 0) to += 8 * (8 - std::min(f.vaint, 8));
    whole = (to + 15) & ~15;
  }

  void jump(uint8_t cc, int a, int b, int32_t to) {
    const char *s = nullptr;
    if (cc == CcG || cc == CcLE || cc == CcA || cc == CcBE) std::swap(a, b);
    switch (cc) {
      case CcE: s = "beq"; break;
      case CcNE: s = "bne"; break;
      case CcL: case CcG: s = "blt"; break;
      case CcGE: case CcLE: s = "bge"; break;
      case CcB: case CcA: s = "bltu"; break;
      case CcAE: case CcBE: s = "bgeu"; break;
      default: throw Error{"a condition"};
    }
    op(s), r(a), comma(), r(b), comma(), lab(to), nl();
  }
  void run() {
    layout();
    begin(".balign 4\n");
    if (whole) {
      sum(SP + 1, SP + 1, -(int64_t)whole);
      if (cfi) t("\t.cfi_def_cfa_offset "), n(whole), nl();
    }
    keepall(true);
    if (cfi)
      for (auto &s : keep) t("\t.cfi_offset "), r(s.first + 1), comma(), n(s.second - whole), nl();
    if (f.dynamic) {
      t("\tmv\ts0, sp\n");
      if (cfi) t("\t.cfi_def_cfa s0, "), n(whole), nl();
    }
    if (f.guard) {
      t("\tlga\tt4, __stack_chk_guard\n\tld\tt4, 0(t4)\n");
      store(Itmp + 1, guard, 8);
    }
    if (f.vaobj >= 0) {
      Mem a;
      a.on = true;
      a.slot = f.vaobj;
      for (int k = f.vaint; k < 8; k++) a.disp = 8 * k, store(A0 + k + 1, a, 8);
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
          jump(cc, c->a, c->b, x);
          if (y != next) op("j"), lab(y), nl();
          break;
        }
        case Jtab: {
          int64_t many = (int64_t)b.tab.size();
          if (many < 2048) t("\tsltiu\tt6, "), r(b.jreg), comma(), n(many), t("\n\tbeqz\tt6, "), lab(b.s1), nl();
          else number(T6 + 1, many), t("\tbgeu\t"), r(b.jreg), t(", t6, "), lab(b.s1), nl();
          std::string l = ".Lxjt" + std::to_string(label) + "_" + std::to_string(tablelabel++);
          t("\tlla\tt4, "), o += l, t("\n\tslli\tt6, "), r(b.jreg), t(", 3\n\tadd\tt6, t6, t4\n\tld\tt6, 0(t6)\n\tjr\tt6\n");
          std::string save;
          save.swap(o);
          t(".p2align 3\n"), o += l, t(":\n");
          for (int32_t x : b.tab) t("\t.quad "), lab(x), nl();
          jumptables += o;
          o.swap(save);
          break;
        }
        case Jret:
          if (b.tail) break;
          epilogue(!last);
          t("\tret\n");
          restore(!last);
          break;
        case Jhlt: t("\tebreak\n"); break;
      }
    }
    finish();
  }
};

}  // namespace

void r64_emit(const Module &m, MFn &f, std::string &out, int label, std::vector<std::string> &refs) { R64Emit(m, f, out, refs, label).run(); }

}  // namespace cg
