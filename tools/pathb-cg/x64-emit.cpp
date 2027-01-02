// The text of a function for x86-64, as QBE writes it (the AT&T syntax that scripts/pathb-ssa-build and tools/qbe-as read).
#include "emit.h"

namespace cg {

namespace {

const char *const Names[16][4] = {
    {"al", "ax", "eax", "rax"},     {"cl", "cx", "ecx", "rcx"},     {"dl", "dx", "edx", "rdx"},     {"bl", "bx", "ebx", "rbx"},
    {"spl", "sp", "esp", "rsp"},    {"bpl", "bp", "ebp", "rbp"},    {"sil", "si", "esi", "rsi"},    {"dil", "di", "edi", "rdi"},
    {"r8b", "r8w", "r8d", "r8"},    {"r9b", "r9w", "r9d", "r9"},    {"r10b", "r10w", "r10d", "r10"}, {"r11b", "r11w", "r11d", "r11"},
    {"r12b", "r12w", "r12d", "r12"}, {"r13b", "r13w", "r13d", "r13"}, {"r14b", "r14w", "r14d", "r14"}, {"r15b", "r15w", "r15d", "r15"}};
const char *const Cond[16] = {"o", "no", "b", "ae", "e", "ne", "be", "a", "s", "ns", "p", "np", "l", "ge", "le", "g"};

struct X64Emit : Emit {
  const bool ia32;
  const char *const q;   // the suffix of what is as wide as a register
  X64Emit(const Module &mod, MFn &fn, std::string &s, std::vector<std::string> &rf, int l) : Emit(mod, fn, s, rf, l), ia32(mod.opt.ia32), q(ia32 ? "l " : "q ") {}
  void r(int g, int size) {   // a register + 1
    g--;
    if (ia32 && size == 8) size = 4;
    o += '%';
    if (isfreg(g)) {
      t(size == 64 ? "zmm" : size == 32 ? "ymm" : "xmm");
      n(g - XMM0);
    } else {
      const char *s = Names[g][size == 1 ? 0 : size == 2 ? 1 : size == 4 ? 2 : 3];
      o.append(s, s[2] ? s[3] ? 4 : 3 : 2);   // (two to four letters)
    }
  }
  char suf(int size) const { return ia32 && size == 8 ? 'l' : size == 1 ? 'b' : size == 2 ? 'w' : size == 4 ? 'l' : 'q'; }
  static const char *fsuf(int size) { return size == 4 ? "ss" : "sd"; }
  void place(int32_t obj, int64_t disp) {
    const FrameObj &x = f.objs[obj];
    int64_t d = disp + x.off;
    if (x.incoming) d += ia32 ? 8 : leaf ? frame + 8 : 16;
    if (d) n(d);
    t(ia32 ? "(%ebp" : leaf ? "(%rsp" : "(%rbp");
  }
  void mem(const Mem &a) {
    if (a.fcon >= 0) {
      local("Lxfp");
      n(a.fcon);
      t("(%rip)");
      return;
    }
    if (a.sym >= 0) {
      sym(m.syms[a.sym]);
      if (a.disp) {
        if (a.disp > 0) o += '+';
        n(a.disp);
      }
      if (!ia32) t("(%rip)");
      if (!ia32 || (!a.base && !a.index)) return;
      o += '(';
      if (a.base) r(a.base, 8);
    } else if (a.out >= 0) {
      if (a.out + a.disp + pushed) n(a.out + a.disp + pushed);
      t(ia32 ? "(%esp" : "(%rsp");
    } else if (a.slot >= 0)
      place(a.slot, a.disp);
    else {
      if (a.disp || (!a.base && a.index)) n(a.disp);
      o += '(';
      if (a.base) r(a.base, 8);
    }
    if (a.index) {
      t(", ");
      r(a.index, 8);
      if (a.scale > 1) {
        t(", ");
        n(a.scale);
      }
    }
    o += ')';
  }
  int32_t pushed = 0;   // (ia32) the bytes on the stack above where it is
  void rm(int32_t x, int size) {   // a register or a slot
    if (x > 0) return r(x, size);
    place(-x - 1, 0);
    o += ')';
  }
  // the second operand: a register, slot, memory or constant
  void src(const MIns &i, int32_t x, int size) {
    if (i.hasimm) {
      o += '$';
      n(i.imm);
    } else if (i.mem.on && !i.memfirst) mem(i.mem);
    else rm(x, size);
  }
  void op(const char *s, int size) {
    o += '\t';
    t(s);
    o += suf(size);
    o += ' ';
  }
  // ia32: a register with a low byte, which the address has no use of
  static int spare(const Mem &a) {
    int g = RAX + 1;
    while (g == a.base || g == a.index) g++;
    return g;
  }
  static bool low(int g) { return g <= RBX + 1; }
  void swap(int x, int y) { t("\txchgl "), r(x, 4), comma(), r(y, 4), nl(); }
  // What of ia32 differs from x86-64 by more than the names; false: nothing does. A register without a low byte is exchanged with one that has
  // it, which leaves the flags.
  bool ins32(const MIns &i) {
    switch (i.op) {
      case MMov:
        if (i.d > 0 || i.a > 0) return false;
        t("\tpushl "), rm(i.a, 4), t("\n\tpopl "), rm(i.d, 4), nl();
        return true;
      case MImm:
        if (i.d > 0) return false;
        t("\tmovl $"), n((int32_t)i.imm), comma(), rm(i.d, 4), nl();
        return true;
      case MLea:
        if (i.mem.sym >= 0 && !i.mem.base && !i.mem.index) {
          t("\tmovl $"), mem(i.mem), comma(), rm(i.d, 4), nl();
          return true;
        }
        if (i.d > 0) return false;
        t("\tpushl %eax\n\tleal "), pushed = 4, mem(i.mem), pushed = 0, t(", %eax\n\tmovl %eax, "), rm(i.d, 4), t("\n\tpopl %eax\n");
        return true;
      case MXchg:
        if (i.d <= 0 || i.a <= 0) return false;
        swap(i.d, i.a);
        return true;
      case MStore: case MAluMem: {
        if (i.size != 1 || i.hasimm || low(i.a)) return false;
        MIns j = i;
        j.a = spare(i.mem);
        if (j.mem.base == i.a) j.mem.base = j.a;
        if (j.mem.index == i.a) j.mem.index = j.a;
        swap(j.a, i.a), ins(j, false), swap(j.a, i.a);
        return true;
      }
      case MExt: {
        if (i.size != 1 || low(i.a)) return false;
        MIns j = i;
        if (low(i.d)) j.a = i.d, move(i.d, i.a, 4), ins(j, false);
        else {
          move(i.d, i.a, 4);
          if (!i.sign) op("and", 4), t("$255, "), r(i.d, 4), nl();
          else
            for (const char *x : {"shl", "sar"}) op(x, 4), t("$24, "), r(i.d, 4), nl();
        }
        return true;
      }
      case MSet: {
        if (low(i.d)) return false;
        MIns j = i;
        j.d = RAX + 1;
        swap(j.d, i.d), ins(j, false), swap(j.d, i.d);
        return true;
      }
      case MTest:   // (the low byte would have been enough)
        if (i.sz != 1 || i.memfirst || i.a <= 0 || low(i.a)) return false;
        t("\ttestl $"), n(i.imm), comma(), r(i.a, 4), nl();
        return true;
      case MAlloca:
        t("\tsubl ");
        if (i.hasimm) o += '$', n(i.imm);
        else r(i.a, 4);
        t(", %esp\n");
        if (f.outsize) t("\tleal "), n((f.outsize + 15) & ~15u), t("(%esp), ");
        else t("\tmovl %esp, ");
        r(i.d, 4), nl();
        return true;
      case MCopyBig:
        t("\tmovl $"), n(i.imm >> 2), t(", %ecx\n\trep movsl\n");
        if (i.imm & 2) t("\tmovsw\n");
        if (i.imm & 1) t("\tmovsb\n");
        return true;
    }
    return false;
  }
  bool vex = false;   // in a loop of 32-byte vectors, where an instruction of SSE would wait for the high halves of the registers
  void v(const char *s) { t(vex ? "\tv" : "\t"), t(s); }
  void move(int d, int s, int size) {
    if (d == s) return;
    if (isfreg(d - 1)) {
      if (size == 64) t("\tvmovaps ");
      else v("movaps ");
      size = size >= 32 ? size : 16;
      r(s, size);
      comma();
      r(d, size);
    } else {
      op("mov", size);
      r(s, size);
      comma();
      r(d, size);
    }
    nl();
  }

  // (the result of an operation on words has zeros in its high half, which its uses rely on)
  void narrow(int d, int s, int size) {
    if (d != s || size != 4 || ia32) return move(d, s, size);
    t("\tmovl ");
    r(s, 4);
    comma();
    r(d, 4);
    nl();
  }

  // (the saved registers are next to the frame's base, where pushes put them; pops are shorter from two on)
  bool pops() const { return !leaf && !win && !f.dynamic && saves.size() > 1; }
  int guards = 0;
  int32_t guard = 0;   // where the guard word is
  void epilogue(bool state) {
    if (f.guard) {   // (r11 has no part of a result)
      std::string l = ".Lxsg" + std::to_string(label) + "_" + std::to_string(guards++);
      t("\tmovq "), n(guard), t("(%rbp), %r11\n\tsubq %fs:40, %r11\n\tje "), o += l;
      t("\n\tandq $-16, %rsp\n\tcallq __stack_chk_fail"), t(m.opt.pic ? "@plt\n\tud2\n" : "\n\tud2\n");
      o += l, t(":\n");
    }
    if (cfi && state && !apple) t("\t.cfi_remember_state\n");   // (its compact form of the tables has the frame only)
    if (pops()) {
      if (int32_t k = frame - f.mc->word * (int32_t)saves.size()) t("\tadd"), t(q), o += '$', n(k), comma(), r(RSP + 1, 8), nl();
      for (size_t k = saves.size(); k-- > 0;) t("\tpop"), t(q), r(saves[k].first + 1, 8), nl();
      t("\tpop"), t(q), r(RBP + 1, 8), nl();
      if (cfi && !apple) t("\t.cfi_def_cfa %rsp, 8\n");
      return;
    }
    for (auto &s : fsaves) t("\tmovaps "), n(s.second), t(leaf ? "(%rsp), " : "(%rbp), "), r(s.first + 1, 16), nl();
    for (auto &s : saves) {
      t("\tmov"), t(q);
      n(s.second);
      t(ia32 ? "(%ebp), " : leaf ? "(%rsp), " : "(%rbp), ");
      r(s.first + 1, 8);
      nl();
    }
    if (!leaf) t("\tleave\n");
    else if (frame) {
      t("\taddq $");
      n(frame);
      t(", %rsp\n");
    }
    if (cfi && !apple) t("\t.cfi_def_cfa %rsp, 8\n");
  }
  void restore(bool state) {
    if (cfi && state && !apple) t("\t.cfi_restore_state\n");
  }

  static constexpr const char *Pack[] = {"packssdw ", "packusdw ", "packuswb "};
  static constexpr const char *Minmax[] = {"maxs", "mins", "maxu", "minu"};
  static constexpr const char *Cvt[] = {"cvtdq2pd", "cvtdq2ps", "cvttpd2dq", "cvttps2dq", "cvtps2pd", "cvtpd2ps"};
  static constexpr const char *Unpk[2][9] = {{"", "lbw ", "lwd ", "", "ldq ", "", "", "", "lqdq "}, {"", "hbw ", "hwd ", "", "hdq ", "", "", "", "hqdq "}};
  void vector(const MIns &i) {   // MVec in VEX, whose result has a register of its own
    static const char *const Names[] = {"add", "sub", "mul", "div", "and", "andn", "or", "xor", "sll", "srl", "sra", "cmpeq", "cmpgt", "unpck"};
    const bool w = i.size == W || i.size == S, fp = i.size == S || i.size == D;
    const int z = i.sz;
    switch (i.cc) {
      case VBcast:
        if (!fp) t(w ? "\tvmovd " : "\tvmovq "), r(i.a, w ? 4 : 8), comma(), r(i.d, 16), nl();
        t(!fp ? w ? "\tvpbroadcastd " : "\tvpbroadcastq " : w ? "\tvbroadcastss " : z == 32 ? "\tvbroadcastsd " : "\tvmovddup ");
        r(fp ? i.a : i.d, 16);
        break;
      case VShuf: t("\tvpshufd $"), n(i.imm), comma(), r(i.a, z); break;
      case VLow:
        if (fp) return move(i.d, i.a, 16);
        t(w ? "\tvmovd " : "\tvmovq "), r(i.a, 16), comma(), r(i.d, w ? 4 : 8);
        return nl();
      case VBits: t("\tvpmovmskb "), r(i.a, 16), comma(), r(i.d, 4); return nl();
      case VFma:   // vfmadd213: d = d * c + b, d tied to a; AT&T order: src2, src1, dest (the addend, the second mul operand)
        t(i.size == S ? "\tvfmadd213ps " : "\tvfmadd213pd "), rm(i.b, z), comma(), rm(i.c, z), comma(), rm(i.d, z);
        return nl();
      case VHalf: t("\tvextracti128 $1, "), r(i.a, 32); break;
      case VPair: t("\tvinserti128 $1, "), r(i.b, 16), comma(), r(i.a, 32); break;
      case VMull: t("\tvpmulld "), src(i, i.b, z), comma(), r(i.a, z); break;
      case VMovx: {
        const int from = i.imm & 15, to = i.size == L ? 8 : i.size == LaneH ? 2 : 4;
        t(i.imm & 16 ? "\tvpmovsx" : "\tvpmovzx"), t(i.size == LaneH ? "bw " : from == 1 ? "bd " : from == 2 ? "wd " : "dq "), r(i.a, std::max(16, z * from / to));
        break;
      }
      case VMulh: t(i.imm ? "\tvpmulhuw " : "\tvpmulhw "), src(i, i.b, z), comma(), r(i.a, z); break;
      case VSqrt: t(i.size == S ? "\tvsqrtps " : "\tvsqrtpd "), r(i.a, z); break;
      case VRound: t(i.size == S ? "\tvroundps $" : "\tvroundpd $"), n(i.imm), comma(), r(i.a, z); break;
      case VFminmax: t(i.imm ? "\tvmax" : "\tvmin"), t(i.size == S ? "ps " : "pd "), src(i, i.b, z), comma(), r(i.a, z); break;
      case VMinmax: t("\tvp"), t(Minmax[i.imm]), t(i.size == LaneB ? "b " : i.size == LaneH ? "w " : "d "), src(i, i.b, z), comma(), r(i.a, z); break;
      case VShufb: t("\tvpshufb "), src(i, i.b, z), comma(), r(i.a, z); break;
      case VGather: {   // (its mask, which it clears, in the moves' own register: xmm15, on Windows xmm5)
        const int mask = XMM0 + (win ? 5 : 15) + 1;
        // (the lanes are merged into the destination, which the processor waits for though all are read: a gather after
        // one in the same register, of the iteration before, would wait for it. So the register is cleared first)
        t("\tvpxor "), r(i.d, 16), comma(), r(i.d, 16), comma(), r(i.d, 16), nl();
        t("\tvpcmpeqd "), r(mask, z), comma(), r(mask, z), comma(), r(mask, z), nl();
        t("\tvpgatherdd "), r(mask, z), comma(), t("("), r(i.b, 8), comma(), r(i.a, z), t(",4)"), comma(), r(i.d, z);
        return nl();
      }
      case VNarrow: {   // (x86-64: of a Z; aux: the bytes of a lane, times 16, and those of the result's)
        const int from = (int)(i.imm >> 4), to = (int)(i.imm & 15);
        t(from == 8 ? "\tvpmovqd " : from == 2 ? "\tvpmovwb " : to == 2 ? "\tvpmovdw " : "\tvpmovdb "), r(i.a, 64), comma(), r(i.d, z);
        return nl();
      }
      case VPermq: t("\tvpermq $"), n(i.imm), comma(), r(i.a, z); break;
      case VPerm2: t("\tvperm2i128 $"), n(i.imm), comma(), src(i, i.b, z), comma(), r(i.a, z); break;
      case VShuf2: case VCmpf:
        t(i.cc == VShuf2 ? "\tvshufps $" : w ? "\tvcmpps $" : "\tvcmppd $");
        n(i.imm), comma(), src(i, i.b, z), comma(), r(i.a, z);
        break;
      case VPack: t("\tv"), t(Pack[i.imm]), src(i, i.b, z), comma(), r(i.a, z); break;
      case VCvt: t("\tv"), t(Cvt[i.imm & 15]), o += ' ', r(i.a, i.imm & 16 ? 32 : (i.imm & 1) ? z : 16); break;
      case VMaskload: t(i.size == 4 ? "\tvpmaskmovd " : "\tvpmaskmovq "), mem(i.mem), comma(), r(i.a, z); break;
      case VMaskstore:
        t(i.size == 4 ? "\tvpmaskmovd " : "\tvpmaskmovq "), r(i.a, z), comma(), r(i.b, z), comma(), mem(i.mem);
        return nl();
      default:
        if (z == 64 && (i.cc == VEq || i.cc == VGt)) return mask_compare(i);
        t(fp ? "\tv" : "\tvp"), t(Names[i.cc]);
        if (fp) t(w ? "ps " : "pd ");
        else if (i.cc == VUnpk) t(Unpk[i.imm >> 4][i.imm & 15]);
        else if (i.cc >= VAnd && i.cc <= VXor) t(z == 64 ? "q " : " ");
        else if (i.size >= LaneB) t(i.size == LaneB ? "b " : i.cc == VMul ? "lw " : "w ");
        else if (i.cc == VMul) t(i.size == L ? "lq " : i.imm ? "dq " : "udq ");
        else t(w ? "d " : "q ");
        src(i, i.b, z), comma(), r(i.a, z);
    }
    comma(), r(i.d, z), nl();
  }

  // A comparison of 64 bytes sets a mask register (k1, which nothing else uses): its bits are spread over the lanes again.
  void mask_compare(const MIns &i) {
    const char *lane = i.size == LaneB ? "b " : i.size == LaneH ? "w " : "d ";
    t(i.cc == VEq ? "\tvpcmpeq" : "\tvpcmpgt"), t(lane);
    src(i, i.b, i.sz), comma(), r(i.a, i.sz), t(", %k1\n\tvpmovm2"), t(lane), t("%k1, "), r(i.d, i.sz), nl();
  }

  void ins(const MIns &i, bool last) {
    if (ia32 && ins32(i)) return;
    switch (i.op) {
      case MMov: return move(i.d, i.a, i.sz);
      case MFmov:
        v(i.sz == 8 ? "movq " : "movd ");
        r(i.a, i.sz);
        comma();
        r(i.d, i.sz);
        return nl();
      case MImm:
        if (i.fp) {
          v("xorps ");
          for (int k = vex; k >= 0; k--) r(i.d, 16), comma();
          r(i.d, 16);
          return nl();
        }
        if (i.imm == 0 && !keep) {
          t("\txorl ");
          r(i.d, 4);
          comma();
          r(i.d, 4);
          return nl();
        }
        if (i.sz == 4 || ia32 || (i.imm > 0 && i.imm <= 0xffffffffll)) {
          t("\tmovl $");
          n(ia32 ? (int32_t)i.imm : i.imm);
          comma();
          r(i.d, 4);
          return nl();
        }
        t(i.imm == (int32_t)i.imm ? "\tmovq $" : "\tmovabsq $");
        n(i.imm);
        comma();
        r(i.d, 8);
        return nl();
      case MLea: {
        const Mem &a = i.mem;
        if (a.sym >= 0 && m.opt.abs && !ia32 && !apple) {
          t("\tmovq $");
          sym(m.syms[a.sym]);
          if (a.disp > 0) o += '+';
          if (a.disp) n(a.disp);
          comma();
          r(i.d, 8);
          return nl();
        }
        if (a.sym >= 0 && a.thread) {
          t(win ? "\tmovq .refptr." : "\tmovq ");
          sym(m.syms[a.sym]);
          t(win ? "(%rip), " : "@GOTPCREL(%rip), ");
          r(i.d, 8);
          nl();
          if (a.disp) addimm(i.d, a.disp, 8);
          return;
        }
        if (a.sym < 0 && a.slot < 0 && a.base && !a.index) {
          if (a.base == i.d || !a.disp) {
            if (!a.disp) return narrow(i.d, a.base, i.sz);
            move(i.d, a.base, i.sz);
            if (a.disp) addimm(i.d, a.disp, i.sz);
            return;
          }
        }
        op("lea", i.sz);
        mem(a);
        comma();
        r(i.d, i.sz);
        return nl();
      }
      case MTls: {
        const Mem &a = i.mem;
        if (apple) {   // (of its descriptor)
          t("\tmovq "), sym(m.syms[a.sym]), t("@tlvp(%rip), "), r(i.d, 8);
          return nl();
        }
        if (a.thread) {
          t("\tmovq ");
          sym(m.syms[a.sym]);
          t("@gottpoff(%rip), ");
          r(i.d, 8);
          t("\n\taddq %fs:0, ");
          r(i.d, 8);
          nl();
          if (a.disp) addimm(i.d, a.disp, 8);
          return;
        }
        t("\tmovq %fs:0, ");
        r(i.d, 8);
        t("\n\tleaq ");
        sym(m.syms[a.sym]);
        t("@tpoff");
        if (a.disp > 0) o += '+';
        if (a.disp) n(a.disp);
        o += '(';
        r(i.d, 8);
        t("), ");
        r(i.d, 8);
        return nl();
      }
      case MLoad:
        if (i.fp) v(i.size == 4 ? "movss " : i.size == 8 ? "movsd " : i.sz == 32 && i.size == 16 ? "broadcasti128 " : i.sz == 64 && i.size == 16 ? "broadcasti32x4 " : "movups ");
        else if (i.size == 8) t("\tmovq ");
        else if (i.size == 4) t(i.sign && i.sz == 8 ? "\tmovslq " : "\tmovl ");
        else {
          t(i.sign ? "\tmovs" : "\tmovz");
          o += suf(i.size);
          o += i.sign && i.sz == 8 ? 'q' : 'l';
          o += ' ';
        }
        mem(i.mem);
        comma();
        r(i.d, i.fp ? i.sz : i.sign ? i.sz : i.size == 8 ? 8 : 4);
        return nl();
      case MStore:
        if (i.fp && !i.hasimm) v(i.size == 4 ? "movss " : i.size == 8 ? "movsd " : "movups ");
        else op("mov", i.size);
        if (i.hasimm) {
          o += '$';
          n(i.imm);
        } else
          r(i.a, i.size);
        comma();
        mem(i.mem);
        return nl();
      case MAdd:
        if (i.hasimm) {
          if (!i.imm) return narrow(i.d, i.a, i.sz);
          if (i.a == i.d) return addimm(i.d, i.imm, i.sz);
          op("lea", i.sz);
          n(i.imm);
          o += '(';
          r(i.a, 8);
        } else {
          if (i.a == i.d || i.b == i.d) {
            op("add", i.sz);
            r(i.a == i.d ? i.b : i.a, i.sz);
            comma();
            r(i.d, i.sz);
            return nl();
          }
          op("lea", i.sz);
          o += '(';
          r(i.a, 8);
          comma();
          r(i.b, 8);
        }
        t("), ");
        r(i.d, i.sz);
        return nl();
      case MAlu: {
        static const char *const Int[9] = {"add", "or", "", "", "and", "sub", "xor", "", "imul"};
        if (i.alu == AluFma) {   // vfmadd213: d = d * a + b, d tied to a, b the addend
          t("\tvfmadd213s");
          t(i.sz == 4 ? "s" : "d");
          o += ' ';
          rm(i.b, 16);   // (AT&T order: src2, src1, dest: the addend, the second mul operand, the tied dest)
          comma();
          rm(i.c, 16);
          comma();
          rm(i.d, 16);
          return nl();
        }
        if (i.alu >= AluFadd) {
          if (i.alu >= AluFxor) v(i.alu == AluFxor ? "xorps " : "andps ");
          else {
            static const char *const Fp[6] = {"add", "sub", "mul", "div", "min", "max"};
            v(Fp[i.alu - AluFadd]);
            t(fsuf(i.sz));
            o += ' ';
          }
          src(i, i.b, 16);
          comma();
          if (vex) r(i.d, 16), comma();
          r(i.d, 16);
          return nl();
        }
        if (i.alu == AluAdd && i.hasimm) return addimm(i.d, i.imm, i.sz);
        // (an and with a positive constant, which clears the high half as well)
        int sz = i.alu == AluAnd && i.hasimm && i.imm >= 0 ? 4 : i.sz;
        op(Int[i.alu], sz);
        src(i, i.b, sz);
        comma();
        r(i.d, sz);
        return nl();
      }
      case MAluMem: {
        static const char *const Int[7] = {"add", "or", "", "", "and", "sub", "xor"};
        op(Int[i.alu], i.size);
        if (i.hasimm) {
          o += '$';
          n(i.imm);
        } else
          r(i.a, i.size);
        comma();
        mem(i.mem);
        return nl();
      }
      case MShift:
        if (i.hasimm && i.alu == Shl && i.imm == 1) {
          op("add", i.sz);
          r(i.d, i.sz);
          comma();
          r(i.d, i.sz);
          return nl();
        }
        op(i.alu == Shl ? "shl" : i.alu == Shr ? "shr" : i.alu == Rol ? "rol" : "sar", i.sz);
        if (i.hasimm) {
          o += '$';
          n(i.imm);
        } else
          t("%cl");
        comma();
        r(i.d, i.sz);
        return nl();
      case MUn:
        if (i.alu == Bsf) {
          op("bsf", i.sz);
          r(i.a, i.sz);
          comma();
          r(i.d, i.sz);
          return nl();
        }
        op("neg", i.sz);
        r(i.d, i.sz);
        return nl();
      case MMulImm:
        op("imul", i.sz);
        o += '$';
        n(i.imm);
        comma();
        if (i.mem.on) mem(i.mem);
        else rm(i.a, i.sz);
        comma();
        r(i.d, i.sz);
        return nl();
      case MExt:
        if (i.size == 4) t(i.sign ? "\tmovslq " : "\tmovl ");
        else {
          t(i.sign ? "\tmovs" : "\tmovz");
          o += suf(i.size);
          o += i.sign && i.sz == 8 ? 'q' : 'l';
          o += ' ';
        }
        r(i.a, i.size);
        comma();
        r(i.d, i.sign ? i.sz : 4);
        return nl();
      case MDiv:
        if (i.sign) t(i.sz == 8 ? "\tcqto\n" : "\tcltd\n");
        else t("\txorl %edx, %edx\n");
        op(i.sign ? "idiv" : "div", i.sz);
        src(i, i.b, i.sz);
        return nl();
      case MAlloca:
        if (win) {
          if (i.hasimm) t("\tmovl $"), n(i.imm), t(", %eax\n");
          t("\tcallq ___chkstk_ms\n");
        }
        t("\tsubq ");
        if (win) t("%rax");
        else if (i.hasimm) o += '$', n(i.imm);
        else r(i.a, 8);
        t(", %rsp\n");
        if (f.outsize) {
          t("\tleaq ");
          n((f.outsize + 15) & ~15u);
          t("(%rsp), ");
        } else
          t("\tmovq %rsp, ");
        r(i.d, 8);
        return nl();
      case MMulh:
        op(i.sign ? "imul" : "mul", i.sz);
        src(i, i.b, i.sz);
        return nl();
      case MCmp: case MTest:
        if (i.fp) {
          t(i.sz == 4 ? "\tucomiss " : "\tucomisd ");
          src(i, i.b, 16);
          comma();
          r(i.a, 16);
          return nl();
        }
        op(i.op == MCmp ? "cmp" : "test", i.sz);
        src(i, i.b, i.sz);
        comma();
        if (i.memfirst) mem(i.mem);
        else rm(i.a, i.sz);
        return nl();
      case MVec: {
        if (vex) return vector(i);
        bool w = i.size == W, ps = i.size == S, fp = ps || i.size == D;
        const char *lane = w ? "d " : i.size == LaneB ? "b " : i.size == LaneH ? "w " : "q ";
        const char *name = nullptr;
        switch (i.cc) {
          case VAdd: name = fp ? "add" : "padd"; break;
          case VSub: name = fp ? "sub" : "psub"; break;
          case VMul: name = fp ? "mul" : i.size == LaneH ? "pmullw " : "pmuludq "; break;
          case VDiv: name = "div"; break;
          case VAnd: name = fp ? "and" : "pand "; break;
          case VAndn: name = fp ? "andn" : "pandn "; break;
          case VOr: name = fp ? "or" : "por "; break;
          case VXor: name = fp ? "xor" : "pxor "; break;
          case VShl: name = "psll"; break;
          case VShr: name = "psrl"; break;
          case VSar: name = "psra"; break;
          case VEq: name = "pcmpeq"; break;
          case VGt: name = "pcmpgt"; break;
          case VMulh: o += '\t', t(i.imm ? "pmulhuw " : "pmulhw "), r(i.b, 16); break;
          case VSqrt: t(ps ? "\tsqrtps " : "\tsqrtpd "), r(i.a, 16); break;
          case VRound: t(ps ? "\troundps $" : "\troundpd $"), n(i.imm), comma(), r(i.a, 16); break;
          case VFminmax: t(i.imm ? "\tmax" : "\tmin"), t(ps ? "ps " : "pd "), r(i.b, 16); break;
          case VMinmax: t("\tp"), t(Minmax[i.imm]), t(lane), r(i.b, 16); break;   // (SSE2: maxub, minub, maxsw, minsw)
          case VUnpk: t("\tpunpck"), t(Unpk[i.imm >> 4][i.imm & 15]), r(i.b, 16); break;
          case VPack: o += '\t', t(Pack[i.imm]), r(i.b, 16); break;
          case VShuf2: case VCmpf: t(i.cc == VShuf2 ? "\tshufps $" : ps ? "\tcmpps $" : "\tcmppd $"), n(i.imm), comma(), r(i.b, 16); break;
          case VCvt: o += '\t', t(Cvt[i.imm & 15]), o += ' ', r(i.a, 16); break;
          case VBcast:
            if (!fp) t(w ? "\tmovd " : "\tmovq "), r(i.a, w ? 4 : 8), comma(), r(i.d, 16), nl();
            t(w || ps ? "\tpshufd $0, " : "\tpshufd $68, ");
            r(fp ? i.a : i.d, 16);
            break;
          case VShuf:
            t("\tpshufd $"), n(i.imm), comma(), r(i.a, 16);
            break;
          case VLow:
            if (fp && i.a == i.d) return;
            t(fp ? "\tmovaps " : w ? "\tmovd " : "\tmovq ");
            r(i.a, 16), comma(), r(i.d, fp ? 16 : w ? 4 : 8);
            return nl();
          case VBits: t("\tpmovmskb "), r(i.a, 16), comma(), r(i.d, 4); return nl();
        }
        if (name) {
          o += '\t';
          t(name);
          if (fp) t(ps ? "ps " : "pd ");
          else if (o.back() != ' ') t(lane);
          if (i.hasimm) o += '$', n(i.imm);
          else r(i.b, 16);
        }
        comma();
        r(i.d, 16);
        return nl();
      }
      case MCmov:
        t("\tcmov"), t(Cond[i.cc]), o += ' ';
        src(i, i.b, i.sz);
        comma();
        r(i.d, i.sz);
        return nl();
      case MSet: {
        uint8_t cc = i.cc;
        if (cc >= CcFE) {
          t(cc == CcFE ? "\tsetnp %r11b\n\tsete " : "\tsetp %r11b\n\tsetne ");
          r(i.d, 1);
          t(cc == CcFE ? "\n\tandb %r11b, " : "\n\torb %r11b, ");
          r(i.d, 1);
          nl();
        } else {
          t("\tset");
          t(Cond[cc]);
          o += ' ';
          r(i.d, 1);
          nl();
        }
        t("\tmovzbl ");
        r(i.d, 1);
        comma();
        r(i.d, 4);
        return nl();
      }
      case MSqrt:
        if (vex) throw Error{"a square root among vectors of 32 bytes"};
        if (i.d != i.a) t("\txorps "), r(i.d, 16), comma(), r(i.d, 16), nl();   // (it would wait for what the register had)
        t(i.sz == 4 ? "\tsqrtss " : "\tsqrtsd "), src(i, i.a, 16), comma(), r(i.d, 16);
        return nl();
      case MRound:
        if (vex) throw Error{"a rounding among vectors of 32 bytes"};
        if (i.d != i.a) t("\txorps "), r(i.d, 16), comma(), r(i.d, 16), nl();
        t(i.sz == 4 ? "\troundss $" : "\troundsd $"), n(i.imm), comma(), src(i, i.a, 16), comma(), r(i.d, 16);
        return nl();
      case MCvt:
        if (vex) throw Error{"a conversion among vectors of 32 bytes"};
        if (i.fp) {
          if (i.afp) t(i.size == 4 ? "\tcvtss2sd " : "\tcvtsd2ss ");
          else {
            t("\txorps ");
            r(i.d, 16);
            comma();
            r(i.d, 16);
            t(i.sz == 4 ? "\n\tcvtsi2ss" : "\n\tcvtsi2sd");
            o += suf(i.size);
            o += ' ';
          }
        } else {
          t(i.size == 4 ? "\tcvttss2si" : "\tcvttsd2si");
          o += suf(i.sz);
          o += ' ';
        }
        src(i, i.a, i.afp ? 16 : i.size);
        comma();
        r(i.d, i.sz);
        return nl();
      case MCall: {
        const MCallInfo &c = f.calls[i.call];
        if (c.variadic && !win && !ia32) {
          t(c.nfp ? "\tmovl $" : "\txorl %eax, %eax\n");
          if (c.nfp) {
            n(c.nfp);
            t(", %eax\n");
          }
        }
        if (c.tail) epilogue(!last);
        bool site = eh && callsite(c.eh, pad);
        t(c.tail ? "\tjmp " : ia32 ? "\tcalll " : "\tcallq ");
        if (c.sym >= 0) {
          sym(m.syms[c.sym]);
          if (c.plt && !win && !apple) t("@plt");
        } else if (ia32)
          o += '*', rm(i.a, 4);
        else
          t("*%r11");
        nl();
        if (c.pop) t("\tsubl $4, %esp\n");
        if (site) mark("e", sites.back().e), t(":\n");
        if (c.tail) restore(!last);
        return;
      }
      case MXchg:   // (without a register: rare)
        for (int k = 0; k < 4; k++) {
          t(k < 2 ? "\tpush" : "\tpop"), t(q);
          rm(k & 1 ? i.a : i.d, 8);
          nl();
        }
        return;
      case MRet: case MEh: return;
      case MXadd:
        t("\tlock xadd");
        o += suf(i.sz);
        o += ' ';
        r(i.a, i.sz);
        comma();
        mem(i.mem);
        return nl();
      case MCmpxchg:
        t("\tlock cmpxchg");
        o += suf(i.sz);
        o += ' ';
        r(i.b, i.sz);
        comma();
        mem(i.mem);
        return nl();
      case MCopyBig:
        t("\tmovl $");
        n(i.imm >> 3);
        t(", %ecx\n\trep movsq\n");
        if (i.imm & 4) t("\tmovsl\n");
        if (i.imm & 2) t("\tmovsw\n");
        if (i.imm & 1) t("\tmovsb\n");
        return;
    }
    throw Error{"an instruction without a text"};
  }
  bool keep = false;   // the flags are of use behind the instruction (the allocator puts moves and constants between)
  void flags(const MBlk &b, size_t k) {
    keep = false;
    uint8_t op = b.ins[k].op;
    if (op != MImm && op != MLea && op != MTls) return;
    for (k++; k < b.ins.size(); k++) {
      op = b.ins[k].op;
      if (op == MCmov || op == MSet) keep = true;
      if (op != MMov && op != MFmov && op != MImm && op != MLea && op != MTls && op != MLoad && op != MStore && op != MXchg) return;
    }
    keep = b.jt == Jnz;
  }
  // Is the instruction Z a test of a value against 0 that the instruction before it has set the flags of?
  static uint8_t swap_signed(uint8_t cc) {
    switch (cc) {
      case CcL: return CcG;
      case CcG: return CcL;
      case CcLE: return CcGE;
      case CcGE: return CcLE;
      case CcE: return CcE;
      case CcNE: return CcNE;
      default: return 255;
    }
  }
  bool known(MBlk &b, size_t z) const {
    const MIns &i = b.ins[z], &p = b.ins[z - 1];
    /* Duplicate integer Cmp/Test separated only by flag-preserving instructions on x86-64 (e.g. cmp; sete; movzbl; cmp; je). */
    if (!ia32 && (i.op == MCmp || i.op == MTest) && !i.fp && !i.afp) {
      for (size_t k = z; k-- > 0;) {
        const MIns &x = b.ins[k];
        if (x.op == i.op && x.sz == i.sz && x.fp == i.fp && x.afp == i.afp &&
            x.hasimm == i.hasimm && x.imm == i.imm && x.a == i.a && x.b == i.b &&
            x.memfirst == i.memfirst && x.mem.on == i.mem.on &&
            (!i.mem.on || (x.mem.slot == i.mem.slot && x.mem.base == i.mem.base && x.mem.index == i.mem.index &&
                           x.mem.scale == i.mem.scale && x.mem.disp == i.mem.disp && x.mem.sym == i.mem.sym &&
                           x.mem.fcon == i.mem.fcon && x.mem.out == i.mem.out)))
          return true;
        if (x.op != MSet && x.op != MExt && x.op != MMov && x.op != MFmov && x.op != MLoad && x.op != MStore) break;
        if (x.op == MStore && i.mem.on) break;
        if (x.d > 0 && (x.d == i.a || x.d == i.b || (i.mem.on && (x.d == i.mem.base || x.d == i.mem.index)))) break;
      }
    }
    /* Sub d, y, x followed by Cmp y, x sets identical flags (ZF, SF, OF, CF), when d is another register than both: d - x is another
       comparison (`d = a - b; if (d < b)`). */
    if (i.op == MCmp && !i.fp && !i.hasimm && !i.mem.on && i.a > 0 && i.b > 0
        && p.op == MAlu && p.alu == AluSub && !p.hasimm && !p.mem.on && p.sz == i.sz && p.b == i.b && p.d != i.a && p.d != i.b) {
      if (p.a == i.a) return true;
      if (z >= 2) {
        const MIns &m = b.ins[z - 2];
        if (m.op == MMov && !m.fp && m.sz >= i.sz && m.d == p.a && m.a == i.a) return true;
      }
    }
    /* Neg x (0 - x) followed by Test x, x and a single signed Cmov: swap the signed cc. */
    if (i.op == MTest && !i.fp && i.a > 0 && i.a == i.b && !i.hasimm && !i.mem.on
        && p.op == MUn && p.alu == 0 && p.sz == i.sz && p.d > 0) {
      bool match = (p.d == i.a);
      if (!match && z >= 2) {
        const MIns &m = b.ins[z - 2];
        if (m.op == MMov && !m.fp && m.sz >= i.sz && m.d == p.d && m.a == i.a) match = true;
      }
      if (match && z + 1 < b.ins.size() && b.ins[z + 1].op == MCmov) {
        uint8_t sc = swap_signed(b.ins[z + 1].cc);
        if (sc != 255) {
          bool ok = true;
          for (size_t k = z + 2; k < b.ins.size(); k++) {
            const MIns &x = b.ins[k];
            if (x.op == MCmov || x.op == MSet) { ok = false; break; }
            if (x.op != MMov && x.op != MFmov && x.op != MImm && x.op != MLea && x.op != MTls && x.op != MLoad && x.op != MStore && x.op != MXchg)
              break;
          }
          if (ok && (z + 2 < b.ins.size() || b.jt != Jnz)) {
            b.ins[z + 1].cc = sc;
            return true;
          }
        }
      }
    }
    if (i.op != MTest || i.a <= 0 || i.a != i.b || i.hasimm || i.mem.on || p.d != i.a || p.sz != i.sz) return false;
    if (p.op == MAlu) {
      if (p.alu > AluXor) return false;
    } else if (p.op != MAdd || (p.a != p.d && p.b != p.d) || (p.hasimm && (!p.imm || p.a != p.d)) || p.mem.on)
      return false;
    if (p.op == MAlu && p.alu == AluAdd && p.hasimm && !p.imm) return false;
    // Bitwise And/Or/Xor clear OF and CF, so ZF and SF match `test x, x` for
    // all signed and equality conditions, not just E/NE.
    bool logic = p.op == MAlu && (p.alu == AluAnd || p.alu == AluOr || p.alu == AluXor);
    auto okcc = [&](uint8_t cc) {
      if (cc == CcE || cc == CcNE) return true;
      return logic && (cc == CcL || cc == CcGE || cc == CcLE || cc == CcG || cc == CcS || cc == CcNS);
    };
    for (size_t k = z + 1; k < b.ins.size(); k++) {
      const MIns &x = b.ins[k];
      if (x.op == MCmov || x.op == MSet) {
        if (!okcc(x.cc)) return false;
      } else if (x.op != MMov && x.op != MFmov && x.op != MImm && x.op != MLea && x.op != MTls && x.op != MLoad && x.op != MStore && x.op != MXchg)
        return true;
    }
    return b.jt != Jnz || okcc(b.cc);
  }
  void addimm(int d, int64_t v, int size) {
    if (!v) return;
    if (keep) {
      op("lea", size), n(v), o += '(', r(d, 8), t("), "), r(d, size);
      return nl();
    }
    if (v == 128) {
      op("sub", size);
      t("$-128");
    } else {
      op("add", size);
      o += '$';
      n(v);
    }
    comma();
    r(d, size);
    nl();
  }

  // ---- where a small loop is placed

  // About how many bytes an instruction takes; 0: not known, or one beside which the place of the loop does not matter (a call, a division).
  int bytes(const MIns &i) const {
    auto high = [](int32_t x) { return x > 0 && (isfreg(x - 1) ? x - 1 - XMM0 : x - 1) >= 8; };   // (a register that takes a prefix)
    auto fits = [](int64_t v) { return v >= -128 && v < 128; };
    int n = 0;
    if (i.mem.on) {
      const Mem &a = i.mem;
      if (a.sym >= 0 || a.fcon >= 0) n += 4;
      else if (a.slot >= 0 || a.out >= 0) n += 2;
      else n += (a.index || ((a.base - 1) & 7) == RSP) + (!a.base || !fits(a.disp) ? 4 : a.disp || ((a.base - 1) & 7) == RBP ? 1 : 0);
    }
    const bool prefix = high(i.d) || high(i.a) || high(i.b) || (i.mem.on && (high(i.mem.base) || high(i.mem.index)));
    if (i.d < 0 || i.a < 0 || i.b < 0) n++;   // (a slot's displacement)
    const int rex = prefix || i.sz == 8, im = !i.hasimm ? 0 : fits(i.imm) ? 1 : 4;
    switch (i.op) {
      case MGone: return -1;
      case MMov: return n + (i.fp || (i.d > 0 && isfreg(i.d - 1)) ? 3 + prefix : 2 + rex);
      case MImm: return n + (i.fp ? 3 : i.imm == 0 ? 2 + prefix : i.imm == (int32_t)i.imm ? 5 + prefix : 10);
      case MLea: return n + 2 + rex;
      case MLoad: return n + (i.fp ? 4 + prefix : i.size < 4 ? 3 + rex : 2 + (prefix || i.size == 8 || (i.sign && i.sz == 8)));
      case MStore: return n + (i.fp ? 4 + prefix : 2 + (prefix || i.size == 8) + (i.hasimm ? std::min<int>(i.size, 4) : 0));
      case MAlu: return n + (i.alu >= AluFadd ? 4 + prefix : i.alu == AluImul ? 3 + rex : 2 + rex + im);
      case MAluMem: return n + 2 + (prefix || i.size == 8) + im;
      case MAdd: return n + 2 + rex + (i.hasimm ? im : i.a != i.d && i.b != i.d);
      case MShift: return n + 2 + rex + (i.hasimm && i.imm != 1);
      case MUn: return n + 2 + rex;
      case MMulImm: return n + 2 + rex + (fits(i.imm) ? 1 : 4);
      case MExt: return n + (i.size == 4 ? 2 + (prefix || i.sign) : 3 + rex);
      case MCmp: case MTest: return n + (i.afp ? 3 + prefix : 2 + rex + (i.op == MTest && i.hasimm ? 4 : im));
      case MSet: return n + 6 + prefix;
      case MCmov: return n + 3 + rex;
      case MFmov: return n + 4 + rex;
      case MCvt: case MSqrt: case MRound: return n + 7 + rex;
      case MVec: return n + (i.cc == VGather ? 16 : 5) + prefix;
      default: return 0;
    }
  }
  // The bytes of the loop whose first block is ord[q], if it has no loop in it, is written in one piece and fits in a line of the
  // processor's cache; else 0. Where such a loop crosses from one line to the next, fetching it can take most of twice as long.
  int tight(size_t q) const {
    const int32_t h = ord[q];
    int n = 0;
    bool back = false;
    for (; q < ord.size() && f.blk[ord[q]].loop == h; q++) {
      const MBlk &b = f.blk[ord[q]];
      for (const MIns &i : b.ins) {
        const int k = bytes(i);
        if (!k) return 0;
        n += std::max(k, 0);
      }
      if (b.jt != Jjmp && b.jt != Jnz) return 0;
      const int32_t next = q + 1 < ord.size() ? ord[q + 1] : -1;
      n += b.jt == Jnz ? b.s1 == next || b.s2 == next ? 2 : 4 : b.s1 != next ? 2 : 0;
      back = back || b.s1 == h || b.s2 == h;
      if (n > 64) return 0;
    }
    return back ? n : 0;
  }

  void jump(const char *c, int32_t b) {
    t("\tj");
    t(c);
    o += ' ';
    lab(b);
    nl();
  }

  std::vector<std::pair<int, int32_t>> fsaves;   // Windows: as saves, of the SSE registers
  // Windows: the unwinder has the frame's base in rbp. The stack pointer that the directives speak of is a multiple of 16 below it, up to 240:
  // what the frame has, or 240, with the saved registers above it (7 and 10: 224 bytes). It may not be below the real one, as the
  // unwinder wants the frames in their order.
  int32_t sehbase() const { return std::min(frame, 240) & ~15; }
  void sehsave(const char *d, int g, int32_t off, int size) {
    if (seh) t(d), r(g + 1, size), comma(), n(sehbase() + off), nl();
  }
  void layout() {
    uint32_t low = f.outsize;   // from rsp upwards: the outgoing arguments, the objects, the saved registers
    uint32_t at = 0;
    const uint32_t up = ia32 ? 8 : 0;   // from the frame's base to a multiple of 16
    // the small objects next to the frame's base (short displacements), the largest at its far end
    std::vector<int32_t> ord;
    for (size_t k = 0; k < f.objs.size(); k++)
      if (!f.objs[k].incoming) ord.push_back((int32_t)k);
    std::stable_sort(ord.begin(), ord.end(), [&](int32_t a, int32_t b) { return f.objs[a].size < f.objs[b].size; });
    std::vector<int> cs;
    for (int g = 0; g < 16; g++)
      if (f.used & f.mc->saved & bit(g)) cs.push_back(g);
    std::vector<int> fs;   // (Windows)
    for (int g = XMM0; g < XMM0 + 16; g++)
      if (f.used & f.mc->saved & bit(g)) fs.push_back(g);
    if (!leaf) {
      for (int g : cs) saves.emplace_back(g, -(int32_t)(at += f.mc->word));
      if (!fs.empty()) at = (at + 15) & ~15u;
      for (int g : fs) fsaves.emplace_back(g, -(int32_t)(at += 16));
      if (f.guard) {   // below it the objects, and then the values: what overflows meets the guard first
        guard = -(int32_t)(at += 8);
        std::stable_sort(ord.begin(), ord.end(), [&](int32_t a, int32_t b) { return f.inner(b, a); });
      }
      for (int32_t k : ord) {
        FrameObj &x = f.objs[k];
        at = ((at + up + x.size + x.align - 1) & ~(x.align - 1)) - up;
        x.off = -(int32_t)at;
      }
      // (what is allocated later goes between the outgoing arguments and the rest: they have a multiple of 16)
      frame = (int32_t)(((at + up + (f.dynamic ? (low + 15) & ~15u : low) + 15) & ~15u) - up);
      if (ia32 && !low && !f.dynamic && at == f.mc->word * (uint32_t)saves.size()) {   // nothing to align the stack for
        bool calls = false;
        for (const MBlk &b : f.blk)
          for (const MIns &i : b.ins) calls = calls || i.op == MCall;
        if (!calls) frame = (int32_t)at;
      }
    } else {
      for (int32_t k : ord) {
        FrameObj &x = f.objs[k];
        at = (at + x.align - 1) & ~(x.align - 1);
        x.off = (int32_t)at;
        at += x.size;
      }
      at = (at + 7) & ~7u;
      for (int g : cs) saves.emplace_back(g, (int32_t)at), at += 8;
      if (!fs.empty()) at = (at + 15) & ~15u;
      for (int g : fs) fsaves.emplace_back(g, (int32_t)at), at += 16;
      frame = at ? (int32_t)(((at + 7) & ~15u) + 8) : 0;
    }
  }

  void run() {
    layout();
    // (-z: next to no padding between functions, as a C compiler's -Os; an even address, as bit 0 of a pointer to a member function says "virtual")
    begin(m.opt.optsize && !ia32 ? ".balign 2\n" : ".balign 16\n");
    if (ia32) {
      auto eight = [](uint8_t &x) { if (x == 8) x = 4; };
      for (MBlk &b : f.blk)
        for (MIns &i : b.ins) eight(i.sz), eight(i.size);
    } else if (!apple && !m.opt.nocet)
      t("\tendbr64\n");
    if (win && f.f->variadic && !leaf) {   // (to where the others are)
      static const int8_t Int[4] = {RCX, RDX, R8, R9};
      for (int k = f.vaint; k < 4; k++) t("\tmovq "), r(Int[k] + 1, 8), comma(), n(8 + 8 * k), t("(%rsp)\n");
    }
    if (ia32) t("\tpushl %ebp\n\tmovl %esp, %ebp\n");
    else if (!leaf) {
      t("\tpushq %rbp\n");
      if (seh) t("\t.seh_pushreg %rbp\n");
      if (cfi) t("\t.cfi_def_cfa_offset 16\n\t.cfi_offset %rbp, -16\n");
      t("\tmovq %rsp, %rbp\n");
      if (cfi) t("\t.cfi_def_cfa_register %rbp\n");
      if (seh) {
        if (int32_t k = sehbase()) t("\t.seh_stackalloc "), n(k), nl();
        t("\t.seh_setframe %rbp, "), n(sehbase()), nl();
      }
    }
    auto down = [&](int32_t by) {
      if (win && by >= 4096) {   // (its pages have to be touched in their order)
        bool env = false;   // (it comes in rax; the function keeps the others)
        for (const Param &p : f.f->params) env = env || p.env;
        if (env) t("\tmovq %rax, %r11\n");
        t("\tmovl $"), n(by), t(", %eax\n\tcallq ___chkstk_ms\n\tsubq %rax, %rsp\n");
        if (env) t("\tmovq %r11, %rax\n");
        return;
      }
      if (by) t("\tsub"), t(q), o += '$', n(by), comma(), r(RSP + 1, 8), nl();
    };
    if (leaf) down(frame);
    auto place = [&](const std::pair<int, int32_t> &s) { t("\t.cfi_offset "), r(s.first + 1, 8), comma(), n(s.second - 16), nl(); };
    for (auto &s : saves) {
      t(leaf ? "\tmov" : "\tpush"), t(q);
      r(s.first + 1, 8);
      if (leaf) {
        comma();
        n(s.second);
        t("(%rsp)");
      }
      nl();
      if (cfi && !apple) place(s);
      sehsave("\t.seh_savereg ", s.first, s.second, 8);
    }
    for (size_t k = saves.size(); k-- > 0 && cfi && apple;) place(saves[k]);   // (the assembler wants the lowest first)
    if (!leaf) down(frame - f.mc->word * (int32_t)saves.size());
    for (auto &s : fsaves) {
      t("\tmovaps "), r(s.first + 1, 16), comma(), n(s.second), t(leaf ? "(%rsp)\n" : "(%rbp)\n");
      sehsave("\t.seh_savexmm ", s.first, s.second, 16);
    }
    if (seh) t("\t.seh_endprologue\n");
    if (f.guard) t("\tmovq %fs:40, %r11\n\tmovq %r11, "), n(guard), t("(%rbp)\n");
    if (f.vaobj >= 0) {   // (%al: whether there are any in the SSE registers)
      static const int8_t Int[6] = {RDI, RSI, RDX, RCX, R8, R9};
      int32_t at = f.objs[f.vaobj].off;
      for (int k = f.vaint; k < 6; k++) t("\tmovq "), r(Int[k] + 1, 8), comma(), n(at + 8 * k), t("(%rbp)\n");
      if (f.vafp < 8 && !m.opt.nofp) {
        t("\ttestb %al, %al\n\tje "), local("Lxva"), n(label), nl();
        for (int k = f.vafp; k < 8; k++) t("\tmovaps "), r(XMM0 + k + 1, 16), comma(), n(at + 48 + 16 * k), t("(%rbp)\n");
        local("Lxva"), n(label), t(":\n");
      }
    }
    blocks();
    bool shared = false;
    for (size_t q = 0; q < ord.size(); q++) {
      int32_t k = ord[q];
      MBlk &b = f.blk[k];
      int32_t next = q + 1 < ord.size() ? ord[q + 1] : -1;
      if (reached[k]) {
        if (b.loop == k && !m.opt.code16 && !m.opt.optsize) {
          // (to the next line only from where it would cross into it)
          if (int z = ia32 ? 0 : tight(q); z > 16) t(".p2align 6,,"), n(z - 1), nl();
          t(".p2align 4\n");
        }
        lab(k);
        t(":\n");
      }
      if (b.pad >= 0) mark("p", k), t(":\n");
      pad = b.eh;
      vex = b.wide;
      bool last = next < 0;
      for (size_t z = 0; z < b.ins.size(); z++) {
        line(b.ins[z].loc);
        if (z && known(b, z)) continue;
        flags(b, z);
        ins(b.ins[z], last);
      }
      keep = false;
      line(b.loc);
      if (b.zero) t("\tvzeroupper\n");
      switch (b.jt) {
        case Jjmp:
          if (b.s1 == next) break;
          if (f.blk[b.s1].ins.empty() && f.blk[b.s1].jt == Jhlt) t("\tud2\n");
          else jump("mp", b.s1);
          break;
        case Jnz: {
          uint8_t cc = b.cc;
          int32_t x = b.s1, y = b.s2;
          if (cc >= CcFE) {
            if (cc == CcFNE) std::swap(x, y);   // equal and ordered: to x
            jump("ne", y);
            jump("p", y);
            if (x != next) jump("mp", x);
            break;
          }
          if (x == next) std::swap(x, y), cc = invert(cc);
          jump(Cond[cc], x);
          if (y != next) jump("mp", y);
          break;
        }
        case Jtab: {
          int tl = tablelabel++;
          t("\tcmpl $");
          n((int64_t)b.tab.size());
          comma();
          r(b.jreg, 4);
          nl();
          jump("ae", b.s1);
          if (ia32) {
            t("\tjmp *.Lxjt"), n(label), o += '_', n(tl), t("(, "), r(b.jreg, 4), t(", 4)\n");
            jumptables += ".p2align 2\n.Lxjt" + std::to_string(label) + "_" + std::to_string(tl) + ":\n";
            for (int32_t x : b.tab) jumptables += "\t.int .Lxbb" + std::to_string(label + x) + "\n";
            break;
          }
          t("\tleaq "), local("Lxjt");
          n(label);
          o += '_';
          n(tl);
          t("(%rip), %r11\n\tjmpq *(%r11, ");
          r(b.jreg, 8);
          t(", 8)\n");
          Text save;
          save.swap(o);
          t(".p2align 3\n"), local("Lxjt");
          n(label);
          o += '_';
          n(tl);
          t(":\n");
          for (int32_t x : b.tab) {
            t("\t.quad ");
            lab(x);
            nl();
          }
          jumptables.append(o.data(), o.size());
          o.swap(save);
          break;
        }
        case Jret:
          if (b.tail) break;
          if (pops()) {   // (long enough to have it once)
            if (shared) {
              t("\tjmp "), local("Lxret"), n(label), nl();
              break;
            }
            shared = true;
            local("Lxret"), n(label), t(":\n");
          }
          epilogue(!last);
          t(f.pop ? "\tret $4\n" : "\tret\n");
          restore(!last);
          break;
        case Jhlt: t("\tud2\n"); break;
      }
    }
    finish();
  }
};

}  // namespace

void x64_emit(const Module &m, MFn &f, std::string &out, int label, std::vector<std::string> &refs) { X64Emit(m, f, out, refs, label).run(); }

void emit(const Module &m, MFn &f, std::string &out, int &labels, std::vector<std::string> &refs) {
  int64_t all = f.outsize;   // (an offset has 32 bits)
  for (const FrameObj &x : f.objs) all += x.size + x.align;
  if (all > 0x7fff0000) throw Error{"a frame of 2 GB or more"};
  (f.mc->arch == A64 ? a64_emit : f.mc->arch == R64 ? r64_emit : f.mc->arch == CK ? csky_emit : f.mc->arch == MP ? mips_emit : x64_emit)(m, f, out, labels, refs);
  labels += (int)f.blk.size();
}

// DW.ref.NAME: a pointer to NAME that the tables reach relative to themselves.
void emit_ref(const std::string &s, std::string &out, const Options &opt) {
  std::string d = dwref(s), in = s[0] == '"' ? "\".data.rel.local." + d.substr(1) : ".data.rel.local." + d;
  const bool w = opt.words();
  out += "\t.hidden " + d + "\n\t.weak " + d + "\n\t.section " + in + ",\"awG\",@progbits," + d + ",comdat\n\t.p2align " + (w ? "2" : "3") + "\n\t.type " + d +
         ", @object\n\t.size " + d + (w ? ", 4\n" : ", 8\n") + d + (w ? ":\n\t.long " : ":\n\t.quad ") + s + "\n\t.text\n";
}

void emit_pool(const Pool &pool, std::string &out, const Options &opt) {
  const bool apple = opt.apple;
  if (pool.v.empty()) return;
  out += "/* floating point constants */\n";
  if (!apple) out += opt.win ? ".section .rdata,\"dr\"\n" : ".section .rodata\n";
  for (int size : {16, 8, 4}) {
    bool any = false;
    for (size_t i = 0; i < pool.v.size(); i++) {
      if (pool.v[i].second != size) continue;
      if (!any && apple) out += size == 16 ? ".section __TEXT,__literal16,16byte_literals\n" : size == 8 ? ".section __TEXT,__literal8,8byte_literals\n" : ".section __TEXT,__literal4,4byte_literals\n";
      if (!any) out += size == 16 ? ".p2align 4\n" : size == 8 ? ".p2align 3\n" : ".p2align 2\n";
      any = true;
      out += (apple ? "Lxfp" : ".Lxfp") + std::to_string(i) + ":\n";
      if (size == 4) out += "\t.int " + std::to_string((int32_t)pool.v[i].first) + "\n";
      else out += "\t.quad " + std::to_string(pool.v[i].first) + "\n";
      if (size == 16) out += "\t.quad " + std::to_string(pool.v[i].high) + "\n";
    }
  }
}

}  // namespace cg

