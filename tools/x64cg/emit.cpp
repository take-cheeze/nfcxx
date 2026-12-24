// The text of a function, as QBE writes it (the AT&T syntax that scripts/pathb-ssa-build and tools/qbe-as read).
#include <algorithm>

#include "ir.h"

namespace x64cg {

namespace {

const char *const Names[16][4] = {
    {"al", "ax", "eax", "rax"},     {"cl", "cx", "ecx", "rcx"},     {"dl", "dx", "edx", "rdx"},     {"bl", "bx", "ebx", "rbx"},
    {"spl", "sp", "esp", "rsp"},    {"bpl", "bp", "ebp", "rbp"},    {"sil", "si", "esi", "rsi"},    {"dil", "di", "edi", "rdi"},
    {"r8b", "r8w", "r8d", "r8"},    {"r9b", "r9w", "r9d", "r9"},    {"r10b", "r10w", "r10d", "r10"}, {"r11b", "r11w", "r11d", "r11"},
    {"r12b", "r12w", "r12d", "r12"}, {"r13b", "r13w", "r13d", "r13"}, {"r14b", "r14w", "r14d", "r14"}, {"r15b", "r15w", "r15d", "r15"}};
const char *const Cond[16] = {"o", "no", "b", "ae", "e", "ne", "be", "a", "s", "ns", "p", "np", "l", "ge", "le", "g"};

struct Emit {
  const Module &m;
  MFn &f;
  std::string &o;
  std::vector<std::string> &refs;
  int label;                 // the number of the first block's label
  bool leaf;
  int32_t frame = 0;         // what is subtracted from rsp
  std::vector<std::pair<int, int32_t>> saves;   // callee-saved registers and their places
  Emit(const Module &mod, MFn &fn, std::string &s, std::vector<std::string> &rf, int l) : m(mod), f(fn), o(s), refs(rf), label(l), leaf(fn.f->leaf) {}

  void t(const char *s) { o += s; }
  void n(int64_t v) {
    char b[24];
    char *p = b + 24;
    uint64_t u = v < 0 ? 0 - (uint64_t)v : (uint64_t)v;
    do *--p = (char)('0' + u % 10);
    while (u /= 10);
    if (v < 0) *--p = '-';
    o.append(p, (size_t)(b + 24 - p));
  }
  void r(int g, int size) {   // a register + 1
    g--;
    o += '%';
    if (g >= 16) {
      t("xmm");
      n(g - 16);
    } else
      t(Names[g][size == 1 ? 0 : size == 2 ? 1 : size == 4 ? 2 : 3]);
  }
  static char suf(int size) { return size == 1 ? 'b' : size == 2 ? 'w' : size == 4 ? 'l' : 'q'; }
  static const char *fsuf(int size) { return size == 4 ? "ss" : "sd"; }
  void place(int32_t obj, int64_t disp) {
    const FrameObj &x = f.objs[obj];
    int64_t d = disp + x.off;
    if (x.incoming) d += leaf ? frame + 8 : 16;
    if (d) n(d);
    t(leaf ? "(%rsp" : "(%rbp");
  }
  void mem(const Mem &a) {
    if (a.fcon >= 0) {
      t(".Lxfp");
      n(a.fcon);
      t("(%rip)");
      return;
    }
    if (a.sym >= 0) {
      o += m.syms[a.sym];
      if (a.disp) {
        if (a.disp > 0) o += '+';
        n(a.disp);
      }
      t("(%rip)");
      return;
    }
    if (a.out >= 0) {
      if (a.out + a.disp) n(a.out + a.disp);
      t("(%rsp");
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
  void comma() { t(", "); }
  void nl() { o += '\n'; }
  void move(int d, int s, int size) {
    if (d == s) return;
    if (d > 16) {
      t("\tmovaps ");
      r(s, 16);
      comma();
      r(d, 16);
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
    if (d != s || size != 4) return move(d, s, size);
    t("\tmovl ");
    r(s, 4);
    comma();
    r(d, 4);
    nl();
  }

  // (the saved registers are next to the frame's base, where pushes put them; pops are shorter from two on)
  bool pops() const { return !leaf && !f.dynamic && saves.size() > 1; }
  int guards = 0;
  int32_t guard = 0;   // where the guard word is
  void epilogue(bool state) {
    bool cfi = m.opt.unwind && !leaf;
    if (f.guard) {   // (r11 has no part of a result)
      std::string l = ".Lxsg" + std::to_string(label) + "_" + std::to_string(guards++);
      t("\tmovq "), n(guard), t("(%rbp), %r11\n\tsubq %fs:40, %r11\n\tje "), o += l;
      t("\n\tandq $-16, %rsp\n\tcallq __stack_chk_fail"), t(m.opt.pic ? "@plt\n\tud2\n" : "\n\tud2\n");
      o += l, t(":\n");
    }
    if (cfi && state) t("\t.cfi_remember_state\n");
    if (pops()) {
      if (int32_t k = frame - 8 * (int32_t)saves.size()) t("\taddq $"), n(k), t(", %rsp\n");
      for (size_t k = saves.size(); k-- > 0;) t("\tpopq "), r(saves[k].first + 1, 8), nl();
      t("\tpopq %rbp\n");
      if (cfi) t("\t.cfi_def_cfa %rsp, 8\n");
      return;
    }
    for (auto &s : saves) {
      t("\tmovq ");
      n(s.second);
      t(leaf ? "(%rsp), " : "(%rbp), ");
      r(s.first + 1, 8);
      nl();
    }
    if (!leaf) t("\tleave\n");
    else if (frame) {
      t("\taddq $");
      n(frame);
      t(", %rsp\n");
    }
    if (cfi) t("\t.cfi_def_cfa %rsp, 8\n");
  }
  void restore(bool state) {
    if (m.opt.unwind && !leaf && state) t("\t.cfi_restore_state\n");
  }

  int32_t loc = 0;   // the line that the text is at
  void line(int32_t l) {
    if (!l || l == loc) return;
    loc = l;
    t("\t.loc ");
    n(f.f->file);
    o += ' ';
    n(f.f->locs[l].first);
    if (f.f->locs[l].second) o += ' ', n(f.f->locs[l].second);
    nl();
  }

  void ins(const MIns &i, bool last) {
    switch (i.op) {
      case MMov: return move(i.d, i.a, i.sz);
      case MFmov:
        t(i.sz == 8 ? "\tmovq " : "\tmovd ");
        r(i.a, i.sz);
        comma();
        r(i.d, i.sz);
        return nl();
      case MImm:
        if (i.fp) {
          t("\txorps ");
          r(i.d, 16);
          comma();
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
        if (i.sz == 4 || (i.imm > 0 && i.imm <= 0xffffffffll)) {
          t("\tmovl $");
          n(i.imm);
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
        if (a.sym >= 0 && m.opt.abs) {
          t("\tmovq $");
          o += m.syms[a.sym];
          if (a.disp > 0) o += '+';
          if (a.disp) n(a.disp);
          comma();
          r(i.d, 8);
          return nl();
        }
        if (a.sym >= 0 && a.thread) {
          t("\tmovq ");
          o += m.syms[a.sym];
          t("@GOTPCREL(%rip), ");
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
        if (a.thread) {
          t("\tmovq ");
          o += m.syms[a.sym];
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
        o += m.syms[a.sym];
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
        if (i.fp) t(i.size == 4 ? "\tmovss " : i.size == 8 ? "\tmovsd " : "\tmovups ");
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
        r(i.d, i.sign ? i.sz : i.size == 8 ? 8 : 4);
        return nl();
      case MStore:
        if (i.fp && !i.hasimm) t(i.size == 4 ? "\tmovss " : i.size == 8 ? "\tmovsd " : "\tmovups ");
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
        if (i.alu >= AluFadd) {
          if (i.alu >= AluFxor) t(i.alu == AluFxor ? "\txorps " : "\tandps ");
          else {
            static const char *const Fp[4] = {"add", "sub", "mul", "div"};
            o += '\t';
            t(Fp[i.alu - AluFadd]);
            t(fsuf(i.sz));
            o += ' ';
          }
          src(i, i.b, 16);
          comma();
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
        op(i.alu == Shl ? "shl" : i.alu == Shr ? "shr" : "sar", i.sz);
        if (i.hasimm) {
          o += '$';
          n(i.imm);
        } else
          t("%cl");
        comma();
        r(i.d, i.sz);
        return nl();
      case MUn:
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
        t("\tsubq ");
        if (i.hasimm) o += '$', n(i.imm);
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
        bool w = i.size == W, ps = i.size == S, fp = isfp(i.size);
        const char *q = w ? "d " : "q ";
        const char *name = nullptr;
        switch (i.cc) {
          case VAdd: name = fp ? "add" : "padd"; break;
          case VSub: name = fp ? "sub" : "psub"; break;
          case VMul: name = fp ? "mul" : "pmulu"; break;
          case VDiv: name = "div"; break;
          case VAnd: name = fp ? "and" : "pand "; break;
          case VAndn: name = fp ? "andn" : "pandn "; break;
          case VOr: name = fp ? "or" : "por "; break;
          case VXor: name = fp ? "xor" : "pxor "; break;
          case VShl: name = "psll"; break;
          case VShr: name = "psrl"; break;
          case VSar: name = "psra"; break;
          case VEq: name = "pcmpeqd "; break;
          case VGt: name = "pcmpgtd "; break;
          case VUnpk: name = "punpckldq "; break;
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
        }
        if (name) {
          o += '\t';
          t(name);
          if (fp) t(ps ? "ps " : "pd ");
          else if (i.cc == VMul) t("dq ");
          else if (o.back() != ' ') t(q);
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
      case MCvt:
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
        if (c.variadic) {
          t(c.nfp ? "\tmovl $" : "\txorl %eax, %eax\n");
          if (c.nfp) {
            n(c.nfp);
            t(", %eax\n");
          }
        }
        if (c.tail) epilogue(!last);
        bool site = eh && callsite(c.eh, pad);
        t(c.tail ? "\tjmp " : "\tcallq ");
        if (c.sym >= 0) {
          o += m.syms[c.sym];
          if (c.plt) t("@plt");
        } else
          t("*%r11");
        nl();
        if (site) mark("e", sites.back().e), t(":\n");
        if (c.tail) restore(!last);
        return;
      }
      case MXchg:   // (without a register: rare)
        for (int k = 0; k < 4; k++) {
          t(k < 2 ? "\tpushq " : "\tpopq ");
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
  static bool known(const MBlk &b, size_t z) {
    const MIns &i = b.ins[z], &p = b.ins[z - 1];
    if (i.op != MTest || i.a <= 0 || i.a != i.b || i.hasimm || i.mem.on || p.d != i.a || p.sz != i.sz) return false;
    if (p.op == MAlu) {
      if (p.alu > AluXor) return false;
    } else if (p.op != MAdd || (p.a != p.d && p.b != p.d) || (p.hasimm && (!p.imm || p.a != p.d)) || p.mem.on)
      return false;
    if (p.op == MAlu && p.alu == AluAdd && p.hasimm && !p.imm) return false;
    auto zero = [](uint8_t cc) { return cc == CcE || cc == CcNE; };
    for (size_t k = z + 1; k < b.ins.size(); k++) {
      const MIns &x = b.ins[k];
      if (x.op == MCmov || x.op == MSet) {
        if (!zero(x.cc)) return false;
      } else if (x.op != MMov && x.op != MFmov && x.op != MImm && x.op != MLea && x.op != MTls && x.op != MLoad && x.op != MStore && x.op != MXchg)
        return true;
    }
    return b.jt != Jnz || zero(b.cc);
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

  // ---- the exception tables: the Itanium C++ ABI's, as QBE writes them (3rd/qbe/emit.c), with labels .Lxeh... of the function's
  // number, which is the label of its first block

  struct Site {
    int32_t b, e;            // the labels of its start and end
    int32_t pad;             // the landing pad's block, or -1
  };
  std::vector<Site> sites;
  bool eh = false, gap = false;   // gap: a call that is in no site came since the last one
  int32_t pad = -1;               // of the block's last call
  int32_t nmark = 0;

  void mark(const char *k, int32_t i = -1) {
    t(".Lxeh");
    t(k);
    n(label);
    if (i >= 0) o += '_', n(i);
  }
  bool callsite(uint8_t kind, int32_t p) {
    if (kind == EhNever) return false;
    if (kind == EhTerm) {
      gap = true;
      return false;
    }
    if (kind != EhPad) p = -1;
    // (the instructions between two calls throw nothing: one site for both)
    if (!sites.empty() && !gap && sites.back().pad == p) {
      sites.back().e = nmark++;
      return true;
    }
    gap = false;
    mark("b", nmark);
    t(":\n");
    sites.push_back({nmark, nmark, p});
    nmark++;
    return true;
  }
  void leb(const char *k, int32_t i, const char *k2, int32_t j, const char *more = "") {
    t("\t.uleb128 ");
    mark(k, i);
    o += '-';
    mark(k2, j);
    t(more);
    nl();
  }
  void num(const char *d, int64_t v) {
    t(d);
    n(v);
    nl();
  }
  void ref(const std::string &s) {
    if (std::find(refs.begin(), refs.end(), s) == refs.end()) refs.push_back(s);
  }
  void tables() {
    const Fn &fn = *f.f;
    std::vector<int32_t> pads;   // Fn::pads, of the sites
    bool specs = !fn.ehspec.empty();
    for (const Site &s : sites) {
      if (s.pad < 0) continue;
      int32_t p = f.blk[s.pad].pad;
      if (std::find(pads.begin(), pads.end(), p) != pads.end()) continue;
      pads.push_back(p);
      specs = specs || !fn.pads[p].specs.empty();
    }
    bool types = fn.ehty.size() > 1 || specs;
    auto acts = [&](const Pad &p) { return p.act.size() + (p.specs.empty() && !fn.ehspec.empty() ? 1 : 0); };
    t("\t.section .gcc_except_table,\"a\",@progbits\n\t.p2align 2\n");
    mark("L");
    t(":\n\t.byte 0xff\n");           // no LPStart: the pads are offsets from the function
    if (types) {
      t("\t.byte 0x9b\n");            // the types: indirect, pcrel, sdata4
      leb("T", -1, "Tb", -1);
      mark("Tb");
      t(":\n");
    } else
      t("\t.byte 0xff\n");
    t("\t.byte 0x01\n");              // the call sites: uleb128
    leb("Ce", -1, "Cb", -1);
    mark("Cb");
    t(":\n");
    for (const Site &s : sites) {
      leb("b", s.b, "s", -1);
      leb("e", s.e, "b", s.b);
      if (s.pad < 0) {
        t("\t.uleb128 0\n\t.uleb128 0\n");
        continue;
      }
      leb("p", s.pad, "s", -1);
      int32_t p = f.blk[s.pad].pad;
      if (acts(fn.pads[p])) leb("A", p, "At", -1, "+1");
      else t("\t.uleb128 0\n");
    }
    mark("Ce");
    t(":\n");
    mark("At");
    t(":\n");
    // the actions of each pad, a record each, the next one behind it: its clauses and filters, the function's filter, the cleanup
    for (int32_t k : pads) {
      const Pad &p = fn.pads[k];
      size_t na = acts(p), all = na + (p.clean ? 1 : 0);
      if (!na) continue;
      mark("A", k);
      t(":\n");
      for (size_t i = 0; i < na; i++) {
        if (i < p.act.size() && p.act[i] < 0) {   // (the offset of its list behind the types, negative, less 1)
          if ((size_t)-p.act[i] > p.specs.size()) throw Error{"an exception specification that is not there"};
          t("\t.sleb128 ");
          mark("T");
          o += '-';
          speclabel(k, -p.act[i]);
          t("-1\n");
        } else
          num("\t.sleb128 ", i < p.act.size() ? p.act[i] : -1);
        t(i + 1 < all ? "\t.sleb128 1\n" : "\t.sleb128 0\n");
      }
      if (p.clean) t("\t.sleb128 0\n\t.sleb128 0\n");
    }
    if (types) {
      t("\t.p2align 2\n");
      for (size_t i = fn.ehty.size(); i-- > 1;) {   // type id N is the N-th before the label
        if (fn.ehty[i].empty()) {
          t("\t.long 0\n");
          continue;
        }
        ref(fn.ehty[i]);
        t("\t.long DW.ref.");
        o += fn.ehty[i];
        t("-.\n");
      }
      mark("T");
      t(":\n");
      if (!fn.ehspec.empty()) {
        for (int32_t x : fn.ehspec) num("\t.uleb128 ", x);
        t("\t.uleb128 0\n");
      }
      for (int32_t k : pads)
        for (size_t j = 0; j < fn.pads[k].specs.size(); j++) {
          speclabel(k, (int32_t)j + 1);
          t(":\n");
          for (int32_t x : fn.pads[k].specs[j]) num("\t.uleb128 ", x);
          t("\t.uleb128 0\n");
        }
    }
    t("\t.text\n");
    ref("__gxx_personality_v0");
  }
  void speclabel(int32_t k, int32_t j) {
    mark("S", k);
    o += '_';
    n(j);
  }

  std::vector<int32_t> thread;   // where a jump to a block ends up
  int32_t target(int32_t b) {
    int32_t to = b;
    for (int k = 0; k < 64; k++) {
      const MBlk &x = f.blk[to];
      if (!x.ins.empty() || x.jt != Jjmp || x.pad >= 0) return to;
      to = x.s1;
    }
    return b;   // (a loop of nothing, or a chain that long)
  }
  void lab(int32_t b) {
    t(".Lxbb");
    n(label + b);
  }
  void jump(const char *c, int32_t b) {
    t("\tj");
    t(c);
    o += ' ';
    lab(b);
    nl();
  }

  void layout() {
    uint32_t low = f.outsize;   // from rsp upwards: the outgoing arguments, the objects, the saved registers
    uint32_t at = 0;
    // the small objects next to the frame's base (short displacements), the largest at its far end
    std::vector<int32_t> ord;
    for (size_t k = 0; k < f.objs.size(); k++)
      if (!f.objs[k].incoming) ord.push_back((int32_t)k);
    std::stable_sort(ord.begin(), ord.end(), [&](int32_t a, int32_t b) { return f.objs[a].size < f.objs[b].size; });
    std::vector<int> cs;
    for (int g = 0; g < 16; g++)
      if (f.used & CalleeSaved & bit(g)) cs.push_back(g);
    if (!leaf) {
      for (int g : cs) saves.emplace_back(g, -(int32_t)(at += 8));
      if (f.guard) {   // below it the objects, the largest first, and then the values: what overflows meets the guard first
        guard = -(int32_t)(at += 8);
        std::stable_sort(ord.begin(), ord.end(), [&](int32_t a, int32_t b) {
          bool la = (size_t)a < f.locals, lb = (size_t)b < f.locals;
          return la != lb ? la : la && f.objs[a].size > f.objs[b].size;
        });
      }
      for (int32_t k : ord) {
        FrameObj &x = f.objs[k];
        at = (at + x.size + x.align - 1) & ~(x.align - 1);
        x.off = -(int32_t)at;
      }
      // (what is allocated later goes between the outgoing arguments and the rest: they have a multiple of 16)
      frame = (int32_t)((at + (f.dynamic ? (low + 15) & ~15u : low) + 15) & ~15u);
    } else {
      for (int32_t k : ord) {
        FrameObj &x = f.objs[k];
        at = (at + x.align - 1) & ~(x.align - 1);
        x.off = (int32_t)at;
        at += x.size;
      }
      at = (at + 7) & ~7u;
      for (int g : cs) saves.emplace_back(g, (int32_t)at), at += 8;
      frame = at ? (int32_t)(((at + 7) & ~15u) + 8) : 0;
    }
  }

  void run() {
    const Fn &fn = *f.f;
    layout();
    if (!fn.sec.empty()) {
      t(".section ");
      o += fn.sec;
      if (!fn.secflags.empty()) o += ',', o += fn.secflags;
      nl();
    } else
      t(".text\n");
    t(".balign 16\n");
    if (fn.exported) t(".globl "), o += fn.name, nl();
    o += fn.name;
    t(":\n");
    bool cfi = m.opt.unwind && !leaf;
    if (cfi) t("\t.cfi_startproc\n");
    if (fn.ehtab && !leaf) {
      if (!cfi) throw Refuse{"exception tables without unwind tables"};
      eh = fn.ehnoexc || !fn.ehspec.empty();
      for (const MBlk &b : f.blk) eh = eh || b.eh >= 0;
      for (const MCallInfo &c : f.calls) eh = eh || c.eh == EhTerm;
    }
    if (eh) {
      mark("s");
      t(":\n\t.cfi_personality 0x9b, DW.ref.__gxx_personality_v0\n\t.cfi_lsda 0x1b, ");
      mark("L");
      nl();
    }
    t("\tendbr64\n");
    if (!leaf) {
      t("\tpushq %rbp\n");
      if (cfi) t("\t.cfi_def_cfa_offset 16\n\t.cfi_offset %rbp, -16\n");
      t("\tmovq %rsp, %rbp\n");
      if (cfi) t("\t.cfi_def_cfa_register %rbp\n");
    }
    auto down = [&](int32_t by) {
      if (by) t("\tsubq $"), n(by), t(", %rsp\n");
    };
    if (leaf) down(frame);
    for (auto &s : saves) {
      t(leaf ? "\tmovq " : "\tpushq ");
      r(s.first + 1, 8);
      if (leaf) {
        comma();
        n(s.second);
        t("(%rsp)");
      }
      nl();
      if (cfi) {
        t("\t.cfi_offset ");
        r(s.first + 1, 8);
        comma();
        n(s.second - 16);
        nl();
      }
    }
    if (!leaf) down(frame - 8 * (int32_t)saves.size());
    if (f.guard) t("\tmovq %fs:40, %r11\n\tmovq %r11, "), n(guard), t("(%rbp)\n");
    if (f.vaobj >= 0) {   // (%al: whether there are any in the SSE registers)
      static const int8_t Int[6] = {RDI, RSI, RDX, RCX, R8, R9};
      int32_t at = f.objs[f.vaobj].off;
      for (int k = f.vaint; k < 6; k++) t("\tmovq "), r(Int[k] + 1, 8), comma(), n(at + 8 * k), t("(%rbp)\n");
      if (f.vafp < 8 && !m.opt.nofp) {
        t("\ttestb %al, %al\n\tje .Lxva"), n(label), nl();
        for (int k = f.vafp; k < 8; k++) t("\tmovaps "), r(XMM0 + k + 1, 16), comma(), n(at + 48 + 16 * k), t("(%rbp)\n");
        t(".Lxva"), n(label), t(":\n");
      }
    }
    // the blocks that jumps reach
    size_t nb = f.blk.size();
    std::vector<char> ref(nb, 0), skip(nb, 0);
    for (size_t k = 1; k < nb; k++) skip[k] = target((int32_t)k) != (int32_t)k;
    for (size_t k = 0; k < nb; k++) {
      MBlk &b = f.blk[k];
      if (b.s1 >= 0) b.s1 = target(b.s1);
      if (b.s2 >= 0) b.s2 = target(b.s2);
      for (int32_t &x : b.tab) x = target(x);
    }
    std::vector<int32_t> ord;
    for (int32_t k : f.layout)
      if (!skip[k] || k == 0) ord.push_back(k);
    for (size_t q = 0; q < ord.size(); q++) {
      MBlk &b = f.blk[ord[q]];
      int32_t next = q + 1 < ord.size() ? ord[q + 1] : -1;
      if (b.jt == Jnz && b.s1 == b.s2) b.jt = Jjmp;
      if (b.jt == Jjmp && b.s1 != next) ref[b.s1] = 1;
      if (b.jt == Jnz) {
        if (b.cc >= CcFE) ref[b.s1] = ref[b.s2] = 1;
        else {
          if (b.s1 != next) ref[b.s1] = 1;
          if (b.s2 != next) ref[b.s2] = 1;
        }
      }
      if (b.jt == Jtab) {
        ref[b.s1] = 1;
        for (int32_t x : b.tab) ref[x] = 1;
      }
    }
    std::string tables;
    bool shared = false;
    for (size_t q = 0; q < ord.size(); q++) {
      int32_t k = ord[q];
      MBlk &b = f.blk[k];
      int32_t next = q + 1 < ord.size() ? ord[q + 1] : -1;
      if (ref[k]) {
        if (b.loop == k) t(".p2align 4\n");
        lab(k);
        t(":\n");
      }
      if (b.pad >= 0) mark("p", k), t(":\n");
      pad = b.eh;
      bool last = next < 0;
      for (size_t z = 0; z < b.ins.size(); z++) {
        line(b.ins[z].loc);
        if (z && known(b, z)) continue;
        flags(b, z);
        ins(b.ins[z], last);
      }
      keep = false;
      line(b.loc);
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
          t("\tleaq .Lxjt");
          n(label);
          o += '_';
          n(tl);
          t("(%rip), %r11\n\tjmpq *(%r11, ");
          r(b.jreg, 8);
          t(", 8)\n");
          std::string save;
          save.swap(o);
          t(".p2align 3\n.Lxjt");
          n(label);
          o += '_';
          n(tl);
          t(":\n");
          for (int32_t x : b.tab) {
            t("\t.quad ");
            lab(x);
            nl();
          }
          tables += o;
          o.swap(save);
          break;
        }
        case Jret:
          if (b.tail) break;
          if (pops()) {   // (long enough to have it once)
            if (shared) {
              t("\tjmp .Lxret"), n(label), nl();
              break;
            }
            shared = true;
            t(".Lxret"), n(label), t(":\n");
          }
          epilogue(!last);
          t("\tret\n");
          restore(!last);
          break;
        case Jhlt: t("\tud2\n"); break;
      }
    }
    if (cfi) t("\t.cfi_endproc\n");
    t(".type "), o += fn.name, t(", @function\n");
    t(".size "), o += fn.name, t(", .-"), o += fn.name, nl();
    if (!tables.empty()) t("\t.section .data.rel.ro,\"aw\"\n"), o += tables, t("\t.text\n");
    if (eh) this->tables();
    t("/* end function "), o += fn.name, t(" */\n\n");
  }
  int tablelabel = 0;
};

}  // namespace

void emit(const Module &m, MFn &f, std::string &out, int &labels, std::vector<std::string> &refs) {
  Emit e(m, f, out, refs, labels);
  e.run();
  labels += (int)f.blk.size();
}

// DW.ref.NAME: a pointer to NAME that the tables reach relative to themselves.
void emit_ref(const std::string &s, std::string &out) {
  std::string d = "DW.ref." + s;
  out += "\t.hidden " + d + "\n\t.weak " + d + "\n\t.section .data.rel.local." + d + ",\"awG\",@progbits," + d + ",comdat\n\t.p2align 3\n\t.type " + d +
         ", @object\n\t.size " + d + ", 8\n" + d + ":\n\t.quad " + s + "\n\t.text\n";
}

void emit_pool(const Pool &pool, std::string &out) {
  if (pool.v.empty()) return;
  out += "/* floating point constants */\n.section .rodata\n";
  for (int size : {16, 8, 4}) {
    bool any = false;
    for (size_t i = 0; i < pool.v.size(); i++) {
      if (pool.v[i].second != size) continue;
      if (!any) out += size == 16 ? ".p2align 4\n" : size == 8 ? ".p2align 3\n" : ".p2align 2\n";
      any = true;
      out += ".Lxfp" + std::to_string(i) + ":\n";
      if (size == 4) out += "\t.int " + std::to_string((int32_t)pool.v[i].first) + "\n";
      else out += "\t.quad " + std::to_string(pool.v[i].first) + "\n";
      if (size == 16) out += "\t.quad " + std::to_string(pool.v[i].high) + "\n";
    }
  }
}

}  // namespace x64cg
