// The text of a function for arm64 (what GNU as and tools/qbe-as read). x17 is this file's own: the addresses and numbers that an
// instruction has no room for.
#include <cstdio>
#include <cstring>

#include "a64.h"
#include "emit.h"

namespace cg {

namespace {

using namespace a64;

const char *const Cond[14] = {"eq", "ne", "hs", "lo", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le"};
constexpr int Scratch = 17, SP = 31;   // (31 here is always sp; the zero register is register 0, "none")

struct A64Emit : Emit {
  using Emit::Emit;
  void r(int g, int size) {   // a register + 1, or 0: zero
    if (!g) return t(size == 8 ? "xzr" : "wzr");
    g--;
    if (isfreg(g)) {
      o += size == 16 ? 'q' : size == 8 ? 'd' : size == 4 ? 's' : size == 2 ? 'h' : 'b';
      return n(g - V0);
    }
    if (g == SP) return t("sp");
    o += size == 8 ? 'x' : 'w';
    n(g);
  }
  void op(const char *s) {
    o += '\t';
    t(s);
    o += '\t';
  }
  void imm(int64_t v) {
    t(", #");
    n(v);
  }
  void three(const char *s, int d, int a, int b, int size) {
    op(s), r(d, size), comma(), r(a, size), comma(), r(b, size);
  }
  void move(int d, int s, int size) {
    if (d == s) return;
    if (isfreg(d - 1)) {
      if (size == 16) op("mov"), o += 'v', n(d - 1 - V0), t(".16b, v"), n(s - 1 - V0), t(".16b");
      else op("fmov"), r(d, size), comma(), r(s, size);
    } else
      op("mov"), r(d, size), comma(), r(s, size);
    nl();
  }
  void number(int d, int64_t v, int size) {
    uint64_t u = size == 8 ? (uint64_t)v : (uint32_t)v;
    int zeros = 0, ones = 0, n16 = size / 2;
    for (int k = 0; k < n16; k++) zeros += (u >> 16 * k & 0xffff) == 0, ones += (u >> 16 * k & 0xffff) == 0xffff;
    bool inv = ones > zeros;
    if ((inv ? ones : zeros) < n16 - 1 && logimm(u, size == 8)) {
      op("orr"), r(d, size), comma(), r(0, size), imm((int64_t)u), nl();
      return;
    }
    bool first = true;
    for (int k = 0; k < n16; k++) {
      uint64_t p = u >> 16 * k & 0xffff;
      if (p == (inv ? 0xffff : 0)) continue;
      op(!first ? "movk" : inv ? "movn" : "movz"), r(d, size), imm((int64_t)(first && inv ? p ^ 0xffff : p));
      if (k) t(", lsl #"), n(16 * k);
      nl();
      first = false;
    }
    if (first) op(inv ? "movn" : "movz"), r(d, size), t(", #0"), nl();
  }
  void sum(int d, int a, int64_t v, int size) {   // d = a + v; of a itself only once d has a part of it
    if (!v && size == 4) return op("mov"), r(d, 4), comma(), r(a, 4), nl();   // (the high half becomes zero)
    if (!v) return move(d, a, size);
    const char *s = v < 0 ? "sub" : "add";
    uint64_t u = v < 0 ? 0 - (uint64_t)v : (uint64_t)v;
    if (u >= 1 << 24) {
      int x = d != a && d != SP + 1 ? d : Scratch + 1;
      number(x, (int64_t)u, size);
      op(s), r(d, size), comma(), r(a, size), comma(), r(x, size);
      if (d == SP + 1 || a == SP + 1) t(", uxtx");
      return nl();
    }
    if (u >> 12) {
      op(s), r(d, size), comma(), r(a, size), imm((int64_t)(u >> 12)), t(", lsl #12"), nl();
      a = d;
    }
    if (u & 4095) op(s), r(d, size), comma(), r(a, size), imm((int64_t)(u & 4095)), nl();
  }

  // ---- vectors (Advanced SIMD): the vectorizer's operations, on all 16 bytes of a register whatever the lanes in use are

  static constexpr int T0 = V0 + 29 + 1, T1 = V0 + 30 + 1;   // this file's own (Ma64v)
  void v(int g, const char *lanes) { o += 'v', n(g - 1 - V0), o += '.', t(lanes); }
  void vop(const char *s, const char *l, int d, int a, int b) { op(s), v(d, l), comma(), v(a, l), comma(), v(b, l), nl(); }
  void vone(const char *s, const char *ld, int d, const char *la, int a) { op(s), v(d, ld), comma(), v(a, la), nl(); }
  void vshift(const char *s, const char *l, int d, int a, int64_t k) { op(s), v(d, l), comma(), v(a, l), imm(k), nl(); }
  void vector(const MIns &i) {
    const int cls = i.size, bytes = cls == LaneB ? 1 : cls == LaneH ? 2 : cls == W || cls == S ? 4 : 8, many = i.mod ? i.mod : 16 / bytes;
    const bool fp = cls == S || cls == D;
    const int d = i.d, a = i.a, b = i.b;
    static const char *const Full[] = {"16b", "8h", "4s", "2d"}, *const Half[] = {"8b", "4h", "2s", "1d"};
    const int lg = bytes == 1 ? 0 : bytes == 2 ? 1 : bytes == 4 ? 2 : 3;
    const char *const l = Full[lg];
    switch (i.cc) {
      case VConst:   // (both halves are the same)
        if (!i.imm) return op("movi"), v(d, "16b"), t(", #0\n");
        number(Scratch + 1, i.imm, 8);
        return op("dup"), v(d, "2d"), t(", x17\n");
      case VLow:
        if (fp) return move(d, a, bytes);
        if (bytes >= 4) return op("fmov"), r(d, bytes), comma(), r(a, bytes), nl();
        return op("smov"), r(d, 8), comma(), v(a, bytes == 1 ? "b[0]" : "h[0]"), nl();
      case VBcast:
        if (fp) return op("dup"), v(d, l), comma(), v(a, bytes == 4 ? "s[0]" : "d[0]"), nl();
        return op("dup"), v(d, l), comma(), r(a, bytes == 8 ? 8 : 4), nl();
      case VAdd: return vop(fp ? "fadd" : "add", l, d, a, b);
      case VSub: return vop(fp ? "fsub" : "sub", l, d, a, b);
      case VMul: case VMull:
        if (!fp && bytes == 8) break;   // (there is none: the vectorizer leaves such a loop)
        return vop(fp ? "fmul" : "mul", l, d, a, b);
      case VDiv: return vop("fdiv", l, d, a, b);
      case VAnd: return vop("and", "16b", d, a, b);
      case VOr: return vop("orr", "16b", d, a, b);
      case VXor: return vop("eor", "16b", d, a, b);
      case VAndn: return vop("bic", "16b", d, b, a);
      case VShl: case VShr: case VSar: {
        const int64_t k = i.imm & (8 * bytes - 1);   // (RVV's: the count's low bits)
        if (!k) return move(d, a, 16);
        return vshift(i.cc == VShl ? "shl" : i.cc == VShr ? "ushr" : "sshr", l, d, a, k);
      }
      case VEq: return vop("cmeq", l, d, a, b);
      case VGt: return vop(i.imm ? "cmhi" : "cmgt", l, d, a, b);
      case VCmpf:
        switch (i.imm) {
          case 0: return vop("fcmeq", l, d, a, b);
          case 1: return vop("fcmgt", l, d, b, a);
          case 2: return vop("fcmge", l, d, b, a);
          case 4: return vop("fcmeq", l, d, a, b), vone("mvn", "16b", d, "16b", d);
          default:   // (3: one of them is no number; 7: both are)
            vop("fcmeq", l, T0, a, a), vop("fcmeq", l, T1, b, b), vop("and", "16b", d, T0, T1);
            if (i.imm == 3) vone("mvn", "16b", d, "16b", d);
            return;
        }
      case VMinmax: {
        static const char *const S[] = {"smax", "smin", "umax", "umin"};
        if (bytes < 8) return vop(S[i.imm], l, d, a, b);
        vop(i.imm >= 2 ? "cmhi" : "cmgt", l, T0, a, b);   // (no such instruction for lanes of 8 bytes)
        vop("bsl", "16b", T0, i.imm & 1 ? b : a, i.imm & 1 ? a : b);
        return move(d, T0, 16);
      }
      case VMovx: {   // the first lanes of a, longer
        const int from = (int)(i.imm & 15);
        const char *s = i.imm & 16 ? "sxtl" : "uxtl";
        int at = a;
        for (int w = from, k = from == 1 ? 0 : from == 2 ? 1 : 2; w < bytes; w *= 2, k++) {
          const int to = 2 * w == bytes ? d : T0;
          vone(s, Full[k + 1], to, Half[k], at);
          at = to;
        }
        return;
      }
      case VNarrow: return vone("xtn", Half[lg], d, Full[lg + 1], a);
      case VTurn: {   // the first MANY lanes of a, the other way round
        const int size = many * bytes;
        if (size == 16) {
          if (bytes == 8) return op("ext"), v(d, "16b"), comma(), v(a, "16b"), comma(), v(a, "16b"), t(", #8\n");
          vone("rev64", l, T0, l, a);
          return op("ext"), v(d, "16b"), comma(), v(T0, "16b"), comma(), v(T0, "16b"), t(", #8\n");
        }
        if (size == 8) return vone("rev64", l, d, l, a);
        if (size == 4) return vone("rev32", l, d, l, a);
        return vone("rev16", "16b", d, "16b", a);
      }
      case VSlide:   // the lanes from the one of number imm on (what comes in behind them is not read)
        return op("ext"), v(d, "16b"), comma(), v(a, "16b"), comma(), v(a, "16b"), imm(i.imm * bytes), nl();
      case VCvt:
        switch ((int)i.imm & 15) {
          case 0: return vone("sxtl", "2d", d, "2s", a), vone("scvtf", "2d", d, "2d", d);
          case 1: return vone("scvtf", "4s", d, "4s", a);
          case 2: return vone("fcvtzs", "2d", T0, "2d", a), vone("sqxtn", "2s", d, "2d", T0);   // (as the scalar one: the nearest int there is)
          case 3: return vone("fcvtzs", "4s", d, "4s", a);
          case 4: return vone("fcvtl", "2d", d, "2s", a);
          case 5: return vone("fcvtn", "2s", d, "2d", a);
        }
    }
    throw Error{"a vector operation"};
  }

  // ---- atomic operations

  int copies = 0;
  void retry() { local("Lxat"), n(label), o += '_', n(copies); }
  void at(int base) { t(", ["), r(base, 8), o += ']'; }
  void exclusive(int s, const MIns &i) {   // back when another processor was faster
    op("stlxr"), r(17, 4), comma(), r(s, i.sz), at(i.mem.base), t("\n\tcbnz\tw16, "), retry(), nl();
  }

  // ---- memory

  int32_t whole = 0;         // the frame above x29, or a leaf's above sp
  struct At {
    int base;
    int64_t disp;
    int index = 0, scale = 1;
    uint8_t ext = 0;
    int32_t fcon = -1;
  };
  At at(const Mem &a) const {
    if (a.out >= 0) return {SP + 1, a.out + a.disp};
    if (a.slot >= 0) {
      const FrameObj &x = f.objs[a.slot];
      return {leaf ? SP + 1 : 30, x.off + a.disp + (x.incoming ? whole : 0)};
    }
    return {a.base, a.disp, a.index, a.scale, a.ext};
  }
  static bool reach(int64_t d, int size) { return (d >= -256 && d < 256) || (d >= 0 && d % size == 0 && d / size < 4096); }
  At in(const Mem &m, int size) {   // for an access of SIZE bytes; x17 has what is out of its reach
    if (m.fcon >= 0) {
      op("adrp"), t("x17, "), local("Lxfp"), n(m.fcon), t(apple ? "@page\n" : "\n");
      At a{Scratch + 1, 0};
      a.fcon = m.fcon;
      return a;
    }
    At a = at(m);
    if (a.index || reach(a.disp, size)) return a;
    int64_t low = a.disp & 4095;
    if (low % size) low = 0;
    sum(Scratch + 1, a.base, a.disp - low, 8);
    return {Scratch + 1, low};
  }
  void text(const At &a) {
    o += '[';
    r(a.base, 8);
    if (a.fcon >= 0) t(apple ? ", Lxfp" : ", :lo12:.Lxfp"), n(a.fcon), t(apple ? "@pageoff" : "");
    else if (a.index) {
      comma();
      r(a.index, a.ext ? 4 : 8);
      if (a.ext) t(a.ext == ModUxtw ? ", uxtw" : ", sxtw");
      else if (a.scale > 1) t(", lsl");
      if (a.scale > 1) t(" #"), n(__builtin_ctz(a.scale));
    } else if (a.disp)
      imm(a.disp);
    o += ']';
  }
  static bool scaled(const At &a, int size) { return a.disp >= 0 && a.disp % size == 0; }
  void access(const char *s, const char *u, int g, int gsize, const Mem &m, int size) {   // u: the one of an unscaled offset
    At a = in(m, size);
    op(a.index || scaled(a, size) ? s : u), r(g, gsize), comma(), text(a), nl();
  }
  void load(int d, const Mem &m, int size, bool sign, int sz) {
    if (isfreg(d - 1)) return access("ldr", "ldur", d, size, m, size);
    if (size == 8 || (size == 4 && (!sign || sz == 4))) return access("ldr", "ldur", d, size, m, size);
    if (size == 4) return access("ldrsw", "ldursw", d, 8, m, 4);
    if (size == 2) return sign ? access("ldrsh", "ldursh", d, sz, m, 2) : access("ldrh", "ldurh", d, 4, m, 2);
    sign ? access("ldrsb", "ldursb", d, sz, m, 1) : access("ldrb", "ldurb", d, 4, m, 1);
  }
  void store(int s, const Mem &m, int size) {
    if ((s && isfreg(s - 1)) || size >= 4) return access("str", "stur", s, size, m, size);
    size == 2 ? access("strh", "sturh", s, 4, m, 2) : access("strb", "sturb", s, 4, m, 1);
  }
  // Two loads or stores next to each other in memory: one of a pair.
  bool pair(const MIns &x, const MIns &y) {
    if (x.op != y.op || (x.op != MLoad && x.op != MStore) || x.size != y.size || x.size < 4 || x.vol || y.vol) return false;
    if (x.mem.fcon >= 0 || y.mem.fcon >= 0 || x.mem.index || y.mem.index) return false;
    int p = x.op == MLoad ? x.d : x.a, q = y.op == MLoad ? y.d : y.a;
    if ((p && isfreg(p - 1)) != (q && isfreg(q - 1))) return false;
    if (x.op == MLoad && (p == q || (x.size == 4 && !isfreg(p - 1) && ((x.sign && x.sz == 8) || (y.sign && y.sz == 8))))) return false;
    At a = at(x.mem), b = at(y.mem);
    if (a.base != b.base || (x.op == MLoad && p == b.base)) return false;
    if (a.disp - b.disp != x.size && b.disp - a.disp != x.size) return false;
    if (b.disp < a.disp) std::swap(p, q), a = b;
    if (a.disp % x.size || a.disp / x.size < -64 || a.disp / x.size > 63) return false;
    op(x.op == MLoad ? "ldp" : "stp"), r(p, x.size), comma(), r(q, x.size), comma(), text(a), nl();
    return true;
  }

  void second(const MIns &i, int size) {   // the operand b with what is done to it
    comma();
    r(i.b, i.mod >= ModUxtw ? 4 : size);
    static const char *const Mods[] = {"", ", lsl #", ", lsr #", ", asr #", ", uxtw", ", sxtw"};
    t(Mods[i.mod]);
    if (i.mod >= ModUxtw && i.imm) t(" #");
    if (i.mod && (i.mod < ModUxtw || i.imm)) n(i.imm);
  }
  void got(int d, const char *kind, const std::string &s) {   // d = the address, or offset, of S that the linker leaves in memory
    if (apple) {
      op("adrp"), r(d, 8), comma(), sym(s), o += '@', t(kind), t("page\n");
      op("ldr"), r(d, 8), t(", ["), r(d, 8), comma(), sym(s), o += '@', t(kind), t("pageoff]\n");
      return;
    }
    op("adrp"), r(d, 8), t(", :"), t(kind), o += ':', o += s, nl();
    op("ldr"), r(d, 8), t(", ["), r(d, 8), t(", :"), t(kind), t("_lo12:"), o += s, t("]\n");
  }
  void symbol(const Mem &a) {
    o += m.syms[a.sym];
    if (a.disp > 0) o += '+';
    if (a.disp) n(a.disp);
  }

  int guards = 0;
  Mem guard;                 // where the guard word is
  std::vector<std::pair<int, int32_t>> keep;   // the saved registers and their places
  void keepall(bool store) {
    for (size_t k = 0; k < keep.size(); k++) {
      auto &x = keep[k];
      bool two = k + 1 < keep.size() && isfreg(x.first) == isfreg(keep[k + 1].first);
      op(store ? two ? "stp" : "str" : two ? "ldp" : "ldr");
      r(x.first + 1, 8);
      if (two) comma(), r(keep[k + 1].first + 1, 8);
      comma();
      text({leaf ? SP + 1 : 30, x.second});
      nl();
      k += two;
    }
  }
  void epilogue(bool state) {
    if (f.guard) {
      std::string l = ".Lxsg" + std::to_string(label) + "_" + std::to_string(guards++);
      got(17, "got", "__stack_chk_guard");
      t("\tldr\tx16, [x16]\n");
      load(18, guard, 8, false, 8);
      t("\tcmp\tx17, x16\n\tb.eq\t"), o += l, t("\n\tbl\t__stack_chk_fail\n\tbrk\t#1000\n"), o += l, t(":\n");
    }
    if (cfi && state) t("\t.cfi_remember_state\n");
    if (leaf) {
      keepall(false);
      return sum(SP + 1, SP + 1, whole, 8);
    }
    if (f.dynamic || f.outsize) t("\tmov\tsp, x29\n");
    keepall(false);
    if (whole <= 504) t("\tldp\tx29, x30, [sp], #"), n(whole), nl();
    else {
      t("\tldp\tx29, x30, [sp]\n");
      sum(SP + 1, SP + 1, whole, 8);
    }
    if (cfi) t("\t.cfi_def_cfa sp, 0\n");
  }
  void restore(bool state) {
    if (cfi && state) t("\t.cfi_restore_state\n");
  }

  void ins(const MIns &i, bool last) {
    switch (i.op) {
      case MMov: return move(i.d, i.a, i.sz);
      case MFmov: return op("fmov"), r(i.d, i.sz), comma(), r(i.a, i.sz), nl();
      case MImm:
        if (!i.fp) return number(i.d, i.imm, i.sz);
        if (!i.imm) return op("fmov"), r(i.d, i.sz), comma(), r(0, i.sz), nl();
        {
          double x;
          float y;
          if (i.sz == 8) memcpy(&x, &i.imm, 8);
          else memcpy(&y, &i.imm, 4), x = y;
          char b[32];
          snprintf(b, sizeof b, ", #%.8f\n", x);
          return op("fmov"), r(i.d, i.sz), t(b);
        }
      case MLea: {
        const Mem &a = i.mem;
        if (a.sym >= 0) {
          if (a.thread) {   // (its address is in the global offset table)
            got(i.d, "got", m.syms[a.sym]);
            return sum(i.d, i.d, a.disp, 8);
          }
          if (apple) {   // (the linker's relocations have no room for an offset)
            op("adrp"), r(i.d, 8), comma(), sym(m.syms[a.sym]), t("@page\n");
            op("add"), r(i.d, 8), comma(), r(i.d, 8), comma(), sym(m.syms[a.sym]), t("@pageoff\n");
            return sum(i.d, i.d, a.disp, 8);
          }
          op("adrp"), r(i.d, 8), comma(), symbol(a), nl();
          op("add"), r(i.d, 8), comma(), r(i.d, 8), t(", :lo12:"), symbol(a), nl();
          return;
        }
        At x = at(a);
        if (x.index) throw Error{"an address with an index"};
        return sum(i.d, x.base, x.disp, 8);
      }
      case MTls: {
        const Mem &a = i.mem;
        if (apple) return got(i.d, "tlvp", m.syms[a.sym]);   // (of its descriptor)
        if (a.thread) {
          got(i.d, "gottprel", m.syms[a.sym]);
          t("\tmrs\tx17, tpidr_el0\n");
          three("add", i.d, i.d, Scratch + 1, 8), nl();
          return sum(i.d, i.d, a.disp, 8);
        }
        op("mrs"), r(i.d, 8), t(", tpidr_el0\n");
        op("add"), r(i.d, 8), comma(), r(i.d, 8), t(", #:tprel_hi12:"), symbol(a), t(", lsl #12\n");
        op("add"), r(i.d, 8), comma(), r(i.d, 8), t(", #:tprel_lo12_nc:"), symbol(a);
        return nl();
      }
      case MVec: return vector(i);
      case MLoad: return load(i.d, i.mem, i.size, i.sign, i.sz);
      case MStore: return store(i.hasimm ? 0 : i.a, i.mem, i.size);
      case MAdd:
        if (i.hasimm) return sum(i.d, i.a, i.imm, i.sz);
        op("add"), r(i.d, i.sz), comma(), r(i.a, i.sz), second(i, i.sz);
        return nl();
      case MAlu: {
        static const char *const Fp[] = {"fadd", "fsub", "fmul", "fdiv"};
        const char *s = nullptr;
        switch (i.alu) {
          case AluFadd: s = Fp[0]; break;
          case AluFsub: s = Fp[1]; break;
          case AluFmul: s = Fp[2]; break;
          case AluFdiv: s = Fp[3]; break;
          case AluSub: s = "sub"; break;
          case AluAnd: s = i.inv ? "bic" : "and"; break;
          case AluOr: s = i.inv ? "orn" : "orr"; break;
          case AluXor: s = i.inv ? "eon" : "eor"; break;
          case AluImul:
            if (i.mod) op(i.mod == ModSxtw ? "smull" : "umull"), r(i.d, 8), comma(), r(i.a, 4), comma(), r(i.b, 4);
            else three("mul", i.d, i.a, i.b, i.sz);
            return nl();
        }
        if (!s) break;
        op(s), r(i.d, i.sz), comma(), r(i.a, i.sz);
        if (i.hasimm) imm(i.sz == 4 ? (int64_t)(uint32_t)i.imm : i.imm);
        else second(i, i.sz);
        return nl();
      }
      case MMadd:
        three(i.alu ? "msub" : "madd", i.d, i.a, i.b, i.sz), comma(), r(i.mem.base, i.sz);
        return nl();
      case MBfx:
        op(i.sign ? "sbfx" : "ubfx"), r(i.d, i.sz), comma(), r(i.a, i.sz), imm(i.imm), imm(i.size);
        return nl();
      case MShift:
        op(i.alu == Shl ? "lsl" : i.alu == Shr ? "lsr" : "asr"), r(i.d, i.sz), comma(), r(i.a, i.sz);
        if (i.hasimm) imm(i.imm);
        else comma(), r(i.b, i.sz);
        return nl();
      case MUn:
        op(isfreg(i.d - 1) ? "fneg" : "neg"), r(i.d, i.sz), comma(), r(i.a, i.sz);
        return nl();
      case MExt:
        if (i.size == 4 && !(i.sign && i.sz == 8)) return op("mov"), r(i.d, 4), comma(), r(i.a, 4), nl();
        op(i.size == 4 ? "sxtw" : i.size == 2 ? i.sign ? "sxth" : "uxth" : i.sign ? "sxtb" : "uxtb");
        r(i.d, i.sign ? i.sz : 4), comma(), r(i.a, 4);
        return nl();
      case MDiv: return three(i.sign ? "sdiv" : "udiv", i.d, i.a, i.b, i.sz), nl();
      case MMulh:
        if (i.sz == 8) return three(i.sign ? "smulh" : "umulh", i.d, i.a, i.b, 8), nl();
        op(i.sign ? "smull" : "umull"), r(i.d, 8), comma(), r(i.a, 4), comma(), r(i.b, 4), nl();
        op("lsr"), r(i.d, 8), comma(), r(i.d, 8), t(", #32\n");
        return;
      case MCmp:
        if (i.a && isfreg(i.a - 1)) {
          op(i.sign ? "fcmpe" : "fcmp"), r(i.a, i.sz);
          if (i.hasimm) t(", #0.0");
          else comma(), r(i.b, i.sz);
          return nl();
        }
        if (i.hasimm) {
          uint64_t u = i.imm < 0 ? 0 - (uint64_t)i.imm : (uint64_t)i.imm;
          op(i.imm < 0 ? "cmn" : "cmp"), r(i.a, i.sz), imm((int64_t)(u >= 4096 ? u >> 12 : u));
          if (u >= 4096) t(", lsl #12");
          return nl();
        }
        op("cmp"), r(i.a, i.sz), second(i, i.sz);
        return nl();
      case MTest:
        op("tst"), r(i.a, i.sz);
        if (i.hasimm) imm(i.sz == 4 ? (int64_t)(uint32_t)i.imm : i.imm);
        else second(i, i.sz);
        return nl();
      case MSet: return op("cset"), r(i.d, 4), comma(), t(Cond[i.cc]), nl();
      case MCmov: return three(isfreg(i.d - 1) ? "fcsel" : "csel", i.d, i.b, i.a, i.sz), comma(), t(Cond[i.cc]), nl();
      case MCvt: {
        bool to = isfreg(i.d - 1);
        op(to && i.afp ? "fcvt" : to ? i.sign ? "scvtf" : "ucvtf" : i.sign ? "fcvtzs" : "fcvtzu");
        r(i.d, i.sz), comma(), r(i.a, i.size);
        return nl();
      }
      case MSqrt: return op("fsqrt"), r(i.d, i.sz), comma(), r(i.a, i.sz), nl();
      case MAlloca:
        if (i.hasimm) sum(SP + 1, SP + 1, -i.imm, 8);
        else t("\tsub\tsp, sp, "), r(i.a, 8), nl();
        op("add"), r(i.d, 8), t(", sp"), imm(f.outsize), nl();
        return;
      case MCall: {
        const MCallInfo &c = f.calls[i.call];
        if (c.tail) epilogue(!last);
        bool site = eh && callsite(c.eh, pad);
        if (c.sym >= 0) op(c.tail ? "b" : "bl"), sym(m.syms[c.sym]);
        else t(c.tail ? "\tbr\tx16" : "\tblr\tx16");
        nl();
        if (site) mark("e", sites.back().e), t(":\n");
        std::vector<MIns> st;
        for (auto &x : c.into) {
          MIns s;
          s.op = MStore;
          s.size = x.size;
          s.a = x.r + 1;
          s.mem.on = true;
          s.mem.slot = x.slot;
          s.mem.disp = x.disp;
          st.push_back(s);
        }
        for (size_t k = 0; k < st.size(); k++)
          if (k + 1 < st.size() && pair(st[k], st[k + 1])) k++;
          else ins(st[k], false);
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
        if (x < 0 || (y < 0 && !reach(at(slot(y)).disp, 8))) {   // (x17 is for an address: two others, or one, are free once they are saved)
          int g = x == 10 ? 11 : 10;   // x9, or x10
          Mem v = slot(y), u = x < 0 ? slot(x) : v;
          if (leaf) u.disp += 16, v.disp += 16;
          t(x < 0 ? "\tstp\tx9, x10, [sp, #-16]!\n" : g == 10 ? "\tstr\tx9, [sp, #-16]!\n" : "\tstr\tx10, [sp, #-16]!\n");
          if (x < 0) load(10, u, 8, false, 8), load(11, v, 8, false, 8), store(10, v, 8), store(11, u, 8), t("\tldp\tx9, x10, [sp], #16\n");
          else move(g, x, 8), load(x, v, 8, false, 8), store(g, v, 8), t(g == 10 ? "\tldr\tx9, [sp], #16\n" : "\tldr\tx10, [sp], #16\n");
          return;
        }
        move(Scratch + 1, x, 8);
        if (y > 0) move(x, y, 8), move(y, Scratch + 1, 8);
        else load(x, slot(y), 8, false, 8), store(Scratch + 1, slot(y), 8);
        return;
      }
      // (sequentially consistent, as gcc's and clang's; the emitter's registers only, so that a result may be in an operand's. Apple's
      // processors all have the instructions of ARMv8.1)
      case MXadd:
        if (i.cc) {
          op(i.cc == 1 ? "ldar" : "stlr");
          if (i.size < 4) o.insert(o.size() - 1, i.size == 1 ? "b" : "h");
          r(i.cc == 1 ? i.d : i.a, i.sz), at(i.mem.base), nl();
          return;
        }
        if (apple) {
          op("ldaddal"), r(i.a, i.sz), comma(), r(i.d, i.sz), at(i.mem.base), nl();
          return;
        }
        retry(), t(":\n");
        op("ldaxr"), r(Scratch + 1, i.sz), at(i.mem.base), nl();
        three("add", Scratch + 1, Scratch + 1, i.a, i.sz), nl();
        exclusive(Scratch + 1, i);
        copies++;
        if (i.d) three("sub", i.d, Scratch + 1, i.a, i.sz), nl();
        return;
      case MCmpxchg:
        if (apple) {
          move(Scratch + 1, i.a, i.sz);
          op("casal"), r(Scratch + 1, i.sz), comma(), r(i.b, i.sz), at(i.mem.base), nl();
          return i.d ? move(i.d, Scratch + 1, i.sz) : void();
        }
        retry(), t(":\n");
        op("ldaxr"), r(Scratch + 1, i.sz), at(i.mem.base), nl();
        op("cmp"), r(Scratch + 1, i.sz), comma(), r(i.a, i.sz), nl();
        t("\tb.ne\t"), retry(), t("e\n");
        exclusive(i.b, i);
        retry(), t("e:\n");
        copies++;
        return i.d ? move(i.d, Scratch + 1, i.sz) : void();
      case MRet: case MEh: return;
      case MCopyBig: {   // from [x10] to [x9]
        std::string l = (apple ? "Lxcp" : ".Lxcp") + std::to_string(label) + "_" + std::to_string(copies++);
        number(12, i.imm >> 4, 8);
        o += l;
        t(":\n\tldp\tx16, x17, [x10], #16\n\tsubs\tx11, x11, #1\n\tstp\tx16, x17, [x9], #16\n\tb.ne\t"), o += l, nl();
        if (i.imm & 8) t("\tldr\tx16, [x10], #8\n\tstr\tx16, [x9], #8\n");
        if (i.imm & 4) t("\tldr\tw16, [x10], #4\n\tstr\tw16, [x9], #4\n");
        if (i.imm & 2) t("\tldrh\tw16, [x10], #2\n\tstrh\tw16, [x9], #2\n");
        if (i.imm & 1) t("\tldrb\tw16, [x10]\n\tstrb\tw16, [x9]\n");
        return;
      }
    }
    throw Error{"an instruction without a text"};
  }

  // From x29 (a leaf's sp) upwards: x29 and x30, the saved registers, the values, the objects; below it the outgoing arguments.
  void layout() {
    int32_t to = leaf ? 0 : 16;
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
    whole = (to + 15) & ~15;
    f.outsize = (f.outsize + 15) & ~15u;
  }

  void run() {
    layout();
    begin(apple ? ".p2align 2\n" : ".balign 16\n");
    t("\thint\t#34\n");
    if (leaf) sum(SP + 1, SP + 1, -(int64_t)whole, 8);
    else {
      if (whole <= 512) t("\tstp\tx29, x30, [sp, #-"), n(whole), t("]!\n");
      else sum(SP + 1, SP + 1, -(int64_t)whole, 8), t("\tstp\tx29, x30, [sp]\n");
      t("\tmov\tx29, sp\n");
      if (cfi) t("\t.cfi_def_cfa x29, "), n(whole), t("\n\t.cfi_offset x29, -"), n(whole), t("\n\t.cfi_offset x30, -"), n(whole - 8), nl();
      if (f.outsize) sum(SP + 1, SP + 1, -(int64_t)f.outsize, 8);
    }
    keepall(true);
    if (cfi)
      for (auto &s : keep) t("\t.cfi_offset "), r(s.first + 1, 8), comma(), n(s.second - whole), nl();
    if (f.guard) {
      got(17, "got", "__stack_chk_guard");
      t("\tldr\tx16, [x16]\n");
      store(17, guard, 8);
    }
    if (f.vaobj >= 0) {
      Mem a;
      a.on = true;
      a.slot = f.vaobj;
      for (int k = f.vaint; k < 8; k++) a.disp = 8 * k, store(k + 1, a, 8);
      if (!m.opt.nofp)
        for (int k = f.vafp; k < 8; k++) a.disp = 64 + 16 * k, store(V0 + k + 1, a, 16);
    }
    blocks();
    for (size_t q = 0; q < ord.size(); q++) {
      int32_t k = ord[q];
      MBlk &b = f.blk[k];
      int32_t next = q + 1 < ord.size() ? ord[q + 1] : -1;
      if (reached[k]) {
        if (b.loop == k) t(".p2align 4\n");
        lab(k);
        t(":\n");
      }
      if (b.pad >= 0) mark("p", k), t(":\n");
      pad = b.eh;
      bool last = next < 0;
      size_t nins = b.ins.size();
      const MIns *z = nullptr;   // a comparison with 0 that the jump makes
      if (b.jt == Jnz && nins && b.ins[nins - 1].op == MCmp && b.ins[nins - 1].hasimm && !b.ins[nins - 1].imm && b.cc <= Ne && !isfreg(b.ins[nins - 1].a - 1))
        z = &b.ins[--nins];
      for (size_t x = 0; x < nins; x++) {
        line(b.ins[x].loc);
        if (x + 1 < nins && pair(b.ins[x], b.ins[x + 1])) x++;
        else ins(b.ins[x], last);
      }
      line(b.loc);
      switch (b.jt) {
        case Jjmp:
          if (b.s1 != next) op("b"), lab(b.s1), nl();
          break;
        case Jnz: {
          uint8_t cc = b.cc;
          int32_t x = b.s1, y = b.s2;
          if (x == next) std::swap(x, y), cc = invert(cc);
          if (z) op(cc == Eq ? "cbz" : "cbnz"), r(z->a, z->sz), comma();
          else t("\tb."), t(Cond[cc]), o += '\t';
          lab(x), nl();
          if (y != next) op("b"), lab(y), nl();
          break;
        }
        case Jtab: {
          int64_t many = (int64_t)b.tab.size();
          if (many < 4096) op("cmp"), r(b.jreg, 4), imm(many), nl();
          else number(Scratch + 1, many, 4), op("cmp"), r(b.jreg, 4), t(", w17\n");
          t("\tb.hs\t"), lab(b.s1), nl();
          std::string l = (apple ? "lxjt" : ".Lxjt") + std::to_string(label) + "_" + std::to_string(tablelabel++);
          if (apple) t("\tadrp\tx17, "), o += l, t("@page\n\tadd\tx17, x17, "), o += l, t("@pageoff");
          else t("\tadrp\tx17, "), o += l, t("\n\tadd\tx17, x17, :lo12:"), o += l;
          t("\n\tldr\tx17, [x17, "), r(b.jreg, 4), t(", uxtw #3]\n\tbr\tx17\n");
          Text save;
          save.swap(o);
          t(".p2align 3\n"), o += l, t(":\n");
          for (int32_t x : b.tab) t("\t.quad "), lab(x), nl();
          jumptables.append(o.data(), o.size());
          o.swap(save);
          break;
        }
        case Jret:
          if (b.tail) break;
          epilogue(!last);
          t("\tret\n");
          restore(!last);
          break;
        case Jhlt: t("\tbrk\t#1000\n"); break;
      }
    }
    finish();
  }
};

}  // namespace

void a64_emit(const Module &m, MFn &f, std::string &out, int label, std::vector<std::string> &refs) { A64Emit(m, f, out, refs, label).run(); }

}  // namespace cg
