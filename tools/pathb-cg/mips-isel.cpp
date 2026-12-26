// The instruction selection for the PSP's Allegrex (MIPS II with a few of MIPS32's instructions, little endian, the EABI), behind soften and
// split_longs: a value is a word in a general register, or a float of single precision in one of the FPU's. Instructions have three
// operands and numbers of 16 bits; an address is a register and such a number, or a symbol; a jump compares two registers for equality,
// or one with 0, and anything else is a slt before it (the emitter's).
#include "isel.h"

namespace cg {

namespace {

constexpr int V0 = 2, V1 = 3, A0 = 4, T7 = 15, FA0 = FP0 + 12;
// (memcpy's operands are the copy's, and it keeps what any function does)
constexpr Sel::Regs Eabi{V0, FP0, A0, T7, {A0, A0 + 1}, {A0, A0 + 1}, (Mmips.regs[0] | Mmips.regs[1]) & ~Mmips.saved, true, 32, true, 0, V1};

struct MipsSel : Sel {
  MipsSel(Module &mod, Fn &fn, Pool &p) : Sel(mod, fn, p, &Mmips) { rg = &Eabi, most = 32; }

  static bool i16(int64_t v) { return v >= -32768 && v < 32768; }
  static bool u16(int64_t v) { return v >= 0 && v < 65536; }
  bool num(Ref r, int64_t *v) const {
    if (!f.isnum(r)) return false;
    *v = (int32_t)f.num(r);
    return true;
  }
  bool zero(Ref r) const {
    int64_t v;
    return num(r, &v) && v == 0;
  }
  int32_t reg(Ref r) { return zero(r) ? 0 : use(r, W); }   // (0: the zero register)
  Ins *only(Ref r) {   // what makes R, when it is read here only
    Ins *d = def(r);
    return d && !need[r] && obj[r] < 0 && f.tmp[r].nuse == 1 && f.tmp[r].blk == cb ? d : nullptr;
  }
  bool fpimm(int64_t, uint8_t) const override { return true; }   // (a number and a move: as long as a load from a pool)

  // ---- addresses

  Mem address(Ref r, int size) override {
    Mem a;
    a.on = true;
    Ref b = r;
    int64_t disp = 0;
    for (Ins *d; b > 0 && obj[b] < 0 && (d = def(b)) && d->op == Add && f.isnum(d->b) && d->a;) {
      disp = (int32_t)(disp + f.num(d->b));
      b = d->a;
    }
    if (b > 0 && obj[b] >= 0) {
      a.slot = obj[b];
      a.disp = disp;
      return a;
    }
    if (b < 0) {
      Con c = f.con[~b];
      c.v = (int32_t)(c.v + disp);
      if (size && c.sym >= 0) {   // (lui and the access)
        a.sym = c.sym;
        a.disp = c.v;
        return a;
      }
      a.base = use(f.addcon(c), W);
      return a;
    }
    // (size 0: at offsets up to 256 from it)
    if (!i16(disp) || (!size && !i16(disp + 256))) b = r, disp = 0;
    a.base = use(b, W);
    a.disp = disp;
    return a;
  }

  // ---- comparisons

  // The comparison of floats CC as one that the FPU has (0 equal, 1 less, 2 less or equal, 3 unordered), of A and B in that order or
  // the other, and whether it is that one's opposite.
  void fcompare(MIns &o, const Ins &d) {
    Ref a = d.a, b = d.b;
    switch (d.cc) {
      case CcE: case CcFE: o.alu = 0; break;
      case CcNE: case CcFNE: o.alu = 0, o.inv = true; break;
      case CcB: o.alu = 1; break;
      case CcBE: o.alu = 2; break;
      case CcA: o.alu = 1, std::swap(a, b); break;
      case CcAE: o.alu = 2, std::swap(a, b); break;
      case CcP: o.alu = 3; break;
      case CcNP: o.alu = 3, o.inv = true; break;
      default: throw Error{"a condition"};
    }
    o.afp = true;
    o.b = use(b, S);
    o.a = use(a, S);
  }
  // A comparison with a number as one that has an immediate: less than (slti), or equal (xori).
  static bool immediate(uint8_t &cc, int64_t &v) {
    switch (cc) {
      case CcE: case CcNE: return u16(v);
      case CcLE: case CcG:
        if (v == INT32_MAX || !i16(v + 1)) return false;
        cc = cc == CcLE ? CcL : CcGE;
        v++;
        return true;
      case CcL: case CcGE: return i16(v);
      case CcBE: case CcA:
        if ((uint32_t)v == UINT32_MAX || !i16((int32_t)((uint32_t)v + 1))) return false;
        cc = cc == CcBE ? CcB : CcAE;
        v = (int32_t)((uint32_t)v + 1);
        return true;
      case CcB: case CcAE: return i16(v);
    }
    return false;
  }
  void operands(MIns &o, Ref a, Ref b, uint8_t cc, bool jump) {
    int64_t v = 0;
    if (num(b, &v) && v == 0 && (!jump || cc == CcE || cc == CcNE || cc == CcL || cc == CcGE || cc == CcLE || cc == CcG)) o.b = 0;   // (the zero register)
    else if (num(b, &v) && !(jump && (cc == CcE || cc == CcNE)) && immediate(cc, v)) o.hasimm = true, o.imm = v;
    else o.b = use(b, W);
    o.a = use(a, W);
    o.cc = cc;
  }
  uint8_t condition(Ref r, int32_t) override {   // of the jump at the block's end
    Ins *d = def(r);
    MIns o = make(MCmp, W);
    // (a comparison whose value is in a register anyway is not made twice)
    if (d && d->op == Cmp && !need[r] && (f.tmp[r].blk == cb || f.tmp[r].nuse == 1)) {
      if (isfp(d->acls)) {
        fcompare(o, *d);
        out(o);
        return CcNE;
      }
      operands(o, d->a, d->b, d->cc, true);
      out(o);
      return o.cc;
    }
    o.a = use(r, W);
    o.cc = CcNE;
    out(o);
    return CcNE;
  }
  void select1(MIns &, const Ins &) override { throw Error{"a conditional move"}; }
  // Conditional moves are movn and movz, by a register that is zero or not: of an equality the difference of its operands (or
  // the one that is compared with 0), else the comparison's value. The side that is 0 is the zero register's.
  int32_t selects(const Blk &b, int32_t p) override {
    const Ref c = b.ins[p].aux;
    for (;; p--) {
      const Ins &i = b.ins[p];
      if (need[i.to]) {
        MIns o = make(MCmov, W, i.to);
        o.tied = true;
        o.cc = CcNE;
        Ref moved = i.a, kept = i.b;
        if (zero(kept) && !zero(moved)) std::swap(moved, kept), o.cc = CcE;
        Ins *d = def(c);
        int64_t v = 0;
        int32_t diff = 0;
        if (d && d->op == Cmp && !isfp(d->acls) && (d->cc == CcE || d->cc == CcNE)) {
          if (d->cc == CcE) o.cc = o.cc == CcE ? CcNE : CcE;
          if (num(d->b, &v) && v == 0) o.mem.base = use(d->a, W);
          else o.mem.base = diff = newv(W);
        } else {
          o.mem.base = use(c, W);
        }
        o.b = reg(moved);
        o.a = use(kept, W);
        out(o);
        if (diff) {
          if (num(d->b, &v) && u16(v)) withimm(MAlu, AluXor, diff, d->a, v);
          else {
            int32_t y = use(d->b, W), x = use(d->a, W);
            binary(MAlu, AluXor, W, diff, x, y);
          }
        }
      }
      if (!p || b.ins[p - 1].op != Select || b.ins[p - 1].aux != c) break;
    }
    return p;
  }

  // ---- instructions

  void binary(uint8_t op, uint8_t alu, uint8_t cls, int32_t to, int32_t a, int32_t b) {
    MIns o = make(op, cls, to);
    o.alu = alu;
    o.a = a;
    o.b = b;
    out(o);
  }
  void withimm(uint8_t op, uint8_t alu, int32_t to, Ref a, int64_t v) {
    MIns o = make(op, W, to);
    o.alu = alu;
    o.hasimm = true;
    o.imm = v;
    o.a = use(a, W);
    out(o);
  }
  void add(const Ins &i) {
    int64_t v = 0;
    Ref a = i.a, b = i.b;
    if (a < 0 && b > 0) std::swap(a, b);
    if (a < 0 && f.con[~a].sym < 0) std::swap(a, b);
    if (num(b, &v)) {
      if (a < 0) {
        Con c = f.con[~a];
        c.v = (int32_t)(c.v + v);
        constant(i.to, c, W);
        return flush();
      }
      if (obj[a] >= 0) {
        MIns o = make(MLea, W, i.to);
        o.mem.on = true;
        o.mem.slot = obj[a];
        o.mem.disp = v;
        return out(o);
      }
      if (i16(v)) return withimm(MAdd, 0, i.to, a, v);
    }
    if (a < 0 && b < 0) throw Error{"a sum of symbols"};
    int32_t y = use(b, W), x = use(a, W);
    binary(MAdd, 0, W, i.to, x, y);
  }
  void field(int32_t to, Ref a, int from, int bits, bool sign) {
    MIns o = make(MBfx, W, to);
    o.imm = from;
    o.size = (uint8_t)bits;
    o.sign = sign;
    o.a = use(a, W);
    out(o);
  }
  void alu(const Ins &i, uint8_t op) {
    Ref a = i.a, b = i.b;
    int64_t v = 0;
    if (isfp(i.cls)) {
      int32_t y = use(b, S), x = use(a, S);
      return binary(MAlu, op, S, i.to, x, y);
    }
    if (op == AluSub) {
      if (num(b, &v) && i16(-v)) return withimm(MAdd, 0, i.to, a, -v);
      int32_t y = use(b, W), x = reg(a);
      return binary(MAlu, op, W, i.to, x, y);
    }
    if (a < 0) std::swap(a, b);
    if (num(b, &v)) {
      uint32_t u = (uint32_t)v;
      if (u16(u)) return withimm(MAlu, op, i.to, a, u);
      if (op == AluAnd && !(u & (u + 1))) {   // the low bits
        int w = __builtin_popcount(u);
        if (Ins *d = only(a); d && (d->op == Shr || d->op == Sar) && f.isnum(d->b) && d->a > 0)
          if (int s = (int)f.num(d->b) & 31; s + w <= 32) return field(i.to, d->a, s, w, false);
        return field(i.to, a, 0, w, false);
      }
      // (all but one run of bits: the emitter clears the run, with ins)
      if (uint32_t z = ~u; op == AluAnd && z && !((z + (z & -z)) & z)) return withimm(MAlu, op, i.to, a, v);
      if (op == AluXor && v == -1) return binary(MUn, 1, W, i.to, use(a, W), 0);
    }
    int32_t y = use(b, W), x = use(a, W);
    binary(MAlu, op, W, i.to, x, y);
  }
  void multiply(const Ins &i) {
    int64_t v;
    if (isfp(i.cls)) return alu(i, AluFmul);
    Ref a = i.a, b = i.b;
    if (a < 0) std::swap(a, b);
    if (num(b, &v) && v > 0 && a > 0) {   // (a shift, and an addition or a subtraction: no longer than mult and mflo)
      int sh = __builtin_ctzll((uint64_t)v);
      uint64_t odd = (uint64_t)v >> sh;
      bool less = odd > 3 && !(odd & (odd + 1));   // 2^n - 1
      if (odd == 1) return shift(i.to, a, W, Shl, sh);
      if (!sh && (!((odd - 1) & (odd - 2)) || less)) {
        int32_t s = newv(W);
        int32_t x = use(a, W);
        binary(less ? MAlu : MAdd, less ? AluSub : 0, W, i.to, s, x);
        return shift(s, a, W, Shl, __builtin_ctzll(less ? odd + 1 : odd - 1));
      }
    }
    int32_t y = use(b, W), x = use(a, W);
    binary(MAlu, AluImul, W, i.to, x, y);
  }

  void store(const Ins &i, int32_t) override {
    MIns o = make(MStore, i.cls);
    o.size = i.size;
    Ref v = i.a;
    if (!isfp(i.cls)) {
      // the low bytes of an extended value are those of the value
      for (Ins *d = def(v); d && !need[v] && ((d->op == Ext && d->size >= i.size) || (d->op == And && f.isnum(d->b) && i.size < 4 && (~f.num(d->b) & ((1ll << (8 * i.size)) - 1)) == 0)) && d->a > 0; d = def(v)) v = d->a;
    }
    int64_t bits = f.isnum(v) ? f.num(v) : 1;
    if (i.size < 4) bits &= (1ll << (8 * i.size)) - 1;
    else bits &= 0xffffffffll;
    if (bits == 0) o.fp = false, o.hasimm = true;   // (the zero register)
    else if (i.cls == S && f.isnum(v)) o.fp = false, o.a = use(f.number((int32_t)bits), W);
    else o.a = use(v, i.cls);
    o.mem = address(i.b, i.size);
    out(o);
  }
  bool immstore(int64_t v) const override { return v == 0; }

  // (no access that overlaps another, and none wider than the memory is known to be aligned on)
  void copy(const Mem &d, const Mem &s, uint32_t n, std::vector<MIns> &to, bool) override {
    std::vector<std::pair<uint32_t, uint8_t>> parts;
    for (uint32_t o = 0; o < n;) {
      uint8_t z = std::min(n - o >= 4 ? 4 : n - o >= 2 ? 2 : 1, aligned >= 4 ? 4 : aligned >= 2 ? 2 : 1);
      parts.emplace_back(o, z);
      o += z;
    }
    for (size_t k = (parts.size() + 1) / 2 * 2; k > 0; k -= 2) {
      int32_t v[2] = {0, 0};
      for (size_t q : {k - 1, k - 2}) {
        if (q >= parts.size()) continue;
        MIns st = make(MStore, W);
        st.size = parts[q].second;
        st.a = v[q & 1] = newv(W);
        st.mem = d;
        st.mem.disp += parts[q].first;
        to.push_back(st);
      }
      for (size_t q : {k - 1, k - 2}) {
        if (q >= parts.size()) continue;
        MIns ld = make(MLoad, W, v[q & 1]);
        ld.size = parts[q].second;
        ld.mem = s;
        ld.mem.disp += parts[q].first;
        to.push_back(ld);
      }
    }
  }

  // The EABI, as psp-gcc has it: eight general registers ($4 to $11) and eight of the FPU ($f12 to $f19), counted apart, and then the
  // stack in words, from its lowest address. A float goes in the FPU's; two words that are one number (Arg::pair: a long, a double) in an
  // even register and the next, or on the stack at a multiple of 8. An aggregate of a word or less is such a word (a float if it is one
  // and nothing else), one of 8 bytes that is aligned on them such a pair; soften has made the others the addresses that they are passed
  // by. The address of a result of more than 8 bytes is the first argument, and comes back.
  static bool isfloat(const Type &t) { return !t.dark && !t.uni && t.size == 4 && t.leaves.size() == 1 && t.leaves[0].fp && t.leaves[0].size == 4; }
  bool inmem(const Type &t) const override { return t.size > 8; }
  std::vector<Place> places(const ArgTypes &args, bool hidden, Taken *tk) override {
    int ni = hidden, nf = 0;
    uint32_t off = 0;
    std::vector<Place> out;
    auto stack = [&](uint32_t words) {
      if (words == 2) off = (off + 7) & ~7u;
      off += 4 * words;
      return (int32_t)(off - 4 * words);
    };
    bool high = false;   // the next one is the high half of a pair
    int32_t pairoff = -1;
    for (auto &a : args) {
      Place p;
      const Type *t = a.second >= 0 ? &m.types[a.second] : nullptr;
      if (t && t->size > 0x7fff0000) throw Error{"an aggregate of that size"};
      if (t && t->size > 4 && !(t->size == 8 && t->align >= 8)) throw Error{"an aggregate that soften has left"};
      if (t && !t->size) {   // (nothing: it takes no place)
        out.push_back(p);
        continue;
      }
      if (t && t->size == 8) {
        ni += ni & 1;
        if (ni < 8) p.add(A0 + ni, L, 0, 4), p.add(A0 + ni + 1, L, 4, 4), ni += 2;
        else ni = 8, p.off = stack(2);
      } else if (t ? isfloat(*t) : isfp(a.first)) {
        if (nf < 8) p.add(FA0 + nf++, S, 0, 4);
        else p.off = stack(1);
      } else if (high) {
        high = false;
        if (pairoff < 0) p.add(A0 + ni++, L, 0, 4);
        else p.off = pairoff + 4;
      } else {
        if (a.pair) {
          high = true;
          ni += ni & 1;
          pairoff = ni < 8 ? -1 : stack(2);
          if (ni >= 8) ni = 8, p.off = pairoff;
        }
        if (!a.pair || pairoff < 0) {
          if (ni < 8) p.add(A0 + ni++, L, 0, t ? t->size : 4);
          else p.off = stack(1);
        }
      }
      out.push_back(p);
    }
    *tk = {std::min(ni, 8), nf, off};
    return out;
  }
  Place result(const Type &t) override {
    Place p;
    if (isfloat(t)) return p.add(FP0, S, 0, 4), p;
    for (uint32_t k = 0; k < t.size; k += 4) p.add(V0 + (int)k / 4, L, k, std::min(t.size - k, 4u));
    return p;
  }

  void operation(const Ins &i, int32_t p) override {
    switch (i.op) {
      case Vastart: {
        MIns st = make(MStore, W), la = make(MLea, W, newv(W));
        st.size = 4;
        st.a = la.d;
        st.mem = address(i.a, 4);
        la.mem.on = true;
        la.mem.slot = mf.vaint < 8 ? mf.vaobj : over;
        la.mem.disp = mf.vaint < 8 ? 4 * mf.vaint : 0;
        push(st);
        push(la);
        return flush();
      }
      case Add: return isfp(i.cls) ? alu(i, AluFadd) : add(i);
      case Sub: return alu(i, isfp(i.cls) ? AluFsub : AluSub);
      case And: return alu(i, AluAnd);
      case Or: return alu(i, AluOr);
      case Xor: return alu(i, AluXor);
      case Mul: return multiply(i);
      case Div: case Rem: case Udiv: case Urem: {
        if (isfp(i.cls)) {
          if (i.op != Div) throw Error{"a remainder of floats"};
          return alu(i, AluFdiv);
        }
        MIns o = make(MDiv, W, i.to);
        o.sign = i.op == Div || i.op == Rem;
        o.alu = i.op == Rem || i.op == Urem;
        o.b = use(i.b, W);
        o.a = reg(i.a);
        return out(o);
      }
      case Neg: return binary(MUn, 0, i.cls, i.to, use(i.a, i.cls), 0);
      case Shl: case Shr: case Sar: {
        int64_t v;
        if (num(i.b, &v)) {
          int s = (int)v & 31;
          if (Ins *d = i.op != Shl ? only(i.a) : nullptr; d && d->op == Shl && f.isnum(d->b) && d->a > 0)
            if (int l = (int)f.num(d->b) & 31; l <= s && s) return field(i.to, d->a, s - l, 32 - s, i.op == Sar);
          return shift(i.to, i.a, W, i.op, s);
        }
        int32_t y = use(i.b, W), x = reg(i.a);   // (the machine takes the low 5 bits of the count)
        return binary(MShift, i.op, W, i.to, x, y);
      }
      case Mulh: {
        MIns o = make(MMulh, W, i.to);
        o.sign = i.sign;
        o.b = use(i.b, W);
        o.a = use(i.a, W);
        return out(o);
      }
      case Cmp: {
        MIns o = make(MSet, W, i.to);
        if (isfp(i.acls)) fcompare(o, i);
        else operands(o, i.a, i.b, i.cc, false);
        return out(o);
      }
      case Load: case Vload: return load(i.to, i.cls, i, i.sign);
      case Ext:
        if (Ins *l = loaded(i.a, p); l && l->size == i.size && !isfp(l->cls)) return load(i.to, W, *l, i.sign);
        return extend(i.to, i.a, W, i.size, i.sign);
      case Sitof: case Ftosi: {
        MIns o = make(MCvt, i.cls, i.to);
        o.afp = isfp(i.acls);
        o.size = 4;
        o.sign = true;
        o.a = use(i.a, i.acls);
        return out(o);
      }
      case Copy: case Cast: {
        MIns o = make(isfp(i.cls) == isfp(i.acls) || i.op == Copy ? MMov : MFmov, i.cls, i.to);
        o.afp = i.op == Copy ? isfp(i.cls) : isfp(i.acls);
        o.a = use(i.a, i.op == Copy ? i.cls : i.acls);
        return out(o);
      }
    }
    throw Error{"an operation without a selection (" + std::to_string(i.op) + ")"};
  }
  void load(int32_t to, uint8_t cls, const Ins &l, bool sign) {
    MIns o = make(MLoad, cls, to);
    o.size = l.size;
    o.sign = sign && l.size < 4;
    o.mem = address(l.a, l.size);
    out(o);
  }
};

}  // namespace

std::unique_ptr<Sel> mips_sel(Module &m, Fn &f, Pool &pool) { return std::make_unique<MipsSel>(m, f, pool); }

}  // namespace cg
